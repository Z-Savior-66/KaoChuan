//go:build modeltool

package main

import (
	"encoding/base64"
	"encoding/hex"
	"fmt"
	"os"
	"strconv"
	"strings"
)

type vendorLicense struct {
	Username string `json:"username"`
	Days     int    `json:"days"`
}

func b64(b []byte) string                { return base64.RawURLEncoding.EncodeToString(b) }
func unb64(s string) ([]byte, error)     { return base64.RawURLEncoding.DecodeString(s) }
func hexEncode(b []byte) string          { return hex.EncodeToString(b) }
func hexDecode(s string) ([]byte, error) { return hex.DecodeString(s) }
func validVendorID(id string) bool {
	if len(id) == 0 || len(id) > 64 {
		return false
	}
	for _, c := range id {
		if !(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-' || c == '_') {
			return false
		}
	}
	return true
}
func validModelID(id string) bool {
	if len(id) == 0 || len(id) > 128 {
		return false
	}
	for _, c := range id {
		if !(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '-' || c == '_' || c == '.') {
			return false
		}
	}
	return true
}
func parseVendorAccounts(value string) ([]vendorLicense, error) {
	if strings.TrimSpace(value) == "" {
		return nil, nil
	}
	var result []vendorLicense
	for _, item := range strings.Split(value, ",") {
		parts := strings.Split(strings.TrimSpace(item), ":")
		if len(parts) != 2 || strings.TrimSpace(parts[0]) == "" {
			return nil, fmt.Errorf("accounts must use user:days")
		}
		days, err := strconv.Atoi(parts[1])
		if err != nil || days < 1 || days > 3650 {
			return nil, fmt.Errorf("invalid days")
		}
		result = append(result, vendorLicense{Username: strings.ToLower(strings.TrimSpace(parts[0])), Days: days})
	}
	return result, nil
}
func main() {
	if len(os.Args) < 2 {
		fmt.Println("Usage: model-authorizer.exe modelpack|modelgrant [options]")
		os.Exit(2)
	}
	switch os.Args[1] {
	case "modelpack":
		os.Exit(runModelPack(os.Args[2:]))
	case "modelgrant":
		os.Exit(runModelGrant(os.Args[2:]))
	default:
		fmt.Println("Unknown command: use modelpack or modelgrant")
		os.Exit(2)
	}
}
