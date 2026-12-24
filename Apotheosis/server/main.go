package main

import (
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

type Server struct {
	cfg      *Config
	st       *Store
	nonceK1  *replayCache
	nonceK3  *replayCache
	rl       *rateLimiter
	mux      *http.ServeMux
	adminMu  sync.Mutex
	vendorMu sync.RWMutex
	configMu sync.RWMutex
	cfgPath  string
}

func main() {
	// 同一份二进制改名成 modelpack.exe / modelgrant.exe 也能直接用（发给模型商的就是这个）
	exeName := strings.ToLower(filepath.Base(os.Args[0]))
	if strings.HasPrefix(exeName, "modelpack") {
		os.Exit(runModelPack(os.Args[1:]))
	}
	if strings.HasPrefix(exeName, "modelgrant") {
		os.Exit(runModelGrant(os.Args[1:]))
	}
	if len(os.Args) > 1 && os.Args[1] == "tls-selfsign" {
		os.Exit(runTLSSelfSign(os.Args[2:]))
	}
	if len(os.Args) > 1 && os.Args[1] == "modelpack" {
		os.Exit(runModelPack(os.Args[2:]))
	}
	if len(os.Args) > 1 && os.Args[1] == "modelgrant" {
		os.Exit(runModelGrant(os.Args[2:]))
	}
	var (
		configPath   = flag.String("config", "config.json", "配置路径")
		initFlag     = flag.Bool("init", false, "生成密钥与管理员口令后写入配置")
		resetAdmin   = flag.Bool("reset-admin", false, "只重置管理员口令并打印（其余密钥不动）")
		listen       = flag.String("listen", "", "覆盖监听地址，如 127.0.0.1:8080")
		unbanAll     = flag.Bool("unban-all", false, "解除全部封禁/P10/冻结后退出（需先停服务）")
		checkKeys    = flag.Bool("check-keys", false, "自检 resp_priv 与 resp_pub 是否成对")
		regenResp    = flag.Bool("regen-resp", false, "只生成响应签名密钥（ECDSA P-256），不动其它密钥")
		seedRules    = flag.Bool("seed-rules", true, "首次启动写入默认惩罚规则")
		vendorAdd    = flag.String("vendor-add", "", "创建模型商并生成一次性令牌（需先停服务）")
		vendorRotate = flag.String("vendor-rotate", "", "轮换或重新启用模型商令牌（需先停服务）")
		vendorRemove = flag.String("vendor-remove", "", "禁用模型商令牌（需先停服务）")
		claimModel   = flag.String("claim-model", "", "为旧模型指定所有者（需先停服务）")
		vendorID     = flag.String("vendor-id", "", "旧模型所属模型商")
	)
	flag.Parse()
	if *vendorAdd != "" || *vendorRotate != "" || *vendorRemove != "" || *claimModel != "" {
		ops := 0
		for _, value := range []string{*vendorAdd, *vendorRotate, *vendorRemove, *claimModel} {
			if value != "" {
				ops++
			}
		}
		if ops != 1 {
			log.Fatal("choose one vendor operation")
		}
		cfg, err := loadConfig(*configPath)
		if err != nil {
			log.Fatal(err)
		}
		cfg.VendorToken = "" // legacy shared token is disabled and removed when config is saved
		if cfg.VendorKeys == nil {
			cfg.VendorKeys = make(map[string]string)
		}
		if *vendorAdd != "" || *vendorRotate != "" {
			id := *vendorAdd
			if id == "" {
				id = *vendorRotate
			}
			_, exists := cfg.VendorKeys[id]
			if !validVendorID(id) || (*vendorAdd != "" && exists) || (*vendorRotate != "" && !exists) {
				log.Fatal("invalid or existing vendor ID")
			}
			token, err := randHex(32)
			if err != nil {
				log.Fatal(err)
			}
			cfg.VendorKeys[id] = vendorTokenHash(token)
			if err = cfg.save(*configPath); err != nil {
				log.Fatal(err)
			}
			fmt.Printf("vendor_id: %s\nvendor_token (shown once): %s\n", id, token)
			return
		}
		if *vendorRemove != "" {
			if cfg.VendorKeys[*vendorRemove] == "" {
				log.Fatal("vendor not found")
			}
			cfg.VendorKeys[*vendorRemove] = "" // keep the identity reserved
			if err = cfg.save(*configPath); err != nil {
				log.Fatal(err)
			}
			fmt.Println("vendor disabled:", *vendorRemove)
			return
		}
		if !validVendorID(*vendorID) || cfg.VendorKeys[*vendorID] == "" {
			log.Fatal("active vendor ID required")
		}
		st, err := openStore(cfg.DataDir)
		if err != nil {
			log.Fatal(err)
		}
		var claimErr error
		err = st.Write(func(d *Data) {
			m := d.Models[*claimModel]
			if m == nil || m.OwnerVendor != "" {
				claimErr = errors.New("model missing or already has an owner")
				return
			}
			m.OwnerVendor = *vendorID
			audit(d, "cli", "model.claim", *claimModel, "vendor="+*vendorID, "")
		})
		if err != nil {
			log.Fatal(err)
		}
		if claimErr != nil {
			log.Fatal(claimErr)
		}
		fmt.Println("model assigned:", *claimModel, "vendor:", *vendorID)
		return
	}

	if *regenResp {
		cfg, err := loadConfig(*configPath)
		if err != nil {
			log.Fatalf("load config: %v", err)
		}
		priv, pub, err := newResponseKey()
		if err != nil {
			log.Fatal(err)
		}
		cfg.RespPriv, cfg.RespPub = priv, pub
		if err := cfg.save(*configPath); err != nil {
			log.Fatal(err)
		}
		fmt.Printf("resp_pub: %s\\n", pub)
		return
	}
	if *checkKeys {
		cfg, err := loadConfig(*configPath)
		if err != nil {
			log.Fatalf("load config: %v", err)
		}
		derived, derr := pubFromPriv(cfg.RespPriv)
		if derr != nil {
			log.Fatalf("resp_priv 无效: %v", derr)
		}
		fmt.Println("config resp_pub :", cfg.RespPub)
		fmt.Println("由 priv 推导公钥:", derived)
		if derived == cfg.RespPub {
			fmt.Println("结果: 匹配 ✓")
		} else {
			fmt.Println("结果: 不匹配 ✗ —— 跑一次 -regen-resp 重新生成一对")
		}
		return
	}
	if *unbanAll {
		cfg, err := loadConfig(*configPath)
		if err != nil {
			log.Fatalf("load config: %v", err)
		}
		if err := ensureDirs(cfg.DataDir); err != nil {
			log.Fatal(err)
		}
		st, err := openStore(cfg.DataDir)
		if err != nil {
			log.Fatal(err)
		}
		var bans, punishes, frozen int
		if err := st.Write(func(d *Data) {
			for _, b := range d.Bans {
				if b.Active {
					b.Active = false
					bans++
				}
			}
			for _, p := range d.Punishments {
				if p.Active {
					p.Active = false
					p.Released = now()
					p.ReleaseBy = "cli"
					punishes++
				}
			}
			for _, a := range d.Accounts {
				if a.Status != "active" {
					a.Status = "active"
					frozen++
				}
			}
			audit(d, "cli", "ban.lift_all", "all", "unban-all", "")
		}); err != nil {
			log.Fatal(err)
		}
		fmt.Printf("cleared: %d bans, %d punishments, %d accounts reactivated\n", bans, punishes, frozen)
		return
	}
	if *resetAdmin {
		cfg, err := loadConfig(*configPath)
		if err != nil {
			log.Fatalf("load config: %v", err)
		}
		salt, err := randHex(16)
		if err != nil {
			log.Fatal(err)
		}
		pw, err := randPassword()
		if err != nil {
			log.Fatal(err)
		}
		cfg.AdminSalt = salt
		cfg.AdminPass = hashPassword(pw, salt)
		if err := cfg.save(*configPath); err != nil {
			log.Fatal(err)
		}
		fmt.Printf("new admin password: %s\n", pw)
		return
	}

	if *initFlag {
		cfg := defaultConfig()
		if err := initSecrets(cfg); err != nil {
			log.Fatal(err)
		}
		if err := cfg.save(*configPath); err != nil {
			log.Fatal(err)
		}
		fmt.Println("config written:", *configPath)
		return
	}

	cfg, err := loadConfig(*configPath)
	if err != nil {
		log.Fatalf("load config: %v (run -init first)", err)
	}
	if *listen != "" {
		cfg.Listen = *listen
	}
	if err := setResponseKey(cfg.RespPriv); err != nil {
		log.Fatalf("response signing key required: %v", err)
	}
	if !strings.EqualFold(responsePublicKey(), cfg.RespPub) {
		log.Fatal("response public key does not match private key")
	}
	if err := ensureDirs(cfg.DataDir); err != nil {
		log.Fatal(err)
	}
	st, err := openStore(cfg.DataDir)
	if err != nil {
		log.Fatal(err)
	}
	s := &Server{
		cfg:     cfg,
		st:      st,
		nonceK1: newReplayCache(2 * time.Duration(cfg.TSWindow) * time.Second),
		nonceK3: newReplayCache(2 * time.Duration(cfg.TSWindow) * time.Second),
		rl:      newRateLimiter(),
		mux:     http.NewServeMux(),
		cfgPath: *configPath,
	}
	if *seedRules {
		s.seedDefaultRules()
	}
	initTemplates()
	s.routes()

	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		r.Body = http.MaxBytesReader(w, r.Body, int64(cfg.MaxUploadMB)<<20)
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("Strict-Transport-Security", "max-age=31536000")
		w.Header().Set("X-Frame-Options", "DENY")
		w.Header().Set("Referrer-Policy", "no-referrer")
		s.mux.ServeHTTP(w, r)
	})

	certPath, keyPath, err := ensureTLS(cfg)
	if err != nil {
		log.Fatalf("TLS 初始化失败: %v", err)
	}
	if err := cfg.save(*configPath); err != nil {
		log.Printf("WARN: 无法回写 config.json: %v", err)
	}
	tlsCfg, err := tlsConfig(certPath, keyPath)
	if err != nil {
		log.Fatalf("加载 TLS 证书失败: %v", err)
	}

	srv := &http.Server{
		Addr:              cfg.Listen,
		TLSConfig:         tlsCfg,
		Handler:           handler,
		ReadHeaderTimeout: 10 * time.Second,
		IdleTimeout:       120 * time.Second,
	}
	log.Printf("HTTPS listening on %s  (public %s)", cfg.Listen, cfg.PublicHost)
	if _, _, splitErr := net.SplitHostPort(cfg.Listen); splitErr != nil {
		log.Fatalf("listen 需要 host:port 形式，当前 %q", cfg.Listen)
	}
	log.Fatal(srv.ListenAndServeTLS("", ""))
}

