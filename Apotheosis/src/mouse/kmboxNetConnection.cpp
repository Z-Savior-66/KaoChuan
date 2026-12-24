#include <iostream>
#include <thread>
#include <chrono>

#include "kmbox_net/kmboxNet.h"
#include "kmboxNetConnection.h"

namespace {

constexpr int kCommandTimeoutStreakForReconnect = 3;
constexpr unsigned long long kUnackedMovesForReconnect = 20;
constexpr long long kNoRxMsForReconnect = 1500;
constexpr long long kNoMonitorMsForReconnect = 3000;
constexpr int kMaskTimeoutStreakForBackoff = 2;
constexpr int kMaskBackoffSeconds = 15;
constexpr unsigned short kPreferredMonitorPort = 10000;

int maskKeyOn(int hid) { return kmNet_mask_keyboard(static_cast<short>(hid)); }
int maskKeyOff(int hid) { return kmNet_unmask_keyboard(static_cast<short>(hid)); }
int maskAxisX(int enable) { return kmNet_mask_mouse_x(enable); }
int maskAxisY(int enable) { return kmNet_mask_mouse_y(enable); }

} // namespace

KmboxNetConnection::KmboxNetConnection(const std::string& ip, const std::string& port, const std::string& uuid)
    : is_open_(false), ip_(ip), port_(port), uuid_(uuid), monitor_(false)
{
    int ret = 0;
    {
        std::lock_guard<std::mutex> lock(io_mutex_);
        ret = kmNet_init((char*)ip.c_str(), (char*)port.c_str(), (char*)uuid.c_str());
    }
    const bool open = (ret == 0);
    is_open_.store(open, std::memory_order_release);
    link_healthy_.store(open, std::memory_order_release);
    if (!open)
    {
        switch (ret)
        {
        case err_net_invalid_config:
            last_error_ = u8"IP/端口无效，或 UUID 不是 8 位十六进制数"; break;
        case err_net_rx_timeout:
            last_error_ = u8"UDP 握手超时，检查盒子 IP、端口与网络连接"; break;
        case err_net_cmd:
        case err_net_pts:
            last_error_ = u8"盒子回包与当前 KMBoxNet 协议不匹配"; break;
        case err_net_tx:
            last_error_ = u8"UDP 发送失败"; break;
        default:
            last_error_ = u8"网络套接字创建或初始化失败"; break;
        }
        std::cerr << "[KmboxNet] Connection failed, ret=" << ret
                  << " wsa=" << kmNet_last_socket_error()
                  << " endpoint=" << ip_ << ":" << port_
                  << " reason=" << last_error_ << std::endl;
        return;
    }

    aiming_active = false;
    shooting_active = false;
    zooming_active = false;

    monitor_ = false;
    if (monitor_thread_.joinable())
        monitor_thread_.join();

    monitor_thread_ = std::thread(&KmboxNetConnection::monitorThread, this);
}

bool KmboxNetConnection::monitorActive() const
{
    return kmNet_monitor_active() != 0;
}

bool KmboxNetConnection::monitorHasReport() const
{
    return kmNet_monitor_has_report() != 0;
}

void KmboxNetConnection::noteCommandResultLocked(int ret)
{
    if (ret == 0) {
        consecutive_cmd_timeouts_ = 0;
        link_healthy_.store(true, std::memory_order_release);
    } else if (ret == err_net_rx_timeout || ret == err_net_tx) {
        if (++consecutive_cmd_timeouts_ >= kCommandTimeoutStreakForReconnect) {
            needs_reconnect_.store(true, std::memory_order_release);
            link_healthy_.store(false, std::memory_order_release);
        }
    }
}

int KmboxNetConnection::runMaskCommandLocked(bool desired, int (*fn)(int), int arg)
{
    const auto now = std::chrono::steady_clock::now();
    if (desired && now < mask_retry_after_) {
        return err_net_rx_timeout;
    }
    if (!desired && !had_mask_ack_ && mask_backed_off_.load(std::memory_order_acquire)) {
        return 0;
    }

    const int res = fn(arg);
    if (res == 0) {
        had_mask_ack_ = true;
        mask_timeout_streak_ = 0;
        mask_backed_off_.store(false, std::memory_order_release);
        link_healthy_.store(true, std::memory_order_release);
        return 0;
    }

    if (res == err_net_rx_timeout) {
        if (++mask_timeout_streak_ >= kMaskTimeoutStreakForBackoff) {
            mask_retry_after_ = now + std::chrono::seconds(kMaskBackoffSeconds);
            mask_backed_off_.store(true, std::memory_order_release);
        }
    } else if (res == err_net_tx) {
        needs_reconnect_.store(true, std::memory_order_release);
        link_healthy_.store(false, std::memory_order_release);
    }
    return res;
}

