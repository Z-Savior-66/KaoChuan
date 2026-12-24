#pragma once
inline void auditGalleryTemplates(){
    const auto root=std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path()/"build/crosshair-templates-fast-20261022";
    cv::FileStorage data((root/"source-truth.json").string(),cv::FileStorage::READ);if(!data.isOpened())return;
    std::ofstream csv(root/"source-gallery.csv"),components(root/"source-components.csv");csv<<"id,color,found,x,y,expected_x,expected_y,error_px\n";components<<"id,n,x0,y0,x1,y1,cx,cy,rank\n";int found=0,total=0;
    std::ofstream coverage(root/"source-coverage.csv");coverage<<"id,on,exact,off,negative\n";
    for(const auto& entry:data["cases"]){std::string id,name,color;entry["id"]>>id;entry["source"]>>name;entry["color"]>>color;
        const auto full=cv::imread((root/"originals"/name).string());if(full.empty())continue;
        const int cx=int(entry["crop"][0]),cy=int(entry["crop"][1]);const cv::Point2f expected{float(double(entry["aim"][0])-cx+256),float(double(entry["aim"][1])-cy+256)};
        crosshair::CrosshairDetectorSettings s;s.enabled=true;s.algorithm=4;s.rect_w=s.rect_h=512;s.offset_y=0;s.min_pixel_count=2;s.reticles=crosshair::compileReticles(id,1);
        s.colors=crosshair::default_red_bands();
        if(color!="red"){crosshair::CrosshairColorBand b;b.exact_hsv=false;b.h_low=0;b.h_high=179;b.s_min=0;b.v_min=80;
            if(color=="green"){b.h_low=40;b.h_high=85;b.s_min=70;}
            if(color=="cyan"){b.h_low=65;b.h_high=100;b.s_min=50;}
            if(color=="white"){b.s_max=50;b.v_min=180;}
            if(color=="black"){b.v_min=0;b.v_max=100;}
            s.colors={b};}
        for(const auto& t:crosshair::reticleCatalog()->entries)if(t.id==id&&!t.colors.empty()){
            s.colors.clear();for(const auto& b:t.colors){crosshair::CrosshairColorBand c;c.exact_hsv=true;c.h_low=b.h_low;c.h_high=b.h_high;c.s_min=b.s_min;c.s_max=b.s_max;c.v_min=b.v_min;c.v_max=b.v_max;s.colors.push_back(c);}}
        const auto crop=full(cv::Rect(cx-256,cy-256,512,512));const auto hit=crosshair::CrosshairDetector{}.detect(crop,s);const double error=hit?cv::norm(*hit-expected):-1;
        const auto& templ=s.reticles->entries.front();const int px=std::lround(expected.x-templ.anchor.x),py=std::lround(expected.y-templ.anchor.y);int exact=0,negative=0;const auto& pixels=crosshair::fast_detail::scratch().pixels;
        for(auto p:templ.on)exact+=pixels[(py+p.y)*512+px+p.x].color!=0;for(auto p:templ.off)negative+=pixels[(py+p.y)*512+px+p.x].color!=0;
        coverage<<id<<','<<templ.on.size()<<','<<exact<<','<<templ.off.size()<<','<<negative<<'\n';
        for(const auto& c:crosshair::fast_detail::scratch().components)components<<id<<','<<c.n<<','<<c.x0<<','<<c.y0<<','<<c.x1<<','<<c.y1<<','<<double(c.sx)/c.n<<','<<double(c.sy)/c.n<<','<<c.rank<<'\n';
        csv<<id<<','<<color<<','<<bool(hit)<<','<<(hit?hit->x:-1)<<','<<(hit?hit->y:-1)<<','<<expected.x<<','<<expected.y<<','<<error<<'\n';++total;if(hit&&error<3)++found;
    }
    std::cout<<"source gallery (calibration samples, not independent accuracy): "<<found<<'/'<<total<<" within 3px; report="<<(root/"source-gallery.csv")<<'\n';
}