func (s *Server) routes() {
	register := func(path string, handler http.HandlerFunc) {
		s.mux.HandleFunc(path, func(w http.ResponseWriter, r *http.Request) {
			if path == "/admin/settings/action" || path == "/admin/vendors/action" {
				s.configMu.Lock()
				defer s.configMu.Unlock()
			} else {
				s.configMu.RLock()
				defer s.configMu.RUnlock()
			}
			handler(w, r)
		})
	}
	// ---- 客户端 API ----
	register("/v1/auth/login", s.handleLogin)
	register("/v1/auth/heartbeat", s.handleHeartbeat)
	register("/v1/auth/logout", s.handleLogout)
	register("/v1/auth/password", s.handleChangePassword)
	register("/v1/version/manifest", s.handleManifest)
	// /v1/version/download streams large files and acquires configMu briefly inside the handler
	// so long downloads cannot starve admin config writes or subsequent RLock callers.
	s.mux.HandleFunc("/v1/version/download", s.handleVersionDownload)
	register("/v1/version/select", s.handleVersionSelect)
	register("/v1/model/list", s.handleModelList)
	register("/v1/model/key", s.handleModelKey)
	register("/v1/vendor/register", s.handleVendorRegister)
	register("/v1/vendor/grant", s.handleVendorGrant)
	register("/v1/telemetry", s.handleTelemetry)
	register("/v1/punish/pull", s.handlePunishPull)
	register("/v1/punish/ack", s.handlePunishAck)
	register("/healthz", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, 200, map[string]any{"ok": true, "ts": now()})
	})

	// ---- 管理后台 ----
	register("/admin/login", s.handleAdminLogin)
	register("/admin/logout", s.handleAdminLogout)
	register("/admin", s.adminOnly(s.handleAdminHome))
	register("/admin/", s.adminOnly(s.handleAdminHome))
	register("/admin/accounts", s.adminOnly(s.handleAdminAccounts))
	register("/admin/online", s.adminOnly(s.handleAdminOnline))
	register("/admin/accounts/create", s.adminOnly(s.handleAdminAccountCreate))
	register("/admin/accounts/action", s.adminOnly(s.handleAdminAccountAction))
	register("/admin/builds", s.adminOnly(s.handleAdminBuilds))
	register("/admin/builds/upload", s.adminOnly(s.handleAdminBuildUpload))
	register("/admin/builds/action", s.adminOnly(s.handleAdminBuildAction))
	register("/admin/models", s.adminOnly(s.handleAdminModels))
	register("/admin/models/license", s.adminOnly(s.handleAdminModelLicense))
	register("/admin/models/action", s.adminOnly(s.handleAdminModelAction))
	register("/admin/rules", s.adminOnly(s.handleAdminRules))
	register("/admin/rules/create", s.adminOnly(s.handleAdminRuleCreate))
	register("/admin/rules/action", s.adminOnly(s.handleAdminRuleAction))
	register("/admin/telemetry", s.adminOnly(s.handleAdminTelemetry))
	register("/admin/punish", s.adminOnly(s.handleAdminPunish))
	register("/admin/punish/issue", s.adminOnly(s.handleAdminPunishIssue))
	register("/admin/punish/release", s.adminOnly(s.handleAdminPunishRelease))
	register("/admin/vendors", s.adminOnly(s.handleAdminVendors))
	register("/admin/vendors/action", s.adminOnly(s.handleAdminVendorAction))
	register("/admin/settings", s.adminOnly(s.handleAdminSettings))
	register("/admin/settings/action", s.adminOnly(s.handleAdminSettingsAction))
	register("/admin/bans", s.adminOnly(s.handleAdminBans))
	register("/admin/bans/release", s.adminOnly(s.handleAdminBanRelease))
	register("/admin/audit", s.adminOnly(s.handleAdminAudit))
	register("/admin/static/admin.css", s.handleAdminCSS)
}

