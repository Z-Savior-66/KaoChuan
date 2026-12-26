package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

// 端到端：真的启动 bh-agent 进程，验证「下发 → 落地 → 回执 → 释放」整条链路。
//
// 只在回环上跑，并且强制 agent 使用 --no-apply：
// 不改系统代理、不开 WinDivert、不装计划任务，避免影响运行测试的机器本身。
//
// 需要设置 APOTH_AGENT_EXE 指向已编译好的 bh-agent.exe，否则跳过。
func TestAgentEndToEndAckAndRelease(t *testing.T) {
	agent := os.Getenv("APOTH_AGENT_EXE")
	if agent == "" {
		t.Skip("APOTH_AGENT_EXE not set")
	}
	if _, err := os.Stat(agent); err != nil {
		t.Skipf("agent binary missing: %v", err)
	}

	s, ts := newTestServer(t)
	admin, sid := adminClient(t, ts.URL)
	createAccount(t, admin, ts.URL, sid, "labuser", "lab-pass-1234")

	const hwid = "lab-hwid-0123456789"
	sess, _ := login(t, ts.URL, "labuser", "lab-pass-1234", hwid)
	if sess == "" {
		t.Fatal("login failed")
	}

	// 直接落一条 P10 指令（绕过规则引擎，专测执行链路）
	var punishID string
	_ = s.st.Write(func(d *Data) {
		p := s.createPunishment(d, "labuser", hwid, "net-hang", 0, "lab", "test", "")
		punishID = p.ID
	})

	home := t.TempDir()
	run := func(extra ...string) (string, error) {
		args := append([]string{
			"--ensure",
			"--server=" + ts.URL,
			"--secret=k3-test-secret",
			"--session=" + sess,
			"--hwid=" + hwid,
			"--home=" + home,
			"--no-apply",
		}, extra...)
		cmd := exec.Command(agent, args...)
		out, err := cmd.CombinedOutput()
		return string(out), err
	}

	// 1) 拉取并回执
	if out, err := run(); err != nil {
		t.Fatalf("agent ensure failed: %v\n%s", err, out)
	}
	ack := ackDetail(t, s, punishID)
	if !strings.HasPrefix(ack, "layer=l1") {
		t.Fatalf("expected ack with layer=l1, got %q", ack)
	}
	// 2) 落地状态必须写盘（重启后靠它复原）
	if _, err := os.Stat(filepath.Join(home, "state.dat")); err != nil {
		t.Fatalf("state file not written: %v", err)
	}

	// 3) 重复拉取：同一 punish_id 不应重复堆积回执
	if out, err := run(); err != nil {
		t.Fatalf("second ensure failed: %v\n%s", err, out)
	}
	if _, err := os.Stat(filepath.Join(home, "ack.dat")); err == nil {
		t.Fatalf("ack queue not drained after delivery")
	}

	// 4) 服务端释放 → agent 应回执 released 并清状态
	_ = s.st.Write(func(d *Data) { s.releasePunishment(d, punishID, "test") })
	if out, err := run(); err != nil {
		t.Fatalf("release ensure failed: %v\n%s", err, out)
	}
	if got := ackDetail(t, s, punishID); got != "released" {
		t.Fatalf("expected released ack, got %q", got)
	}
}

func ackDetail(t *testing.T, s *Server, id string) string {
	t.Helper()
	var detail string
	s.st.Read(func(d *Data) {
		if p := d.Punishments[id]; p != nil {
			detail = p.AckDetail
		}
	})
	return detail
}

// P10 的典型场景：账号已被封禁、会话已过期/踢掉，agent 仍然必须能拉指令并回执。
// 这条守护的是「下发一定会被执能回执」，也正是之前 clientAuth 单一路径下的真实故障。
func TestAgentAcksWhileBannedAndSessionDead(t *testing.T) {
	agent := os.Getenv("APOTH_AGENT_EXE")
	if agent == "" {
		t.Skip("APOTH_AGENT_EXE not set")
	}
	if _, err := os.Stat(agent); err != nil {
		t.Skipf("agent binary missing: %v", err)
	}

	s, ts := newTestServer(t)
	admin, sid := adminClient(t, ts.URL)
	createAccount(t, admin, ts.URL, sid, "banneduser", "lab-pass-1234")

	const hwid = "banned-hwid-abcdef"
	sess, _ := login(t, ts.URL, "banneduser", "lab-pass-1234", hwid)
	if sess == "" {
		t.Fatal("login failed")
	}

	var punishID string
	_ = s.st.Write(func(d *Data) {
		p := s.createPunishment(d, "banneduser", hwid, "net-hang", 0, "lab", "test", "")
		punishID = p.ID
		// 封设备 + 踢会话：模拟默认规则「调试器 2 次 → P3 拉黑 + P10」之后的真实状态
		d.Bans["lab-ban"] = &Ban{
			ID: "lab-ban", Scope: "hwid", Value: hwid, Reason: "lab",
			Level: 3, Active: true, CreatedAt: now(),
		}
		if live := d.Sessions[sess]; live != nil {
			live.Revoked = true
		}
	})

	home := t.TempDir()
	cmd := exec.Command(agent,
		"--ensure",
		"--server="+ts.URL,
		"--secret=k3-test-secret",
		"--session="+sess, // 已失效的会话：必须靠 agent 自己的 k3 凭据通过
		"--hwid="+hwid,
		"--home="+home,
		"--no-apply",
	)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("agent ensure failed: %v\n%s", err, out)
	}

	ack := ackDetail(t, s, punishID)
	if !strings.HasPrefix(ack, "layer=l1") {
		t.Fatalf("banned device did not ack, got %q", ack)
	}
}
