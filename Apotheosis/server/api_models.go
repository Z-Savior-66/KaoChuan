package main

import (
	"encoding/hex"
	"encoding/json"
	"net/http"
	"sort"
	"strconv"
	"strings"
	"time"
)

// 模型不落在我们服务器上：模型商用 modelpack 本地加密，文件自己发给客户。
// 我们只保存「这个模型的密钥 + 谁能用」，启动时按账号下发密钥。

// contentKeyAAD 绑定 model_id，防止换文件复用。
func contentKeyAAD(modelID string) []byte { return []byte("model-key-at-rest|" + modelID) }

func sealContentKey(master []byte, modelID string, key []byte) (string, error) {
	k := fileKey(master, "key/"+modelID)
	sealed, err := aesGCMSeal(k, key, contentKeyAAD(modelID))
	if err != nil {
		return "", err
	}
	return b64(sealed), nil
}

func openContentKey(master []byte, modelID, sealed string) ([]byte, error) {
	raw, err := unb64(sealed)
	if err != nil {
		return nil, err
	}
	k := fileKey(master, "key/"+modelID)
	return aesGCMOpen(k, raw, contentKeyAAD(modelID))
}

// ------------------------------------------------------------------ client --

func findModelLicense(d *Data, modelID, username, hwid string) *ModelLicense {
	user := strings.ToLower(strings.TrimSpace(username))
	var best *ModelLicense
	for _, l := range d.ModelLic {
		if l.ModelID != modelID || strings.ToLower(strings.TrimSpace(l.Username)) != user {
			continue
		}
		if l.Status != "active" || l.ExpireAt < now() {
			continue
		}
		if hwid != "" && l.HWID != "" && l.HWID != hwid {
			continue
		}
		if best == nil || l.ExpireAt > best.ExpireAt {
			best = l
		}
	}
	return best
}

// resolveModelEntitlement checks explicit per-user licenses first, then falls back
// to model-level automatic access policies ("all_active" or "plan") for active accounts.
func resolveModelEntitlement(d *Data, m *Model, acc *Account, hwid string) *ModelLicense {
	if m == nil || acc == nil {
		return nil
	}
	if lic := findModelLicense(d, m.ID, acc.Username, hwid); lic != nil {
		return lic
	}
	if !activeAccount(acc) {
		return nil
	}
	allowed := false
	switch m.AccessMode {
	case "all_active":
		allowed = true
	case "plan":
		accPlan := strings.ToLower(strings.TrimSpace(acc.Plan))
		for _, p := range m.AllowPlans {
			if accPlan != "" && strings.ToLower(strings.TrimSpace(p)) == accPlan {
				allowed = true
				break
			}
		}
	}
	if !allowed {
		return nil
	}
	exp := acc.ExpireAt
	if exp == 0 {
		exp = now() + 30*86400
	}
	return &ModelLicense{
		ID:       "auto_" + m.AccessMode + "_" + acc.Username,
		ModelID:  m.ID,
		Username: acc.Username,
		ExpireAt: exp,
		Status:   "active",
		IssuedBy: "policy:" + m.AccessMode,
	}
}

func (s *Server) modelView(d *Data, acc *Account, hwid string) []map[string]any {
	models := sortedModels(d)
	out := make([]map[string]any, 0, len(models))
	for _, m := range models {
		if m.Status != "active" {
			continue
		}
		lic := resolveModelEntitlement(d, m, acc, hwid)
		item := map[string]any{
			"id":       m.ID,
			"name":     m.Name,
			"version":  m.Version,
			"size":     m.Size,
			"sha256":   m.SHA256,
			"entitled": lic != nil,
		}
		if lic != nil {
			item["expire_at"] = lic.ExpireAt
			item["license_id"] = lic.ID
		}
		out = append(out, item)
	}
	return out
}

