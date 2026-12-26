package main

import (
	"bytes"
	"crypto/subtle"
	"embed"
	"encoding/json"
	"fmt"
	"html/template"
	"net"
	"net/http"
	"net/url"
	"sort"
	"strconv"
	"strings"
	"time"
)

//go:embed web/*
var webFS embed.FS

var adminTmpl *template.Template

func initTemplates() {
	fm := template.FuncMap{
		"ts":          adminTime,
		"deadline":    adminDeadline,
		"label":       adminLabel,
		"punishState": adminPunishState,
		"scopeText":   adminScope,
		"persistText": adminPersist,
		"short":       short,
		"mb":          func(n int64) string { return fmt.Sprintf("%.1f MB", float64(n)/(1<<20)) },
		"pct": func(a, b int) int {
			if b == 0 {
				return 0
			}
			return a * 100 / b
		},
		"join": strings.Join,
		"yes": func(b bool) string {
			if b {
				return "是"
			}
			return "否"
		},
		"statusCls": func(s string) string { return "st-" + s },
	}
	adminTmpl = template.Must(template.New("").Funcs(fm).ParseFS(webFS, "web/*.gohtml"))
}

// adminIPAllowed 控制后台来源。空列表 = 不限制（配合反代白名单时使用）。
func (s *Server) adminIPAllowed(ip string) bool {
	if len(s.cfg.AdminAllow) == 0 {
		return true
	}
	parsed := net.ParseIP(ip)
	if parsed == nil {
		return false
	}
	for _, rule := range s.cfg.AdminAllow {
		rule = strings.TrimSpace(rule)
		if rule == "" {
			continue
		}
		if strings.Contains(rule, "/") {
			if _, cidr, err := net.ParseCIDR(rule); err == nil && cidr.Contains(parsed) {
				return true
			}
			continue
		}
		if allowed := net.ParseIP(rule); allowed != nil && allowed.Equal(parsed) {
			return true
		}
	}
	return false
}

// ------------------------------------------------------------ admin session --

type adminSession struct {
	ID      string
	Expires time.Time
}

var adminSessions = map[string]*adminSession{}

func (s *Server) adminOnly(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if !s.adminIPAllowed(clientIP(r)) {
			http.Error(w, "当前地址无权访问后台", http.StatusForbidden)
			return
		}
		c, err := r.Cookie("apoth_admin")
		if err != nil {
			http.Redirect(w, r, "/admin/login", http.StatusSeeOther)
			return
		}
		s.adminMu.Lock()
		sess, ok := adminSessions[c.Value]
		if ok && time.Now().After(sess.Expires) {
			delete(adminSessions, c.Value)
			ok = false
		}
		s.adminMu.Unlock()
		if !ok {
			http.Redirect(w, r, "/admin/login", http.StatusSeeOther)
			return
		}
		if r.Method == http.MethodPost {
			if !s.csrfOK(r) {
				http.Error(w, "页面校验已失效，请刷新后重试", http.StatusForbidden)
				return
			}
		}
		next(w, r)
	}
}

func (s *Server) csrfToken(r *http.Request) string {
	c, err := r.Cookie("apoth_admin")
	if err != nil {
		return ""
	}
	return hmacHex(s.cfg.AdminPass, []byte("csrf:"+c.Value))[:32]
}

func (s *Server) csrfOK(r *http.Request) bool {
	want := s.csrfToken(r)
	if want == "" {
		return false
	}
	got := r.FormValue("csrf")
	return subtle.ConstantTimeCompare([]byte(want), []byte(got)) == 1
}

