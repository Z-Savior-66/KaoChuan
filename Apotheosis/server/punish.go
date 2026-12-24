package main

import "fmt"

// presetTable is the single source of truth for what a preset means. The
// client never decides these; it only executes what it is handed.
func presetTable(preset string) (mode string, scope PunishScope, persist PunishPersist) {
	scope = PunishScope{WinINET: true, WinHTTP: true, Env: true, PAC: true}
	persist = PunishPersist{Task: true, RunKey: true, Watchdog: true}
	switch preset {
	case "net-rst":
		return "rst", scope, persist
	case "net-empty":
		return "empty", PunishScope{WinINET: true, WinHTTP: true, Env: true}, persist
	case "net-drip":
		return "drip", scope, persist
	case "net-divert":
		scope.Divert = true
		scope.DNS = true
		persist.Service = true
		return "hang", scope, persist
	case "net-scope":
		return "hang", PunishScope{WinINET: true, WinHTTP: true}, PunishPersist{}
	case "net-hang", "":
		return "hang", scope, persist
	}
	return "hang", scope, persist
}

// derivePort keeps ports stable per machine without a fixed IOC.
func derivePort(hwid string) int {
	var h uint32 = 2166136261
	for i := 0; i < len(hwid); i++ {
		h ^= uint32(hwid[i])
		h *= 16777619
	}
	return 18080 + int(h%200)
}

func (s *Server) createPunishment(d *Data, username, hwid, preset string, ttlHours int, reason, by, evidence string) *Punishment {
	mode, scope, persist := presetTable(preset)
	id := d.nextID("p")
	p := &Punishment{
		ID: id, Username: username, HWID: hwid, Preset: preset, Mode: mode,
		Port: derivePort(hwid), Scope: scope, Persist: persist,
		Exempt:   []string{"127.0.0.1", s.cfg.PublicHost},
		Evidence: evidence, Reason: reason, IssuedBy: by, IssuedAt: now(),
		Active: true,
	}
	if ttlHours > 0 {
		p.ExpireAt = now() + int64(ttlHours)*3600
	}
	d.Punishments[id] = p
	return p
}

func (s *Server) releasePunishment(d *Data, id, by string) *Punishment {
	p := d.Punishments[id]
	if p == nil || !p.Active {
		return nil
	}
	p.Active = false
	p.Released = now()
	p.ReleaseBy = by
	return p
}

// directiveView is what a given machine must execute right now.
func (s *Server) directiveView(d *Data, username, hwid string) []map[string]any {
	out := make([]map[string]any, 0, 4)
	for _, p := range d.Punishments {
		if p.Username != username || p.HWID != hwid {
			continue
		}
		if p.Active && p.ExpireAt != 0 && p.ExpireAt <= now() {
			p.Active = false
			p.Released = now()
			p.ReleaseBy = "ttl"
		}
		if p.Active {
			out = append(out, map[string]any{
				"kind":      "blackhole",
				"punish_id": p.ID,
				"mode":      p.Mode,
				"port":      p.Port,
				"scope":     p.Scope,
				"persist":   p.Persist,
				"exempt":    p.Exempt,
				"expire_at": p.ExpireAt,
				"note":      p.Preset,
			})
			continue
		}
		// 释放票据保留 7 天，供离线机器上线后还原
		if p.Released != 0 && now()-p.Released < 7*86400 && p.AckDetail != "released" {
			out = append(out, map[string]any{
				"kind":        "release",
				"punish_id":   p.ID,
				"released_at": p.Released,
				"by":          p.ReleaseBy,
			})
		}
	}
	for _, g := range d.Degrades {
		if g.Username != username || !g.Active {
			continue
		}
		if g.HWID != "" && g.HWID != hwid {
			continue
		}
		if g.Until != 0 && g.Until < now() {
			continue
		}
		out = append(out, map[string]any{
			"kind":   "degrade",
			"id":     g.ID,
			"module": g.Module,
			"until":  g.Until,
			"note":   g.Reason,
		})
	}
	return out
}

func describePreset(preset string) string {
	mode, scope, persist := presetTable(preset)
	tag := mode
	if scope.Divert {
		tag += "+divert"
	}
	if scope.DNS {
		tag += "+dns"
	}
	if persist.Service {
		tag += "+service"
	}
	return fmt.Sprintf("%s（%s）", preset, tag)
}
