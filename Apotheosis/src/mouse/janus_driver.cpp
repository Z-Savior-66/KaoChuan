/**
 * @file    janus_driver.cpp
 * @brief   Janus 后端驱动实现
 *
 * 映射规则（IDriver → 固件命令）见 firmware-002/docs/01 第 2 节的对齐表。
 * 所有**移动**命令都是 ACK-free 直发；只有配置/停火这类低频动作才要应答 ——
 * 这条界线直接决定瞄准路径上有没有网络往返。
 */

#include "janus_driver.h"
#include "janus/janus_proto.h"
#include "janus/janus_serial.h"

#include <iostream>

namespace mouse_driver
{

namespace
{
    /** IDriver 的按键编号（1..5）→ 固件的按键位 */
    uint8_t bitForButton(int b)
    {
        switch (b)
        {
        case 1:  return janus::kBtnLeft;
        case 2:  return janus::kBtnRight;
        case 3:  return janus::kBtnMiddle;
        case 4:  return janus::kBtnSide1;
        case 5:  return janus::kBtnSide2;
        default: return 0u;
        }
    }
}

/* ============================ 构造 / 析构 ============================ */

JanusDriver::JanusDriver(std::unique_ptr<janus::JanusConnection> conn, bool udp)
    : conn_(std::move(conn)), udp_(udp)
{
    if (!conn_ || !conn_->isOpen())
    {
        error_ = conn_ ? conn_->lastError() : std::string("连接对象为空");
        return;
    }

    // Factories verify the final endpoint before constructing a driver.
    // Only then subscribe to physical input updates.
    if (!conn_->setAsyncSubscription(true))
    {
        error_ = "按键推送订阅失败（板子无应答）—— 热键将不可用";
    }
}

JanusDriver::~JanusDriver()
{
    if (conn_ && conn_->isOpen())
    {
        /* ★ 先解除本会话下发过的屏蔽，再停火。
         *
         *   固件的 panic **不动真实输入**（见 proto.h: kCmdPanic 只清注入 +
         *   释放注入的键/按键），所以"解除屏蔽"必须显式发 —— 否则软件退出后，
         *   被屏蔽的鼠标轴 / 按键会**永远按不出来**（屏蔽是设备侧的持久状态）。
         *   与 PNA / Ferrum / MAKCU 的析构同一个模式。
         *
         *   全部是 fire-and-forget：析构路径上**绝不**等待应答（退出会卡住）。 */
        for (int b = 1; b <= 5; ++b)
        {
            if (ownedButtonMasks_[b]) { (void)maskPhysicalButton(b, false); }
        }
        for (int a = 0; a < 2; ++a)
        {
            if (ownedAxisMasks_[a]) { (void)maskPhysicalAxis(a, false); }
        }
        for (int k = 1; k < 256; ++k)
        {
            if (ownedKeyMasks_[k]) { (void)maskPhysicalKey(k, false); }
        }

        /* 停火：避免板子带着"注入中的按键"继续往被控机发。 */
        (void)conn_->sendFrame(janus::cmd::panic());
        (void)conn_->sendFrame(janus::cmd::maskKbdTime(0));     /* 解除键盘屏蔽 */
    }
}

std::unique_ptr<JanusDriver> JanusDriver::openUdp(const std::string& ip, unsigned port)
{
    std::string err;
    auto conn = janus::JanusConnection::openUdp(ip, static_cast<uint16_t>(port), err);
    return openVerified(std::move(conn), true, err);
}

std::unique_ptr<JanusDriver> JanusDriver::openSerial(const std::string& port, unsigned baud)
{
    std::string err;
    janus::SerialConnectOptions options;
    options.keepVerifiedFallback=true;
    auto serial = janus::openSerialAuto(port, baud, err, options);
    const bool fellBack=static_cast<bool>(serial.fallback);
    if(fellBack) serial.connection=std::move(serial.fallback);
    auto driver = openVerified(std::move(serial.connection), false, fellBack ? std::string{} : err);
    if (driver->isOpen()) {
        driver->serialBaud_ = fellBack ? serial.recoveredBaud : baud;
        driver->detectedSerialBaud_ = serial.detectedBaud;
        if(fellBack) driver->serialFallbackMessage_=std::move(err);
    }
    return driver;
}

std::unique_ptr<JanusDriver> JanusDriver::openVerified(
    std::unique_ptr<janus::JanusConnection> conn, bool udp, const std::string& error)
{
    std::string failure=error;
    janus::VersionInfo version;
    if(conn && conn->isOpen() && !conn->queryVersion(version,500))
        failure=udp ? "Janus 未连接：网络地址没有有效回复，请核对盒子 IP、UDP 端口和两端网络。"
                    : "Janus 未连接：串口没有有效回复，请核对控制串口、波特率和盒子供电。";
    if(!conn || !conn->isOpen() || !failure.empty()) {
        conn.reset();
        auto driver=std::unique_ptr<JanusDriver>(new JanusDriver(nullptr,udp));
        driver->error_=failure.empty() ? "Janus 控制通道打开失败。" : failure;
        return driver;
    }
    auto driver=std::unique_ptr<JanusDriver>(new JanusDriver(std::move(conn),udp));
    if(!driver->error_.empty())driver->conn_.reset(); // Required push subscription failed.
    else {
        janus::ApiInfo api;
        if(driver->queryApiVersion(api,150))driver->firmwareApi_=api.api;
        driver->refreshUsbOutputState(150);
    }
    return driver;
}

void JanusDriver::refreshUsbOutputState(int timeoutMs)
{
    janus::Stats stats;
    usbOutputState_.store(conn_ && conn_->queryStats(stats,timeoutMs) ? (stats.usbEnum ? 1 : 0) : -1);
}

void JanusDriver::invalidateInput()
{
    usbOutputState_.store(-1);
    if(conn_)conn_->invalidateInput();
}

bool JanusDriver::isOpen() const
{
    return !endpointStale() && conn_ && conn_->isOpen();
}

std::string JanusDriver::lastError() const
{
    return error_;
}

/* ============================ 位移 ============================ */

bool JanusDriver::sendMove(int dx, int dy, bool raw)
{
    if (!isOpen()) { return false; }
    /* 钳到 int16：固件协议就是这么定义的，超出范围会在那边被截断，
     * 与其让它悄悄回绕，不如在这里显式钳住。 */
    const auto cx = static_cast<int16_t>(dx > 32767 ? 32767 : (dx < -32767 ? -32767 : dx));
    const auto cy = static_cast<int16_t>(dy > 32767 ? 32767 : (dy < -32767 ? -32767 : dy));
    const uint8_t payload[] = {static_cast<uint8_t>(cx), static_cast<uint8_t>(static_cast<uint16_t>(cx) >> 8),
                               static_cast<uint8_t>(cy), static_cast<uint8_t>(static_cast<uint16_t>(cy) >> 8)};
    return conn_->sendCommand(raw ? janus::kCmdMoveRaw : janus::kCmdMove, payload);
}

bool JanusDriver::move(int dx, int dy)
{
    /* 瞄准路径：ACK-free、不等待、不排队。
     * 固件侧按自己的上报节拍（可到 8K）把位移发出去。 */
    return sendMove(dx, dy, /* raw = */ false);
}

void JanusDriver::cancelMove()
{
    if (!isOpen()) { return; }
    (void)conn_->sendCommand(janus::kCmdCancelMove, {});
}

/* ============================ 鼠标按键 ============================ */

bool JanusDriver::setButtonBit(int bit, bool down)
{
    if (!isOpen() || bit == 0u) { return false; }
    std::lock_guard<std::mutex> lock(buttonMutex_);
    const auto epoch=conn_->injectionEpoch();
    if(epoch!=injectionEpoch_){injMask_=conn_->injButtonMask();injectionEpoch_=epoch;}
    /* 固件用的是**绝对态掩码**，所以我们得自己维护当前掩码。
     * 这样做的好处：不会因为丢一帧导致按键状态和板子不一致 —— 每条命令
     * 都携带完整状态，下一条自然纠正上一条。 */
    if (down) { injMask_ = static_cast<uint8_t>(injMask_ | bit); }
    else      { injMask_ = static_cast<uint8_t>(injMask_ & ~bit); }
    return conn_->sendCommand(janus::kCmdButtonAbs, std::span<const uint8_t>(&injMask_, 1));
}

bool JanusDriver::button(int b, bool down) { return setButtonBit(bitForButton(b), down); }

bool JanusDriver::leftDown()   { return setButtonBit(janus::kBtnLeft,   true);  }
bool JanusDriver::leftUp()     { return setButtonBit(janus::kBtnLeft,   false); }
bool JanusDriver::rightDown()  { return setButtonBit(janus::kBtnRight,  true);  }
bool JanusDriver::rightUp()    { return setButtonBit(janus::kBtnRight,  false); }
bool JanusDriver::middleDown() { return setButtonBit(janus::kBtnMiddle, true);  }
bool JanusDriver::middleUp()   { return setButtonBit(janus::kBtnMiddle, false); }

bool JanusDriver::wheel(int delta)
{
    if (!isOpen() || delta == 0) { return false; }
    const auto d = static_cast<int8_t>(delta > 127 ? 127 : (delta < -127 ? -127 : delta));
    const uint8_t payload = static_cast<uint8_t>(d);
    return conn_->sendCommand(janus::kCmdWheel, std::span<const uint8_t>(&payload, 1));
}

/* ============================ 键盘 ============================ */

bool JanusDriver::tapKey(int hidKey, int holdMs, int mod)
{
    if (!isOpen()) { return false; }
    if (hidKey <= 0 || hidKey > 255) { return false; }
    const auto hold = static_cast<uint16_t>(holdMs <= 0 ? 1 : (holdMs > 2000 ? 2000 : holdMs));
    /* 固件内定时弹起 —— 上位机崩了也不会把键卡住 */
    const uint8_t payload[]={static_cast<uint8_t>(mod),static_cast<uint8_t>(hidKey),
                             static_cast<uint8_t>(hold),static_cast<uint8_t>(hold>>8)};
    return conn_->sendCommand(janus::kCmdKeyTap,payload);
}

bool JanusDriver::keyDown(int hidKey)
{
    if (!isOpen() || hidKey <= 0 || hidKey > 255) { return false; }
    const uint8_t payload[]={static_cast<uint8_t>(hidKey),1};
    return conn_->sendCommand(janus::kCmdKeySingle,payload);
}

bool JanusDriver::keyUp(int hidKey)
{
    if (!isOpen() || hidKey <= 0 || hidKey > 255) { return false; }
    const uint8_t payload[]={static_cast<uint8_t>(hidKey),0};
    return conn_->sendCommand(janus::kCmdKeySingle,payload);
}

/* ============================ 屏蔽真实输入 ============================ */

bool JanusDriver::maskRealKeyboard(int durationMs)
{
    if (!isOpen()) { return false; }
    /* durationMs <= 0 → 立即解除。
     * ★ 屏蔽的**到期由固件侧定时器负责**，不依赖我们再发一条解除命令 ——
     *   这正是 keyboardMaskExpires() 返回 true 的原因。 */
    const auto ms = static_cast<uint16_t>(durationMs <= 0 ? 0
                                   : (durationMs > 60000 ? 60000 : durationMs));
    return conn_->sendFrame(janus::cmd::maskKbdTime(ms));
}

bool JanusDriver::maskPhysicalButton(int b, bool enabled)
{
    if (!isOpen()) { return false; }
    const int idx = (b >= 1 && b <= 5) ? b : 0;
    if (idx == 0) { return false; }
    if (enabled) { ownedButtonMasks_[idx] = true; }
    const bool ok = conn_->sendFrame(janus::cmd::maskButton(idx, enabled));
    if (ok && !enabled) { ownedButtonMasks_[idx] = false; }
    return ok;
}

bool JanusDriver::maskPhysicalKey(int hidKey, bool enabled)
{
    if (!isOpen() || hidKey <= 0 || hidKey > 255) { return false; }
    if (enabled) { ownedKeyMasks_[hidKey] = true; }
    const bool ok = conn_->sendFrame(janus::cmd::maskKey(static_cast<uint8_t>(hidKey), enabled));
    if (ok && !enabled) { ownedKeyMasks_[hidKey] = false; }
    return ok;
}

bool JanusDriver::maskPhysicalAxis(int axis, bool enabled)
{
    if (!isOpen()) { return false; }
    if (axis != 0 && axis != 1) { return false; }
    /* 固件保证：屏蔽只作用于**真实**输入，程序注入的位移照发；
     * 而且屏蔽状态变化时会清掉该轴待发的积压，避免解除瞬间跳一大步。 */
    if (enabled) { ownedAxisMasks_[axis] = true; }
    const bool ok = conn_->sendFrame(janus::cmd::maskAxis(axis, enabled));
    if (ok && !enabled) { ownedAxisMasks_[axis] = false; }
    return ok;
}

/* ============================ 真实输入回读（零 I/O） ============================ */

int JanusDriver::physicalButtonPressed(int button) const
{
    if (!conn_) { return -1; }
    const uint8_t bit  = bitForButton(button);
    if (bit == 0u) { return -1; }
    /* ★ 只读本地缓存 —— 收线程把板子推上来的 ASYNC_BUTTON 写进去。
     *   绝不能在这里发网络请求：这个函数被 1ms 热键线程反复调用。
     *
     * ★ 缓存**不可信**时返回 -1（未知），不能返回 0。
     *   一次推送都还没收到（订阅刚下发 / 板子没在推）时，缓存里的 0 只代表
     *   "不知道"，而 -1 会让调用方回退到本机键盘判据；报 0 则是**断言"没按下"**,
     *   热键阻塞那条链会据此认为"原触发键已松开，可以直接下发屏蔽了"。 */
    if (!conn_->pushValid()) { return -1; }
    const uint8_t mask = conn_->realButtonMask();
    return (mask & bit) ? 1 : 0;
}

int JanusDriver::physicalKeyPressed(int hidKey) const
{
    if (!conn_ || hidKey <= 0 || hidKey > 255) { return -1; }
    if (!conn_->pushValid()) { return -1; }     /* 一次有效推送都没收到 → 未知 */

    /* ★ 修饰键（HID usage 224..231）不在 key[6] 里，固件把它们放在
     *   ASYNC_KEY 的 payload[0]（mod）的 bit0..7 上 —— 与 PNA 的
     *   kModifierBase + 位偏移是同一种处理。不处理的话，
     *   Shift / Ctrl / Alt 这类热键在 JANUS 下**永远读不到按下**。 */
    constexpr int kModifierBase  = 224;
    constexpr int kModifierCount = 8;
    if (hidKey >= kModifierBase && hidKey < kModifierBase + kModifierCount)
    {
        return (conn_->realKbdMod() >> (hidKey - kModifierBase)) & 1;
    }

    uint8_t keys[6] = { 0 };
    conn_->realKbdKeys(keys);
    for (uint8_t k : keys)
    {
        if (k == static_cast<uint8_t>(hidKey)) { return 1; }
    }
    return 0;
}

/* ============================ 配置 / 维护 ============================ */

bool JanusDriver::setKbdHold(unsigned ms)
{
    if (!isOpen()) { return false; }
    return sendSettingWithAck(janus::cmd::setKbdHold(
        static_cast<uint16_t>(ms > 60000u ? 60000u : ms)));
}

bool JanusDriver::sendSettingWithAck(const std::vector<uint8_t>& frame, unsigned timeoutMs)
{
    if (!conn_ || frame.empty()) { return false; }

    /* 帧已经组好：A5 5C | LEN | SEQ | CMD | payload… | CRC16（共 7 + LEN 字节）。
     * ★★ 这里必须把**原载荷**取出来交给 request() 重新组帧 ——
     *   不能直接传空载荷去"重发这条命令"：那样板子收到的是一条
     *   **没有参数的设置命令**，会被当作长度不合法而忽略（而回执照样是 ACK），
     *   于是"以为设置生效了"这件事照旧发生（这正是本函数要消灭的问题）。
     *   （这个错误在回归 [14] 里当场暴露：载荷核对全是 0xFF。） */
    if (frame.size() < 7u) { return false; }

    const uint8_t cmd  = frame[4];
    const uint8_t plen = frame[2];
    if (frame.size() != static_cast<size_t>(7u + plen)) { return false; }   /* 长度自洽自检 */

    const std::vector<uint8_t> payload(frame.begin() + 5, frame.begin() + 5 + plen);

    janus::Frame reply;
    return conn_->request(cmd, true, payload, janus::kRespAck, reply, timeoutMs) &&
           reply.cmd == janus::kRespAck && reply.payload.size() == 1u;
}

bool JanusDriver::setPassMode(unsigned mode)
{
    return conn_ && sendSettingWithAck(janus::cmd::setPassMode(static_cast<uint8_t>(mode & 3u)));
}

bool JanusDriver::queryNetwork(janus::NetworkConfig& config,unsigned timeoutMs)
{
    if(!conn_)return false;
    janus::Frame reply;
    return conn_->request(janus::kCmdGetNetwork,true,{},janus::kRespNetwork,reply,timeoutMs) &&
           janus::parseNetworkConfig(reply,config);
}

JanusDriver::NetworkWrite JanusDriver::setNetwork(const janus::NetworkConfig& config)
{
    if(!conn_ || !janus::validNetworkConfig(config))return NetworkWrite::Rejected;
    const auto frame=janus::cmd::setNet(config.ip.data(),config.gateway.data(),config.mask.data(),config.port);
    const std::vector<uint8_t> payload(frame.begin()+5,frame.end()-2);
    janus::Frame reply;
    if(!conn_->request(janus::kCmdSetNet,true,payload,janus::kRespAck,reply,500))return NetworkWrite::Unconfirmed;
    return reply.cmd==janus::kRespAck ? NetworkWrite::Acknowledged : NetworkWrite::Rejected;
}
bool JanusDriver::setRate(unsigned rate)
{
    return conn_ && sendSettingWithAck(janus::cmd::setRate(static_cast<uint8_t>(rate & 3u)));
}
/* ============================ 诊断查询 ============================ */

bool JanusDriver::queryApiVersion(janus::ApiInfo& out, unsigned timeoutMs)
{
    if (!conn_) { return false; }
    janus::Frame reply;
    if (!conn_->request(janus::kCmdGetApiVersion, true, {}, janus::kRespApiVersion, reply, timeoutMs))
    {
        return false;
    }
    return janus::parseApiVersion(reply, out);
}

bool JanusDriver::queryButtonSources(janus::InputSource out[5], unsigned timeoutMs)
{
    if (!conn_) { return false; }
    janus::Frame reply;
    if (!conn_->request(janus::kCmdGetButtonSrc, true, {}, janus::kRespButtonSrc, reply, timeoutMs))
    {
        return false;
    }
    return janus::parseButtonSrc(reply, out);
}

bool JanusDriver::queryKeySource(unsigned hidKey, janus::InputSource& out, unsigned timeoutMs)
{
    if (!conn_) { return false; }
    janus::Frame reply;
    if (!conn_->request(janus::kCmdQueryKey, true,
                        { static_cast<uint8_t>(hidKey & 0xFFu) },
                        janus::kRespKeyState, reply, timeoutMs))
    {
        return false;
    }
    return janus::parseKeyState(reply, out);
}

bool JanusDriver::queryRejects(janus::RejectRecord out[8], unsigned char& count, unsigned timeoutMs)
{
    if (!conn_) { return false; }
    janus::Frame reply;
    if (!conn_->request(janus::kCmdGetRejects, true, {}, janus::kRespRejects, reply, timeoutMs))
    {
        return false;
    }
    uint8_t n = 0u;
    if (!janus::parseRejects(reply, out, n)) { return false; }
    count = static_cast<unsigned char>(n);
    return true;
}

/* ============================ 玩法型命令 ============================ */

bool JanusDriver::clickScheduled(unsigned button, unsigned count, unsigned holdMs, unsigned gapMs)
{
    if (button < 1u || button > 5u || count > 255u || holdMs > 65535u || gapMs > 65535u) { return false; }
    return conn_ && conn_->sendFrame(janus::cmd::clickSched(static_cast<uint8_t>(button),
                                                            static_cast<uint8_t>(count),
                                                            static_cast<uint16_t>(holdMs),
                                                            static_cast<uint16_t>(gapMs)));
}

bool JanusDriver::turbo(unsigned button, unsigned periodMs)
{
    if (button < 1u || button > 5u || periodMs > 65535u) { return false; }
    return conn_ && conn_->sendFrame(janus::cmd::turbo(static_cast<uint8_t>(button),
                                                       static_cast<uint16_t>(periodMs)));
}

bool JanusDriver::silentClick(int dx, int dy, unsigned button, unsigned holdMs)
{
    if (button < 1u || button > 5u || holdMs > 65535u) { return false; }
    if (dx < -32768 || dx > 32767 || dy < -32768 || dy > 32767) { return false; }
    return conn_ && conn_->sendFrame(janus::cmd::silentClick(static_cast<int16_t>(dx),
                                                             static_cast<int16_t>(dy),
                                                             static_cast<uint8_t>(button),
                                                             static_cast<uint16_t>(holdMs)));
}

bool JanusDriver::keyMulti(const unsigned char* hidKeys, unsigned n, unsigned mod, unsigned action)
{
    if (hidKeys == nullptr || n == 0u || n > 6u || action > 2u) { return false; }
    uint8_t payload[9]={static_cast<uint8_t>(n),static_cast<uint8_t>(mod),static_cast<uint8_t>(action)};
    for (unsigned i = 0; i < n; ++i)payload[3+i]=hidKeys[i];
    return conn_ && conn_->sendCommand(janus::kCmdKeyMulti,std::span<const uint8_t>(payload,3+n));
}

bool JanusDriver::mouseRawFrame(unsigned buttons, int x, int y, int wheel, int pan, int tilt)
{
    if (x < -32768 || x > 32767 || y < -32768 || y > 32767) { return false; }
    if (wheel < -128 || wheel > 127 || pan < -128 || pan > 127 || tilt < -128 || tilt > 127) { return false; }
    if(!isOpen())return false;
    std::lock_guard<std::mutex> lock(buttonMutex_);
    injMask_=static_cast<uint8_t>(buttons&0x1fu);injectionEpoch_=conn_->injectionEpoch();
    const uint8_t payload[]={injMask_,static_cast<uint8_t>(x),static_cast<uint8_t>(static_cast<uint16_t>(x)>>8),
        static_cast<uint8_t>(y),static_cast<uint8_t>(static_cast<uint16_t>(y)>>8),
        static_cast<uint8_t>(wheel),static_cast<uint8_t>(pan),static_cast<uint8_t>(tilt)};
    return conn_->sendCommand(janus::kCmdMouseRawFrame,payload);
}

bool JanusDriver::mouseFrameAcknowledged(unsigned buttons, int x, int y, int wheel)
{
    if (!isOpen() || buttons > 31 || x < -32768 || x > 32767 ||
        y < -32768 || y > 32767 || wheel < -127 || wheel > 127) return false;
    std::lock_guard<std::mutex> lock(buttonMutex_);
    const auto send = [&](uint8_t cmd, const std::vector<uint8_t>& payload) {
        janus::Frame reply;
        return conn_->request(cmd, true, payload, janus::kRespAck, reply, 150)
            && reply.cmd == janus::kRespAck;
    };
    const auto epoch = conn_->injectionEpoch();
    if (!send(janus::kCmdButtonAbs, {static_cast<uint8_t>(buttons)})) return false;
    injMask_ = static_cast<uint8_t>(buttons);
    injectionEpoch_ = epoch;
    if (x || y) {
        std::vector<uint8_t> payload;
        janus::putU16(payload, static_cast<uint16_t>(x));
        janus::putU16(payload, static_cast<uint16_t>(y));
        if (!send(janus::kCmdMoveRaw, payload)) return false;
    }
    return !wheel || send(janus::kCmdWheel, {static_cast<uint8_t>(wheel)});
}

bool JanusDriver::setGamepad(const janus::GamepadConfig& c){
    if(!gp_valid(c.data(),static_cast<uint16_t>(c.size())))return false;
    janus::ApiInfo api;if(!queryApiVersion(api,500) || api.api<gp_required_api(c.data()))return false;
    uint8_t wire[GP_WIRE_BYTES];const auto n=gp_encode(c.data(),wire,api.api>=9);
    janus::Frame reply;
    if(!n || !conn_ || !conn_->request(janus::kCmdSetGamepad,true,{wire,wire+n},janus::kRespAck,reply,500) || reply.cmd!=janus::kRespAck)return false;
    if(api.api<10)return true;
    const auto* p=c.data()+GP_SWITCHED_RESPONSE;
    if(!conn_->request(janus::kCmdSetGamepadResponse,true,{p,p+GP_RESPONSE_BYTES},janus::kRespAck,reply,500) || reply.cmd!=janus::kRespAck)return false;
    if(api.api<11)return true;
    p=c.data()+GP_SWITCH_INPUTS;
    if(!conn_->request(janus::kCmdSetGamepadInputs,true,{p,p+GP_INPUT_EXTENSION_BYTES},janus::kRespAck,reply,500) || reply.cmd!=janus::kRespAck)return false;
    if(api.api<12)return true;
    p=c.data()+GP_SWAP_DELAY;
    const auto cmd=api.api>=13?janus::kCmdSetGamepadDelays:janus::kCmdSetGamepadDelay;
    const unsigned count=api.api>=13?GP_SWAP_DELAY_BYTES:2u;
    if(!conn_->request(cmd,true,{p,p+count},janus::kRespAck,reply,500) || reply.cmd!=janus::kRespAck)return false;
    if(api.api<14)return true;
    p=c.data()+GP_CONTROLS;
    return conn_->request(janus::kCmdSetGamepadControls,true,{p,p+GP_CONTROLS_BYTES},janus::kRespAck,reply,500) && reply.cmd==janus::kRespAck;
}
bool JanusDriver::queryGamepad(janus::GamepadConfig& c){
    janus::ApiInfo api;if(!queryApiVersion(api,500) || api.api<7)return false;
    const std::vector<uint8_t> request=api.api>=9?std::vector<uint8_t>{2}:std::vector<uint8_t>{};
    janus::Frame reply;if(!conn_ || !conn_->request(janus::kCmdGetGamepad,true,request,janus::kRespGamepad,reply,500) || reply.payload.empty())return false;
    janus::GamepadConfig got{};if(!gp_decode(reply.payload.data(),static_cast<uint16_t>(reply.payload.size()-1),got.data()))return false;
    if(api.api>=10){
        if(!conn_->request(janus::kCmdGetGamepadResponse,true,{},janus::kRespGamepadResponse,reply,500) ||
           reply.payload.size()!=GP_RESPONSE_BYTES+1 || !gp_response_set(got.data(),1,reply.payload.data()))return false;
    }
    if(api.api>=11){
        if(!conn_->request(janus::kCmdGetGamepadInputs,true,{},janus::kRespGamepadInputs,reply,500) ||
           reply.payload.size()!=GP_INPUT_EXTENSION_BYTES+1 || !gp_input_extension_valid(reply.payload.data()))return false;
        std::copy_n(reply.payload.begin(),GP_INPUT_EXTENSION_BYTES,got.begin()+GP_SWITCH_INPUTS);
    }
    if(api.api>=13){
        if(!conn_->request(janus::kCmdGetGamepadDelays,true,{},janus::kRespGamepadDelays,reply,500)||
           reply.payload.size()!=GP_SWAP_DELAY_BYTES+1||!gp_switch_delays_valid(reply.payload.data()))return false;
        std::copy_n(reply.payload.begin(),GP_SWAP_DELAY_BYTES,got.begin()+GP_SWAP_DELAY);
    }else if(api.api>=12){
        if(!conn_->request(janus::kCmdGetGamepadDelay,true,{},janus::kRespGamepadDelay,reply,500)||reply.payload.size()!=3)return false;
        for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)std::copy_n(reply.payload.begin(),2,got.begin()+GP_SWAP_DELAY+2*i);
    }
    if(api.api>=14){
        if(!conn_->request(janus::kCmdGetGamepadControls,true,{},janus::kRespGamepadControls,reply,500)||reply.payload.size()!=GP_CONTROLS_BYTES+1||!gp_controls_valid(reply.payload.data()))return false;
        std::copy_n(reply.payload.begin(),GP_CONTROLS_BYTES,got.begin()+GP_CONTROLS);
    }
    if(!gp_valid(got.data(),GP_CONFIG_BYTES))return false;
    c=got;return true;
}
bool JanusDriver::setMode(unsigned mode)
{
    if(mode>janus::kModeGamepad)return false;
    const uint8_t m = static_cast<uint8_t>(mode);
    /* ★ 模式尤其要回执：老固件不认识 CMD_SET_MODE 时会静默忽略，
     *   而上位机以为切过去了（"界面说透传、板子还在性能模式"）。 */
    return conn_ && sendSettingWithAck(janus::cmd::setMode(m));
}

