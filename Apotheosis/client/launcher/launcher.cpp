#include "DebugTelemetryPolicy.h"
// Apotheosis 启动器：登录 → 开屏动画 → 版本选择/切换 → 拉起主程序。
// 未登录时不加载任何业务模块，也不显示任何功能信息。
#include <windows.h>
#include <windowsx.h>
#include <objidl.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <intrin.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <atomic>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#include "Api.h"
#include "Json.h"
#include "Vmp.h"
#include "SavedLogin.h"
#include "../../../shared/security/env_probe.h"

#ifndef APOTH_K3
#define APOTH_K3 ""
#endif

#define IDR_AGENT  101
#define IDR_WD_DLL 102
#define IDR_WD_SYS 103

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")

using namespace Gdiplus;

namespace {

constexpr int kWidth = 1080;
constexpr int kHeight = 640;
constexpr int kBrandW = 600;
constexpr int kBrandCx = 300;
constexpr int kBrandCy = 330;
constexpr int kCardX = 620;
constexpr int kCardY = 94;
constexpr int kCardW = 400;
constexpr int kCardH = 452;

enum class Page { Login, Versions, Working };

HWND g_hwnd = nullptr;
HWND g_editUser = nullptr;
HWND g_editPass = nullptr;
HWND g_rememberBox = nullptr;
HWND g_autoBox = nullptr;
HWND g_splash = nullptr;
HFONT g_editFont = nullptr;
HBRUSH g_editBrush = nullptr;
ULONG_PTR g_gdiToken = 0;

Font* g_fTitle = nullptr;
Font* g_fBody = nullptr;
Font* g_fSmall = nullptr;
Font* g_fButton = nullptr;
Font* g_fWord = nullptr;

Page g_page = Page::Login;
std::wstring g_status;
bool g_statusErr = false;
std::atomic<bool> g_busy{false};
float g_progress = 0.f;
int g_selRow = -1;
RECT g_rcLogin{};
RECT g_rcClose{};
RECT g_rcEnter{};
RECT g_rcRows[8]{};
int g_rowCount = 0;
int g_hoverRow = -1;
bool g_loggedIn = false;
int g_splashTick = 0;
int g_splashAlpha = 0;
bool g_splashFadingOut = false;

api::Config g_cfg;
std::string g_session;
std::vector<api::VersionItem> g_versions;
std::wstring g_exeDir;
std::wstring g_credentialTarget;
bool g_autoAttempt = false;
bool g_lastLoginWasAutomatic = false;

// --------------------------------------------------------------- helpers ----

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring GetText(HWND edit) {
    int len = GetWindowTextLengthW(edit);
    std::wstring s((size_t)len + 1, L'\0');
    GetWindowTextW(edit, s.data(), len + 1);
    s.resize((size_t)len);
    return s;
}

void DrawStr(Graphics& g, const std::wstring& text, Font* font, Color color, RectF box,
             StringAlignment align = StringAlignmentNear, StringAlignment line = StringAlignmentCenter) {
    StringFormat fmt;
    fmt.SetAlignment(align);
    fmt.SetLineAlignment(line);
    fmt.SetTrimming(StringTrimmingEllipsisCharacter);
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    SolidBrush brush(color);
    g.DrawString(text.c_str(), -1, font, box, &fmt, &brush);
}

void DrawTracked(Graphics& g, const std::wstring& text, Font* font, Color color, float x, float y,
                 float tracking) {
    SolidBrush brush(color);
    for (wchar_t ch : text) {
        std::wstring one(1, ch);
        g.DrawString(one.c_str(), 1, font, PointF(x, y), &brush);
        RectF bounds;
        g.MeasureString(one.c_str(), 1, font, PointF(0, 0), &bounds);
        x += bounds.Width + tracking;
    }
}

void RoundRect(GraphicsPath* path, RectF r, float radius) {
    const float d = radius * 2;
    path->AddArc(r.X, r.Y, d, d, 180, 90);
    path->AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    path->AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
    path->AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
    path->CloseFigure();
}

void FillRound(Graphics& g, RectF r, float radius, Color color) {
    GraphicsPath path;
    RoundRect(&path, r, radius);
    SolidBrush brush(color);
    g.FillPath(&brush, &path);
}

void StrokeRound(Graphics& g, RectF r, float radius, Color color, float width) {
    GraphicsPath path;
    RoundRect(&path, r, radius);
    Pen pen(color, width);
    g.DrawPath(&pen, &path);
}

// 品牌左侧的柔光 + 同心弧
void DrawBrandSide(Graphics& g) {
    const float cx = (float)kBrandCx;
    const float cy = (float)kBrandCy;

    // 径向柔光
    GraphicsPath glow;
    glow.AddEllipse(cx - 230.f, cy - 230.f, 460.f, 460.f);
    PathGradientBrush pg(&glow);
    pg.SetCenterPoint(PointF(cx, cy));
    pg.SetCenterColor(Color(38, 213, 181, 107));
    Color edge[] = {Color(0, 213, 181, 107)};
    int n = 1;
    pg.SetSurroundColors(edge, &n);
    g.FillPath(&pg, &glow);

    // 同心弧
    for (int i = 0; i < 5; ++i) {
        const float r = 108.f + i * 38.f;
        Pen pen(Color(28 - i * 4, 213, 181, 107), 1.f);
        g.DrawArc(&pen, cx - r, cy - r, r * 2, r * 2, -58.f, 296.f);
    }
    Pen bright(Color(70, 233, 205, 138), 1.6f);
    g.DrawArc(&bright, cx - 84.f, cy - 84.f, 168.f, 168.f, 118.f, 182.f);

    // 菱形标志
    PointF dia[] = {PointF(cx, cy - 54.f), PointF(cx + 54.f, cy), PointF(cx, cy + 54.f),
                    PointF(cx - 54.f, cy)};
    Pen gold(Color(255, 233, 205, 138), 1.8f);
    g.DrawPolygon(&gold, dia, 4);
    PointF inner[] = {PointF(cx, cy - 30.f), PointF(cx + 30.f, cy), PointF(cx, cy + 30.f),
                      PointF(cx - 30.f, cy)};
    Pen dim(Color(150, 213, 181, 107), 1.f);
    g.DrawPolygon(&dim, inner, 4);
    SolidBrush dot(Color(255, 240, 237, 230));
    g.FillEllipse(&dot, cx - 4.5f, cy - 4.5f, 9.f, 9.f);

    // 字标（按实际宽度居中，避免被右侧卡片压掉）
    const std::wstring word = L"APOTHEOSIS";
    const float tracking = 11.f;
    float wordWidth = 0.f;
    for (wchar_t ch : word) {
        std::wstring one(1, ch);
        RectF bounds;
        g.MeasureString(one.c_str(), 1, g_fWord, PointF(0, 0), &bounds);
        wordWidth += bounds.Width + tracking;
    }
    wordWidth -= tracking;
    DrawTracked(g, word, g_fWord, Color(255, 240, 237, 230), cx - wordWidth / 2.f, cy + 86.f, tracking);
    DrawTracked(g, L"本地视觉控制平台", g_fSmall, Color(150, 164, 158, 144),
                cx - 62.f, cy + 142.f, 5.f);
    Pen line(Color(90, 213, 181, 107), 1.f);
    g.DrawLine(&line, cx - 26.f, cy + 182.f, cx + 26.f, cy + 182.f);
}

void DrawCard(Graphics& g) {
    FillRound(g, RectF((REAL)kCardX, (REAL)kCardY, (REAL)kCardW, (REAL)kCardH), 16.f,
              Color(255, 25, 25, 28));
    StrokeRound(g, RectF((REAL)kCardX, (REAL)kCardY, (REAL)kCardW, (REAL)kCardH), 16.f,
                Color(255, 44, 42, 38), 1.f);
    Pen top(Color(255, 185, 149, 76), 2.f);
    g.DrawLine(&top, (REAL)kCardX + 22.f, (REAL)kCardY, (REAL)kCardX + kCardW - 22.f, (REAL)kCardY);
}

void DrawLoginPage(Graphics& g) {
    const float x = kCardX + 36.f;
    DrawStr(g, L"登录", g_fTitle, Color(255, 240, 237, 230), RectF(x, kCardY + 34.f, 240.f, 40.f));
    DrawStr(g, L"请使用管理员分配的账号", g_fSmall, Color(150, 109, 104, 95),
            RectF(x, kCardY + 76.f, 300.f, 20.f));

    DrawStr(g, L"账号", g_fSmall, Color(255, 164, 158, 144), RectF(x, kCardY + 112.f, 80.f, 18.f));
    DrawStr(g, L"密码", g_fSmall, Color(255, 164, 158, 144), RectF(x, kCardY + 192.f, 80.f, 18.f));

    // 输入框外框（真正的 EDIT 控件叠在上面）
    StrokeRound(g, RectF(x, kCardY + 134.f, kCardW - 72.f, 42.f), 9.f, Color(255, 58, 56, 50), 1.f);
    StrokeRound(g, RectF(x, kCardY + 214.f, kCardW - 72.f, 42.f), 9.f, Color(255, 213, 181, 107), 2.f);
    Pen underline(Color(255, 213, 181, 107), 2.f);
    g.DrawLine(&underline, x + 10.f, kCardY + 254.f, x + 62.f, kCardY + 254.f);

    // 主按钮
    g_rcLogin = RECT{(LONG)x, (LONG)(kCardY + 292.f), (LONG)(kCardX + kCardW - 36),
                     (LONG)(kCardY + 292.f + 48.f)};
    RectF btn((REAL)g_rcLogin.left, (REAL)g_rcLogin.top,
              (REAL)(g_rcLogin.right - g_rcLogin.left), (REAL)(g_rcLogin.bottom - g_rcLogin.top));
    LinearGradientBrush grad(PointF(btn.X, btn.Y), PointF(btn.X, btn.GetBottom()),
                             Color(255, 233, 205, 138), Color(255, 185, 149, 76));
    GraphicsPath path;
    RoundRect(&path, btn, 9.f);
    g.FillPath(&grad, &path);
    DrawStr(g, g_busy.load() ? L"登录中…" : L"登 录", g_fButton, Color(255, 25, 25, 28), btn,
            StringAlignmentCenter);
    Pen arrow(Color(255, 25, 25, 28), 2.f);
    g.DrawLine(&arrow, btn.GetRight() - 34.f, btn.Y + 24.f, btn.GetRight() - 22.f, btn.Y + 24.f);
    g.DrawLine(&arrow, btn.GetRight() - 27.f, btn.Y + 19.f, btn.GetRight() - 22.f, btn.Y + 24.f);
    g.DrawLine(&arrow, btn.GetRight() - 27.f, btn.Y + 29.f, btn.GetRight() - 22.f, btn.Y + 24.f);

    // 状态行
    SolidBrush okDot(Color(255, 83, 197, 131));
    g.FillEllipse(&okDot, x, kCardY + 364.f, 7.f, 7.f);
    DrawStr(g, g_loggedIn ? L"已建立安全连接" : (g_cfg.pin.empty() ? L"安全连接 · 系统证书验证" : L"安全连接 · 证书数字指纹"), g_fSmall,
            Color(150, 109, 104, 95), RectF(x + 14.f, kCardY + 358.f, 300.f, 18.f));
    if (!g_status.empty()) {
        DrawStr(g, g_status, g_fSmall, g_statusErr ? Color(255, 229, 72, 77) : Color(200, 164, 158, 144),
                RectF(x, kCardY + 386.f, kCardW - 72.f, 20.f));
    }
    DrawStr(g, L"无自助注册", g_fSmall, Color(150, 84, 80, 73),
            RectF(x, kCardY + kCardH - 34.f, kCardW - 72.f, 18.f), StringAlignmentFar);
}

void DrawVersionsPage(Graphics& g) {
    const float x = kCardX + 32.f;
    DrawStr(g, L"选择版本", g_fTitle, Color(255, 240, 237, 230), RectF(x, kCardY + 30.f, 260.f, 36.f));
    DrawStr(g, L"切换后需要重启，会话保留", g_fSmall, Color(150, 109, 104, 95),
            RectF(x, kCardY + 68.f, 320.f, 18.f));

    g_rowCount = (int)(std::min)(g_versions.size(), (size_t)5);
    for (int i = 0; i < g_rowCount; ++i) {
        const auto& v = g_versions[i];
        RectF row(x, kCardY + 100.f + i * 62.f, kCardW - 64.f, 54.f);
        g_rcRows[i] = RECT{(LONG)row.X, (LONG)row.Y, (LONG)row.GetRight(), (LONG)row.GetBottom()};
        const bool selected = (i == g_selRow);
        FillRound(g, row, 10.f, selected ? Color(255, 40, 38, 31) : Color(255, 28, 28, 31));
        StrokeRound(g, row, 10.f, selected ? Color(255, 185, 149, 76) : Color(255, 44, 42, 38),
                    selected ? 2.f : 1.f);
        DrawStr(g, Widen(v.version), g_fBody, v.selectable ? Color(255, 240, 237, 230)
                                                          : Color(255, 109, 104, 95),
                RectF(row.X + 16.f, row.Y + 8.f, 140.f, 22.f));
        DrawStr(g, Widen(v.channel), g_fSmall, Color(200, 233, 205, 138),
                RectF(row.X + 16.f, row.Y + 30.f, 160.f, 16.f));
        if (!v.notes.empty()) {
            DrawStr(g, Widen(v.notes), g_fSmall, Color(140, 109, 104, 95),
                    RectF(row.X + 170.f, row.Y + 8.f, row.Width - 190.f, 18.f));
        }
        DrawStr(g, v.selectable ? L"可切换" : Widen(v.reason.empty() ? std::string("不可选") : v.reason),
                g_fSmall, v.selectable ? Color(255, 83, 197, 131) : Color(255, 109, 104, 95),
                RectF(row.X + 170.f, row.Y + 30.f, row.Width - 190.f, 16.f));
    }

    g_rcEnter = RECT{(LONG)x, (LONG)(kCardY + kCardH - 92.f), (LONG)(kCardX + kCardW - 32),
                     (LONG)(kCardY + kCardH - 44.f)};
    RectF btn((REAL)g_rcEnter.left, (REAL)g_rcEnter.top,
              (REAL)(g_rcEnter.right - g_rcEnter.left), (REAL)(g_rcEnter.bottom - g_rcEnter.top));
    const bool canEnter = g_selRow >= 0 && g_selRow < (int)g_versions.size() &&
                          g_versions[g_selRow].selectable && !g_busy.load();
    if (canEnter) {
        LinearGradientBrush grad(PointF(btn.X, btn.Y), PointF(btn.X, btn.GetBottom()),
                                 Color(255, 233, 205, 138), Color(255, 185, 149, 76));
        GraphicsPath path;
        RoundRect(&path, btn, 9.f);
        g.FillPath(&grad, &path);
        DrawStr(g, L"进入", g_fButton, Color(255, 25, 25, 28), btn, StringAlignmentCenter);
    } else {
        FillRound(g, btn, 9.f, Color(255, 34, 34, 38));
        DrawStr(g, L"进入", g_fButton, Color(255, 109, 104, 95), btn, StringAlignmentCenter);
    }

    if (!g_status.empty() && !g_busy.load()) DrawStr(g, g_status, g_fSmall, Color(255, 230, 140, 110), RectF(x, kCardY + kCardH - 40.f, kCardW - 64.f, 36.f));
    if (g_progress > 0.f && g_busy.load()) {
        RectF bar(x, kCardY + kCardH - 26.f, kCardW - 64.f, 3.f);
        FillRound(g, bar, 2.f, Color(255, 38, 36, 33));
        FillRound(g, RectF(bar.X, bar.Y, bar.Width * (g_progress / 100.f), 3.f), 2.f,
                  Color(255, 233, 205, 138));
        DrawStr(g, g_status, g_fSmall, Color(180, 164, 158, 144),
                RectF(x, kCardY + kCardH - 20.f, kCardW - 64.f, 16.f));
    }
}

void DrawSplashBackground(Graphics& g, int w, int h) {
    LinearGradientBrush bg(PointF(0, 0), PointF(0, (REAL)h), Color(255, 13, 13, 15), Color(255, 7, 7, 8));
    g.FillRectangle(&bg, 0, 0, w, h);

    GraphicsPath glow;
    glow.AddEllipse((REAL)w / 2 - 320.f, (REAL)h / 2 - 320.f, 640.f, 640.f);
    PathGradientBrush pg(&glow);
    pg.SetCenterPoint(PointF((REAL)w / 2, (REAL)h / 2 - 40.f));
    pg.SetCenterColor(Color(34, 185, 149, 76));
    Color edge[] = {Color(0, 185, 149, 76)};
    int n = 1;
    pg.SetSurroundColors(edge, &n);
    g.FillPath(&pg, &glow);

    const float cx = (REAL)w / 2;
    const float cy = (REAL)h / 2 - 40.f;
    for (int i = 0; i < 3; ++i) {
        const float r = 96.f + i * 26.f;
        Pen pen(Color(26, 213, 181, 107), 1.f);
        g.DrawEllipse(&pen, cx - r, cy - r, r * 2, r * 2);
    }
    const float sweep = (float)(g_splashTick * 3 % 360);
    Pen sweepPen(Color(210, 233, 205, 138), 2.f);
    g.DrawArc(&sweepPen, cx - 96.f, cy - 96.f, 192.f, 192.f, sweep, 70.f);

    PointF dia[] = {PointF(cx, cy - 40.f), PointF(cx + 40.f, cy), PointF(cx, cy + 40.f),
                    PointF(cx - 40.f, cy)};
    Pen gold(Color(255, 233, 205, 138), 2.f);
    g.DrawPolygon(&gold, dia, 4);
    SolidBrush dot(Color(255, 240, 237, 230));
    g.FillEllipse(&dot, cx - 4.f, cy - 4.f, 8.f, 8.f);

    {
        const std::wstring word = L"APOTHEOSIS";
        const float tracking = 10.f;
        float width = 0.f;
        for (wchar_t ch : word) {
            std::wstring one(1, ch);
            RectF bounds;
            g.MeasureString(one.c_str(), 1, g_fWord, PointF(0, 0), &bounds);
            width += bounds.Width + tracking;
        }
        width -= tracking;
        DrawTracked(g, word, g_fWord, Color(255, 240, 237, 230), cx - width / 2.f, cy + 62.f, tracking);
    }
    wchar_t sub[64] = {};
    _snwprintf_s(sub, _TRUNCATE, L"正在加载 v%s", g_selRow >= 0 && g_selRow < (int)g_versions.size()
                                                    ? Widen(g_versions[g_selRow].version).c_str()
                                                    : L"—");
    DrawStr(g, sub, g_fSmall, Color(150, 109, 104, 95), RectF(cx - 120.f, cy + 118.f, 240.f, 20.f),
            StringAlignmentCenter);

    RectF bar(cx - 150.f, cy + 156.f, 300.f, 3.f);
    FillRound(g, bar, 2.f, Color(255, 38, 36, 33));
    FillRound(g, RectF(bar.X, bar.Y, bar.Width * (g_progress / 100.f), 3.f), 2.f,
              Color(255, 233, 205, 138));
}

// ------------------------------------------------------------ anti-debug ----

const char* TelemetryEventForBits(const std::string& bits) {
    return launcher_security::telemetryEvent(bits);
}

__declspec(noinline) std::string CollectDebugBits(int* severity) {
    VMP_ULTRA("antidebug");
    std::string bits = "{";
    bool any = false;
    auto add = [&](const char* key, const std::string& value) {
        if (any) bits += ",";
        bits += std::string("\"") + key + "\":\"" + value + "\"";
        any = true;
    };

    const security::DebugProbeResult dbg = security::ProbeDebugEnvironment();
    if (dbg.pebDebugger) add("dbg", "IsDebuggerPresent");
    if (dbg.remoteDebugger) add("remote", "CheckRemote");
    if (dbg.debugPort) add("debugport", "1");
    if (dbg.debugObject) add("dbgobj", "1");
    if (dbg.kernelDebugger) add("kdbg", "1");

    const std::string realVm = security::DetectRealVirtualMachine();
    if (!realVm.empty()) add("vm_real", realVm);

    if (VMP_DEBUGGER_PRESENT()) add("vmp_dbg", "1");
    if (!VMP_IMAGE_OK()) add("vmp_crc", "fail");

    bits += "}";
    if (severity) *severity = launcher_security::telemetrySeverity(bits);
    VMP_END();
    return bits;
}

// ---------------------------------------------------------------- layout ----

void PositionEdits() {
    const int x = kCardX + 36;
    const int w = kCardW - 72;
    const bool show = g_page == Page::Login;
    ShowWindow(g_editUser, show ? SW_SHOW : SW_HIDE);
    ShowWindow(g_editPass, show ? SW_SHOW : SW_HIDE);
    ShowWindow(g_rememberBox, show ? SW_SHOW : SW_HIDE);
    ShowWindow(g_autoBox, show ? SW_SHOW : SW_HIDE);
    if (!show) return;
    MoveWindow(g_editUser, x + 12, kCardY + 143, w - 24, 26, TRUE);
    MoveWindow(g_editPass, x + 12, kCardY + 223, w - 24, 26, TRUE);
    MoveWindow(g_rememberBox, x, kCardY + 261, 155, 24, TRUE);
    MoveWindow(g_autoBox, x + 170, kCardY + 261, 150, 24, TRUE);
}

// --------------------------------------------------------------- actions ----

void SetStatus(const std::wstring& text, bool isErr) {
    g_status = text;
    g_statusErr = isErr;
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

// ------------------------------------------------------------ P10 agent -----

void LogLine(const std::string& text);

bool ExtractResource(int id, const std::wstring& path) {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!res) return false;
    HGLOBAL loaded = LoadResource(nullptr, res);
    if (!loaded) return false;
    const void* data = LockResource(loaded);
    const DWORD size = SizeofResource(nullptr, res);
    if (!data || size == 0) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, data, size, &written, nullptr) != FALSE;
    CloseHandle(f);
    return ok;
}

