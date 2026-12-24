#pragma once
#include "hardware/HardwareActions.h"
#include "mouse/janus_driver.h"

// 0 read / 1 apply / 2 apply and save / 3 release injection / 4 toggle gamepad/performance.
HardwareActions::Result performJanusOperation(mouse_driver::JanusDriver& driver,
    const mouse_driver::JanusBoardSettings& settings, int operation);

QString janusIpv4Text(const std::array<uint8_t,4>& address);
bool parseJanusNetworkFields(const QString& ip,const QString& gateway,const QString& mask,int port,
                            janus::NetworkConfig& config,QString& error);
using JanusNetworkProbe=std::function<std::unique_ptr<janus::JanusConnection>(const janus::NetworkConfig&)>;
// 0 read / 1 apply / 2 apply then verify and save current board configuration.
HardwareActions::Result performJanusNetworkOperation(mouse_driver::JanusDriver& driver,
    const janus::NetworkConfig& desired,int operation,JanusNetworkProbe probe={});
