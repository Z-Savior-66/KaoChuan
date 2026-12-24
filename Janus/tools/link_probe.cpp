// Live Janus host-library handshake/subscription test. Never injects input.
#include "janus/janus_connection.h"
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
int main(int argc,char**argv)
{
    std::string error;
    auto connection=janus::JanusConnection::openSerial(argc>1?argv[1]:"COM13",6000000,error);
    if(!connection){std::fprintf(stderr,"open failed: %s\n",error.c_str());return 1;}
    janus::VersionInfo version;
    if(!connection->queryVersion(version)){std::puts("version failed");return 1;}
    if(!connection->setAsyncSubscription(true)){std::puts("subscribe failed");return 1;}
    janus::Stats before{},after{};
    if(!connection->queryStats(before))return 1;
    unsigned replies=0;
    for(unsigned i=0;i<100;i++){
        if(connection->queryStats(after))replies++;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    auto diag=connection->diag();
    connection->setAsyncSubscription(false);
    bool passed=replies==100 && after.hidTicks>=before.hidTicks && after.usbEnum &&
                after.hostDevs==3 && diag.crcErrors==0 && diag.asyncButton>0;
    std::printf("{\"passed\":%s,\"fw\":%u,\"caps\":%u,\"stats_replies\":%u,\"async_button\":%llu,\"crc_errors\":%llu,\"usb_enum\":%u,\"host_devs\":%u}\n",
                passed?"true":"false",version.fwVer,version.caps,replies,
                static_cast<unsigned long long>(diag.asyncButton),static_cast<unsigned long long>(diag.crcErrors),
                after.usbEnum,after.hostDevs);
    return passed?0:1;
}
