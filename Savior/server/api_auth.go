package main

import (
	"encoding/json"
	"net"
	"net/http"
	"strconv"
	"strings"
	"time"
)

type loginReq struct {
	Username    string            `json:"username"`
	Password    string            `json:"password"`
	HWID        string            `json:"hwid"`
	HWIDParts   map[string]string `json:"hwid_parts"`
	ClientVer   string            `json:"client_version"`
	Build       string            `json:"build"`
	OSBuild     string            `json:"os_build"`
	Lang        string            `json:"lang"`
	IntegrityOK bool              `json:"integrity_ok"`
	VMBits      string            `json:"vm_bits"`
}

type beatReq struct {
	HWID     string            `json:"hwid"`
	Uptime   int64             `json:"uptime"`
	Metrics  map[string]string `json:"metrics"`
	Build    string            `json:"build"`
	LastSeq  int64             `json:"last_seq"`
	PunishID string            `json:"punish_id"`
}

func (s *Server) handleLogin(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		s.writeErr(w, 405, "METHOD", "POST only")
		return
	}
	ip := clientIP(r)
	if !s.rl.allow("login:" + ip) {
		s.writeErr(w, 429, "RATE_LIMIT", "请求过于频繁，请稍后再试")
		return
	}
	env, err := readEnv(r)
	if err != nil {
		s.writeErr(w, 400, "BAD_ENVELOPE", "请求格式错误")
		return
	}
	if err := verifyEnvelope(s.cfg.AppSecretK1, env, time.Duration(s.cfg.TSWindow)*time.Second, s.nonceK1); err != nil {
		s.writeErr(w, 400, "BAD_SIG", "请求校验失败")
		return
	}
	var req loginReq
	if err := json.Unmarshal(env.Body, &req); err != nil {
		s.writeErr(w, 400, "BAD_BODY", "请求体解析失败")
		return
	}
	req.Username = strings.ToLower(strings.TrimSpace(req.Username))
	if req.Username == "" || req.Password == "" || req.HWID == "" {
		s.writeErr(w, 400, "BAD_BODY", "账号、密码、机器码不能为空")
		return
	}
	if !s.rl.allow("login-user:" + req.Username) {
		s.writeErr(w, 429, "RATE_LIMIT", "该账号尝试过于频繁")
		return
	}

	var (
		acc      *Account
		ban      *Ban
		devCount int
		dev      *Device
	)
	s.st.Read(func(d *Data) {
		stored := d.Accounts[req.Username]
		if stored == nil {
			return
		}
		copyAcc := *stored
		acc = &copyAcc
		if b := firstBan(d, req.HWID, ip, req.Username); b != nil {
			copyBan := *b
			ban = &copyBan
		}
		for _, v := range d.Devices {
			if v.Username == req.Username && v.Status == "active" {
				devCount++
			}
		}
		if v, ok := d.Devices[req.Username+"|"+req.HWID]; ok {
			copyDev := *v
			dev = &copyDev
		}
	})

	// 账号不存在与密码错误返回同一结果，避免账号枚举。
	if acc == nil || !checkPassword(req.Password, acc.Salt, acc.PassHash) {
		s.auditAsync("client", "login.fail", req.Username, "bad credentials", ip)
		s.writeErr(w, 401, "AUTH_FAILED", "账号或密码错误")
		return
	}
	checkedSalt, checkedHash := acc.Salt, acc.PassHash
	if acc.Status == "banned" {
		s.writeErr(w, 403, "ACCOUNT_BANNED", "该账号已被封禁")
		return
	}
	if acc.Status == "frozen" {
		s.writeErr(w, 403, "ACCOUNT_FROZEN", "该账号已被冻结，请联系管理员")
		return
	}
	if acc.ExpireAt != 0 && acc.ExpireAt < now() {
		s.writeErr(w, 403, "ACCOUNT_EXPIRED", "账号已到期")
		return
	}
	if ban != nil {
		code := "HWID_BANNED"
		if ban.Scope == "ip" {
			code = "IP_BANNED"
		}
		s.writeErr(w, 403, code, "该设备或网络已被拒绝服务")
		return
	}
	if dev == nil && acc.MaxDevices > 0 && devCount >= acc.MaxDevices {
		s.writeErr(w, 403, "DEVICE_LIMIT", "设备数量超限，请联系管理员换绑")
		return
	}

	sess := &Session{
		Username:  acc.Username,
		HWID:      req.HWID,
		IP:        ip,
		ClientVer: req.ClientVer,
		Build:     req.Build,
		CreatedAt: now(),
		LastBeat:  now(),
		ExpireAt:  now() + int64(s.cfg.SessionTTL),
	}
	token, err := randHex(32)
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "会话创建失败")
		return
	}
	sess.ID = "s_" + token
	var body map[string]any
	deviceLimit := false
	writeErr := s.st.Write(func(d *Data) {
		// Recheck under the write lock so simultaneous logins cannot exceed the limit.
		current := d.Accounts[req.Username]
		if !activeAccount(current) || current.Salt != checkedSalt || current.PassHash != checkedHash || firstBan(d, req.HWID, ip, req.Username) != nil {
			return
		}
		count := 0
		for _, v := range d.Devices {
			if v.Username == req.Username && v.Status == "active" {
				count++
			}
		}
		if d.Devices[req.Username+"|"+req.HWID] == nil && current.MaxDevices > 0 && count >= current.MaxDevices {
			deviceLimit = true
			return
		}
		acc = current
		// 同账号其它会话顶掉（单设备策略）
		for _, other := range d.Sessions {
			if other.Username == acc.Username && !other.Revoked && other.HWID != req.HWID && acc.MaxDevices <= 1 {
				other.Revoked = true
			}
		}
		d.Sessions[sess.ID] = sess

		key := acc.Username + "|" + req.HWID
		if v, ok := d.Devices[key]; ok {
			v.LastSeen = now()
			v.LastIP = ip
			v.HWIDParts = encodeParts(req.HWIDParts)
		} else {
			d.Devices[key] = &Device{
				HWID: req.HWID, Username: acc.Username, HWIDParts: encodeParts(req.HWIDParts),
				FirstSeen: now(), LastSeen: now(), LastIP: ip, BindCount: 1, Status: "active",
			}
		}
		acc.LastLoginAt = now()
		audit(d, "client", "login.ok", acc.Username, "hwid="+short(req.HWID)+" ip="+ip, ip)

		rtExp := sess.ExpireAt
		rtTok := hmacHex(s.cfg.AppSecretK1, []byte("rt.v1|"+sess.ID+"|"+req.HWID+"|"+env.Nonce+"|"+strconv.FormatInt(rtExp, 10)))
		body = map[string]any{
			"ok":            true,
			"session":       sess.ID,
			"expires_in":    s.cfg.SessionTTL,
			"runtime_token": rtTok,
			"runtime_exp":   rtExp,
			"lease": map[string]any{
				"expire_at":   acc.ExpireAt,
				"plan":        acc.Plan,
				"max_devices": acc.MaxDevices,
			},
			"policy": map[string]any{
				"heartbeat_interval": s.cfg.Heartbeat,
				"offline_grace":      s.cfg.OfflineSec,
				"must_change":        acc.MustChange,
			},
			"versions":   s.versionView(d, acc),
			"models":     s.modelView(d, acc, req.HWID),
			"directives": s.directiveView(d, acc.Username, req.HWID),
		}
	})
	if deviceLimit {
		s.writeErr(w, 403, "DEVICE_LIMIT", "设备数量超限，请联系管理员换绑")
		return
	}
	if writeErr != nil {
		s.writeErr(w, 500, "INTERNAL", "会话保存失败")
		return
	}
	if body == nil {
		s.writeErr(w, 500, "INTERNAL", "会话创建失败")
		return
	}
	body["request_nonce"] = env.Nonce
	env2, err := signBody(s.cfg.AppSecretK1, body)
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "响应签名失败")
		return
	}
	writeJSON(w, 200, env2)
}

