#include "reticle_templates.h"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <set>
#ifdef _WIN32
#include <Windows.h>
#endif
namespace crosshair {
namespace {
std::mutex mutex;
std::shared_ptr<const ReticleCatalog> catalog;
std::string utf8(const std::filesystem::path& path){auto u=path.u8string();return {u.begin(),u.end()};}
std::vector<unsigned char> readBytes(const std::filesystem::path& path){
    std::ifstream file(path,std::ios::binary|std::ios::ate);if(!file)return {};
    const auto bytes=file.tellg();if(bytes<0||bytes>4*1024*1024)return {};
    std::vector<unsigned char> result(static_cast<size_t>(bytes));file.seekg(0);
    if(!file.read(reinterpret_cast<char*>(result.data()),bytes))return {};return result;
}
cv::FileStorage readJson(const std::filesystem::path& path){const auto bytes=readBytes(path);
    if(bytes.empty())return {};return cv::FileStorage(std::string(bytes.begin(),bytes.end()),cv::FileStorage::READ|cv::FileStorage::MEMORY|cv::FileStorage::FORMAT_JSON);}
std::filesystem::path directory(){
    if(const auto* env=std::getenv("APOTHEOSIS_RETICLE_DIR"))return std::filesystem::u8path(env);
#ifdef _WIN32
    wchar_t module[32768]{};const auto n=GetModuleFileNameW(nullptr,module,32768);
    if(n&&n<32768){auto p=std::filesystem::path(module).parent_path()/"assets/crosshair_templates";
        if(std::filesystem::exists(p/"catalog.json"))return p;}
#endif
    for(auto p:{std::filesystem::path("assets/crosshair_templates"),std::filesystem::path("Apotheosis/assets/crosshair_templates")})
        if(std::filesystem::exists(p/"catalog.json"))return std::filesystem::absolute(p);
    return std::filesystem::path("assets/crosshair_templates");
}
}
std::shared_ptr<const ReticleCatalog> reticleCatalog(bool reload){
    std::lock_guard lock(mutex);if(catalog&&!reload)return catalog;
    auto result=std::make_shared<ReticleCatalog>();auto dir=directory();result->directory=utf8(dir);
    try{
        auto file=readJson(dir/"catalog.json");
        if(!file.isOpened())throw std::runtime_error("Cannot open catalog.json");
        int version=0;file["version"]>>version;if(version!=1)throw std::runtime_error("Unsupported catalog version");
        std::set<std::string> ids;
        const auto append=[&](const cv::FileNode& nodes){for(const auto& node:nodes){
            if(result->entries.size()>=512)break;
            ReticleTemplate t;std::string image;node["id"]>>t.id;node["name"]>>t.name;node["image"]>>image;node["color"]>>t.color;
            for(const auto& color:node["colors"]){UnifiedBand band{int(color["h_low"]),int(color["h_high"]),int(color["s_min"]),int(color["s_max"]),int(color["v_min"]),int(color["v_max"]),0};t.colors.push_back(band);if(t.colors.size()==16)break;}
            auto relative=std::filesystem::u8path(image);
            if(t.id.empty()||!ids.insert(t.id).second||relative.is_absolute()||image.find("..")!=std::string::npos)continue;
            t.imagePath=utf8(dir/relative);const auto anchor=node["anchor"];
            if(anchor.size()!=2)continue;t.anchor={float(double(anchor[0])),float(double(anchor[1]))};
            const auto bytes=readBytes(dir/relative);auto raw=bytes.empty()?cv::Mat():cv::imdecode(bytes,cv::IMREAD_UNCHANGED);
            if(raw.empty()||raw.cols>512||raw.rows>512||raw.depth()!=CV_8U)continue;
            if(raw.channels()==4){std::vector<cv::Mat> channels;cv::split(raw,channels);t.mask=channels[3]>32;}
            else if(raw.channels()==1)t.mask=raw>32;
            else {cv::cvtColor(raw,t.mask,cv::COLOR_BGR2GRAY);t.mask=t.mask>32;}
            t.strength=cv::Mat(raw.size(),CV_8UC1);
            for(int y=0;y<raw.rows;++y)for(int x=0;x<raw.cols;++x){int lo=255,hi=0;for(int k=0;k<std::min(3,raw.channels());++k){const int v=raw.ptr<unsigned char>(y)[x*raw.channels()+k];lo=std::min(lo,v);hi=std::max(hi,v);}
                t.strength.at<unsigned char>(y,x)=t.color=="black"?255-hi:t.color=="white"?hi:hi-lo;}
            if(!std::isfinite(t.anchor.x)||!std::isfinite(t.anchor.y)||t.anchor.x<0||t.anchor.y<0||t.anchor.x>=raw.cols||t.anchor.y>=raw.rows)continue;
            const auto moments=cv::moments(t.mask,true);if(moments.m00<2)continue;
            t.centroid={float(moments.m10/moments.m00),float(moments.m01/moments.m00)};
            result->entries.push_back(std::move(t));
        }};
        append(file["templates"]);
        if(std::filesystem::exists(dir/"custom.json")){auto custom=readJson(dir/"custom.json");if(custom.isOpened())append(custom["templates"]);}
        if(std::filesystem::exists(dir/"calibration.json")){
            auto calibration=readJson(dir/"calibration.json");
            for(const auto& node:calibration["centres"]){std::string id;node["id"]>>id;const auto a=node["anchor"];if(a.size()!=2)continue;
                const cv::Point2f p{float(double(a[0])),float(double(a[1]))};
                for(auto& t:result->entries)if(t.id==id&&std::isfinite(p.x)&&std::isfinite(p.y)&&p.x>=0&&p.y>=0&&p.x<t.mask.cols&&p.y<t.mask.rows)t.anchor=p;
            }
        }
        if(result->entries.empty())result->error="No valid templates";
    }catch(const std::exception& e){result->error=e.what();}
    catalog=result;return result;
}
std::shared_ptr<const ReticleSelection> compileReticles(const std::string& enabledIds,double scale){
    auto source=reticleCatalog();scale=std::isfinite(scale)?std::clamp(scale,.25,3.):1.;
    static std::mutex cacheMutex;static std::weak_ptr<const ReticleCatalog> prior;
    static std::string priorIds;static double priorScale=0;static std::shared_ptr<const ReticleSelection> selection;
    std::lock_guard lock(cacheMutex);
    if(prior.lock()==source&&enabledIds==priorIds&&scale==priorScale&&selection)return selection;
    std::set<std::string> ids;std::istringstream stream(enabledIds);std::string id;
    while(std::getline(stream,id,','))ids.insert(id);
    auto result=std::make_shared<ReticleSelection>();
    auto buildOne = [](const ReticleTemplate& t, double s, double relFactor, CompiledReticle& c) -> bool {
        c = {};
        c.id = t.id;
        c.scaleFactor = relFactor;
        c.size = {std::max(2, int(std::lround(t.mask.cols * s))), std::max(2, int(std::lround(t.mask.rows * s)))};
        if (c.size.width > 512 || c.size.height > 512) return false;
        const float sx = float(c.size.width) / t.mask.cols, sy = float(c.size.height) / t.mask.rows;
        c.anchor = {(t.anchor.x + .5f) * sx - .5f, (t.anchor.y + .5f) * sy - .5f};
        cv::Mat mask; cv::resize(t.mask, mask, c.size, 0, 0, cv::INTER_NEAREST_EXACT);
        const auto m = cv::moments(mask, true); if (m.m00 < 2) return false;
        c.centroid = {float(m.m10 / m.m00), float(m.m01 / m.m00)};
        std::vector<cv::Point> on, off; cv::Mat positive = mask;
        if (t.color == "black") {
            cv::Mat inside;
            cv::erode(mask, inside, cv::getStructuringElement(cv::MORPH_RECT, {7, 7}), {-1, -1}, 1, cv::BORDER_CONSTANT, cv::Scalar(0));
            positive = mask - inside;
        }
        cv::findNonZero(positive, on);
        cv::Mat expanded; cv::dilate(mask, expanded, cv::getStructuringElement(cv::MORPH_RECT, {5, 5}));
        cv::findNonZero(expanded == 0, off);
        const auto select = [](const auto& all, auto& samples, size_t count) {
            count = std::min(count, all.size());
            for (size_t i = 0; i < count; ++i) samples.push_back(all[(i * all.size() + all.size() / 2) / count]);
        };
        select(on, c.on, 48); select(off, c.off, 24);
        cv::Mat strength; cv::resize(t.strength, strength, c.size, 0, 0, cv::INTER_NEAREST_EXACT);
        for (const auto p : c.on) { const int v = strength.at<unsigned char>(p); c.weights.push_back(std::max(1, v * v)); }
        std::stable_sort(on.begin(), on.end(), [&](auto a, auto b) { return strength.at<unsigned char>(a) > strength.at<unsigned char>(b); });
        for (const auto p : on) {
            bool apart = true;
            for (const auto prior : c.probes) apart &= cv::norm(p - prior) >= 2;
            if (apart) c.probes.push_back(p);
            if (c.probes.size() == 4) break;
        }
        cv::Mat labels, stats, centres;
        const int components = cv::connectedComponentsWithStats(mask, labels, stats, centres, 8);
        for (int i = 1; i < components; ++i) if (stats.at<int>(i, cv::CC_STAT_AREA) >= 2)
            c.pieces.push_back({{stats.at<int>(i, 0), stats.at<int>(i, 1), stats.at<int>(i, 2), stats.at<int>(i, 3)},
                {float(centres.at<double>(i, 0)), float(centres.at<double>(i, 1))}, stats.at<int>(i, cv::CC_STAT_AREA)});
        std::sort(c.pieces.begin(), c.pieces.end(), [](const auto& a, const auto& b) { return a.pixels > b.pixels; });
        if (c.pieces.size() > 6) c.pieces.resize(6);
        return !c.on.empty();
    };
    // Multi-scale compilation: nominal 1.0x plus 0.88x and 1.12x to tolerate FOV/resolution drift.
    constexpr std::array<double, 3> kRelScales = {1.0, 0.88, 1.12};
    for (const auto& t : source->entries) if (ids.count(t.id)) {
        std::vector<cv::Size> seenSizes;
        for (double rel : kRelScales) {
            const double effScale = std::clamp(scale * rel, 0.25, 3.0);
            CompiledReticle c;
            if (!buildOne(t, effScale, rel, c)) continue;
            if (std::find(seenSizes.begin(), seenSizes.end(), c.size) != seenSizes.end()) continue;
            seenSizes.push_back(c.size);
            result->entries.push_back(std::move(c));
        }
    }
    prior=source;priorIds=enabledIds;priorScale=scale;selection=result;return result;
}
std::optional<cv::Point2f> matchReticles(const FastCrosshairPixel* pixels,cv::Size size,
    cv::Point2f reference,const std::vector<TemplateCandidate>& candidates,const ReticleSelection& selection,int minimum,const std::vector<int>* active){
    double best=-1e20,second=-1e20;cv::Point2f point{},other{};
    std::array<int,64> bins;bins.fill(-1);std::vector<std::pair<double,int>> peaks;
    if(active){for(int index:*active){const int y=index/size.width,x=index-y*size.width,bin=std::min(7,y*8/size.height)*8+std::min(7,x*8/size.width);
        if(bins[bin]<0||(pixels[index].color&63)>(pixels[bins[bin]].color&63))bins[bin]=index;}
        for(int index:bins)if(index>=0){const int y=index/size.width,x=index-y*size.width;peaks.push_back({(pixels[index].color&63)*8-cv::norm(cv::Point2f(float(x),float(y))-reference)*.5,index});}
        std::sort(peaks.begin(),peaks.end(),[](auto a,auto b){return a.first>b.first;});if(peaks.size()>12)peaks.resize(12);}
    const auto present=[&](int x,int y){return x>=0&&y>=0&&x<size.width&&y<size.height&&pixels[y*size.width+x].color;};
    struct Visited {std::vector<unsigned int> positions;unsigned int epoch=0;};static thread_local Visited visited;
    visited.positions.resize(size.area());
    for(const auto& t:selection.entries){
        if(t.size.width>size.width||t.size.height>size.height)continue;
        if(++visited.epoch==0){std::fill(visited.positions.begin(),visited.positions.end(),0);visited.epoch=1;}
        double templateBest=-1e20;
        for(int stage=0;stage<2;++stage){
        if(stage==1&&templateBest>=995)break;
        std::vector<TemplateCandidate> proposals;if(stage==0)proposals=candidates;
        // Color can connect a reticle to a person or background. A bounded set
        // of strong pixels proposes translations independently of blob bounds.
        if(stage==1)for(const auto [score,index]:peaks)for(const auto probe:t.probes){const int y=index/size.width,x=index-y*size.width;const cv::Point origin{x-probe.x,y-probe.y};
            proposals.push_back({cv::Rect(origin,t.size),cv::Point2f(origin)+t.centroid,minimum});}
        for(const auto& c:proposals){if(c.pixels<minimum)continue;
            std::array<cv::Point2f,14> seeds;size_t count=0;
            const auto addSeeds=[&](cv::Rect box,cv::Point2f centre){
                if(c.bounds.width>box.width*1.35+4||c.bounds.height>box.height*1.35+4||c.bounds.width<box.width*.65-3||c.bounds.height<box.height*.65-3)return;
                seeds[count++]={c.bounds.x-box.x+(c.bounds.width-box.width)*.5f,c.bounds.y-box.y+(c.bounds.height-box.height)*.5f};seeds[count++]=c.centroid-centre;
            };
            addSeeds({0,0,t.size.width,t.size.height},t.centroid);for(const auto& part:t.pieces)addSeeds(part.bounds,part.centroid);
            for(size_t seedIndex=0;seedIndex<count;++seedIndex){const auto seed=seeds[seedIndex];for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){
                const int x=int(std::lround(seed.x))+dx,y=int(std::lround(seed.y))+dy;
                if(x<0||y<0||x+t.size.width>size.width||y+t.size.height>size.height)continue;
                auto& visit=visited.positions[y*size.width+x];if(visit==visited.epoch)continue;visit=visited.epoch;
                int exact=0,supported=0,seen=0,exactWeight=0,supportedWeight=0,totalWeight=0,colorQuality=0;bool rejected=false;
                for(size_t sample=0;sample<t.on.size();++sample){const auto p=t.on[sample];const int xx=x+p.x,yy=y+p.y,weight=t.weights[sample];totalWeight+=weight;
                    if(present(xx,yy)){++exact;++supported;exactWeight+=weight;supportedWeight+=weight;colorQuality+=pixels[yy*size.width+xx].color&63;}else {
                        bool found=false;for(int oy=-1;oy<=1&&!found;++oy)for(int ox=-1;ox<=1;++ox)if(present(xx+ox,yy+oy)){found=true;break;}
                        supported+=found;if(found)supportedWeight+=weight;}
                    ++seen;if(seen==12&&supportedWeight<totalWeight*.45){rejected=true;break;}}
                if(rejected||supportedWeight<totalWeight*.58||exactWeight<totalWeight*.36||!exact)continue;
                int negative=0;for(const auto p:t.off){const auto pixel=pixels[(y+p.y)*size.width+x+p.x];negative+=pixel.color&&(pixel.color&63)>=double(colorQuality)/exact*.8;}
                if(!t.off.empty()&&negative>int(t.off.size()*.65))continue;
                const cv::Point2f aim{float(x)+t.anchor.x,float(y)+t.anchor.y};
                const double scaleBonus = std::abs(t.scaleFactor - 1.0) < 0.02 ? 15.0 : 0.0;
                const double score=supported*200./t.on.size()+exact*800./t.on.size()-negative*12.-cv::norm(aim-reference)*.1+scaleBonus;
                templateBest=std::max(templateBest,score);
                if(score>best){if(cv::norm(aim-point)>6){second=best;other=point;}best=score;point=aim;}
                else if(cv::norm(aim-point)>6&&score>second){second=score;other=aim;}
            }
            }
        }
        }
    }
    if(best<-1e10||(second>-1e10&&best-second<8&&cv::norm(point-other)>6))return {};
    return point;
}

