#include "desktop.h"
#include "scheduling.h"
#include "cadence_queue.h"
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <thread>

namespace sender {
namespace {
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value) CloseHandle(value); }
};
struct Sender {
    std::shared_ptr<ndi::Runtime> rt;
    NDIlib_send_instance_t handle = nullptr;
    ~Sender() { if (handle) { rt->send_send_video_async_v2(handle, nullptr); rt->send_destroy(handle); } }
};
Buffer pattern(const Options& options, uint64_t tick, std::array<Buffer,6>& pool) {
    Buffer image;
    for (auto& entry : pool) if (!entry || entry.use_count() == 1) {
        if (!entry) {
            entry = std::make_shared<Pixels>(); entry->width = entry->height = options.side ? options.side : 416;
            entry->stride = entry->width*(options.uyvy?2:4);
            entry->format = options.uyvy?NDIlib_FourCC_video_type_UYVY:NDIlib_FourCC_video_type_BGRX;
            entry->bytes.resize(size_t(entry->stride)*entry->height);
        }
        image = entry; break;
    }
    if (!image) return {};
    if (options.uyvy) {
        const auto matrix = luma(image->width,image->height);
        const auto byte=[](float value) { return static_cast<unsigned char>(std::clamp(value+0.5f,0.0f,255.0f)); };
        for (int y=0;y<image->height;++y) for (int x=0;x<image->width;x+=2) {
            const float r0=float(x%256)/255, r1=float((x+1)%256)/255;
            const float g=float(y%256)/255, b=float(tick%256)/255;
            const float y0=matrix[0]*r0+matrix[1]*g+matrix[2]*b;
            const float y1=matrix[0]*r1+matrix[1]*g+matrix[2]*b, average=(y0+y1)*0.5f;
            auto* pair=image->bytes.data()+size_t(y)*image->stride+x*2;
            pair[0]=byte(128+112*(b-average)/(1-matrix[2])); pair[1]=byte(16+219*y0);
            pair[2]=byte(128+112*((r0+r1)*0.5f-average)/(1-matrix[0])); pair[3]=byte(16+219*y1);
        }
    } else for (int y = 0; y < image->height; ++y) for (int x = 0; x < image->width; ++x) {
        auto* pixel = image->bytes.data()+size_t(y)*image->stride+x*4;
        pixel[0] = static_cast<unsigned char>(tick); pixel[1] = static_cast<unsigned char>(y);
        pixel[2] = static_cast<unsigned char>(x); pixel[3] = 255;
    }
    image->sequence = tick+1; image->captured = Clock::now(); return image;
}
std::string captureReport(CaptureStats& stats, double elapsed) {
    const auto count = stats.frames.exchange(0);
    const double divisor = double(std::max<uint64_t>(count, 1));
    const auto acquired = stats.acquired.exchange(0);
    const double acquiredDivisor = double(std::max<uint64_t>(acquired, 1));
    const auto gpuSamples = stats.gpuSamples.exchange(0);
    const auto roiSamples=stats.roiGpuSamples.exchange(0);
    std::ostringstream s; s << std::fixed << std::setprecision(2)
        << "capture=" << count/elapsed << "fps desktop_updates=" << stats.updates.exchange(0)/elapsed
        << "fps merged=" << stats.merged.exchange(0)/elapsed << "/s acquire_timeout=" << stats.timeouts.exchange(0)/elapsed
        << "/s staging_busy=" << stats.busy.exchange(0) << " capacity_wait=" << stats.capacityWaits.exchange(0)/elapsed << "/s"
        << " readback_avg=" << stats.readbackMs.exchange(0)/divisor << "ms max=" << stats.readbackMax.exchange(0)
        << "ms map_avg=" << stats.mapMs.exchange(0)/divisor << "ms copy_avg=" << stats.copyMs.exchange(0)/divisor
        << "ms release_avg=" << stats.releaseMs.exchange(0)/acquiredDivisor
        << "ms gpu_work_avg=" << stats.gpuMs.exchange(0)/double(std::max<uint64_t>(gpuSamples, 1)) << "ms gpu_samples=" << gpuSamples
        << " roi_gpu_avg=" << stats.roiGpuMs.exchange(0)/double(std::max<uint64_t>(roiSamples,1)) << "ms roi_gpu_samples=" << roiSamples
        << " convert_avg=" << stats.convertMs.exchange(0)/divisor << "ms"
        << " acquire_avg=" << stats.acquireMs.exchange(0)/acquiredDivisor << "ms enqueue_avg=" << stats.enqueueMs.exchange(0)/acquiredDivisor
        << "ms source_age=" << stats.sourceAgeMs.exchange(0)/acquiredDivisor << "ms source_gap=" << stats.sourceGapMs.exchange(0)/acquiredDivisor << "ms"
        << " acquired=" << acquired/elapsed << "fps readback_skipped=" << stats.skipped.exchange(0)/elapsed << "/s";
    return s.str();
}
}
void run(const Options& options, HANDLE stop, const Report& callback) {
    Diagnostics diagnostic(options);
    try {
    const Report report = [&](const std::string& line) {
        diagnostic.message(line);
        callback(line);
    };
    report(std::string(BuildVersion)+"; diagnostic directory: "+diagnostic.pathUtf8());
    report("Actual configuration: target_fps="+std::to_string(options.fps)+" monitor="+std::to_string(options.monitor)+
        " roi_side="+std::to_string(options.side)+" format="+(options.uyvy?"UYVY":"RGB")+" conversion="+(options.uyvy?(options.gpuUyvy?"GPU":"CPU SSE2"):"none")+
        " capture_only="+std::to_string(options.captureOnly)+" capture_rate=uncapped send_pacing="+
        (options.latestFrame?"latest_arrival":"fixed_deadline")+" NDI_clock=off; per-frame logging active.");
    if(options.acquireOnly) report("Surface-only diagnostic: no ROI copy, GPU fence/readback, CPU conversion, NDI encoding or video transmission.");
    diagnostic.record("thread_sender",0,0,Clock::now());
    ThreadScheduling senderScheduling(diagnostic,"scheduler_sender",L"Distribution","Distribution",!options.normalScheduling);
    Sender sender;
    if (!options.captureOnly) {
        std::string error; sender.rt = ndi::Runtime::Load(error);
        if (!sender.rt) throw std::runtime_error(error);
        using Version = const char*(*)();
        auto version=reinterpret_cast<Version>(GetProcAddress(GetModuleHandleW(L"Processing.NDI.Lib.x64.dll"),"NDIlib_version"));
        if(version) report(std::string("NDI runtime: ")+version());
        NDIlib_send_create_t create; create.p_ndi_name = options.name.c_str(); create.clock_video = create.clock_audio = false;
        sender.handle = sender.rt->send_create(&create);
        if (!sender.handle) throw std::runtime_error("Cannot create NDI sender");
        const auto* source = sender.rt->send_get_source_name(sender.handle);
        report(std::string("NDI source: ")+(source && source->p_ndi_name ? source->p_ndi_name : options.name));
    } else report("DXGI capture-only diagnostic: no NDI encoder or network sender");
    Handle newFrame{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    if (!newFrame.value) throw std::runtime_error("Cannot create frame event");
    CadenceQueue<Buffer,3> frames(options.latestFrame?1:3);
    CaptureStats stats;
    const auto started = Clock::now();
    std::atomic<uint64_t> measuredFrames{0};
    std::atomic<bool> connected{options.captureOnly}, failed{false};
    std::atomic<uint64_t> epoch{1};
    std::atomic<uint64_t> overwrittenMailbox{0};
    const auto discard = [&](const char* reason, const Buffer& image) {
        if (image) diagnostic.record(reason,image->epoch,image->sequence,Clock::now());
    };
    Buffer inFlight;
    const auto interval = std::chrono::nanoseconds(1000000000LL/options.fps);
    std::thread producer([&] {
        try {
            diagnostic.record("thread_acquisition",0,0,Clock::now());
            ThreadScheduling acquisitionScheduling(diagnostic,"scheduler_acquisition",L"Capture","Capture",!options.normalScheduling);
            std::unique_ptr<Desktop> desktop;
            Timer timer; std::array<Buffer,6> pool;
            const auto patternInterval=std::chrono::nanoseconds(1000000000LL/(options.patternFps?options.patternFps:options.fps));
            auto patternStart = Clock::now(); uint64_t tick = 0; bool wasConnected = false;
            std::atomic<bool> readerFailed{false};
            std::string readerError;
            auto publish = [&](Buffer image) {
                if (!image) return;
                if (options.pattern) image->ready=Clock::now();
                image->epoch = epoch.load(); ++stats.frames;
                if (Clock::now()-started >= std::chrono::seconds(2)) ++measuredFrames;
                image->metadata = "<apotheosis session=\""+diagnostic.sessionId()+"\" epoch=\""+std::to_string(image->epoch)+"\" frame=\""+std::to_string(image->sequence)+"\"/>";
                const auto publishStart=Clock::now();
                diagnostic.record("publish",image->epoch,image->sequence,publishStart,{{"capture_ms",diagnostic.ms(image->captured)},{"ready_ms",diagnostic.ms(image->ready)}});
                if (!options.captureOnly) {
                    const auto replacement=image->sequence;
                    if (auto old=frames.publishAndTakeDisplaced(std::move(image))) {
                        ++overwrittenMailbox;
                        diagnostic.record("drop_mailbox",(*old)->epoch,(*old)->sequence,publishStart,{{"replaced_by",double(replacement)}});
                    }
                    SetEvent(newFrame.value);
                }
            };
            // Join before destroying the publish callback or Desktop it uses.
            std::jthread reader;
            while (!stopped(stop)) {
                if (!connected) {
                    if (wasConnected) {
                        reader = {}; readerFailed = false; readerError.clear();
                        desktop.reset(); ++epoch; while(auto old=frames.take()) discard("discard_disconnect_mailbox",*old); tick = 0;
                    }
                    wasConnected = false; patternStart = Clock::now();
                    WaitForSingleObject(stop, 100); continue;
                }
                wasConnected = true;
                Buffer image;
                if (options.pattern) {
                    if (options.staticPattern && tick) { WaitForSingleObject(stop, 20); continue; }
                    if (!options.staticPattern&&!options.patternRefresh) tick = std::max(tick, uint64_t((Clock::now()-patternStart)/patternInterval));
                    const auto jitter = options.jitter && (tick % 2) ? std::chrono::microseconds(900) : std::chrono::microseconds(0);
                    auto patternOffset=patternInterval*tick;
                    if(options.patternRefresh) {
                        const auto refresh=std::chrono::nanoseconds(1000000000LL/options.patternRefresh);
                        patternOffset=refresh*((patternOffset+refresh-std::chrono::nanoseconds(1))/refresh);
                    }
                    timer.wait(patternStart+patternOffset+jitter, stop);
                    if (stopped(stop)) break;
                    image = pattern(options, tick++, pool);
                } else {
                    try {
                        if (readerFailed.load(std::memory_order_acquire)) throw std::runtime_error(readerError);
                        if (!desktop) {
                            desktop = std::make_unique<Desktop>(options, stats, report, diagnostic, epoch.load());
                            report(options.serialCapture ? "Capture scheduling: serial diagnostic." :
                                options.legacyCapture ? "Capture scheduling: legacy shared-context polling; at most two pending frames." :
                                options.splitCapture ? "Capture scheduling: independent acquisition/readback devices; keyed shared ROI; four pending slots." :
                                "Capture scheduling: direct ROI to staging on one device; synchronized DXGI/D3D; CPU conversion outside API lock; adaptive wait; four pending slots.");
                            if (!options.serialCapture && !options.acquireOnly) {
                                reader = std::jthread([&](std::stop_token token) {
                                    try {
                                        diagnostic.record("thread_readback",epoch.load(),0,Clock::now());
                                        ThreadScheduling readbackScheduling(diagnostic,"scheduler_readback",L"Capture","Capture",!options.normalScheduling);
                                        while (!token.stop_requested() && !stopped(stop)) {
                                            if (auto ready = desktop->readLatest()) publish(std::move(ready));
                                            else desktop->waitForGpu(stop);
                                        }
                                    } catch (const std::exception& e) {
                                        // A device/mode change uses the same
                                        // capture recreation path as Acquire.
                                        readerError = e.what();
                                        readerFailed.store(true, std::memory_order_release);
                                    }
                                });
                            }
                        }
                        if (!options.serialCapture) {
                            if (desktop->hasCapacity()) {
                                const auto timeout=desktop->acquisitionTimeout();
                                if (!desktop->capture(timeout) && !timeout) {
                                    const auto begin=Clock::now(); const auto deadline=begin+std::chrono::microseconds(200);
                                    const auto wake=timer.wait(deadline,stop);
                                    diagnostic.record("wait_acquire_poll",epoch.load(),0,begin,{{"wake",double(wake)},{"oversleep_ms",std::max(0.0,std::chrono::duration<double,std::milli>(Clock::now()-deadline).count())}});
                                }
                            }
                            else desktop->waitForSlot(stop);
                            continue;
                        }
                        if (desktop->hasPending()) {
                            image = desktop->readLatest();
                            if (!image) { desktop->waitForGpu(stop); continue; }
                        } else {
                            desktop->capture(4);
                            image = desktop->readLatest();
                        }
                    } catch (const std::exception& e) {
                        const std::string error = e.what();
                        reader = {}; readerFailed = false; readerError.clear();
                        desktop.reset(); ++epoch; while(auto old=frames.take()) discard("discard_reset_mailbox",*old);
                        diagnostic.record("capture_reset",epoch.load(),0,Clock::now());
                        report("Capture unavailable; retry in 1 second: "+error);
                        WaitForSingleObject(stop, 1000); continue;
                    }
                }
                publish(std::move(image));
            }
        } catch (const std::exception& e) { report(e.what()); failed = true; SetEvent(stop); }
        while(auto old=frames.take()) discard("discard_stop_mailbox",*old);
        frames.close(); SetEvent(newFrame.value);
    });
    struct Cleanup {
        std::thread& worker; HANDLE stop; Sender& sender; Buffer& inFlight;
        ~Cleanup() {
            SetEvent(stop); if (worker.joinable()) worker.join();
            if (sender.handle) sender.rt->send_send_video_async_v2(sender.handle, nullptr);
            inFlight.reset();
        }
    } cleanup{producer, stop, sender, inFlight};
    Timer timer;
    Buffer latest;
    bool fresh = false;
    uint64_t sent = 0, freshSent = 0, invalidated = 0, overwrittenPending = 0, missedSendSlots = 0;
    double submitMs = 0, submitMax = 0, ageMax = 0, readyWaitMs = 0, captureAgeMs = 0;
    auto lastStats = started, sendDeadline = started;
    bool cadenceArmed = false;
    // Keep up to three ready images in order. A 165fps game on a 240Hz desktop
    // can arrive at alternating ~4/8ms gaps. Sampling only the latest image at
    // every 6.06ms discards a short-gap pair and repeats at the next long gap.
    // New arrivals do not move the fixed output clock. Old queued images are
    // bounded both by capacity and by age after a real sender stall.
    report(std::string("Send pacing: ")+(options.latestFrame?"latest arrival; ready queue capacity=1; no scheduled repeats":"fixed deadline; ready queue capacity=3; fresh/repeat counted separately")+"; interval_ms="+
        std::to_string(std::chrono::duration<double,std::milli>(interval).count())+"; target_fps="+std::to_string(options.fps));
    int previousConnections = -1;
    while (!stopped(stop)) {
        auto now = Clock::now();
        if (options.seconds && now-started >= std::chrono::seconds(options.seconds)) break;
        if (options.captureOnly) {
            timer.wait(now+std::chrono::milliseconds(50), stop);
        } else {
            const auto connectionStart=Clock::now();
            const int connections = sender.rt->send_get_no_connections(sender.handle, 0);
            if(Clock::now()-connectionStart>std::chrono::microseconds(100))
                diagnostic.record("connection_query_slow",epoch.load(),0,connectionStart,{{"connections",double(connections)}});
            if (connections != previousConnections) {
                diagnostic.record("connections",epoch.load(),0,connectionStart,{{"connections",double(connections)}});
                report(connections > 0 ? "Receiver connected; DXGI capture active." : "Waiting for receiver connection; DXGI capture paused (zero capture/send is expected).");
                previousConnections = connections;
            }
            connected = connections > 0;
            if (!connected) {
                while(auto old=frames.take()) discard("discard_disconnect_mailbox",*old);
                if(fresh) discard("discard_disconnect_pending",latest);
                latest.reset(); fresh = false;
                cadenceArmed = false;
                WaitForSingleObject(stop, 100);
            } else {
                const auto currentEpoch = epoch.load();
                if (latest && latest->epoch != currentEpoch) { if(fresh) discard("discard_epoch_pending",latest); latest.reset(); fresh = false; cadenceArmed = false; }
                now = Clock::now();
                // Consume on an output slot, not on every early producer wake.
                if(options.latestFrame||!cadenceArmed||now>=sendDeadline) {
                    while(auto pending=frames.take()) {
                        if((*pending)->epoch!=currentEpoch) { ++invalidated; discard("discard_epoch_mailbox",*pending); continue; }
                        if(now-(*pending)->ready>interval*3&&!frames.empty()) {
                            ++overwrittenPending; discard("discard_stale_pending",*pending); continue;
                        }
                        latest=std::move(*pending); fresh=true;
                        diagnostic.record("take",latest->epoch,latest->sequence,Clock::now(),
                            {{"ready_to_take_ms",std::chrono::duration<double,std::milli>(Clock::now()-latest->ready).count()}});
                        break;
                    }
                }
                if(latest&&!cadenceArmed) { sendDeadline=now; cadenceArmed=true; }
                if (latest && (options.latestFrame?fresh:now>=sendDeadline)) {
                    // A whole-period scheduler/NDI stall cannot be repaired by
                    // bursting stale images. Report the missed slots and send
                    // the newest image on the current clock slot instead.
                    const auto missed=options.latestFrame?0:(now-sendDeadline)/interval;
                    if(!options.latestFrame&&missed>0) {
                        diagnostic.record("send_missed_slots",latest->epoch,latest->sequence,now,
                            {{"missed",double(missed)},{"deadline_ms",diagnostic.ms(sendDeadline)},
                             {"lateness_ms",std::chrono::duration<double,std::milli>(now-sendDeadline).count()}});
                        missedSendSlots+=uint64_t(missed);
                        sendDeadline+=interval*missed;
                    }
                    NDIlib_video_frame_v2_t video;
                    video.xres = latest->width; video.yres = latest->height; video.FourCC = latest->format;
                    video.line_stride_in_bytes = latest->stride; video.p_data = latest->bytes.data();
                    video.frame_rate_N = options.fps; video.frame_rate_D = 1;
                    video.picture_aspect_ratio = float(latest->width)/latest->height;
                    video.frame_format_type = NDIlib_frame_format_type_progressive;
                    video.timecode = NDIlib_send_timecode_synthesize;
                    // Pixels and metadata remain owned through the next async call.
                    video.p_metadata = latest->metadata.c_str();
                    const auto begin = Clock::now();
                    sender.rt->send_send_video_async_v2(sender.handle, &video);
                    const auto submitted=Clock::now();
                    diagnostic.record(fresh?"send_fresh":"send_repeat",latest->epoch,latest->sequence,begin,
                        {{"capture_ms",diagnostic.ms(latest->captured)},{"ready_ms",diagnostic.ms(latest->ready)},
                         {"capture_to_send_ms",std::chrono::duration<double,std::milli>(begin-latest->captured).count()},
                         {"ready_to_send_ms",std::chrono::duration<double,std::milli>(begin-latest->ready).count()},
                         {"call_ms",std::chrono::duration<double,std::milli>(submitted-begin).count()},
                         {"scheduled_ms",options.latestFrame?diagnostic.ms(latest->ready):diagnostic.ms(sendDeadline)},
                         {"lateness_ms",options.latestFrame?0.0:std::max(0.0,std::chrono::duration<double,std::milli>(begin-sendDeadline).count())},
                         {"previous_buffer_age_ms",inFlight?std::chrono::duration<double,std::milli>(submitted-inFlight->captured).count():-1},
                         {"ndi_fourcc",double(video.FourCC)},{"stride",double(video.line_stride_in_bytes)},
                         {"input_bytes",double(latest->bytes.size())},{"connections",double(connections)}});
                    inFlight = latest;
                    const double ms = std::chrono::duration<double,std::milli>(submitted-begin).count();
                    submitMs += ms; submitMax = std::max(submitMax, ms);
                    if (fresh) {
                        ++freshSent;
                        const double age=std::chrono::duration<double,std::milli>(begin-latest->captured).count();
                        ageMax = std::max(ageMax,age); captureAgeMs += age;
                        readyWaitMs += std::chrono::duration<double,std::milli>(begin-latest->ready).count();
                    }
                    if(!options.latestFrame) sendDeadline += interval;
                    fresh = false; ++sent;
                }
                now = Clock::now();
                auto deadline = now+std::chrono::milliseconds(50);
                if (latest&&!options.latestFrame) deadline = sendDeadline;
                if (options.seconds) deadline = std::min(deadline, started+std::chrono::seconds(options.seconds));
                const auto waitStart=Clock::now();
                const auto wake=timer.wait(deadline, stop, newFrame.value);
                diagnostic.record("wait_send",currentEpoch,latest?latest->sequence:0,waitStart,
                    {{"reason",latest?(fresh?1.0:2.0):3.0},{"wake",double(wake)},{"deadline_ms",diagnostic.ms(deadline)},
                     {"oversleep_ms",wake==WAIT_OBJECT_0+1?std::max(0.0,std::chrono::duration<double,std::milli>(Clock::now()-deadline).count()):0}});
            }
        }
        now = Clock::now();
        if (now-lastStats >= std::chrono::seconds(2)) {
            const double elapsed = std::chrono::duration<double>(now-lastStats).count();
            std::ostringstream text; text << captureReport(stats, elapsed) << std::fixed << std::setprecision(2)
                << " send=" << sent/elapsed << "fps fresh=" << freshSent/elapsed << "fps repeat=" << (sent-freshSent)/elapsed
                << "fps invalidated=" << invalidated << " submit_avg=" << (sent ? submitMs/sent : 0)
                << "ms submit_max=" << submitMax << "ms capture_age_max=" << ageMax << "ms target_fps=" << options.fps
                << " queue_wait_avg="<<(freshSent?readyWaitMs/freshSent:0)<<"ms capture_to_send_avg="<<(freshSent?captureAgeMs/freshSent:0)
                << "ms mode="<<(options.latestFrame?"latest":"buffered")
                << " mailbox_overwritten="<<overwrittenMailbox.exchange(0)<<" pending_overwritten="<<overwrittenPending<<" send_missed_slots="<<missedSendSlots
                << " trace_dropped="<<diagnostic.dropped()<<" field_overflow="<<diagnostic.fieldOverflow()<<" trace_io_failed="<<diagnostic.ioFailed();
            report(text.str()); lastStats = now; sent = freshSent = invalidated = overwrittenPending = missedSendSlots = 0; submitMs = submitMax = ageMax = readyWaitMs = captureAgeMs = 0;
        }
    }
    // Join before the diagnostic writer is drained, including the last partial
    // reporting interval and frames still in the GPU/mailbox.
    SetEvent(stop); if(producer.joinable()) producer.join();
    if(fresh) discard("discard_stop_pending",latest);
    if(sender.handle) {
        const auto begin=Clock::now(); sender.rt->send_send_video_async_v2(sender.handle,nullptr);
        diagnostic.record("send_flush",epoch.load(),inFlight?inFlight->sequence:0,begin); inFlight.reset();
    }
    if (options.captureOnly) {
        const double seconds = std::chrono::duration<double>(Clock::now()-started).count()-2.0;
        if (seconds > 0 && !options.acquireOnly) report("Capture-only complete: warmup=2s measured="+std::to_string(seconds)+
            "s fresh_capture="+std::to_string(measuredFrames.load()/seconds)+"fps. No NDI encoding/network; compare with the same moving game scene.");
    }
    if (failed) throw std::runtime_error("Capture worker failed");
    diagnostic.record("session_stop",epoch.load(),0,Clock::now());
    report("Test stopped. Saving detailed trace and summary: "+diagnostic.pathUtf8());
    diagnostic.complete();
    if(diagnostic.ioFailed()||diagnostic.dropped()||diagnostic.fieldOverflow()) callback("WARNING: incomplete diagnostics; preserve this session. See trace_io_failed / trace_dropped / field_overflow.");
    else callback("Detailed trace saved successfully: "+diagnostic.pathUtf8());
    } catch(const std::exception& e) { diagnostic.message(std::string("FATAL: ")+e.what()); throw; }
}
}
