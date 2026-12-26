#include "mouse/am_trigger.h"
#include "runtime/auto_flash_rules.h"
#include "capture/capture_destination.h"
#include "config/config.h"
#include <fstream>
#include <chrono>
#include <iostream>
#include <stdexcept>

void require(bool ok,const char* message) { if(!ok) throw std::runtime_error(message); }

void reactionTests() {
    for (const auto mode : {boss::AmFireMode::SmartClick,boss::AmFireMode::Burst,
                            boss::AmFireMode::Continuous,boss::AmFireMode::SmartContinuous}) {
        boss::AmTriggerFsm fire; fire.configure(mode,20);
        const auto tick=[&](int now,bool hit=true,bool ready=true,int reaction=50) {
            return fire.tick({hit,ready,7,now,hit},false,0,20,100,0,0,0,0,0,0,reaction);
        };
        for(int ms=0;ms<50;++ms) {
            const auto act=tick(ms);
            require(!act.press_left&&!act.prepare_fire&&!fire.started(),"reaction cannot fire or prepare before its deadline");
            require(fire.phase()==boss::TriggerPhase::Delay,"reaction exposes waiting phase");
        }
        require(tick(50).press_left,"every mode fires at independent reaction deadline");
        if(mode==boss::AmFireMode::SmartClick||mode==boss::AmFireMode::Burst) {
            require(tick(70).release_left,"click keeps configured duration");
            tick(170);
            require(tick(171).press_left,"later clicks do not repeat first-shot reaction");
        } else if (mode==boss::AmFireMode::Continuous) {
            fire.confirmPress(50);
            require(tick(70).release_left&&!tick(500).press_left,
                    "ordinary continuous uses its duration without another press");
        } else {
            require(!tick(500,false).release_left&&fire.pressed(),"reaction does not disturb established sustained fire");
        }
        fire.reset();tick(1000);tick(1020,false);
        require(!tick(1100).press_left&&!tick(1149).press_left&&tick(1150).press_left,"leaving the zone cancels pending reaction");
        fire.reset();tick(2000);tick(2020,true,false);
        require(!tick(2100).press_left&&tick(2150).press_left,"scope/prerequisite interruption restarts reaction");
        fire.reset();tick(3000);tick(3020,true,true,100);
        require(!tick(3070,true,true,100).press_left&&tick(3120,true,true,100).press_left,"editing pending reaction restarts with new setting");
        fire.reset();require(tick(4000,true,true,0).press_left,"zero reaction preserves immediate fire");
    }
    boss::AmTriggerFsm fire;fire.configure(boss::AmFireMode::SmartClick,20);
    const auto tick=[&](int now){return fire.tick({true,true,7,now,true,true},false,30,20,100,0,0,0,0,20,0,50);};
    require(!tick(100).prepare_fire&&!tick(149).press_left,"reaction precedes scope/start/stop preparation");
    const auto prepared=tick(150);require(prepared.prepare_fire&&!prepared.press_left,"stop preparation starts after reaction");
    require(!tick(179).press_left&&tick(180).press_left,"scoped starting wait remains separate and additive");
}

std::time_t localTime(int year,int month,int day,int hour,int minute,int second) {
    std::tm value{};value.tm_year=year-1900;value.tm_mon=month-1;value.tm_mday=day;
    value.tm_hour=hour;value.tm_min=minute;value.tm_sec=second;value.tm_isdst=-1;
    return std::mktime(&value);
}

void dateTests() {
    using AutoCapture::captureDirectory;
    const auto before=localTime(2026,12,31,23,59,59),after=localTime(2027,1,1,0,0,0);
    const auto root=std::filesystem::u8path(u8"截图");
    require(captureDirectory(u8"截图",u8"profiles/中文方案.ini",true,true,before)==root/std::filesystem::u8path(u8"中文方案")/"2026-12-31","date folder composes with Unicode profile");
    require(captureDirectory(u8"截图",u8"profiles/中文方案.ini",true,true,after).filename()=="2027-01-01","date changes at local midnight and year boundary");
    require(captureDirectory("out","game.ini",false,true,before)==std::filesystem::path("out/2026-12-31"),"date works without profile folder");
    require(captureDirectory("out","game.ini",true,false,before)==std::filesystem::path("out/game"),"date can be disabled independently");
    require(captureDirectory("out","game.ini",false,false,before)==std::filesystem::path("out"),"both folder options can be disabled");
}

