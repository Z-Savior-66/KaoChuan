#pragma once
#include "capture/capture_destination.h"
void featureBatchPersistence(){
    const auto path=std::filesystem::temp_directory_path()/"apotheosis-feature-batch-regression.ini";
    Config c;HotkeyProfile hk;hk.ctl_regions_enabled=true;hk.ctl_regions={{.5,.9,0,1}};
    hk.ctl_region_switch_delay_ms=350;hk.ctl_region_switch_speed_percent=42.5;
    hk.aim_classes={{0,.5f,.5f,0,.5f,.5f},{1,.5f,.5f,0,.5f,.5f}};
    hk.aim_classes[0].regions_override=true;hk.aim_classes[0].regions_enabled=true;hk.aim_classes[0].regions={{.5,.5,0,1}};
    hk.ctl_region_class_mode=true;hk.ctl_region_head_class=0;hk.ctl_region_body_class=1;hk.aim_classes[1].regions_override=true;hk.aim_classes[1].regions_enabled=true;hk.aim_classes[1].regions=hk.ctl_regions;
    c.hotkeys={hk};c.class_filters={{0,"head",ClassBucket::Aim},{1,"body",ClassBucket::Aim}};
    c.lua_enabled=true;c.lua_scripts={{"a",u8"中文 A","-- A\n"},{"b",u8"中文 B","-- B\n"}};c.lua_active_script="b";c.lua_script="stale";
    c.auto_capture_excluded_classes={0,3,12};c.auto_capture_profile_subdir=true;c.show_deadzone=c.show_percent_deadzone=true;c.janus_baudrate=10000000;
    require(c.saveConfig(path.string()),"new features save");Config loaded;require(loaded.loadConfig(path.string()),"new features reload");
    require(loaded.lua_scripts.size()==2&&loaded.lua_active_script=="b"&&loaded.lua_script=="-- B\n"&&loaded.lua_scripts[0].name==u8"中文 A","Lua library preserves names, sources and one active selection");
    require(loaded.auto_capture_excluded_classes==c.auto_capture_excluded_classes&&loaded.auto_capture_profile_subdir&&loaded.show_deadzone&&loaded.show_percent_deadzone,"capture exclusions, scheme folder and preview flags persist");
    require(loaded.hotkeys[0].ctl_region_class_mode&&loaded.hotkeys[0].ctl_region_head_class==0&&loaded.hotkeys[0].ctl_region_body_class==1,"head/body role selections persist independently");
    require(loaded.hotkeys[0].ctl_region_switch_delay_ms==350&&loaded.hotkeys[0].ctl_region_switch_speed_percent==42.5,"region timing persists");
    auto cc=runtime::aim_loop::toControllerConfig(runtime::aim_loop::flattenProfile(loaded.hotkeys[0],640,loaded.class_filters,loaded));
    cc.fovWidth=cc.fovHeight=640;cc.aimPoint.regionSwitchDelayMs=0;
    require(cc.classAimPoints[0].regionsOverride&&cc.classAimPoints[0].regions[0].radius==0&&cc.classAimPoints[1].regionsOverride,"class overrides and fixed centers compile into controller");
    for(int id:{0,1}){RecoveredAimController ctl;ctl.setConfig(cc,{});ControlInput in;in.cross={320,320};in.dtSec=.01;in.frameIndex=1;in.candidates={{{200,200,100,200},id,.95}};
        const auto out=ctl.update(in);require(out.hasTarget&&out.anchor.x==250&&out.anchor.y==(id==0?300:220),"head uses its own center while body inherits upper-body region");}
    auto unmapped=loaded.hotkeys[0];unmapped.ctl_region_head_class=unmapped.ctl_region_body_class=-1;
    const auto unmappedCfg=runtime::aim_loop::toControllerConfig(runtime::aim_loop::flattenProfile(unmapped,640,loaded.class_filters,loaded));
    require(!unmappedCfg.aimPoint.regionsEnabled&&!unmappedCfg.classAimPoints[0].regionsEnabled&&!unmappedCfg.classAimPoints[1].regionsEnabled,"clearing role selectors disables their region rules without reviving old global regions");
    {std::ofstream legacy(path);legacy<<"janus_baudrate=12500000\n[lua_script]\nenabled=true\nsource_hex="<<macros::encodeText("-- legacy\n")<<"\n";}
    require(loaded.loadConfig(path.string())&&loaded.lua_scripts.size()==1&&loaded.lua_script=="-- legacy\n"&&loaded.lua_active_script=="legacy"&&loaded.lua_scripts[0].name==u8"原有脚本","old single script migrates without loss");
    require(loaded.janus_baudrate==10000000,"saved baud above 10M migrates to new maximum");
    require(AutoCapture::profileFolderName("C:/profiles/game.ini")=="game"&&AutoCapture::profileFolderName("C:/profiles/CON.ini")=="_CON","profile folders have stable safe names");
    require(AutoCapture::captureDirectory("root","profiles/game.ini",true)==std::filesystem::path("root/game"),"capture appends current scheme folder");
    std::error_code ec;std::filesystem::remove(path,ec);
    std::cout<<"PASS Lua library migration/selection, class-specific region points, timing, capture/preview settings and 10M cap\n";
}
