// Exercise the real host handshake with baud-aware transports, without a COM port.
#include "janus_serial.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); std::exit(1); } } while (0)

struct Board {
    unsigned baud = 6000000;
    unsigned active = 0;
    unsigned targetQueries = 0;
    unsigned opens = 0;
    bool lostAck = false, reject = false, ignoreSwitch = false;
    bool silent = false, malformed = false, dropFirstVersion = false;
    unsigned delayedBaud = 0;
    uint16_t firmware=0x118;
    unsigned api=5, previousBaud=0;
    bool trial=false, failTarget=false, lostConfirmOnce=false, stuckTrial=false;
    bool hardwareRates=false;
    bool changeInPlace=false, failInPlace=false, disconnectOnReopen=false;
    unsigned hostChanges=0;
    unsigned confirmations=0;
    std::chrono::steady_clock::time_point rollbackAt{};
    std::vector<std::pair<unsigned,uint8_t>> trace;
};

// Model the two independent UART dividers, rather than treating every requested
// integer as an achievable wire rate. CH346 high-speed clock families are
// documented in WCHSoftGroup/ch343ser_linux, driver/ch343.c (ch343_get).
static double bridgeWireRate(unsigned requested) {
    double closest=0, distance=1e30;
    for (const double clock : {15000000.,12000000.,10000000.}) {
        const double rate=clock/std::max(1.,std::round(clock/requested));
        if (std::abs(rate-requested)<distance) {closest=rate;distance=std::abs(rate-requested);}
    }
    return closest;
}
static bool wireRatesMatch(unsigned pc,unsigned mcu) {
    const double bridge=bridgeWireRate(pc);
    const double uart=200000000./std::round(200000000./mcu);
    return std::abs(bridge-uart)<=bridge*.02;
}

class BaudTransport final : public janus::ITransport {
public:
    BaudTransport(Board& board,unsigned baud) : board_(board),baud_(baud) { CHECK(++board_.active==1); }
    ~BaudTransport() override {
        CHECK(--board_.active==0);
        if (board_.disconnectOnReopen && board_.trial) board_.failTarget=true;
    }
    janus::SerialBaudChange changeSerialBaud(unsigned baud, std::string& error) override {
        if (!board_.changeInPlace) return janus::SerialBaudChange::Unsupported;
        ++board_.hostChanges;
        if (board_.failInPlace && baud==10000000) {
            error="Windows reconfiguration rejected";
            return janus::SerialBaudChange::Failed;
        }
        baud_=baud;
        return janus::SerialBaudChange::Changed;
    }
    int send(const uint8_t* bytes,size_t n) override {
        janus::Parser parser;
        parser.feed(bytes,n);janus::Frame frame;
        CHECK(parser.pop(frame));
        board_.trace.emplace_back(baud_,frame.cmd);
        if (board_.trial && !board_.stuckTrial && std::chrono::steady_clock::now()>=board_.rollbackAt) {
            board_.baud=board_.previousBaud;board_.trial=false;
        }
        if (board_.delayedBaud && baud_==board_.delayedBaud && ++board_.targetQueries==2) {
            board_.baud=board_.delayedBaud;board_.delayedBaud=0;
        }
        if (board_.silent || baud_!=board_.baud ||
            (board_.hardwareRates && !wireRatesMatch(baud_,board_.baud))) return static_cast<int>(n);
        const auto seq=static_cast<uint8_t>(frame.seq&127);
        uint8_t command=janus::kRespVersion;
        std::vector<uint8_t> payload;
        if (frame.cmd==janus::kCmdGetVersion) {
            if (board_.dropFirstVersion) {board_.dropFirstVersion=false;return static_cast<int>(n);}
            if (board_.trial && board_.failTarget) return static_cast<int>(n);
            payload={static_cast<uint8_t>(board_.firmware),static_cast<uint8_t>(board_.firmware>>8),0x9a,0x24,0x2f,0x5c,0xff,1,0,0,0,seq};
            if (board_.malformed) payload.resize(2);
        } else if(frame.cmd==janus::kCmdGetApiVersion) {
            command=janus::kRespApiVersion;
            payload={static_cast<uint8_t>(board_.api),0,0,seq};
        } else if (frame.cmd==janus::kCmdSetBaud) {
            CHECK(frame.payload.size()==4 || frame.payload.size()==8);
            command=board_.reject?janus::kRespNak:janus::kRespAck;
            payload={seq,4};if(!board_.reject)payload.resize(1);
            if (frame.payload.size()==8 && !board_.reject) {
                const auto duration=janus::getU16(frame.payload.data()+4);
                if(duration) {
                    board_.previousBaud=board_.baud;
                    board_.trial=true;board_.rollbackAt=std::chrono::steady_clock::now()+std::chrono::milliseconds(duration);
                } else {
                    board_.trial=false;++board_.confirmations;
                    if(board_.lostConfirmOnce){board_.lostConfirmOnce=false;return static_cast<int>(n);}
                }
            } else if(frame.payload.size()==4)board_.trial=false;
            if (!board_.reject && !board_.ignoreSwitch && !board_.delayedBaud)
                board_.baud=janus::getU32(frame.payload.data());
            if (board_.lostAck) return static_cast<int>(n);
        } else CHECK(false); // A probe must never subscribe, save, panic or inject input.
        const auto response=janus::buildFrame(command,seq,false,payload);
        {std::lock_guard lock(mutex_);incoming_.insert(incoming_.end(),response.begin(),response.end());}
        cv_.notify_one();return static_cast<int>(n);
    }
    int recv(uint8_t* data,size_t capacity) override {
        std::unique_lock lock(mutex_);
        cv_.wait_for(lock,std::chrono::milliseconds(1),[&]{return !incoming_.empty();});
        const auto count=std::min(capacity,incoming_.size());
        for(size_t i=0;i<count;i++){data[i]=incoming_.front();incoming_.pop_front();}
        return static_cast<int>(count);
    }
    bool ok() const override {return true;}
    const char* name() const override {return "baud-aware board";}
    const std::string& lastError() const override {return error_;}
    void setRecvTimeout(int) override {}
private:
    Board& board_;unsigned baud_;
    std::mutex mutex_;std::condition_variable cv_;std::deque<uint8_t> incoming_;
    std::string error_;
};

