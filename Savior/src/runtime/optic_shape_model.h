#pragma once
#include "control/optic_scope_state.h"
#include <onnxruntime_cxx_api.h>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace runtime::optics::detail {
// Separate CPU session: never borrows the person detector or its CUDA stream.
class ShapeOpticModel {
public:
    static constexpr int size=224;
    static constexpr float entryThreshold=.80f,entryMargin=.20f;
    struct Prediction {control::OpticKind kind=control::OpticKind::Unknown;int label=5;float score=0,margin=0;std::array<float,6> probabilities{};};
    bool load(std::span<const unsigned char> bytes){
        try{
            Ort::SessionOptions options;options.SetIntraOpNumThreads(2);options.SetInterOpNumThreads(1);
            options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
            if(!environment_)environment_=std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_ERROR,"optic-shape");
            session_=std::make_unique<Ort::Session>(*environment_,bytes.data(),bytes.size(),options);
            const auto inType=session_->GetInputTypeInfo(0),outType=session_->GetOutputTypeInfo(0);
            auto in=inType.GetTensorTypeAndShapeInfo();auto out=outType.GetTensorTypeAndShapeInfo();
            const auto shape=in.GetShape(),output=out.GetShape();
            if(shape.size()!=4||shape[1]!=3||shape[2]!=size||shape[3]!=size||output.size()!=2||output[1]!=6)throw std::runtime_error("Unexpected optic model contract");
            error_.clear();return true;
        }catch(const std::exception& e){session_.reset();error_=e.what();return false;}
    }
    bool ready()const{return bool(session_);}
    const std::string& error()const{return error_;}
    static cv::Mat shapeImage(const cv::Mat& source){
        if(source.empty()||source.cols<16||source.rows<16)return {};
        cv::Mat bgr;if(source.channels()==4)cv::cvtColor(source,bgr,cv::COLOR_BGRA2BGR);else if(source.channels()==1)cv::cvtColor(source,bgr,cv::COLOR_GRAY2BGR);else bgr=source;
        if(bgr.type()!=CV_8UC3)return {};
        // Max-channel brightness has no hue input; RGB permutations are exact invariants.
        cv::Mat value(bgr.rows,bgr.cols,CV_8U);
        for(int y=0;y<bgr.rows;++y){const auto* src=bgr.ptr<cv::Vec3b>(y);auto* dst=value.ptr<unsigned char>(y);for(int x=0;x<bgr.cols;++x)dst[x]=std::max({src[x][0],src[x][1],src[x][2]});}
        const double scale=double(size)/std::max(value.cols,value.rows);const int w=cvRound(value.cols*scale),h=cvRound(value.rows*scale);
        cv::Mat canvas(size,size,CV_8U,cv::Scalar(20)),small;cv::resize(value,small,{w,h},0,0,cv::INTER_AREA);small.copyTo(canvas(cv::Rect((size-w)/2,(size-h)/2,w,h)));
        const int c=size/2,r=cvRound(std::min(w,h)*.13),t=std::max(2,cvRound(size*.014));
        canvas(cv::Rect(c-r,c-r,2*r+1,2*r+1))=96;
        const int rx=cvRound(w*.31),ry=cvRound(h*.32);
        canvas(cv::Rect(c-rx,c-t,2*rx+1,2*t+1))=96;canvas(cv::Rect(c-t,c-ry,2*t+1,2*ry+1))=96;
        return canvas;
    }
    static std::vector<float> input(const cv::Mat& source){
        const auto gray=shapeImage(source);if(gray.empty())return {};
        std::vector<float> data(3*size*size);for(int y=0;y<size;++y)for(int x=0;x<size;++x){const float v=gray.at<unsigned char>(y,x)/255.f;const int at=y*size+x;data[at]=data[size*size+at]=data[2*size*size+at]=v;}return data;
    }
    Prediction predict(const cv::Mat& image){
        Prediction result;if(!session_||image.empty())return result;
        data_=input(image);if(data_.empty())return result;
        // Flat/saturated frames carry no reliable frame-shape evidence.
        cv::Scalar mean,deviation;cv::meanStdDev(image,mean,deviation);if(std::max({deviation[0],deviation[1],deviation[2]})<3)return result;
        const std::array<int64_t,4> dims{1,3,size,size};auto memory=Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault);
        auto value=Ort::Value::CreateTensor<float>(memory,data_.data(),data_.size(),dims.data(),dims.size());const char* in="image";const char* out="probabilities";
        const auto output=session_->Run(Ort::RunOptions{nullptr},&in,&value,1,&out,1);const auto* p=output[0].GetTensorData<float>();
        std::array<int,6> order{0,1,2,3,4,5};
        for(int i=0;i<6;++i){if(!std::isfinite(p[i])||p[i]<0||p[i]>1.001f)return {};result.probabilities[i]=p[i];}
        std::sort(order.begin(),order.end(),[&](int a,int b){return p[a]>p[b];});result.label=order[0];result.score=p[order[0]];result.margin=p[order[0]]-p[order[1]];
        static constexpr std::array kinds{control::OpticKind::Classic1,control::OpticKind::Variable12,control::OpticKind::Bruiser2,control::OpticKind::Variable24,control::OpticKind::Ranger3,control::OpticKind::Unknown};result.kind=kinds[result.label];return result;
    }
private:
    // Declare the environment first so every session is released before it,
    // including when the asynchronous worker is joined during process exit.
    std::unique_ptr<Ort::Env> environment_;
    std::unique_ptr<Ort::Session> session_;std::vector<float> data_;std::string error_;
};
}
