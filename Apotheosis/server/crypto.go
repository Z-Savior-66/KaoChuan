package main

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"hash"
	"sync"
	"time"
)

// ---------------------------------------------------------------- envelope --

// Envelope mirrors the client wire format: HMAC over "v<.>ts<.>nonce<.>body".
type Envelope struct {
	V     int             `json:"v"`
	TS    int64           `json:"ts"`
	Nonce string          `json:"nonce"`
	Body  json.RawMessage `json:"body"`
	Sig   string          `json:"sig"`
	Sig2  string          `json:"sig2,omitempty"`
}

var (
	errBadSig = errors.New("BAD_SIG")
	errReplay = errors.New("REPLAY")
	errStale  = errors.New("STALE")
)

func macInput(v int, ts int64, nonce string, body []byte) []byte {
	head := fmt.Sprintf("v%d.%d.%s.", v, ts, nonce)
	out := make([]byte, 0, len(head)+len(body))
	out = append(out, head...)
	return append(out, body...)
}

func hmacHex(secret string, msg []byte) string {
	m := hmac.New(sha256.New, []byte(secret))
	m.Write(msg)
	return hex.EncodeToString(m.Sum(nil))
}

func randRead(b []byte) (int, error) { return rand.Read(b) }

func newNonce() string {
	b := make([]byte, 16)
	_, _ = rand.Read(b)
	return b64(b)
}

func signBody(secret string, body any) (Envelope, error) {
	raw, err := json.Marshal(body)
	if err != nil {
		return Envelope{}, err
	}
	env := Envelope{V: 1, TS: time.Now().Unix(), Nonce: newNonce(), Body: raw}
	env.Sig = hmacHex(secret, macInput(env.V, env.TS, env.Nonce, raw))
	env.Sig2 = signResponse(macInput(env.V, env.TS, env.Nonce, raw))
	return env, nil
}

// replayCache keeps nonces for twice the accepted time window.
type replayCache struct {
	mu   sync.Mutex
	seen map[string]time.Time
	ttl  time.Duration
}

func newReplayCache(ttl time.Duration) *replayCache {
	return &replayCache{seen: make(map[string]time.Time), ttl: ttl}
}

func (c *replayCache) hit(nonce string) bool {
	now := time.Now()
	c.mu.Lock()
	defer c.mu.Unlock()
	for k, t := range c.seen {
		if now.Sub(t) > c.ttl {
			delete(c.seen, k)
		}
	}
	if _, ok := c.seen[nonce]; ok {
		return true
	}
	c.seen[nonce] = now
	return false
}

func verifyEnvelope(secret string, env Envelope, window time.Duration, cache *replayCache) error {
	want := hmacHex(secret, macInput(env.V, env.TS, env.Nonce, env.Body))
	if subtle.ConstantTimeCompare([]byte(want), []byte(env.Sig)) != 1 {
		return errBadSig
	}
	if window > 0 {
		if d := time.Since(time.Unix(env.TS, 0)); d > window || d < -window {
			return errStale
		}
	}
	if cache != nil && cache.hit(env.Nonce) {
		return errReplay
	}
	return nil
}

// --------------------------------------------------------------- passwords --

// pbkdf2SHA256 is RFC 2898 with SHA-256. Standard library only: the server
// ships as a single static binary with no module downloads at build time.
func pbkdf2SHA256(password, salt []byte, iter, keyLen int) []byte {
	prf := hmac.New(sha256.New, password)
	hashLen := prf.Size()
	blocks := (keyLen + hashLen - 1) / hashLen
	var out []byte
	buf := make([]byte, 4)
	for block := 1; block <= blocks; block++ {
		prf.Reset()
		prf.Write(salt)
		binary.BigEndian.PutUint32(buf, uint32(block))
		prf.Write(buf)
		u := prf.Sum(nil)
		t := make([]byte, len(u))
		copy(t, u)
		for i := 1; i < iter; i++ {
			prf.Reset()
			prf.Write(u)
			u = prf.Sum(u[:0])
			for j := range t {
				t[j] ^= u[j]
			}
		}
		out = append(out, t...)
	}
	return out[:keyLen]
}

const pbkdf2Iter = 310000

func hashPassword(pw, saltHex string) string {
	salt, err := hex.DecodeString(saltHex)
	if err != nil {
		return ""
	}
	d := pbkdf2SHA256([]byte(pw), salt, pbkdf2Iter, 32)
	return hex.EncodeToString(d)
}

func checkPassword(pw, saltHex, want string) bool {
	got := hashPassword(pw, saltHex)
	if got == "" || len(got) != len(want) {
		return false
	}
	return subtle.ConstantTimeCompare([]byte(got), []byte(want)) == 1
}