void KmboxNetConnection::monitorThread()
{
    try
    {
        unsigned short boundPort = 0;
        int ret = 0;
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            ret = kmNet_monitor_auto(kPreferredMonitorPort, &boundPort);
            if (ret == 0)
                monitor_port_.store(boundPort, std::memory_order_release);
        }
        if (ret != 0)
            std::cerr << "[KmboxNet] Physical input monitor failed, ret=" << ret
                      << " wsa=" << kmNet_last_socket_error()
                      << ". Check local UDP ports and firewall; box hotkeys are unavailable."
                      << std::endl;

        auto lastHealthCheck = std::chrono::steady_clock::now();
        auto lastReconnectAttempt = std::chrono::steady_clock::time_point{};
        auto lastMonitorAttempt = std::chrono::steady_clock::now();

        while (monitor_running_.load(std::memory_order_acquire))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (!monitor_running_.load(std::memory_order_acquire))
                break;

            const auto now = std::chrono::steady_clock::now();
            if (now - lastHealthCheck < std::chrono::milliseconds(250))
                continue;
            lastHealthCheck = now;

            if (kmNet_monitor_has_report() != 0)
                had_monitor_report_ = true;

            const long long rxAge = kmNet_last_rx_age_ms();
            const long long monAge = kmNet_monitor_age_ms();
            const bool monStale = had_monitor_report_ &&
                monAge > kNoMonitorMsForReconnect &&
                (rxAge < 0 || rxAge > kNoRxMsForReconnect);

            if (needs_reconnect_.load(std::memory_order_acquire) || monStale) {
                if (now - lastReconnectAttempt >= std::chrono::milliseconds(1500)) {
                    lastReconnectAttempt = now;
                    std::lock_guard<std::mutex> lock(io_mutex_);
                    const int reconn = kmNet_reconnect(250);
                    if (reconn == 0) {
                        const unsigned short pref = monitor_port_.load(std::memory_order_acquire);
                        unsigned short nextPort = 0;
                        const int monRet = kmNet_monitor_auto(pref ? pref : kPreferredMonitorPort, &nextPort);
                        if (monRet == 0)
                            monitor_port_.store(nextPort, std::memory_order_release);
                        had_monitor_report_ = false;
                        button_mask_ = 0;
                        consecutive_cmd_timeouts_ = 0;
                        needs_reconnect_.store(false, std::memory_order_release);
                        link_healthy_.store(true, std::memory_order_release);
                        lastMonitorAttempt = std::chrono::steady_clock::now();
                    } else {
                        link_healthy_.store(false, std::memory_order_release);
                    }
                }
            } else if (kmNet_monitor_active() == 0 &&
                       now - lastMonitorAttempt >= std::chrono::milliseconds(1500)) {
                lastMonitorAttempt = now;
                std::lock_guard<std::mutex> lock(io_mutex_);
                const unsigned short pref = monitor_port_.load(std::memory_order_acquire);
                unsigned short nextPort = 0;
                if (kmNet_monitor_auto(pref ? pref : kPreferredMonitorPort, &nextPort) == 0)
                    monitor_port_.store(nextPort, std::memory_order_release);
            }
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "[KmboxNet] Monitor thread crashed: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "[KmboxNet] Monitor thread crashed: unknown exception." << std::endl;
    }
}

KmboxNetConnection::~KmboxNetConnection()
{
    monitor_running_.store(false, std::memory_order_release);
    if (monitor_thread_.joinable())
        monitor_thread_.join();
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (isOpen()) {
        const bool skipMasks = !had_mask_ack_ && mask_backed_off_.load(std::memory_order_acquire);
        if (!skipMasks) {
            hotkeyKeys_.reset();
            automaticKeys_.reset();
            hotkeyButtons_.reset();
            if (!syncHotkeyMasksLocked()) syncHotkeyMasksLocked();
            if (ownedAxisMasks_[0] && kmNet_mask_mouse_x(0) != 0) kmNet_mask_mouse_x(0);
            if (ownedAxisMasks_[1] && kmNet_mask_mouse_y(0) != 0) kmNet_mask_mouse_y(0);
        }
        kmNet_monitor(0);
    }
    kmNet_close();
}