bool JanusDriver::setInjectTimeout(unsigned ms)
{
    return conn_ && sendSettingWithAck(janus::cmd::setInjectTimeout(static_cast<uint16_t>(ms > 10000u ? 10000u : ms)));
}

bool JanusDriver::setSmooth(bool on, unsigned steps, unsigned maxstep)
{
    return conn_ && sendSettingWithAck(janus::cmd::setSmooth(
        on, static_cast<uint8_t>(steps == 0 ? 1 : steps),
        static_cast<uint8_t>(maxstep)));
}

bool JanusDriver::setIdentityClone(bool on)
{
    /* vid/pid 传 0 → 固件按"克隆"策略自己从真设备取 */
    return conn_ && sendSettingWithAck(janus::cmd::setIdentity(
        on ? janus::kIdentClone : janus::kIdentLocal, 0, 0));
}

bool JanusDriver::panicNow()
{
    if (!isOpen()) { return false; }
    std::lock_guard<std::mutex> lock(buttonMutex_);
    /* 本地掩码也要清 —— 否则下一次 buttonAbs 会把旧状态又推回去 */
    injMask_ = 0u;
    janus::Frame reply;
    /* ★ 停火要求应答：这是"需要确认"的动作，不能发完就当成功。
     *   序号由 request() 统一分配，发送与等待用的是同一个 SEQ ——
     *   所以**陈旧 ACK 不可能再满足这次请求**（修复前会返回假的 true）。 */
    return conn_->request(janus::kCmdPanic, /* ackReq = */ true, {},
                          janus::kRespAck, reply, 300) && reply.cmd == janus::kRespAck;
}

