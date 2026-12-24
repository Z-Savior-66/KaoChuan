# NDI

独立桌面发射端及收发共用运行层。

- `sender/`：桌面采集、视频发送、Qt 界面、IPsec 环境脚本、诊断与验证工具。
- `ndi/`：NDI 动态加载、发现辅助、最新帧槽和颜色转换，CMake 目标为 `ndi_runtime`。
- `third_party/ndi/`：NDI SDK 头文件、Windows 运行库和许可证。
- `docs/`：[传输说明与验证记录](docs/NDI传输.md)。
- `analysis/`：本地诊断记录，默认忽略。

从仓库根目录运行：

```powershell
.\NDI\build.ps1 -SkipPackage
```

输出为 `build/NDI发射端/ndi_sender.exe`。此构建只使用 MSVC、Qt 和 NDI，不检测 CUDA、TensorRT 或主程序依赖。去掉 `-SkipPackage` 会生成 NDI 环境包。

格式转换和 GPU 验证工具可按需构建：

```powershell
.\build\toolchain\python-tools\cmake\data\bin\cmake.exe --build build/workspace-ndi --target verify_cpu_uyvy verify_gpu_uyvy verify_gpu_wakeup verify_shared_roi
```

Python 诊断工具保留在 `sender/`，如 `analyze_diagnostics.py`、`watch_diagnostics.py`、`verify_diagnostics.py`。主程序专用的接收适配器位于 `Apotheosis/src/capture/ndi_capture.*`。

Qt 主题来自 `shared/qt/`；构建和依赖参数见 [工作区说明](../README.md)。