func (s *Server) handleHeartbeat(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		s.writeErr(w, 405, "METHOD", "POST only")
		return
	}
	sess, acc, err := s.clientAuth(r)
	if err != nil {
		s.writeErr(w, 401, "SESSION_INVALID", "会话已失效，请重新登录")
		return
	}
	env, err := readEnv(r)
	if err != nil || verifyEnvelope(s.cfg.AppSecretK1, env, time.Duration(s.cfg.TSWindow)*time.Second, s.nonceK1) != nil {
		s.writeErr(w, 400, "BAD_SIG", "心跳校验失败")
		return
	}
	var req beatReq
	_ = json.Unmarshal(env.Body, &req)
	if req.HWID != "" && req.HWID != sess.HWID {
		s.writeErr(w, 403, "HWID_MISMATCH", "机器码与会话不一致")
		return
	}
	if minB := strings.TrimSpace(s.cfg.MinClientBuild); minB != "" {
		if strings.TrimSpace(req.Build) == "" || strings.TrimSpace(req.Build) < minB {
			s.writeErr(w, 426, "UPGRADE_REQUIRED", "当前客户端版本过旧，请更新到最新版本")
			return
		}
	}

	var body map[string]any
	revokedNow := false
	s.st.WriteDeferred(func(d *Data) {
		live := d.Sessions[sess.ID]
		if live == nil || live.Revoked {
			body = map[string]any{"ok": false, "code": "REVOKED"}
			return
		}
		// 心跳里做权威复核：封禁、账号状态、到期
		if b := firstBan(d, live.HWID, clientIP(r), acc.Username); b != nil {
			live.Revoked = true
			revokedNow = true
			body = map[string]any{"ok": false, "code": "BANNED"}
			return
		}
		current := d.Accounts[live.Username]
		if !activeAccount(current) {
			live.Revoked = true
			revokedNow = true
			body = map[string]any{"ok": false, "code": "ACCOUNT_INACTIVE"}
			return
		}
		acc = current
		live.LastBeat = now()
		live.ExpireAt = now() + int64(s.cfg.SessionTTL)
		if req.Build != "" {
			live.Build = req.Build
		}
		rtExp := live.ExpireAt
		rtTok := hmacHex(s.cfg.AppSecretK1, []byte("rt.v1|"+live.ID+"|"+live.HWID+"|"+env.Nonce+"|"+strconv.FormatInt(rtExp, 10)))
		body = map[string]any{
			"ok":            true,
			"expires_in":    s.cfg.SessionTTL,
			"runtime_token": rtTok,
			"runtime_exp":   rtExp,
			"policy": map[string]any{
				"heartbeat_interval": s.cfg.Heartbeat,
				"offline_grace":      s.cfg.OfflineSec,
			},
			"versions":   s.versionView(d, acc),
			"models":     s.modelView(d, acc, live.HWID),
			"directives": s.directiveView(d, acc.Username, live.HWID),
		}
	})
	if revokedNow {
		_ = s.st.save()
	}
	body["request_nonce"] = env.Nonce
	env2, err := signBody(s.cfg.AppSecretK1, body)
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "签名失败")
		return
	}
	writeJSON(w, 200, env2)
}