// ------------------------------------------------------------ http helper --

func writeJSON(w http.ResponseWriter, code int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}

func writeErr(w http.ResponseWriter, code int, key, msg string) {
	writeJSON(w, code, map[string]any{"ok": false, "code": key, "msg": msg})
}

// writeErr signs client-facing errors as well: a passive MITM must not be able
// to invent "your account is banned" out of thin air.
func (s *Server) writeErr(w http.ResponseWriter, code int, key, msg string) {
	body := map[string]any{"ok": false, "code": key, "msg": msg}
	if env, err := signBody(s.cfg.AppSecretK1, body); err == nil {
		writeJSON(w, code, env)
		return
	}
	writeJSON(w, code, body)
}

func readEnv(r *http.Request) (Envelope, error) {
	var env Envelope
	dec := json.NewDecoder(r.Body)
	dec.DisallowUnknownFields()
	if err := dec.Decode(&env); err != nil {
		return env, err
	}
	if len(env.Body) == 0 {
		return env, errors.New("empty body")
	}
	return env, nil
}

func clientIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	return host
}

// clientAuth validates the session header and returns the live session chain.
func (s *Server) clientAuth(r *http.Request) (*Session, *Account, error) {
	sid := r.Header.Get("X-Session")
	if sid == "" {
		return nil, nil, errors.New("NO_SESSION")
	}
	var (
		sess *Session
		acc  *Account
	)
	s.st.Read(func(d *Data) {
		s, ok := d.Sessions[sid]
		if !ok || s.Revoked || s.ExpireAt < now() {
			return
		}
		if firstBan(d, s.HWID, clientIP(r), s.Username) != nil {
			return
		}
		a := d.Accounts[s.Username]
		if a == nil {
			return
		}
		sessionCopy := *s
		accountCopy := *a
		accountCopy.AllowBuilds = append([]string(nil), a.AllowBuilds...)
		accountCopy.Models = append([]string(nil), a.Models...)
		sess = &sessionCopy
		acc = &accountCopy
	})
	if sess == nil {
		return nil, nil, errors.New("SESSION_INVALID")
	}
	if !activeAccount(acc) {
		return nil, nil, errors.New("ACCOUNT_INACTIVE")
	}
	return sess, acc, nil
}

