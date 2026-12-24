package main
import("crypto/ecdsa"; "crypto/elliptic"; "crypto/rand"; "crypto/sha256"; "encoding/base64"; "encoding/hex"; "encoding/json"; "fmt"; "time")
func main(){
 k,_:=ecdsa.GenerateKey(elliptic.P256(),rand.Reader); pub:=elliptic.Marshal(elliptic.P256(),k.X,k.Y)
 body:=json.RawMessage(`{"ok":true}`); ts:=time.Now().Unix(); nonce:="abcdef1234"
 text:=fmt.Sprintf("v1.%d.%s.%s",ts,nonce,body); hash:=sha256.Sum256([]byte(text)); r,s,_:=ecdsa.Sign(rand.Reader,k,hash[:]); sig:=make([]byte,64); r.FillBytes(sig[:32]); s.FillBytes(sig[32:])
 e:=struct{V int `json:"v"`; TS int64 `json:"ts"`; Nonce string `json:"nonce"`; Body json.RawMessage `json:"body"`; Sig string `json:"sig"`; Sig2 string `json:"sig2"`}{1,ts,nonce,body,"dummy",base64.RawURLEncoding.EncodeToString(sig)}
 raw,_:=json.Marshal(e); fmt.Println(hex.EncodeToString(pub)); fmt.Println(string(raw))
}