func (s *Server) handleAdminLogin(w http.ResponseWriter, r *http.Request) {
	if !s.adminIPAllowed(clientIP(r)) {
		http.Error(w, "当前地址无权访问后台", http.StatusForbidden)
		return
	}
	if r.Method == http.MethodGet {
		s.render(w, r, "login", map[string]any{"Title": "登录"})
		return
	}
	if r.Method != http.MethodPost {
		http.Error(w, "不支持此请求方式", http.StatusMethodNotAllowed)
		return
	}
	if !s.rl.allow("admin-login:" + clientIP(r)) {
		http.Error(w, "尝试过于频繁，请稍后重试", http.StatusTooManyRequests)
		return
	}
	_ = r.ParseForm()
	user := strings.TrimSpace(r.FormValue("user"))
	pass := r.FormValue("pass")
	if user != s.cfg.AdminUser || !checkPassword(pass, s.cfg.AdminSalt, s.cfg.AdminPass) {
		s.render(w, r, "login", map[string]any{"Title": "登录", "Err": "账号或密码错误"})
		return
	}
	id, _ := randHex(24)
	s.adminMu.Lock()
	adminSessions[id] = &adminSession{ID: id, Expires: time.Now().Add(12 * time.Hour)}
	s.adminMu.Unlock()
	secure := !s.cfg.AdminCookieInsecure
	http.SetCookie(w, &http.Cookie{
		Name: "apoth_admin", Value: id, Path: "/", HttpOnly: true, Secure: secure,
		SameSite: http.SameSiteStrictMode, MaxAge: 12 * 3600,
	})
	_ = s.st.Write(func(d *Data) { audit(d, user, "admin.login", user, "", clientIP(r)) })
	http.Redirect(w, r, "/admin", http.StatusSeeOther)
}

func (s *Server) handleAdminLogout(w http.ResponseWriter, r *http.Request) {
	if c, err := r.Cookie("apoth_admin"); err == nil {
		s.adminMu.Lock()
		delete(adminSessions, c.Value)
		s.adminMu.Unlock()
	}
	http.SetCookie(w, &http.Cookie{Name: "apoth_admin", Value: "", Path: "/", MaxAge: -1})
	http.Redirect(w, r, "/admin/login", http.StatusSeeOther)
}

func (s *Server) flash(w http.ResponseWriter, r *http.Request, msg string, isErr bool) {
	back, err := url.Parse(r.Referer())
	if err != nil || back == nil || (back.Host != "" && back.Host != r.Host) || back.User != nil || back.Opaque != "" || (back.Path != "/admin" && !strings.HasPrefix(back.Path, "/admin/")) {
		back = &url.URL{Path: "/admin"}
	}
	key := "m"
	if isErr {
		key = "e"
	}
	query := back.Query()
	query.Del("m")
	query.Del("e")
	query.Set(key, msg)
	back.RawQuery = query.Encode()
	back.Scheme, back.Host, back.Fragment = "", "", ""
	back.RawPath = ""
	http.Redirect(w, r, back.String(), http.StatusSeeOther)
}

func (s *Server) render(w http.ResponseWriter, r *http.Request, page string, data map[string]any) {
	data["Page"] = page
	data["CSRF"] = s.csrfToken(r)
	data["Msg"] = r.URL.Query().Get("m")
	data["ErrMsg"] = r.URL.Query().Get("e")
	data["Admin"] = s.cfg.AdminUser
	data["PublicHost"] = s.cfg.PublicHost
	data["RenderedAt"] = now()
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	if page == "login" {
		if err := adminTmpl.ExecuteTemplate(w, "login", data); err != nil {
			http.Error(w, err.Error(), 500)
		}
		return
	}
	var buf bytes.Buffer
	if err := adminTmpl.ExecuteTemplate(&buf, page, data); err != nil {
		http.Error(w, err.Error(), 500)
		return
	}
	data["Content"] = template.HTML(buf.String())
	if err := adminTmpl.ExecuteTemplate(w, "layout", data); err != nil {
		http.Error(w, err.Error(), 500)
	}
}

