package main

import (
	"crypto/subtle"
	"errors"
	"net/http"
	"strconv"
	"time"
)

// P10 agent 的独立鉴权：不依赖用户会话。
//
// 为什么必须独立：P10 正是在「账号被封禁 / 冻结 / 会话过期 / 用户没开启动器」
// 的时候才需要执行。如果 pull/ack 走 clientAuth，那么
//   1. 会话 15 分钟就过期，启动器一关 agent 立刻失去拉取能力；
//   2. 默认规则「调试器 2 次 → P3 设备拉黑 + P10」会先封设备，
//      clientAuth 里的 firstBan 直接让 session 失效。
// 结果就是指令下发永远停在「等待回执」，落地的东西也永远解不开。
//
// 因此 agent 用 k3 自签一个长期凭据：
//
//	X-Agent-Hwid: <hwid>
//	X-Agent-Ts:   <unix 秒>
//	X-Agent-Sig:  hex(hmac_sha256(k3, "agent.v1." + hwid + "." + ts))
//
// 该凭据只允许 pull / ack 两个端点，不能登录、不能取版本、不能取模型密钥。
const agentAuthWindow = 15 * time.Minute

func agentMACInput(hwid, ts string) []byte {
	return []byte("agent.v1." + hwid + "." + ts)
}

// AgentSignature 由 agent 侧计算同名凭据时复用。
func AgentSignature(k3, hwid string, ts int64) string {
	return hmacHex(k3, agentMACInput(hwid, strconv.FormatInt(ts, 10)))
}

// agentAuth 校验 agent 凭据并从 hwid 反查归属账号。
// 不检查封禁、冻结、到期：P10 的意义就是在这几种状态下继续生效。
func (s *Server) agentAuth(r *http.Request) (*Session, error) {
	hwid := r.Header.Get("X-Agent-Hwid")
	tsRaw := r.Header.Get("X-Agent-Ts")
	sig := r.Header.Get("X-Agent-Sig")
	if hwid == "" || tsRaw == "" || sig == "" {
		return nil, errors.New("NO_AGENT_AUTH")
	}
	ts, err := strconv.ParseInt(tsRaw, 10, 64)
	if err != nil {
		return nil, errors.New("BAD_AGENT_TS")
	}
	if d := time.Since(time.Unix(ts, 0)); d > agentAuthWindow || d < -agentAuthWindow {
		return nil, errors.New("STALE_AGENT_TS")
	}
	want := AgentSignature(s.cfg.AppSecretK3, hwid, ts)
	if subtle.ConstantTimeCompare([]byte(want), []byte(sig)) != 1 {
		return nil, errors.New("BAD_AGENT_SIG")
	}

	var username string
	s.st.Read(func(d *Data) {
		if dev := d.Devices[hwid]; dev != nil && dev.Username != "" {
			username = dev.Username
			return
		}
		for _, p := range d.Punishments {
			if p.HWID == hwid && p.Username != "" {
				username = p.Username
				return
			}
		}
		for _, sess := range d.Sessions {
			if sess.HWID == hwid && sess.Username != "" {
				username = sess.Username
				return
			}
		}
	})
	if username == "" {
		return nil, errors.New("UNKNOWN_AGENT_DEVICE")
	}
	return &Session{ID: "agent:" + hwid, Username: username, HWID: hwid}, nil
}

// punishAuth 先试用户会话，失败后退回 agent 凭据。
// agent 凭据在设备被封禁时仍然可用，保证「判决已下 → 一定能执能回执」。
func (s *Server) punishAuth(r *http.Request) (*Session, error) {
	if sess, _, err := s.clientAuth(r); err == nil {
		return sess, nil
	}
	return s.agentAuth(r)
}

