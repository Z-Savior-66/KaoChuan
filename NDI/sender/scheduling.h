#pragma once
#include "diagnostics.h"
#include <avrt.h>

namespace sender {
// Runtime, per-thread scheduling only. No process priority, CPU affinity,
// system service, power plan or MMCSS registry values are modified.
class ThreadScheduling {
public:
    ThreadScheduling(Diagnostics& diagnostic,const char* event,const wchar_t* task,const char* label,bool enabled)
        : original_(GetThreadPriority(GetCurrentThread())) {
        DWORD index=0,registrationError=0,priorityError=0,fallbackError=0;
        if(enabled&&task) {
            task_=AvSetMmThreadCharacteristicsW(task,&index);
            if(!task_) registrationError=GetLastError();
            else if(!AvSetMmThreadPriority(task_,AVRT_PRIORITY_HIGH)) priorityError=GetLastError();
        }
        if(enabled&&!task_) {
            // Keep capture usable if MMCSS is unavailable. The writer only
            // needs background priority and never registers a media task.
            fallback_=bool(SetThreadPriority(GetCurrentThread(),task?THREAD_PRIORITY_ABOVE_NORMAL:THREAD_PRIORITY_BELOW_NORMAL));
            if(!fallback_) fallbackError=GetLastError();
        }
        diagnostic.record(event,0,0,Clock::now(),{{"enabled",double(enabled)},{"mmcss_active",double(bool(task_))},
            {"registration_error",double(registrationError)},{"priority_error",double(priorityError)},
            {"fallback_applied",double(fallback_)},{"fallback_error",double(fallbackError)},
            {"win32_priority",double(GetThreadPriority(GetCurrentThread()))},{"task_index",double(index)}});
        diagnostic.message(std::string(event)+": task="+label+" enabled="+std::to_string(enabled)+
            " mmcss="+std::to_string(bool(task_))+" register_error="+std::to_string(registrationError)+
            " priority_error="+std::to_string(priorityError)+" win32_priority="+std::to_string(GetThreadPriority(GetCurrentThread())));
    }
    ~ThreadScheduling() {
        if(task_) AvRevertMmThreadCharacteristics(task_);
        if(fallback_&&original_!=THREAD_PRIORITY_ERROR_RETURN) SetThreadPriority(GetCurrentThread(),original_);
    }
    ThreadScheduling(const ThreadScheduling&)=delete;
private:
    HANDLE task_=nullptr;
    int original_=THREAD_PRIORITY_NORMAL;
    bool fallback_=false;
};
}