bool KmboxNetConnection::maskPhysicalAxis(int axis, bool enabled)
{
    if (axis < 0 || axis > 1 || !isOpen()) return false;
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!enabled && !ownedAxisMasks_[axis]) return true;
    const bool alreadyBackedOff = mask_backed_off_.load(std::memory_order_acquire) &&
        std::chrono::steady_clock::now() < mask_retry_after_;
    if (enabled && alreadyBackedOff)
        return false;
    if (enabled) ownedAxisMasks_.set(axis);
    const int ret = runMaskCommandLocked(enabled, axis == 0 ? maskAxisX : maskAxisY, enabled ? 1 : 0);
    const bool ok = (ret == 0);
    if (ok && !enabled) {
        ownedAxisMasks_.reset(axis);
    } else if (!ok && enabled && !had_mask_ack_ &&
               mask_backed_off_.load(std::memory_order_acquire)) {
        const long long rxAge = kmNet_last_rx_age_ms();
        if (rxAge >= 0 && rxAge < 2000)
            ownedAxisMasks_.reset(axis);
    }
    return ok;
}

void KmboxNetConnection::move(int x, int y)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    const int ret = kmNet_mouse_move_fast(static_cast<short>(x), static_cast<short>(y));
    if (ret != 0) {
        needs_reconnect_.store(true, std::memory_order_release);
        link_healthy_.store(false, std::memory_order_release);
        const auto now = std::chrono::steady_clock::now();
        if (now - last_move_err_log_ >= std::chrono::seconds(2)) {
            last_move_err_log_ = now;
            std::cerr << "[KmboxNet] Move failed, ret=" << ret << " dx=" << x << " dy=" << y << std::endl;
        }
        return;
    }
    const long long rxAge = kmNet_last_rx_age_ms();
    const unsigned long long unacked = kmNet_tx_without_rx_count();
    if (unacked >= kUnackedMovesForReconnect && (rxAge < 0 || rxAge > kNoRxMsForReconnect)) {
        needs_reconnect_.store(true, std::memory_order_release);
        link_healthy_.store(false, std::memory_order_release);
    } else if (rxAge >= 0 && rxAge < kNoRxMsForReconnect) {
        link_healthy_.store(true, std::memory_order_release);
    }
}

void KmboxNetConnection::moveAuto(int x, int y, int ms)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    noteCommandResultLocked(kmNet_mouse_move_auto(x, y, ms));
}

void KmboxNetConnection::moveBezier(int x, int y, int ms, int x1, int y1, int x2, int y2)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    noteCommandResultLocked(kmNet_mouse_move_beizer(x, y, ms, x1, y1, x2, y2));
}

void KmboxNetConnection::leftDown()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ |= 0x01;
    noteCommandResultLocked(kmNet_mouse_left(1));
}

void KmboxNetConnection::leftUp()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ &= ~0x01;
    noteCommandResultLocked(kmNet_mouse_left(0));
}

void KmboxNetConnection::rightDown()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ |= 0x02;
    noteCommandResultLocked(kmNet_mouse_right(1));
}

void KmboxNetConnection::rightUp()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ &= ~0x02;
    noteCommandResultLocked(kmNet_mouse_right(0));
}

void KmboxNetConnection::middleDown()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ |= 0x04;
    noteCommandResultLocked(kmNet_mouse_middle(1));
}

void KmboxNetConnection::middleUp()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ &= ~0x04;
    noteCommandResultLocked(kmNet_mouse_middle(0));
}

void KmboxNetConnection::side1Down()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ |= 0x08;
    noteCommandResultLocked(kmNet_mouse_all(button_mask_, 0, 0, 0));
}

void KmboxNetConnection::side1Up()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ &= ~0x08;
    noteCommandResultLocked(kmNet_mouse_all(button_mask_, 0, 0, 0));
}

void KmboxNetConnection::side2Down()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ |= 0x10;
    noteCommandResultLocked(kmNet_mouse_all(button_mask_, 0, 0, 0));
}

void KmboxNetConnection::side2Up()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ &= ~0x10;
    noteCommandResultLocked(kmNet_mouse_all(button_mask_, 0, 0, 0));
}

void KmboxNetConnection::wheel(int wheel)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    noteCommandResultLocked(kmNet_mouse_wheel(wheel));
}

void KmboxNetConnection::mouseAll(int button, int x, int y, int wheel)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    button_mask_ = button & 0x1F;
    noteCommandResultLocked(kmNet_mouse_all(button, x, y, wheel));
}

bool KmboxNetConnection::keyDown(int hidUsage)
{
    if (!isOpen()) return false;
    std::lock_guard<std::mutex> lock(io_mutex_);
    const int ret = kmNet_keydown(hidUsage);
    noteCommandResultLocked(ret);
    return ret == 0;
}

