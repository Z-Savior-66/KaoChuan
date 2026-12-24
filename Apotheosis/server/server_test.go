package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"mime/multipart"
	"net/http"
	"net/http/cookiejar"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

var tmplOnce sync.Once

func testConfig(t *testing.T) *Config {
	t.Helper()
	cfg := defaultConfig()
	cfg.DataDir = t.TempDir()
	cfg.AppSecretK1 = "k1-test-secret"
	cfg.AppSecretK3 = "k3-test-secret"
	cfg.ModelMaster = strings.Repeat("ab", 32)
	cfg.SignSeed = strings.Repeat("cd", 32)
	cfg.AdminUser = "yg"
	salt, _ := randHex(16)
	cfg.AdminSalt = salt
	cfg.AdminPass = hashPassword("admin-pass-123", salt)
	return cfg
}

func newTestServer(t *testing.T) (*Server, *httptest.Server) {
	t.Helper()
	cfg := testConfig(t)
	if err := ensureDirs(cfg.DataDir); err != nil {
		t.Fatal(err)
	}
	st, err := openStore(cfg.DataDir)
	if err != nil {
		t.Fatal(err)
	}
	s := &Server{
		cfg:     cfg,
		cfgPath: filepath.Join(cfg.DataDir, "config.json"),
		st:      st,
		nonceK1: newReplayCache(2 * time.Duration(cfg.TSWindow) * time.Second),
		nonceK3: newReplayCache(2 * time.Duration(cfg.TSWindow) * time.Second),
		rl:      newRateLimiter(),
		mux:     http.NewServeMux(),
	}
	tmplOnce.Do(initTemplates)
	s.seedDefaultRules()
	// 测试环境把规则切成真执行；默认值是否为演练由 TestDefaultRulesAreDryRun 守护
	_ = s.st.Write(func(d *Data) {
		for _, r := range d.Rules {
			r.DryRun = false
		}
	})
	s.routes()
	ts := httptest.NewServer(s.mux)
	t.Cleanup(ts.Close)
	return s, ts
}

// signedCall posts an envelope and returns the decoded response body.
func signedCall(t *testing.T, base, path, secret string, body any, session string) map[string]any {
	t.Helper()
	env, err := signBody(secret, body)
	if err != nil {
		t.Fatal(err)
	}
	raw, _ := json.Marshal(env)
	req, _ := http.NewRequest(http.MethodPost, base+path, bytes.NewReader(raw))
	req.Header.Set("Content-Type", "application/json")
	if session != "" {
		req.Header.Set("X-Session", session)
	}
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	rawResp, _ := io.ReadAll(resp.Body)
	var out Envelope
	if err := json.Unmarshal(rawResp, &out); err != nil {
		t.Fatalf("%s: decode: %v (raw %s)", path, err, rawResp)
	}
	if err := verifyEnvelope(secret, out, 0, nil); err != nil {
		t.Fatalf("%s: response signature: %v (status %d raw %s)", path, err, resp.StatusCode, rawResp)
	}
	var m map[string]any
	if err := json.Unmarshal(out.Body, &m); err != nil {
		t.Fatalf("%s: body: %v", path, err)
	}
	if m["ok"] == true && (path == "/v1/auth/login" || path == "/v1/auth/heartbeat" || path == "/v1/version/select" || path == "/v1/model/key" || path == "/v1/model/list") && m["request_nonce"] != env.Nonce {
		t.Fatalf("%s: response is not bound to request", path)
	}
	return m
}