// ----------------------------------------------------------- rate limiting --

type bucket struct {
	tokens float64
	last   time.Time
}

type rateLimiter struct {
	mu      sync.Mutex
	buckets map[string]*bucket
}

func newRateLimiter() *rateLimiter { return &rateLimiter{buckets: map[string]*bucket{}} }

// allow is a 10-per-minute / burst-5 token bucket per key.
func (l *rateLimiter) allow(key string) bool {
	const rate = 10.0 / 60.0
	const burst = 5.0
	l.mu.Lock()
	defer l.mu.Unlock()
	b, ok := l.buckets[key]
	if !ok {
		l.buckets[key] = &bucket{tokens: burst - 1, last: time.Now()}
		return true
	}
	elapsed := time.Since(b.last).Seconds()
	b.last = time.Now()
	b.tokens += elapsed * rate
	if b.tokens > burst {
		b.tokens = burst
	}
	if b.tokens < 1 {
		return false
	}
	b.tokens--
	return true
}

// --------------------------------------------------------------- bootstrap --

func (s *Server) seedDefaultRules() {
	s.st.Write(func(d *Data) {
		if len(d.Rules) > 0 {
			return
		}
		add := func(r *Rule) {
			r.ID = d.nextID("r")
			r.DryRun = true // 默认只记录不执行：误判一次就断客户网，代价太大
			r.CreatedAt = now()
			r.Enabled = true
			d.Rules[r.ID] = r
		}
		add(&Rule{
			Name: "调试器出现 2 次 → P3 设备拉黑 + P10 黑洞", Event: "debug_detected",
			CountGTE: 2, WindowSec: 86400, MinSeverity: 1, CooldownSec: 3600,
			Actions: []RuleAction{
				{Type: "ban", Scope: "hwid", Level: 3, Reason: "debugger-detected", TTL: 0},
				{Type: "punish", Preset: "net-divert", TTL: 72, Reason: "rule:debug"},
			},
		})
		add(&Rule{
			Name: "完整性校验失败 → P5 毒丸（只降级，不踢线）", Event: "integrity_fail",
			CountGTE: 1, WindowSec: 86400, MinSeverity: 2, CooldownSec: 1800,
			Actions: []RuleAction{{Type: "degrade", Message: "integrity", Reason: "integrity-fail"}},
		})
		add(&Rule{
			Name: "注入模块出现 → 立即 P10 ", Event: "module_injected",
			CountGTE: 1, WindowSec: 3600, MinSeverity: 3, CooldownSec: 600,
			Actions: []RuleAction{
				{Type: "revoke", Reason: "injection"},
				{Type: "punish", Preset: "net-hang", TTL: 24, Reason: "rule:injection"},
			},
		})
		add(&Rule{
			Name: "虚拟机环境 → 标记观察", Event: "vm_detected",
			CountGTE: 1, WindowSec: 86400, MinSeverity: 1, CooldownSec: 7200,
			Actions: []RuleAction{{Type: "notify", Message: "vm-observed", Reason: "vm"}},
		})
		add(&Rule{
			Name: "心跳异常节奏（脚本化） → 降级", Event: "beat_anomaly",
			CountGTE: 5, WindowSec: 3600, MinSeverity: 1, CooldownSec: 3600,
			Actions: []RuleAction{{Type: "degrade", Message: "beat", Reason: "beat-anomaly"}},
		})
	})
}
