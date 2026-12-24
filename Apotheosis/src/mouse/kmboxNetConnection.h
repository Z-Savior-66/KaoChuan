#pragma once
#include <string>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <bitset>

#include "kmbox_net/kmboxNet.h"

class KmboxNetConnection
{
public:
    KmboxNetConnection(const std::string& ip, const std::string& port, const std::string& uuid);
    ~KmboxNetConnection();

    void monitorThread();
    bool isOpen() const { return is_open_.load(std::memory_order_acquire); }
    const std::string& lastError() const { return last_error_; }
    bool linkHealthy() const { return link_healthy_.load(std::memory_order_acquire); }
    bool monitorActive() const;
    bool monitorHasReport() const;
    unsigned short monitorPort() const { return monitor_port_.load(std::memory_order_acquire); }
    bool maskSupported() const { return !mask_backed_off_.load(std::memory_order_acquire); }

    void move(int x, int y);
    void moveAuto(int x, int y, int ms);
    void moveBezier(int x, int y, int ms, int x1, int y1, int x2, int y2);
    void leftDown();
    void leftUp();
    void rightDown();
    void rightUp();
    void middleDown();
    void middleUp();
    void side1Down();
    void side1Up();
    void side2Down();
    void side2Up();
    void wheel(int wheel);
    void mouseAll(int button, int x, int y, int wheel);

    bool keyDown(int hidUsage);
    bool keyUp(int hidUsage);

    void monitor(short port);
    int monitorMouseLeft();
    int monitorMouseRight();
    int monitorMouseMiddle();
    int monitorMouseSide1();
    int monitorMouseSide2();
    int monitorKeyboard(short vkey);

    void maskMouseLeft(bool enable);
    void maskMouseRight(bool enable);
    void maskMouseMiddle(bool enable);
    void maskMouseSide1(bool enable);
    void maskMouseSide2(bool enable);
    bool maskPhysicalAxis(int axis, bool enabled);
    void maskMouseX(bool enable);
    void maskMouseY(bool enable);
    void maskMouseWheel(bool enable);
    bool maskKeyboard(short vkey);
    bool unmaskKeyboard(short vkey);
    void unmaskAll();
    // Hotkey and automatic-stop owners are combined before touching the device.
    bool setHotkeyMasks(const std::bitset<256>& keys, const std::bitset<6>& buttons,
                       bool force = false, bool* pendingRelease = nullptr);

    void reboot();
    void setConfig(const std::string& ip, unsigned short port);
    void debug(short port, char enable);

    void lcdColor(unsigned short rgb565);
    void lcdPictureBottom(unsigned char* buff_128_80);
    void lcdPicture(unsigned char* buff_128_160);

    std::atomic<bool> aiming_active;
    std::atomic<bool> shooting_active;
    std::atomic<bool> zooming_active;

private:
    bool syncKeyMaskLocked(int hid);
    bool syncHotkeyMasksLocked();
    void noteCommandResultLocked(int ret);
    int runMaskCommandLocked(bool desired, int (*fn)(int), int arg);
    std::bitset<256> hotkeyKeys_, automaticKeys_, appliedKeys_, uncertainKeys_;
    std::bitset<6> hotkeyButtons_, appliedButtons_, uncertainButtons_;
    std::bitset<2> ownedAxisMasks_;
    std::mutex io_mutex_;
    std::atomic<bool> is_open_{false};
    std::atomic<bool> link_healthy_{false};
    std::atomic<bool> needs_reconnect_{false};
    std::atomic<unsigned short> monitor_port_{0};
    std::atomic<bool> mask_backed_off_{false};
    bool had_mask_ack_ = false;
    bool had_monitor_report_ = false;
    int consecutive_cmd_timeouts_ = 0;
    int mask_timeout_streak_ = 0;
    std::chrono::steady_clock::time_point mask_retry_after_{};
    std::chrono::steady_clock::time_point last_move_err_log_{};
    bool monitor_;
    std::thread monitor_thread_;
    std::atomic<bool> monitor_running_{ true };
    std::string ip_, port_, uuid_;
    std::string last_error_;

    int button_mask_ = 0;
};
