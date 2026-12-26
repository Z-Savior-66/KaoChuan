#pragma once
inline void runHotkeyColorCases(){
    Config cfg;cfg.hotkeys.resize(2);cfg.crosshair_algorithm=0;cfg.crosshair_rect_w=4;cfg.crosshair_rect_h=4;
    for(int i=0;i<2;++i){auto& h=cfg.hotkeys[i];h.crosshair_profile_configured=true;h.crosshair_detect_enabled=true;auto& p=h.crosshair;
        p.crosshair_algorithm=i==0?4:2;p.crosshair_rect_w=100;p.crosshair_rect_h=256;p.crosshair_offset_y=20;
        CrosshairColorProfileConfig band;band.h_low=i?40:0;band.h_high=i?85:10;band.s_min=120;band.v_min=80;band.exact_hsv=true;p.crosshair_colors={band};}
    cv::Mat red(320,320,CV_8UC3,cv::Scalar::all(35)),green=red.clone();cv::rectangle(red,{158,148,5,5},{0,0,255},-1);cv::rectangle(green,{158,148,5,5},{0,255,0},-1);
    GpuImage image;
    for(int cycle=0;cycle<3;++cycle)for(int index=0;index<2;++index){runtime::g_active_hotkey_index=index;runtime_config::set(cfg);const auto& frame=index?green:red;
        require(image.upload(frame.data,320,320,3,frame.step),"bound palette GPU upload");const auto cpu=crosshair_runtime::process_frame(frame,0,true);const auto gpu=crosshair_runtime::process_gpu_frame(image);
        require(cpu.valid&&gpu.valid&&std::hypot(cpu.x-160,cpu.y-150)<2&&std::hypot(gpu.x-cpu.x,gpu.y-cpu.y)<.01,"active hotkey selects its own algorithm, ROI and palette");
        cfg.hotkeys[index].crosshair_detect_enabled=false;runtime_config::set(cfg);require(!crosshair_runtime::same_frame_crosshair_active(),"centre mode disables only this hotkey detector");cfg.hotkeys[index].crosshair_detect_enabled=true;
        require(cfg.hotkeys[index].crosshair.crosshair_colors[0].h_low==(index?40:0),"centre mode retains original color config");
    }
    runtime::g_active_hotkey_index=0;std::cout<<"PASS per-hotkey runtime palettes, algorithms, ROI and centre-mode retention.\n";
}
