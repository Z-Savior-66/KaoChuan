package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"fmt"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"strings"
	"time"
)

// 上线版行为：只跑 HTTPS。
// 证书缺失时自动生成自签证书（SAN 覆盖 public_host 的主机名与本机所有 IP），
// 这样"替换 exe 就能跑"，不需要额外手工步骤。

func splitHostPortLoose(v string) string {
	if v == "" {
		return ""
	}
	if h, _, err := net.SplitHostPort(v); err == nil {
		return h
	}
	return v
}

// 证书 SAN 里应该包含的主机：public_host + 本机回环 + 本机所有网卡 IP
func certHosts(cfg *Config) []string {
	set := map[string]bool{}
	var out []string
	add := func(h string) {
		h = strings.TrimSpace(h)
		if h == "" || set[h] {
			return
		}
		set[h] = true
		out = append(out, h)
	}
	add(splitHostPortLoose(cfg.PublicHost))
	add("127.0.0.1")
	add("localhost")
	if addrs, err := net.InterfaceAddrs(); err == nil {
		for _, a := range addrs {
			if ipnet, ok := a.(*net.IPNet); ok && ipnet.IP.To4() != nil {
				add(ipnet.IP.String())
			}
		}
	}
	return out
}

func writeSelfSigned(certPath, keyPath string, hosts []string, days int) error {
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return err
	}
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if err != nil {
		return err
	}
	tmpl := &x509.Certificate{
		SerialNumber:          serial,
		Subject:               pkix.Name{CommonName: hosts[0], Organization: []string{"Apotheosis"}},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().AddDate(0, 0, days),
		KeyUsage:              x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		BasicConstraintsValid: true,
		IsCA:                  true,
	}
	for _, h := range hosts {
		if ip := net.ParseIP(h); ip != nil {
			tmpl.IPAddresses = append(tmpl.IPAddresses, ip)
		} else {
			tmpl.DNSNames = append(tmpl.DNSNames, h)
		}
	}
	der, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, &priv.PublicKey, priv)
	if err != nil {
		return err
	}
	keyDER, err := x509.MarshalECPrivateKey(priv)
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(certPath), 0o755); err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(keyPath), 0o755); err != nil {
		return err
	}
	cert, err := os.OpenFile(certPath, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o644)
	if err != nil {
		return err
	}
	_, err = cert.Write(pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}))
	if closeErr := cert.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		_ = os.Remove(certPath)
		return err
	}
	key, err := os.OpenFile(keyPath, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		_ = os.Remove(certPath)
		return err
	}
	_, err = key.Write(pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: keyDER}))
	if closeErr := key.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		_ = os.Remove(certPath)
		_ = os.Remove(keyPath)
	}
	return err
}

// ensureTLS 保证 cert/key 存在；返回实际路径。
func ensureTLS(cfg *Config) (string, string, error) {
	certPath := cfg.TLSCert
	keyPath := cfg.TLSKey
	if certPath == "" {
		certPath = filepath.Join("certs", "cert.pem")
	}
	if keyPath == "" {
		keyPath = filepath.Join("certs", "key.pem")
	}
	_, certErr := os.Stat(certPath)
	_, keyErr := os.Stat(keyPath)
	if certErr == nil && keyErr == nil {
		cfg.TLSCert, cfg.TLSKey = certPath, keyPath
		return certPath, keyPath, nil
	}
	if certErr == nil || keyErr == nil {
		return "", "", fmt.Errorf("TLS certificate or private key is missing; existing files were not changed")
	}
	if !os.IsNotExist(certErr) || !os.IsNotExist(keyErr) {
		return "", "", fmt.Errorf("cannot inspect TLS files: certificate: %v; key: %v", certErr, keyErr)
	}
	if cfg.TLSCert != "" || cfg.TLSKey != "" {
		return "", "", fmt.Errorf("configured TLS certificate and key do not exist")
	}
	if err := writeSelfSigned(certPath, keyPath, certHosts(cfg), 3650); err != nil {
		return "", "", err
	}
	cfg.TLSCert, cfg.TLSKey = certPath, keyPath
	fmt.Printf("已自动生成自签证书: %s / %s\n", certPath, keyPath)
	return certPath, keyPath, nil
}

// tlsConfig 统一协议版本与套件基线。
func tlsConfig(certPath, keyPath string) (*tls.Config, error) {
	pair, err := tls.LoadX509KeyPair(certPath, keyPath)
	if err != nil {
		return nil, err
	}
	return &tls.Config{
		MinVersion:   tls.VersionTLS12,
		Certificates: []tls.Certificate{pair},
		NextProtos:   []string{"h2", "http/1.1"},
	}, nil
}
