#include "desktop.h"
#include <shellapi.h>
#include <timeapi.h>

namespace {
HANDLE consoleStop = nullptr;
BOOL WINAPI onConsole(DWORD) { if (consoleStop) SetEvent(consoleStop); return TRUE; }
std::string utf8(const wchar_t* value) {
    const int length = int(wcslen(value));
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, length, nullptr, 0, nullptr, nullptr);
    if (length && !size) throw std::runtime_error("Invalid Unicode argument");
    std::string result(size, '\0');
    if (size) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, length, result.data(), size, nullptr, nullptr);
    return result;
}
int number(const std::string& value, int low, int high) {
    size_t used = 0; const int n = std::stoi(value, &used);
    if (used != value.size() || n < low || n > high) throw std::runtime_error("Numeric argument out of range: "+value);
    return n;
}
void output(const std::string& text) {
    const auto line = text+"\n"; DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line.data(), DWORD(line.size()), &written, nullptr);
}
}
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, wchar_t*, int) {
    int argc = 0; auto** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    struct Args { wchar_t** value; ~Args() { LocalFree(value); } } args{argv};
    if (!argv) return 1;
    try {
        if (argc == 1) return sender::ui(instance);
        if (argc == 2 && wcscmp(argv[1], L"--ui-self-test") == 0) {
            const int result = sender::ui(instance, true);
            output(result ? "UI self-test failed" : "UI settings, controls, layout and protected-key compatibility passed");
            return result;
        }
        if (!GetStdHandle(STD_OUTPUT_HANDLE)) AttachConsole(ATTACH_PARENT_PROCESS);
        sender::Options opts;
        for (int i = 1; i < argc; ++i) {
            const auto arg = utf8(argv[i]);
            if (arg == "--help") {
                output("Double-click for encrypted NDI UI. Default DXGI CPU SSE2 UYVY, center 416x416, target 240fps.\n"
                    "Local benchmarks: --diagnostic-plaintext [--monitor 0] [--size 416] [--fps 240]\n"
                    "                  [--name Apotheosis] [--seconds N] [--dxgi] [--cpu-uyvy|--gpu-uyvy|--rgb]\n"
                    "                  [--test-pattern|--test-static|--test-jitter] [--pattern-fps N] [--pattern-refresh Hz]\n"
                    "                  [--latest-frame] sends on new arrival, keeps only the latest pending frame, no repeats.\n"
                    "                  --fps is nominal NDI metadata in latest-frame mode; capture is not sampled at that rate.\n"
                    "Pure capture: --capture-only --dxgi [--gpu-uyvy] [--serial-capture] --seconds 10\n"
                    "--serial-capture selects the serial scheduling control for comparison.\n"
                    "--polling-readback selects the original fence/Map retry path for comparison.\n"
                    "--legacy-capture selects the previous shared-context polling acquisition.\n"
                    "--split-capture selects the previous two-device shared ROI acquisition.\n"
                    "--normal-scheduling disables per-thread multimedia scheduling for comparison.\n"
                    "--acquire-only --capture-only obtains DXGI surfaces without ROI copy/readback.\n"
                    "--trace-gpu-all samples GPU execution every frame; --no-stage-trace disables extra stage events.\n"
                    "--list lists displays. --size 0 sends the entire display. Ctrl+C stops.\n"
                    "capture/fresh count new frames; send includes repeats. WGC is not used."); return 0;
            }
            if (arg == "--list") opts.list = true;
            else if (arg == "--diagnostic-plaintext") opts.plaintext = true;
            else if (arg == "--capture-only") opts.captureOnly = true;
            else if (arg == "--serial-capture") opts.serialCapture = true;
            else if (arg == "--dxgi") {}
            else if (arg == "--wgc") throw std::runtime_error("This version uses DXGI; select --dxgi");
            else if (arg == "--gpu-uyvy") { opts.uyvy = true; opts.gpuUyvy=true; }
            else if (arg == "--cpu-uyvy") { opts.uyvy = true; opts.gpuUyvy=false; }
            else if (arg == "--rgb") opts.uyvy = false;
            else if (arg == "--polling-readback") opts.pollingReadback = true;
            else if (arg == "--legacy-capture") opts.legacyCapture = true;
            else if (arg == "--split-capture") opts.splitCapture = true;
            else if (arg == "--normal-scheduling") opts.normalScheduling = true;
            else if (arg == "--acquire-only") opts.acquireOnly = true;
            else if (arg == "--trace-gpu-all") opts.traceGpuAll = true;
            else if (arg == "--no-stage-trace") opts.traceStages = false;
            else if (arg == "--latest-frame") opts.latestFrame = true;
            else if (arg == "--test-pattern") opts.pattern = true;
            else if (arg == "--test-static") { opts.pattern = true; opts.staticPattern = true; }
            else if (arg == "--test-jitter") { opts.pattern = true; opts.jitter = true; }
            else {
                if (++i >= argc) throw std::runtime_error("Missing value for "+arg);
                const auto value = utf8(argv[i]);
                if (arg == "--name") opts.name = value;
                else if (arg == "--monitor") opts.monitor = number(value, 0, 63);
                else if (arg == "--size") opts.side = number(value, 0, 4096);
                else if (arg == "--fps") opts.fps = number(value, 1, 240);
                else if (arg == "--pattern-fps") opts.patternFps = number(value, 1, 240);
                else if (arg == "--pattern-refresh") opts.patternRefresh = number(value, 1, 1000);
                else if (arg == "--seconds") opts.seconds = number(value, 1, 86400);
                else throw std::runtime_error("Unknown option "+arg);
            }
        }
        if (opts.side && (opts.side < 32 || opts.side%2)) throw std::runtime_error("--size must be 0 or even 32..4096");
        if(opts.patternFps&&!opts.pattern) throw std::runtime_error("--pattern-fps requires a synthetic test pattern");
        if(opts.patternRefresh&&!opts.pattern) throw std::runtime_error("--pattern-refresh requires a synthetic test pattern");
        if(opts.acquireOnly&&(!opts.captureOnly||opts.pattern||opts.serialCapture||opts.splitCapture||opts.legacyCapture))
            throw std::runtime_error("--acquire-only requires --capture-only and the default DXGI path");
        if (opts.name.empty() || opts.name.size() > 200 || opts.name.find_first_of("\\/:*?\"<>|\r\n") != std::string::npos) throw std::runtime_error("Invalid source name");
        if (opts.list) {
            const auto displays = sender::monitors();
            for (size_t i = 0; i < displays.size(); ++i) {
                const auto& m = displays[i]; const auto& r = m.desc.DesktopCoordinates;
                output(std::to_string(i)+": "+utf8(m.desc.DeviceName)+" "+std::to_string(r.right-r.left)+"x"+std::to_string(r.bottom-r.top)+" GPU="+utf8(m.gpu.Description));
            }
            return 0;
        }
        if (!opts.captureOnly && !opts.plaintext) throw std::runtime_error("Use the UI for encrypted NDI; local network benchmarks require --diagnostic-plaintext explicitly");
        consoleStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!consoleStop) throw std::runtime_error("Cannot create stop event");
        struct Stop { ~Stop() { CloseHandle(consoleStop); consoleStop = nullptr; } } stop;
        SetConsoleCtrlHandler(onConsole, TRUE);
        timeBeginPeriod(1); struct Period { ~Period() { timeEndPeriod(1); } } period;
        sender::run(opts, consoleStop, output); return 0;
    } catch (const std::exception& e) { output(e.what()); return 1; }
}