ReticleScaleFit fitReticleScale(const std::string& templateId, const cv::Mat& binaryMask, cv::Point2f reference,
    double minScale, double maxScale, double step) {
    ReticleScaleFit out;
    if (templateId.empty() || binaryMask.empty() || binaryMask.type() != CV_8UC1) return out;
    const int w = binaryMask.cols, h = binaryMask.rows;
    std::vector<FastCrosshairPixel> pixels(size_t(w) * size_t(h));
    std::vector<int> active;
    for (int y = 0; y < h; ++y) {
        const auto* row = binaryMask.ptr<unsigned char>(y);
        for (int x = 0; x < w; ++x) {
            if (row[x]) {
                const int idx = y * w + x;
                pixels[idx].color = static_cast<unsigned char>((1u << 6) | 48u);
                pixels[idx].value = 220;
                active.push_back(idx);
            }
        }
    }
    if (active.size() < 3) return out;

    cv::Mat labels, stats, centres;
    const int ncc = cv::connectedComponentsWithStats(binaryMask, labels, stats, centres, 8);
    std::vector<TemplateCandidate> cands;
    for (int i = 1; i < ncc; ++i) {
        const int area = stats.at<int>(i, cv::CC_STAT_AREA);
        if (area < 2) continue;
        cands.push_back({
            cv::Rect(stats.at<int>(i, 0), stats.at<int>(i, 1), stats.at<int>(i, 2), stats.at<int>(i, 3)),
            cv::Point2f(float(centres.at<double>(i, 0)), float(centres.at<double>(i, 1))),
            area
        });
    }

    minScale = std::clamp(minScale, 0.25, 3.0);
    maxScale = std::clamp(maxScale, minScale, 3.0);
    step = std::clamp(step, 0.02, 0.25);

    double bestMetric = -1e20;
    for (double s = minScale; s <= maxScale + 1e-6; s += step) {
        const auto sel = compileReticles(templateId, s);
        if (!sel || sel->entries.empty()) continue;
        // Evaluate only the nominal entry (scaleFactor == 1.0) at this candidate scale
        ReticleSelection single;
        for (const auto& e : sel->entries) {
            if (std::abs(e.scaleFactor - 1.0) < 0.02) { single.entries.push_back(e); break; }
        }
        if (single.entries.empty()) continue;
        const auto hit = matchReticles(pixels.data(), {w, h}, reference, cands, single, 2, &active);
        if (!hit) continue;
        // Score by exact overlap ratio on the matched template at this scale
        const auto& e = single.entries[0];
        const int ox = int(std::lround(hit->x - e.anchor.x));
        const int oy = int(std::lround(hit->y - e.anchor.y));
        int exact = 0, neg = 0;
        for (const auto& p : e.on) {
            const int xx = ox + p.x, yy = oy + p.y;
            if (xx >= 0 && yy >= 0 && xx < w && yy < h && binaryMask.at<unsigned char>(yy, xx)) ++exact;
        }
        for (const auto& p : e.off) {
            const int xx = ox + p.x, yy = oy + p.y;
            if (xx >= 0 && yy >= 0 && xx < w && yy < h && binaryMask.at<unsigned char>(yy, xx)) ++neg;
        }
        const double metric = (1000.0 * exact / std::max<size_t>(1, e.on.size()))
                            - (15.0 * neg)
                            - cv::norm(*hit - reference) * 0.5;
        if (metric > bestMetric) {
            bestMetric = metric;
            out.matched = true;
            out.scale = std::round(s * 100.0) / 100.0;
            out.score = metric;
            out.point = *hit;
        }
    }
    return out;
}
}
