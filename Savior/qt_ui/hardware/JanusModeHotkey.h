#pragma once

// Observe physical state even while an operation is busy: a held key must never
// turn into a delayed second switch when the USB device reconnects.
class JanusModeHotkey {
public:
    bool sample(int source,int state,bool enabled) {
        if(source!=source_){source_=source;armed_=false;}
        if(!source || state<0){armed_=false;return false;}
        if(!state){armed_=true;return false;}
        const bool fire=armed_ && enabled;armed_=false;return fire;
    }
private:
    int source_=-1;
    bool armed_=false;
};
