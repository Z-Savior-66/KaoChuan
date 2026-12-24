#include "../../qt_ui/widgets/GamepadMappingWidget.cpp"
#include <QFontDatabase>
#include <QFile>
#include "../../../shared/qt/style/Theme.h"
#include <QDir>
#include <cstdio>
struct GamepadMappingHarness {
    static int run(QApplication& app,const QString& output){
        unsigned checks=0,failures=0;auto check=[&](bool ok,const char* message){checks++;if(!ok){failures++;printf("FAIL: %s\n",message);}};
        GamepadMappingWidget widget;auto& m=*widget.m;unsigned edits=0;QObject::connect(&widget,&GamepadMappingWidget::configurationChanged,[&]{edits++;});
        widget.resize(1220,760);widget.show();app.processEvents();
        check(!GamepadArtwork::image().isNull(),"official front image embedded");
        check(m.keyboard->itemData(1).toInt()==0x35 && m.keyboard->itemText(1).contains(zh(u8"波浪键")),"tilde source visible near top of list");
        QKeyEvent tilde(QEvent::KeyPress,Qt::Key_AsciiTilde,Qt::ShiftModifier),backquote(QEvent::KeyPress,Qt::Key_QuoteLeft,Qt::NoModifier);check(hidKey(&tilde)==0x35 && hidKey(&backquote)==0x35,"tilde and backquote capture same physical key");
        auto click=[&](QPointF point){app.processEvents();const auto pos=m.canvas->origin()+point*m.canvas->scale();QMouseEvent e(QEvent::MouseButtonPress,pos,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(m.canvas,&e);app.processEvents();};
        check(!m.advanced,"basic page opens by default");
        click({530,403});check(m.selected==7&&!m.advanced,"RS/R3 press remains visible in basic mapping");
        m.keyboard->setCurrentIndex(m.keyboard->findData(0x0D));check(m.config[GP_KEYS+7]==0x0D,"RS binding saves without changing stick directions");
        GamepadMappingWidget rsRestored;rsRestored.setConfiguration(widget.configuration());check(rsRestored.configuration()[GP_KEYS+7]==0x0D,"RS binding survives reopen");
        m.extraSwitch[0]->setCurrentIndex(m.extraSwitch[0]->findData(0x06));m.extraSwitch[1]->setCurrentIndex(m.extraSwitch[1]->findData(GP_INPUT_MOUSE_LEFT+3));
        check(m.config[GP_SWITCH_INPUTS]==6&&m.config[GP_SWITCH_INPUTS+1]==GP_INPUT_MOUSE_LEFT+3,"extra layout switch keys save independently");
        m.realInput->setCurrentIndex(m.realInput->findData(1));check(m.config[GP_REAL_INPUT_POLICY]==1,"real-only controller input selector");
for(int i=0;i<6;i++)check(m.config[GP_KEYS+i]==0,"extra buttons unbound");
        unsigned pauseEdits=0;QObject::connect(&widget,&GamepadMappingWidget::pauseAimWhenSwappedChanged,[&](bool){pauseEdits++;});
        check(!m.pauseAim->isChecked(),"swapped aim gate off by default");widget.setPauseAimWhenSwapped(true);check(m.pauseAim->isChecked() && pauseEdits==0,"saved gate loads without an edit");m.pauseAim->click();check(!m.pauseAim->isChecked() && pauseEdits==1,"gate publishes its setting independently of mapping");
        click(GamepadArtwork::point(100,QRectF(214,166,476,357)));check(m.selected==LeftStick,"left stick hit target opens editor");check(m.movement[0]->currentData().toInt()==0x1a,"left stick starts with W");
        for(auto* combo:m.movement)for(int code=GP_INPUT_MOUSE_UP;code<=GP_INPUT_MOUSE_MOVE_RIGHT;code++)check(combo->findData(code)>=0,"every direction offers mouse motion");
        m.stickSource->setCurrentIndex(m.stickSource->findData(1));check(m.config[GP_FORWARD]==GP_INPUT_MOUSE_UP && m.config[GP_RIGHT]==GP_INPUT_MOUSE_MOVE_RIGHT,"mouse preset assigns left independently");
        click(GamepadArtwork::point(101,QRectF(214,166,476,357)));check(m.selected==RightStick,"right stick selectable");m.stickSource->setCurrentIndex(m.stickSource->findData(0));check(m.config[GP_RIGHT_INPUTS]==0x1a && m.config[GP_FORWARD]==GP_INPUT_MOUSE_UP,"right WASD does not require dpad");
        m.movement[0]->setCurrentIndex(m.movement[0]->findData(0x0c));check(m.config[GP_RIGHT_INPUTS]==0x0c && m.config[GP_FORWARD]==GP_INPUT_MOUSE_UP,"custom right key leaves left untouched");
        click(GamepadArtwork::point(12,QRectF(214,166,476,357)));check(m.selected==12,"A hit target");check(m.keyboard->findData(GP_INPUT_MOUSE_UP)>=0,"button source offers mouse motion");
        m.keyboard->setCurrentIndex(m.keyboard->findData(GP_INPUT_MOUSE_UP));check(m.config[GP_KEYS+12]==GP_INPUT_MOUSE_UP,"mouse-up source serializes");
        for(int id:{12,13,14,16,17,8,9}){
            click(GamepadArtwork::point(id,QRectF(214,166,476,357)));check(m.selected==id && m.alternateRow->isVisible(),"second source available in basic mapping");
            const auto primary=m.config[GP_KEYS+id];m.alternate->setCurrentIndex(m.alternate->findData(0x09));
            check(m.config[gp_second_offset(id)]==0x09 && m.config[GP_KEYS+id]==primary,"secondary keyboard preserves primary");
            m.alternate->setCurrentIndex(m.alternate->findData(GP_INPUT_MOUSE_MOVE_RIGHT));check(m.config[gp_second_offset(id)]==GP_INPUT_MOUSE_MOVE_RIGHT,"second source offers mouse motion");
        }
        click(GamepadArtwork::point(12,QRectF(214,166,476,357)));
        click(GamepadArtwork::point(15,QRectF(214,166,476,357)));check(m.selected==15 && m.alternateRow->isVisible() && m.thirdRow->isVisible(),"three Y inputs visible in basic mapping");
        m.alternate->setCurrentIndex(m.alternate->findData(0x15));m.third->setCurrentIndex(m.third->findData(0x35));check(m.config[GP_KEYS+19]==0x15 && m.config[GP_Y_THIRD]==0x35,"Y second and third sources serialize independently");
        click(GamepadArtwork::point(14,QRectF(214,166,476,357)));check(m.thirdRow->isVisible()&&m.alternateRow->isVisible(),"three X inputs visible in basic mapping");
        m.keyboard->setCurrentIndex(m.keyboard->findData(0x35));m.alternate->setCurrentIndex(m.alternate->findData(0x15));m.third->setCurrentIndex(m.third->findData(0x09));
        check(m.config[GP_KEYS+14]==0x35&&m.config[GP_X_SECOND]==0x15&&m.config[GP_X_THIRD]==0x09,"X sources serialize independently");
        check(m.config[GP_Y_THIRD]==0x35&&m.config[GP_KEYS+19]==0x15,"editing X sources leaves Y unchanged");
        widget.activateWindow();app.processEvents();m.thirdCapture->click();QKeyEvent captureX(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier);QApplication::sendEvent(&widget,&captureX);
        check(m.config[GP_X_THIRD]==0x2c,"X third source can be recorded from a physical UI key event");
        m.forceNormal->setCurrentIndex(m.forceNormal->findData(0x1e));m.forceSwapped->setCurrentIndex(m.forceSwapped->findData(0x1f));
        check(m.config[GP_FORCE_NORMAL]==0x1e&&m.config[GP_FORCE_SWAPPED]==0x1f,"force-normal and force-swapped keys save independently");
        click(GamepadArtwork::point(12,QRectF(214,166,476,357)));
        m.switchKey->setCurrentIndex(m.switchKey->findData(0x41));check(m.config[GP_SWAP_KEY]==0x41 && m.config[GP_SWAP_MOUSE]==0,"keyboard toggle setting");
        click(GamepadArtwork::point(14,QRectF(214,166,476,357)));m.keyboard->setCurrentIndex(m.keyboard->findData(0x35));m.alternate->setCurrentIndex(m.alternate->findData(0x15));
        const auto beforeB=m.sourceFor(13),beforeY=m.sourceFor(15),beforeLB=m.sourceFor(8),beforeRB=m.sourceFor(9);
        const auto before=widget.configuration();m.previewButton->click();check(widget.configuration()==before && !m.inspector->isEnabled(),"preview never mutates configuration");
        check(m.sourceFor(12).contains(zh(u8"鼠标左键")),"preview A takes RT input");check(m.sourceFor(17).contains(zh(u8"鼠标上移")),"preview RT takes A input");
        check(m.sourceFor(14).contains(zh(u8"鼠标右键")),"preview X takes LT input");check(m.sourceFor(16).contains(zh(u8"波浪键")) && m.sourceFor(16).contains(QStringLiteral("R")),"preview LT takes both X sources");
        check(m.sourceFor(13)==beforeB && m.sourceFor(15)==beforeY && m.sourceFor(8)==beforeLB && m.sourceFor(9)==beforeRB,"B Y LB RB keep their original mappings after switching");
        check(m.switchSummary->text().contains(QStringLiteral("X / LT")) && !m.switchSummary->text().contains(QStringLiteral("B / LT")),"switch description matches X LT mapping");
        m.previewButton->click();m.advancedButton->click();check(m.advanced,"advanced page available");click(GamepadArtwork::point(0,QRectF(214,166,476,357)));check(m.selected==0,"advanced dpad is independent output");
        m.keyboard->setCurrentIndex(m.keyboard->findData(0x52));check(m.config[GP_KEYS]==0x52 && m.config[GP_RIGHT_INPUTS]==0x0c,"dpad binding leaves both sticks untouched");
        m.alternate->setCurrentIndex(m.alternate->findData(0x0c));check(m.config[gp_second_offset(0)]==0x0c,"individual dpad second input");
        click({80,390});check(m.selected==Dpad,"dpad group editor");for(int i=0;i<4;i++){
            m.dpadAlternate[i]->setCurrentIndex(m.dpadAlternate[i]->findData(0x0d+i));
            check(m.config[gp_second_offset(i)]==0x0d+i,"group dpad second input serializes");}
        m.advancedButton->click();check(m.selected==12 && !m.advanced,"return to basic selection");
        check(gp_valid(widget.configuration().data(),GP_CONFIG_BYTES),"edited configuration valid");
        check(edits>=6,"all edits publish configuration");
        GamepadMappingWidget restored;restored.setConfiguration(widget.configuration());check(restored.configuration()==widget.configuration(),"saved map round trip");
        if(!output.isEmpty()){
            QDir().mkpath(output);widget.setConfiguration(janus::defaultGamepad());click(GamepadArtwork::point(100,QRectF(214,166,476,357)));check(widget.grab().save(output+"/mapping-basic.png"),"basic render");
            click(GamepadArtwork::point(12,QRectF(214,166,476,357)));check(widget.grab().save(output+"/mapping-dual-input.png"),"second input render");click(GamepadArtwork::point(100,QRectF(214,166,476,357)));
            click(GamepadArtwork::point(15,QRectF(214,166,476,357)));check(widget.grab().save(output+"/mapping-y-triple-input.png"),"third Y input render");click(GamepadArtwork::point(100,QRectF(214,166,476,357)));
            click(GamepadArtwork::point(14,QRectF(214,166,476,357)));check(widget.grab().save(output+"/mapping-x-triple.png"),"X triple input render");
            m.previewButton->click();check(widget.grab().save(output+"/mapping-swapped.png"),"swap preview render");m.previewButton->click();m.advancedButton->click();click(GamepadArtwork::point(0,QRectF(214,166,476,357)));check(widget.grab().save(output+"/mapping-advanced.png"),"advanced render");
        }
        printf("Mapping UI: %u checks, %u failures\n",checks,failures);return failures?1:0;
    }
};
int main(int argc,char** argv){QApplication app(argc,argv);QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc"));ApotheosisTheme::apply(app);QFont font(QStringLiteral("Microsoft YaHei"));font.setPixelSize(13);app.setFont(font);QFile stylesheet(QStringLiteral(TEST_THEME_FILE));stylesheet.open(QIODevice::ReadOnly);app.setStyleSheet(QString::fromUtf8(stylesheet.readAll()));return GamepadMappingHarness::run(app,argc>1?QString::fromLocal8Bit(argv[1]):QString());}
