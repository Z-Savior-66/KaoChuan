package main

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

// ------------------------------------------------------------------ models --

type Account struct {
	Username     string   `json:"username"`
	Salt         string   `json:"salt"`
	PassHash     string   `json:"pass_hash"`
	Plan         string   `json:"plan"`
	ExpireAt     int64    `json:"expire_at"` // 0 = 永久
	MaxDevices   int      `json:"max_devices"`
	Status       string   `json:"status"` // active | frozen | banned
	Note         string   `json:"note"`
	CreatedBy    string   `json:"created_by"`
	CreatedAt    int64    `json:"created_at"`
	LastLoginAt  int64    `json:"last_login_at"`
	PinnedBuild  string   `json:"pinned_build"`   // 指定版本，空=按通道
	AllowBuilds  []string `json:"allow_builds"`   // 白名单，空=全部允许
	BuildChannel string   `json:"build_channel"`  // stable | beta | any
	MustChange   bool     `json:"must_change"`    // 首登改密
	Models       []string `json:"models"`         // 授权模型 id
	MaxModelDays int      `json:"max_model_days"` // 单次可授权的模型天数上限
}

type Device struct {
	HWID      string `json:"hwid"`
	Username  string `json:"username"`
	HWIDParts string `json:"hwid_parts"`
	FirstSeen int64  `json:"first_seen"`
	LastSeen  int64  `json:"last_seen"`
	LastIP    string `json:"last_ip"`
	BindCount int    `json:"bind_count"`
	Status    string `json:"status"` // active | released | banned
}

type Session struct {
	ID         string `json:"id"`
	Username   string `json:"username"`
	HWID       string `json:"hwid"`
	IP         string `json:"ip"`
	ClientVer  string `json:"client_ver"`
	Build      string `json:"build"`
	CreatedAt  int64  `json:"created_at"`
	LastBeat   int64  `json:"last_beat"`
	ExpireAt   int64  `json:"expire_at"`
	Revoked    bool   `json:"revoked"`
	ReportedAt int64  `json:"reported_at"` // 最近一次遥测上报
}

type Ban struct {
	ID        string `json:"id"`
	Scope     string `json:"scope"` // hwid | ip | account
	Value     string `json:"value"`
	Reason    string `json:"reason"`
	Evidence  string `json:"evidence"`
	Level     int    `json:"level"` // 3 / 4 / 5 ...
	Until     int64  `json:"until"` // 0 = 永久
	CreatedBy string `json:"created_by"`
	CreatedAt int64  `json:"created_at"`
	Active    bool   `json:"active"`
}

type Build struct {
	ID          string `json:"id"`
	Version     string `json:"version"`
	Channel     string `json:"channel"` // stable | beta | archive
	File        string `json:"file"`
	Size        int64  `json:"size"`
	SHA256      string `json:"sha256"`
	Notes       string `json:"notes"`
	PublishedAt int64  `json:"published_at"`
	PublishedBy string `json:"published_by"`
	Status      string `json:"status"` // active | retired
	Force       bool   `json:"force"`
	MinClient   string `json:"min_client"`
	Sig         string `json:"sig"`      // ed25519 over manifest
	Manifest    string `json:"manifest"` // canonical json
}

// Model 只存元数据 + 密钥：加密后的模型文件由模型商自己发给客户，我们不落盘。
type Model struct {
	ID          string   `json:"id"`
	Name        string   `json:"name"`
	Version     string   `json:"version"`
	Size        int64    `json:"size"`       // 密文包大小
	SHA256      string   `json:"sha256"`     // 密文包哈希，客户端用来校验收到的文件
	KeySealed   string   `json:"key_sealed"` // 内容密钥，用 model_master 加密后存
	CreatedAt   int64    `json:"created_at"`
	CreatedBy   string   `json:"created_by"`
	OwnerVendor string   `json:"owner_vendor,omitempty"`
	AccessMode  string   `json:"access_mode,omitempty"` // ""|"explicit" | "all_active" | "plan"
	AllowPlans  []string `json:"allow_plans,omitempty"`
	Note        string   `json:"note"`
	Status      string   `json:"status"` // active | retired
}

