"""Write delivery notes only after the final artifact and all gates pass."""
from pathlib import Path
import json,hashlib
ROOT=Path(__file__).resolve().parents[3];WORK=ROOT/'build/local-release/pipeline-checks/nov19-optic-model';DATA=Path('D:/Kaochuan/图/optic_training_20261119')
def read(p):return json.loads(p.read_text(encoding='utf-8-sig'))
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest().upper()
def main():
    v=read(WORK/'validation.json');assert len(v['gate_checks'])==10 and all(r['exit_code']==0 for r in v['gate_checks']);assert sha(ROOT/'Release/Apotheosis.exe')==v['sha256']
    test=v['test'];cpp=v['cpp_runtime'];automatic=read(DATA/'reports/automatic_summary_v3.json');precision=100*test['correct_known']/test['known_predictions'];counts=v['training']['split_counts']
    text=f'''Apotheosis 五类镜框识别交付（2026-11-19）

直接使用
正式程序：{v['exe']}
大小：{v['size']} 字节
SHA256：{v['sha256']}
继续通过原启动器登录，在瞄准设置→预测设置中开启“自动识别开镜倍镜”。轮廓模型已内置，不需要安装训练环境、填写权重路径或更换人物检测模型。
1倍、1–2圆形、2倍、2–4倍、3倍为本次训练类别。变倍镜沿用当前低倍率默认和游戏变倍键监听；2–4默认2倍，1–2默认1倍。6倍与4–8倍继续使用原保守结构识别，本批模型没有宣称训练它们。

模型与数据
独立ONNX备份：{DATA/'models/optic_shape_v3.onnx'}
模型SHA256：{v['model_sha256']}
模型任务：整图级镜型分类＋未确认，不是人物检测模型，也不生成全图检测框。
模型输入：224×224，保留原长宽比例补边，以max(B,G,R)去除色相，并屏蔽中心方块/十字区域；外围可见镜框不再被裁去。输入通道仍为3个相同的亮度通道，归一化/softmax已在ONNX内部；完整预处理见scripts/shape_input.py。仅把ONNX送入普通人物YOLO检测流程不能得到正确语义。
独立图片测试：把图片拖到 {DATA/'识别测试.cmd'}，使用用户已有训练环境；正式程序不依赖该Python环境。

分类数据集：{DATA/'classification_dataset_v3'}
原ID0..4保持；增加ID5“未确认/非开镜”。类别2名称规范为“2倍”，对应原“2呗”，未重新编号。
助手视觉复核716张，18张先行隔离，开发验证时另将1张缺少可靠结构的画面隔离。训练自动扩充486张，剔除11张靠近验证/测试边界的自动样本。导出训练{counts['train']}张、验证{counts['val']}张、测试{counts['test']}张；另有{counts['purged']}张时序边界样本未进入训练。
全部原图识别建议表：{DATA/'reports/all_image_predictions_v3.csv'}
共有{automatic['total']}行，接受到五类的{sum(c for k,c in automatic['counts'].items() if int(k)<5)}行；未确认/非开镜{automatic['counts'].get('5',0)}行。批量结果是模型建议，不是逐张独立核验的真值。没有写回原YOLO标签。
原始14790张图片及审计时已关联的原TXT标签做了交付前哈希核对；敌人标签从未按数字ID转换成镜型标签。原图/原标签/原训练配置保留。精确重复14张，抽样3653张候选用于分组与筛选，不对全部原图逐张视觉复核。

离线验证
最终模型在112张分组留出图中原始分类107张正确，正确率{100*test['raw']['accuracy']:.2f}%。默认置信0.80、差值0.20时确认{test['known_predictions']}张，其中{test['correct_known']}张正确、{test['wrong_known']}张错误；确认精度{precision:.2f}%，已知镜型画面的确认覆盖{100*test['known_frame_coverage']:.2f}%。这不是实战命中率。
同一组112图的旧规则单帧结果：确认{v['legacy_single_frame_comparison']['accepted']}张、其中{v['legacy_single_frame_comparison']['accepted_correct']}张镜型正确。只比较这批素材，不能外推所有场景。
最终模型将中心进一步大范围遮挡后分类正确率{100*test['larger_center_occlusion_accuracy']:.2f}%；移除外围信息后为{100*test['periphery_removed_accuracy']:.2f}%。RGB通道置换的模型输入差异为0。结果支持依赖外围信息，但不等于已证明模型只使用黑色轮廓，背景/文字也仍是可见信息。
112图中1–2圆形只有6张；留出组与训练组分离，训练图距验证/测试样本同源时间至少12秒，无逐字节重复交叉。该测试在纠正自动扩样边界问题后复用，不是新收集的盲测。模型和门槛按开发验证选择，没有用测试分数挑权重；所有版本和失败记录保留。
真实C++ ONNX Runtime1.22：预处理最大差异{cpp['input_max_abs_error']}，输出最大差异{cpp['output_max_abs_error']:.9g}；CPU和自有原始NV12工作线程、资源模型哈希、默认低倍率/按键边沿、空帧/过期复位、色相置换等校验通过。旧回归157027断言、6300保留路径和1800原观测>1完整逐步精确对照、原历史468600断言通过。46个原控制源码文件哈希不变，不改原PID/PFF/跟随计算。

打包与限制
固定根build-vmp.ps1、既有.NET SHA256宿主、同一local-release缓存和原VMP工程，仅构建主程序登录+VMP版。原生/保护/项目/工具/.apth/无SDK DLL、原生EXE实际链接模型资源载荷、52冻结文件/既有INI/缓存授权值、ModelTool与Janus1.26 HEX均通过核对；最终成品连续10次空会话拒绝、本地smoke不可用通过。
最初保护成品为改进模型会话/线程退出生命周期而替换。随后一份保护成品第7次空会话启动出现历史偶发0x80000004，失败二进制、状态、日志和调查保留在startup-failure1；沿用原relink-required机制、原入口重链再保护，无生产源码/登录/保护策略变化。最终10次通过不代表已定位或根除历史VMP异常。
初次OpenCV中文路径读取、numpy bool序列化、测试GpuImage头缺失，以及缓存专项EXE的0xC000007B加载失败均保留；测试改为显式加载发布目录已有ORT库，精确初始加载根因未唯一确认，不修改系统DLL或生产加载策略。
未做有效账号在线登录、真实采集卡/USB/游戏、加密模型实机推理或端到端时延验收。Python模型CPU网络推理中位数{test['python_ort_cpu_single_ms']['median']:.2f}ms仅为本机模型计算，不含采集、图像转换、旧结构分支、HID与游戏。
五类范围之外、裁切缺失区分结构、遮挡、特殊皮肤/视场仍可能未确认或误认；不能承诺完美识别或永久无需更新。未确认时保留原跟随、暂停倍率提前量。旧motion_timing/Janus Raw帧失败未重测或掩盖，旧拒绝清理未重试。没有改/构建启动器、加密器、服务器、固件或部署刷写，也没有上传用户图片。

证据
{WORK}
validation.json、software-checks.json、source-hashes.json、baseline/before、model-fixtures、lifecycle-cpp-model、legacy-comparison、protected-build/状态、gate-checks与startup-failure1。综合validation.json保留previous_validation。
{DATA/'reports'}
源数据清单/哈希、全部视觉复核与原标签修正、版本训练日志、冻结分组、自动扩样边界审计、模型选择/留出评估、全图识别建议CSV。预处理示例为模型输入展示，不当作留出测试结果。
'''
    report=WORK/'镜框模型与直接使用版交付验证.txt';assert not report.exists();report.write_text(text,encoding='utf-8');(DATA/'使用说明与验证.txt').write_text(text,encoding='utf-8')
    agent=ROOT/'AGENTS.md';header='# 当前维护与构建约定\n\n';previous=agent.read_text(encoding='utf-8-sig');assert previous.startswith(header)
    entry=f'''- 2026-11-19 用户提供多日期原图和部分镜型标注，说明旧TXT部分是敌人框，授权自行自动整理/训练，后明确镜框可能只在四周、不标全图框、不依赖中心准星颜色，并要求今晚可直接使用、不逐张耗时。复用YOLO工具既有env_cu128（torch2.11/vision0.26/RTX3070Ti）运行自写脚本，未改其GUI/配置或上传图片；14790原图及已关联原TXT标签哈希保持。14精确重复、3653多样候选，复核716（18隔离＋开发验证另1隔离），原种子标签26处修正；原敌人ID完全隔离。采用小型MobileNetV3分类而非全图检测框，max通道去色、保比例224补边、中心方块/十字遮挡，原五类ID0..4和未确认5。视觉复核和自动标签溯源分别保存；自动扩样486，移除11个靠近验证/测试时间边界样本，从未训练过这些越界样本的v1权重重新启动最终v3。最终训练{counts['train']}/验证{counts['val']}/测试{counts['test']}，另{counts['purged']}时序隔离，分组不交叉、12秒同源时间净空、无原字节重复交叉。分类集、ONNX、测试脚本和全14790建议CSV在D:/Kaochuan/图/optic_training_20261119/，原图/标注不回写。\n  最终模型6109000字节、SHA256 {v['model_sha256']}；112留出原始107正确（95.54%），默认0.8/0.2门槛确认57、正确56（98.25%），已知镜型覆盖82.35%；旧规则同组单帧确认13仅1类正确。此留出在修正边界问题后复用、非新盲测，1–2仅6张，不称实战准确率或永久免更新。扩大中心遮挡96.43%、移除外围40.18%，RGB通道置换输入差异0；说明外围信息重要，不证明仅用黑色边框。按开发验证选权重与门槛，测试分数未参与选择。\n  模型作为Qt资源内置主程序，用原ORT1.22独立CPU两线程会话，不借人物检测器/CUDA流；五类按模型门控，6/4–8保留原保守结构分支；变倍默认低/已绑游戏键边沿语义保持。未知仍保留跟随、暂停倍率提前。修正Worker在线程启动前完成成员初始化、模型会话先于环境析构；未更改46份原控制/PID源码。真实CPU/NV12/完整异步线程校验，C++预处理差0、输出差{cpp['output_max_abs_error']:.9g}；旧157027功能和6300/1800完整精确步骤、468600历史断言保持。初次中文路径/布尔序列化/缺少测试头文件与缓存EXE 0xC000007B均保留；专项手动初始化并显式加载Release已有ORT，初始加载根因未唯一确认。UI只补充内置模型说明/状态和主程序更新公告optic-shape-1。\n  固定根build-vmp.ps1/原.NET SHA256宿主、唯一local-release/原VMP工程，交付登录+VMP Release/Apotheosis.exe {v['size']}字节，SHA256 {v['sha256']}；原生实际模型资源载荷/.apth/无SDK DLL、52冻结/INI/缓存授权值、ModelTool及Janus1.26 HEX保持，最终连续10次空会话拒绝/本地smoke不可用。前一保护版A75B7782DC6CF60A3549CA0F83E9D2365B3663034B64E0F807879CFF3148A51C第7次0x80000004，startup-failure1保留成品/状态/日志，沿用relink-required原入口重链保护；无源码/授权/保护策略变更，不称历史根因已修复。未验收有效账号/真实模型/采集卡/USB/游戏或远程LAN，旧motion_timing/Janus Raw与拒绝清理记录保持；无启动器/加密器/服务器/固件修改构建、部署刷写。证据nov19-optic-model/validation/software-checks/source-hashes、before、fixtures、lifecycle/legacy-comparison、protected-build、gate-checks、startup-failure1及镜框模型与直接使用版交付验证.txt；数据scripts/reports保留所有候选和失败，综合validation保留previous_validation。\n\n'''
    agent.write_text(header+entry+previous[len(header):],encoding='utf-8')
    docs={str(p):sha(p) for p in [report,DATA/'使用说明与验证.txt',agent]};(WORK/'delivery-documents.json').write_text(json.dumps(docs,ensure_ascii=False,indent=2),encoding='utf-8')
    state=read(DATA/'TASK_STATE.json');state.update(status='complete',final_program=str(ROOT/'Release/Apotheosis.exe'),program_sha256=v['sha256'],final_model='models/optic_shape_v3.onnx',model_sha256=v['model_sha256'],validation=str(WORK/'validation.json'),remaining=[]);(DATA/'TASK_STATE.json').write_text(json.dumps(state,ensure_ascii=False,indent=2),encoding='utf-8')
    print('PASS final report, data instructions and maintenance record saved; release hash unchanged',sha(ROOT/'Release/Apotheosis.exe'))
if __name__=='__main__':main()
