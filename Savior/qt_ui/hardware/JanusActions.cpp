#include "hardware/JanusActions.h"
#include <QStringList>
#include <chrono>
#include <thread>
namespace {
QString zh(const char* s) { return QString::fromUtf8(s); }
using Result=HardwareActions::Result;
Result readStatus(mouse_driver::JanusDriver& driver,
                  const mouse_driver::JanusBoardSettings* expected = nullptr,bool waitForUsb=false) {
    janus::VersionInfo version;
    janus::ApiInfo api;
    janus::Stats stats;
    if (!driver.connection()->queryVersion(version, 500) ||
        !driver.queryApiVersion(api, 500) || !driver.connection()->queryStats(stats, 500))
        return {false, zh(u8"状态读取超时或回复无效，请检查硬件页选择的连接方式、端口和板子供电。")};
    // Mode ACK precedes USB re-enumeration. Wait on the worker, never the UI thread.
    if((waitForUsb || (expected && expected->mode==janus::kModeGamepad && api.mode==expected->mode)) && !stats.usbEnum && !stats.faultCode) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!stats.usbEnum && !stats.faultCode && std::chrono::steady_clock::now()<deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if(!driver.connection()->queryStats(stats,500))return {false,zh(u8"等待手柄 USB 枚举时板子状态读取失败；未继续保存。请检查控制连接和 USB 输出。")};
        }
    }
    const QString state = zh(u8"工作方式：%1\n允许手动输入：%2\n固件 %3.%4 · VID:PID %5:%6\n%7\nUSB %8 · 故障码 0x%9")
        .arg(api.mode == 2 ? zh(u8"手柄模式（XInput 兼容测试）") : api.mode == 1 ? zh(u8"原设备优先（原透传模式）") : zh(u8"性能优先（性能模式）"))
        .arg(QStringList{zh(u8"鼠标、键盘"),zh(u8"仅键盘"),zh(u8"仅鼠标"),zh(u8"鼠标、键盘均关闭")}.value(stats.passMode,zh(u8"未知")))
        .arg(version.fwVer >> 8).arg(version.fwVer & 255, 2, 16, QLatin1Char('0'))
        .arg(version.vid, 4, 16, QLatin1Char('0')).arg(version.pid, 4, 16, QLatin1Char('0'))
        .arg(api.mode==2 ? zh(u8"手柄服务节拍：1ms；实际主机轮询待实机核对") : api.mode==1 ? zh(u8"上报节奏：跟随原设备；性能上报档位在此模式下不生效") : zh(u8"性能上报档位：")+
             QStringList{QStringLiteral("1K"),QStringLiteral("2K"),QStringLiteral("4K"),QStringLiteral("8K")}.value(stats.rate, QStringLiteral("?")))
        .arg(stats.usbEnum ? zh(u8"已枚举") : zh(u8"未枚举／重新连接中"))
        .arg(stats.faultCode, 2, 16, QLatin1Char('0'));
    if (expected && (api.mode != expected->mode || stats.passMode != expected->pass_mode ||
                     (api.mode!=janus::kModeGamepad && stats.rate != expected->rate)))
        return {false, zh(u8"命令已确认，但读取的工作模式／手动输入开关／性能上报档位与设置不一致，请重新读取状态。"), state};
    if(api.mode==janus::kModeGamepad && !stats.usbEnum)
        return {false,zh(u8"手柄模式命令已收到，但板子 USB 未完成枚举。若 Windows 报代码 43 / 请求设备描述符失败，请检查 USB 输出连接及固件的描述符与控制传输；按键映射不能修复枚举错误。本次未确认手柄可用。"),state};
    if(waitForUsb && !stats.usbEnum)return {false,zh(u8"工作模式已读取，但 USB 尚未完成枚举，请检查输出连接后刷新。"),state};
    return {stats.faultCode == 0, state, state};
}

}

QString janusIpv4Text(const std::array<uint8_t,4>& a) {
    return QStringLiteral("%1.%2.%3.%4").arg(a[0]).arg(a[1]).arg(a[2]).arg(a[3]);
}

bool parseJanusNetworkFields(const QString& ip,const QString& gateway,const QString& mask,int port,
                            janus::NetworkConfig& config,QString& error) {
    const auto parse=[](const QString& text,std::array<uint8_t,4>& out) {
        const auto parts=text.trimmed().split(QLatin1Char('.'));
        if(parts.size()!=4)return false;
        for(int i=0;i<4;i++) {
            if(parts[i].isEmpty())return false;
            for(auto c:parts[i])if(c<QLatin1Char('0') || c>QLatin1Char('9'))return false;
            bool ok=false;const auto value=parts[i].toUInt(&ok);
            if(!ok || value>255)return false;
            out[i]=static_cast<uint8_t>(value);
        }
        return true;
    };
    janus::NetworkConfig next;
    if(!parse(ip,next.ip) || !parse(gateway.trimmed().isEmpty()?QStringLiteral("0.0.0.0"):gateway,next.gateway) || !parse(mask,next.mask)) {
        error=zh(u8"IP、网关和子网掩码请填写四段 IPv4 地址，例如 192.168.31.200；不使用网关可填 0.0.0.0。");return false;
    }
    if(port<1 || port>65535){error=zh(u8"UDP 端口必须在 1～65535 之间。");return false;}
    next.port=static_cast<uint16_t>(port);
    if(!janus::validNetworkConfig(next)) {
        error=zh(u8"网络参数不合法：IP 不能是回环、组播、网络或广播地址；掩码须为连续的 /1～/30；网关可为 0.0.0.0，或同网段内另一台主机的地址。");return false;
    }
    config=next;error.clear();return true;
}