func (s *Server) handleModelList(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		s.writeErr(w, 405, "METHOD", "POST only")
		return
	}
	sess, acc, err := s.clientAuth(r)
	if err != nil {
		s.writeErr(w, 401, "SESSION_INVALID", "会话已失效")
		return
	}
	reqEnv, err := readEnv(r)
	if err != nil || verifyEnvelope(s.cfg.AppSecretK1, reqEnv, time.Duration(s.cfg.TSWindow)*time.Second, s.nonceK1) != nil {
		s.writeErr(w, 400, "BAD_SIG", "请求校验失败")
		return
	}
	var body map[string]any
	s.st.Read(func(d *Data) {
		body = map[string]any{"ok": true, "models": s.modelView(d, acc, sess.HWID), "request_nonce": reqEnv.Nonce}
	})
	env, _ := signBody(s.cfg.AppSecretK1, body)
	writeJSON(w, 200, env)
}

func (s *Server) handleModelKey(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		s.writeErr(w, 405, "METHOD", "POST only")
		return
	}
	sess, acc, err := s.clientAuth(r)
	if err != nil {
		s.writeErr(w, 401, "SESSION_INVALID", "会话已失效")
		return
	}
	var req struct {
		ModelID string `json:"model_id"`
	}
	reqEnv, everr := readEnv(r)
	if everr != nil || verifyEnvelope(s.cfg.AppSecretK1, reqEnv, time.Duration(s.cfg.TSWindow)*time.Second, s.nonceK1) != nil {
		s.writeErr(w, 400, "BAD_SIG", "请求校验失败")
		return
	}
	if err := json.Unmarshal(reqEnv.Body, &req); err != nil || req.ModelID == "" {
		s.writeErr(w, 400, "BAD_BODY", "缺少模型 id")
		return
	}
	master, err := s.cfg.masterKey()
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "模型主密钥未配置")
		return
	}
	var (
		model *Model
		lic   *ModelLicense
	)
	s.st.Read(func(d *Data) {
		if m := d.Models[req.ModelID]; m != nil {
			copyModel := *m
			model = &copyModel
		}
		if model != nil {
			if l := resolveModelEntitlement(d, model, acc, sess.HWID); l != nil {
				copyLicense := *l
				lic = &copyLicense
			}
		}
	})
	if model == nil || model.Status != "active" {
		s.writeErr(w, 404, "NOT_FOUND", "模型未注册")
		return
	}
	if lic == nil {
		s.writeErr(w, 403, "MODEL_NOT_LICENSED", "该模型未授权或已到期")
		return
	}
	contentKey, err := openContentKey(master, model.ID, model.KeySealed)
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "模型密钥损坏")
		return
	}
	// 限制正常客户端复用授权响应的时间；已提取的内容密钥本身不会过期。
	keyExpire := lic.ExpireAt
	if s.cfg.ModelKeyTTLH > 0 {
		if capAt := now() + int64(s.cfg.ModelKeyTTLH)*3600; capAt < keyExpire {
			keyExpire = capAt
		}
	}
	wrapped, err := wrapKeyFor([]byte(s.cfg.AppSecretK1), contentKey, model.ID, sess.HWID, lic.ID, keyExpire)
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "密钥封装失败")
		return
	}
	body := map[string]any{
		"ok":                true,
		"request_nonce":     reqEnv.Nonce,
		"model_id":          model.ID,
		"license_id":        lic.ID,
		"expire_at":         keyExpire,
		"license_expire_at": lic.ExpireAt,
		"key":               wrapped,
		"sha256":            model.SHA256,
		"size":              model.Size,
		"format":            "APOM/3",
	}
	out, _ := signBody(s.cfg.AppSecretK1, body)
	writeJSON(w, 200, out)
}

// ------------------------------------------------------------------ vendor --

type vendorRegisterReq struct {
	Model    vendorModel     `json:"model"`
	Licenses []vendorLicense `json:"licenses"`
}

type vendorModel struct {
	ID      string `json:"id"`
	Name    string `json:"name"`
	Version string `json:"version"`
	Size    int64  `json:"size"`
	SHA256  string `json:"sha256"`
	Key     string `json:"key"` // 32B hex 内容密钥
	Note    string `json:"note"`
}

type vendorLicense struct {
	Username string `json:"username"`
	Days     int    `json:"days"`
}

