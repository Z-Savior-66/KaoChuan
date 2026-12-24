package main

import (
	"crypto/ed25519"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"
)

// versionView is what the client is allowed to see and switch to.
func (s *Server) versionView(d *Data, acc *Account) []map[string]any {
	builds := sortedBuilds(d)
	out := make([]map[string]any, 0, len(builds))
	for _, b := range builds {
		if b.Status != "active" {
			continue
		}
		selectable, reason := versionAllowed(acc, b)
		out = append(out, map[string]any{
			"version":      b.Version,
			"channel":      b.Channel,
			"size":         b.Size,
			"sha256":       b.SHA256,
			"published_at": b.PublishedAt,
			"notes":        b.Notes,
			"force":        b.Force,
			"selectable":   selectable,
			"reason":       reason,
			"download":     "/v1/version/download?id=" + b.ID,
			"current":      acc.PinnedBuild == b.Version,
		})
	}
	return out
}

func versionAllowed(acc *Account, b *Build) (bool, string) {
	if acc.PinnedBuild != "" {
		if acc.PinnedBuild == b.Version {
			return true, ""
		}
		return false, "账号已锁定版本 " + acc.PinnedBuild
	}
	if len(acc.AllowBuilds) > 0 {
		for _, v := range acc.AllowBuilds {
			if v == b.Version {
				return true, ""
			}
		}
		return false, "不在该账号的可用版本列表内"
	}
	switch acc.BuildChannel {
	case "", "any":
		return true, ""
	case b.Channel:
		return true, ""
	default:
		return false, "通道不匹配（" + acc.BuildChannel + "）"
	}
}

func (s *Server) handleManifest(w http.ResponseWriter, r *http.Request) {
	sess, acc, err := s.clientAuth(r)
	if err != nil {
		s.writeErr(w, 401, "SESSION_INVALID", "会话已失效")
		return
	}
	var body map[string]any
	s.st.Read(func(d *Data) {
		body = map[string]any{
			"ok":       true,
			"versions": s.versionView(d, acc),
			"current":  sess.Build,
		}
	})
	env, err := signBody(s.cfg.AppSecretK1, body)
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "签名失败")
		return
	}
	writeJSON(w, 200, env)
}

func (s *Server) handleVersionSelect(w http.ResponseWriter, r *http.Request) {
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
		Version string `json:"version"`
	}
	reqEnv, everr := readEnv(r)
	if everr != nil || verifyEnvelope(s.cfg.AppSecretK1, reqEnv, time.Duration(s.cfg.TSWindow)*time.Second, s.nonceK1) != nil {
		s.writeErr(w, 400, "BAD_SIG", "请求校验失败")
		return
	}
	if err := json.Unmarshal(reqEnv.Body, &req); err != nil || req.Version == "" {
		s.writeErr(w, 400, "BAD_BODY", "缺少版本号")
		return
	}
	var (
		picked *Build
		reason string
	)
	s.st.Read(func(d *Data) {
		for _, b := range d.Builds {
			if b.Version == req.Version && b.Status == "active" {
				picked = b
				break
			}
		}
		if picked != nil {
			if ok, why := versionAllowed(acc, picked); !ok {
				reason = why
				picked = nil
			}
		}
	})
	if picked == nil {
		if reason == "" {
			reason = "版本不存在或已下架"
		}
		s.writeErr(w, 403, "VERSION_DENIED", reason)
		return
	}
	_ = s.st.Write(func(d *Data) {
		if live := d.Sessions[sess.ID]; live != nil {
			live.Build = picked.Version
		}
		audit(d, sess.Username, "version.select", picked.Version, "from "+sess.Build, clientIP(r))
	})
	body := map[string]any{
		"ok":               true,
		"request_nonce":    reqEnv.Nonce,
		"version":          picked.Version,
		"sha256":           picked.SHA256,
		"size":             picked.Size,
		"sig":              picked.Sig,
		"manifest":         json.RawMessage(picked.Manifest),
		"download":         "/v1/version/download?id=" + picked.ID,
		"published":        picked.PublishedAt,
		"restart_required": true,
	}
	env, err := signBody(s.cfg.AppSecretK1, body)
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "签名失败")
		return
	}
	writeJSON(w, 200, env)
}

