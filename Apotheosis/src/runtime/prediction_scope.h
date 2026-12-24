#pragma once
#include <array>
#include <atomic>
#include <string>
namespace runtime {
inline std::atomic<int> g_predictionScope{0};
class PredictionScopeSampler {
    std::array<bool,6> held_{};
public:
    template<class Pressed> int sample(Pressed&& pressed){
        const char* keys[]{"F1","F2","F3","F4","F6","F8"};
        int selected=-1;
        for(int i=0;i<6;++i){const bool down=pressed(std::string(keys[i]));
            if(down&&!held_[i]&&selected<0)selected=i;
            held_[i]=down;
        }
        return selected;
    }
};
}