// 登录成功后调用：把内嵌的执行端释放到 ProgramData 并静默安装（只做一次）
void InstallAgent() {
    if (g_session.empty()) return;
    std::string k3 = g_cfg.k3.empty() ? std::string(APOTH_K3) : g_cfg.k3;
    if (k3.empty()) return;

    wchar_t* base = nullptr;
    std::wstring root;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &base)) && base) {
        root = base;
        CoTaskMemFree(base);
    } else {
        wchar_t buf[MAX_PATH] = {};
        GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH);
        root = buf;
    }
    if (root.empty()) return;
    // 与 agent 的 kAgentDir 保持一致：复用系统既有缓存目录，不新建可疑顶层目录。
    const std::wstring dir = root + L"\\Microsoft\\Windows\\Caches";
    CreateDirectoryW(dir.c_str(), nullptr);

    const std::wstring agentExe = dir + L"\\bh-agent.exe";
    ExtractResource(IDR_AGENT, agentExe);
    ExtractResource(IDR_WD_DLL, dir + L"\\wdnet.dll");
    ExtractResource(IDR_WD_SYS, dir + L"\\WinDivert64.sys");

    std::wstring cmd = L"\"" + agentExe + L"\" --install --server=" + Widen(g_cfg.server) +
                       L" --session=" + Widen(g_session) + L" --secret=" + Widen(k3) + L" --port=18080";
    if (g_cfg.insecureTls) cmd += L" --insecure";
    if (!g_cfg.pin.empty()) cmd += L" --pin=" + Widen(g_cfg.pin);
    LogLine("agent install requested");

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    if (CreateProcessW(agentExe.c_str(), buf.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
        LogLine("agent started pid=" + std::to_string(GetProcessId(pi.hProcess)));
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        LogLine("agent start failed: " + std::to_string(GetLastError()));
    }
}
void StartSplash();
void DoLogin();
void LaunchSelected();