func (s *Server) handleAdminCSS(w http.ResponseWriter, r *http.Request) {
	raw, err := webFS.ReadFile("web/admin.css")
	if err != nil {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Content-Type", "text/css; charset=utf-8")
	w.Header().Set("Cache-Control", "max-age=60")
	_, _ = w.Write(raw)
}

func atoiDefault(s string, def int) int {
	if v, err := strconv.Atoi(strings.TrimSpace(s)); err == nil {
		return v
	}
	return def
}

// ------------------------------------------------------------------- pages --

func (s *Server) handleAdminHome(w http.ResponseWriter, r *http.Request) {
	var data map[string]any
	at, window := now(), s.onlineWindow()
	s.st.Read(func(d *Data) {
		var online, activePunish, unacked int
		users := map[string]bool{}
		recent := []adminSessionRow{}
		for _, sess := range adminSessionRows(d, at, window) {
			if sess.State == "online" {
				online++
				users[sess.Username] = true
				if len(recent) < 8 {
					recent = append(recent, sess)
				}
			}
		}
		for _, p := range d.Punishments {
			if p.Active && (p.ExpireAt == 0 || p.ExpireAt > at) {
				activePunish++
				if p.AckAt == 0 {
					unacked++
				}
			}
		}
		data = map[string]any{
			"Title":          "概览",
			"Accounts":       len(d.Accounts),
			"Devices":        len(d.Devices),
			"Online":         online,
			"OnlineUsers":    len(users),
			"OnlineSessions": recent,
			"OnlineWindow":   window,
			"AutoRefresh":    true,
			"Builds":         len(d.Builds),
			"Models":         len(d.Models),
			"PunishActive":   activePunish,
			"PunishUnacked":  unacked,
			"Bans":           activeBanCount(d),
			"Telemetry":      len(d.Telemetry),
			"RecentAudit":    sortedAudit(d)[:minInt(12, len(d.Audit))],
			"RecentTel":      sortedTelemetry(d, 10),
			"Rules":          sortedRules(d),
		}
	})
	s.render(w, r, "home", data)
}

func (s *Server) handleAdminAccounts(w http.ResponseWriter, r *http.Request) {
	var data map[string]any
	query := strings.TrimSpace(r.URL.Query().Get("q"))
	status, presence := r.URL.Query().Get("status"), r.URL.Query().Get("presence")
	at, window := now(), s.onlineWindow()
	s.st.Read(func(d *Data) {
		data = map[string]any{
			"Title": "账号管理", "Accounts": accountRows(d, at, window, query, status, presence),
			"Total": len(d.Accounts), "Query": query, "Status": status, "Presence": presence,
		}
	})
	s.render(w, r, "accounts", data)
}

func (s *Server) handleAdminAccountCreate(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Redirect(w, r, "/admin/accounts", http.StatusSeeOther)
		return
	}
	_ = r.ParseForm()
	user := strings.ToLower(strings.TrimSpace(r.FormValue("username")))
	pass := r.FormValue("password")
	plan := strings.TrimSpace(r.FormValue("plan"))
	days := atoiDefault(r.FormValue("days"), 30)
	devices := atoiDefault(r.FormValue("devices"), 1)
	channel := strings.TrimSpace(r.FormValue("channel"))
	note := strings.TrimSpace(r.FormValue("note"))
	if len(user) < 3 || len(pass) < 8 {
		s.flash(w, r, "用户名至少 3 位，密码至少 8 位", true)
		return
	}
	if days < 0 || days > 36500 || devices < 1 || devices > 1000 {
		s.flash(w, r, "有效天数需为 0 至 36500 天，设备上限需为 1 至 1000", true)
		return
	}
	if plan == "" {
		plan = "month"
	}
	if channel == "" {
		channel = "any"
	}
	var errMsg string
	salt, _ := randHex(16)
	writeErr := s.st.Write(func(d *Data) {
		if _, ok := d.Accounts[user]; ok {
			errMsg = "账号已存在"
			return
		}
		expire := int64(0)
		if days > 0 {
			expire = now() + int64(days)*86400
		}
		d.Accounts[user] = &Account{
			Username: user, Salt: salt, PassHash: hashPassword(pass, salt), Plan: plan,
			ExpireAt: expire, MaxDevices: devices, Status: "active", Note: note,
			CreatedBy: s.cfg.AdminUser, CreatedAt: now(), BuildChannel: channel,
			MaxModelDays: 365,
		}
		audit(d, s.cfg.AdminUser, "account.create", user,
			fmt.Sprintf("plan=%s days=%d devices=%d channel=%s", plan, days, devices, channel), clientIP(r))
	})
	if writeErr != nil {
		s.flash(w, r, "账号保存失败，请检查服务端存储后重试", true)
		return
	}
	if errMsg != "" {
		s.flash(w, r, errMsg, true)
		return
	}
	s.flash(w, r, "已创建账号 "+user+"（密码请当面交付）", false)
}

