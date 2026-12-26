package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"math/big"
	"sync"
)

// 响应签名用 ECDSA P-256：私钥只在服务端 config.json 里，客户端只带公钥。
// CNG（Windows）对 P-256 支持成熟，客户端用 BCryptVerifySignature 即可验签。
// 这样"伪造服务端响应"这件事不再依赖客户端里有没有对称密钥。

var (
	respMu  sync.RWMutex
	respKey *ecdsa.PrivateKey
)

// newResponseKey 生成一对新密钥，返回 32B 私钥标量（hex）和 65B 未压缩公钥（hex）。
func newResponseKey() (string, string, error) {
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return "", "", err
	}
	d := make([]byte, 32)
	priv.D.FillBytes(d)
	pub := elliptic.Marshal(elliptic.P256(), priv.X, priv.Y) // 04 || X || Y
	return hex.EncodeToString(d), hex.EncodeToString(pub), nil
}

func setResponseKey(privHex string) error {
	raw, err := hex.DecodeString(privHex)
	if err != nil || len(raw) != 32 {
		return errors.New("invalid response signing key")
	}
	curve := elliptic.P256()
	d := new(big.Int).SetBytes(raw)
	if d.Sign() <= 0 || d.Cmp(curve.Params().N) >= 0 {
		return errors.New("invalid response signing key")
	}
	x, y := curve.ScalarBaseMult(raw)
	priv := &ecdsa.PrivateKey{PublicKey: ecdsa.PublicKey{Curve: curve, X: x, Y: y}}
	priv.D = d
	respMu.Lock()
	respKey = priv
	respMu.Unlock()
	return nil
}

func responsePublicKey() string {
	respMu.RLock()
	defer respMu.RUnlock()
	if respKey == nil {
		return ""
	}
	return hex.EncodeToString(elliptic.Marshal(elliptic.P256(), respKey.X, respKey.Y))
}

// signResponse 返回 r||s 的 64 字节 base64url；没配密钥时返回空串。
func signResponse(body []byte) string {
	respMu.RLock()
	priv := respKey
	respMu.RUnlock()
	if priv == nil {
		return ""
	}
	digest := sha256.Sum256(body)
	r, s, err := ecdsa.Sign(rand.Reader, priv, digest[:])
	if err != nil {
		return ""
	}
	out := make([]byte, 64)
	r.FillBytes(out[:32])
	s.FillBytes(out[32:])
	return b64(out)
}

// pubFromPriv 用私钥推导出 65 字节未压缩公钥（hex），用于自检配置是否一致。
func pubFromPriv(privHex string) (string, error) {
	raw, err := hex.DecodeString(privHex)
	if err != nil || len(raw) != 32 {
		return "", err
	}
	x, y := elliptic.P256().ScalarBaseMult(raw)
	pub := elliptic.Marshal(elliptic.P256(), x, y)
	return hex.EncodeToString(pub), nil
}
