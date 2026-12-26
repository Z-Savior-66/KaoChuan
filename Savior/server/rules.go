package main

import (
	"fmt"
	"strings"
	"time"
)

// ruleSubject returns the counter key scope for a rule: per machine.
func ruleSubject(ev *TelemetryEvent) string {
	if ev.HWID != "" {
		return "hwid:" + ev.HWID
	}
	return "account:" + ev.Username
}

func (s *Server) counterHit(d *Data, ruleID, subject string, windowSec int) int {
	key := ruleID + "|" + subject
	c := d.Counters[key]
	if c == nil || (windowSec > 0 && now()-c.First > int64(windowSec)) {
		c = &Counter{Key: key, First: now()}
		d.Counters[key] = c
	}
	c.Count++
	c.Last = now()
	return c.Count
}

func ruleMatches(r *Rule, ev *TelemetryEvent) bool {
	if !r.Enabled {
		return false
	}
	if r.Event != "*" && r.Event != ev.Event {
		return false
	}
	if r.MinSeverity > 0 && ev.Severity < r.MinSeverity {
		return false
	}
	for k, want := range r.Match {
		got, ok := ev.Bits[k]
		if !ok {
			return false
		}
		if want != "" && !strings.HasPrefix(got, want) {
			return false
		}
	}
	return true
}

// evaluateRules runs inside the store write lock; every action is applied
// through the same helpers the admin UI uses, so nothing bypasses auditing.
func (s *Server) evaluateRules(d *Data, ev *TelemetryEvent) []string {
	var results []string
	for _, r := range sortedRules(d) {
		if !ruleMatches(r, ev) {
			continue
		}
		count := s.counterHit(d, r.ID, ruleSubject(ev), r.WindowSec)
		if count < maxInt(1, r.CountGTE) {
			continue
		}
		if r.CooldownSec > 0 && r.LastFired != 0 && now()-r.LastFired < int64(r.CooldownSec) {
			continue
		}
		r.LastFired = now()
		r.Fires++
		if r.DryRun {
			results = append(results, fmt.Sprintf("[dry-run] %s", r.Name))
			audit(d, "rule:"+r.ID, "rule.dryrun", ev.Username, r.Name, ev.IP)
			continue
		}
		for _, a := range r.Actions {
			desc := s.applyAction(d, ev, r, a)
			if desc != "" {
				results = append(results, desc)
			}
		}
		audit(d, "rule:"+r.ID, "rule.fire", ev.Username,
			fmt.Sprintf("%s event=%s count=%d", r.Name, ev.Event, count), ev.IP)
	}
	return results
}

func (s *Server) applyAction(d *Data, ev *TelemetryEvent, r *Rule, a RuleAction) string {
	ttl := a.TTL
	until := int64(0)
	if ttl > 0 {
		until = now() + int64(ttl)*3600
	}
	switch a.Type {
	case "ban":
		scope := a.Scope
		if scope == "" {
			scope = "hwid"
		}
		value := ev.HWID
		switch scope {
		case "account":
			value = ev.Username
		case "ip":
			value = ev.IP
		}
		if value == "" {
			return ""
		}
		if findBan(d, scope, value) != nil {
			return ""
		}
		id := d.nextID("ban")
		reason := a.Reason
		if reason == "" {
			reason = r.Name
		}
		d.Bans[id] = &Ban{
			ID: id, Scope: scope, Value: value, Reason: reason, Level: a.Level,
			Evidence: fmt.Sprintf("rule=%s event=%s", r.ID, ev.Event), Until: until,
			CreatedBy: "rule:" + r.ID, CreatedAt: now(), Active: true,
		}
		// 拉黑即踢线
		for _, sess := range d.Sessions {
			if sess.Username == ev.Username {
				sess.Revoked = true
			}
		}
		return fmt.Sprintf("封禁 %s=%s（%s）", scope, short(value), reason)
	case "punish":
		preset := a.Preset
		if preset == "" {
			preset = "net-hang"
		}
		p := s.createPunishment(d, ev.Username, ev.HWID, preset, ttl, a.Reason, "rule:"+r.ID, r.Name)
		return fmt.Sprintf("P10 %s → %s:%d", describePreset(preset), "127.0.0.1", p.Port)
	case "degrade":
		module := a.Message
		if module == "" {
			module = "all"
		}
		id := d.nextID("dg")
		d.Degrades[id] = &Degrade{
			ID: id, Username: ev.Username, HWID: ev.HWID, Module: module,
			Reason: a.Reason, CreatedAt: now(), Until: until, Active: true,
		}
		return "降级模块 " + module
	case "revoke":
		n := 0
		for _, sess := range d.Sessions {
			if sess.Username == ev.Username && !sess.Revoked {
				sess.Revoked = true
				n++
			}
		}
		return fmt.Sprintf("吊销 %d 个会话", n)
	case "freeze":
		if acc := d.Accounts[ev.Username]; acc != nil {
			acc.Status = "frozen"
			return "账号冻结"
		}
	case "release":
		for _, p := range d.Punishments {
			if p.Username == ev.Username && p.Active {
				s.releasePunishment(d, p.ID, "rule:"+r.ID)
			}
		}
		return "解除 P10"
	case "notify":
		return "标记：" + a.Message
	}
	return ""
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}

func timeString(ts int64) string {
	if ts == 0 {
		return "永久"
	}
	return time.Unix(ts, 0).Format("2006-01-02 15:04")
}