func (s *Server) handleAdminAccountAction(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		w.Header().Set("Allow", http.MethodPost)
		http.Error(w, "请通过账号页面提交操作", http.StatusMethodNotAllowed)
		return
	}
	_ = r.ParseForm()
	user := strings.ToLower(strings.TrimSpace(r.FormValue("username")))
	op := r.FormValue("op")
	days := atoiDefault(r.FormValue("days"), 30)
	var msg string
	var failed bool
	if op == "extend" && (days <= 0 || days > 36500) {
		s.flash(w, r, "延期天数应为 1 至 36500 天", true)
		return
	}
	err := s.st.Write(func(d *Data) {
		acc := d.Accounts[user]
		if acc == nil {
			msg = "账号不存在"
			failed = true
			return
		}
		switch op {
		case "freeze":
			acc.Status = "frozen"
		case "activate":
			acc.Status = "active"
		case "ban":
			acc.Status = "banned"
			for _, sess := range d.Sessions {
				if sess.Username == user {
					sess.Revoked = true
				}
			}
		case "kick":
			n := 0
			for _, sess := range d.Sessions {
				if sess.Username == user && !sess.Revoked && sess.ExpireAt > now() {
					sess.Revoked = true
					n++
				}
			}
			msg = fmt.Sprintf("已注销 %s 的 %d 个有效会话，客户端下次复核时退出", user, n)
		case "extend":
			base := acc.ExpireAt
			if base < now() {
				base = now()
			}
			if acc.ExpireAt == 0 {
				msg = "该账号是永久卡，无需延期"
				return
			}
			acc.ExpireAt = base + int64(days)*86400
		case "resetpass":
			newPass, _ := randPassword()
			salt, _ := randHex(16)
			acc.Salt, acc.PassHash, acc.MustChange = salt, hashPassword(newPass, salt), true
			for _, sess := range d.Sessions {
				if sess.Username == user {
					sess.Revoked = true
				}
			}
			msg = "新密码：" + newPass + "（已强制下次登录修改）"
		case "unban":
			n := clearBansForAccount(d, user)
			msg = "已解除该账号的封禁与惩罚（" + strconv.Itoa(n) + " 项）"
		case "unbind":
			for k, dev := range d.Devices {
				if dev.Username == user {
					dev.Status = "released"
					_ = k
				}
			}
		case "pin":
			acc.PinnedBuild = strings.TrimSpace(r.FormValue("version"))
		default:
			msg, failed = "不支持的账号操作", true
			return
		}
		audit(d, s.cfg.AdminUser, "account."+op, user, "", clientIP(r))
	})
	if err != nil {
		s.flash(w, r, "保存失败，请检查服务端存储后重试", true)
		return
	}
	if msg == "" {
		msg = adminActionMessage(op)
	}
	s.flash(w, r, msg, failed)
}

