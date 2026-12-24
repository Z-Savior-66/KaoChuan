package main

import (
	"io"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"
)

func TestAdminPresenceRequiresRecentHeartbeatAndUsableAuthorization(t *testing.T) {
	at := now()
	for _, tc := range []struct {
		name, want string
		change     func(*Data, *Session)
	}{
		{"recent", "online", func(d *Data, s *Session) {}},
		{"window boundary", "online", func(d *Data, s *Session) { s.LastBeat = at - 600 }},
		{"stale", "stale", func(d *Data, s *Session) { s.LastBeat = at - 601 }},
		{"missing heartbeat", "stale", func(d *Data, s *Session) { s.LastBeat = 0 }},
		{"future heartbeat", "stale", func(d *Data, s *Session) { s.LastBeat = at + 120 }},
		{"revoked", "offline", func(d *Data, s *Session) { s.Revoked = true }},
		{"expired session", "offline", func(d *Data, s *Session) { s.ExpireAt = at }},
		{"frozen", "restricted", func(d *Data, s *Session) { d.Accounts["alice"].Status = "frozen" }},
		{"expired account", "restricted", func(d *Data, s *Session) { d.Accounts["alice"].ExpireAt = at }},
		{"missing account", "restricted", func(d *Data, s *Session) { delete(d.Accounts, "alice") }},
		{"device ban", "restricted", func(d *Data, s *Session) {
			d.Bans["b"] = &Ban{Scope: "hwid", Value: s.HWID, Active: true}
		}},
		{"expired ban", "online", func(d *Data, s *Session) {
			d.Bans["b"] = &Ban{Scope: "hwid", Value: s.HWID, Active: true, Until: at - 1}
		}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			d := emptyData()
			d.Accounts["alice"] = &Account{Username: "alice", Status: "active"}
			sess := &Session{Username: "alice", HWID: "device-a", LastBeat: at, ExpireAt: at + 900}
			tc.change(d, sess)
			if got := adminSessionState(d, sess, at, 600); got != tc.want {
				t.Fatalf("state=%q, want %q", got, tc.want)
			}
		})
	}
}

func adminUIGet(t *testing.T, c *http.Client, base, path string) string {
	t.Helper()
	resp, err := c.Get(base + path)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	raw, err := io.ReadAll(resp.Body)
	if err != nil {
		t.Fatal(err)
	}
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("%s: status %d: %s", path, resp.StatusCode, raw)
	}
	if resp.Header.Get("Cache-Control") != "no-store" {
		t.Fatal("admin data must not be cached")
	}
	return string(raw)
}

func TestAdminSearchPresenceAndAccountCounts(t *testing.T) {
	s, ts := newTestServer(t)
	c, _ := adminClient(t, ts.URL)
	at := now()
	if err := s.st.Write(func(d *Data) {
		d.Accounts["alice"] = &Account{Username: "alice", Status: "active", Plan: "month", BuildChannel: "stable", Note: "测试客户", MaxDevices: 2}
		d.Accounts["bob"] = &Account{Username: "bob", Status: "active", ExpireAt: at - 1}
		d.Devices["alice|machine-a"] = &Device{Username: "alice", HWID: "machine-a", LastIP: "192.0.2.12", Status: "active"}
		d.Sessions["secret-token-a"] = &Session{ID: "secret-token-a", Username: "alice", HWID: "machine-a", IP: "192.0.2.12", LastBeat: at, ExpireAt: at + 900}
		d.Sessions["secret-token-b"] = &Session{ID: "secret-token-b", Username: "alice", HWID: "machine-b", LastBeat: at - 30, ExpireAt: at + 900}
		d.Sessions["secret-token-c"] = &Session{ID: "secret-token-c", Username: "bob", LastBeat: at, ExpireAt: at + 900}
	}); err != nil {
		t.Fatal(err)
	}
	for _, query := range []string{"ALICE", "测试客户", "machine-a", "192.0.2.12"} {
		body := adminUIGet(t, c, ts.URL, "/admin/accounts?q="+url.QueryEscape(query)+"&presence=online")
		for _, want := range []string{"alice", "月卡", "稳定版", "在线 · 2", "1 / 2"} {
			if !strings.Contains(body, want) {
				t.Fatalf("search %q missing %q", query, want)
			}
		}
		if strings.Contains(body, "<b>bob</b>") {
			t.Fatal("filtered account leaked into result")
		}
	}
	body := adminUIGet(t, c, ts.URL, "/admin/accounts?status=expired")
	if !strings.Contains(body, "<b>bob</b>") || strings.Contains(body, "<b>alice</b>") {
		t.Fatal("expiry filter incorrect")
	}
	body = adminUIGet(t, c, ts.URL, "/admin/online")
	if !strings.Contains(body, "<span>在线账号</span><b>1</b>") || !strings.Contains(body, "<span>在线会话</span><b>2</b>") {
		t.Fatal("users and sessions must be counted separately")
	}
	if strings.Contains(body, "secret-token") {
		t.Fatal("bearer session token exposed in HTML")
	}
	body = adminUIGet(t, c, ts.URL, "/admin/online?state=restricted")
	if !strings.Contains(body, ">bob</a>") || strings.Contains(body, ">alice</a>") {
		t.Fatal("session state filter incorrect")
	}
	body = adminUIGet(t, c, ts.URL, "/admin/accounts?q="+url.QueryEscape(`<script>alert(1)</script>`))
	if strings.Contains(body, `<script>alert(1)</script>`) || !strings.Contains(body, "没有符合条件的账号") {
		t.Fatal("search must be escaped with a useful empty state")
	}
}