type ModelLicense struct {
	ID        string `json:"id"`
	ModelID   string `json:"model_id"`
	Username  string `json:"username"`
	HWID      string `json:"hwid"`
	Days      int    `json:"days"`
	IssuedAt  int64  `json:"issued_at"`
	ExpireAt  int64  `json:"expire_at"`
	Status    string `json:"status"` // active | expired | revoked
	IssuedBy  string `json:"issued_by"`
	Note      string `json:"note"`
	Downloads int    `json:"downloads"`
}

type PunishScope struct {
	WinINET bool `json:"wininet"`
	WinHTTP bool `json:"winhttp"`
	Env     bool `json:"env"`
	PAC     bool `json:"pac"`
	Divert  bool `json:"divert"`
	DNS     bool `json:"dns"`
}

type PunishPersist struct {
	Task     bool `json:"task"`
	RunKey   bool `json:"runkey"`
	Service  bool `json:"service"`
	Watchdog bool `json:"watchdog"`
}

type Punishment struct {
	ID        string        `json:"id"`
	Username  string        `json:"username"`
	HWID      string        `json:"hwid"`
	Preset    string        `json:"preset"`
	Mode      string        `json:"mode"` // hang | rst | empty | drip
	Port      int           `json:"port"`
	Scope     PunishScope   `json:"scope"`
	Persist   PunishPersist `json:"persist"`
	Exempt    []string      `json:"exempt"`
	Evidence  string        `json:"evidence"`
	Reason    string        `json:"reason,omitempty"`
	IssuedBy  string        `json:"issued_by"`
	IssuedAt  int64         `json:"issued_at"`
	ExpireAt  int64         `json:"expire_at"`
	AckAt     int64         `json:"ack_at"`
	AckDetail string        `json:"ack_detail"`
	Released  int64         `json:"released_at"`
	ReleaseBy string        `json:"release_by"`
	Active    bool          `json:"active"`
}

// Degrade 是 P5/降级指令：客户端按 module 关掉对应功能，服务端不解释原因。
type Degrade struct {
	ID        string `json:"id"`
	Username  string `json:"username"`
	HWID      string `json:"hwid"`
	Module    string `json:"module"` // all | aim | trigger | capture | model
	Reason    string `json:"reason"`
	CreatedAt int64  `json:"created_at"`
	Until     int64  `json:"until"`
	Active    bool   `json:"active"`
}

type TelemetryEvent struct {
	ID       string            `json:"id"`
	TS       int64             `json:"ts"`
	Username string            `json:"username"`
	HWID     string            `json:"hwid"`
	Event    string            `json:"event"`
	Build    string            `json:"build"`
	Severity int               `json:"severity"`
	Bits     map[string]string `json:"bits"`
	IP       string            `json:"ip"`
	Actions  []string          `json:"actions"`
	Raw      string            `json:"raw"`
}

type RuleAction struct {
	Type    string `json:"type"` // ban | punish | revoke | freeze | degrade | release | notify
	Scope   string `json:"scope"`
	Level   int    `json:"level"`
	Reason  string `json:"reason"`
	TTL     int    `json:"ttl_hours"`
	Preset  string `json:"preset"`
	Message string `json:"message"`
}

type Rule struct {
	ID          string            `json:"id"`
	Name        string            `json:"name"`
	Event       string            `json:"event"` // telemetry event name, "*" = any
	CountGTE    int               `json:"count_gte"`
	WindowSec   int               `json:"window_sec"`
	Match       map[string]string `json:"match"` // bits key → expected prefix
	MinSeverity int               `json:"min_severity"`
	Actions     []RuleAction      `json:"actions"`
	CooldownSec int               `json:"cooldown_sec"`
	Enabled     bool              `json:"enabled"`
	DryRun      bool              `json:"dry_run"`
	LastFired   int64             `json:"last_fired"`
	Fires       int               `json:"fires"`
	CreatedAt   int64             `json:"created_at"`
}