func (s *Server) handleAdminBuilds(w http.ResponseWriter, r *http.Request) {
	var data map[string]any
	s.st.Read(func(d *Data) {
		data = map[string]any{
			"Title":  "版本下发",
			"Builds": sortedBuilds(d),
		}
	})
	s.render(w, r, "builds", data)
}

func (s *Server) handleAdminRules(w http.ResponseWriter, r *http.Request) {
	var data map[string]any
	s.st.Read(func(d *Data) {
		data = map[string]any{"Title": "惩罚规则", "Rules": sortedRules(d)}
	})
	s.render(w, r, "rules", data)
}

func (s *Server) handleAdminRuleCreate(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Redirect(w, r, "/admin/rules", http.StatusSeeOther)
		return
	}
	_ = r.ParseForm()
	name := strings.TrimSpace(r.FormValue("name"))
	event := strings.TrimSpace(r.FormValue("event"))
	if event == "" {
		event = "*"
	}
	r2 := &Rule{
		Name: name, Event: event,
		CountGTE:    atoiDefault(r.FormValue("count"), 1),
		WindowSec:   atoiDefault(r.FormValue("window"), 86400),
		MinSeverity: atoiDefault(r.FormValue("severity"), 0),
		CooldownSec: atoiDefault(r.FormValue("cooldown"), 600),
		Enabled:     r.FormValue("enabled") == "on",
		DryRun:      r.FormValue("dry_run") == "on",
	}
	actionType := r.FormValue("action")
	switch actionType {
	case "ban":
		r2.Actions = []RuleAction{{Type: "ban", Scope: firstNonEmpty(r.FormValue("scope"), "hwid"),
			Level: atoiDefault(r.FormValue("level"), 3),
			TTL:   atoiDefault(r.FormValue("ttl"), 0), Reason: firstNonEmpty(r.FormValue("reason"), name)}}
	case "punish":
		r2.Actions = []RuleAction{{Type: "punish", Preset: firstNonEmpty(r.FormValue("preset"), "net-hang"),
			TTL: atoiDefault(r.FormValue("ttl"), 72), Reason: firstNonEmpty(r.FormValue("reason"), name)}}
	case "degrade":
		r2.Actions = []RuleAction{{Type: "degrade", Message: firstNonEmpty(r.FormValue("module"), "all"),
			TTL: atoiDefault(r.FormValue("ttl"), 24), Reason: name}}
	case "revoke":
		r2.Actions = []RuleAction{{Type: "revoke", Reason: name}}
	case "freeze":
		r2.Actions = []RuleAction{{Type: "freeze", Reason: name}}
	default:
		r2.Actions = []RuleAction{{Type: "notify", Message: actionType, Reason: name}}
	}
	_ = s.st.Write(func(d *Data) {
		r2.ID = d.nextID("r")
		r2.CreatedAt = now()
		d.Rules[r2.ID] = r2
		audit(d, s.cfg.AdminUser, "rule.create", r2.ID, r2.Name, clientIP(r))
	})
	s.flash(w, r, "规则已创建："+r2.Name, false)
}

func (s *Server) handleAdminRuleAction(w http.ResponseWriter, r *http.Request) {
	_ = r.ParseForm()
	id := r.FormValue("id")
	op := r.FormValue("op")
	_ = s.st.Write(func(d *Data) {
		rule := d.Rules[id]
		if rule == nil {
			return
		}
		switch op {
		case "enable":
			rule.Enabled = true
		case "disable":
			rule.Enabled = false
		case "dry":
			rule.DryRun = true
		case "live":
			rule.DryRun = false
		case "delete":
			delete(d.Rules, id)
		}
		audit(d, s.cfg.AdminUser, "rule."+op, id, rule.Name, clientIP(r))
	})
	http.Redirect(w, r, "/admin/rules", http.StatusSeeOther)
}