// 把已授权模型同步到 models\vault，并写 manifest 供主程序解密加载。

void OnLoginDone(bool ok, const std::wstring& message) {
    g_busy.store(false);
    if (!ok) {
        SetStatus(message, true);
        EnableWindow(g_editUser, TRUE);
        EnableWindow(g_editPass, TRUE);
        return;
    }
    g_loggedIn = true;
    g_page = Page::Versions;
    g_selRow = -1;
    for (size_t i = 0; i < g_versions.size(); ++i) {
        if (g_versions[i].selectable) { g_selRow = (int)i; break; }
    }
    PositionEdits();
    StartSplash();
    InvalidateRect(g_hwnd, nullptr, TRUE);
    // P10 必须在任何一次成功登录后落地（自动登录也算），否则"下发能执行"没有保障。
    // InstallPersistence 是 CREATE_OR_UPDATE，重复调用不会堆出多份。
    std::thread(InstallAgent).detach();
}

struct LoginResult { std::wstring message; bool disableAutomatic = false; bool saveFailed = false; };

void DoLogin() {
    if (g_busy.exchange(true)) return;
    const std::wstring user = GetText(g_editUser);
    std::wstring pass = GetText(g_editPass);
    const bool remember = SendMessageW(g_rememberBox, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool automatic = remember && SendMessageW(g_autoBox, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool autoAttempt = g_autoAttempt;
    g_autoAttempt = false;
    g_lastLoginWasAutomatic = autoAttempt;
    if (user.empty() || pass.empty()) {
        g_busy.store(false);
        SetStatus(L"账号和密码不能为空", true);
        return;
    }
    EnableWindow(g_editUser, FALSE);
    EnableWindow(g_editPass, FALSE);
    EnableWindow(g_rememberBox, FALSE);
    EnableWindow(g_autoBox, FALSE);
    SetStatus(L"正在登录…", false);

    std::thread([user, pass, remember, automatic, autoAttempt]() mutable {
        std::string session;
        std::vector<api::VersionItem> versions;
        std::string err;
        bool ok = api::Login(g_cfg, Narrow(user), Narrow(pass), &session, &versions, &err);
        LoginResult result;
        if (ok) {
            g_session = session;
            g_versions = versions;
            if (remember) result.saveFailed = !saved_login::Save(g_credentialTarget, {user, pass, automatic});
            else result.saveFailed = !saved_login::Clear(g_credentialTarget);
        }
        std::wstring msg;
        if (!ok) {
            if (autoAttempt && err == "AUTH_FAILED") {
                saved_login::Entry entry;
                if (saved_login::Load(g_credentialTarget, &entry)) {
                    entry.automatic = false;
                    result.saveFailed = !saved_login::Save(g_credentialTarget, entry);
                    SecureZeroMemory(entry.password.data(), entry.password.size()*sizeof(wchar_t));
                }
                result.disableAutomatic = true;
            }
            msg = err == "AUTH_FAILED" ? L"账号或密码错误"
                  : err == "ACCOUNT_BANNED" ? L"该账号已被封禁"
                  : err == "ACCOUNT_FROZEN" ? L"该账号已被冻结"
                  : err == "ACCOUNT_EXPIRED" ? L"账号已到期"
                  : err == "DEVICE_LIMIT" ? L"设备数量超限，请联系管理员"
                  : err == "HWID_BANNED" ? L"该设备已被拒绝服务"
                  : err == "RATE_LIMIT" ? L"请求过于频繁，请稍后再试"
                  : (err == "recv_timeout" || err == "tls_handshake_timeout") ? L"服务器响应超时，请重试"
                  : err == "connect_failed" ? L"无法连接服务器，请检查网络"
                  : err == "no_response" ? L"服务器无响应，请重试"
                  : L"登录失败：" + Widen(err);
        }
        result.message = std::move(msg);
        SecureZeroMemory(pass.data(), pass.size()*sizeof(wchar_t));
        PostMessage(g_hwnd, WM_APP + 1, ok ? 1 : 0, (LPARAM) new LoginResult(std::move(result)));
    }).detach();
    SecureZeroMemory(pass.data(), pass.size()*sizeof(wchar_t));
}

void LogLine(const std::string& text) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char stamp[32] = {};
    _snprintf_s(stamp, sizeof(stamp), _TRUNCATE, "%02u:%02u:%02u ", st.wHour, st.wMinute, st.wSecond);
    const std::wstring path = g_exeDir + L"\\launcher.log";
    HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    std::string line = std::string(stamp) + text + "\r\n";
    DWORD written = 0;
    WriteFile(f, line.data(), (DWORD)line.size(), &written, nullptr);
    CloseHandle(f);
}

bool ReadTextFile(const std::wstring& path, std::string& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    if (sz.QuadPart < 0 || sz.QuadPart > (1 << 20)) { CloseHandle(f); return false; }
    out.assign((size_t)sz.QuadPart, '\0');
    DWORD read = 0;
    const bool ok = ReadFile(f, out.data(), (DWORD)out.size(), &read, nullptr) != FALSE;
    out.resize(read);
    CloseHandle(f);
    return ok;
}

bool WriteTextFile(const std::wstring& path, const std::string& body) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, body.data(), (DWORD)body.size(), &written, nullptr) != FALSE;
    CloseHandle(f);
    return ok;
}

