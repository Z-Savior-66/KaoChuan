#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace runtime::kx {
// Disabled sessions take only an atomic load; recording never performs file I/O.
inline std::atomic<bool> recording{false};
inline bool enabled() noexcept { return recording.load(std::memory_order_relaxed); }
enum class PixelFormat { Nv12, Yuy2, Bgr24, Bgra32, Unsupported };
struct Layout {
    int width=0,height=0,stride=0;
    PixelFormat format=PixelFormat::Unsupported;
};
struct Box { float x=0,y=0,w=0,h=0,confidence=0; int classId=-1; };
struct ControlRecord {
    int64_t captureNs=0,timeNs=0;
    uint64_t sequence=0;
    int hotkey=-1,candidates=0,idle=0,targetId=-1,targetClass=-1,lockState=0;
    int dx=0,dy=0;
    bool fresh=false,crossFresh=false,hasTarget=false,engaged=false,ready=false,waiting=false;
    const char* gate="before_controller";
};
struct Status {
    bool active=false,saving=false;
    uint64_t received=0,images=0,inferences=0,controls=0,sends=0,clips=0,dropped=0;
    double seconds=0;
    std::filesystem::path report;
    std::string error;
};
bool start(const std::filesystem::path& parent,unsigned durationSeconds=90);
void stop();
void shutdown();
Status status();
void frame(const uint8_t* bytes,size_t size,Layout layout,int64_t captureNs,const char* backend) noexcept;
void missingFrame(int64_t captureNs,const char* backend) noexcept;
void inference(int64_t captureNs,uint64_t sequence,int width,int height,int mode,int hotkey,
               const Box* boxes,size_t count) noexcept;
void control(const ControlRecord& row) noexcept;
void send(int64_t captureNs,int dx,int dy,bool success,int64_t beginNs,int64_t endNs) noexcept;
class ControlScope {
public:
    ControlRecord row;
    explicit ControlScope(int64_t capture,uint64_t seq):active_(enabled()) {
        row.captureNs=capture;row.sequence=seq;
    }
    ~ControlScope(){if(active_)control(row);}
private: bool active_;
};
}