func TestAdminKickIsPostOnlyCSRFProtectedAndScopedToAccount(t *testing.T) {
	s, ts := newTestServer(t)
	c, sid := adminClient(t, ts.URL)
	at := now()
	_ = s.st.Write(func(d *Data) {
		for _, user := range []string{"alice", "bob"} {
			d.Accounts[user] = &Account{Username: user, Status: "active"}
		}
		for _, id := range []string{"a1", "a2", "b1"} {
			user := "alice"
			if id == "b1" {
				user = "bob"
			}
			d.Sessions[id] = &Session{ID: id, Username: user, LastBeat: at, ExpireAt: at + 900}
		}
	})
	resp, err := c.Get(ts.URL + "/admin/accounts/action?username=alice&op=kick")
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if resp.StatusCode != http.StatusMethodNotAllowed {
		t.Fatalf("GET: %d", resp.StatusCode)
	}
	resp, err = c.PostForm(ts.URL+"/admin/accounts/action", url.Values{"username": {"alice"}, "op": {"kick"}})
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("missing CSRF: %d", resp.StatusCode)
	}
	s.st.Read(func(d *Data) {
		if d.Sessions["a1"].Revoked {
			t.Fatal("unauthorized operation changed session")
		}
	})
	adminPost(t, c, ts.URL, sid, "/admin/accounts/action", url.Values{"username": {"alice"}, "op": {"kick"}})
	s.st.Read(func(d *Data) {
		if !d.Sessions["a1"].Revoked || !d.Sessions["a2"].Revoked || d.Sessions["b1"].Revoked {
			t.Fatal("kick must affect only all sessions of the chosen account")
		}
		found := false
		for _, a := range d.Audit {
			if a.Action == "account.kick" && a.Target == "alice" {
				found = true
			}
		}
		if !found {
			t.Fatal("kick missing audit trail")
		}
	})
	req := httptest.NewRequest(http.MethodPost, "/v1/auth/heartbeat", nil)
	req.Header.Set("X-Session", "a1")
	if _, _, err := s.clientAuth(req); err == nil {
		t.Fatal("kicked session remains authorized")
	}
}

func TestAdminReceiptViewDoesNotClaimExecutionOrMutateRecords(t *testing.T) {
	s, ts := newTestServer(t)
	c, _ := adminClient(t, ts.URL)
	at := now()
	_ = s.st.Write(func(d *Data) {
		d.Punishments["pending"] = &Punishment{ID: "pending", Active: true, IssuedAt: at, Reason: "测试记录原因"}
		d.Punishments["receipt"] = &Punishment{ID: "receipt", Active: true, AckAt: at, AckDetail: "error: <script>unsafe()</script>", IssuedAt: at}
		d.Punishments["expired"] = &Punishment{ID: "expired", Active: true, ExpireAt: at - 1, IssuedAt: at}
		d.Punishments["released"] = &Punishment{ID: "released", Released: at, AckDetail: "released", IssuedAt: at}
	})
	body := adminUIGet(t, c, ts.URL, "/admin/punish")
	for _, want := range []string{"等待回执", "已收到回执（效果未验证）", "已到期（恢复未确认）", "已收到恢复回执（待验证）", "查看记录详情", "测试记录原因"} {
		if !strings.Contains(body, want) {
			t.Fatalf("missing %q", want)
		}
	}
	if strings.Contains(body, ">生效</span>") || strings.Contains(body, "<script>unsafe()") || strings.Contains(body, "≤5 分钟") {
		t.Fatal("misleading status or unescaped receipt")
	}
	s.st.Read(func(d *Data) {
		if !d.Punishments["expired"].Active || d.Punishments["expired"].Released != 0 {
			t.Fatal("read-only view mutated an expired record")
		}
	})
}

func TestAdminMissingTimesAndSafeFlashRedirects(t *testing.T) {
	if adminTime(0) != "—" || adminDeadline(0) != "长期有效" || adminTime(1) != "1970-01-01 08:00:01" {
		t.Fatal("timestamp and expiry semantics or timezone incorrect")
	}
	s := &Server{}
	for _, ref := range []string{"https://evil.example/admin/accounts", "//evil.example/admin", "http://example.com/admin/accounts?q=alice&m=old&e=old"} {
		r := httptest.NewRequest(http.MethodPost, "http://example.com/admin/accounts/action", nil)
		r.Header.Set("Referer", ref)
		w := httptest.NewRecorder()
		s.flash(w, r, "已完成", false)
		u, err := url.Parse(w.Header().Get("Location"))
		if err != nil || u.Host != "" || u.Scheme != "" || !strings.HasPrefix(u.Path, "/admin") {
			t.Fatal("flash redirected outside admin")
		}
		if u.Query().Get("e") != "" || len(u.Query()["m"]) != 1 || u.Query().Get("m") != "已完成" {
			t.Fatal("stale flash messages accumulated")
		}
		if strings.Contains(ref, "example.com/admin/accounts") && u.Query().Get("q") != "alice" {
			t.Fatal("search filters lost after action")
		}
	}
}
