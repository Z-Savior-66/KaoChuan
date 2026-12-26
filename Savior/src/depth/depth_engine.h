#pragma once
#include <memory>
#include <functional>
#include <string>
#include <vector>
#include <opencv2/core.hpp>
class GpuImage;
namespace depth {
class Engine {
public:
    Engine(); ~Engine();
    void load(const std::string& path, const std::function<void(bool,const std::string&)>& progress = {});
    std::vector<float> infer(const cv::Mat& bgr,int width,int height,int& outWidth,int& outHeight);
    std::vector<float> infer(const GpuImage& image,int width,int height,int& outWidth,int& outHeight);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
