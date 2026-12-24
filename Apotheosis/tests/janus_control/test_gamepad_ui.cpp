// Compile the real widget into this test to substitute only Windows I/O.
#include "../../qt_ui/widgets/GamepadTestWidget.cpp"
#include <QDir>
#include <QTemporaryDir>
#include <QFontDatabase>
#include <QFile>
#include "../../../shared/qt/style/Theme.h"
#include <cstdio>
#include <vector>

struct GamepadTestHarness {
    static inline std::array<bool,4> connected{};
    static inline XINPUT_GAMEPAD input{};
    struct Command {DWORD slot;WORD left,right;};
    static inline std::vector<Command> commands;
    static DWORD WINAPI get(DWORD slot,XINPUT_STATE* result){
        if(!connected[slot])return ERROR_DEVICE_NOT_CONNECTED;
        result->Gamepad=input;return ERROR_SUCCESS;
    }
    static DWORD WINAPI set(DWORD slot,XINPUT_VIBRATION* value){
        commands.push_back({slot,value->wLeftMotorSpeed,value->wRightMotorSpeed});return ERROR_SUCCESS;
    }
    static int run(QApplication& app,const QString& images) {
        int checks=0,failures=0;
        const auto check=[&](bool ok,const char* message){checks++;if(!ok){failures++;std::printf("FAIL: %s\n",message);}};
        GamepadTestWidget widget;auto& state=*widget.m;state.get=get;state.set=set;state.discovery.invalidate();state.sample();
        check(!state.connected,"no keyboard-based fake connection");
        for(auto* button:state.rumble)check(!button->isEnabled(),"disconnected vibration disabled");
        widget.resize(1120,710);widget.show();app.processEvents();
        if(!images.isEmpty())check(widget.grab().save(images+"/gamepad-disconnected.png"),"disconnected image renders");
        connected[0]=true;input.wButtons=XINPUT_GAMEPAD_A|XINPUT_GAMEPAD_DPAD_UP|XINPUT_GAMEPAD_LEFT_SHOULDER;
        input.sThumbLX=-32768;input.sThumbLY=32767;input.sThumbRX=1200;input.sThumbRY=-2200;input.bLeftTrigger=255;input.bRightTrigger=128;state.sample();
        check(state.connected,"real backend connection shown");check(state.state.wButtons==input.wButtons,"button flags preserved");
        check(axis(state.state.sThumbLX)==-1 && axis(state.state.sThumbLY)==1,"full axis range normalized");
        check(!state.trails[0].isEmpty(),"stick trace records backend");
        if(!images.isEmpty())check(widget.grab().save(images+"/gamepad-active.png"),"active image renders");
        state.rumble[0]->click();check(!commands.empty() && commands.back().left && !commands.back().right,"heavy motor preset");
        state.rumble[1]->click();check(!commands.back().left && commands.back().right,"light motor preset");
        state.rumble[3]->click();check(state.pulse.isActive() && state.vibration.isActive(),"pulse is bounded by stop timer");
        state.playerButtons[1]->click();check(commands.back().slot==0 && !commands.back().left && !commands.back().right,"slot switch releases old controller");
        check(!state.pulse.isActive() && !state.vibration.isActive(),"slot switch cancels pulse timers");
        state.playerButtons[0]->click();state.rumble[2]->click();widget.hide();app.processEvents();
        check(!commands.back().left && !commands.back().right,"hide stops vibration");check(!state.poll.isActive(),"hide stops polling");
        connected[0]=false;state.sample();check(state.state.wButtons==0 && state.state.bLeftTrigger==0,"disconnect clears stale input");
        check(state.trails[0].isEmpty() && state.trails[1].isEmpty(),"disconnect clears stale traces");
        check(state.status->text().contains(QStringLiteral("43")),"enumeration failure guidance visible");
        std::printf("Gamepad UI: %d checks, %d failures\n",checks,failures);return failures?1:0;
    }
};

int main(int argc,char** argv){
    QApplication app(argc,argv);QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc"));
    ApotheosisTheme::apply(app);QFont font(QStringLiteral("Microsoft YaHei"));font.setPixelSize(13);app.setFont(font);QFile stylesheet(QStringLiteral(TEST_THEME_FILE));stylesheet.open(QIODevice::ReadOnly);app.setStyleSheet(QString::fromUtf8(stylesheet.readAll()));
    const QString images=argc>1?QString::fromLocal8Bit(argv[1]):QString();if(!images.isEmpty())QDir().mkpath(images);
    return GamepadTestHarness::run(app,images);
}