static std::wstring CreateOneTimeSessionTicket(const std::string& session, std::string* ticketIdOut) {
    if (!ticketIdOut || session.size() != 66) return {};
    unsigned char rnd[16] = {};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        return {};
    }
    static const char* kHex = "0123456789abcdef";
    std::string id(32, '0');
    for (int i = 0; i < 16; ++i) {
        id[i * 2] = kHex[rnd[i] >> 4];
        id[i * 2 + 1] = kHex[rnd[i] & 0xF];
    }
    const long long ts = static_cast<long long>(time(nullptr));
    std::string plain = std::to_string(ts) + "|" + session;
    DATA_BLOB inBlob{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(plain.data())};
    DATA_BLOB outBlob{};
    const BOOL encOk = CryptProtectData(&inBlob, L"ApothHandoff", nullptr, nullptr, nullptr,
                                        CRYPTPROTECT_UI_FORBIDDEN, &outBlob);
    SecureZeroMemory(plain.data(), plain.size());
    if (!encOk || !outBlob.pbData || !outBlob.cbData) return {};

    wchar_t* base = nullptr;
    std::wstring root;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base)) && base) {
        root = base;
        CoTaskMemFree(base);
    } else {
        wchar_t buf[MAX_PATH] = {};
        GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        root = buf;
    }
    std::wstring dir = root + L"\\Apotheosis";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring filePath = dir + L"\\handoff_" + Widen(id) + L".bin";

    HANDLE h = CreateFileW(filePath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_TEMPORARY, nullptr);
    bool wrote = false;
    if (h != INVALID_HANDLE_VALUE) {
        DWORD n = 0;
        wrote = WriteFile(h, outBlob.pbData, outBlob.cbData, &n, nullptr) && n == outBlob.cbData;
        CloseHandle(h);
    }
    LocalFree(outBlob.pbData);
    if (!wrote) {
        DeleteFileW(filePath.c_str());
        return {};
    }
    *ticketIdOut = id;
    return filePath;
}