// handleVendorRegister 模型商用加密器调用：登记模型 + 授权账号。
func (s *Server) handleVendorRegister(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		s.writeErr(w, 405, "METHOD", "POST only")
		return
	}
	vendor, ok := s.authenticateVendor(w, r)
	if !ok {
		return
	}
	r.Body = http.MaxBytesReader(w, r.Body, 1<<20)
	var req vendorRegisterReq
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		s.writeErr(w, 400, "BAD_BODY", "请求解析失败")
		return
	}
	if !validModelID(req.Model.ID) || req.Model.Name == "" || len(req.Model.Key) != 64 || len(req.Model.SHA256) != 64 {
		s.writeErr(w, 400, "BAD_BODY", "id/name/key/sha256 不完整")
		return
	}
	master, err := s.cfg.masterKey()
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "模型主密钥未配置")
		return
	}
	keyRaw, err := hexDecode(req.Model.Key)
	if err != nil || len(keyRaw) != 32 {
		s.writeErr(w, 400, "BAD_BODY", "key 必须是 32 字节 hex")
		return
	}
	sealed, err := sealContentKey(master, req.Model.ID, keyRaw)
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "密钥封装失败")
		return
	}
	var granted []string
	exists := false
	var actionErr error
	err = s.st.Write(func(d *Data) {
		if d.Models[req.Model.ID] != nil {
			exists = true
			return
		}
		granted, actionErr = grantVendorLicenses(d, req.Model.ID, vendor, req.Licenses)
		if actionErr != nil {
			return
		}
		d.Models[req.Model.ID] = &Model{
			ID: req.Model.ID, Name: req.Model.Name, Version: req.Model.Version,
			Size: req.Model.Size, SHA256: req.Model.SHA256, KeySealed: sealed,
			CreatedAt: now(), CreatedBy: "vendor:" + vendor, OwnerVendor: vendor, Note: req.Model.Note, Status: "active",
		}
		audit(d, "vendor:"+vendor, "model.register", req.Model.ID,
			req.Model.Name+" v"+req.Model.Version+" licenses="+itoa(len(granted)), clientIP(r))
	})
	if exists {
		s.writeErr(w, 409, "MODEL_EXISTS", "模型 ID 已存在")
		return
	}
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "保存失败")
		return
	}
	if actionErr != nil {
		s.writeErr(w, 400, "BAD_LICENSES", "授权账号或天数无效")
		return
	}
	writeJSON(w, 200, map[string]any{
		"ok": true, "model_id": req.Model.ID, "licensed": granted,
	})
}

// ------------------------------------------------------------------- admin --

// modelRow contains only metadata; model content keys are not displayed.
type modelRow struct {
	*Model
}

func (s *Server) handleAdminModels(w http.ResponseWriter, r *http.Request) {
	var data map[string]any
	vendorCount := 0
	for _, hash := range s.cfg.VendorKeys {
		if hash != "" {
			vendorCount++
		}
	}
	s.st.Read(func(d *Data) {
		rows := make([]modelRow, 0, len(d.Models))
		for _, m := range sortedModels(d) {
			row := modelRow{Model: m}
			rows = append(rows, row)
		}
		lics := make([]*ModelLicense, 0, len(d.ModelLic))
		for _, l := range d.ModelLic {
			lics = append(lics, l)
		}
		sortModelLicenses(lics)
		data = map[string]any{
			"Title":       "模型",
			"Models":      rows,
			"Licenses":    lics,
			"Accounts":    sortedAccounts(d),
			"VendorCount": vendorCount,
		}
	})
	s.render(w, r, "models", data)
}

func (s *Server) handleAdminModelAction(w http.ResponseWriter, r *http.Request) {
	_ = r.ParseForm()
	op := r.FormValue("op")
	id := r.FormValue("id")
	licID := r.FormValue("license_id")
	_ = s.st.Write(func(d *Data) {
		switch op {
		case "retire":
			if m := d.Models[id]; m != nil {
				m.Status = "retired"
			}
		case "activate":
			if m := d.Models[id]; m != nil {
				m.Status = "active"
			}
		case "revoke_license":
			if l := d.ModelLic[licID]; l != nil {
				l.Status = "revoked"
			}
		case "set_access":
			if m := d.Models[id]; m != nil {
				mode := strings.TrimSpace(r.FormValue("access_mode"))
				if mode != "all_active" && mode != "plan" {
					mode = "explicit"
				}
				m.AccessMode = mode
				var plans []string
				for _, p := range strings.Split(r.FormValue("allow_plans"), ",") {
					p = strings.ToLower(strings.TrimSpace(p))
					if p != "" {
						plans = append(plans, p)
					}
				}
				m.AllowPlans = plans
			}
		}
		audit(d, s.cfg.AdminUser, "model."+op, id, licID, clientIP(r))
	})
	http.Redirect(w, r, "/admin/models", http.StatusSeeOther)
}

