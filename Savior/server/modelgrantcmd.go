package main

import (
	"bytes"
	"encoding/json"
	"flag"
	"fmt"
	"net/http"
	"net/url"
	"os"
	"strings"
	"time"
)

// modelgrant authorizes existing accounts for a model owned by this vendor.
func runModelGrant(args []string) int {
	f := flag.NewFlagSet("modelgrant", flag.ContinueOnError)
	server := f.String("server", "", "HTTPS server origin")
	vendor := f.String("vendor-id", "", "vendor ID")
	model := f.String("model-id", "", "owned model ID")
	accounts := f.String("accounts", "", "user:days,user:days")
	if f.Parse(args) != nil {
		return 2
	}
	token := os.Getenv("APOTH_VENDOR_TOKEN")
	u, err := url.Parse(*server)
	if err != nil || u.Scheme != "https" || u.Host == "" || !validVendorID(*vendor) || token == "" || !validModelID(*model) {
		fmt.Println("HTTPS server, vendor-id, model-id and APOTH_VENDOR_TOKEN required")
		return 2
	}
	list, err := parseVendorAccounts(*accounts)
	if err != nil || len(list) == 0 {
		fmt.Println("accounts format: user:days,user:days")
		return 2
	}
	raw, err := json.Marshal(map[string]any{"model_id": *model, "licenses": list})
	if err != nil {
		return 1
	}
	req, err := http.NewRequest(http.MethodPost, strings.TrimRight(*server, "/")+"/v1/vendor/grant", bytes.NewReader(raw))
	if err != nil {
		return 1
	}
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("X-Vendor-ID", *vendor)
	req.Header.Set("X-Vendor-Token", token)
	client := &http.Client{Timeout: 20 * time.Second, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	resp, err := client.Do(req)
	if err != nil {
		fmt.Println("request failed:", err)
		return 1
	}
	defer resp.Body.Close()
	var result map[string]any
	_ = json.NewDecoder(resp.Body).Decode(&result)
	if resp.StatusCode != 200 {
		fmt.Printf("grant failed: HTTP %d %v\n", resp.StatusCode, result)
		return 1
	}
	fmt.Printf("grant succeeded: model=%s accounts=%v\n", *model, result["licensed"])
	return 0
}
