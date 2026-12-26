package main

import (
	"crypto/sha256"
	"crypto/subtle"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"net/http"
	"strconv"
	"strings"
)

func validVendorID(id string) bool {
	if len(id) == 0 || len(id) > 64 {
		return false
	}
	for _, c := range id {
		if !(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-' || c == '_') {
			return false
		}
	}
	return true
}
func validModelID(id string) bool {
	if len(id) == 0 || len(id) > 128 {
		return false
	}
	for _, c := range id {
		if !(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '-' || c == '_' || c == '.') {
			return false
		}
	}
	return true
}
func vendorTokenHash(token string) string {
	h := sha256.Sum256([]byte(token))
	return hex.EncodeToString(h[:])
}

func parseVendorAccounts(value string) ([]vendorLicense, error) {
	if strings.TrimSpace(value) == "" {
		return nil, nil
	}
	var result []vendorLicense
	for _, item := range strings.Split(value, ",") {
		parts := strings.Split(strings.TrimSpace(item), ":")
		if len(parts) != 2 || strings.TrimSpace(parts[0]) == "" {
			return nil, fmt.Errorf("accounts must use user:days")
		}
		days, err := strconv.Atoi(parts[1])
		if err != nil || days < 1 || days > 3650 {
			return nil, fmt.Errorf("invalid days")
		}
		result = append(result, vendorLicense{Username: strings.ToLower(strings.TrimSpace(parts[0])), Days: days})
	}
	return result, nil
}

func (s *Server) authenticateVendor(w http.ResponseWriter, r *http.Request) (string, bool) {
	if !s.rl.allow("vendor:" + clientIP(r)) {
		s.writeErr(w, 429, "RATE_LIMIT", "请求过于频繁")
		return "", false
	}
	id, token := r.Header.Get("X-Vendor-ID"), r.Header.Get("X-Vendor-Token")
	expected, present := s.vendorHash(id)
	expectedBytes, err := hex.DecodeString(expected)
	sum := sha256.Sum256([]byte(token))
	if !validVendorID(id) || !present || err != nil || len(expectedBytes) != len(sum) || len(token) != 64 || subtle.ConstantTimeCompare(expectedBytes, sum[:]) != 1 {
		s.writeErr(w, 403, "VENDOR_DENIED", "模型商身份无效")
		return "", false
	}
	return id, true
}

// grantVendorLicenses validates the entire batch before writing anything.
func grantVendorLicenses(d *Data, modelID, vendor string, licenses []vendorLicense) ([]string, error) {
	if len(licenses) > 1000 {
		return nil, fmt.Errorf("too many licenses")
	}
	seen := map[string]bool{}
	for _, l := range licenses {
		user := strings.ToLower(strings.TrimSpace(l.Username))
		if user == "" || d.Accounts[user] == nil || l.Days < 1 || l.Days > 3650 || seen[user] {
			return nil, fmt.Errorf("invalid license batch")
		}
		seen[user] = true
	}
	granted := make([]string, 0, len(licenses))
	for _, l := range licenses {
		user := strings.ToLower(strings.TrimSpace(l.Username))
		id := d.nextID("ml")
		d.ModelLic[id] = &ModelLicense{ID: id, ModelID: modelID, Username: user, Days: l.Days, IssuedAt: now(), ExpireAt: now() + int64(l.Days)*86400, Status: "active", IssuedBy: "vendor:" + vendor}
		granted = append(granted, user)
	}
	return granted, nil
}

func (s *Server) handleVendorGrant(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		s.writeErr(w, 405, "METHOD", "POST only")
		return
	}
	vendor, ok := s.authenticateVendor(w, r)
	if !ok {
		return
	}
	r.Body = http.MaxBytesReader(w, r.Body, 1<<20)
	var req struct {
		ModelID  string          `json:"model_id"`
		Licenses []vendorLicense `json:"licenses"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil || !validModelID(req.ModelID) || len(req.Licenses) == 0 {
		s.writeErr(w, 400, "BAD_BODY", "授权信息不完整")
		return
	}
	var result []string
	var actionErr error
	err := s.st.Write(func(d *Data) {
		m := d.Models[req.ModelID]
		if m == nil || m.OwnerVendor != vendor || m.Status != "active" {
			actionErr = fmt.Errorf("model unavailable")
			return
		}
		result, actionErr = grantVendorLicenses(d, req.ModelID, vendor, req.Licenses)
		if actionErr == nil {
			audit(d, "vendor:"+vendor, "model.grant", req.ModelID, fmt.Sprintf("licenses=%d", len(result)), clientIP(r))
		}
	})
	if err != nil {
		s.writeErr(w, 500, "INTERNAL", "保存失败")
		return
	}
	if actionErr != nil {
		s.writeErr(w, 403, "VENDOR_DENIED", "模型不可用或授权信息无效")
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "model_id": req.ModelID, "licensed": result})
}
