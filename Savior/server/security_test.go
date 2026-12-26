package main

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"math/big"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"testing"
)

func TestResponseSignatureCoversEnvelopeMetadata(t *testing.T) {
	priv, pub, err := newResponseKey()
	if err != nil {
		t.Fatal(err)
	}
	if err = setResponseKey(priv); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { respMu.Lock(); respKey = nil; respMu.Unlock() })
	env, err := signBody("secret", map[string]any{"ok": true})
	if err != nil {
		t.Fatal(err)
	}
	raw, _ := hex.DecodeString(pub)
	x, y := elliptic.Unmarshal(elliptic.P256(), raw)
	key := ecdsa.PublicKey{Curve: elliptic.P256(), X: x, Y: y}
	sig, err := unb64(env.Sig2)
	if err != nil || len(sig) != 64 {
		t.Fatal("bad signature")
	}
	verify := func(ts int64) bool {
		sum := sha256.Sum256(macInput(env.V, ts, env.Nonce, env.Body))
		return ecdsa.Verify(&key, sum[:], new(big.Int).SetBytes(sig[:32]), new(big.Int).SetBytes(sig[32:]))
	}
	if !verify(env.TS) || verify(env.TS+1) {
		t.Fatal("metadata signature not enforced")
	}
}

func TestDirectClientIPIgnoresForwardedHeader(t *testing.T) {
	r := httptest.NewRequest("GET", "/admin", nil)
	r.RemoteAddr = "198.51.100.20:1234"
	r.Header.Set("X-Forwarded-For", "127.0.0.1")
	if got := clientIP(r); got != "198.51.100.20" {
		t.Fatalf("unexpected IP %q", got)
	}
}

func TestDeniedBuildDownloadAndRevokedModel(t *testing.T) {
	s, ts := newTestServer(t)
	ac, admin := adminClient(t, ts.URL)
	createAccount(t, ac, ts.URL, admin, "security_user", "security-pass-1")
	session, _ := login(t, ts.URL, "security_user", "security-pass-1", "device1")
	if !strings.HasPrefix(session, "s_") || len(session) != 66 {
		t.Fatalf("weak session format: %q", session)
	}
	err := s.st.Write(func(d *Data) {
		d.Accounts["security_user"].BuildChannel = "stable"
		d.Builds["private"] = &Build{ID: "private", Version: "secret", Channel: "beta", Status: "active"}
		d.Models["disabled"] = &Model{ID: "disabled", Status: "retired"}
		d.ModelLic["lic"] = &ModelLicense{ID: "lic", ModelID: "disabled", Username: "security_user", Status: "active", ExpireAt: now() + 3600}
	})
	if err != nil {
		t.Fatal(err)
	}
	req, _ := http.NewRequest("GET", ts.URL+"/v1/version/download?id=private", nil)
	req.Header.Set("X-Session", session)
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if resp.StatusCode != 403 {
		t.Fatalf("download status %d", resp.StatusCode)
	}
	result := signedCall(t, ts.URL, "/v1/model/key", "k1-test-secret", map[string]any{"model_id": "disabled"}, session)
	if result["code"] != "NOT_FOUND" {
		t.Fatalf("disabled model response %v", result)
	}
}

func TestVendorCannotReplaceModel(t *testing.T) {
	s, ts := newTestServer(t)
	token := strings.Repeat("a", 64)
	s.cfg.VendorKeys = map[string]string{"vendor_a": vendorTokenHash(token)}
	payload := map[string]any{"model": map[string]any{"id": "shared", "name": "x", "key": strings.Repeat("ab", 32), "sha256": strings.Repeat("ab", 32)}}
	raw, _ := json.Marshal(payload)
	call := func() int {
		req, _ := http.NewRequest("POST", ts.URL+"/v1/vendor/register", bytes.NewReader(raw))
		req.Header.Set("X-Vendor-ID", "vendor_a")
		req.Header.Set("X-Vendor-Token", token)
		r, e := http.DefaultClient.Do(req)
		if e != nil {
			t.Fatal(e)
		}
		defer r.Body.Close()
		return r.StatusCode
	}
	if got := call(); got != 200 {
		t.Fatalf("first status %d", got)
	}
	if got := call(); got != 409 {
		t.Fatalf("second status %d", got)
	}
}

func TestAdminLoginHonorsWhitelist(t *testing.T) {
	s, ts := newTestServer(t)
	s.cfg.AdminAllow = []string{"192.0.2.1"}
	req, _ := http.NewRequest("POST", ts.URL+"/admin/login", strings.NewReader(url.Values{"user": {"yg"}, "pass": {"admin-pass-123"}}.Encode()))
	req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	req.Header.Set("X-Forwarded-For", "192.0.2.1")
	r, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	defer r.Body.Close()
	if r.StatusCode != 403 {
		t.Fatalf("status %d", r.StatusCode)
	}
}

