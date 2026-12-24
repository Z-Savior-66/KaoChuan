#pragma once
#include "optic_prototypes.h"
#include <opencv2/imgproc.hpp>
#include <array>
#include <cmath>
#include <limits>
namespace control {
struct OpticMatch {
    OpticKind kind=OpticKind::Unknown;
    OpticKind bestKind=OpticKind::Unknown;
    double score=0,margin=0,scale=1,coverage=0;
    cv::Point center{};
    enum Reason {NoPattern,LowConfidence,Ambiguous,CropTooSmall,Confirmed,UnsupportedMagnification} reason=NoPattern;
};
class OpticMatcher {
    struct Score {double hit=0,coverage=0;};
    static Score evaluate(std::span<const optic_detail::FeaturePoint> points,const cv::Mat& distances,cv::Point center,double scale){
        Score out;if(points.empty())return {1,1};int visible=0;double sum=0;
        const double tolerance=std::max(1.2,1.4*scale);
        for(const auto& p:points){const int x=int(std::lround(center.x+p.x*scale)),y=int(std::lround(center.y+p.y*scale));
            if(x<0||y<0||x>=distances.cols||y>=distances.rows)continue;
            ++visible;sum+=std::max(0.,1-distances.at<float>(y,x)/(tolerance+1));
        }
        out.coverage=double(visible)/points.size();out.hit=visible?sum/visible:0;return out;
    }
    static OpticKind sniperKind(const cv::Mat& mask,cv::Point center,double scale){
        // Both families share the center grid. Confirm only a fully visible
        // endpoint: filled downward triangle (6x), or a bounded dot/thin ray
        // (4-8x). A cropped endpoint or a variable-zoom prompt is insufficient.
        const cv::Rect top(center.x-int(20*scale),center.y-int(205*scale),int(40*scale),int(65*scale));
        if(top.width<8||top.height<12||(top&cv::Rect(0,0,mask.cols,mask.rows))!=top)return OpticKind::AmbiguousSniper;
        cv::Mat labels,stats,centroids;const int count=cv::connectedComponentsWithStats(mask(top),labels,stats,centroids,8);
        for(int id=1;id<count;++id){
            const auto row=stats.ptr<int>(id);const int x=row[cv::CC_STAT_LEFT],y=row[cv::CC_STAT_TOP],w=row[cv::CC_STAT_WIDTH],h=row[cv::CC_STAT_HEIGHT];
            if(y+h<top.height-3||std::abs(top.x+centroids.at<double>(id,0)-center.x)>5*scale||w>22*scale)continue;
            int broad=0,maxWidth=0,ink=0;
            for(int py=y;py<y+h;++py){int left=top.width,right=-1;for(int px=x;px<x+w;++px)if(labels.at<int>(py,px)==id){left=std::min(left,px);right=std::max(right,px);}
                const int width=right<left?0:right-left+1;if(width)++ink;if(width>=6*scale)++broad;maxWidth=std::max(maxWidth,width);}
            const double first=(top.y+y-center.y)/scale;
            if(first>=-195&&first<=-173&&broad>=10*scale&&maxWidth>=10*scale)return OpticKind::Sniper6;
            if(first>=-172&&first<=-145&&ink>=8*scale&&maxWidth<6*scale)return OpticKind::Variable48;
        }
        return OpticKind::AmbiguousSniper;
    }

public:
    OpticMatch match(const cv::Mat& input)const{
        OpticMatch out;if(input.empty()||input.cols<96||input.rows<96)return out;
        cv::Mat bgr;if(input.channels()==4)cv::cvtColor(input,bgr,cv::COLOR_BGRA2BGR);else if(input.channels()==1)cv::cvtColor(input,bgr,cv::COLOR_GRAY2BGR);else bgr=input;
        cv::Mat foreground=cv::Mat::zeros(bgr.size(),CV_8U),gray;cv::cvtColor(bgr,gray,cv::COLOR_BGR2GRAY);
        std::array<cv::Mat,3> opponent;for(auto& channel:opponent)channel.create(bgr.size(),CV_8U);
        for(int y=0;y<bgr.rows;++y)for(int x=0;x<bgr.cols;++x){const auto v=bgr.at<cv::Vec3b>(y,x);
            for(int c=0;c<3;++c)opponent[c].at<unsigned char>(y,x)=cv::saturate_cast<unsigned char>(128+v[c]-(v[(c+1)%3]+v[(c+2)%3])*.5);
        }
        for(const auto& channel:opponent){cv::Mat background,signal;cv::medianBlur(channel,background,15);cv::subtract(channel,background,signal);foreground|=signal>2;}
        // Estimate the actual reticle hue near the optical center. Match one
        // coherent color rather than combining unrelated scene colors.
        cv::Mat hsv;cv::cvtColor(bgr,hsv,cv::COLOR_BGR2HSV);std::array<double,180> hues{};
        const cv::Point middle(bgr.cols/2,bgr.rows/2);
        for(int y=std::max(0,middle.y-20);y<std::min(bgr.rows,middle.y+21);++y)
            for(int x=std::max(0,middle.x-20);x<std::min(bgr.cols,middle.x+21);++x){const auto value=hsv.at<cv::Vec3b>(y,x);
                if(foreground.at<unsigned char>(y,x)&&value[1]>=3&&value[2]>60){const double distance=(x-middle.x)*(x-middle.x)+(y-middle.y)*(y-middle.y);
                    for(int d=-3;d<=3;++d)hues[(value[0]+d+180)%180]+=double(value[1])*value[2]/(1+distance/16.)/(1+std::abs(d));}
            }
        const int hue=int(std::max_element(hues.begin(),hues.end())-hues.begin());
        double hueMass=0;for(const auto value:hues)hueMass+=value;
        if(hues[hue]<=0||hues[hue]<hueMass*.025)return out;
        for(int y=0;y<bgr.rows;++y)for(int x=0;x<bgr.cols;++x){const auto value=hsv.at<cv::Vec3b>(y,x);const int delta=std::abs(int(value[0])-hue);
            if(value[1]<3||value[2]<60||std::min(delta,180-delta)>(value[1]>=30?10:35))foreground.at<unsigned char>(y,x)=0;
        }
        cv::Mat dx,dy,magnitude,edge;cv::Sobel(gray,dx,CV_32F,1,0,3,1./8);cv::Sobel(gray,dy,CV_32F,0,1,3,1./8);cv::magnitude(dx,dy,magnitude);cv::compare(magnitude,22,edge,cv::CMP_GT);
        cv::Mat colorDistance,edgeDistance;cv::distanceTransform(255-foreground,colorDistance,cv::DIST_L2,3);cv::distanceTransform(255-edge,edgeDistance,cv::DIST_L2,3);
        std::array<OpticMatch,10> best{};
        const cv::Point origin(bgr.cols/2,bgr.rows/2);
        for(const auto& prototype:optic_detail::prototypes){
            OpticMatch local;
            auto probe=[&](double scale,cv::Point center){
                if(scale<.4||scale>3.2)return;
                if(prototype.kind!=OpticKind::AmbiguousSniper){
                    int visible=0,ray=0;
                    for(int y=-120;y<=-48;y+=6){const int py=center.y+int(std::lround(y*scale));
                        if(py>=0&&py<colorDistance.rows&&center.x>=0&&center.x<colorDistance.cols){++visible;ray+=colorDistance.at<float>(py,center.x)<=std::max(3.,2.5*scale);}}
                    // A persistent long upper ray belongs to the sniper grid,
                    // even when a tiny center resembles a close-range chevron.
                    if(visible>=10&&ray>=visible*.8)return;
                }
                const auto color=evaluate(prototype.color,colorDistance,center,scale);
                if(color.coverage<.8||color.hit<.6)return;
                const auto housing=evaluate(prototype.edges,edgeDistance,center,scale);
                if(housing.coverage<.7||(!prototype.edges.empty()&&housing.hit<.55))return;
                const auto unexpected=evaluate(prototype.empty,colorDistance,center,scale);
                const double value=prototype.edges.empty()?color.hit:color.hit*.72+housing.hit*.28;
                const double score=value-unexpected.hit*.24;
                if(score>local.score){local.kind=prototype.kind;local.score=score;local.scale=scale;local.center=center;local.coverage=std::min(color.coverage,housing.coverage);}
            };
            for(int s=4;s<=32;++s)for(int oy=-4;oy<=4;oy+=4)for(int ox=-4;ox<=4;ox+=4){const double scale=s*.1;
                probe(scale,{origin.x+int(std::lround(ox*scale)),origin.y+int(std::lround(oy*scale))});}
            if(local.score>0){const auto coarse=local;
                for(int ds=-4;ds<=4;++ds)for(int oy=-2;oy<=2;++oy)for(int ox=-2;ox<=2;++ox)
                    probe(coarse.scale+ds*.025,{coarse.center.x+ox,coarse.center.y+oy});}
            auto& candidate=best[size_t(prototype.kind)];if(local.score>candidate.score)candidate=local;
        }
        std::sort(best.begin(),best.end(),[](const auto& a,const auto& b){return a.score>b.score;});out=best[0];out.bestKind=out.kind;out.margin=out.score-best[1].score;
        if(out.score<(out.kind==OpticKind::AmbiguousSniper?.85:.90)){out.kind=OpticKind::Unknown;out.reason=OpticMatch::LowConfidence;return out;}
        if(out.margin<.055){out.kind=OpticKind::Unknown;out.reason=OpticMatch::Ambiguous;return out;}
        if(out.kind==OpticKind::AmbiguousSniper){out.kind=sniperKind(foreground,out.center,out.scale);if(out.kind==OpticKind::AmbiguousSniper){out.reason=OpticMatch::CropTooSmall;return out;}}
        out.reason=OpticMatch::Confirmed;return out;
    }
};
}
