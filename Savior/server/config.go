package main

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// Config is loaded from config.json next to the binary. Every field has a
// working default so a fresh deployment starts with `server -init`.
type Config struct {
	Listen     string `json:"listen"`      // ":8443"
	DataDir    string `json:"data_dir"`    // "data"
	PublicHost string `json:"public_host"` // "43.142.96.150:8443"
	TLSCert    string `json:"tls_cert"`    // "" = plain HTTP (behind reverse proxy)
	TLSKey     string `json:"tls_key"`     //
	AdminUser  string `json:"admin_user"`  // "yg"
	AdminPass  string `json:"admin_pass"`  // pbkdf2 hash, filled by -init
	AdminSalt  string `json:"admin_salt"`  //
	// 后台 Cookie 的 Secure 开关。默认 false = 始终 Secure（需 HTTPS 访问后台）。
	// 用 http://IP:8080 访问后台时把它设为 true，否则浏览器不会保存登录 Cookie。
	AdminCookieInsecure bool `json:"admin_cookie_insecure"`
	// 后台允许的来源，空 = 不限制；支持单 IP 与 CIDR：
	//   ["1.2.3.4", "10.0.0.0/8", "127.0.0.1"]
	AdminAllow  []string `json:"admin_allow"`
	AppSecretK1 string   `json:"app_secret_k1"` // client ⇄ server envelope
	AppSecretK3 string   `json:"app_secret_k3"` // punish directives
	ModelMaster string   `json:"model_master"`  // 32B hex, wraps model content keys
	SignSeed    string   `json:"sign_seed"`     // ed25519 seed hex for manifests/tickets
	// 响应签名（ECDSA P-256）：私钥只在服务端，公钥给客户端验签
	RespPriv    string `json:"resp_priv"`     // 32B hex
	RespPub     string `json:"resp_pub"`      // 65B hex, 04||X||Y
	SignPub     string `json:"sign_pub"`      // hex, shipped inside the client
	TSWindow    int    `json:"ts_window"`     // seconds, default 120
	SessionTTL  int    `json:"session_ttl"`   // seconds, default 900
	OfflineSec  int    `json:"offline_grace"` // seconds, default 1800
	Heartbeat   int    `json:"heartbeat"`     // seconds, default 300
	MaxUploadMB int    `json:"max_upload_mb"` // default 512
	// 模型商加密器调用 /v1/vendor/register 时用的令牌
	VendorToken string `json:"vendor_token"`
	// Each vendor has a separate SHA-256 token hash; legacy vendor_token is never accepted.
	VendorKeys map[string]string `json:"vendor_keys,omitempty"`
	// 正常客户端重新申请授权的最长间隔；已提取的内容密钥本身不会过期。
	ModelKeyTTLH int `json:"model_key_ttl_hours"`
	// 最低允许的客户端构建标识（按字典序比较，空=不限制；例如 "20261209-v2"）。
	MinClientBuild string `json:"min_client_build,omitempty"`
}

func defaultConfig() *Config {
	return &Config{
		Listen:       ":8443",
		DataDir:      "data",
		PublicHost:   "43.142.96.150:8443",
		AdminUser:    "yg",
		TSWindow:     120,
		SessionTTL:   900,
		OfflineSec:   1800,
		Heartbeat:    300,
		MaxUploadMB:  512,
		ModelKeyTTLH: 24,
	}
}

func loadConfig(path string) (*Config, error) {
	cfg := defaultConfig()
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	if err := json.Unmarshal(raw, cfg); err != nil {
		return nil, fmt.Errorf("config %s: %w", path, err)
	}
	if cfg.Listen == "" {
		cfg.Listen = ":8443"
	}
	if cfg.DataDir == "" {
		cfg.DataDir = "data"
	}
	if cfg.MaxUploadMB <= 0 {
		cfg.MaxUploadMB = 512
	}
	if cfg.SessionTTL < 600 {
		cfg.SessionTTL = 600
	}
	cfg.Heartbeat = 300
	cfg.OfflineSec = 0
	return cfg, nil
}

func (c *Config) save(path string) error {
	raw, err := json.MarshalIndent(c, "", "  ")
	if err != nil {
		return err
	}
	f, err := os.CreateTemp(filepath.Dir(path), ".config-*.tmp")
	if err != nil {
		return err
	}
	tmp := f.Name()
	defer os.Remove(tmp)
	if err = f.Chmod(0o600); err == nil {
		_, err = f.Write(raw)
	}
	if err == nil {
		err = f.Sync()
	}
	if closeErr := f.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// initSecrets fills everything a fresh deployment needs and writes the file.
func initSecrets(cfg *Config) error {
	var err error
	if cfg.AppSecretK1, err = randHex(32); err != nil {
		return err
	}
	if cfg.AppSecretK3, err = randHex(32); err != nil {
		return err
	}
	if cfg.ModelMaster, err = randHex(32); err != nil {
		return err
	}
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		return err
	}
	cfg.SignSeed = hex.EncodeToString(priv.Seed())
	respPriv, respPub, err := newResponseKey()
	if err != nil {
		return err
	}
	cfg.RespPriv, cfg.RespPub = respPriv, respPub
	cfg.SignPub = hex.EncodeToString(pub)
	salt, err := randHex(16)
	if err != nil {
		return err
	}
	cfg.AdminSalt = salt
	pw, err := randPassword()
	if err != nil {
		return err
	}
	cfg.AdminPass = hashPassword(pw, salt)
	fmt.Printf("admin password (write it down, it is not stored in clear): %s\n", pw)
	return nil
}

func (c *Config) signKey() (ed25519.PrivateKey, error) {
	seed, err := hex.DecodeString(c.SignSeed)
	if err != nil || len(seed) != ed25519.SeedSize {
		return nil, fmt.Errorf("sign_seed invalid")
	}
	return ed25519.NewKeyFromSeed(seed), nil
}

func (c *Config) masterKey() ([]byte, error) {
	k, err := hex.DecodeString(c.ModelMaster)
	if err != nil || len(k) != 32 {
		return nil, fmt.Errorf("model_master must be 32 bytes hex")
	}
	return k, nil
}

func randHex(n int) (string, error) {
	b := make([]byte, n)
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	return hex.EncodeToString(b), nil
}

// randPassword avoids lookalike characters so it can be read off a screen.
func randPassword() (string, error) {
	const alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789"
	b := make([]byte, 20)
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	var sb strings.Builder
	for _, v := range b {
		sb.WriteByte(alphabet[int(v)%len(alphabet)])
	}
	return sb.String(), nil
}

func ensureDirs(dataDir string) error {
	for _, d := range []string{dataDir, filepath.Join(dataDir, "builds"), filepath.Join(dataDir, "models"), filepath.Join(dataDir, "tmp")} {
		if err := os.MkdirAll(d, 0o755); err != nil {
			return err
		}
	}
	return nil
}

func b64(b []byte) string { return base64.RawURLEncoding.EncodeToString(b) }

func unb64(s string) ([]byte, error) { return base64.RawURLEncoding.DecodeString(s) }
