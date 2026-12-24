package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"flag"
	"fmt"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"strings"
	"time"
)

// tls-selfsign：生成一张自签服务器证书，SAN 里同时写 IPv4 与域名。
// 客户端仍须验证证书链与主机名；自签证书需要预先建立信任。
func runTLSSelfSign(args []string) int {
	fs := flag.NewFlagSet("tls-selfsign", flag.ContinueOnError)
	host := fs.String("host", "", "服务器 IP 或域名，多个用逗号分隔")
	out := fs.String("out", "certs", "输出目录")
	days := fs.Int("days", 3650, "有效期（天）")
	if fs.Parse(args) != nil {
		return 2
	}
	if strings.TrimSpace(*host) == "" {
		fmt.Println("用法: server.exe tls-selfsign -host 43.142.96.150 [-out certs] [-days 3650]")
		return 2
	}

	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		fmt.Println("生成私钥失败:", err)
		return 1
	}
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if err != nil {
		fmt.Println("生成序列号失败:", err)
		return 1
	}

	tmpl := &x509.Certificate{
		SerialNumber:          serial,
		Subject:               pkix.Name{CommonName: strings.Split(*host, ",")[0], Organization: []string{"Apotheosis"}},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().AddDate(0, 0, *days),
		KeyUsage:              x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		BasicConstraintsValid: true,
		IsCA:                  true,
	}
	for _, h := range strings.Split(*host, ",") {
		h = strings.TrimSpace(h)
		if h == "" {
			continue
		}
		if ip := net.ParseIP(h); ip != nil {
			tmpl.IPAddresses = append(tmpl.IPAddresses, ip)
		} else {
			tmpl.DNSNames = append(tmpl.DNSNames, h)
		}
	}
	if len(tmpl.IPAddresses) == 0 && len(tmpl.DNSNames) == 0 {
		fmt.Println("host 里没有可用的 IP 或域名")
		return 2
	}

	der, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, &priv.PublicKey, priv)
	if err != nil {
		fmt.Println("签发证书失败:", err)
		return 1
	}
	keyDER, err := x509.MarshalECPrivateKey(priv)
	if err != nil {
		fmt.Println("序列化私钥失败:", err)
		return 1
	}

	if err := os.MkdirAll(*out, 0o755); err != nil {
		fmt.Println("创建目录失败:", err)
		return 1
	}
	certPath := filepath.Join(*out, "cert.pem")
	keyPath := filepath.Join(*out, "key.pem")
	cert, err := os.OpenFile(certPath, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o644)
	if err != nil {
		fmt.Println("证书已存在或无法创建:", err)
		return 1
	}
	_, err = cert.Write(pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}))
	if closeErr := cert.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		_ = os.Remove(certPath)
		fmt.Println("写证书失败:", err)
		return 1
	}
	key, err := os.OpenFile(keyPath, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		_ = os.Remove(certPath)
		fmt.Println("私钥已存在或无法创建:", err)
		return 1
	}
	_, err = key.Write(pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: keyDER}))
	if closeErr := key.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		_ = os.Remove(certPath)
		_ = os.Remove(keyPath)
		fmt.Println("写私钥失败:", err)
		return 1
	}

	fmt.Println("已生成自签证书")
	fmt.Println("  cert:", certPath)
	fmt.Println("  key :", keyPath)
	fmt.Printf("  SAN : %s\n", strings.Join(append(tmpl.DNSNames, func() []string {
		var ips []string
		for _, ip := range tmpl.IPAddresses {
			ips = append(ips, ip.String())
		}
		return ips
	}()...), ", "))
	fmt.Println()
	fmt.Println("config.json 里填：")
	fmt.Printf("  \"listen\": \":8443\",\n  \"tls_cert\": \"%s\",\n  \"tls_key\": \"%s\"\n", certPath, keyPath)
	fmt.Println()
	fmt.Println("客户端构建服务器地址：")
	fmt.Printf("  https://%s:8443\n", strings.Split(*host, ",")[0])
	fmt.Println()
	fmt.Println("客户端必须信任此证书且主机名匹配；也可使用受信任 CA 签发的证书。")
	return 0
}