func (s *Server) handleAdminTelemetry(w http.ResponseWriter, r *http.Request) {
	var data map[string]any
	s.st.Read(func(d *Data) {
		data = map[string]any{"Title": "遥测上报", "Events": sortedTelemetry(d, 200)}
	})
	s.render(w, r, "telemetry", data)
}

func (s *Server) handleAdminPunish(w http.ResponseWriter, r *http.Request) {
	var data map[string]any
	s.st.Read(func(d *Data) {
		list := make([]*Punishment, 0, len(d.Punishments))
		for _, p := range d.Punishments {
			list = append(list, p)
		}
		sort.Slice(list, func(i, j int) bool { return list[i].IssuedAt > list[j].IssuedAt })
		data = map[string]any{
			"Title":    "网络指令与回执记录",
			"Punish":   list,
			"Accounts": sortedAccounts(d),
		}
	})
	s.render(w, r, "punish", data)
}

func (s *Server) handleAdminPunishIssue(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Redirect(w, r, "/admin/punish", http.StatusSeeOther)
		return
	}
	_ = r.ParseForm()
	user := strings.ToLower(strings.TrimSpace(r.FormValue("username")))
	hwid := strings.TrimSpace(r.FormValue("hwid"))
	preset := firstNonEmpty(r.FormValue("preset"), "net-hang")
	ttl := atoiDefault(r.FormValue("ttl"), 72)
	reason := strings.TrimSpace(r.FormValue("reason"))
	var errMsg string
	var port int
	_ = s.st.Write(func(d *Data) {
		acc := d.Accounts[user]
		if acc == nil {
			errMsg = "账号不存在"
			return
		}
		if hwid == "" {
			for _, dev := range d.Devices {
				if dev.Username == user && dev.Status == "active" {
					hwid = dev.HWID
					break
				}
			}
		}
		if hwid == "" {
			errMsg = "该账号还没有绑定设备，请手工填写 HWID"
			return
		}
		p := s.createPunishment(d, user, hwid, preset, ttl, reason, s.cfg.AdminUser, "admin-issue")
		port = p.Port
		audit(d, s.cfg.AdminUser, "punish.issue", user,
			fmt.Sprintf("%s port=%d ttl=%dh", preset, port, ttl), clientIP(r))
	})
	if errMsg != "" {
		s.flash(w, r, errMsg, true)
		return
	}
	s.flash(w, r, fmt.Sprintf("已创建 %s 的 %s 指令记录，等待客户端回执；创建记录不代表执行成功。", user, preset), false)
}

func (s *Server) handleAdminPunishRelease(w http.ResponseWriter, r *http.Request) {
	_ = r.ParseForm()
	id := r.FormValue("id")
	var ok bool
	_ = s.st.Write(func(d *Data) {
		if s.releasePunishment(d, id, s.cfg.AdminUser) != nil {
			ok = true
			audit(d, s.cfg.AdminUser, "punish.release", id, "", clientIP(r))
		}
	})
	if !ok {
		s.flash(w, r, "该指令不存在或已释放", true)
		return
	}
	s.flash(w, r, "已登记解除；客户端是否恢复仍需回执与实际验证。", false)
}

func (s *Server) handleAdminAudit(w http.ResponseWriter, r *http.Request) {
	var data map[string]any
	s.st.Read(func(d *Data) {
		data = map[string]any{"Title": "审计", "Audit": sortedAudit(d)}
	})
	s.render(w, r, "audit", data)
}

// ------------------------------------------------------------------ helpers --

func activeBanCount(d *Data) int {
	n := 0
	for _, b := range d.Bans {
		if b.Active && (b.Until == 0 || b.Until > now()) {
			n++
		}
	}
	return n
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func firstNonEmpty(v ...string) string {
	for _, s := range v {
		if strings.TrimSpace(s) != "" {
			return s
		}
	}
	return ""
}

// jsonPretty is used by a couple of admin views.
func jsonPretty(v any) string {
	raw, _ := json.MarshalIndent(v, "", "  ")
	return string(raw)
}
