"""Verify the requested authenticated VMP release without using credentials."""
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,environment

PREFIX='ballistic-trial-protected-'
def read(p):return p.read_text(encoding='utf-8-sig')
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest().upper()

def pe_info(path):
    data=path.read_bytes();pe=struct.unpack_from('<I',data,60)[0]
    optional=pe+24;table=optional+struct.unpack_from('<H',data,pe+20)[0]
    sections=[];mapping=[]
    for i in range(struct.unpack_from('<H',data,pe+6)[0]):
        offset=table+i*40
        sections.append(data[offset:offset+8].split(b'\0')[0].decode('ascii',errors='replace'))
        size,va,raw_size,raw=struct.unpack_from('<IIII',data,offset+8);mapping.append((va,max(size,raw_size),raw))
    def file_offset(rva):
        for va,size,raw in mapping:
            if va<=rva<va+size:return raw+rva-va
        raise AssertionError('Invalid PE RVA')
    imports=[];rva=struct.unpack_from('<I',data,optional+112+8)[0]
    if rva:
        offset=file_offset(rva)
        while any(data[offset:offset+20]):
            name=file_offset(struct.unpack_from('<I',data,offset+12)[0]);end=data.index(b'\0',name)
            imports.append(data[name:end].decode('ascii'));offset+=20
    return sections,imports