func (s *Server) handleVersionDownload(w http.ResponseWriter, r *http.Request) {
	s.configMu.RLock()
	dataDir := s.cfg.DataDir
	s.configMu.RUnlock()

	_, acc, err := s.clientAuth(r)
	if err != nil {
		s.configMu.RLock()
		s.writeErr(w, 401, "SESSION_INVALID", "会话已失效")
		s.configMu.RUnlock()
		return
	}
	id := r.URL.Query().Get("id")
	var b *Build
	allowed := false
	s.st.Read(func(d *Data) {
		if stored := d.Builds[id]; stored != nil {
			copyBuild := *stored
			b = &copyBuild
		}
		if b != nil {
			allowed, _ = versionAllowed(acc, b)
		}
	})
	if b == nil || b.Status != "active" {
		s.configMu.RLock()
		s.writeErr(w, 404, "NOT_FOUND", "版本不存在")
		s.configMu.RUnlock()
		return
	}
	if !allowed {
		s.configMu.RLock()
		s.writeErr(w, 403, "VERSION_DENIED", "无权下载该版本")
		s.configMu.RUnlock()
		return
	}
	path := filepath.Join(dataDir, "builds", b.File)
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("X-Build-SHA256", b.SHA256)
	w.Header().Set("Accept-Ranges", "bytes")
	w.Header().Set("Cache-Control", "no-store")
	http.ServeFile(w, r, path)
}

// --------------------------------------------------------------- admin ops --

func (s *Server) handleAdminBuildUpload(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Redirect(w, r, "/admin/builds", http.StatusSeeOther)
		return
	}
	if err := r.ParseMultipartForm(32 << 20); err != nil {
		s.flash(w, r, "上传失败："+err.Error(), true)
		return
	}
	version := strings.TrimSpace(r.FormValue("version"))
	channel := strings.TrimSpace(r.FormValue("channel"))
	notes := strings.TrimSpace(r.FormValue("notes"))
	force := r.FormValue("force") == "on"
	if version == "" {
		s.flash(w, r, "必须手动填写版本号", true)
		return
	}
	file, hdr, err := r.FormFile("exe")
	if err != nil {
		s.flash(w, r, "未选择 exe 文件", true)
		return
	}
	defer file.Close()
	if !strings.HasSuffix(strings.ToLower(hdr.Filename), ".exe") {
		s.flash(w, r, "只接受 .exe 文件", true)
		return
	}
	if channel == "" {
		channel = "stable"
	}
	safeVer := strings.NewReplacer("/", "_", "\\", "_", "..", "_", " ", "_").Replace(version)
	name := fmt.Sprintf("apotheosis-%s-%d.exe", safeVer, now())
	dst := filepath.Join(s.cfg.DataDir, "builds", name)
	out, err := os.Create(dst)
	if err != nil {
		s.flash(w, r, "写入文件失败："+err.Error(), true)
		return
	}
	hasher := newSHA256()
	n, err := io.Copy(io.MultiWriter(out, hasher), file)
	out.Close()
	if err != nil {
		_ = os.Remove(dst)
		s.flash(w, r, "保存文件失败："+err.Error(), true)
		return
	}
	sum := hasher.Hex()

	manifest := map[string]any{
		"format":       "apotheosis-build",
		"version":      version,
		"channel":      channel,
		"sha256":       sum,
		"size":         n,
		"published_at": now(),
	}
	mraw, _ := json.Marshal(manifest)
	key, err := s.cfg.signKey()
	if err != nil {
		s.flash(w, r, "签名密钥无效", true)
		return
	}
	sig := ed25519.Sign(key, mraw)

	var id string
	err = s.st.Write(func(d *Data) {
		id = d.nextID("b")
		d.Builds[id] = &Build{
			ID: id, Version: version, Channel: channel, File: name, Size: n, SHA256: sum,
			Notes: notes, PublishedAt: now(), PublishedBy: s.cfg.AdminUser, Status: "active",
			Force: force, Sig: b64(sig), Manifest: string(mraw),
		}
		audit(d, s.cfg.AdminUser, "build.publish", version, fmt.Sprintf("size=%d sha=%s", n, short(sum)), clientIP(r))
	})
	if err != nil {
		s.flash(w, r, "写入记录失败："+err.Error(), true)
		return
	}
	s.flash(w, r, fmt.Sprintf("已发布 %s（%s，%.1f MB，sha256 %s）", version, channel, float64(n)/(1<<20), short(sum)), false)
}

func (s *Server) handleAdminBuildAction(w http.ResponseWriter, r *http.Request) {
	_ = r.ParseForm()
	id := r.FormValue("id")
	op := r.FormValue("op")
	_ = s.st.Write(func(d *Data) {
		b := d.Builds[id]
		if b == nil {
			return
		}
		switch op {
		case "retire":
			b.Status = "retired"
		case "activate":
			b.Status = "active"
		case "delete":
			_ = os.Remove(filepath.Join(s.cfg.DataDir, "builds", b.File))
			delete(d.Builds, id)
		}
		audit(d, s.cfg.AdminUser, "build."+op, id, b.Version, clientIP(r))
	})
	http.Redirect(w, r, "/admin/builds", http.StatusSeeOther)
}

func sortedBuildVersions(d *Data) []string {
	var out []string
	for _, b := range d.Builds {
		out = append(out, b.Version)
	}
	sort.Strings(out)
	return out
}
