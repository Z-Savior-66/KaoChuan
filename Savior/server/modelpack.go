package main

import (
	"encoding/binary"
	"fmt"
	"io"
	"os"
)

// APOM v3 容器：模型商本地加密，我们不存文件。
//
//	magic  "APOM"
//	ver    3
//	chunk  uint32 LE
//	base   8B 随机
//	idLen  uint16 LE
//	id     model_id（客户端据此向服务端要密钥）
//	records: uint32 len + nonce(12) + AES-256-GCM(plain) + tag
//
// 每块 AAD = model_id|块序号，块乱序/拼接/截断都会解密失败。

const (
	modelMagic     = "APOM"
	modelVersion   = 3
	modelChunkSize = 1 << 20
)

func modelChunkNonce(base []byte, idx uint32) []byte {
	nonce := make([]byte, 12)
	copy(nonce, base)
	binary.LittleEndian.PutUint32(nonce[8:], idx)
	return nonce
}

func modelAAD(modelID string, idx uint32) []byte {
	return []byte(fmt.Sprintf("%s|%d", modelID, idx))
}

// encryptModel 把明文模型加密成 APOM v3，返回密文 sha256。
func encryptModel(key []byte, modelID, src, dst string) (string, error) {
	in, err := os.Open(src)
	if err != nil {
		return "", err
	}
	defer in.Close()
	out, err := os.Create(dst)
	if err != nil {
		return "", err
	}
	defer out.Close()

	base := make([]byte, 8)
	if _, err := randRead(base); err != nil {
		return "", err
	}
	if _, err := out.Write([]byte(modelMagic)); err != nil {
		return "", err
	}
	if _, err := out.Write([]byte{modelVersion}); err != nil {
		return "", err
	}
	var tmp4 [4]byte
	binary.LittleEndian.PutUint32(tmp4[:], modelChunkSize)
	if _, err := out.Write(tmp4[:]); err != nil {
		return "", err
	}
	if _, err := out.Write(base); err != nil {
		return "", err
	}
	if len(modelID) > 200 {
		return "", fmt.Errorf("model id too long")
	}
	var tmp2 [2]byte
	binary.LittleEndian.PutUint16(tmp2[:], uint16(len(modelID)))
	if _, err := out.Write(tmp2[:]); err != nil {
		return "", err
	}
	if _, err := out.Write([]byte(modelID)); err != nil {
		return "", err
	}

	chunk := make([]byte, modelChunkSize)
	var idx uint32
	for {
		n, rerr := io.ReadFull(in, chunk)
		if n > 0 {
			rec, err := sealModelChunk(key, modelID, idx, base, chunk[:n])
			if err != nil {
				return "", err
			}
			binary.LittleEndian.PutUint32(tmp4[:], uint32(len(rec)))
			if _, err := out.Write(tmp4[:]); err != nil {
				return "", err
			}
			if _, err := out.Write(rec); err != nil {
				return "", err
			}
			idx++
		}
		if rerr == io.EOF || rerr == io.ErrUnexpectedEOF {
			break
		}
		if rerr != nil {
			return "", rerr
		}
	}
	if err := out.Close(); err != nil {
		return "", err
	}

	f, err := os.Open(dst)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := newSHA256()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return h.Hex(), nil
}

// readModelHeader 给客户端/工具用：解析出 model_id 与块大小。
func readModelHeader(path string) (modelID string, chunk int, err error) {
	f, err := os.Open(path)
	if err != nil {
		return "", 0, err
	}
	defer f.Close()
	head := make([]byte, 4+1+4+8+2)
	if _, err := io.ReadFull(f, head); err != nil {
		return "", 0, err
	}
	if string(head[:4]) != modelMagic {
		return "", 0, fmt.Errorf("not an APOM file")
	}
	if head[4] != modelVersion {
		return "", 0, fmt.Errorf("unsupported APOM version %d", head[4])
	}
	chunk = int(binary.LittleEndian.Uint32(head[5:9]))
	idLen := int(binary.LittleEndian.Uint16(head[17:19]))
	if idLen <= 0 || idLen > 200 {
		return "", 0, fmt.Errorf("bad model id length")
	}
	id := make([]byte, idLen)
	if _, err := io.ReadFull(f, id); err != nil {
		return "", 0, err
	}
	return string(id), chunk, nil
}
