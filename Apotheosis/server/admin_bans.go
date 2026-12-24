package main

import (
	"net/http"
	"sort"
	"strings"
)

// 封禁列表 + 解封。这是"误封自己"时唯一的自救入口，必须好用。

func (s *Server) handleAdminBans(w http.ResponseWriter, r *http.Request) {
	var data map[string]any
	s.st.Read(func(d *Data) {
		list := sortedBans(d)
		active := make([]*Ban, 0, len(list))
		history := make([]*Ban, 0, len(list))
		for _, b := range list {
			if b.Active && (b.Until == 0 || b.Until > now()) {
				active = append(active, b)
			} else {
				history = append(history, b)
			}
		}
		if len(history) > 100 {
			history = history[:100]
		}
		data = map[string]any{
			"Title":   "封禁",
			"Active":  active,
			"History": history,
		}
	})
	s.render(w, r, "bans", data)
}

func (s *Server) handleAdminBanAction(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Redirect(w, r, "/admin/bans", http.StatusSeeOther)
		return
	}
	_ = r.ParseForm()
	id := r.FormValue("id")
	op := r.FormValue("op")
	var msg string
	_ = s.st.Write(func(d *Data) {
		switch op {
		case "lift":
			if b := d.Bans[id]; b != nil {
				b.Active = false
				msg = "已解封 " + b.Scope + "=" + short(b.Value)
				audit(d, s.cfg.AdminUser, "ban.lift", id, b.Scope+"="+short(b.Value), clientIP(r))
			} else {
				msg = "记录不存在"
			}
		case "lift_all":
			n := 0
			for _, b := range d.Bans {
				if b.Active {
					b.Active = false
					n++
				}
			}
			for _, p := range d.Punishments {
				if p.Active {
					p.Active = false
					p.Released = now()
					p.ReleaseBy = s.cfg.AdminUser
					n++
				}
			}
			for _, a := range d.Accounts {
				if a.Status != "active" {
					a.Status = "active"
					n++
				}
			}
			msg = "已全部解除"
			audit(d, s.cfg.AdminUser, "ban.lift_all", "all", "", clientIP(r))
			_ = n
		case "lift_hwid":
			value := strings.TrimSpace(r.FormValue("value"))
			n := 0
			for _, b := range d.Bans {
				if b.Active && strings.EqualFold(b.Value, value) {
					b.Active = false
					n++
				}
			}
			for _, p := range d.Punishments {
				if p.Active && strings.EqualFold(p.HWID, value) {
					p.Active = false
					p.Released = now()
					p.ReleaseBy = s.cfg.AdminUser
					n++
				}
			}
			msg = "已按机器码解除 " + short(value)
			if n == 0 {
				msg = "该机器码没有生效中的封禁"
			}
			audit(d, s.cfg.AdminUser, "ban.lift_hwid", value, "", clientIP(r))
		}
	})
	s.flash(w, r, msg, msg == "记录不存在" || msg == "")
}

// clearBansForAccount 供账号页"解封"用：清掉该账号名下所有 hwid + 账号本身的封禁。
func clearBansForAccount(d *Data, username string) int {
	n := 0
	hwids := map[string]bool{}
	for _, dev := range d.Devices {
		if dev.Username == username {
			hwids[dev.HWID] = true
		}
	}
	for _, b := range d.Bans {
		if !b.Active {
			continue
		}
		if (b.Scope == "account" && strings.EqualFold(b.Value, username)) ||
			(b.Scope == "hwid" && hwids[b.Value]) {
			b.Active = false
			n++
		}
	}
	for _, p := range d.Punishments {
		if p.Active && strings.EqualFold(p.Username, username) {
			p.Active = false
			p.Released = now()
			p.ReleaseBy = "admin"
			n++
		}
	}
	return n
}

func sortedBansByCreated(d *Data) []*Ban {
	out := sortedBans(d)
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt > out[j].CreatedAt })
	return out
}

// handleAdminBanRelease 兼容旧路由 /admin/bans/release：按 id 解封一条。
func (s *Server) handleAdminBanRelease(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Redirect(w, r, "/admin/bans", http.StatusSeeOther)
		return
	}
	_ = r.ParseForm()
	id := r.FormValue("id")
	_ = s.st.Write(func(d *Data) {
		if b := d.Bans[id]; b != nil {
			b.Active = false
			audit(d, s.cfg.AdminUser, "ban.release", b.ID, b.Scope+"="+short(b.Value), clientIP(r))
		}
	})
	http.Redirect(w, r, "/admin/bans", http.StatusSeeOther)
}
