package main

import (
	"net/http"
	"strconv"
)

// 系统设置：把只能在命令行做的事搬到后台
//   - 改管理员口令（对应以前的 -reset-admin，但不用停服务）
//   - 运行参数：模型密钥有效期 / 心跳 / 会话 / 离线宽限
//   - 响应签名密钥（对应 -regen-resp），并显示公钥给客户端配置
func (s *Server) handleAdminSettings(w http.ResponseWriter, r *http.Request) {
	s.vendorMu.RLock()
	vendors := len(s.cfg.VendorKeys)
	s.vendorMu.RUnlock()
	data := map[string]any{
		"Title":       "设置",
		"Listen":      s.cfg.Listen,
		"PublicHost":  s.cfg.PublicHost,
		"KeyTTL":      s.cfg.ModelKeyTTLH,
		"Heartbeat":   s.cfg.Heartbeat,
		"SessionTTL":  s.cfg.SessionTTL,
		"Offline":     s.cfg.OfflineSec,
		"RespPub":     s.cfg.RespPub,
		"SignPub":     s.cfg.SignPub,
		"Vendors":     vendors,
		"DataDir":        s.cfg.DataDir,
		"MaxUploadMB":    s.cfg.MaxUploadMB,
		"MinClientBuild": s.cfg.MinClientBuild,
	}
	s.render(w, r, "settings", data)
}

func (s *Server) handleAdminSettingsAction(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Redirect(w, r, "/admin/settings", http.StatusSeeOther)
		return
	}
	_ = r.ParseForm()
	switch r.FormValue("op") {
	case "password":
		old := r.FormValue("old")
		fresh := r.FormValue("new")
		if !checkPassword(old, s.cfg.AdminSalt, s.cfg.AdminPass) {
			s.flash(w, r, "原口令不正确", true)
			return
		}
		if len(fresh) < 8 {
			s.flash(w, r, "新口令至少 8 位", true)
			return
		}
		salt, err := randHex(16)
		if err != nil {
			s.flash(w, r, "生成口令盐失败", true)
			return
		}
		oldSalt, oldHash := s.cfg.AdminSalt, s.cfg.AdminPass
		s.cfg.AdminSalt = salt
		s.cfg.AdminPass = hashPassword(fresh, salt)
		if err := s.saveConfig(); err != nil {
			s.cfg.AdminSalt, s.cfg.AdminPass = oldSalt, oldHash
			s.flash(w, r, "写入配置失败："+err.Error(), true)
			return
		}
		_ = s.st.Write(func(d *Data) { audit(d, s.cfg.AdminUser, "settings.password", s.cfg.AdminUser, "", clientIP(r)) })
		s.adminMu.Lock()
		for id := range adminSessions {
			delete(adminSessions, id)
		}
		s.adminMu.Unlock()
		http.SetCookie(w, &http.Cookie{Name: "apoth_admin", Value: "", Path: "/", MaxAge: -1, HttpOnly: true, Secure: !s.cfg.AdminCookieInsecure, SameSite: http.SameSiteStrictMode})
		http.Redirect(w, r, "/admin/login", http.StatusSeeOther)

	case "policy":
		ttl := atoiDefault(r.FormValue("ttl"), s.cfg.ModelKeyTTLH)
		sess := atoiDefault(r.FormValue("session"), s.cfg.SessionTTL)
		minBuild := r.FormValue("min_client_build")
		if ttl < 0 || ttl > 720 {
			s.flash(w, r, "模型密钥有效期需在 0–720 小时", true)
			return
		}
		if sess < 600 || sess > 86400 {
			s.flash(w, r, "会话有效期需在 600–86400 秒", true)
			return
		}
		oldTTL, oldBeat, oldSess, oldOff, oldMin := s.cfg.ModelKeyTTLH, s.cfg.Heartbeat, s.cfg.SessionTTL, s.cfg.OfflineSec, s.cfg.MinClientBuild
		s.cfg.ModelKeyTTLH, s.cfg.Heartbeat, s.cfg.SessionTTL, s.cfg.OfflineSec, s.cfg.MinClientBuild = ttl, 300, sess, 0, minBuild
		if err := s.saveConfig(); err != nil {
			s.cfg.ModelKeyTTLH, s.cfg.Heartbeat, s.cfg.SessionTTL, s.cfg.OfflineSec, s.cfg.MinClientBuild = oldTTL, oldBeat, oldSess, oldOff, oldMin
			s.flash(w, r, "写入配置失败："+err.Error(), true)
			return
		}
		_ = s.st.Write(func(d *Data) {
			audit(d, s.cfg.AdminUser, "settings.policy", "runtime", "ttl="+strconv.Itoa(ttl)+" min_build="+minBuild, clientIP(r))
		})
		s.flash(w, r, "运行参数已保存（下一次请求生效）", false)

	case "regen_resp":
		s.flash(w, r, "在线轮换已禁用：现有客户端固定公钥，需先完成兼容客户端部署。", true)

	default:
		s.flash(w, r, "未知操作", true)
	}
}