void flashTests() {
    bool latched=false;int64_t last=0;
    const auto step=[&](bool satisfied,bool known,int64_t now,int cooldown){return runtime::advanceAutoFlashLatch(satisfied,known,now,last,latched,cooldown);};
    require(step(true,true,1000,800),"initial flash qualifies");
    require(!step(true,true,3000,800),"persistent qualification does not repeat");
    step(false,true,3100,800);require(step(true,true,3101,800),"exit and re-entry rearm a cooled flash");
    step(false,true,3200,800);
    require(!step(true,true,3900,800)&&step(true,true,3901,800),"configured cooldown respects exact boundary");
    require(!step(false,false,4000,0)&&latched,"unknown distance never rearms");
    step(false,true,4001,0);require(step(true,true,4001,0),"zero cooldown permits immediate re-entry");
}

void configTests(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    const auto file=directory/"feature-roundtrip.ini";
    Config saved;saved.hotkeys.resize(1);saved.hotkeys[0].trigger_reaction_delay_ms=85;
    saved.hotkeys[0].secondary_trigger_custom=true;saved.hotkeys[0].secondary_trigger.trigger_reaction_delay_ms=170;
    saved.auto_flash_press_ms=175;saved.auto_flash_cooldown_ms=1234;saved.auto_capture_date_subdir=false;
    require(saved.saveConfig(file.string()),"new settings save");Config loaded;require(loaded.loadConfig(file.string()),"new settings reload");
    require(loaded.hotkeys[0].trigger_reaction_delay_ms==85&&loaded.hotkeys[0].secondary_trigger.trigger_reaction_delay_ms==170,"both trigger banks preserve independent reaction");
    require(loaded.auto_flash_press_ms==175&&loaded.auto_flash_cooldown_ms==1234&&!loaded.auto_capture_date_subdir,"flash timings and daily folder option round-trip");
    const auto fresh=directory/("fresh-default-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+".ini");
    require(loaded.loadConfig(fresh.string()),"creating a new profile through the public loader");
    require(loaded.auto_flash_press_ms==40&&loaded.auto_flash_cooldown_ms==250&&loaded.auto_capture_date_subdir,"creating defaults resets new options from the previous profile");
    const auto legacy=directory/"legacy.ini";{std::ofstream out(legacy);out<<"[hotkey.0]\ntrigger_enabled = true\n";}
    Config defaults;require(defaults.loadConfig(legacy.string()),"legacy configuration loads");
    require(defaults.auto_capture_date_subdir&&defaults.auto_flash_press_ms==40&&defaults.auto_flash_cooldown_ms==250,"legacy profiles get compatible timings and daily folders");
    require(defaults.hotkeys.empty()||defaults.hotkeys[0].trigger_reaction_delay_ms==0,"legacy reaction is disabled");
    const auto invalid=directory/"invalid.ini";{std::ofstream out(invalid);out<<"auto_flash_press_ms = -4\nauto_flash_cooldown_ms = 999999\n";}
    require(defaults.loadConfig(invalid.string())&&defaults.auto_flash_press_ms==1&&defaults.auto_flash_cooldown_ms==60000,"timings clamp invalid inputs");
}

int main(int argc,char** argv) {
    try {reactionTests();dateTests();flashTests();configTests(argc>1?argv[1]:"fixtures");}
    catch(const std::exception& error) {std::cerr<<"FAIL: "<<error.what()<<'\n';return 1;}
    std::cout<<"PASS reaction modes/reset/stop timing, midnight folders, flash cooldown and config compatibility\n";
}
