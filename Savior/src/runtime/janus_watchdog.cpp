#include "runtime/log_policy.h"
#include "janus_watchdog.h"
#include "config/config.h"
#include <atomic>
#include <mutex>
#include <algorithm>
#include "config_snapshot.h"
#include "mouse/janus_driver.h"
#include "mouse/device_operation.h"
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#include <iomanip>
extern std::mutex inputDeviceMutex;
extern std::shared_ptr<mouse_driver::JanusDriver> janusDriver;
extern std::shared_ptr<mouse_driver::IDriver> secondaryInputDriver;
extern std::atomic<bool> janusMouseAttempted,janusKeyboardAttempted;
void reconnectMouseDevice();void reconnectKeyboardDevice();
extern std::atomic<bool> shouldExit;
namespace runtime {
namespace {
using Clock=std::chrono::steady_clock;
struct Health { std::weak_ptr<mouse_driver::JanusDriver> previous; unsigned failures=0,retries=0,probes=0;int layout=-1; Clock::time_point next{}; };
void logHealth(unsigned role,const char* event,unsigned failures,const std::shared_ptr<mouse_driver::JanusDriver>& driver) {
    if(!runtime::diskLogsEnabled.load())return;
    try {
        std::filesystem::create_directories("logs");
        const std::filesystem::path path="logs/janus_connection.log";
        std::error_code ec;
        if(std::filesystem::file_size(path,ec)>2*1024*1024&&!ec){
            std::filesystem::remove("logs/janus_connection.previous.log",ec);
            std::filesystem::rename(path,"logs/janus_connection.previous.log",ec);
        }
        std::ofstream out(path,std::ios::app);
        const auto stamp=std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm utc{};gmtime_s(&utc,&stamp);
        out<<std::put_time(&utc,"%Y-%m-%dT%H:%M:%SZ")<<" role="<<(role?"keyboard":"mouse")
           <<" event="<<event<<" failures="<<failures;
        if(driver&&driver->connection()) {
            const auto d=driver->connection()->diag();
            out<<" tx="<<d.txFrames<<" rx="<<d.rxFrames<<" crc="<<d.crcErrors<<" dropped="<<d.dropped
               <<" busy="<<d.nakBusy<<" idle_ms="<<d.idleMs<<" board_fault="<<driver->boardFaultCode();
        }
        out<<'\n';
    }catch(...){}
}
}
void janusWatchdog() {
    std::array<Health,2> health;
    while(!shouldExit.load()) {
        for(unsigned role=0;role<2&&!shouldExit.load();++role) {
            auto cfg=runtime_config::read();
            if(!cfg||!cfg->janus_auto_reconnect)continue;
            const bool selected=role?cfg->secondary_box.enabled&&cfg->secondary_box.method=="JANUS":cfg->input_method=="JANUS";
            if(!selected || !(role?janusKeyboardAttempted.load():janusMouseAttempted.load())){health[role]={};continue;}
            auto& h=health[role];if(Clock::now()<h.next)continue;
            std::shared_ptr<mouse_driver::JanusDriver> driver;
            bool healthy=false;
            {
                std::unique_lock operation(mouse_driver::deviceOperationMutex(),std::try_to_lock);
                if(!operation.owns_lock())continue;
                {std::lock_guard lock(inputDeviceMutex);driver=role?std::dynamic_pointer_cast<mouse_driver::JanusDriver>(secondaryInputDriver):janusDriver;}
                if(driver && driver->endpointStale())continue; // Network changes require the new explicit address.
                if(h.previous.lock()!=driver){h.failures=0;h.retries=0;h.previous=driver;logHealth(role,"endpoint",0,driver);}
                janus::VersionInfo version;
                healthy=driver&&driver->isOpen()&&driver->connection()->queryVersion(version,250);
                if(healthy){const int layout=driver->connection()->gamepadLayout();
                    if(h.failures || layout!=h.layout || ++h.probes%5==0)driver->resubscribe();h.layout=layout;
                    driver->refreshUsbOutputState(100);
                } else if(driver && !h.failures)driver->invalidateInput();
            }
            h.next=Clock::now()+std::chrono::seconds(2);
            if(healthy){if(h.failures)logHealth(role,"recovered",h.failures,driver);h.failures=0;h.retries=0;continue;}
            ++h.failures;logHealth(role,"health_failed",h.failures,driver);
            if(h.failures<3)continue;
            // Recheck the endpoint identity after the probe; a manual operation may have replaced it.
            {std::lock_guard lock(inputDeviceMutex);
             const auto current=role?std::dynamic_pointer_cast<mouse_driver::JanusDriver>(secondaryInputDriver):janusDriver;
             if(current!=driver)continue;}
            logHealth(role,"reconnect",h.failures,driver);
            // These COM ports open exclusively. Release the watchdog's copy before
            // reconnectMouseDevice/reconnectKeyboardDevice drops the published driver.
            driver.reset();
            if(role)reconnectKeyboardDevice();else reconnectMouseDevice();
            h.next=Clock::now()+std::chrono::seconds(std::min(30u,2u<<std::min(4u,h.retries++)));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}
}