func TestVendorIsolationAndLegacyTokenDisabled(t *testing.T) {
	s, ts := newTestServer(t)
	a, b := strings.Repeat("a", 64), strings.Repeat("b", 64)
	s.cfg.VendorKeys = map[string]string{"vendor_a": vendorTokenHash(a), "vendor_b": vendorTokenHash(b)}
	s.cfg.VendorToken = "legacy-global"
	if err := s.st.Write(func(d *Data) { d.Accounts["customer"] = &Account{Username: "customer", Status: "active"} }); err != nil {
		t.Fatal(err)
	}
	call := func(path, id, token string, payload any) int {
		s.rl = newRateLimiter()
		raw, _ := json.Marshal(payload)
		req, _ := http.NewRequest("POST", ts.URL+path, bytes.NewReader(raw))
		req.Header.Set("X-Vendor-ID", id)
		req.Header.Set("X-Vendor-Token", token)
		resp, err := http.DefaultClient.Do(req)
		if err != nil {
			t.Fatal(err)
		}
		defer resp.Body.Close()
		return resp.StatusCode
	}
	reg := map[string]any{"model": map[string]any{"id": "model_a", "name": "A", "key": strings.Repeat("ab", 32), "sha256": strings.Repeat("cd", 32)}}
	if got := call("/v1/vendor/register", "vendor_a", a, reg); got != 200 {
		t.Fatalf("register %d", got)
	}
	grant := map[string]any{"model_id": "model_a", "licenses": []map[string]any{{"username": "customer", "days": 30}}}
	if got := call("/v1/vendor/grant", "vendor_b", b, grant); got != 403 {
		t.Fatalf("cross-vendor grant %d", got)
	}
	if got := call("/v1/vendor/grant", "vendor_a", "legacy-global", grant); got != 403 {
		t.Fatalf("legacy token accepted %d", got)
	}
	if got := call("/v1/vendor/grant", "vendor_a", a, grant); got != 200 {
		t.Fatalf("owner grant %d", got)
	}
	invalid := map[string]any{"model_id": "model_a", "licenses": []map[string]any{{"username": "customer", "days": 30}, {"username": "unknown", "days": 30}}}
	if got := call("/v1/vendor/grant", "vendor_a", a, invalid); got != 403 {
		t.Fatalf("invalid batch %d", got)
	}
	s.st.Read(func(d *Data) {
		if len(d.ModelLic) != 1 {
			t.Errorf("invalid or cross-vendor batch wrote licenses: %d", len(d.ModelLic))
		}
		if d.Models["model_a"].OwnerVendor != "vendor_a" {
			t.Error("wrong model owner")
		}
	})
	// Migrated models without an explicitly assigned owner cannot be claimed by an API caller.
	_ = s.st.Write(func(d *Data) { d.Models["old"] = &Model{ID: "old", Status: "active"} })
	grant["model_id"] = "old"
	if got := call("/v1/vendor/grant", "vendor_a", a, grant); got != 403 {
		t.Fatalf("unowned model %d", got)
	}
}

func TestAdminVendorTokenNeverInRedirectAndIDRemainsReserved(t *testing.T) {
	s, ts := newTestServer(t)
	client, sid := adminClient(t, ts.URL)
	send := func(op string) (*http.Response, []byte) {
		form := url.Values{"op": {op}, "id": {"studio_a"}, "csrf": {csrfFor(t, client, ts.URL, sid)}}
		req, _ := http.NewRequest("POST", ts.URL+"/admin/vendors/action", strings.NewReader(form.Encode()))
		req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
		req.Header.Set("Referer", ts.URL+"/admin/vendors")
		resp, err := client.Do(req)
		if err != nil {
			t.Fatal(err)
		}
		body, _ := io.ReadAll(resp.Body)
		resp.Body.Close()
		return resp, body
	}
	response, body := send("add")
	token := regexp.MustCompile(`\b[a-f0-9]{64}\b`).FindString(string(body))
	if response.StatusCode != 200 || token == "" || response.Header.Get("Location") != "" || response.Header.Get("Cache-Control") != "no-store" {
		t.Fatalf("unsafe token response: status %d", response.StatusCode)
	}
	s.st.Read(func(d *Data) {})
	if expected, _ := s.vendorHash("studio_a"); expected != vendorTokenHash(token) {
		t.Fatal("wrong token persisted")
	}
	response, _ = send("remove")
	if response.StatusCode != 303 {
		t.Fatalf("remove %d", response.StatusCode)
	}
	hash, exists := s.vendorHash("studio_a")
	if !exists || hash != "" {
		t.Fatal("revoked identity was not reserved")
	}
	response, body = send("add")
	if response.StatusCode != 303 || regexp.MustCompile(`\b[a-f0-9]{64}\b`).Match(body) {
		t.Fatal("reserved ID was reused")
	}
}