func (s *Server) handleLogout(w http.ResponseWriter, r *http.Request) {
	sess, _, err := s.clientAuth(r)
	if err != nil {
		writeJSON(w, 200, map[string]any{"ok": true})
		return
	}
	_ = s.st.Write(func(d *Data) {
		if live := d.Sessions[sess.ID]; live != nil {
			live.Revoked = true
		}
		audit(d, "client", "logout", sess.Username, "", clientIP(r))
	})
	writeJSON(w, 200, map[string]any{"ok": true})
}

func (s *Server) handleChangePassword(w http.ResponseWriter, r *http.Request) {
	sess, acc, err := s.clientAuth(r)
	if err != nil {
		s.writeErr(w, 401, "SESSION_INVALID", "会话已失效")
		return
	}
	var req struct {
		Old string `json:"old"`
		New string `json:"new"`
	}
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil || len(req.New) < 8 {
		s.writeErr(w, 400, "BAD_BODY", "新密码至少 8 位")
		return
	}
	if !checkPassword(req.Old, acc.Salt, acc.PassHash) {
		s.writeErr(w, 401, "AUTH_FAILED", "原密码错误")
		return
	}
	salt, _ := randHex(16)
	hash := hashPassword(req.New, salt)
	_ = s.st.Write(func(d *Data) {
		if a := d.Accounts[sess.Username]; a != nil {
			a.Salt, a.PassHash, a.MustChange = salt, hash, false
		}
		for _, other := range d.Sessions {
			if other.Username == sess.Username && other.ID != sess.ID {
				other.Revoked = true
			}
		}
		audit(d, sess.Username, "password.change", sess.Username, "", clientIP(r))
	})
	writeJSON(w, 200, map[string]any{"ok": true})
}

// ------------------------------------------------------------------ shared --

func firstBan(d *Data, hwid, ip, username string) *Ban {
	if b := findBan(d, "hwid", hwid); b != nil {
		return b
	}
	if b := findBan(d, "ip", ip); b != nil {
		return b
	}
	if host, _, err := net.SplitHostPort(ip); err == nil {
		if b := findBan(d, "ip", host); b != nil {
			return b
		}
	}
	if b := findBan(d, "account", username); b != nil {
		return b
	}
	return nil
}

func encodeParts(m map[string]string) string {
	raw, _ := json.Marshal(m)
	return string(raw)
}

func short(s string) string {
	if len(s) <= 12 {
		return s
	}
	return s[:12]
}

func (s *Server) auditAsync(actor, action, target, detail, ip string) {
	_ = s.st.Write(func(d *Data) {
		audit(d, actor, action, target, detail, ip)
	})
}
