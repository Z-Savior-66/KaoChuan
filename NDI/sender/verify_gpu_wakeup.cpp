#include "desktop.h"
#include <iostream>
#include <thread>
#include <cmath>

namespace sender {
// Reproduce the reader's stalled-fence state. No frame is acquired or sent.
// Exercise the real wait with new submissions arriving before GPU completion,
// including repeated wakes for the same still-incomplete target and stopping.
class ReadbackWakeVerifier {
public:
    // Exercise the production direct/shared ROI Map/CPU-conversion path with
    // our own pixels. No AcquireNextFrame call, desktop pixels or NDI send.
    static void pixels(Desktop& desktop) {
        if(!desktop.cpuConverter_||desktop.converter_) throw std::runtime_error("CPU conversion path was not selected");
        const auto stop=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if(!stop) throw std::runtime_error("Create pixel verifier stop");
        struct Close { HANDLE value; ~Close() {CloseHandle(value);} } close{stop};
        const auto matrix=luma(desktop.width_,desktop.height_);
        const bool rgba=desktop.sourceFormat_==DXGI_FORMAT_R8G8B8A8_UNORM;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=desktop.width_; desc.Height=desktop.height_; desc.MipLevels=desc.ArraySize=1;
        desc.Format=desktop.sourceFormat_; desc.SampleDesc.Count=1;
        ComPtr<ID3D11Texture2D> input;
        check(desktop.device_->CreateTexture2D(&desc,nullptr,&input),"Create direct verifier input");
        std::vector<unsigned char> source(size_t(desktop.width_)*desktop.height_*4);
        const auto byte=[](double v) {return static_cast<unsigned char>(std::floor(v+.5));};
        for(int frame=0;frame<32;++frame) {
            for(int y=0;y<desktop.height_;++y) for(int x=0;x<desktop.width_;++x) {
                auto* p=source.data()+(size_t(y)*desktop.width_+x)*4;
                p[0]=static_cast<unsigned char>(x+frame*3); p[1]=static_cast<unsigned char>(y+frame*7);
                p[2]=static_cast<unsigned char>(x+y+frame*11); p[3]=static_cast<unsigned char>(frame);
            }
            auto& slot=desktop.staging_[frame%desktop.staging_.size()];
            if(slot.pending) throw std::runtime_error("Synthetic ROI unavailable");
            slot.sequence=++desktop.sequence_; slot.captured=Clock::now();
            if(desktop.splitDevices_) {
                if(!SharedRoi::acquire(slot.shared->writeMutex.Get(),0,5)) throw std::runtime_error("Synthetic shared ROI unavailable");
                desktop.captureContext_->UpdateSubresource(slot.shared->writeTexture.Get(),0,nullptr,source.data(),desktop.width_*4,0);
                check(slot.shared->writeMutex->ReleaseSync(1),"Release synthetic ROI");
                desktop.captureContext_->Flush();
            } else {
                std::lock_guard lock(desktop.pipelineMutex_);
                desktop.context_->UpdateSubresource(input.Get(),0,nullptr,source.data(),desktop.width_*4,0);
                desktop.context_->CopyResource(slot.texture.Get(),input.Get());
                check(desktop.context4_->Signal(desktop.fence_.Get(),slot.sequence),"Signal direct verifier fence");
                desktop.context_->Flush();
                slot.readbackSubmitted=Clock::now();
            }
            slot.pending=true; slot.copyQueued=!desktop.splitDevices_; slot.timed=false;
            SetEvent(desktop.submitted_);
            Buffer pixels; const auto deadline=Clock::now()+std::chrono::seconds(2);
            while(!(pixels=desktop.readLatest())) {
                if(Clock::now()>deadline) throw std::runtime_error("Synthetic readback timed out");
                desktop.waitForGpu(stop);
            }
            if(pixels->sequence!=slot.sequence||pixels->format!=NDIlib_FourCC_video_type_UYVY||pixels->stride!=desktop.width_*2)
                throw std::runtime_error("Wrong CPU UYVY output");
            for(int y=0;y<desktop.height_;++y) for(int x=0;x<desktop.width_;x+=2) {
                const auto* a=source.data()+(size_t(y)*desktop.width_+x)*4; const auto* b=a+4;
                const int red=rgba?0:2,blue=rgba?2:0;
                const double ya=matrix[0]*double(a[red])+matrix[1]*double(a[1])+matrix[2]*double(a[blue]);
                const double yb=matrix[0]*double(b[red])+matrix[1]*double(b[1])+matrix[2]*double(b[blue]);
                const double mean=(ya+yb)*.5;
                const unsigned char expected[]{byte(128+112*((a[blue]+b[blue])*.5-mean)/(255*(1-matrix[2]))),
                    byte(16+219*ya/255),byte(128+112*((a[red]+b[red])*.5-mean)/(255*(1-matrix[0]))),byte(16+219*yb/255)};
                const auto* actual=pixels->bytes.data()+size_t(y)*pixels->stride+x*2;
                for(int i=0;i<4;++i) if(std::abs(int(actual[i])-int(expected[i]))>1)
                    throw std::runtime_error("Synthetic readback pixel mismatch");
            }
        }
        std::cout<<(desktop.splitDevices_?"Shared":"Direct")<<" CPU UYVY: 32 synthetic ROI frames passed (no desktop acquisition or NDI send)\n";
    }
    static void concurrent(Desktop& desktop) {
        if(!desktop.directReadback_||desktop.splitDevices_) throw std::runtime_error("Direct path required");
        const auto stop=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        struct Close { HANDLE value; ~Close() {CloseHandle(value);} } close{stop};
        if(!stop) throw std::runtime_error("Create concurrent verifier stop");
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=desktop.width_; desc.Height=desktop.height_; desc.MipLevels=desc.ArraySize=1;
        desc.Format=desktop.sourceFormat_; desc.SampleDesc.Count=1;
        ComPtr<ID3D11Texture2D> input;
        check(desktop.device_->CreateTexture2D(&desc,nullptr,&input),"Create concurrent verifier input");
        std::atomic<bool> done{false}; std::string producerError;
        const auto base=desktop.sequence_; constexpr uint64_t count=192;
        std::jthread producer([&](std::stop_token token) {
            try {
                std::vector<unsigned char> source(size_t(desktop.width_)*desktop.height_*4);
                for(uint64_t frame=1;frame<=count&&!token.stop_requested();++frame) {
                    const auto deadline=Clock::now()+std::chrono::seconds(2);
                    while(!desktop.hasCapacity()) {
                        desktop.waitForSlot(stop);
                        if(token.stop_requested()) return;
                        if(Clock::now()>deadline) throw std::runtime_error("Concurrent ring stalled");
                    }
                    for(int y=0;y<desktop.height_;++y) for(int x=0;x<desktop.width_;++x) {
                        auto* p=source.data()+(size_t(y)*desktop.width_+x)*4;
                        p[0]=static_cast<unsigned char>(x+frame*3); p[1]=static_cast<unsigned char>(y+frame*7);
                        p[2]=static_cast<unsigned char>(x+y+frame*11); p[3]=255;
                    }
                    std::lock_guard lock(desktop.pipelineMutex_);
                    auto found=std::find_if(desktop.staging_.begin(),desktop.staging_.end(),[](const auto& s){return !s.pending;});
                    if(found==desktop.staging_.end()) throw std::runtime_error("Concurrent slot reservation lost");
                    auto& slot=*found;
                    desktop.context_->UpdateSubresource(input.Get(),0,nullptr,source.data(),desktop.width_*4,0);
                    desktop.context_->CopyResource(slot.texture.Get(),input.Get());
                    slot.sequence=++desktop.sequence_; slot.captured=Clock::now(); slot.timed=false;
                    check(desktop.context4_->Signal(desktop.fence_.Get(),slot.sequence),"Signal concurrent fence");
                    desktop.context_->Flush(); slot.readbackSubmitted=Clock::now();
                    slot.pending=true; slot.copyQueued=true; SetEvent(desktop.submitted_);
                }
            } catch(const std::exception& e) {producerError=e.what();}
            done.store(true,std::memory_order_release);
        });
        Buffer retained; std::vector<unsigned char> retainedBytes;
        uint64_t last=base,read=0; const auto deadline=Clock::now()+std::chrono::seconds(10);
        const auto matrix=luma(desktop.width_,desktop.height_);
        const bool rgba=desktop.sourceFormat_==DXGI_FORMAT_R8G8B8A8_UNORM;
        const auto byte=[](double v) {return int(std::floor(v+.5));};
        while(!done.load(std::memory_order_acquire)||desktop.hasPending()) {
            if(Clock::now()>deadline) throw std::runtime_error("Concurrent reader stalled");
            auto pixels=desktop.readLatest();
            if(!pixels) {desktop.waitForGpu(stop); continue;}
            if(pixels->sequence<=last) throw std::runtime_error("Duplicate or reordered new frame");
            if(retained&&retained->bytes!=retainedBytes) throw std::runtime_error("Retained NDI buffer was overwritten");
            const auto frame=pixels->sequence-base;
            for(int y=0;y<desktop.height_;++y) for(int x=0;x<desktop.width_;x+=2) {
                const auto component=[&](int px,int c) {return double(static_cast<unsigned char>(c==0?px+frame*3:c==1?y+frame*7:px+y+frame*11));};
                const int r=rgba?0:2,b=rgba?2:0;
                const double ya=matrix[0]*component(x,r)+matrix[1]*component(x,1)+matrix[2]*component(x,b);
                const double yb=matrix[0]*component(x+1,r)+matrix[1]*component(x+1,1)+matrix[2]*component(x+1,b),mean=(ya+yb)*.5;
                const int expected[]{byte(128+112*((component(x,b)+component(x+1,b))*.5-mean)/(255*(1-matrix[2]))),byte(16+219*ya/255),
                    byte(128+112*((component(x,r)+component(x+1,r))*.5-mean)/(255*(1-matrix[0]))),byte(16+219*yb/255)};
                const auto* actual=pixels->bytes.data()+size_t(y)*pixels->stride+x*2;
                for(int i=0;i<4;++i) if(std::abs(int(actual[i])-expected[i])>1) throw std::runtime_error("Concurrent mapped pixels corrupted");
            }
            retained=pixels; retainedBytes=pixels->bytes; last=pixels->sequence; ++read;
        }
        producer.join();
        if(!producerError.empty()) throw std::runtime_error(producerError);
        if(last!=base+count||!read) throw std::runtime_error("Final concurrent frame was lost");
        std::cout<<"Concurrent direct ROI: "<<count<<" submissions, "<<read<<" fresh readbacks, final frame and retained buffers verified\n";
    }
    static void run(Desktop& desktop) {
        if(!desktop.fence_) throw std::runtime_error("GPU fence required for wake verifier");
        const auto stop=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if(!stop) throw std::runtime_error("Create verifier stop");
        struct Close { HANDLE value; ~Close() {CloseHandle(value);} } close{stop};
        for(auto& slot:desktop.staging_) {
            slot.pending=true; slot.copyQueued=true; slot.sequence=1; slot.captured=Clock::now();
        }
        if(desktop.hasCapacity()||desktop.pendingLimit()!=4) throw std::runtime_error("Full ring was not bounded at four");
        for(size_t i=1;i<desktop.staging_.size();++i) desktop.staging_[i].pending=false;
        if(!desktop.hasCapacity()) throw std::runtime_error("Ring cannot progress with free slots");
        if(desktop.fence_->GetCompletedValue()!=0) throw std::runtime_error("Unexpected fence completion");
        for(int i=0;i<10;++i) {
            std::jthread poster([&] {
                SetEvent(desktop.submitted_);
            });
            // An event posted while GPU work is incomplete must survive until
            // the reader enters its wait. Avoid a sleep-based scheduling race.
            poster.join();
            desktop.waitForGpu(stop);
            if(desktop.completionTarget_!=1||desktop.fence_->GetCompletedValue()!=0)
                throw std::runtime_error("Submission wake lost its outstanding GPU notification");
        }
        SetEvent(desktop.completion_); desktop.waitForGpu(stop);
        if(desktop.completionTarget_!=1) throw std::runtime_error("Stale completion lost the current notification");
        SetEvent(stop); desktop.waitForGpu(stop);
        for(auto& slot:desktop.staging_) slot.pending=false;
    }
};
}
int main() {
    try {
        for(bool split:{false,true}) {
            sender::Options options; options.captureOnly=true; options.splitCapture=split;
            sender::CaptureStats stats; sender::Diagnostics diagnostic(options);
            sender::Desktop desktop(options,stats,[](const std::string&){},diagnostic,1);
            sender::ReadbackWakeVerifier::run(desktop);
            sender::ReadbackWakeVerifier::pixels(desktop);
            if(!split) sender::ReadbackWakeVerifier::concurrent(desktop);
            diagnostic.complete();
            if(diagnostic.dropped()||diagnostic.ioFailed()||diagnostic.fieldOverflow()) throw std::runtime_error("Incomplete wake trace");
            std::cout<<"Wake verification trace: "<<diagnostic.pathUtf8()<<"\n";
        }
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<"\n"; return 1;}
}