func TestSettingsRejectShortSessionAndUnsafeRotation(t *testing.T) {
	s, ts := newTestServer(t)
	client, sid := adminClient(t, ts.URL)
	priv, pub, err := newResponseKey()
	if err != nil {
		t.Fatal(err)
	}
	s.cfg.RespPriv = priv
	s.cfg.RespPub = pub
	send := func(form url.Values) {
		form.Set("csrf", csrfFor(t, client, ts.URL, sid))
		resp, err := client.PostForm(ts.URL+"/admin/settings/action", form)
		if err != nil {
			t.Fatal(err)
		}
		resp.Body.Close()
	}
	send(url.Values{"op": {"policy"}, "ttl": {"24"}, "session": {"60"}})
	if s.cfg.SessionTTL < 600 {
		t.Fatal("short session accepted")
	}
	send(url.Values{"op": {"regen_resp"}})
	if s.cfg.RespPriv != priv || s.cfg.RespPub != pub {
		t.Fatal("unsafe rotation succeeded")
	}
	send(url.Values{"op": {"policy"}, "ttl": {"24"}, "session": {"900"}, "heartbeat": {"30"}, "offline": {"999"}})
	if s.cfg.Heartbeat != 300 || s.cfg.OfflineSec != 0 {
		t.Fatal("unsupported policy accepted")
	}
}

func TestConcurrentVendorChangesAndModelPage(t *testing.T) {
	_, ts := newTestServer(t)
	client, sid := adminClient(t, ts.URL)
	csrf := csrfFor(t, client, ts.URL, sid)
	var wg sync.WaitGroup
	failures := make(chan string, 40)
	for i := 0; i < 20; i++ {
		wg.Add(2)
		go func(n int) {
			defer wg.Done()
			form := url.Values{"op": {"add"}, "id": {fmt.Sprintf("vendor_%d", n)}, "csrf": {csrf}}
			r, e := client.PostForm(ts.URL+"/admin/vendors/action", form)
			if e != nil {
				failures <- e.Error()
				return
			}
			r.Body.Close()
			if r.StatusCode != 200 {
				failures <- fmt.Sprintf("vendor status %d", r.StatusCode)
			}
		}(i)
		go func() {
			defer wg.Done()
			r, e := client.Get(ts.URL + "/admin/models")
			if e != nil {
				failures <- e.Error()
				return
			}
			r.Body.Close()
			if r.StatusCode != 200 {
				failures <- fmt.Sprintf("models status %d", r.StatusCode)
			}
		}()
	}
	wg.Wait()
	close(failures)
	for msg := range failures {
		t.Error(msg)
	}
}

func TestChangingAdminPasswordInvalidatesSessions(t *testing.T) {
	_, ts := newTestServer(t)
	c, sid := adminClient(t, ts.URL)
	form := url.Values{"op": {"password"}, "old": {"admin-pass-123"}, "new": {"replacement-pass-123"}, "csrf": {csrfFor(t, c, ts.URL, sid)}}
	r, err := c.PostForm(ts.URL+"/admin/settings/action", form)
	if err != nil {
		t.Fatal(err)
	}
	r.Body.Close()
	req, _ := http.NewRequest("GET", ts.URL+"/admin", nil)
	req.AddCookie(&http.Cookie{Name: "apoth_admin", Value: sid})
	r, err = http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	defer r.Body.Close()
	if r.Request.URL.Path != "/admin/login" {
		t.Fatal("old admin session remains valid")
	}
}

func TestEnsureTLSNeverOverwritesPartialPair(t *testing.T) {
	dir := t.TempDir()
	cert := filepath.Join(dir, "cert.pem")
	key := filepath.Join(dir, "key.pem")
	original := []byte("existing certificate sentinel")
	if err := os.WriteFile(cert, original, 0600); err != nil {
		t.Fatal(err)
	}
	cfg := defaultConfig()
	cfg.TLSCert = cert
	cfg.TLSKey = key
	if _, _, err := ensureTLS(cfg); err == nil {
		t.Fatal("partial TLS pair accepted")
	}
	got, err := os.ReadFile(cert)
	if err != nil || !bytes.Equal(got, original) {
		t.Fatal("existing certificate changed")
	}
	if _, err := os.Stat(key); !os.IsNotExist(err) {
		t.Fatal("missing key was generated")
	}
}
func TestEnsureTLSDoesNotCreateMissingExplicitPair(t *testing.T) {
	dir := t.TempDir()
	cfg := defaultConfig()
	cfg.TLSCert = filepath.Join(dir, "cert.pem")
	cfg.TLSKey = filepath.Join(dir, "key.pem")
	if _, _, err := ensureTLS(cfg); err == nil {
		t.Fatal("missing configured files accepted")
	}
	if _, err := os.Stat(cfg.TLSCert); !os.IsNotExist(err) {
		t.Fatal("unexpected certificate")
	}
}

func TestTLSSelfSignPreservesExistingKey(t *testing.T) {
	dir := t.TempDir()
	key := filepath.Join(dir, "key.pem")
	original := []byte("existing key sentinel")
	if err := os.WriteFile(key, original, 0600); err != nil {
		t.Fatal(err)
	}
	if result := runTLSSelfSign([]string{"-host", "localhost", "-out", dir}); result == 0 {
		t.Fatal("existing key was accepted")
	}
	got, err := os.ReadFile(key)
	if err != nil || !bytes.Equal(got, original) {
		t.Fatal("existing key changed")
	}
	if _, err = os.Stat(filepath.Join(dir, "cert.pem")); !os.IsNotExist(err) {
		t.Fatal("partial certificate left behind")
	}
}
