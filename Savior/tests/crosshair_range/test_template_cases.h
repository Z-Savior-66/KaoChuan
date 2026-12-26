#pragma once
#include "crosshair/reticle_templates.h"
inline void runTemplateCases(){
    const auto source=crosshair::reticleCatalog(true);require(source->entries.size()>=15,"external reticle catalogue loads");
    crosshair::CrosshairDetector detector;GpuImage gpu;int tested=0;
    for(const auto& t:source->entries)for(double scale:{.75,1.,1.5}){
        const auto selected=crosshair::compileReticles(t.id,scale);require(selected->entries.size()==1,"only selected template is compiled");
        const auto& compiled=selected->entries.front();cv::Mat shape;cv::resize(t.mask,shape,compiled.size,0,0,cv::INTER_NEAREST_EXACT);
        for(int algorithm=0;algorithm<5;++algorithm)for(cv::Point origin:{cv::Point{90,90},cv::Point{260,190}}){
            cv::Mat frame(640,640,CV_8UC3,cv::Scalar::all(35));
            frame(cv::Rect(origin,shape.size())).setTo(cv::Scalar(0,0,255),shape);
            crosshair::CrosshairDetectorSettings s;s.enabled=true;s.algorithm=algorithm;s.rect_w=s.rect_h=512;s.colors=crosshair::default_red_bands();s.reticles=selected;
            s.close_radius=1;s.min_pixel_count=2;
            const cv::Point2f expected=cv::Point2f(origin)+compiled.anchor;
            const auto p=detector.detect(frame,s);
            if(!p||cv::norm(*p-expected)>1.5){std::cerr<<"template "<<t.id<<" scale="<<scale<<" expected="<<expected<<" got="<<(p?*p:cv::Point2f(-1,-1))<<" candidates="<<crosshair::fast_detail::scratch().candidates.size()<<" components="<<crosshair::fast_detail::scratch().components.size()<<'\n';
                for(const auto& c:crosshair::fast_detail::scratch().candidates)std::cerr<<" bounds "<<c.bounds<<" centroid "<<c.centroid<<'\n';require(false,"template intrinsic anchor follows translated shape");}
            Config cfg;cfg.hotkeys.resize(1);cfg.hotkeys[0].crosshair_detect_enabled=true;cfg.crosshair_algorithm=algorithm;
            cfg.crosshair_rect_w=cfg.crosshair_rect_h=512;cfg.crosshair_min_pixel_count=2;cfg.crosshair_reticles=selected;
            for(const auto& b:s.colors){CrosshairColorProfileConfig c;c.h_low=b.h_low;c.h_high=b.h_high;c.s_min=b.s_min;c.v_min=b.v_min;cfg.crosshair_colors.push_back(c);}
            runtime_config::set(cfg);require(gpu.upload(frame.data,640,640,3,frame.step),"template GPU upload");
            const auto g=crosshair_runtime::process_gpu_frame(gpu);
            require(g.valid&&std::hypot(g.x-p->x,g.y-p->y)<.001,"template CPU/GPU selected coordinates match");++tested;
        }
    }
    crosshair::CrosshairDetectorSettings s;s.enabled=true;s.algorithm=4;s.rect_w=s.rect_h=100;s.colors=crosshair::default_red_bands();
    s.reticles=crosshair::compileReticles("missing-template",1);
    cv::Mat frame(320,320,CV_8UC3,cv::Scalar::all(35));cv::circle(frame,{160,150},3,{0,0,255},-1);
    require(!detector.detect(frame,s),"no enabled or missing templates cannot fall back to arbitrary shape");
    std::cout<<"PASS "<<tested<<" template scale/translation CPU/GPU fixtures; anchors are intrinsic and independent of screen centre.\n";
    const auto entry=std::find_if(source->entries.begin(),source->entries.end(),[](const auto& t){return t.id=="delta-13110000093";});
    if(entry!=source->entries.end()){
        s.rect_w=100;s.rect_h=256;s.reticles=crosshair::compileReticles(entry->id,1);s.min_pixel_count=2;
        frame.setTo(cv::Scalar::all(35));frame(cv::Rect(138,138,entry->mask.cols,entry->mask.rows)).setTo(cv::Scalar(0,0,255),entry->mask);
        Config cfg;cfg.hotkeys.resize(1);cfg.hotkeys[0].crosshair_detect_enabled=true;cfg.crosshair_algorithm=4;cfg.crosshair_rect_w=100;cfg.crosshair_rect_h=256;cfg.crosshair_min_pixel_count=2;cfg.crosshair_reticles=s.reticles;
        for(const auto& b:s.colors){CrosshairColorProfileConfig c;c.h_low=b.h_low;c.h_high=b.h_high;c.s_min=b.s_min;c.v_min=b.v_min;cfg.crosshair_colors.push_back(c);}
        runtime_config::set(cfg);gpu.upload(frame.data,320,320,3,frame.step);std::vector<double> cpu,device;
        for(int i=-10;i<200;++i){auto start=std::chrono::steady_clock::now();auto hit=detector.detect(frame,s);auto us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
            start=std::chrono::steady_clock::now();auto g=crosshair_runtime::process_gpu_frame(gpu);auto gu=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();require(hit&&g.valid,"template timing must return a real match");if(i>=0){cpu.push_back(us);device.push_back(gu);}}
        std::sort(cpu.begin(),cpu.end());std::sort(device.begin(),device.end());std::cout<<"template 100x256, one enabled ring: CPU median_us="<<cpu[100]<<" p95="<<cpu[190]<<" GPU pipeline median_us="<<device[100]<<" p95="<<device[190]<<'\n';
    }
}
