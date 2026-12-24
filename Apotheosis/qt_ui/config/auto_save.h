#pragma once
#include <QSettings>
#include <QTimer>
#include <functional>
#include <utility>

// Runtime edits are published separately. This component only controls when
// the current profile is written; explicit Save bypasses the automatic switch.
class ConfigAutoSaver {
public:
    explicit ConfigAutoSaver(std::function<void()> save={}):save_(std::move(save)),enabled_(preference()) {
        timer_.setSingleShot(true);timer_.setInterval(400);
        QObject::connect(&timer_,&QTimer::timeout,&timer_,[this]{flush();});
    }
    static bool preference() {
        QSettings prefs(QSettings::IniFormat,QSettings::UserScope,"Apotheosis","Preferences");
        return prefs.value("configuration/auto_save",true).toBool();
    }
    bool enabled() const {return enabled_;}
    bool setEnabled(bool enabled) {
        if(enabled_==enabled)return false;enabled_=enabled;
        QSettings prefs(QSettings::IniFormat,QSettings::UserScope,"Apotheosis","Preferences");
        prefs.setValue("configuration/auto_save",enabled);
        if(enabled)changed();else cancel();return true;
    }
    void changed(){if(enabled_)timer_.start();}
    void cancel(){timer_.stop();}
    void flush(bool manual=false){cancel();if((manual||enabled_)&&save_)save_();}
private:
    QTimer timer_;
    std::function<void()> save_;
    bool enabled_=true;
};
