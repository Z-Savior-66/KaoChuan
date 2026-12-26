package main

import (
	"fmt"
	"net/http"
	"sort"
	"strings"
	"time"
)

// Display helpers keep protocol values unchanged and translate only the admin UI.
func adminLabel(value string) string {
	labels := map[string]string{
		"active": "正常", "frozen": "已冻结", "banned": "已封禁", "expired": "已到期",
		"retired": "已下架", "revoked": "已吊销", "released": "已解绑",
		"day": "日卡", "week": "周卡", "month": "月卡", "quarter": "季卡", "year": "年卡", "lifetime": "永久卡",
		"any": "全部版本", "stable": "稳定版", "beta": "测试版", "archive": "历史版",
		"hwid": "设备", "ip": "网络地址", "account": "账号",
		"online": "在线", "stale": "心跳超时", "offline": "离线", "restricted": "授权不可用",
		"ban": "封禁", "punish": "网络指令", "revoke": "踢下线", "freeze": "冻结账号",
		"degrade": "功能降级", "release": "解除限制", "notify": "仅记录",
		"all": "全部功能", "aim": "瞄准", "trigger": "扳机", "capture": "采集", "model": "模型",
		"debug_detected": "检测到调试器", "vm_detected": "检测到虚拟机", "integrity_fail": "完整性校验失败",
		"module_injected": "检测到模块注入", "hwid_tamper": "机器码异常", "vmp_unprotected": "保护校验异常",
		"beat_anomaly": "心跳异常", "*": "任意事件",
		"admin.login": "管理员登录", "account.create": "创建账号", "account.freeze": "冻结账号",
		"account.activate": "恢复账号", "account.ban": "封禁账号", "account.extend": "延长有效期",
		"account.resetpass": "重置密码", "account.unbind": "解绑设备", "account.unban": "解除封禁",
		"account.pin": "设置版本锁定", "account.kick": "踢下线", "login.fail": "登录失败",
		"auth.login": "客户端登录", "auth.logout": "客户端登出", "auth.password": "修改密码",
		"punish.issue": "创建网络指令记录", "punish.ack": "收到指令回执", "punish.release": "登记解除指令",
		"rule.create": "创建规则", "rule.enable": "启用规则", "rule.disable": "停用规则",
		"rule.dry": "切换演练", "rule.live": "切换正式", "rule.delete": "删除规则", "rule.fire": "规则触发",
		"settings.password": "修改管理员密码", "settings.policy": "修改运行参数",
		"login.ok": "客户端登录", "logout": "客户端登出", "password.change": "修改密码",
		"build.publish": "发布版本", "build.retire": "下架版本", "build.activate": "上架版本", "build.delete": "删除版本",
		"model.register": "登记模型", "model.grant": "发放模型授权", "model.license": "手工授权模型",
		"model.retire": "下架模型", "model.activate": "上架模型", "model.revoke_license": "吊销模型授权", "model.claim": "指定模型归属",
		"vendor.add": "创建模型商", "vendor.rotate": "轮换模型商令牌", "vendor.remove": "禁用模型商",
		"version.select": "选择客户端版本", "ban.lift": "解除封禁", "ban.lift_all": "解除全部封禁",
		"ban.lift_hwid": "解除设备封禁", "ban.release": "解除封禁", "rule.dryrun": "规则演练记录",
	}
	if label, ok := labels[value]; ok {
		return label
	}
	return value // Preserve custom event names and unknown values for diagnosis.
}

var adminZone = time.FixedZone("UTC+8", 8*60*60)

func adminTime(ts int64) string {
	if ts == 0 {
		return "—"
	}
	return time.Unix(ts, 0).In(adminZone).Format("2006-01-02 15:04:05")
}

func adminDeadline(ts int64) string {
	if ts == 0 {
		return "长期有效"
	}
	return adminTime(ts)
}

type adminSessionRow struct {
	Username, HWID, IP, ClientVer, Build, State string
	CreatedAt, LastBeat, ExpireAt               int64
}

func (s *Server) onlineWindow() int64 {
	s.configMu.RLock()
	beat := s.cfg.Heartbeat
	s.configMu.RUnlock()
	if beat <= 0 {
		beat = 300
	}
	return int64(beat) * 2
}

// Online is an estimate from recent login/heartbeat, never a socket assertion.
func adminSessionState(d *Data, sess *Session, at, window int64) string {
	if sess.Revoked || sess.ExpireAt <= at {
		return "offline"
	}
	acc := d.Accounts[sess.Username]
	if acc == nil || acc.Status != "active" || (acc.ExpireAt != 0 && acc.ExpireAt <= at) || firstBan(d, sess.HWID, sess.IP, sess.Username) != nil {
		return "restricted"
	}
	if sess.LastBeat <= 0 || sess.LastBeat > at+5 || at-sess.LastBeat > window {
		return "stale"
	}
	return "online"
}