bool JanusDriver::saveConfig()
{
    if (!isOpen()) { return false; }
    janus::Frame reply;
    return conn_->request(janus::kCmdSaveConfig, /* ackReq = */ true, {},
                          janus::kRespAck, reply, 500) && reply.cmd == janus::kRespAck;
}

bool JanusDriver::resubscribe()
{
    if (!conn_) { return false; }
    return conn_->setAsyncSubscription(true);
}

bool applyBoardSettings(JanusDriver& driver, const JanusBoardSettings& s, uint8_t* failedCommand)
{
    if (failedCommand) *failedCommand = 0;
    if (!driver.isOpen()) { return false; }

    /* 顺序无关紧要，但**身份克隆放最后**：它会改设备描述符并触发重新枚举，
     * 放在最后能保证前面的参数已经在板子上生效了。 */
    /* ★ 模式最先发：它会重建克隆（端点/间隔/序列号都按档位重来），
     *   放在最前面，后面的参数就落在"新模式"的板子上。 */
    const auto accepted = [&](bool ok, uint8_t cmd) {
        if (!ok && failedCommand) *failedCommand = cmd;
        return ok;
    };
    if(s.mode==janus::kModeGamepad){
        janus::ApiInfo api;
        if(!driver.queryApiVersion(api,500) || api.api<gp_required_api(s.gamepad.data()) || !driver.setGamepad(s.gamepad)){
            if(failedCommand)*failedCommand=janus::kCmdSetGamepad;return false;
        }
        janus::GamepadConfig confirmed{};
        if(!driver.queryGamepad(confirmed) || confirmed!=s.gamepad){if(failedCommand)*failedCommand=janus::kCmdGetGamepad;return false;}
    }
    // Stop at the first unconfirmed setting. Never persist a partial application.
    return accepted(driver.setMode(s.mode), janus::kCmdSetMode) &&
           accepted(driver.setPassMode(s.pass_mode), janus::kCmdSetPassMode) &&
           accepted(driver.setRate(s.rate), janus::kCmdSetRate) &&
           accepted(driver.setSmooth(s.smooth != 0u, s.smooth_steps, s.smooth_maxstep), janus::kCmdSetSmooth) &&
           accepted(driver.setInjectTimeout(s.inject_timeout), janus::kCmdSetTimeout) &&
           accepted(driver.setKbdHold(s.kbd_hold), janus::kCmdSetKbdHold) &&
           accepted(driver.setIdentityClone(s.identity_clone), janus::kCmdSetIdentity);
}

} // namespace mouse_driver
