# KaoChuan 工作区

包含桌面主程序、自研硬件执行端与低延迟双机传输三个子项目：

- [Apotheosis](Apotheosis/README.md)：主程序（采集、TensorRT 推理、控制、Qt 界面）、启动器、模型工具与 Go 授权服务端。
- [Janus](Janus/README.md)：CH32V407 硬件执行盒固件、主机通信库 `janus_host` 与探针工具。
- [NDI](NDI/README.md)：`ndi_runtime` 收发运行层与独立桌面发射端 `ndi_sender.exe`。
- `shared/`：跨模块共享的进程内证书固定（`shared/pinnedtls/`）、安全环境探测（`shared/security/`）与黑金 Qt 主题资源（`shared/qt/`）。

## 目录与缓存约定

- **共享工具与环境**：优先从 `D:\KFGJ` 读取（`Qt\6.8.3\msvc2022_64`、`Go`）；CUDA、cuDNN、MSVC 工具链与项目第三方依赖统一放在 `D:\KFGJ\AI`。
- **项目依赖**：`D:\KFGJ\AI` 下的 `MSVC`（v143 14.44）、`CUDA\v12.9`、`CUDNN\v9.17`、`packages`（NuGet）、`OpenCV` 与 `TensorRT-10.15.1.29`；仓库内 `Apotheosis/src/modules/` 仅保留随源码维护的 `serial`、`lua-5.1.5`、`npcap-sdk`、`makcu`、`stb`、`nv-codec-headers` 等。
- **构建缓存**：统一写入 `D:\KFGJ\cache\KaoChuan\build\`，不污染源码树或 C 盘。
- **最终产物**：输出到仓库 `build/`（如 `build/Apotheosis/Apotheosis.exe`、`build/NDI发射端/ndi_sender.exe`）。

## 常用构建命令

```powershell
# 桌面主程序
.\Apotheosis\build.ps1 -SkipPackage

# 本地测试版主程序（免登录/心跳，便于本地启动联调）
.\tools\build.ps1 -Project Apotheosis -LocalTest -SkipPackage

# NDI 桌面发射端
.\NDI\build.ps1 -SkipPackage

# Janus 主机库、探针与测试
.\Janus\build.ps1

# 一键构建全部（服务端、启动器、模型工具、Janus、NDI、主程序）
.\tools\build.ps1 -Project All -SkipPackage
```