bool KmboxNetConnection::keyUp(int hidUsage)
{
    if (!isOpen()) return false;
    std::lock_guard<std::mutex> lock(io_mutex_);
    const int ret = kmNet_keyup(hidUsage);
    noteCommandResultLocked(ret);
    return ret == 0;
}

void KmboxNetConnection::monitor(short port)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    const int ret = kmNet_monitor(port);
    if (ret == 0)
        monitor_port_.store(static_cast<unsigned short>(port), std::memory_order_release);
}

int KmboxNetConnection::monitorMouseLeft()
{
    if (!isOpen()) return -1;
    return kmNet_monitor_mouse_left();
}

int KmboxNetConnection::monitorMouseRight()
{
    if (!isOpen()) return -1;
    return kmNet_monitor_mouse_right();
}

int KmboxNetConnection::monitorMouseMiddle()
{
    if (!isOpen()) return -1;
    return kmNet_monitor_mouse_middle();
}

int KmboxNetConnection::monitorMouseSide1()
{
    if (!isOpen()) return -1;
    return kmNet_monitor_mouse_side1();
}

int KmboxNetConnection::monitorMouseSide2()
{
    if (!isOpen()) return -1;
    return kmNet_monitor_mouse_side2();
}

int KmboxNetConnection::monitorKeyboard(short vkey)
{
    if (!isOpen()) return -1;
    return kmNet_monitor_keyboard(vkey);
}

void KmboxNetConnection::maskMouseLeft(bool enable)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    runMaskCommandLocked(enable, kmNet_mask_mouse_left, enable ? 1 : 0);
}
void KmboxNetConnection::maskMouseRight(bool enable)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    runMaskCommandLocked(enable, kmNet_mask_mouse_right, enable ? 1 : 0);
}
void KmboxNetConnection::maskMouseMiddle(bool enable)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    runMaskCommandLocked(enable, kmNet_mask_mouse_middle, enable ? 1 : 0);
}
void KmboxNetConnection::maskMouseSide1(bool enable)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    runMaskCommandLocked(enable, kmNet_mask_mouse_side1, enable ? 1 : 0);
}
void KmboxNetConnection::maskMouseSide2(bool enable)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    runMaskCommandLocked(enable, kmNet_mask_mouse_side2, enable ? 1 : 0);
}
void KmboxNetConnection::maskMouseX(bool enable)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    runMaskCommandLocked(enable, kmNet_mask_mouse_x, enable ? 1 : 0);
}
void KmboxNetConnection::maskMouseY(bool enable)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    runMaskCommandLocked(enable, kmNet_mask_mouse_y, enable ? 1 : 0);
}
void KmboxNetConnection::maskMouseWheel(bool enable)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    runMaskCommandLocked(enable, kmNet_mask_mouse_wheel, enable ? 1 : 0);
}
bool KmboxNetConnection::maskKeyboard(short vkey)
{
    if (!isOpen() || vkey <= 0 || vkey >= 256) return false;
    std::lock_guard<std::mutex> lock(io_mutex_);
    automaticKeys_.set(vkey);
    return syncKeyMaskLocked(vkey);
}
bool KmboxNetConnection::unmaskKeyboard(short vkey)
{
    if (!isOpen() || vkey <= 0 || vkey >= 256) return false;
    std::lock_guard<std::mutex> lock(io_mutex_);
    automaticKeys_.reset(vkey);
    return syncKeyMaskLocked(vkey);
}
void KmboxNetConnection::unmaskAll()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    hotkeyKeys_.reset(); automaticKeys_.reset(); hotkeyButtons_.reset();
    if (!had_mask_ack_ && mask_backed_off_.load(std::memory_order_acquire)) {
        appliedKeys_.reset(); uncertainKeys_.reset();
        appliedButtons_.reset(); uncertainButtons_.reset();
        return;
    }
    if (kmNet_unmask_all() == 0) {
        had_mask_ack_ = true;
        mask_timeout_streak_ = 0;
        mask_backed_off_.store(false, std::memory_order_release);
        appliedKeys_.reset(); uncertainKeys_.reset();
        appliedButtons_.reset(); uncertainButtons_.reset();
    } else {
        uncertainKeys_ |= appliedKeys_; uncertainButtons_ |= appliedButtons_;
    }
}

