#pragma once
#include <opencv2/core.hpp>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "fast_crosshair_pixel.h"

namespace crosshair {
struct ReticleTemplate {
    std::string id,name,imagePath,color;
    cv::Mat mask;
    cv::Mat strength;
    std::vector<UnifiedBand> colors;
    cv::Point2f anchor{},centroid{};
};
struct ReticleCatalog { std::string directory,error; std::vector<ReticleTemplate> entries; };
struct TemplateCandidate { cv::Rect bounds;cv::Point2f centroid;int pixels=0; };
struct CompiledReticle {
    std::string id;cv::Size size;cv::Point2f anchor,centroid;
    double scaleFactor = 1.0;
    std::vector<cv::Point> on,off;
    std::vector<int> weights;
    std::vector<cv::Point> probes;
    std::vector<TemplateCandidate> pieces;
};
struct ReticleSelection { std::vector<CompiledReticle> entries; };
struct ReticleScaleFit { bool matched = false; double scale = 1.0; double score = 0.0; cv::Point2f point{}; };
std::shared_ptr<const ReticleCatalog> reticleCatalog(bool reload=false);
std::shared_ptr<const ReticleSelection> compileReticles(const std::string& enabledIds,double scale);
std::optional<cv::Point2f> matchReticles(const FastCrosshairPixel* pixels,cv::Size size,
    cv::Point2f reference,const std::vector<TemplateCandidate>& candidates,const ReticleSelection& selection,int minimum,const std::vector<int>* active=nullptr);
ReticleScaleFit fitReticleScale(const std::string& templateId,const cv::Mat& binaryMask,cv::Point2f reference,
    double minScale=0.50,double maxScale=2.00,double step=0.05);
}