def main():
    before=json.loads(read(OUT/(PREFIX+'before.json')))
    for name,digest in before['frozen_files'].items():assert sha(ROOT/name)==digest,name
    for name,digest in before['ini'].items():assert sha(ROOT/name)==digest,name
    cached={}
    cache=read(ROOT/'build/local-release/CMakeCache.txt')
    for line in cache.splitlines():
        if ':' in line and '=' in line:
            key=line.split(':',1)[0]
            if key in before['cached_auth_value_hashes']:
                cached[key]=hashlib.sha256(line.split('=',1)[1].encode()).hexdigest().upper()
    assert cached==before['cached_auth_value_hashes']
    assert 'APOTH_LOCAL_TEST:BOOL=OFF' in cache and 'APOTH_WITH_VMP:BOOL=ON' in cache
    exe=ROOT/'Release/Apotheosis.exe';work=ROOT/'build/local-release/vmp'
    native=work/'Apotheosis.unpacked.exe';state=json.loads(read(work/'state.json'))
    assert sha(exe)==state['protectedSha256'].upper()
    assert sha(native)==state['nativeSha256'].upper()!=sha(exe)
    project=ROOT/'Apotheosis/client/launcher/protect/apotheosis.vmp'
    assert sha(project)==state['projectSha256'].upper()=='6CF4A97A18AFCF4FEAE1ABC6A8D5C02CDB64161D1A66068066439A8ACA484FF3'
    assert sha(Path('D:/Kaochuan/VMProtectSDK/VMProtect_Con.exe'))==state['consoleSha256'].upper()
    sections,imports=pe_info(exe)
    assert any(s.startswith('.apth') for s in sections)
    assert not any(name.lower().startswith('vmprotectsdk') for name in imports)
    data=native.read_bytes()
    assert b'[LICENSE] Heartbeat verified' in data
    assert b'[LOCAL_SMOKE]' not in data
    assert 'VMP executable ready:' in (OUT/(PREFIX+'build.log')).read_text(encoding='utf-8',errors='replace')
    # Reuse the exact checked feature sources; this task only changes build mode.
    feature=json.loads(read(OUT/'ballistic-trial-software-validation.json'))
    for item in feature['sources']:assert sha(ROOT/item['path'])==item['sha256'],item['path']
    firmware=Path('D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex')
    assert sha(firmware)=='C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F'
    assert sha(ROOT/'Release/ApotheosisModelTool.exe')=='A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970'
    # A zero session handle must exit in AdoptSession before Qt/device startup.
    # The old local-only smoke switch is also supplied: it must be inactive.
    decrypted=ROOT/'Release/models/decrypted'
    assert not any(p.is_file() and p.suffix.lower() in {'.onnx','.engine','.keyexp'} for p in decrypted.glob('*')), 'Refusing to exercise legacy cleanup over existing model cache'
    unexpected=OUT/(PREFIX+'unexpected-local.png');assert not unexpected.exists()
    log=OUT/(PREFIX+'denied.log');env=environment();env.pop('APOTHEOSIS_AUTOSTART_TRT',None)
    with log.open('wb') as stream:
        process=subprocess.Popen([str(exe),'--session-handle','0','--local-smoke',str(unexpected)],
            cwd=ROOT/'Release',env=env,stdout=stream,stderr=subprocess.STDOUT,creationflags=subprocess.CREATE_NO_WINDOW)
        try:code=process.wait(timeout=30)
        except subprocess.TimeoutExpired:
            process.terminate();process.wait(timeout=5);raise
    assert code==0 and not unexpected.exists()
    result=dict(date='2026-11-13',feature='Ballistic construction trial with authenticated VMP release',
        status='PROTECTED_BUILD_AND_INVALID_SESSION_GATE_VERIFIED_ONLINE_LOGIN_PENDING',
        exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),vmp_state=state,sections=sections,imports=imports,
        startup_gate=dict(invalid_session_handle_rejected=True,local_smoke_override_inactive=True,exit_code=code),
        build_entry='build-vmp.ps1',host_hash_compatibility_shim=str(OUT/'ballistic-axes-protected-host.ps1'),
        build_log=dict(path=str(OUT/(PREFIX+'build.log')),sha256=sha(OUT/(PREFIX+'build.log'))),
        unchanged_cached_auth_values=True,frozen_files_verified=len(before['frozen_files']),
        reused_feature_evidence=dict(path=str(OUT/'ballistic-trial-software-validation.json'),sha256=sha(OUT/'ballistic-trial-software-validation.json'),checks=feature['ballistic_checks']),
        limitations=['No credentialed launcher login, encrypted-model or live-game/device session was exercised.',
            'Prior ballistic simulation limits and known motion_timing/Janus test failures remain recorded.'],
        firmware=dict(path=str(firmware),sha256=sha(firmware),changed=False),
        cleanup='Only existing build caches and Release used. Previously rejected helper/object cleanup was not retried.')
    (OUT/(PREFIX+'validation.json')).write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    index=OUT/'validation.json';previous=json.loads(read(index));updated=dict(result)
    updated['previous_validation']=previous.get('previous_validation',{}) if previous.get('feature')==result['feature'] else previous
    index.write_text(json.dumps(updated,ensure_ascii=False,indent=2),encoding='utf-8')
    (OUT/'弹道提前量试用版交付验证.txt').write_text(f'''弹道提前量构建试用版：登录校验与VMP交付（2026-11-13）
文件：{exe}
大小：{exe.stat().st_size} 字节
SHA256：{sha(exe)}
固定入口build-vmp.ps1恢复APOTH_LOCAL_TEST=OFF、APOTH_WITH_VMP=ON，复用原缓存和原VMP工程。
原生/保护/原VMP工程/工具哈希、.apth段和不依赖VMProtectSDK DLL检查通过。
实际保护EXE拒绝空会话句柄，原本地--local-smoke路径不可用；沿用现有启动器登录、启动在线复核和运行期3小时/连续3失败策略。
本轮算法试用：预测不再改变基础FF速度观察窗口和P响应；PF系数/输出公式保留，提前只形成瞄点偏移。
时间曲线增加近距离抑制和远端软约束，采用独立160ms线性预测观察、持续证据门控和20ms最终平滑。
同一跟踪身份三帧漏检不再清空预测，但漏帧不输出；真正换目标、超时、停用仍清理。
界面及LAN只保留X/Y提前量，步进0.005；旧上限字段保留为兼容数据，新算法使用内部600ms/画面20%保护。
旧配置的零上限停用意图迁移为零提前量，标记ballistic_revision=2；用户已有强度不改写。
{feature['ballistic_checks']}项新专项及228组配对模拟通过；原0/1/2共10800步、290636隔离和470187历史数值断言通过。
相同名义18px提前的90%建立时间：旧约150–167ms，新约108–119ms；均为模拟，非设备延迟。
匹配时长噪声例提前标准差1.39→1.08px；延迟/速度继承压力组平均误差存在退步，analysis.json完整保留。
尝试过预测瞄点运动前馈，全量和四分之一版本在标定偏差下不稳定，已撤回；最终源码不含该附加输出。
此前ID3旧曲线的精确数值测试保留为历史源码，因新模型语义改变，本轮用新的计算/连续性/基线一致性断言，不声称旧曲线数值仍相同。
服务器/密钥/证书等缓存值哈希、{len(before['frozen_files'])}份冻结文件和现有INI哈希保持；未修改或构建启动器/加密器/服务器，未部署或刷固件。
未使用账户进行在线登录或加密模型/游戏/USB验收；A/D只按图像相对运动扰动验证，不识别实际角色横移速度；持续走位和部分标定偏差场景未统一改善，不保证实战命中。旧失败仍保留。
本机Get-FileHash兼容问题由一次性构建宿主.NET SHA256函数处理，未修改仓库构建入口或VMP策略；兼容宿主沿用既有版本。
证据：ballistic-trial-protected-validation.json、build.log、before.json、denied.log；validation.json保留previous_validation。
''',encoding='utf-8')
    print(json.dumps(dict(exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),gate='PASS'),ensure_ascii=False))

if __name__=='__main__':main()