HardwareActions::Result performJanusNetworkOperation(mouse_driver::JanusDriver& driver,
    const janus::NetworkConfig& desired,int operation,JanusNetworkProbe probe) {
    using Result=HardwareActions::Result;
    if(!driver.isOpen())return {false,zh(u8"请先在硬件页通过串口或盒子当前网络地址连接 Janus。首次配置网络可使用串口。")};
    janus::ApiInfo api;
    if(!driver.queryApiVersion(api,500))return {false,zh(u8"无法确认板子固件能力，请检查当前控制连接。")};
    if(api.api<4)return {false,zh(u8"此固件没有网络配置读取接口。请统一升级到 v1.16 或更新版本后使用本页；本次没有修改盒子网络。")};
    janus::NetworkConfig current;
    if(!driver.queryNetwork(current))return {false,zh(u8"读取盒子网络配置失败，本次没有修改参数。")};
    const auto stateText=[](const janus::NetworkConfig& c) {
        return zh(u8"盒子 IP %1 · UDP %2\n网关 %3 · 掩码 %4\n网络栈：%5；网线链路：%6")
            .arg(janusIpv4Text(c.ip)).arg(c.port).arg(janusIpv4Text(c.gateway)).arg(janusIpv4Text(c.mask))
            .arg((c.flags&1) ? zh(u8"就绪") : zh(u8"未就绪"))
            .arg(!(c.flags&1) ? zh(u8"未知（网络栈未就绪）") : (c.flags&2) ? zh(u8"已连接") : zh(u8"未检测到链路"));
    };
    if(operation==0){Result r{true,stateText(current)};r.network=current;return r;}
    if(operation!=1 && operation!=2)return {false,zh(u8"无效的网络操作。")};
    if(!janus::validNetworkConfig(desired))return {false,zh(u8"网络参数不合法，本次未发送设置命令。")};
    std::unique_ptr<janus::JanusConnection> replacement;
    janus::JanusConnection* target=driver.connection();
    const bool changed=!janus::sameNetworkConfig(current,desired) || !(current.flags&1);
    const bool reconnect=changed && driver.usesUdp();
    if(changed) {
        const auto write=driver.setNetwork(desired);
        if(write==mouse_driver::JanusDriver::NetworkWrite::Rejected)
            return {false,zh(u8"板子拒绝了网络设置，未继续保存。请核对地址、掩码、网关和端口。")};
        if(reconnect) {
            // Old socket can remain allocated for in-flight callers, but is no longer a usable endpoint.
            driver.markEndpointStale();
            if(!probe)probe=[](const janus::NetworkConfig& config) {
                std::string error;
                return janus::JanusConnection::openUdp(janusIpv4Text(config.ip).toStdString(),config.port,error);
            };
            replacement=probe(desired);target=replacement.get();
        }
    }
    const auto read=[](janus::JanusConnection* conn,janus::NetworkConfig& config) {
        if(!conn)return false;
        janus::Frame reply;
        return conn->request(janus::kCmdGetNetwork,true,{},janus::kRespNetwork,reply,250) &&
               janus::parseNetworkConfig(reply,config);
    };
    bool confirmed=false;
    for(int attempt=0;attempt<4;attempt++) {
        if(read(target,current) && janus::sameNetworkConfig(current,desired)){confirmed=true;break;}
        if(attempt<3)std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    Result result;
    result.reconnectRequired=reconnect;
    if(!confirmed) {
        result.message=zh(u8"网络修改结果尚未确认，未发送保存命令。盒子可能已切换到 %1:%2；请用串口读取，或在硬件页改用新地址重新连接。").arg(janusIpv4Text(desired.ip)).arg(desired.port);
        return result;
    }
    result.network=current;
    if(!(current.flags&1)) {
        result.message=zh(u8"已读到新参数，但盒子网络栈未就绪，未继续保存。请检查板子状态后重试。");return result;
    }
    if(operation==2) {
        janus::Frame reply;janus::Stats stats;
        if(!target->request(janus::kCmdSaveConfig,true,{},janus::kRespAck,reply,700) || reply.cmd!=janus::kRespAck) {
            result.message=zh(u8"新网络参数已核对，但保存请求未获确认，不能确认掉电保存成功。");return result;
        }
        if(!read(target,current) || !janus::sameNetworkConfig(current,desired) ||
           !target->queryStats(stats,500) || stats.faultCode) {
            result.message=zh(u8"保存请求已确认，但后续状态检查失败，不能确认保存结果。");return result;
        }
        result.network=current;
    }
    result.ok=true;
    result.message=(changed ? zh(u8"新网络参数已应用并读取核对。") : zh(u8"参数与盒子当前配置相同，无需重新配置网络。"))+
        (operation==2 ? zh(u8"保存请求已确认，保存的是板子当前全部配置；掉电保存仍需重启核对。") : zh(u8"尚未保存，重启后可能恢复原配置。"));
    if(reconnect)result.message+=zh(u8"原网络连接已失效；点击「填入硬件页并切换到网络连接」，再点击连接。");
    return result;
}

HardwareActions::Result performJanusOperation(mouse_driver::JanusDriver& driver,
    const mouse_driver::JanusBoardSettings& settings, int operation) {
    if(!driver.isOpen())return {false,QString::fromUtf8(u8"Janus 未连接，请先到硬件页连接。")};
        if(operation==4){
            janus::ApiInfo api;if(!driver.queryApiVersion(api,500))return {false,zh(u8"无法读取板子当前模式，本次没有切换。")};
            const unsigned target=api.mode==janus::kModeGamepad?0:janus::kModeGamepad;
            if(target==janus::kModeGamepad){
                if(!gp_valid(settings.gamepad.data(),GP_CONFIG_BYTES))return {false,zh(u8"手柄映射无效，未切换工作模式。")};
                if(api.api<gp_required_api(settings.gamepad.data()))return {false,zh(u8"当前固件不支持此手柄映射，请先手动更新 API %1 或更新的固件。").arg(gp_required_api(settings.gamepad.data()))};
                janus::GamepadConfig verified{};
                if(!driver.setGamepad(settings.gamepad) || !driver.queryGamepad(verified) || verified!=settings.gamepad)return {false,zh(u8"手柄映射未读取核对成功，未切换模式。")};
            }
            if(!driver.setMode(target))return {false,zh(u8"模式切换命令未获确认，请重新读取状态。")};
            auto result=readStatus(driver,nullptr,true);
            if(!driver.queryApiVersion(api,500) || api.mode!=target){result.ok=false;result.message=zh(u8"板子模式尚未核对成功，请刷新状态。");return result;}
            result.boardMode=target;
            if(result.ok)result.message=(target==janus::kModeGamepad?zh(u8"已切换为手柄模式。"):zh(u8"已切换为性能模式。"))+zh(u8"保留其他参数，未写入 Flash。");
            return result;
        }
        if(operation==0) {
            auto result=readStatus(driver);
            if(result.ok)result.message=zh(u8"读取成功，已更新板子当前状态；待应用设置保持不变。");
            return result;
        }
        if(operation==3) {
            const bool ok=driver.panicNow();
            return Result{ok,ok ? zh(u8"板子已确认释放注入。") : zh(u8"释放注入请求未获确认，请检查连接后重试。")};
        }
        if(settings.mode==janus::kModeGamepad && gp_required_api(settings.gamepad.data())>=8){
            janus::ApiInfo api;
            if(!driver.queryApiVersion(api,500))return {false,zh(u8"无法读取固件能力，本次没有应用或保存手柄映射。")};
            if(api.api<gp_required_api(settings.gamepad.data()))return {false,zh(u8"当前固件不支持此映射或响应范围。请先手动刷入 API %1 或更新的固件，再应用；本次未改动板子配置。").arg(gp_required_api(settings.gamepad.data()))};
        }
        uint8_t failed=0;
        if(!mouse_driver::applyBoardSettings(driver,settings,&failed))
            return Result{false,zh(u8"设置命令 0x%1 未获确认（超时或被拒绝），已停止后续设置，也未保存到 Flash；此前确认的设置可能已经生效。请检查连接／固件后重试。")
                .arg(failed,2,16,QLatin1Char('0'))};
        // Verify readable fields before making the irreversible Flash write.
        auto result=readStatus(driver,&settings);
        if(!result.ok){result.message=zh(u8"设置命令已确认，但状态校验未通过；未保存到 Flash。")+result.message;return result;}
        if(operation==2) {
            if(!driver.saveConfig())return Result{false,zh(u8"参数已应用，但保存请求未获确认，不能确认掉电保存成功。")};
            result=readStatus(driver,&settings);
            if(!result.ok){result.message=zh(u8"保存请求已确认，但后续状态检查失败，不能确认保存结果。")+result.message;return result;}
            result.message=zh(u8"参数已应用，保存请求已确认；掉电保存仍需重启后核对。");
        } else result.message=zh(u8"参数命令均已确认，工作模式／手动输入开关／性能上报档位已读取核对。");
        return result;
}
