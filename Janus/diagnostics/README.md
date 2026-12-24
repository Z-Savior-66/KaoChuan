# Janus 独立诊断记录工具 1.20

1.20 / API 7 保留 API 6 的诊断页格式，现有记录器可以继续使用；无需重建记录工具。
主程序新增的 NET 自动串口服务会占用控制串口，单独记录时先停止该服务。

Windows x64 免安装 EXE，与 Apotheosis 分开运行。通过 Janus 控制串口或 UDP 查询固件，
停止时生成一个标准 ZIP。客户无需安装 Python。

## 客户操作

1. 按原有烧录流程刷入 `Janus-v1.20.hex`，重新连接 Janus。
2. 双击 `JanusDiagnosticRecorder.exe`。串口列表优先显示 CH346；选择对应的串口，
   波特率保留“自动探测”。同一串口被主程序占用时先关闭主程序。
   网口可选择“网口 UDP”，填写实际地址，例如 `192.168.7.2:17890`。
3. 点击“开始记录”，选择诊断包保存位置。连接成功后开始测试。
4. 依次选择“仅鼠标”“仅键盘”“键鼠同时”，每次点击“标记阶段”。
   每组建议至少 15 秒；正常移动鼠标、按键，并在“双插”阶段复现卡顿。
   可以再交换两个接收器的 Type-A 端口，标记“交换两个接收器端口”。
   保持设备输入 1K、Janus 性能模式输出 8K，方便比较。
5. 点击“停止并保存”，再点“打开记录目录”，将 ZIP 发回售后。

记录进行中插拔接收器会自动刷新来源信息。连续三轮状态查询无回复会结束记录并保存已采集数据。
尚未生成 ZIP 时，旁边的 `.zip.jsonl` 文件是实时保存的原始记录；异常退出后也可以发回。

## 固件范围与数据口径

- 1.20 / API 6 新增端点诊断；1.19 保留基础统计采集，工具不会向旧版发送新命令。
- 此前的 1.20 诊断包保持原解析和调度，用于采集故障基线。
- 首次 `mixed-speed-fix` 包已因键盘回归撤回，请勿继续使用。
- 1.20-r2 恢复原 USB 兼容路径，对确认的罗技主鼠标端点采用 FS 1ms 轮询；输出仍可设为 8K。
  版本号仍为 1.20，记录器与 API 6 保持兼容；刷入后完全断开盒子的 USB 供电再重启。
  NKRO 键盘和同一接口多种 Report ID 的兼容修复不包含在本版。
- 读取端点耗时、间隔、数据量、NAK、STALL、通用无响应结果分别累计。
  队列深度、峰值、丢弃和驻留时间按来源端点记录。
  HID 解析耗时、键盘 LED / 清 STALL 控制请求耗时另列。
- `other_report_id` 和 `unsupported_interface` 表示本地解析跳过，
  其中可能包含正常的多媒体/厂商报表；克隆模式下这些报表还可能被原样转发，不能直接视为输入丢失。
- 页 4、5、7 是相邻查询时刻读取的计数，不是整个设备的同一原子快照。
  平均耗时使用同一设备代次内的计数增量计算；最大值自该来源枚举开始累计。
- 主机循环最大耗时包含插拔/枚举。NAK 单独统计，`no_response` 对应 WCH 的通用事务超时返回，
  不保证能区分所有物理总线故障。
- 输入等待计时截至固件提交 USB 发送；不能代替无线空口、电脑处理或游戏显示延迟。
- 诊断只查询版本、状态、基础性能和 HID 诊断；不会改变板子波特率、配置、Flash 或订阅状态。
  采样速率上限约 40 次请求/秒，轮询一组端点后等待 1 秒；端点较多时一轮会更长。
  诊断有少量测量开销，实际影响仍需实机核对。

ZIP 中 `session.jsonl` 包含 UTC 时间、运行时长、阶段、查询响应、完整分页描述符和命名端点指标；
`summary.txt` 包含版本、结束原因和数据说明。

## 构建与验证

使用 Windows MSVC、CMake、Ninja：

```powershell
cmake -S Janus/diagnostics -B build/janus-diag-recorder -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/janus-diag-recorder
python Janus/diagnostics/tests/test_recorder.py --exe build/janus-diag-recorder/JanusDiagnosticRecorder.exe
```

EXE 使用静态 MSVC 运行库，只依赖 Windows 系统 DLL。集成测试使用本机 UDP 模拟板，
检查 API 5/6、描述符分页中途换代、断连保存、只读命令、ZIP 校验和 UTF-8 路径，不操作真实设备。

固件完整构建见 `firmware/tools/build_firmware.py`。本次官方 EVT 来源固定为
`openwch/ch32v407_ch32v467` 提交 `de8b9431e2c2f862d067a77d44859aee9e12e1d3`，编译器为 WCH GCC15 15.2.0。