type Counter struct {
	Key   string `json:"key"`
	Count int    `json:"count"`
	First int64  `json:"first"`
	Last  int64  `json:"last"`
}

type Audit struct {
	ID     string `json:"id"`
	TS     int64  `json:"ts"`
	Actor  string `json:"actor"`
	Action string `json:"action"`
	Target string `json:"target"`
	Detail string `json:"detail"`
	IP     string `json:"ip"`
}

type Data struct {
	Seq         int64                      `json:"seq"`
	Accounts    map[string]*Account        `json:"accounts"`
	Devices     map[string]*Device         `json:"devices"`
	Sessions    map[string]*Session        `json:"sessions"`
	Bans        map[string]*Ban            `json:"bans"`
	Builds      map[string]*Build          `json:"builds"`
	Models      map[string]*Model          `json:"models"`
	ModelLic    map[string]*ModelLicense   `json:"model_licenses"`
	Punishments map[string]*Punishment     `json:"punishments"`
	Degrades    map[string]*Degrade        `json:"degrades"`
	Telemetry   map[string]*TelemetryEvent `json:"telemetry"`
	Rules       map[string]*Rule           `json:"rules"`
	Counters    map[string]*Counter        `json:"counters"`
	Audit       map[string]*Audit          `json:"audit"`
}

func emptyData() *Data {
	return &Data{
		Accounts:    map[string]*Account{},
		Devices:     map[string]*Device{},
		Sessions:    map[string]*Session{},
		Bans:        map[string]*Ban{},
		Builds:      map[string]*Build{},
		Models:      map[string]*Model{},
		ModelLic:    map[string]*ModelLicense{},
		Punishments: map[string]*Punishment{},
		Degrades:    map[string]*Degrade{},
		Telemetry:   map[string]*TelemetryEvent{},
		Rules:       map[string]*Rule{},
		Counters:    map[string]*Counter{},
		Audit:       map[string]*Audit{},
	}
}

// --------------------------------------------------------------- container --

type Store struct {
	mu           sync.RWMutex
	path         string
	D            *Data
	dirty        bool
	flushRunning bool
	lastPrune    int64
}

func openStore(dir string) (*Store, error) {
	s := &Store{path: filepath.Join(dir, "store.json"), D: emptyData()}
	raw, err := os.ReadFile(s.path)
	if err != nil {
		if os.IsNotExist(err) {
			return s, nil
		}
		return nil, err
	}
	d := emptyData()
	if err := json.Unmarshal(raw, d); err != nil {
		return nil, fmt.Errorf("store %s: %w", s.path, err)
	}
	s.D = d
	return s, nil
}

func (s *Store) save() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.saveLocked()
}

func (s *Store) pruneExpiredLocked() {
	ts := now()
	if ts-s.lastPrune < 60 && len(s.D.Sessions) < 500 {
		return
	}
	s.lastPrune = ts
	cutoff := ts - 86400
	for id, sess := range s.D.Sessions {
		if (sess.Revoked || sess.ExpireAt < ts-3600) && sess.LastBeat < cutoff {
			delete(s.D.Sessions, id)
		}
	}
}

func (s *Store) saveLocked() error {
	s.pruneExpiredLocked()
	raw, err := json.Marshal(s.D)
	if err != nil {
		return err
	}
	tmp := s.path + ".tmp"
	if err := os.WriteFile(tmp, raw, 0o600); err != nil {
		return err
	}
	if err := os.Rename(tmp, s.path); err != nil {
		return err
	}
	s.dirty = false
	return nil
}

// Read runs fn with the read lock held.
func (s *Store) Read(fn func(d *Data)) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	fn(s.D)
}

// Write runs fn with the write lock held and persists the result immediately.
func (s *Store) Write(fn func(d *Data)) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	fn(s.D)
	return s.saveLocked()
}

