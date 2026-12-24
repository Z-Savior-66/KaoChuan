#include "oliverbox_driver.h"

#include <Windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <algorithm>
#include <chrono>
#include <cwchar>
#include <thread>

namespace mouse_driver {
namespace {

constexpr wchar_t directBoxId[] = L"USB\\VID_1A86&PID_C303&MI_02";
constexpr wchar_t fiveBoxId[] = L"USB\\VID_1A86&PID_C302";
constexpr DWORD startupTimeout=2300, writeTimeout=100;

int64_t monotonicMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string withWindowsError(std::string message,DWORD error) {
    return message + u8"（Windows " + std::to_string(error) + "）";
}

bool directInstance(const wchar_t* id) {
    constexpr size_t length = std::size(directBoxId) - 1;
    return _wcsnicmp(id, directBoxId, length) == 0 && id[length] == L'\\';
}

bool fiveBoxInstance(const wchar_t* id) {
    constexpr size_t prefix = std::size(fiveBoxId)-1;
    return _wcsnicmp(id,fiveBoxId,prefix)==0 &&
        (id[prefix]==L'\\' || _wcsnicmp(id+prefix,L"&MI_",4)==0);
}

bool timeoutError(DWORD error) { return error==ERROR_SEM_TIMEOUT || error==ERROR_TIMEOUT; }

std::wstring findPort(HDEVINFO devices,SP_DEVINFO_DATA& device) {
    const HKEY registry=SetupDiOpenDevRegKey(devices,&device,DICS_FLAG_GLOBAL,0,DIREG_DEV,KEY_QUERY_VALUE);
    if (registry==INVALID_HANDLE_VALUE) return {};
    std::array<wchar_t,32> port{};
    DWORD bytes=sizeof(port);
    const LSTATUS result=RegGetValueW(registry,nullptr,L"PortName",RRF_RT_REG_SZ,nullptr,port.data(),&bytes);
    RegCloseKey(registry);
    if (result!=ERROR_SUCCESS || _wcsnicmp(port.data(),L"COM",3)!=0 || !port[3] || port[3]==L'0' ||
        wcsspn(port.data()+3,L"0123456789")!=wcslen(port.data()+3)) return {};
    return port.data();
}

int16_t axis(int value) {
    return static_cast<int16_t>(std::clamp(value,-32768,32767));
}

}

struct OliverBoxDriver::Device {
    bool directPort = false;
    HANDLE file=INVALID_HANDLE_VALUE;
    HANDLE readEvent=nullptr;
    HANDLE writeEvent=nullptr;

    ~Device() { close(); }

    void close() {
        if (file!=INVALID_HANDLE_VALUE) CloseHandle(file);
        if (readEvent) CloseHandle(readEvent);
        if (writeEvent) CloseHandle(writeEvent);
        file=INVALID_HANDLE_VALUE;
        readEvent=writeEvent=nullptr;
    }