bool KmboxNetConnection::syncKeyMaskLocked(int hid)
{
    const bool desired = hotkeyKeys_[hid] || automaticKeys_[hid];
    if (appliedKeys_[hid] == desired && !uncertainKeys_[hid]) return true;
    const bool alreadyBackedOff = mask_backed_off_.load(std::memory_order_acquire) &&
        std::chrono::steady_clock::now() < mask_retry_after_;
    if (desired && alreadyBackedOff)
        return false;
    uncertainKeys_.set(hid);
    const int result = runMaskCommandLocked(desired, desired ? maskKeyOn : maskKeyOff, hid);
    if (result != 0) {
        if (desired && !had_mask_ack_ && mask_backed_off_.load(std::memory_order_acquire)) {
            const long long rxAge = kmNet_last_rx_age_ms();
            if (rxAge >= 0 && rxAge < 2000)
                uncertainKeys_.reset(hid);
        }
        return false;
    }
    appliedKeys_[hid] = desired;
    uncertainKeys_.reset(hid);
    return true;
}

bool KmboxNetConnection::syncHotkeyMasksLocked()
{
    bool ok = true;
    for (int hid = 1; hid < 256; ++hid) ok = syncKeyMaskLocked(hid) && ok;
    static int (*const kButtonMaskFns[6])(int) = {
        nullptr,
        kmNet_mask_mouse_left,
        kmNet_mask_mouse_right,
        kmNet_mask_mouse_middle,
        kmNet_mask_mouse_side1,
        kmNet_mask_mouse_side2,
    };
    for (int button = 1; button <= 5; ++button) {
        const bool desired = hotkeyButtons_[button];
        if (appliedButtons_[button] == desired && !uncertainButtons_[button]) continue;
        const bool alreadyBackedOff = mask_backed_off_.load(std::memory_order_acquire) &&
            std::chrono::steady_clock::now() < mask_retry_after_;
        if (desired && alreadyBackedOff) {
            ok = false;
            continue;
        }
        uncertainButtons_.set(button);
        const int result = runMaskCommandLocked(desired, kButtonMaskFns[button], desired ? 1 : 0);
        if (result == 0) {
            appliedButtons_[button] = desired;
            uncertainButtons_.reset(button);
        } else {
            if (desired && !had_mask_ack_ && mask_backed_off_.load(std::memory_order_acquire)) {
                const long long rxAge = kmNet_last_rx_age_ms();
                if (rxAge >= 0 && rxAge < 2000)
                    uncertainButtons_.reset(button);
            }
            ok = false;
        }
    }
    return ok;
}

bool KmboxNetConnection::setHotkeyMasks(const std::bitset<256>& keys, const std::bitset<6>& buttons,
                                      bool force, bool* pendingRelease)
{
    if (!isOpen()) return false;
    std::lock_guard<std::mutex> lock(io_mutex_);
    bool pending = false;
    for (int hid = 1; hid < 256; ++hid) {
        if (!force && hotkeyKeys_[hid] != keys[hid] && kmNet_monitor_keyboard(static_cast<short>(hid)) > 0)
            pending = true;
        else hotkeyKeys_[hid] = keys[hid];
    }
    const int mouseState[] = {0, kmNet_monitor_mouse_left(), kmNet_monitor_mouse_right(),
        kmNet_monitor_mouse_middle(), kmNet_monitor_mouse_side1(), kmNet_monitor_mouse_side2()};
    for (int button = 1; button <= 5; ++button) {
        if (!force && hotkeyButtons_[button] != buttons[button] && mouseState[button] > 0)
            pending = true;
        else hotkeyButtons_[button] = buttons[button];
    }
    if (pendingRelease) *pendingRelease = pending;
    return syncHotkeyMasksLocked() && !pending;
}

void KmboxNetConnection::reboot()
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    kmNet_reboot();
    is_open_.store(false, std::memory_order_release);
    link_healthy_.store(false, std::memory_order_release);
}

void KmboxNetConnection::setConfig(const std::string& ip, unsigned short port)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    kmNet_setconfig((char*)ip.c_str(), port);
}

void KmboxNetConnection::debug(short port, char enable)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    kmNet_debug(port, enable);
}

void KmboxNetConnection::lcdColor(unsigned short rgb565)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    kmNet_lcd_color(rgb565);
}
void KmboxNetConnection::lcdPictureBottom(unsigned char* buff_128_80)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    kmNet_lcd_picture_bottom(buff_128_80);
}
void KmboxNetConnection::lcdPicture(unsigned char* buff_128_160)
{
    if (!isOpen()) return;
    std::lock_guard<std::mutex> lock(io_mutex_);
    kmNet_lcd_picture(buff_128_160);
}
