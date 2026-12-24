package main

import (
	"encoding/json"
	"net/http"
	"time"
)

type telemetryReq struct {
	Event    string            `json:"event"`
	Severity int               `json:"severity"`
	Bits     map[string]string `json:"bits"`
	Build    string            `json:"build"`
	Seq      int64             `json:"seq"`
	Detail   string            `json:"detail"`
}

func (s *Server) handleTelemetry(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		s.writeErr(w, 405, "METHOD", "POST only")
		return
	}
	sess, _, err := s.clientAuth(r)
	if err != nil {
		s.writeErr(w, 401, "SESSION_INVALID", "会话已失效")
		return
	}
	if !s.rl.allow("tel:" + sess.HWID) {
		s.writeErr(w, 429, "RATE_LIMIT", "上报过于频繁")
		return
	}
	env, err := readEnv(r)
	if err != nil || verifyEnvelope(s.cfg.AppSecretK1, env, time.Duration(s.cfg.TSWindow)*time.Second, s.nonceK1) != nil {
		s.writeErr(w, 400, "BAD_SIG", "上报校验失败")
		return
	}
	var req telemetryReq
	if err := json.Unmarshal(env.Body, &req); err != nil || req.Event == "" {
		s.writeErr(w, 400, "BAD_BODY", "事件解析失败")
		return
	}
	if req.Severity < 0 || req.Severity > 5 {
		req.Severity = 0
	}

	ev := &TelemetryEvent{
		TS: now(), Username: sess.Username, HWID: sess.HWID, Event: req.Event,
		Build: req.Build, Severity: req.Severity, Bits: req.Bits, IP: clientIP(r),
		Raw: req.Detail,
	}
	var actions []string
	var directives []map[string]any
	_ = s.st.Write(func(d *Data) {
		ev.ID = d.nextID("t")
		d.Telemetry[ev.ID] = ev
		if sess != nil {
			if live := d.Sessions[sess.ID]; live != nil {
				live.ReportedAt = now()
			}
		}
		actions = s.evaluateRules(d, ev)
		ev.Actions = actions
		acc := d.Accounts[sess.Username]
		if acc != nil {
			directives = s.directiveView(d, acc.Username, sess.HWID)
		}
		// 只保留最近 20000 条
		if len(d.Telemetry) > 20000 {
			oldestID, oldest := "", int64(1<<62)
			for k, v := range d.Telemetry {
				if v.TS < oldest {
					oldest, oldestID = v.TS, k
				}
			}
			delete(d.Telemetry, oldestID)
		}
	})
	body := map[string]any{
		"ok":         true,
		"accepted":   ev.ID,
		"actions":    actions,
		"directives": directives,
	}
	out, _ := signBody(s.cfg.AppSecretK1, body)
	writeJSON(w, 200, out)
}

func (s *Server) handlePunishPull(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		s.writeErr(w, 405, "METHOD", "POST only")
		return
	}
	// 会话过期或设备已被封禁时仍必须能拉指令：punishAuth 会退回 k3 agent 凭据。
	sess, err := s.punishAuth(r)
	if err != nil {
		s.writeErr(w, 401, "SESSION_INVALID", "会话已失效")
		return
	}
	var directives []map[string]any
	s.st.WriteDeferred(func(d *Data) { directives = s.directiveView(d, sess.Username, sess.HWID) })
	body := map[string]any{
		"ok":         true,
		"directives": directives,
		"server_ts":  now(),
	}
	// 惩罚指令用 k3 签名，与授权密钥分开
	out, err := signBody(s.cfg.AppSecretK3, body)
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "签名失败")
		return
	}
	writeJSON(w, 200, out)
}

func (s *Server) handlePunishAck(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		s.writeErr(w, 405, "METHOD", "POST only")
		return
	}
	sess, err := s.punishAuth(r)
	if err != nil {
		s.writeErr(w, 401, "SESSION_INVALID", "会话已失效")
		return
	}
	var req struct {
		PunishID string `json:"punish_id"`
		Detail   string `json:"detail"`
	}
	env, everr := readEnv(r)
	if everr != nil || verifyEnvelope(s.cfg.AppSecretK3, env, time.Duration(s.cfg.TSWindow)*time.Second, s.nonceK3) != nil {
		s.writeErr(w, 400, "BAD_SIG", "回执校验失败")
		return
	}
	if err := json.Unmarshal(env.Body, &req); err != nil || req.PunishID == "" {
		s.writeErr(w, 400, "BAD_BODY", "缺少 punish_id")
		return
	}
	_ = s.st.Write(func(d *Data) {
		if p := d.Punishments[req.PunishID]; p != nil {
			if p.Active {
				p.AckAt = now()
			}
			p.AckDetail = req.Detail
		}
		audit(d, sess.Username, "punish.ack", req.PunishID, req.Detail, clientIP(r))
	})
	writeJSON(w, 200, map[string]any{"ok": true})
}
