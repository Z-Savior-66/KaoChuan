#include "JanusNetBridge.h"
#include "mouse/janus_driver.h"
#include "janus/kmnet_protocol.h"
#include "janus/janus_serial.h"
#include <QUdpSocket>
#include <QHostAddress>
#include <QElapsedTimer>
#include <QMetaObject>
#include <algorithm>
#include <array>
#include <bitset>
#include <mutex>
#include <windows.h>
#pragma comment(lib,"advapi32.lib")
extern std::mutex inputDeviceMutex;
extern std::shared_ptr<mouse_driver::JanusDriver> janusDriver;
namespace {
std::vector<std::string> ports(){
    std::vector<std::string> result;HKEY key{};
    if(RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"HARDWARE\\DEVICEMAP\\SERIALCOMM",0,KEY_READ,&key)!=ERROR_SUCCESS)return result;
    for(DWORD n=0;;n++){
        wchar_t name[256],data[256];DWORD names=256,size=sizeof(data),type=0;
        const auto code=RegEnumValueW(key,n,name,&names,nullptr,&type,reinterpret_cast<BYTE*>(data),&size);
        if(code==ERROR_NO_MORE_ITEMS)break;
        if(code==ERROR_SUCCESS && type==REG_SZ && size>=sizeof(wchar_t)){
            data[255]=0;auto p=QString::fromWCharArray(data);if(p.startsWith(QStringLiteral("COM")))result.push_back(p.toStdString());
        }
    }
    RegCloseKey(key);std::sort(result.begin(),result.end());result.erase(std::unique(result.begin(),result.end()),result.end());return result;
}
bool command(janus::JanusConnection* c,uint8_t cmd,const std::vector<uint8_t>& p){
    janus::Frame reply;return c && c->request(cmd,true,p,janus::kRespAck,reply,150) && reply.cmd==janus::kRespAck;
}
}
JanusNetBridge::~JanusNetBridge(){stop();}
void JanusNetBridge::post(const QString& s){QMetaObject::invokeMethod(this,[this,s]{emit statusChanged(s);},Qt::QueuedConnection);}
void JanusNetBridge::stop(){if(worker_.joinable()){worker_.request_stop();worker_.join();}emit statusChanged(QString::fromUtf8(u8"KMBOX NET 映射已停止。"));}
bool JanusNetBridge::start(const QString& address,unsigned port,const QString& text){
    bool ok=false;const auto uuid=text.toUInt(&ok,16);
    if(!ok || text.size()!=8 || !port || port>65535 || QHostAddress(address).protocol()!=QAbstractSocket::IPv4Protocol)return false;
    stop();worker_=std::jthread([this,address,port,uuid](std::stop_token s){run(s,address,port,uuid);});return true;
}
void JanusNetBridge::run(std::stop_token stop,QString address,unsigned port,uint32_t uuid){
    QUdpSocket socket;
    if(!socket.bind(QHostAddress(address),static_cast<quint16>(port),QUdpSocket::DontShareAddress)){post(QString::fromUtf8(u8"NET 监听失败：")+socket.errorString());return;}
    std::shared_ptr<mouse_driver::JanusDriver> driver;QHostAddress peer;quint16 peerPort=0,monitorPort=0;
    QByteArray previous,previousReply;uint32_t previousSequence=0;bool sequenceValid=false,active=false;
    std::bitset<256> masked;uint8_t maskedButtons=0,maskedAxes=0;QElapsedTimer clock;clock.start();qint64 health=0,lastPacket=0,lastMonitor=0,lastStatus=-1000;uint64_t accepted=0,rejected=0;
    unsigned healthFailures=0;QString lastError;
    const auto release=[&](bool clearInjection=true) -> bool {
        if(clearInjection)active=false;if(!driver || !driver->isOpen())return false;
        QElapsedTimer deadline;deadline.start();
        const auto send=[&](uint8_t cmd,const std::vector<uint8_t>& p){
            return deadline.elapsed()<500 && command(driver->connection(),cmd,p);
        };
        bool ok=!clearInjection || (driver->mouseFrameAcknowledged(0,0,0,0) && send(janus::kCmdKeyAbs,std::vector<uint8_t>(7,0)));
        for(unsigned k=0;k<256 && ok;k++)if(masked[k]){
            ok=send(janus::kCmdMaskKey,{static_cast<uint8_t>(k),0});if(ok)masked[k]=false;
        }
        for(uint8_t b=1;b<=5 && ok;b++)if(maskedButtons&(1u<<(b-1))){
            ok=send(janus::kCmdMaskButton,{b,0});if(ok)maskedButtons&=~(1u<<(b-1));
        }
        for(uint8_t a=0;a<3 && ok;a++)if(maskedAxes&(1u<<a)){
            ok=send(janus::kCmdMaskAxis,{static_cast<uint8_t>(a==2?8:a),0});if(ok)maskedAxes&=~(1u<<a);
        }
        return ok;
    };
    post(QString::fromUtf8(u8"NET 已监听 %1:%2，自动寻找 Janus 串口及波特率…").arg(address).arg(port));
    while(!stop.stop_requested()){
        if(!driver || !driver->isOpen()){
            {std::lock_guard<std::mutex> lock(inputDeviceMutex);if(janusDriver && janusDriver->isOpen() && !janusDriver->usesUdp())driver=janusDriver;}
            if(!driver || !driver->isOpen()){
                auto found=janus::discoverSerial(ports(),stop);
                if(found.connection){
                    auto candidate=mouse_driver::JanusDriver::openVerified(std::move(found.connection),false,{});
                    if(candidate && candidate->isOpen()){
                        driver=std::move(candidate);post(QString::fromUtf8(u8"NET %1:%2 · UUID %3 · 已自动连接 %4 @ %5")
                            .arg(address).arg(port).arg(uuid,8,16,QLatin1Char('0')).arg(QString::fromStdString(found.port)).arg(found.baud));
                        std::lock_guard<std::mutex> lock(inputDeviceMutex);if(!janusDriver || !janusDriver->isOpen())janusDriver=driver;
                    }
                }
            }
            if(!driver || !driver->isOpen()){socket.waitForReadyRead(200);while(socket.hasPendingDatagrams()){QByteArray discard(1041,0);socket.readDatagram(discard.data(),discard.size());}continue;}
            post(QString::fromUtf8(u8"NET %1:%2 · UUID %3 · Janus %4 已就绪")
                .arg(address).arg(port).arg(uuid,8,16,QLatin1Char('0')).arg(QString::fromUtf8(driver->connection()->endpointName())));
            if(masked.any() || maskedButtons || maskedAxes)release();
            health=clock.elapsed();healthFailures=0;peerPort=monitorPort=0;sequenceValid=false;
        }
        // Any verified command renews the board's idle-injection lease. Keep
        // this below its default 500 ms timeout so a held key is not released.
        if(clock.elapsed()-health>100){
            janus::VersionInfo v;health=clock.elapsed();if(driver->connection()->queryVersion(v,150))healthFailures=0;
            else if(++healthFailures>=3){
                release();driver->markEndpointStale();driver.reset();post(QString::fromUtf8(u8"Janus 串口失联，重新自动寻找…"));continue;
            }
        }
        socket.waitForReadyRead(4);
        for(unsigned budget=0;budget<32 && socket.hasPendingDatagrams() && !stop.stop_requested();budget++){
            QHostAddress sender;quint16 senderPort=0;QByteArray bytes(1041,0);auto size=socket.readDatagram(bytes.data(),bytes.size(),&sender,&senderPort);bytes.resize(static_cast<int>(std::max<qint64>(0,size)));
            const auto raw=std::span(reinterpret_cast<const uint8_t*>(bytes.constData()),static_cast<size_t>(bytes.size()));auto decoded=janus::decodeKmNet(raw,uuid);
            if(!decoded.valid){
                rejected++;
                lastError=QString::fromUtf8(u8"拒绝 NET 指令 0x%1，长度 %2；请核对客户端协议。")
                    .arg(decoded.command,8,16,QLatin1Char('0')).arg(bytes.size());
                if(decoded.command && peerPort==senderPort && peer==sender && bytes.size()>=16){
                    auto failure=bytes.left(16);for(int n=12;n<16;n++)failure[n]=0;
                    socket.writeDatagram(failure,sender,senderPort);
                }
                continue;
            }
            if(decoded.command==0xaf3c2828u &&
                (!sequenceValid || peer!=sender || peerPort!=senderPort || bytes!=previous)){
                if(active || masked.any() || maskedButtons || maskedAxes)release();peer=sender;peerPort=senderPort;monitorPort=0;sequenceValid=false;
            }
            if(peerPort && (peer!=sender || peerPort!=senderPort)){rejected++;continue;}
            if(!peerPort){if(decoded.command!=0xaf3c2828u){rejected++;continue;}peer=sender;peerPort=senderPort;}
            if(sequenceValid && decoded.sequence==previousSequence){if(bytes==previous)socket.writeDatagram(previousReply,peer,peerPort);else rejected++;continue;}
            if(sequenceValid && static_cast<int32_t>(decoded.sequence-previousSequence)<0){rejected++;continue;}
            bool ok=true;
            if(decoded.command==0x23344343u && decoded.random==0){ok=release(false);}
            else for(const auto& c:decoded.commands){
                const bool forwarded=c.command==janus::kCmdMouseRawFrame
                    ? driver->mouseFrameAcknowledged(c.payload[0],static_cast<int16_t>(janus::getU16(c.payload.data()+1)),
                        static_cast<int16_t>(janus::getU16(c.payload.data()+3)),static_cast<int8_t>(c.payload[5]))
                    : command(driver->connection(),c.command,c.payload);
                if(!forwarded){ok=false;lastError=QString::fromUtf8(u8"Janus 未确认 NET 指令 0x%1，未向客户端报告成功。")
                    .arg(decoded.command,8,16,QLatin1Char('0'));break;}
                if(c.command==janus::kCmdMaskKey)masked[c.payload[0]]=c.payload[1]!=0;
                if(c.command==janus::kCmdMaskButton){const auto bit=uint8_t(1u<<(c.payload[0]-1));maskedButtons=c.payload[1]?maskedButtons|bit:maskedButtons&~bit;}
                if(c.command==janus::kCmdMaskAxis){const auto bit=uint8_t(1u<<(c.payload[0]==8?2:c.payload[0]));maskedAxes=c.payload[1]?maskedAxes|bit:maskedAxes&~bit;}}
            if(decoded.command==0x27388020u){
                const auto cookie=decoded.random>>16;
                if(cookie!=0 && cookie!=0xAA55u)ok=false;else monitorPort=static_cast<quint16>(decoded.random);
            }
            QByteArray reply=bytes.left(16);
            if(!ok){for(int i=12;i<16;i++)reply[i]=0;rejected++;release();}else {accepted++;if(!decoded.commands.empty())active=true;}
            socket.writeDatagram(reply,peer,peerPort);previous=bytes;previousReply=reply;previousSequence=decoded.sequence;sequenceValid=true;lastPacket=clock.elapsed();
        }
        if(clock.elapsed()-lastStatus>=1000 && (accepted || rejected)){
            post(QString::fromUtf8(u8"NET %1:%2 · 已确认 %3，拒绝/失败 %4。%5")
                .arg(address).arg(port).arg(accepted).arg(rejected).arg(lastError));lastStatus=clock.elapsed();
        }
        if(peerPort && !active && !monitorPort && clock.elapsed()-lastPacket>5000){peerPort=monitorPort=0;sequenceValid=false;}
        if(peerPort && monitorPort && clock.elapsed()-lastMonitor>=4 && driver->connection()->pushValid()){
            QByteArray report(20,0);report[0]=1;report[1]=static_cast<char>(driver->connection()->realButtonMask());report[8]=2;report[9]=static_cast<char>(driver->connection()->realKbdMod());
            uint8_t keys[6];driver->connection()->realKbdKeys(keys);for(int i=0;i<6;i++)report[10+i]=static_cast<char>(keys[i]);socket.writeDatagram(report,peer,monitorPort);lastMonitor=clock.elapsed();
        }
    }
    if(active || masked.any() || maskedButtons || maskedAxes)release();
    post(QString::fromUtf8(u8"NET 已停止：已确认转发 %1，拒绝 %2。").arg(accepted).arg(rejected));
}
