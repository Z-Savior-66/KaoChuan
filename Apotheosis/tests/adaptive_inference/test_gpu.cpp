#include "detector/cuda_preprocess.h"
#include "runtime/inference_geometry.h"
#include <NvInfer.h>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>

void require(bool ok,const char* why){if(!ok){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
void cudaCheck(cudaError_t e){if(e!=cudaSuccess){std::cerr<<cudaGetErrorString(e)<<'\n';std::exit(1);}}
struct Logger:nvinfer1::ILogger{
    void log(Severity s,const char* message)noexcept override{if(s<=Severity::kWARNING)std::cerr<<message<<'\n';}
} logger;
std::unique_ptr<nvinfer1::ICudaEngine> makeEngine(nvinfer1::IRuntime& runtime,bool dynamic){
    std::unique_ptr<nvinfer1::IBuilder> builder(nvinfer1::createInferBuilder(logger));
    std::unique_ptr<nvinfer1::INetworkDefinition> network(builder->createNetworkV2(0));
    auto* input=network->addInput("image",nvinfer1::DataType::kHALF,
        nvinfer1::Dims4{1,3,dynamic?-1:640,dynamic?-1:640});
    auto* identity=network->addIdentity(*input);identity->getOutput(0)->setName("output");
    network->markOutput(*identity->getOutput(0));identity->getOutput(0)->setType(nvinfer1::DataType::kHALF);
    std::unique_ptr<nvinfer1::IBuilderConfig> options(builder->createBuilderConfig());
    options->setFlag(nvinfer1::BuilderFlag::kFP16);
    if(dynamic){
        auto* profile=builder->createOptimizationProfile();
        profile->setDimensions("image",nvinfer1::OptProfileSelector::kMIN,nvinfer1::Dims4{1,3,160,160});
        profile->setDimensions("image",nvinfer1::OptProfileSelector::kOPT,nvinfer1::Dims4{1,3,256,320});
        profile->setDimensions("image",nvinfer1::OptProfileSelector::kMAX,nvinfer1::Dims4{1,3,640,640});
        options->addOptimizationProfile(profile);
    }
    std::unique_ptr<nvinfer1::IHostMemory> plan(builder->buildSerializedNetwork(*network,*options));
    require(bool(plan),"build actual TensorRT test engine");
    return std::unique_ptr<nvinfer1::ICudaEngine>(runtime.deserializeCudaEngine(plan->data(),plan->size()));
}
int main(){
    cudaStream_t stream{};cudaCheck(cudaStreamCreateWithFlags(&stream,cudaStreamNonBlocking));
    std::unique_ptr<nvinfer1::IRuntime> runtime(nvinfer1::createInferRuntime(logger));
    for(bool dynamic:{true,false}){
        auto engine=makeEngine(*runtime,dynamic);require(bool(engine),"deserialize engine");
        std::unique_ptr<nvinfer1::IExecutionContext> context(engine->createExecutionContext());
        for(int width:{640,512,416,320,256})for(bool adaptive:{true,false}){
            const auto crop=runtime::detectionSize(width,adaptive);
            const auto model=dynamic?(adaptive?runtime::alignedModelSize(crop):crop):runtime::ImageSize{640,640};
            if(dynamic&&adaptive)require(model.width==crop.width&&model.height==crop.height,"dynamic inference uses exact captured rectangle without padding");
            cv::Mat original(width+16,width+16,CV_8UC3);
            for(int y=0;y<original.rows;++y)for(int x=0;x<original.cols;++x)
                original.at<cv::Vec3b>(y,x)={uchar(x%251),uchar(y%251),uchar((x+y)%251)};
            GpuImage parent;require(parent.upload(original.data,original.rows,original.cols,3,original.step,stream),"upload image");
            cudaCheck(cudaStreamSynchronize(stream));
            auto square=parent.subRect(8,8,width,width);square.setCaptureNs(123456);
            const int top=(width-crop.height)/2;
            auto image=square.subRect(0,top,crop.width,crop.height);parent.release();square.release();
            cv::Mat cpu;image.download(cpu);
            require(cpu.size()==cv::Size(crop.width,crop.height)&&image.captureNs()==123456,"ROI owns storage and capture identity");
            require(cv::norm(cpu,original(cv::Rect(8,8+top,crop.width,crop.height)),cv::NORM_INF)==0,"GPU and CPU centered crops match exactly");
            const size_t pixels=size_t(model.width)*model.height,bytes=3*pixels*sizeof(__half);
            __half* allocation{};__half* output{};
            cudaCheck(cudaMalloc(&allocation,bytes+128));cudaCheck(cudaMalloc(&output,bytes));
            cudaCheck(cudaMemsetAsync(allocation,0x7b,bytes+128,stream));
            __half* input=allocation+32;
            if(dynamic)require(context->setInputShape("image",nvinfer1::Dims4{1,3,model.height,model.width}),"set actual rectangular TensorRT input");
            require(context->setTensorAddress("image",input)&&context->setTensorAddress("output",output),"bind tensor buffers");
            launch_resize_bgr_u8_to_chw_rgb_f16(image.view(),input,model.width,model.height,stream,adaptive);
            require(context->enqueueV3(stream),"enqueue rectangular inference");cudaCheck(cudaStreamSynchronize(stream));
            cudaGraph_t graph{};cudaGraphExec_t executable{};
            cudaCheck(cudaStreamBeginCapture(stream,cudaStreamCaptureModeThreadLocal));
            launch_resize_bgr_u8_to_chw_rgb_f16(image.view(),input,model.width,model.height,stream,adaptive);
            require(context->enqueueV3(stream),"enqueue graph inference");
            cudaCheck(cudaStreamEndCapture(stream,&graph));
            cudaCheck(cudaGraphInstantiate(&executable,graph,nullptr,nullptr,0));
            cudaCheck(cudaGraphLaunch(executable,stream));cudaCheck(cudaStreamSynchronize(stream));
            std::vector<__half> result(3*pixels);
            cudaCheck(cudaMemcpy(result.data(),output,bytes,cudaMemcpyDeviceToHost));
            std::vector<unsigned char> guarded(bytes+128);
            cudaCheck(cudaMemcpy(guarded.data(),allocation,guarded.size(),cudaMemcpyDeviceToHost));
            require(std::all_of(guarded.begin(),guarded.begin()+64,[](auto x){return x==0x7b;})&&
                std::all_of(guarded.end()-64,guarded.end(),[](auto x){return x==0x7b;}),"rectangular CHW packing respects buffer bounds");
            const auto mapping=runtime::inputMapping(crop.width,crop.height,model.width,model.height,adaptive);
            cv::Mat resized,expected(model.height,model.width,CV_8UC3,cv::Scalar::all(114));
            cv::resize(cpu,resized,cv::Size(mapping.width,mapping.height),0,0,cv::INTER_LINEAR);
            resized.copyTo(expected(cv::Rect(mapping.left,mapping.top,mapping.width,mapping.height)));
            double maximum=0;
            for(int y=0;y<model.height;++y)for(int x=0;x<model.width;++x)for(int c=0;c<3;++c){
                const double value=__half2float(result[size_t(c)*pixels+y*model.width+x]);
                maximum=std::max(maximum,std::abs(value-double(expected.at<cv::Vec3b>(y,x)[2-c])/255));
            }
            require(maximum<.006,"FP16 RGB planes and letterbox padding agree with CPU reference");
            cudaCheck(cudaGraphExecDestroy(executable));cudaCheck(cudaGraphDestroy(graph));
            cudaCheck(cudaFree(allocation));cudaCheck(cudaFree(output));
            std::cout<<"PASS "<<(dynamic?"dynamic":"fixed")<<" crop="<<crop.width<<'x'<<crop.height<<" input="<<model.width<<'x'<<model.height<<" graph=on error="<<maximum<<'\n';
        }
    }
    cudaCheck(cudaStreamDestroy(stream));
}