    bool openSerial(const std::wstring& port,DWORD& error) {
        file=CreateFileW((L"\\\\.\\"+port).c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
        if (file==INVALID_HANDLE_VALUE) { error=GetLastError(); return false; }
        readEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if (!readEvent) { error=GetLastError(); close(); return false; }
        writeEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if (!writeEvent) { error=GetLastError(); close(); return false; }
        DCB line{};
        line.DCBlength=sizeof(line);
        if (!GetCommState(file,&line)) { error=GetLastError(); close(); return false; }
        line.BaudRate=CBR_115200;
        line.ByteSize=8;
        line.Parity=NOPARITY;
        line.StopBits=ONESTOPBIT;
        line.fBinary=TRUE;
        line.fParity=FALSE;
        line.fInX=line.fOutX=FALSE;
        line.fOutxCtsFlow=line.fOutxDsrFlow=line.fDsrSensitivity=FALSE;
        line.fDtrControl=DTR_CONTROL_ENABLE;
        line.fRtsControl=RTS_CONTROL_DISABLE;
        if (!SetCommState(file,&line) || !setWriteTimeout(startupTimeout)) {
            error=GetLastError(); close(); return false;
        }
        PurgeComm(file,PURGE_RXCLEAR|PURGE_TXCLEAR);
        return true;
    }

    bool setWriteTimeout(DWORD milliseconds) {
        COMMTIMEOUTS deadlines{MAXDWORD,MAXDWORD,5,0,milliseconds};
        return SetCommTimeouts(file,&deadlines)!=FALSE;
    }

    std::string connect() {
        const HDEVINFO devices=SetupDiGetClassDevsW(nullptr,L"USB",nullptr,DIGCF_PRESENT|DIGCF_ALLCLASSES);
        if (devices==INVALID_HANDLE_VALUE) return u8"Five Box 枚举失败";
        std::wstring serialPort;
        bool found=false,multiple=false;
        DWORD enumError=ERROR_SUCCESS;
        for (DWORD index=0;;++index) {
            SP_DEVINFO_DATA device{};
            device.cbSize=sizeof(device);
            if (!SetupDiEnumDeviceInfo(devices,index,&device)) {
                const DWORD code=GetLastError();
                if (code!=ERROR_NO_MORE_ITEMS) enumError=code;
                break;
            }
            std::array<wchar_t,MAX_DEVICE_ID_LEN> id{};
            if (!SetupDiGetDeviceInstanceIdW(devices,&device,id.data(),DWORD(id.size()),nullptr) ||
                !(directInstance(id.data()) || fiveBoxInstance(id.data()))) continue;
            found=true;
            const auto port=findPort(devices,device);
            if (port.empty()) continue;
            if (!serialPort.empty() && _wcsicmp(serialPort.c_str(),port.c_str())!=0) { multiple=true; break; }
            directPort = directInstance(id.data());
            serialPort=port;
        }
        SetupDiDestroyDeviceInfoList(devices);
        if (enumError!=ERROR_SUCCESS) return withWindowsError(u8"Five Box 枚举失败",enumError);
        if (multiple) return u8"检测到多台 Five Box";
        if (serialPort.empty()) return found ? u8"C 口尚未就绪" : u8"未找到 Five Box";
        DWORD error=0;
        if (openSerial(serialPort,error)) return {};
        if (error==ERROR_ACCESS_DENIED || error==ERROR_SHARING_VIOLATION) return u8"C 口无法打开，请检查占用";
        return withWindowsError(u8"C 口连接失败",error);
    }

    bool complete(BOOL completed,OVERLAPPED& operation,DWORD& count,DWORD& error) {
        if (completed) return true;
        error=GetLastError();
        if (error==ERROR_IO_PENDING) {
            if (GetOverlappedResult(file,&operation,&count,TRUE)) return true;
            error=GetLastError();
        }
        return false;
    }

    bool read(uint8_t* data,DWORD bytes,DWORD& count,DWORD& error) {
        // A pending D/E read and a movement write can complete independently.
        OVERLAPPED operation{};
        operation.hEvent=readEvent;
        ResetEvent(operation.hEvent);
        return complete(ReadFile(file,data,bytes,&count,&operation),operation,count,error);
    }

    bool write(const oliverbox::Frame& packet,DWORD& error) {
        OVERLAPPED operation{};
        operation.hEvent=writeEvent;
        ResetEvent(operation.hEvent);
        DWORD written=0;
        if (!complete(WriteFile(file,packet.bytes.data(),static_cast<DWORD>(packet.size),&written,&operation),
                      operation,written,error)) {
            return false;
        }
        if (written==packet.size) return true;
        error=ERROR_WRITE_FAULT;
        return false;
    }

    std::string checkControl(uint8_t sequence) {
        if (directPort) {
            constexpr std::array<uint8_t, 1> mouse{0};
            oliverbox::PhysicalInput reply;
            DWORD error = 0;
            const auto until = monotonicMs() + startupTimeout;
            while (monotonicMs() < until) {
                if (reply.requestDue(0, monotonicMs())) {
                    ++sequence;
                    if (!write(oliverbox::encode(sequence, 0x33, mouse), error))
                        return withWindowsError(u8"外部串口握手写入失败", error);
                    reply.expect(0, sequence, monotonicMs());
                }
                std::array<uint8_t, 128> bytes{};
                DWORD count = 0;
                if (!read(bytes.data(), DWORD(bytes.size()), count, error)) {
                    if (timeoutError(error)) continue;
                    return withWindowsError(u8"外部串口握手读取失败", error);
                }
                reply.feed(std::span(bytes).first(count), monotonicMs());
                if (reply.replied(0, monotonicMs())) return {};
            }
            return u8"R12 外部串口已打开，未收到实体状态应答";
        }
        constexpr std::array<uint8_t,1> controlChip{2};
        DWORD error=0;
        if (!write(oliverbox::encode(sequence,0x50,controlChip),error))
            return withWindowsError(timeoutError(error) ? u8"C 口握手写入超时" : u8"C 口握手写入失败",error);

        std::array<uint8_t,16> reply{};
        size_t received=0;
        const auto until=monotonicMs()+startupTimeout;
        while (monotonicMs()<until) {
            std::array<uint8_t,64> incoming{};
            DWORD count=0;
            if (!read(incoming.data(),static_cast<DWORD>(incoming.size()),count,error)) {
                if (timeoutError(error)) continue;
                return withWindowsError(u8"C 口握手读取失败",error);
            }
            for (uint8_t byte : std::span(incoming).first(count)) {
                if (received==reply.size()) std::move(reply.begin()+1,reply.end(),reply.begin());
                else ++received;
                reply[received-1]=byte;
                if (received==reply.size() && oliverbox::controlStatusReply(reply,sequence)) return {};
            }
        }
        return u8"C 口已打开，U3 未回状态";
    }
};

OliverBoxDriver::OliverBoxDriver() : device_(std::make_unique<Device>()) {
    error_=device_->connect();
    if (!error_.empty()) return;
    error_=device_->checkControl(sequence_++);
    if (!error_.empty()) { device_->close(); return; }
    ready_=true;
    if (send(oliverbox::autoMouse(sequence_,0,0,0,0)))
        if (send(oliverbox::autoKeyboard(sequence_,0,{})))
            if (send(oliverbox::maskMouse(sequence_,0)))
                send(oliverbox::maskKeyboardAll(sequence_,false));
    if (ready_ && !device_->setWriteTimeout(writeTimeout))
        disconnect(withWindowsError(u8"C 口超时配置失败",GetLastError()));
    if (ready_) monitorThread_=std::thread([this]{monitorPhysical();});
    else device_->close();
}

OliverBoxDriver::~OliverBoxDriver() {
    stopMonitor_=true;
    if (monitorThread_.joinable()) monitorThread_.join();
    if (device_->file==INVALID_HANDLE_VALUE) return;
    DWORD error=0;
    if (mouseMask_ || !ready_) device_->write(oliverbox::maskMouse(sequence_++,0),error);
    if (allKeyboardMasked_ || maskedKeys_.any() || !ready_)
        device_->write(oliverbox::maskKeyboardAll(sequence_++,false),error);
    if (buttons_ || !ready_) device_->write(oliverbox::autoMouse(sequence_++,0,0,0,0),error);
    if (held_.any() || tapped_.any() || !ready_)
        device_->write(oliverbox::autoKeyboard(sequence_++,0,{}),error);
}

void OliverBoxDriver::monitorPhysical() {
    int64_t nextPoll=0;
    while (!stopMonitor_ && ready_) {
        if (monotonicMs()>=nextPoll) {
            for (uint8_t target=0;target<2;++target) {
                {
                    std::lock_guard lock(stateMutex_);
                    if (!physical_.requestDue(target,monotonicMs())) continue;
                }
                // Defer requests while foreground writes are using the port.
                std::unique_lock tx(txMutex_,std::try_to_lock);
                if (!tx.owns_lock()) break;
                const uint8_t sequence=sequence_;
                if (!send(oliverbox::encode(sequence,0x33,std::span(&target,1)))) return;
                tx.unlock();
                std::lock_guard lock(stateMutex_);
                physical_.expect(target,sequence,monotonicMs());
            }
            nextPoll=monotonicMs()+5;
        }
        std::array<uint8_t,512> bytes{};
        DWORD count=0,error=0;
        const bool read=device_->read(bytes.data(),static_cast<DWORD>(bytes.size()),count,error);
        if (stopMonitor_) return;
        if (read) {
            if (!count) continue;
            std::lock_guard lock(stateMutex_);
            physical_.feed(std::span(bytes).first(count),monotonicMs());
        } else if (!timeoutError(error)) {
            disconnect(withWindowsError(u8"实体按键回读失败，请重新连接",error));
            return;
        }
    }
}

int OliverBoxDriver::physicalButtonPressed(int button) const {
    std::lock_guard lock(stateMutex_);
    return ready_?physical_.mouse(button,monotonicMs()):-1;
}
int OliverBoxDriver::physicalKeyPressed(int usage) const {
    std::lock_guard lock(stateMutex_);
    return ready_?physical_.key(usage,monotonicMs()):-1;
}
bool OliverBoxDriver::physicalMouseAvailable() const { return physicalButtonPressed(1)>=0; }
bool OliverBoxDriver::physicalKeyboardAvailable() const { return physicalKeyPressed(4)>=0; }

std::string OliverBoxDriver::lastError() const {
    std::lock_guard lock(stateMutex_);
    return error_;
}

void OliverBoxDriver::disconnect(std::string error) {
    std::lock_guard lock(stateMutex_);
    if (!ready_) return;
    error_=std::move(error);
    ready_=false;
}

bool OliverBoxDriver::send(const oliverbox::Frame& frame) {
    if (!ready_ || frame.size==0) return false;
    DWORD code=0;
    ++sequence_;
    if (device_->write(frame,code)) return true;
    disconnect(withWindowsError(u8"C 口 USB 写入失败，请重新连接",code));
    return false;
}

bool OliverBoxDriver::move(int dx,int dy) {
    std::lock_guard lock(txMutex_);
    return send(oliverbox::autoMouse(sequence_,buttons_,axis(dx),axis(dy),0));
}

bool OliverBoxDriver::wheel(int delta) {
    std::lock_guard lock(txMutex_);
    return send(oliverbox::autoMouse(sequence_,buttons_,0,0,axis(delta)));
}

bool OliverBoxDriver::button(int button,bool down) {
    if (button<1 || button>5) return false;
    std::lock_guard lock(txMutex_);
    const auto mask=static_cast<uint8_t>(1u<<(button-1));
    const auto next=static_cast<uint8_t>(down ? buttons_|mask : buttons_&~mask);
    if (next==buttons_) return isOpen();
    if (!send(oliverbox::autoMouse(sequence_,next,0,0,0))) return false;
    buttons_=next;
    return true;
}

bool OliverBoxDriver::sendKeys(const Keys& state) {
    uint8_t modifiers=0;
    std::array<uint8_t,6> keys{};
    size_t count=0;
    for (size_t usage=4;usage<state.size();++usage) {
        if (!state.test(usage)) continue;
        if (usage>=224) modifiers|=static_cast<uint8_t>(1u<<(usage-224));
        else {
            if (count==keys.size()) return false;
            keys[count++]=static_cast<uint8_t>(usage);
        }
    }
    return send(oliverbox::autoKeyboard(sequence_,modifiers,std::span(keys).first(count)));
}

bool OliverBoxDriver::changeKey(int usage,bool down) {
    if (usage<4 || usage>=int(held_.size())) return false;
    std::lock_guard lock(txMutex_);
    Keys next=held_;
    next.set(usage,down);
    if (next==held_) return isOpen();
    if (!sendKeys(next|tapped_)) return false;
    held_=next;
    return true;
}

bool OliverBoxDriver::tapKey(int usage,int holdMs,int modifiers) {
    if (usage<4 || usage>=int(held_.size())) return false;
    std::lock_guard serializeTap(taps_);
    {
        std::lock_guard lock(txMutex_);
        Keys tap;
        tap.set(usage);
        for (int i=0;i<8;++i) if (modifiers&(1<<i)) tap.set(224+i);
        if (!sendKeys(held_|tap)) return false;
        tapped_=tap;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(holdMs,1,5000)));
    std::lock_guard lock(txMutex_);
    tapped_.reset();
    return sendKeys(held_);
}

bool OliverBoxDriver::sendKeyboardMaskBitmapLocked() {
    std::array<uint8_t,32> bitmap{};
    for (size_t u=4;u<=231;++u) {
        if (maskedKeys_.test(u)) bitmap[u>>3]|=static_cast<uint8_t>(1u<<(u&7));
    }
    return send(oliverbox::maskKeyboardBitmap(sequence_,bitmap));
}

bool OliverBoxDriver::maskRealKeyboard(int durationMs) {
    std::lock_guard lock(txMutex_);
    const bool enable = durationMs > 0;
    if (enable) {
        if (!send(oliverbox::maskKeyboardAll(sequence_,true))) return false;
        allKeyboardMasked_=true;
        return true;
    }
    const bool ok = maskedKeys_.any()
        ? sendKeyboardMaskBitmapLocked()
        : send(oliverbox::maskKeyboardAll(sequence_,false));
    if (ok) allKeyboardMasked_=false;
    return ok;
}

bool OliverBoxDriver::maskPhysicalButton(int button,bool enabled) {
    if (button<1 || button>5) return false;
    std::lock_guard lock(txMutex_);
    const auto bit=static_cast<uint8_t>(1u<<(button-1));
    const auto next=static_cast<uint8_t>(enabled ? (mouseMask_|bit) : (mouseMask_&~bit));
    if (next==mouseMask_) return isOpen();
    if (!send(oliverbox::maskMouse(sequence_,next))) return false;
    mouseMask_=next;
    return true;
}

bool OliverBoxDriver::maskPhysicalAxis(int axis,bool enabled) {
    if (axis!=0 && axis!=1) return false;
    std::lock_guard lock(txMutex_);
    const auto bit=static_cast<uint8_t>(1u<<(5+axis));
    const auto next=static_cast<uint8_t>(enabled ? (mouseMask_|bit) : (mouseMask_&~bit));
    if (next==mouseMask_) return isOpen();
    if (!send(oliverbox::maskMouse(sequence_,next))) return false;
    mouseMask_=next;
    return true;
}

bool OliverBoxDriver::maskPhysicalKey(int usage,bool enabled) {
    if (usage<4 || usage>231) return false;
    std::lock_guard lock(txMutex_);
    if (maskedKeys_.test(static_cast<size_t>(usage))==enabled) return isOpen();
    if (allKeyboardMasked_) {
        if (!isOpen()) return false;
        maskedKeys_.set(static_cast<size_t>(usage),enabled);
        return true;
    }
    if (!send(oliverbox::maskKeyboardKey(sequence_,static_cast<uint8_t>(usage),enabled))) return false;
    maskedKeys_.set(static_cast<size_t>(usage),enabled);
    return true;
}

}