static janus::SerialConnectResult connect(Board& board,unsigned target,std::string& error) {
    return janus::openSerialAuto("COM-test",target,error,{15,15,1000},
        [&](const std::string&,unsigned baud,std::string&)->janus::TransportPtr {
            ++board.opens;return std::make_unique<BaudTransport>(board,baud);
        });
}
static unsigned switches(const Board& board) {
    return static_cast<unsigned>(std::count_if(board.trace.begin(),board.trace.end(),
        [](const auto& entry){return entry.second==janus::kCmdSetBaud;}));
}

int main() {
    std::string error;
    {
        Board board;board.baud=115200;board.dropFirstVersion=true;
        auto result=janus::discoverSerial({"COM-busy","COM-good"},{},2,
            [&](const std::string& port,unsigned baud,std::string&)->janus::TransportPtr {
                if(port=="COM-busy" || baud>6000000)return {};
                return std::make_unique<BaudTransport>(board,baud);
            });
        CHECK(result.connection && result.port=="COM-good" && result.baud==115200);
        CHECK(board.baud==115200 && !switches(board));
        for(const auto& event:board.trace)CHECK(event.second==janus::kCmdGetVersion);
    }
    {
        std::stop_source cancel;cancel.request_stop();bool opened=false;
        auto result=janus::discoverSerial({"COM-test"},cancel.get_token(),1,
            [&](const std::string&,unsigned,std::string&)->janus::TransportPtr {opened=true;return {};});
        CHECK(!result.connection && !opened);
    }
    {
        Board board;board.malformed=true;
        auto result=janus::discoverSerial({"COM-other"},{},1,
            [&](const std::string&,unsigned baud,std::string&)->janus::TransportPtr {return std::make_unique<BaudTransport>(board,baud);});
        CHECK(!result.connection && !switches(board));
    }
    puts("PASS: automatic COM/baud discovery skips busy/unsupported endpoints, retries partial replies, rejects non-Janus replies and cancels without writes");
    CHECK(!wireRatesMatch(12500000,12500000));
    CHECK(!wireRatesMatch(8000000,8000000));
    CHECK(wireRatesMatch(6000000,6000000) && wireRatesMatch(10000000,10000000));
    for (unsigned target : {8000000u,12000000u,12500000u,12345678u}) {
        Board board;board.firmware=0x119;board.hardwareRates=true;
        auto result=connect(board,target,error);
        CHECK(!result.connection && !error.empty());
        CHECK(board.baud==6000000 && !board.trial && !board.active);
        CHECK(board.opens==0 && switches(board)==0);
    }
    puts("PASS: incompatible CH346 rates are rejected before opening the COM port or switching the board");
    for (const auto baud:janus::kSerialBaudPresets) {
        Board board;board.baud=baud;board.hardwareRates=true;
        auto result=connect(board,6000000,error);
        CHECK(result.connection && result.connection->isOpen() && error.empty());
        CHECK(result.detectedBaud==baud && board.baud==6000000);
        CHECK(switches(board)==(baud!=6000000));
        CHECK(board.trace.back()==std::make_pair(6000000u,janus::kCmdGetVersion));
        result.connection.reset();CHECK(!board.active);
    }
    for (const auto baud:janus::kSerialBaudPresets) {
        Board board;board.hardwareRates=true;
        auto result=connect(board,baud,error);
        CHECK(result.connection && error.empty() && board.baud==baud);
        CHECK(result.detectedBaud==6000000);
    }
    puts("PASS: detect every UI preset and verify every target preset; same-rate connections send no SET_BAUD");
    {
        Board board;board.firmware=0x119;board.hardwareRates=true;
        for (unsigned target : {10000000u,6000000u,10000000u,6000000u}) {
            auto result=connect(board,target,error);
            CHECK(result.connection && error.empty() && board.baud==target && !board.trial);
        }
        CHECK(board.confirmations==4 && !board.active);
    }
    puts("PASS: API5 6M / 10M round trips verify and confirm with separate USB-bridge and MCU wire clocks");
    {
        Board board;board.firmware=0x126;board.api=14;board.hardwareRates=true;
        board.changeInPlace=true;board.disconnectOnReopen=true;
        auto result=connect(board,10000000,error);
        CHECK(result.connection && error.empty() && board.baud==10000000 && !board.trial);
        CHECK(board.opens==2 && board.hostChanges==1 && board.confirmations==1 && !board.failTarget);
        result.connection.reset();
        result=connect(board,6000000,error);
        CHECK(result.connection && error.empty() && board.baud==6000000 && !board.trial);
        CHECK(board.opens==4 && board.hostChanges==2 && board.confirmations==2 && !board.failTarget);
    }
    {
        Board board;board.firmware=0x126;board.api=14;
        board.changeInPlace=true;board.failTarget=true;
        auto result=connect(board,10000000,error);
        CHECK(!result.connection && result.recoveredBaud==6000000 && !board.trial);
        CHECK(board.opens==2 && board.hostChanges==2 && !board.active);
        CHECK(error.find("10000000")!=std::string::npos);
    }
    {
        Board board;board.firmware=0x126;board.api=14;
        board.changeInPlace=true;board.failInPlace=true;
        auto result=connect(board,10000000,error);
        CHECK(!result.connection && result.recoveredBaud==6000000 && !board.trial);
        CHECK(board.opens==3 && board.hostChanges==1 && !board.active);
        CHECK(error.find("Windows reconfiguration rejected")!=std::string::npos);
    }
    puts("PASS: 6M / 10M preserves the COM handle during the trial, including same-handle rollback on missing target replies");
    {
        Board board;board.firmware=0x126;board.api=14;board.changeInPlace=true;board.failTarget=true;
        auto result=janus::openSerialAuto("COM-test",10000000,error,{15,15,1000,true},
            [&](const std::string&,unsigned baud,std::string&){return std::make_unique<BaudTransport>(board,baud);});
        CHECK(!result.connection && result.fallback && result.recoveredBaud==6000000 && board.active==1);
        janus::VersionInfo version;CHECK(result.fallback->queryVersion(version,30));
    }
    {
        Board board;board.firmware=0x126;board.api=14;
        auto result=janus::openSerialAuto("COM-test",10000000,error,{15,15,1000,true},
            [&](const std::string&,unsigned baud,std::string& failure)->janus::TransportPtr {
                if(baud==10000000){failure="target rejected";return {};}
                return std::make_unique<BaudTransport>(board,baud);
            });
        CHECK(!result.connection && result.fallback && result.recoveredBaud==6000000 && !switches(board));
        CHECK(error.find("target rejected")!=std::string::npos);
    }
    {
        Board board;board.baud=230400;board.lostAck=true;
        auto result=connect(board,4000000,error);
        CHECK(result.connection && error.empty() && result.detectedBaud==230400 && board.baud==4000000);
    }
    {
        Board board;board.baud=6000000;board.delayedBaud=921600;
        auto result=connect(board,921600,error);
        CHECK(result.connection && board.baud==921600 && board.targetQueries>=2);
    }
    {
        Board board;board.dropFirstVersion=true;
        auto result=connect(board,6000000,error);CHECK(result.connection && !switches(board));
    }
    puts("PASS: lost ACK from old firmware, delayed baud application and a partial/late first version request recover");
    {
        Board board;board.reject=true;
        auto result=connect(board,921600,error);
        CHECK(!result.connection && !error.empty() && board.baud==6000000 && switches(board)==1);
        CHECK(board.trace.back().second==janus::kCmdSetBaud && !board.active);
    }
    {
        Board board;board.ignoreSwitch=true;
        auto result=connect(board,921600,error);
        CHECK(!result.connection && !error.empty() && result.detectedBaud==6000000 && !board.active);
        CHECK(board.baud==6000000 && switches(board)==1);
        result=connect(board,6000000,error);CHECK(result.connection && error.empty());
    }
    for (int malformed=0;malformed<2;malformed++) {
        Board board;board.silent=!malformed;board.malformed=malformed!=0;
        auto result=connect(board,6000000,error);
        CHECK(!result.connection && !error.empty() && !switches(board) && !board.active);
    }
    {
        Board board;
        auto result=connect(board,115199,error);CHECK(!result.connection && !board.opens && !error.empty());
        result=connect(board,12500001,error);CHECK(!result.connection && !board.opens);
    }
    {
        unsigned calls=0;
        auto result=janus::openSerialAuto("busy",6000000,error,{1,1},
            [&](const std::string&,unsigned,std::string& failure)->janus::TransportPtr {
                ++calls;failure="access denied";return nullptr;
            });
        CHECK(!result.connection && calls==1 && error.find("access denied")!=std::string::npos);
    }
    {
        Board board;
        auto result=janus::openSerialAuto("unsupported target",10000000,error,{1,1},
            [&](const std::string&,unsigned baud,std::string& failure)->janus::TransportPtr {
                ++board.opens;
                if (baud==10000000) {failure="unsupported baud";return nullptr;}
                return std::make_unique<BaudTransport>(board,baud);
            });
        CHECK(!result.connection && board.opens==1 && board.trace.empty() && board.baud==6000000);
    }
    puts("PASS: NAK, ACK-without-switch, no reply, malformed reply, invalid target and unavailable COM never report connected");
    {
        Board board;board.firmware=0x119;board.lostConfirmOnce=true;
        auto result=connect(board,10000000,error);
        CHECK(result.connection && error.empty() && !board.trial && board.baud==10000000);
        CHECK(board.confirmations==2 && switches(board)==3);
    }
    {
        Board board;board.firmware=0x119;board.failTarget=true;
        auto result=connect(board,10000000,error);
        CHECK(!result.connection && result.recoveredBaud==6000000 && board.baud==6000000 && !board.trial);
        CHECK(!board.active && !error.empty() && switches(board)==1);
        result=connect(board,6000000,error);CHECK(result.connection && error.empty());
    }
    {
        Board board;board.firmware=0x119;board.failTarget=true;board.stuckTrial=true;
        auto result=connect(board,10000000,error);
        CHECK(!result.connection && !result.recoveredBaud && !error.empty() && board.baud==10000000);
    }
    {
        Board board;board.firmware=0x119;board.api=4;
        auto result=connect(board,10000000,error);
        CHECK(!result.connection && !switches(board) && board.baud==6000000);
    }
    {
        Board board;board.firmware=0x119;board.trial=true;board.previousBaud=1000000;
        board.rollbackAt=std::chrono::steady_clock::now()+std::chrono::seconds(1);
        auto result=connect(board,6000000,error);
        CHECK(result.connection && !board.trial && board.baud==6000000);
    }
    puts("PASS: API5 trial/confirm, idempotent ACK retry, automatic rollback, failed rollback and takeover of an abandoned trial");
}