func adminSessionRows(d *Data, at, window int64) []adminSessionRow {
	rows := make([]adminSessionRow, 0, len(d.Sessions))
	for _, sess := range d.Sessions {
		// Do not put bearer session tokens in page data.
		rows = append(rows, adminSessionRow{
			Username: sess.Username, HWID: sess.HWID, IP: sess.IP, ClientVer: sess.ClientVer, Build: sess.Build,
			CreatedAt: sess.CreatedAt, LastBeat: sess.LastBeat, ExpireAt: sess.ExpireAt,
			State: adminSessionState(d, sess, at, window),
		})
	}
	sort.Slice(rows, func(i, j int) bool {
		if rows[i].LastBeat != rows[j].LastBeat {
			return rows[i].LastBeat > rows[j].LastBeat
		}
		if rows[i].Username != rows[j].Username {
			return rows[i].Username < rows[j].Username
		}
		return rows[i].HWID < rows[j].HWID
	})
	return rows
}

type adminAccountRow struct {
	*Account
	DisplayStatus        string
	Online, BoundDevices int
	LastBeat             int64
}

func accountRows(d *Data, at, window int64, query, status, presence string) []adminAccountRow {
	rows := make([]adminAccountRow, 0, len(d.Accounts))
	query = strings.ToLower(strings.TrimSpace(query))
	online := map[string]int{}
	beats := map[string]int64{}
	for _, sess := range d.Sessions {
		if adminSessionState(d, sess, at, window) == "online" {
			online[sess.Username]++
		}
		if sess.LastBeat > beats[sess.Username] {
			beats[sess.Username] = sess.LastBeat
		}
	}
	devices := map[string]int{}
	deviceMatches := map[string]bool{}
	for _, dev := range d.Devices {
		if dev.Status == "active" {
			devices[dev.Username]++
		}
		if query != "" && strings.Contains(strings.ToLower(dev.HWID+" "+dev.LastIP), query) {
			deviceMatches[dev.Username] = true
		}
	}
	for _, acc := range sortedAccounts(d) {
		state := acc.Status
		if state == "active" && acc.ExpireAt != 0 && acc.ExpireAt <= at {
			state = "expired"
		}
		if status != "" && status != state {
			continue
		}
		if (presence == "online" && online[acc.Username] == 0) || (presence == "offline" && online[acc.Username] > 0) {
			continue
		}
		if query != "" && !strings.Contains(strings.ToLower(acc.Username+" "+acc.Note), query) && !deviceMatches[acc.Username] {
			continue
		}
		copyAcc := *acc
		rows = append(rows, adminAccountRow{&copyAcc, state, online[acc.Username], devices[acc.Username], beats[acc.Username]})
	}
	return rows
}

func (s *Server) handleAdminOnline(w http.ResponseWriter, r *http.Request) {
	query := strings.TrimSpace(r.URL.Query().Get("q"))
	state := r.URL.Query().Get("state")
	if state == "" {
		state = "online"
	}
	at, window := now(), s.onlineWindow()
	rows := []adminSessionRow{}
	counts := map[string]int{}
	users := map[string]bool{}
	s.st.Read(func(d *Data) {
		for _, row := range adminSessionRows(d, at, window) {
			counts[row.State]++
			if row.State == "online" {
				users[row.Username] = true
			}
			if state != "all" && state != row.State {
				continue
			}
			if query != "" && !strings.Contains(strings.ToLower(row.Username+" "+row.HWID+" "+row.IP+" "+row.Build+" "+row.ClientVer), strings.ToLower(query)) {
				continue
			}
			rows = append(rows, row)
		}
	})
	s.render(w, r, "online", map[string]any{
		"Title": "在线与会话", "Sessions": rows, "Counts": counts, "OnlineUsers": len(users),
		"Query": query, "State": state, "OnlineWindow": window, "SnapshotAt": at, "AutoRefresh": true,
	})
}

// Read-only interpretation: a stored active flag or a receipt is not proof of effect.
func adminPunishState(p *Punishment) string {
	if !p.Active {
		if strings.EqualFold(strings.TrimSpace(p.AckDetail), "released") {
			return "已收到恢复回执（待验证）"
		}
		return "已登记解除（恢复未确认）"
	}
	if p.ExpireAt != 0 && p.ExpireAt <= now() {
		return "已到期（恢复未确认）"
	}
	if p.AckAt != 0 {
		return "已收到回执（效果未验证）"
	}
	return "等待回执"
}

func adminScope(scope PunishScope) string {
	var parts []string
	for _, item := range []struct {
		enabled bool
		label   string
	}{
		{scope.WinINET, "浏览器代理"}, {scope.WinHTTP, "系统 HTTP 代理"}, {scope.Env, "环境变量代理"},
		{scope.PAC, "自动代理配置"}, {scope.Divert, "流量拦截"}, {scope.DNS, "域名解析"},
	} {
		if item.enabled {
			parts = append(parts, item.label)
		}
	}
	return firstNonEmpty(strings.Join(parts, "、"), "未记录")
}

func adminPersist(p PunishPersist) string {
	var parts []string
	for _, item := range []struct {
		enabled bool
		label   string
	}{
		{p.Task, "计划任务"}, {p.RunKey, "登录自启"}, {p.Service, "系统服务"}, {p.Watchdog, "守护进程"},
	} {
		if item.enabled {
			parts = append(parts, item.label)
		}
	}
	return firstNonEmpty(strings.Join(parts, "、"), "无")
}

func adminActionMessage(op string) string {
	return fmt.Sprintf("操作完成：%s", adminLabel("account."+op))
}
