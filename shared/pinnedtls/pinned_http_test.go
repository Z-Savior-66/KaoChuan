package pinnedtls

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/hex"
	"encoding/pem"
	"io"
	"math/big"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

func generateTestCert(t *testing.T) (tls.Certificate, []byte, []byte) {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate key: %v", err)
	}
	tmpl := &x509.Certificate{
		SerialNumber: big.NewInt(1),
		Subject:      pkix.Name{CommonName: "127.0.0.1"},
		NotBefore:    time.Now().Add(-time.Hour),
		NotAfter:     time.Now().Add(24 * time.Hour),
		KeyUsage:     x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		IPAddresses:  []net.IP{net.ParseIP("127.0.0.1")},
		DNSNames:     []string{"localhost"},
	}
	der, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, &key.PublicKey, key)
	if err != nil {
		t.Fatalf("create cert: %v", err)
	}
	certPEM := pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der})
	keyDER, err := x509.MarshalECPrivateKey(key)
	if err != nil {
		t.Fatalf("marshal key: %v", err)
	}
	keyPEM := pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: keyDER})
	tlsCert, err := tls.X509KeyPair(certPEM, keyPEM)
	if err != nil {
		t.Fatalf("x509 key pair: %v", err)
	}
	return tlsCert, der, certPEM
}

func TestPinnedHttpIntegration(t *testing.T) {
	probe := os.Getenv("APOTH_PIN_PROBE")
	if probe == "" {
		t.Skip("APOTH_PIN_PROBE not set")
	}

	tlsCert, der, certPEM := generateTestCert(t)
	sum := sha256.Sum256(der)
	expectedPin := hex.EncodeToString(sum[:])

	pemFile := filepath.Join(t.TempDir(), "cert.pem")
	if err := os.WriteFile(pemFile, certPEM, 0600); err != nil {
		t.Fatalf("write pem: %v", err)
	}

	out, err := exec.Command(probe, "--fingerprint", pemFile).CombinedOutput()
	if err != nil {
		t.Fatalf("fingerprint probe failed: %v\n%s", err, string(out))
	}
	gotPin := strings.TrimSpace(string(out))
	if gotPin != expectedPin {
		t.Fatalf("fingerprint mismatch: got %q want %q", gotPin, expectedPin)
	}

	var badHits atomic.Int32
	var rejectMode atomic.Bool

	mux := http.NewServeMux()
	mux.HandleFunc("/probe", func(w http.ResponseWriter, r *http.Request) {
		if rejectMode.Load() {
			badHits.Add(1)
		}
		body, _ := io.ReadAll(r.Body)
		if r.Method != http.MethodPost || string(body) != "test-body" {
			http.Error(w, "bad request", http.StatusBadRequest)
			return
		}
		if r.Header.Get("X-Session") != "test-session" &&
			!(r.Header.Get("X-Vendor-ID") == "test-vendor" && r.Header.Get("X-Vendor-Token") == "test-token") {
			http.Error(w, "missing auth header", http.StatusUnauthorized)
			return
		}
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte("ok"))
	})
	mux.HandleFunc("/download", func(w http.ResponseWriter, r *http.Request) {
		if rejectMode.Load() {
			badHits.Add(1)
		}
		if r.Header.Get("X-Session") != "test-session" {
			http.Error(w, "unauthorized", http.StatusUnauthorized)
			return
		}
		w.Header().Set("Content-Type", "application/octet-stream")
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte{0x00, 0x01, 0xff})
	})

	srv := httptest.NewUnstartedServer(mux)
	srv.TLS = &tls.Config{
		Certificates: []tls.Certificate{tlsCert},
		MinVersion:   tls.VersionTLS12,
	}
	srv.StartTLS()
	defer srv.Close()

	// 1. 匹配指纹：所有四条调用链路（WinHTTP/Launcher、LicenseGate、Vendor、Binary GET）均须通过
	if out, err := exec.Command(probe, srv.URL, expectedPin, "ok").CombinedOutput(); err != nil {
		t.Fatalf("expected pin match to pass: %v\n%s", err, string(out))
	}

	// 2. 不匹配指纹：必须失败封闭，且服务端不得收到任何 HTTP 请求
	rejectMode.Store(true)
	wrongPin := strings.Repeat("0", 64)
	if bytes.Equal([]byte(wrongPin), []byte(expectedPin)) {
		wrongPin = strings.Repeat("f", 64)
	}
	if out, err := exec.Command(probe, srv.URL, wrongPin, "bad").CombinedOutput(); err != nil {
		t.Fatalf("expected wrong pin to fail closed: %v\n%s", err, string(out))
	}
	if hits := badHits.Load(); hits != 0 {
		t.Fatalf("wrong pin still leaked %d HTTP request(s) to server", hits)
	}
}
