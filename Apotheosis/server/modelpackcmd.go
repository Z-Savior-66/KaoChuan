package main

import (
	"bytes"
	"encoding/json"
	"flag"
	"fmt"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"time"
)

// 模型商用的加密授权器：本地加密 onnx/engine → 生成 .apom → 把密钥和授权账号登记到服务端。
// 用法：
//
// Use HTTPS and provide vendor credentials through APOTH_VENDOR_TOKEN.
//
// 只加密不登记：-server 留空。
func runModelPack(args []string) int {
	fs := flag.NewFlagSet("modelpack", flag.ExitOnError)
	in := fs.String("in", "", "输入模型文件（.onnx/.engine）")
	out := fs.String("out", "", "输出 .apom")
	id := fs.String("id", "", "模型 id（服务端与客户端都用它对应）")
	name := fs.String("name", "", "模型名称（展示用）")
	version := fs.String("version", "1.0", "模型版本")
	keyHex := fs.String("key", "", "内容密钥 32B hex；留空则随机生成")
	server := fs.String("server", "", "服务端地址；留空则只加密不登记")
	token := fs.String("token", "", "vendor_token")
	vendorID := fs.String("vendor-id", "", "模型商 ID")
	accounts := fs.String("accounts", "", "授权账号，格式 user:days,user:days")
	note := fs.String("note", "", "备注")
	_ = fs.Parse(args)
	if *token == "" {
		*token = os.Getenv("APOTH_VENDOR_TOKEN")
	}
	if *server != "" {
		u, err := url.Parse(*server)
		if err != nil || u.Scheme != "https" || u.Host == "" || !validVendorID(*vendorID) || *token == "" {
			fmt.Println("登记需要 HTTPS 地址、-vendor-id 和 APOTH_VENDOR_TOKEN")
			return 2
		}
	}

	if *in == "" || *out == "" || !validModelID(*id) || (*server != "" && *name == "") {
		fmt.Println("必填: -in -out -id")
		return 2
	}
	lics, err := parseVendorAccounts(*accounts)
	if err != nil {
		fmt.Println("授权账号格式错误:", err)
		return 2
	}
	ext := strings.ToLower(filepath.Ext(*in))
	if (ext != ".onnx" && ext != ".engine") || !strings.HasSuffix(strings.ToLower(*out), ext+".apom") {
		fmt.Println("输出文件名必须以 .onnx.apom 或 .engine.apom 结尾，并与输入类型一致")
		return 2
	}
	key := make([]byte, 32)
	if *keyHex != "" {
		raw, err := hexDecode(*keyHex)
		if err != nil || len(raw) != 32 {
			fmt.Println("key 必须是 64 位十六进制")
			return 2
		}
		key = raw
	} else {
		if _, err := randRead(key); err != nil {
			fmt.Println("生成密钥失败:", err)
			return 1
		}
	}

	sum, err := encryptModel(key, *id, *in, *out)
	if err != nil {
		fmt.Println("加密失败:", err)
		return 1
	}
	st, _ := os.Stat(*out)
	fmt.Println("加密完成")
	fmt.Println("  model_id   :", *id)
	if *server == "" {
		fmt.Println("  content_key:", hexEncode(key))
	}
	fmt.Println("  sha256     :", sum)
	fmt.Println("  size       :", st.Size())
	fmt.Println("  输出       :", *out)

	if *server == "" {
		fmt.Println("\n未指定 -server，只加密未登记。把上面的 model_id / content_key / sha256 手工填到后台即可。")
		return 0
	}
	if *token == "" {
		fmt.Println("\n指定了 -server 但没有 -token，无法登记")
		return 2
	}
	u, err := url.Parse(*server)
	if err != nil || u.Scheme != "https" || u.Host == "" {
		fmt.Println("登记服务器必须使用 HTTPS")
		return 2
	}

	payload := map[string]any{
		"model": map[string]any{
			"id": *id, "name": *name, "version": *version,
			"size": st.Size(), "sha256": sum, "key": hexEncode(key), "note": *note,
		},
		"licenses": lics,
	}
	body, _ := json.Marshal(payload)
	req, err := http.NewRequest(http.MethodPost, strings.TrimRight(*server, "/")+"/v1/vendor/register", bytes.NewReader(body))
	if err != nil {
		fmt.Println("请求构造失败:", err)
		return 1
	}
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("X-Vendor-Token", *token)
	req.Header.Set("X-Vendor-ID", *vendorID)
	client := &http.Client{Timeout: 20 * time.Second, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	resp, err := client.Do(req)
	if err != nil {
		fmt.Println("登记失败（网络）:", err)
		fmt.Println("登记结果未知，请管理员先核对该模型编号；若未登记，请用新编号重新加密登记。")
		return 1
	}
	defer resp.Body.Close()
	var out2 map[string]any
	_ = json.NewDecoder(resp.Body).Decode(&out2)
	if resp.StatusCode != 200 {
		fmt.Printf("登记失败: HTTP %d %v\n", resp.StatusCode, out2)
		fmt.Println("请核对模型编号和授权后，使用新编号重新加密登记。")
		return 1
	}
	fmt.Println("\n已登记到服务端")
	fmt.Printf("  模型: %s  授权账号: %v\n", out2["model_id"], out2["licensed"])
	fmt.Println("\n把 .apom 文件发给被授权的客户，让他放到客户端 app\\models\\ 目录。")
	return 0
}
