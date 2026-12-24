#include "control/optic_matcher.h"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/videoio.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
int main(int argc,char** argv){
    if(argc>3&&std::string(argv[1])=="--video"){
        cv::VideoCapture capture(argv[2]);if(!capture.isOpened()){std::cerr<<"Video open failed\n";return 4;}
        std::filesystem::create_directories(argv[3]);std::cout<<"video "<<capture.get(cv::CAP_PROP_FRAME_WIDTH)<<'x'<<capture.get(cv::CAP_PROP_FRAME_HEIGHT)<<" fps "<<capture.get(cv::CAP_PROP_FPS)<<" frames "<<capture.get(cv::CAP_PROP_FRAME_COUNT)<<'\n';
        for(int second:{0,30,60,90,95,100}){capture.set(cv::CAP_PROP_POS_MSEC,second*1000.);cv::Mat image;if(capture.read(image))cv::imwrite(std::string(argv[3])+"/frame"+std::to_string(second)+".png",image);}
        return 0;
    }
    if(argc<3)return 2;const std::string folder=argv[1];std::ofstream csv(argv[2]);
    csv<<"file,crop,expected,kind,score,margin,scale,coverage,reason,elapsed_ms,best_kind\n";
    const std::pair<const char*,control::OpticKind> files[]={
        {"1x_HCOG_View.jpg",control::OpticKind::Classic1},{"1x_Holo_View.jpg",control::OpticKind::Holo1},
        {"1x-2x_Holo_View.jpg",control::OpticKind::Variable12},{"1x-2x_Holo_View2.jpg",control::OpticKind::Variable12},
        {"2x_HCOG_View.jpg",control::OpticKind::Bruiser2},{"2x-4x_AOG_View.jpg",control::OpticKind::Variable24},
        {"2x-4x_AOG_View2.jpg",control::OpticKind::Variable24},{"3x_HCOG_View.jpg",control::OpticKind::Ranger3},
        {"6x_Sniper_View.jpg",control::OpticKind::Sniper6},{"4x-8x_Sniper_View.jpg",control::OpticKind::Variable48},
        {"4x-8x_Sniper_View2.jpg",control::OpticKind::Variable48}};
    control::OpticMatcher matcher;
    int wrong=0;
    for(const auto& [name,expected]:files){auto image=cv::imread(folder+"/"+name);if(image.empty()){std::cerr<<"image unavailable "<<name<<'\n';return 3;}
        for(const cv::Size size:{cv::Size(416,320),cv::Size(640,480),cv::Size(640,640),cv::Size(320,320),cv::Size(256,320)}){
            const int width=size.width;const cv::Rect rect(image.cols/2-width/2,image.rows/2-size.height/2,width,size.height);
            const auto start=cv::getTickCount();const auto result=matcher.match(image(rect));const double elapsed=(cv::getTickCount()-start)*1000/cv::getTickFrequency();
            if(result.kind!=control::OpticKind::Unknown&&result.kind!=control::OpticKind::AmbiguousSniper&&result.kind!=expected)++wrong;
            csv<<name<<','<<width<<'x'<<size.height<<','<<int(expected)<<','<<int(result.kind)<<','<<result.score<<','<<result.margin<<','<<result.scale<<','<<result.coverage<<','<<int(result.reason)<<','<<elapsed<<','<<int(result.bestKind)<<'\n';
            std::cout<<name<<" width="<<width<<" expected="<<int(expected)<<" observed="<<int(result.kind)<<" score="<<result.score<<" margin="<<result.margin<<" ms="<<elapsed<<'\n';
        }
        for(int area=0;area<2;++area){const auto result=matcher.match(image(cv::Rect(area?image.cols-416:0,0,416,320)));
            if(result.kind!=control::OpticKind::Unknown&&result.kind!=control::OpticKind::AmbiguousSniper)++wrong;
            csv<<name<<",background"<<area<<",0,"<<int(result.kind)<<','<<result.score<<','<<result.margin<<','<<result.scale<<','<<result.coverage<<','<<int(result.reason)<<",0\n";}
    }
    for(const auto& [name,expected]:files){const auto original=cv::imread(folder+"/"+name);const auto roi=original(cv::Rect(original.cols/2-320,original.rows/2-240,640,480));
        for(int variant=0;variant<5;++variant){cv::Mat altered=roi.clone();
            if(variant==0)altered.convertTo(altered,-1,.75);
            if(variant==1){cv::Mat hsv;cv::cvtColor(altered,hsv,cv::COLOR_BGR2HSV);for(int y=0;y<hsv.rows;++y)for(int x=0;x<hsv.cols;++x)hsv.at<cv::Vec3b>(y,x)[0]=(hsv.at<cv::Vec3b>(y,x)[0]+60)%180;cv::cvtColor(hsv,altered,cv::COLOR_HSV2BGR);}
            if(variant==2){std::vector<unsigned char> bytes;cv::imencode(".jpg",altered,bytes,{cv::IMWRITE_JPEG_QUALITY,65});altered=cv::imdecode(bytes,cv::IMREAD_COLOR);}
            if(variant==3){cv::Mat transform=(cv::Mat_<double>(2,3)<<1,0,2,0,1,-2);cv::warpAffine(altered,altered,transform,altered.size(),cv::INTER_LINEAR,cv::BORDER_REFLECT);}
            if(variant==4){for(int sx:{-1,1})for(int sy:{-1,1})cv::line(altered,{320+sx*16,240+sy*16},{320+sx*30,240+sy*30},cv::Scalar(0,140,255),3);}
            const auto result=matcher.match(altered);csv<<name<<",variant"<<variant<<','<<int(expected)<<','<<int(result.kind)<<','<<result.score<<','<<result.margin<<','<<result.scale<<','<<result.coverage<<','<<int(result.reason)<<",0,"<<int(result.bestKind)<<'\n';
            if(result.kind!=control::OpticKind::Unknown&&result.kind!=control::OpticKind::AmbiguousSniper&&result.kind!=expected)++wrong;
        }
    }
    for(const char* name:{"4x-10x_SniperThreat_View.jpg","4x-10x_SniperThreat_View2.jpg","1x_DigitalThreat_View.jpg"}){
        const auto source=cv::imread(folder+"/"+name);for(const auto size:{cv::Size(416,320),cv::Size(640,480)}){
            const auto result=matcher.match(source(cv::Rect(source.cols/2-size.width/2,source.rows/2-size.height/2,size.width,size.height)));
            csv<<name<<",excluded"<<size.width<<",0,"<<int(result.kind)<<','<<result.score<<','<<result.margin<<','<<result.scale<<','<<result.coverage<<','<<int(result.reason)<<",0,"<<int(result.bestKind)<<'\n';
            if(result.kind!=control::OpticKind::Unknown&&result.kind!=control::OpticKind::AmbiguousSniper)++wrong;
        }
    }
    cv::RNG random(0xB841);
    for(int i=0;i<20;++i){cv::Mat noise(320,416,CV_8UC3);random.fill(noise,cv::RNG::UNIFORM,0,256);const auto result=matcher.match(noise);
        csv<<"noise,"<<i<<",0,"<<int(result.kind)<<','<<result.score<<','<<result.margin<<",1,1,"<<int(result.reason)<<",0,"<<int(result.bestKind)<<'\n';
        if(result.kind!=control::OpticKind::Unknown&&result.kind!=control::OpticKind::AmbiguousSniper)++wrong;
    }
    const auto video=std::filesystem::path(folder).parent_path()/"video-reference";
    for(int second:{0,30,60,90,95,100}){const auto path=video/("frame"+std::to_string(second)+".png");if(!std::filesystem::exists(path))continue;const auto source=cv::imread(path.string());
        const auto result=matcher.match(source(cv::Rect(source.cols/2-208,source.rows/2-160,416,320)));
        // User identifies the filmed scene as 3x. Phone perspective is only a
        // false-classification check, never a raw-capture recognition target.
        csv<<"phone,"<<second<<",6,"<<int(result.kind)<<','<<result.score<<','<<result.margin<<",1,1,"<<int(result.reason)<<",0,"<<int(result.bestKind)<<'\n';
        if(result.kind!=control::OpticKind::Unknown&&result.kind!=control::OpticKind::AmbiguousSniper&&result.kind!=control::OpticKind::Ranger3)++wrong;
    }
    std::cout<<"wrong_supported="<<wrong<<'\n';return wrong?5:0;
}
