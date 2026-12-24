#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace boss {

// Serviced by the existing mouse worker, including while no images arrive.
// Read only the selected hardware's physical state: never import local WASD.
class SeamlessStopController {
public:
    static constexpr std::array<int,4> keys{26,4,22,7}; // W A S D, HID usages

    template<class Driver> bool supported(Driver& driver) const {
        for(int key:keys)if(driver.physicalKeyPressed(key)<0)return false;
        return true;
    }
    template<class Driver> bool start(Driver& driver,int64_t now,int durationMs) {
        shutdown(driver);
        if(!supported(driver))return false;
        for(size_t i=0;i<keys.size();++i)snapshot_[i]=driver.physicalKeyPressed(keys[i])>0;
        // A firmware expiry is a fallback; the worker restores at the user's
        // requested deadline, independently of shot duration or detection FPS.
        if(!driver.maskRealKeyboard(2000)) {
            masked_=true;deadline_=now;
            cancel(driver,now);return false;
        }
        masked_=true;deadline_=now+std::clamp(durationMs,0,2000);
        bool okay=true;
        for(size_t i=0;i<keys.size();++i)if(snapshot_[i])okay=driver.keyUp(keys[i])&&okay;
        if(!okay){cancel(driver,now);return false;}
        return true;
    }
    template<class Driver> void tick(Driver& driver,int64_t now) {
        if(masked_&&now>=deadline_) {
            if(!driver.maskRealKeyboard(0))return;
            masked_=false;
            for(size_t i=0;i<keys.size();++i) {
                // A key released during masking must never be resurrected.
                restorePending_[i]=snapshot_[i]&&driver.physicalKeyPressed(keys[i])>0;
            }
            snapshot_={};
        }
        for(size_t i=0;i<keys.size();++i)if(restorePending_[i]) {
            const int physical=driver.physicalKeyPressed(keys[i]);
            if(physical==0)restorePending_[i]=false;
            else if(physical>0&&driver.keyDown(keys[i])) {
                owned_[i]=true;restorePending_[i]=false;
            }
        }
        for(size_t i=0;i<keys.size();++i)
            if(owned_[i]&&driver.physicalKeyPressed(keys[i])<=0&&driver.keyUp(keys[i]))owned_[i]=false;
    }
    template<class Driver> void cancel(Driver& driver,int64_t now) {
        if(masked_)deadline_=now;
        tick(driver,now);
    }
    template<class Driver> void shutdown(Driver& driver) {
        if(masked_)driver.maskRealKeyboard(0);
        for(size_t i=0;i<keys.size();++i)if(owned_[i])driver.keyUp(keys[i]);
        masked_=false;snapshot_={};owned_={};restorePending_={};deadline_=0;
    }
    bool needsService() const {
        return masked_||std::any_of(owned_.begin(),owned_.end(),[](bool v){return v;})||
            std::any_of(restorePending_.begin(),restorePending_.end(),[](bool v){return v;});
    }
    bool masked() const {return masked_;}
private:
    std::array<bool,4> snapshot_{},owned_{},restorePending_{};
    bool masked_=false;
    int64_t deadline_=0;
};
}