// ------------------------------------------------------------------ helpers --

func hexDecode(s string) ([]byte, error) { return hex.DecodeString(s) }

func hexEncode(b []byte) string { return hex.EncodeToString(b) }

func itoa(n int) string { return strconv.Itoa(n) }

func sortModelLicenses(list []*ModelLicense) {
	sort.Slice(list, func(i, j int) bool { return list[i].IssuedAt > list[j].IssuedAt })
}

// handleAdminModelLicense 后台手工/批量授权：支持单账号、逗号/换行批量账号，且留空 HWID 不锁死旧设备。
func (s *Server) handleAdminModelLicense(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Redirect(w, r, "/admin/models", http.StatusSeeOther)
		return
	}
	_ = r.ParseForm()
	modelID := r.FormValue("model_id")
	rawUsers := strings.TrimSpace(r.FormValue("usernames"))
	if rawUsers == "" {
		rawUsers = strings.TrimSpace(r.FormValue("username"))
	}
	grantAll := r.FormValue("grant_all") == "1"
	hwid := strings.TrimSpace(r.FormValue("hwid"))
	days := atoiDefault(r.FormValue("days"), 30)
	note := strings.TrimSpace(r.FormValue("note"))
	if modelID == "" || (!grantAll && rawUsers == "") {
		s.flash(w, r, "模型与账号必填", true)
		return
	}
	if days <= 0 || days > 3650 {
		s.flash(w, r, "授权天数需在 1–3650 之间", true)
		return
	}
	var errMsg string
	var grantedCount int
	var missing []string
	_ = s.st.Write(func(d *Data) {
		if d.Models[modelID] == nil {
			errMsg = "模型不存在"
			return
		}
		var targets []string
		seen := map[string]bool{}
		if grantAll {
			for _, acc := range sortedAccounts(d) {
				if activeAccount(acc) && !seen[acc.Username] {
					seen[acc.Username] = true
					targets = append(targets, acc.Username)
				}
			}
		} else {
			replacer := strings.NewReplacer("，", ",", ";", ",", "；", ",", "\r", ",", "\n", ",", " ", ",", "\t", ",")
			for _, part := range strings.Split(replacer.Replace(rawUsers), ",") {
				u := strings.ToLower(strings.TrimSpace(part))
				if u == "" || seen[u] {
					continue
				}
				seen[u] = true
				if d.Accounts[u] == nil {
					missing = append(missing, u)
					continue
				}
				targets = append(targets, u)
			}
		}
		if len(targets) == 0 {
			errMsg = "未找到有效账号"
			if len(missing) > 0 {
				errMsg += "（不存在：" + strings.Join(missing, ", ") + "）"
			}
			return
		}
		// 仅当单账号且显式填写了 hwid 时绑定指定机器码；留空则保持 ""，跟随该账号当前合法设备，彻底杜绝换机/重装后提示未授权。
		bindHwid := ""
		if len(targets) == 1 && hwid != "" {
			bindHwid = hwid
		}
		for _, u := range targets {
			id := d.nextID("ml")
			d.ModelLic[id] = &ModelLicense{
				ID: id, ModelID: modelID, Username: u, HWID: bindHwid,
				Days: days, IssuedAt: now(), ExpireAt: now() + int64(days)*86400,
				Status: "active", IssuedBy: s.cfg.AdminUser, Note: note,
			}
			grantedCount++
		}
		audit(d, s.cfg.AdminUser, "model.license", modelID,
			"count="+itoa(grantedCount)+" days="+itoa(days), clientIP(r))
	})
	if errMsg != "" {
		s.flash(w, r, errMsg, true)
		return
	}
	msg := "已为 " + itoa(grantedCount) + " 个账号授权该模型 " + itoa(days) + " 天"
	if len(missing) > 0 {
		msg += "（跳过不存在账号：" + strings.Join(missing, ", ") + "）"
	}
	s.flash(w, r, msg, false)
}