// ------------------------------------------------------------------ crypto --

func hkdfSHA256(secret, salt, info []byte, length int) []byte {
	extract := hmac.New(sha256.New, salt)
	extract.Write(secret)
	prk := extract.Sum(nil)
	var out, prev []byte
	for i := byte(1); len(out) < length; i++ {
		m := hmac.New(sha256.New, prk)
		m.Write(prev)
		m.Write(info)
		m.Write([]byte{i})
		prev = m.Sum(nil)
		out = append(out, prev...)
	}
	return out[:length]
}

func aesGCMSeal(key, plain, aad []byte) ([]byte, error) {
	block, err := aes.NewCipher(key)
	if err != nil {
		return nil, err
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	nonce := make([]byte, gcm.NonceSize())
	if _, err := rand.Read(nonce); err != nil {
		return nil, err
	}
	return gcm.Seal(nonce, nonce, plain, aad), nil
}

func aesGCMOpen(key, sealed, aad []byte) ([]byte, error) {
	block, err := aes.NewCipher(key)
	if err != nil {
		return nil, err
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	if len(sealed) < gcm.NonceSize() {
		return nil, errors.New("short ciphertext")
	}
	nonce, body := sealed[:gcm.NonceSize()], sealed[gcm.NonceSize():]
	return gcm.Open(nil, nonce, body, aad)
}

func sha256Hex(b []byte) string {
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}

type sha256Writer struct{ h hash.Hash }

func newSHA256() *sha256Writer { return &sha256Writer{h: sha256.New()} }

func (w *sha256Writer) Write(p []byte) (int, error) { return w.h.Write(p) }

func (w *sha256Writer) Hex() string { return hex.EncodeToString(w.h.Sum(nil)) }

// ------------------------------------------------- chunked model container --

// 模型包格式（客户端按同一份说明实现解密）：
//
//	magic   "APOM"        4B
//	version 1             1B
//	chunk   1<<20         4B LE
//	base    8B 随机
//	records: nonce(12B = base||counter LE) + AES-256-GCM(plain chunk) + tag
//
// 每块的 AAD 绑定 model_id 与块序号，块乱序/拼接/截断都会解密失败。
// modelMagic / chunk 常量在 modelpack.go

func sealModelChunk(key []byte, modelID string, idx uint32, base, plain []byte) ([]byte, error) {
	block, err := aes.NewCipher(key)
	if err != nil {
		return nil, err
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	nonce := modelChunkNonce(base, idx)
	return gcm.Seal(nonce, nonce, plain, modelAAD(modelID, idx)), nil
}

func openModelChunk(key []byte, modelID string, idx uint32, rec []byte) ([]byte, error) {
	block, err := aes.NewCipher(key)
	if err != nil {
		return nil, err
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	if len(rec) < gcm.NonceSize() {
		return nil, errors.New("short record")
	}
	nonce, body := rec[:gcm.NonceSize()], rec[gcm.NonceSize():]
	return gcm.Open(nil, nonce, body, modelAAD(modelID, idx))
}

func fileKey(master []byte, modelID string) []byte {
	return hkdfSHA256(master, []byte("apotheosis/model/"+modelID), []byte("content"), 32)
}

// wrapKeyFor ties a content key to one device + license window, so a leaked
// model package is useless on another machine.
//
// 包装密钥由 app_secret_k1 派生：服务端有 k1，客户端也持有同一份 k1，
// 因此客户端能解包而 model_master 永远不出服务端。
func wrapKeyFor(master []byte, contentKey []byte, modelID, hwid, licenseID string, expireAt int64) (string, error) {
	wrap := hkdfSHA256(master, []byte("wrap/"+modelID+"|"+hwid+"|"+licenseID), []byte(fmt.Sprintf("%d", expireAt)), 32)
	sealed, err := aesGCMSeal(wrap, contentKey, []byte("model-key|"+modelID+"|"+hwid+"|"+licenseID))
	if err != nil {
		return "", err
	}
	return b64(sealed), nil
}

func unwrapKeyFor(master []byte, wrapped, modelID, hwid, licenseID string, expireAt int64) ([]byte, error) {
	raw, err := unb64(wrapped)
	if err != nil {
		return nil, err
	}
	wrap := hkdfSHA256(master, []byte("wrap/"+modelID+"|"+hwid+"|"+licenseID), []byte(fmt.Sprintf("%d", expireAt)), 32)
	return aesGCMOpen(wrap, raw, []byte("model-key|"+modelID+"|"+hwid+"|"+licenseID))
}