// WriteDeferred runs fn under the write lock and schedules a coalesced disk
// flush so high-frequency heartbeats / polls don't stall a 2c2g server.
func (s *Store) WriteDeferred(fn func(d *Data)) {
	s.mu.Lock()
	fn(s.D)
	s.dirty = true
	startFlusher := !s.flushRunning
	if startFlusher {
		s.flushRunning = true
	}
	s.mu.Unlock()
	if startFlusher {
		go s.delayedFlush()
	}
}

func (s *Store) delayedFlush() {
	time.Sleep(3 * time.Second)
	s.mu.Lock()
	s.flushRunning = false
	if s.dirty {
		_ = s.saveLocked()
	}
	s.mu.Unlock()
}

func (d *Data) nextID(prefix string) string {
	d.Seq++
	return fmt.Sprintf("%s_%d_%s", prefix, d.Seq, randomSuffix())
}

func randomSuffix() string {
	b := make([]byte, 4)
	_, _ = randRead(b)
	return fmt.Sprintf("%x", b)
}

// ---------------------------------------------------------------- helpers --

func now() int64 { return time.Now().Unix() }

func activeAccount(a *Account) bool {
	if a == nil || a.Status != "active" {
		return false
	}
	return a.ExpireAt == 0 || a.ExpireAt > now()
}

func findBan(d *Data, scope, value string) *Ban {
	for _, b := range d.Bans {
		if !b.Active || b.Scope != scope {
			continue
		}
		if b.Until != 0 && b.Until < now() {
			continue
		}
		if strings.EqualFold(b.Value, value) {
			return b
		}
	}
	return nil
}

func sortedBuilds(d *Data) []*Build {
	out := make([]*Build, 0, len(d.Builds))
	for _, b := range d.Builds {
		out = append(out, b)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].PublishedAt == out[j].PublishedAt {
			return out[i].Version > out[j].Version
		}
		return out[i].PublishedAt > out[j].PublishedAt
	})
	return out
}

func sortedModels(d *Data) []*Model {
	out := make([]*Model, 0, len(d.Models))
	for _, m := range d.Models {
		out = append(out, m)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt > out[j].CreatedAt })
	return out
}

func sortedAccounts(d *Data) []*Account {
	out := make([]*Account, 0, len(d.Accounts))
	for _, a := range d.Accounts {
		out = append(out, a)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt > out[j].CreatedAt })
	return out
}

func sortedAudit(d *Data) []*Audit {
	out := make([]*Audit, 0, len(d.Audit))
	for _, a := range d.Audit {
		out = append(out, a)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].TS > out[j].TS })
	return out
}

func sortedTelemetry(d *Data, limit int) []*TelemetryEvent {
	out := make([]*TelemetryEvent, 0, len(d.Telemetry))
	for _, e := range d.Telemetry {
		out = append(out, e)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].TS > out[j].TS })
	if limit > 0 && len(out) > limit {
		out = out[:limit]
	}
	return out
}

func sortedRules(d *Data) []*Rule {
	out := make([]*Rule, 0, len(d.Rules))
	for _, r := range d.Rules {
		out = append(out, r)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt < out[j].CreatedAt })
	return out
}

func sortedBans(d *Data) []*Ban {
	out := make([]*Ban, 0, len(d.Bans))
	for _, b := range d.Bans {
		out = append(out, b)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt > out[j].CreatedAt })
	return out
}

func audit(d *Data, actor, action, target, detail, ip string) {
	id := fmt.Sprintf("a_%d_%s", d.Seq, randomSuffix())
	d.Audit[id] = &Audit{ID: id, TS: now(), Actor: actor, Action: action, Target: target, Detail: detail, IP: ip}
	if len(d.Audit) > 5000 {
		oldestID := ""
		var oldest int64 = 1 << 62
		for k, v := range d.Audit {
			if v.TS < oldest {
				oldest, oldestID = v.TS, k
			}
		}
		delete(d.Audit, oldestID)
	}
}