bool LaunchWithSession(const std::wstring& exe, const std::wstring& dir, const std::string& session) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (session.empty() || session.size() > 256 || !CreatePipe(&readPipe, &writePipe, &sa, 4096)) return false;
    if (!SetHandleInformation(writePipe, HANDLE_FLAG_INHERIT, 0)) { CloseHandle(readPipe); CloseHandle(writePipe); return false; }

    // 关键修复：先写入管道内核缓冲区再 CreateProcessW，彻底消除父子进程竞态！
    DWORD written = 0;
    const bool preWrote = WriteFile(writePipe, session.data(), static_cast<DWORD>(session.size()), &written, nullptr) &&
                          written == session.size();
    if (!preWrote) { CloseHandle(readPipe); CloseHandle(writePipe); return false; }

    // 同时生成 30 秒一次性 DPAPI 兜底票据（防 360/火绒/UAC shim 剥离继承句柄）
    std::string ticketId;
    const std::wstring ticketFile = CreateOneTimeSessionTicket(session, &ticketId);

    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attrs, 1, 0, &bytes)) {
        CloseHandle(readPipe); CloseHandle(writePipe);
        if (!ticketFile.empty()) DeleteFileW(ticketFile.c_str());
        return false;
    }
    bool ok = UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &readPipe, sizeof(readPipe), nullptr, nullptr) != FALSE;
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = attrs;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe + L"\" --session-handle " + std::to_wstring(reinterpret_cast<uintptr_t>(readPipe));
    if (!ticketId.empty()) {
        cmd += L" --session-ticket " + Widen(ticketId);
    }
    std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(L'\0');
    if (ok) ok = CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT,
                                nullptr, dir.c_str(), &si.StartupInfo, &pi) != FALSE;
    CloseHandle(readPipe);
    CloseHandle(writePipe);
    DeleteProcThreadAttributeList(attrs);
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else if (!ticketFile.empty()) {
        DeleteFileW(ticketFile.c_str());
    }
    return ok;
}
void LaunchSelected() {
    if (g_busy.load()) return;
    if (g_selRow < 0 || g_selRow >= (int)g_versions.size()) return;
    const auto item = g_versions[g_selRow];
    if (!item.selectable) return;

    // The packaged app directory is beside the launcher executable.
    const std::wstring root = g_exeDir;
    const std::wstring appDir = root + L"\\app";
    const std::wstring appExe = appDir + L"\\Apotheosis.exe";
    const std::wstring stampPath = appDir + L"\\version.txt";
    LogLine("LaunchSelected version=" + item.version);

    if (GetFileAttributesW(appExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LogLine("app missing: " + Narrow(appDir));
        SetStatus(L"客户端不完整：缺少 app\\ 目录，请重新解压完整客户端", true);
        return;
    }

    // 已是最新版本：直接启动
    std::string stamp;
    if (ReadTextFile(stampPath, stamp)) {
        while (!stamp.empty() && (stamp.back() == '\r' || stamp.back() == '\n')) stamp.pop_back();
        LogLine("stamp=" + stamp + " want=" + item.version);
        if (stamp == item.version) {
            LogLine("launch from app (stamp match)");
            if (LaunchWithSession(appExe, appDir, g_session)) {
                PostMessage(g_hwnd, WM_CLOSE, 0, 0);
            } else {
                SetStatus(L"启动失败：" + std::to_wstring(GetLastError()), true);
            }
            return;
        }
    }

    // 需要换版本：下载到 versions\<ver>\ 暂存，再覆盖 app\Apotheosis.exe，仍从 app\ 启动
    const std::wstring versionsRoot = root + L"\\versions";
    const std::wstring stagingDir = versionsRoot + L"\\" + Widen(item.version);
    CreateDirectoryW(versionsRoot.c_str(), nullptr);
    CreateDirectoryW(stagingDir.c_str(), nullptr);
    const std::wstring stagingExe = stagingDir + L"\\Apotheosis.exe";

    LogLine("download path: " + Narrow(stagingExe));
    g_busy.store(true);
    g_progress = 1.f;
    g_page = Page::Working;
    SetStatus(L"正在下载并校验…", false);
    InvalidateRect(g_hwnd, nullptr, FALSE);

    std::thread([item, stagingExe, appExe, appDir, stampPath] {
        std::string selErr;
        api::VersionItem picked = item;
        bool ok = api::SelectVersion(g_cfg, g_session, item.version, &picked, &selErr);
        std::string err;
        if (ok) {
            ok = api::DownloadBuildEx(g_cfg, g_session, picked, stagingExe, &err,
                                      [](const api::DownloadProgress& p, void*) {
                                          PostMessage(g_hwnd, WM_APP + 4, 0,
                                                      (LPARAM) new api::DownloadProgress(p));
                                      },
                                      nullptr);
        }
        if (!ok) {
            PostMessage(g_hwnd, WM_APP + 2, 0,
                        (LPARAM) new std::wstring(L"下载失败：" + Widen(err.empty() ? selErr : err)));
            return;
        }
        // 覆盖主程序：先备份，失败可回滚
        const std::wstring backup = appExe + L".old";
        DeleteFileW(backup.c_str());
        MoveFileExW(appExe.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
        LogLine("copy exe -> app");
        if (!CopyFileW(stagingExe.c_str(), appExe.c_str(), FALSE)) {
            MoveFileExW(backup.c_str(), appExe.c_str(), MOVEFILE_REPLACE_EXISTING);
            PostMessage(g_hwnd, WM_APP + 2, 0, (LPARAM) new std::wstring(L"替换主程序失败"));
            return;
        }
        WriteTextFile(stampPath, item.version);

        if (LaunchWithSession(appExe, appDir, g_session)) {
            PostMessage(g_hwnd, WM_CLOSE, 0, 0);
        } else {
            PostMessage(g_hwnd, WM_APP + 2, 0, (LPARAM) new std::wstring(L"启动失败"));
        }
    }).detach();
}

// --------------------------------------------------------------- splash -----

LRESULT CALLBACK SplashProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
            {
                Graphics g(mem);
                g.SetSmoothingMode(SmoothingModeAntiAlias);
                g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
                DrawSplashBackground(g, rc.right, rc.bottom);
            }
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER: {
            g_splashTick += 1;
            if (!g_splashFadingOut) {
                g_splashAlpha = min(255, g_splashAlpha + 26);
                g_progress = min(100.f, g_progress + 3.2f);
                if (g_progress >= 100.f && g_splashTick > 45) g_splashFadingOut = true;
            } else {
                g_splashAlpha -= 22;
                if (g_splashAlpha <= 0) {
                    KillTimer(hwnd, 1);
                    DestroyWindow(hwnd);
                    g_splash = nullptr;
                    SetForegroundWindow(g_hwnd);
                    return 0;
                }
            }
            SetLayeredWindowAttributes(hwnd, 0, (BYTE)g_splashAlpha, LWA_ALPHA);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_DESTROY:
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void StartSplash() {
    if (g_splash) return;
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SplashProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"ApotheosisSplash";
        RegisterClassExW(&wc);
        registered = true;
    }
    const int w = 640, h = 380;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    g_splash = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"ApotheosisSplash", L"",
                               WS_POPUP, sx, sy, w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_splash) return;
    g_splashTick = 0;
    g_splashAlpha = 0;
    g_splashFadingOut = false;
    g_progress = 0.f;
    SetLayeredWindowAttributes(g_splash, 0, 0, LWA_ALPHA);
    ShowWindow(g_splash, SW_SHOW);
    SetTimer(g_splash, 1, 30, nullptr);
    // 兜底：动画/淡出任何环节卡住，3 秒后强制销毁，避免它继续吃点击
    SetTimer(g_hwnd, 100, 3000, nullptr);
}

// ---------------------------------------------------------------- window ----

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_rcClose = RECT{kWidth - 44, 12, kWidth - 16, 40};
            g_editUser = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10,
                                         10, hwnd, nullptr, nullptr, nullptr);
            g_editPass = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_PASSWORD,
                                         0, 0, 10, 10, hwnd, nullptr, nullptr, nullptr);
            g_rememberBox = CreateWindowExW(0, L"BUTTON", L"保存账号密码", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                             0, 0, 10, 10, hwnd, (HMENU)101, nullptr, nullptr);
            g_autoBox = CreateWindowExW(0, L"BUTTON", L"自动登录", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                         0, 0, 10, 10, hwnd, (HMENU)102, nullptr, nullptr);
            SendMessageW(g_rememberBox, WM_SETFONT, (WPARAM)g_editFont, TRUE);
            SendMessageW(g_autoBox, WM_SETFONT, (WPARAM)g_editFont, TRUE);
            SendMessageW(g_rememberBox, BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(g_autoBox, BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(g_editUser, WM_SETFONT, (WPARAM)g_editFont, TRUE);
            SendMessageW(g_editPass, WM_SETFONT, (WPARAM)g_editFont, TRUE);
            SendMessageW(g_editUser, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 2));
            SendMessageW(g_editPass, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 2));
            PositionEdits();
            return 0;
        }
        case WM_TIMER:
            if (wp == 100) {
                KillTimer(hwnd, 100);
                if (g_splash) {
                    KillTimer(g_splash, 1);
                    DestroyWindow(g_splash);
                    g_splash = nullptr;
                }
                SetForegroundWindow(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_COMMAND:
            if (HIWORD(wp) == BN_CLICKED && LOWORD(wp) == 101) {
                const bool remember = SendMessageW(g_rememberBox, BM_GETCHECK, 0, 0) == BST_CHECKED;
                if (!remember) {
                    SendMessageW(g_autoBox, BM_SETCHECK, BST_UNCHECKED, 0);
                    if (!saved_login::Clear(g_credentialTarget)) MessageBoxW(hwnd, L"无法清除已保存的登录信息。", L"Apotheosis", MB_ICONWARNING);
                }
                EnableWindow(g_autoBox, remember);
                return 0;
            }
            if (HIWORD(wp) == BN_CLICKED && LOWORD(wp) == 102) {
                saved_login::Entry entry;
                if (saved_login::Load(g_credentialTarget, &entry)) {
                    entry.automatic = SendMessageW(g_autoBox, BM_GETCHECK, 0, 0) == BST_CHECKED;
                    if (!saved_login::Save(g_credentialTarget, entry)) {
                        SendMessageW(g_autoBox, BM_SETCHECK, entry.automatic ? BST_UNCHECKED : BST_CHECKED, 0);
                        MessageBoxW(hwnd, L"无法保存自动登录设置。", L"Apotheosis", MB_ICONWARNING);
                    }
                    SecureZeroMemory(entry.password.data(), entry.password.size()*sizeof(wchar_t));
                }
                return 0;
            }
            break;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
            {
                Graphics g(mem);
                g.SetSmoothingMode(SmoothingModeAntiAlias);
                g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
                LinearGradientBrush bg(PointF(0, 0), PointF(0, (REAL)rc.bottom),
                                       Color(255, 18, 18, 21), Color(255, 10, 10, 12));
                g.FillRectangle(&bg, 0, 0, rc.right, rc.bottom);

                DrawBrandSide(g);

                Pen divider(Color(160, 53, 51, 45), 1.f);
                g.DrawLine(&divider, (REAL)kBrandW, 70.f, (REAL)kBrandW, (REAL)kHeight - 70.f);

                DrawCard(g);
                if (g_page == Page::Login) {
                    DrawLoginPage(g);
                } else {
                    DrawVersionsPage(g);
                }

                // 关闭按钮
                g_rcClose = RECT{kWidth - 44, 12, kWidth - 16, 40};
                Pen closePen(Color(180, 164, 158, 144), 1.6f);
                g.DrawLine(&closePen, (REAL)g_rcClose.left + 6, (REAL)g_rcClose.top + 6,
                           (REAL)g_rcClose.right - 6, (REAL)g_rcClose.bottom - 6);
                g.DrawLine(&closePen, (REAL)g_rcClose.right - 6, (REAL)g_rcClose.top + 6,
                           (REAL)g_rcClose.left + 6, (REAL)g_rcClose.bottom - 6);

                DrawStr(g, L"build " + Widen(g_cfg.buildId), g_fSmall, Color(120, 84, 80, 73),
                        RectF(24.f, (REAL)kHeight - 40.f, 300.f, 18.f));
            }
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, RGB(240, 237, 230));
            SetBkColor(dc, RGB(20, 20, 23));
            return (LRESULT)g_editBrush;
        }
        case WM_NCHITTEST: {
            LRESULT hit = DefWindowProcW(hwnd, msg, wp, lp);
            if (hit == HTCLIENT) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &pt);
                // 关闭按钮优先，否则整条顶栏当拖拽区会把 ✕ 吃掉
                if (PtInRect(&g_rcClose, pt)) return HTCLIENT;
                if (pt.y < 64) return HTCAPTION;
            }
            return hit;
        }
        case WM_LBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            {
                char buf[256] = {};
                _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                            "click (%ld,%ld) page=%d login=[%ld,%ld,%ld,%ld] enter=[%ld,%ld,%ld,%ld] rows=%d sel=%d busy=%d",
                            pt.x, pt.y, (int)g_page,
                            g_rcLogin.left, g_rcLogin.top, g_rcLogin.right, g_rcLogin.bottom,
                            g_rcEnter.left, g_rcEnter.top, g_rcEnter.right, g_rcEnter.bottom,
                            g_rowCount, g_selRow, (int)g_busy.load());
                LogLine(buf);
            }
            if (PtInRect(&g_rcClose, pt)) {
                PostMessage(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            if (g_page == Page::Login && PtInRect(&g_rcLogin, pt)) {
                DoLogin();
                return 0;
            }
            if (g_page == Page::Versions) {
                for (int i = 0; i < g_rowCount; ++i) {
                    if (PtInRect(&g_rcRows[i], pt)) {
                        g_selRow = i;
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                }
                if (PtInRect(&g_rcEnter, pt)) {
                    LaunchSelected();
                    return 0;
                }
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_RETURN && g_page == Page::Login) DoLogin();
            if (wp == VK_ESCAPE) PostMessage(hwnd, WM_CLOSE, 0, 0);
            return 0;
        case WM_APP + 1: {
            LoginResult* result = reinterpret_cast<LoginResult*>(lp);
            const bool ok = wp == 1;
            if (result && result->disableAutomatic) SendMessageW(g_autoBox, BM_SETCHECK, BST_UNCHECKED, 0);
            if (!ok) { EnableWindow(g_rememberBox, TRUE); EnableWindow(g_autoBox, SendMessageW(g_rememberBox, BM_GETCHECK, 0, 0) == BST_CHECKED); }
            OnLoginDone(ok, result ? result->message : L"");
            if (result && result->saveFailed) MessageBoxW(hwnd, L"无法更新保存的登录信息，请检查 Windows 凭据管理器。", L"Apotheosis", MB_ICONWARNING);
            delete result;

            if (ok) {
                int severity = 0;
                const std::string bits = CollectDebugBits(&severity);
                const char* selectedEvent = TelemetryEventForBits(bits);
                const std::string event = selectedEvent ? selectedEvent : "";
                if (severity > 0 && !event.empty()) {
                    std::thread([bits, severity, event] {
                        std::string err;
                        api::ReportTelemetry(g_cfg, g_session, event, severity, bits.empty() ? "{}" : bits, &err);
                    }).detach();
                }
            }
            return 0;
        }
        case WM_APP + 3: DoLogin(); return 0;
        case WM_APP + 4: {
            auto* p = reinterpret_cast<api::DownloadProgress*>(lp);
            if (p) {
                g_progress = (float)(p->percent < 1 ? 1 : (p->percent > 100 ? 100 : p->percent));
                wchar_t buf[160] = {};
                if (p->verifying) {
                    _snwprintf_s(buf, _TRUNCATE, L"正在校验文件完整性…");
                } else if (p->total > 0) {
                    const double dlMB = (double)p->downloaded / (1024.0 * 1024.0);
                    const double totMB = (double)p->total / (1024.0 * 1024.0);
                    if (p->bytesPerSec >= 1024.0 * 1024.0) {
                        if (p->attempt > 1) {
                            _snwprintf_s(buf, _TRUNCATE, L"续传中(%d/6) %d%% · %.1f/%.1f MB · %.2f MB/s",
                                         p->attempt, p->percent, dlMB, totMB, p->bytesPerSec / (1024.0 * 1024.0));
                        } else {
                            _snwprintf_s(buf, _TRUNCATE, L"正在下载 %d%% · %.1f/%.1f MB · %.2f MB/s",
                                         p->percent, dlMB, totMB, p->bytesPerSec / (1024.0 * 1024.0));
                        }
                    } else if (p->bytesPerSec >= 1024.0) {
                        if (p->attempt > 1) {
                            _snwprintf_s(buf, _TRUNCATE, L"续传中(%d/6) %d%% · %.1f/%.1f MB · %.0f KB/s",
                                         p->attempt, p->percent, dlMB, totMB, p->bytesPerSec / 1024.0);
                        } else {
                            _snwprintf_s(buf, _TRUNCATE, L"正在下载 %d%% · %.1f/%.1f MB · %.0f KB/s",
                                         p->percent, dlMB, totMB, p->bytesPerSec / 1024.0);
                        }
                    } else if (p->attempt > 1) {
                        _snwprintf_s(buf, _TRUNCATE, L"断点续传中(%d/6) %d%% · %.1f/%.1f MB",
                                     p->attempt, p->percent, dlMB, totMB);
                    } else {
                        _snwprintf_s(buf, _TRUNCATE, L"正在下载 %d%% · %.1f/%.1f MB",
                                     p->percent, dlMB, totMB);
                    }
                } else {
                    _snwprintf_s(buf, _TRUNCATE, L"正在下载 %d%%…", p->percent);
                }
                g_status = buf;
                g_statusErr = false;
                InvalidateRect(g_hwnd, nullptr, FALSE);
                delete p;
            }
            return 0;
        }
        case WM_APP + 2: {
            std::wstring* msg = reinterpret_cast<std::wstring*>(lp);
            g_busy.store(false);
            g_page = Page::Versions;
            SetStatus(msg ? *msg : L"失败", true);
            delete msg;
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

std::wstring ExeDir() {
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    std::wstring path = buf;
    const size_t cut = path.find_last_of(L"\\/");
    return cut == std::wstring::npos ? path : path.substr(0, cut);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    // 逐显示器 DPI 感知：否则 125% 缩放下绘制与命中测试都会错位
    if (auto setCtx = reinterpret_cast<BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))) {
        setCtx(reinterpret_cast<DPI_AWARENESS_CONTEXT>(-4));  // PER_MONITOR_AWARE_V2
    }

    GdiplusStartupInput gsi;
    GdiplusStartup(&g_gdiToken, &gsi, nullptr);

    g_fTitle = new Font(L"Microsoft YaHei UI", 20.f, FontStyleBold, UnitPixel);
    g_fBody = new Font(L"Microsoft YaHei UI", 14.f, FontStyleRegular, UnitPixel);
    g_fSmall = new Font(L"Microsoft YaHei UI", 11.f, FontStyleRegular, UnitPixel);
    g_fButton = new Font(L"Microsoft YaHei UI", 14.f, FontStyleBold, UnitPixel);
    g_fWord = new Font(L"Bahnschrift", 30.f, FontStyleRegular, UnitPixel);

    g_editFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_editBrush = CreateSolidBrush(RGB(20, 20, 23));
    g_exeDir = ExeDir();

    const std::wstring cfgPath = g_exeDir + L"\\launcher.ini";
    std::string cfgErr;
    if (!api::LoadConfig(&g_cfg, cfgPath, &cfgErr)) {
        MessageBoxW(nullptr,
                    L"缺少 launcher.ini（需要 server / secret 两项）。\n请联系管理员获取配置。",
                    L"Apotheosis", MB_ICONERROR);
        return 1;
    }
    g_credentialTarget = L"Apotheosis/launcher/" + Widen(g_cfg.server);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"ApotheosisLauncher";
    RegisterClassExW(&wc);

    const int x = (GetSystemMetrics(SM_CXSCREEN) - kWidth) / 2;
    const int y = (GetSystemMetrics(SM_CYSCREEN) - kHeight) / 2;
    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, L"ApotheosisLauncher", L"Apotheosis",
                             WS_POPUP | WS_MINIMIZEBOX, x, y, kWidth, kHeight, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;

    // 圆角 + 阴影
    MARGINS margins{1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(g_hwnd, &margins);
    DWM_WINDOW_CORNER_PREFERENCE pref = DWMWCP_ROUND;
    DwmSetWindowAttribute(g_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));

    ShowWindow(g_hwnd, SW_SHOW);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_editUser);
    saved_login::Entry saved;
    if (saved_login::Load(g_credentialTarget, &saved)) {
        SetWindowTextW(g_editUser, saved.username.c_str());
        SetWindowTextW(g_editPass, saved.password.c_str());
        SendMessageW(g_rememberBox, BM_SETCHECK, BST_CHECKED, 0);
        SendMessageW(g_autoBox, BM_SETCHECK, saved.automatic ? BST_CHECKED : BST_UNCHECKED, 0);
        if (saved.automatic && !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) { g_autoAttempt = true; PostMessageW(g_hwnd, WM_APP + 3, 0, 0); }
        SecureZeroMemory(saved.password.data(), saved.password.size()*sizeof(wchar_t));
    }

#ifdef UI_PREVIEW
    // 仅用于离屏预览截图（build.ps1 -Preview），发布构建不包含。
    {
        api::VersionItem a;
        a.version = "2.0.4"; a.channel = "stable"; a.notes = "首个下发版本"; a.selectable = true;
        api::VersionItem b;
        b.version = "2.0.3"; b.channel = "stable"; b.notes = "上一版"; b.selectable = true;
        api::VersionItem c;
        c.version = "2.0.2"; c.channel = "archive"; c.selectable = false; c.reason = "已下架";
        g_versions = {a, b, c};
        g_selRow = 0;
        g_page = Page::Versions;
        PositionEdits();
        StartSplash();
        InvalidateRect(g_hwnd, nullptr, TRUE);
    }
#endif

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_splash) DestroyWindow(g_splash);
    GdiplusShutdown(g_gdiToken);
    return 0;
}