func adminClient(t *testing.T, base string) (*http.Client, string) {
	t.Helper()
	jar, _ := cookiejar.New(nil)
	c := &http.Client{Jar: jar, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	resp, err := c.PostForm(base+"/admin/login", url.Values{"user": {"yg"}, "pass": {"admin-pass-123"}})
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusSeeOther {
		t.Fatalf("admin login status %d", resp.StatusCode)
	}
	u, _ := url.Parse(base)
	var sid string
	for _, ck := range resp.Cookies() {
		if ck.Name == "apoth_admin" {
			if !ck.Secure {
				t.Fatal("admin cookie must be Secure")
			}
			sid = ck.Value
			// The test server uses HTTP; preserve the cookie only in this test jar.
			ck.Secure = false
			jar.SetCookies(u, []*http.Cookie{ck})
		}
	}
	if sid == "" {
		t.Fatal("no admin cookie")
	}
	return c, sid
}

func csrfFor(t *testing.T, c *http.Client, base, sid string) string {
	t.Helper()
	resp, err := c.Get(base + "/admin")
	if err != nil {
		t.Fatal(err)
	}
	raw, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	got := extractCSRF(string(raw))
	if got == "" {
		t.Fatal("no csrf token")
	}
	return got
}

func extractCSRF(html string) string {
	for _, marker := range []string{`name="csrf" content="`, `name="csrf" value="`} {
		if i := strings.Index(html, marker); i >= 0 {
			rest := html[i+len(marker):]
			if j := strings.IndexByte(rest, '"'); j > 0 {
				return rest[:j]
			}
		}
	}
	return ""
}

func adminPost(t *testing.T, c *http.Client, base, sid, path string, form url.Values) {
	t.Helper()
	form.Set("csrf", csrfFor(t, c, base, sid))
	resp, err := c.PostForm(base+path, form)
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
}

func createAccount(t *testing.T, c *http.Client, base, sid, user, pass string) {
	t.Helper()
	adminPost(t, c, base, sid, "/admin/accounts/create", url.Values{
		"username": {user}, "password": {pass}, "plan": {"month"},
		"days": {"30"}, "devices": {"1"}, "channel": {"any"},
	})
}

func login(t *testing.T, base, user, pass, hwid string) (string, map[string]any) {
	t.Helper()
	body := signedCall(t, base, "/v1/auth/login", "k1-test-secret", map[string]any{
		"username": user, "password": pass, "hwid": hwid,
		"client_version": "2.0.4", "build": "2.0.4",
	}, "")
	if ok, _ := body["ok"].(bool); !ok {
		t.Fatalf("login failed: %v", body)
	}
	sess, _ := body["session"].(string)
	if sess == "" {
		t.Fatalf("no session: %v", body)
	}
	return sess, body
}

func TestAccountLoginAndHeartbeat(t *testing.T) {
	_, ts := newTestServer(t)
	ac, sid := adminClient(t, ts.URL)
	createAccount(t, ac, ts.URL, sid, "yg_friend", "friend-pass-1")

	sess, body := login(t, ts.URL, "yg_friend", "friend-pass-1", "aa11bb22cc33")
	if body["lease"] == nil || body["policy"] == nil {
		t.Fatalf("login response missing lease/policy: %v", body)
	}

	hb := signedCall(t, ts.URL, "/v1/auth/heartbeat", "k1-test-secret", map[string]any{
		"hwid": "aa11bb22cc33", "uptime": 42, "build": "2.0.4",
	}, sess)
	if ok, _ := hb["ok"].(bool); !ok {
		t.Fatalf("heartbeat: %v", hb)
	}

	bad := signedCall(t, ts.URL, "/v1/auth/login", "k1-test-secret", map[string]any{
		"username": "yg_friend", "password": "wrong-pass", "hwid": "aa11bb22cc33",
	}, "")
	if bad["code"] != "AUTH_FAILED" {
		t.Fatalf("expected AUTH_FAILED, got %v", bad)
	}
}

func uploadBuild(t *testing.T, c *http.Client, base, sid, version, channel, notes string) {
	t.Helper()
	var buf bytes.Buffer
	mw := multipart.NewWriter(&buf)
	_ = mw.WriteField("csrf", csrfFor(t, c, base, sid))
	_ = mw.WriteField("version", version)
	_ = mw.WriteField("channel", channel)
	_ = mw.WriteField("notes", notes)
	fw, _ := mw.CreateFormFile("exe", "Apotheosis.exe")
	_, _ = fw.Write([]byte("MZ fake binary payload for tests"))
	_ = mw.Close()
	req, _ := http.NewRequest(http.MethodPost, base+"/admin/builds/upload", &buf)
	req.Header.Set("Content-Type", mw.FormDataContentType())
	resp, err := c.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
}

func TestVersionUploadAndSwitch(t *testing.T) {
	_, ts := newTestServer(t)
	ac, sid := adminClient(t, ts.URL)
	createAccount(t, ac, ts.URL, sid, "yg_v", "version-pass-1")
	uploadBuild(t, ac, ts.URL, sid, "2.0.4", "stable", "首个下发版本")

	sess, _ := login(t, ts.URL, "yg_v", "version-pass-1", "dd44ee55ff66")
	man := signedCall(t, ts.URL, "/v1/version/manifest", "k1-test-secret", map[string]any{}, sess)
	list, _ := man["versions"].([]any)
	if len(list) == 0 {
		t.Fatalf("no versions visible: %v", man)
	}
	var found bool
	for _, item := range list {
		m := item.(map[string]any)
		if m["version"] == "2.0.4" && m["selectable"] == true {
			found = true
		}
	}
	if !found {
		t.Fatalf("2.0.4 not selectable: %v", list)
	}
	sel := signedCall(t, ts.URL, "/v1/version/select", "k1-test-secret",
		map[string]any{"version": "2.0.4"}, sess)
	if ok, _ := sel["ok"].(bool); !ok {
		t.Fatalf("select failed: %v", sel)
	}
	if sel["sha256"] == "" {
		t.Fatalf("missing sha256: %v", sel)
	}

	// 下载需要会话；无会话必须 401
	resp, err := http.Get(ts.URL + "/v1/version/download?id=x")
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if resp.StatusCode != 401 {
		t.Fatalf("download without session -> %d", resp.StatusCode)
	}
}

func TestRuleEngineDebugToBanAndBlackhole(t *testing.T) {
	s, ts := newTestServer(t)
	ac, sid := adminClient(t, ts.URL)
	createAccount(t, ac, ts.URL, sid, "yg_r", "rule-pass-1")
	sess, _ := login(t, ts.URL, "yg_r", "rule-pass-1", "99887766")

	first := signedCall(t, ts.URL, "/v1/telemetry", "k1-test-secret", map[string]any{
		"event": "debug_detected", "severity": 2,
		"bits": map[string]string{"dbg": "1", "api": "IsDebuggerPresent"},
	}, sess)
	if acts, _ := first["actions"].([]any); len(acts) != 0 {
		t.Fatalf("rule fired too early: %v", acts)
	}
	signedCall(t, ts.URL, "/v1/telemetry", "k1-test-secret", map[string]any{
		"event": "debug_detected", "severity": 3,
		"bits": map[string]string{"dbg": "1", "api": "NtQueryInformationProcess"},
	}, sess)

	var banned, punished bool
	s.st.Read(func(d *Data) {
		if findBan(d, "hwid", "99887766") != nil {
			banned = true
		}
		for _, p := range d.Punishments {
			if p.HWID == "99887766" && p.Active && p.Mode == "hang" {
				punished = true
			}
		}
	})
	if !banned {
		t.Fatal("hwid not banned after 2 debug events")
	}
	if !punished {
		t.Fatal("no active P10 punishment")
	}

	hb := signedCall(t, ts.URL, "/v1/auth/heartbeat", "k1-test-secret",
		map[string]any{"hwid": "99887766"}, sess)
	if hb["ok"] == true {
		t.Fatalf("banned machine still heartbeating: %v", hb)
	}
}

func TestPunishTTLExpiryReturnsReleaseDirective(t *testing.T) {
	s, ts := newTestServer(t)
	ac, sid := adminClient(t, ts.URL)
	createAccount(t, ac, ts.URL, sid, "yg_ttl", "ttl-pass-1")
	sess, _ := login(t, ts.URL, "yg_ttl", "ttl-pass-1", "11223344")

	adminPost(t, ac, ts.URL, sid, "/admin/punish/issue", url.Values{
		"username": {"yg_ttl"}, "preset": {"net-hang"}, "ttl": {"1"},
	})
	var pid string
	if err := s.st.Write(func(d *Data) {
		for id, p := range d.Punishments {
			if p.Username == "yg_ttl" {
				pid = id
				p.ExpireAt = now() - 1
			}
		}
	}); err != nil {
		t.Fatal(err)
	}

	pull := signedCall(t, ts.URL, "/v1/punish/pull", "k3-test-secret", map[string]any{}, sess)
	dirs, _ := pull["directives"].([]any)
	if len(dirs) != 1 || dirs[0].(map[string]any)["kind"] != "release" || dirs[0].(map[string]any)["punish_id"] != pid {
		t.Fatalf("expired punishment should immediately return release: %v", pull)
	}
	var inactive bool
	s.st.Read(func(d *Data) { inactive = !d.Punishments[pid].Active && d.Punishments[pid].ReleaseBy == "ttl" })
	if !inactive {
		t.Fatal("expired punishment was not persisted as released")
	}
}

func TestPunishDirectiveAndRelease(t *testing.T) {
	s, ts := newTestServer(t)
	ac, sid := adminClient(t, ts.URL)
	createAccount(t, ac, ts.URL, sid, "yg_p", "punish-pass-1")
	sess, _ := login(t, ts.URL, "yg_p", "punish-pass-1", "55667788")

	adminPost(t, ac, ts.URL, sid, "/admin/punish/issue", url.Values{
		"username": {"yg_p"}, "preset": {"net-divert"}, "ttl": {"72"}, "reason": {"test"},
	})
	pull := signedCall(t, ts.URL, "/v1/punish/pull", "k3-test-secret", map[string]any{}, sess)
	dirs, _ := pull["directives"].([]any)
	if len(dirs) == 0 {
		t.Fatalf("no directive: %v", pull)
	}
	d0 := dirs[0].(map[string]any)
	if d0["kind"] != "blackhole" {
		t.Fatalf("unexpected directive: %v", d0)
	}
	scope := d0["scope"].(map[string]any)
	if scope["divert"] != true || scope["dns"] != true {
		t.Fatalf("net-divert scope wrong: %v", scope)
	}
	if d0["port"].(float64) < 18080 {
		t.Fatalf("port not derived: %v", d0["port"])
	}

	var pid string
	s.st.Read(func(d *Data) {
		for id := range d.Punishments {
			pid = id
			if d.Punishments[id].Reason != "test" {
				t.Fatal("record reason was not saved")
			}
		}
	})
	adminPost(t, ac, ts.URL, sid, "/admin/punish/release", url.Values{"id": {pid}})
	pull2 := signedCall(t, ts.URL, "/v1/punish/pull", "k3-test-secret", map[string]any{}, sess)
	dirs2, _ := pull2["directives"].([]any)
	if len(dirs2) == 0 || dirs2[0].(map[string]any)["kind"] != "release" {
		t.Fatalf("release directive missing: %v", dirs2)
	}
}

func TestAdminPagesRender(t *testing.T) {
	_, ts := newTestServer(t)
	ac, _ := adminClient(t, ts.URL)
	for _, p := range []string{"/admin", "/admin/online", "/admin/accounts", "/admin/builds", "/admin/models",
		"/admin/rules", "/admin/telemetry", "/admin/punish", "/admin/audit", "/admin/bans", "/admin/settings", "/admin/vendors"} {
		resp, err := ac.Get(ts.URL + p)
		if err != nil {
			t.Fatal(err)
		}
		body, _ := io.ReadAll(resp.Body)
		resp.Body.Close()
		if resp.StatusCode != 200 {
			t.Fatalf("%s -> %d", p, resp.StatusCode)
		}
		if len(body) < 200 {
			t.Fatalf("%s suspiciously short: %d bytes", p, len(body))
		}
	}
	css, err := ac.Get(ts.URL + "/admin/static/admin.css")
	if err != nil {
		t.Fatal(err)
	}
	css.Body.Close()
	if css.StatusCode != 200 {
		t.Fatalf("css -> %d", css.StatusCode)
	}
}

func TestModelVendorFlow(t *testing.T) {
	s, ts := newTestServer(t)
	ac, sid := adminClient(t, ts.URL)
	createAccount(t, ac, ts.URL, sid, "yg_m", "model-pass-1")

	// 模型商侧：本地加密
	dir := t.TempDir()
	src := filepath.Join(dir, "model.onnx")
	if err := os.WriteFile(src, bytes.Repeat([]byte("ONNX"), 600000), 0o600); err != nil {
		t.Fatal(err)
	}
	key := bytes.Repeat([]byte{0x5a}, 32)
	apom := filepath.Join(dir, "model.apom")
	sum, err := encryptModel(key, "m_vendor_1", src, apom)
	if err != nil {
		t.Fatal(err)
	}
	if id, _, err := readModelHeader(apom); err != nil || id != "m_vendor_1" {
		t.Fatalf("header id=%q err=%v", id, err)
	}

	// 登记到服务端：密钥 + 授权账号
	s.st.Write(func(d *Data) {
		master, _ := s.cfg.masterKey()
		sealed, _ := sealContentKey(master, "m_vendor_1", key)
		d.Models["m_vendor_1"] = &Model{
			ID: "m_vendor_1", Name: "cod23", Version: "1.0", Size: 1, SHA256: sum,
			KeySealed: sealed, CreatedAt: now(), CreatedBy: "vendor", Status: "active",
		}
	})

	sess, _ := login(t, ts.URL, "yg_m", "model-pass-1", "1122334455")

	// 未授权 → 拒绝
	denied := signedCall(t, ts.URL, "/v1/model/key", "k1-test-secret",
		map[string]any{"model_id": "m_vendor_1"}, sess)
	if denied["code"] != "MODEL_NOT_LICENSED" {
		t.Fatalf("expected MODEL_NOT_LICENSED, got %v", denied)
	}

	// 后台手工授权
	adminPost(t, ac, ts.URL, sid, "/admin/models/license", url.Values{
		"model_id": {"m_vendor_1"}, "username": {"yg_m"}, "days": {"7"}, "hwid": {""},
	})
	granted := signedCall(t, ts.URL, "/v1/model/key", "k1-test-secret",
		map[string]any{"model_id": "m_vendor_1"}, sess)
	if ok, _ := granted["ok"].(bool); !ok {
		t.Fatalf("model key denied after license: %v", granted)
	}
	wrapped, _ := granted["key"].(string)
	licenseID, _ := granted["license_id"].(string)
	expire := int64(granted["expire_at"].(float64))

	// 客户端侧：解包密钥 → 解密首块
	pub, err := unb64(wrapped)
	if err != nil {
		t.Fatal(err)
	}
	wrapKey := hkdfSHA256([]byte("k1-test-secret"),
		[]byte("wrap/m_vendor_1|1122334455|"+licenseID), []byte(fmt.Sprintf("%d", expire)), 32)
	contentKey, err := aesGCMOpen(wrapKey, pub, []byte("model-key|m_vendor_1|1122334455|"+licenseID))
	if err != nil {
		t.Fatalf("unwrap: %v", err)
	}
	if !bytes.Equal(contentKey, key) {
		t.Fatal("content key mismatch")
	}
	raw, _ := os.ReadFile(apom)
	headEnd := 19 + len("m_vendor_1")
	recLen := int(binary.LittleEndian.Uint32(raw[headEnd : headEnd+4]))
	rec := raw[headEnd+4 : headEnd+4+recLen]
	plain, err := openModelChunk(contentKey, "m_vendor_1", 0, rec)
	if err != nil || len(plain) != modelChunkSize {
		t.Fatalf("chunk decrypt: %v len=%d", err, len(plain))
	}
}

func TestModelContainerRoundTrip(t *testing.T) {
	dir := t.TempDir()
	src := filepath.Join(dir, "in.bin")
	payload := bytes.Repeat([]byte("abcdefgh"), 200000)
	if err := os.WriteFile(src, payload, 0o600); err != nil {
		t.Fatal(err)
	}
	key := bytes.Repeat([]byte{0x11}, 32)
	dst := filepath.Join(dir, "out.apom")
	sum, err := encryptModel(key, "m_test", src, dst)
	if err != nil || sum == "" {
		t.Fatalf("encrypt: %v", err)
	}
	raw, _ := os.ReadFile(dst)
	if string(raw[:4]) != modelMagic {
		t.Fatalf("bad magic")
	}
	if raw[4] != modelVersion {
		t.Fatalf("bad version %d", raw[4])
	}
	recLen := 12 + modelChunkSize + 16
	headEnd := 19 + len("m_test")
	prefix := int(binary.LittleEndian.Uint32(raw[headEnd : headEnd+4]))
	if prefix != recLen {
		t.Fatalf("record length %d want %d", prefix, recLen)
	}
	rec := raw[headEnd+4 : headEnd+4+recLen]
	plain, err := openModelChunk(key, "m_test", 0, rec)
	if err != nil || len(plain) != modelChunkSize {
		t.Fatalf("open chunk0: %v", err)
	}
	if !bytes.Equal(plain[:8], payload[:8]) {
		t.Fatal("chunk0 mismatch")
	}
	if _, err := openModelChunk(key, "m_other", 0, rec); err == nil {
		t.Fatal("AAD did not bind model id")
	}
}
