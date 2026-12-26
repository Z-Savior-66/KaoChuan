package main

import (
	"net"
	"net/http"
	"sort"
	"strings"
	"sync"
)

// 后台管理模型商：建 ID / 生成令牌 / 轮换 / 禁用。
// 令牌只在生成那一刻显示一次，配置里存 sha256。

type vendorRow struct {
	ID     string
	HasKey bool
}

func (s *Server) vendorList() []vendorRow {
	s.vendorMu.RLock()
	defer s.vendorMu.RUnlock()
	rows := make([]vendorRow, 0, len(s.cfg.VendorKeys))
	for id, hash := range s.cfg.VendorKeys {
		rows = append(rows, vendorRow{ID: id, HasKey: hash != ""})
	}
	sort.Slice(rows, func(i, j int) bool { return rows[i].ID < rows[j].ID })
	return rows
}

func (s *Server) handleAdminVendors(w http.ResponseWriter, r *http.Request) {
	s.renderVendorPage(w, r, "", "")
}

func (s *Server) renderVendorPage(w http.ResponseWriter, r *http.Request, vendorID, token string) {
	var data map[string]any
	configCode := ""
	if vendorID != "" && token != "" {
		configCode = "APOTH-V1:" + vendorID + ":" + token
	}
	s.st.Read(func(d *Data) {
		// 每个模型商名下有多少模型
		owned := map[string]int{}
		for _, m := range d.Models {
			if m.OwnerVendor != "" {
				owned[m.OwnerVendor]++
			}
		}
		data = map[string]any{
			"Title":            "模型商",
			"Vendors":          s.vendorList(),
			"Owned":            owned,
			"IssuedToken":      token,
			"IssuedConfigCode": configCode,
		}
	})
	w.Header().Set("Cache-Control", "no-store")
	s.render(w, r, "vendors", data)
}

func isValidVendorID(id string) bool {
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

func (s *Server) handleAdminVendorAction(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Redirect(w, r, "/admin/vendors", http.StatusSeeOther)
		return
	}
	_ = r.ParseForm()
	op := r.FormValue("op")
	id := strings.ToLower(strings.TrimSpace(r.FormValue("id")))
	if !isValidVendorID(id) {
		s.flash(w, r, "模型商 ID 只能小写字母/数字/-/_，最长 64", true)
		return
	}
	// 令牌生成在锁内完成，配置改写后再放锁
	s.vendorMu.Lock()
	if s.cfg.VendorKeys == nil {
		s.cfg.VendorKeys = map[string]string{}
	}
	_, exists := s.cfg.VendorKeys[id]
	previous := s.cfg.VendorKeys[id]
	var token string
	var msg string
	isErr := false
	switch op {
	case "add":
		if exists {
			msg, isErr = "该模型商已存在，用「轮换令牌」换新令牌", true
			break
		}
		var err error
		token, err = randHex(32)
		if err != nil {
			msg, isErr = "令牌生成失败", true
			break
		}
		s.cfg.VendorKeys[id] = vendorTokenHash(token)
		msg = "已创建模型商 " + id
	case "rotate":
		if !exists {
			msg, isErr = "模型商不存在", true
			break
		}
		var err error
		token, err = randHex(32)
		if err != nil {
			msg, isErr = "令牌生成失败", true
			break
		}
		s.cfg.VendorKeys[id] = vendorTokenHash(token)
		msg = "已为 " + id + " 生成新令牌"
	case "remove":
		if !exists {
			msg, isErr = "模型商不存在", true
			break
		}
		s.cfg.VendorKeys[id] = ""
		msg = "已禁用模型商 " + id + "（其名下模型保留，但不能再登记/授权）"
	default:
		msg, isErr = "未知操作", true
	}
	if !isErr {
		if err := s.cfg.save(s.cfgPath); err != nil {
			if exists {
				s.cfg.VendorKeys[id] = previous
			} else {
				delete(s.cfg.VendorKeys, id)
			}
			s.vendorMu.Unlock()
			s.flash(w, r, "写入配置失败："+err.Error(), true)
			_ = s.st.Write(func(d *Data) {
				audit(d, s.cfg.AdminUser, "vendor."+op, id, "config write failed", clientIP(r))
			})
			return
		}
	}
	s.vendorMu.Unlock()
	if !isErr {
		_ = s.st.Write(func(d *Data) {
			audit(d, s.cfg.AdminUser, "vendor."+op, id, "", clientIP(r))
		})
	}
	if token != "" && !isErr {
		s.renderVendorPage(w, r, id, token)
		return
	}
	s.flash(w, r, msg, isErr)
}

// saveConfig 原子写回 config.json，保留其它字段。
func (s *Server) saveConfig() error {
	s.vendorMu.RLock()
	defer s.vendorMu.RUnlock()
	return s.cfg.save(s.cfgPath)
}

// 供 authenticateVendor 读取（带读锁）
func (s *Server) vendorHash(id string) (string, bool) {
	s.vendorMu.RLock()
	defer s.vendorMu.RUnlock()
	h, ok := s.cfg.VendorKeys[id]
	return h, ok
}

var _ = net.IPv4len
var _ sync.Mutex
