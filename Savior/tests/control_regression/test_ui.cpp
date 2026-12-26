#include "widgets/MacroTriggerCard.h"
#include "widgets/MacroConditionList.h"
#include "widgets/MacroActionTimeline.h"
#include "widgets/MacroRuleEditor.h"
#include "widgets/MacroTextCodec.h"
#include <QApplication>
#include <QComboBox>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QDir>
#include <iostream>
#include <cstdlib>

void check(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}
QComboBox* combo(QWidget& widget, const char* name) {
    auto* result = widget.findChild<QComboBox*>(QString::fromLatin1(name));
    check(result != nullptr, "dropdown exists"); check(!result->isEditable(), "key selector does not require typing");
    return result;
}
void pick(QComboBox* widget, const char* key) {
    const int index = widget->findData(QString::fromLatin1(key));
    check(index >= 0, "key is available in dropdown"); widget->setCurrentIndex(index);
}
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QWidget panel; auto* layout = new QVBoxLayout(&panel);
    auto* trigger = new MacroTriggerCard; layout->addWidget(trigger);
    auto* conditions = new MacroConditionList; layout->addWidget(conditions);
    auto* timeline = new MacroActionTimeline; layout->addWidget(timeline);
    macros::Program p; p.name = "组合键测试"; p.enabled = true; p.trigger = "LeftControl+U";
    p.mode = macros::Mode::Hold;
    macros::Program changed = p;
    trigger->changed = [&](const macros::Program& v) { changed = v; };
    trigger->setProgram(p);
    auto* first = combo(*trigger, "macroTriggerKey");
    auto* second = combo(*trigger, "macroTriggerKey2");
    check(first->currentData().toString() == "LeftControl" && second->currentData().toString() == "U", "saved chord loads into two dropdowns");
    pick(second, "RightMouseButton");
    check(changed.trigger == "LeftControl+RightMouseButton", "dropdown chord stores canonical IDs");
    pick(second, ""); check(changed.trigger == "LeftControl", "clearing second key restores single key");
    p.trigger = "VK:0xFE+U"; trigger->setProgram(p);
    trigger->findChild<QSpinBox*>("macroCooldown")->setValue(25);
    QMetaObject::invokeMethod(trigger->findChild<QSpinBox*>("macroCooldown"), "editingFinished", Qt::DirectConnection);
    check(changed.trigger == "VK:0xFE+U", "uncommon imported key survives unrelated edit");
    p.trigger = "A>B>C"; p.options["event"] = "sequence"; trigger->setProgram(p);
    QMetaObject::invokeMethod(trigger->findChild<QSpinBox*>("macroCooldown"), "editingFinished", Qt::DirectConnection);
    check(changed.trigger == "A>B>C", "legacy sequence survives unrelated edit");
    p.options["event"] = "key_down"; p.trigger = "LeftControl+U"; trigger->setProgram(p);
    p.conditions.push_back({}); p.conditions[0].metric = "key"; p.conditions[0].text = "LeftShift+U";
    conditions->setProgram(p); conditions->changed = [&](const macros::Program& v) { changed = v; };
    auto* conditionFirst = combo(*conditions, "macroCondition0Text");
    auto* conditionSecond = combo(*conditions, "macroCondition0TextSecond");
    check(conditionFirst->currentData().toString() == "LeftShift", "condition chord loaded");
    pick(conditionSecond, "RightMouseButton");
    check(changed.conditions[0].text == "LeftShift+RightMouseButton", "condition chord edited through dropdowns");
    MacroRuleEditor advanced; advanced.setProgram(p);
    advanced.changed = [&](const macros::Program& v) { changed = v; };
    check(combo(advanced, "macroAdvancedKey")->currentData().toString() == "LeftShift", "advanced condition key loads through dropdown");
    pick(combo(advanced, "macroAdvancedKeySecond"), "RightMouseButton");
    check(changed.conditions[0].text == "LeftShift+RightMouseButton", "advanced condition chord edits without typing");
    p.actions.push_back({}); p.actions[0].type = macros::ActionType::KeyPress; p.actions[0].key = "LeftControl+U";
    timeline->setProgram(p); timeline->changed = [&](const macros::Program& v) { changed = v; };
    combo(*timeline, "macroAction0Key"); pick(combo(*timeline, "macroAction0KeySecond"), "Key1");
    check(changed.actions[0].key == "LeftControl+Key1", "action chord edited through dropdowns");
    macros::Program complete;complete.id="roundtrip";complete.name=u8"完整条件和动作";complete.trigger="F1";complete.enabled=true;
    complete.options={{"event","trigger_start"},{"parallel","1"},{"concurrency_version","2"},{"mutex",""}};
    macros::Condition c;c.metric="target.exists";complete.conditions={c};
    macros::Action key;key.type=macros::ActionType::KeyPress;key.key="Q+A+D+E+C";key.b=35;complete.actions={key};macros::normalize(complete);
    QString error;std::vector<macros::Program> parsed;check(macro_text::decode(macro_text::encode({complete}),parsed,error)&&parsed.size()==1&&parsed[0]==complete,"full macro JSON preserves every field");
    auto malformed=macro_text::encode({complete});malformed.replace("KeyPress","Unrecognized");const auto retained=parsed;
    check(!macro_text::decode(malformed,parsed,error)&&parsed==retained&&!error.isEmpty(),"invalid import is transactional");
    malformed=macro_text::encode({complete});malformed.replace("\"b\": 35","\"b\": \"35\"");check(!macro_text::decode(malformed,parsed,error),"numeric strings cannot silently become parameters");
    std::vector<macros::Action> actionCopy;check(macro_text::decodeActions(macro_text::encodeActions(complete.actions),complete,actionCopy,error)&&actionCopy==complete.actions,"actions-only JSON roundtrip");
    macros::Action loop;loop.type=macros::ActionType::Loop;check(!macro_text::decodeActions(macro_text::encodeActions({loop}),complete,actionCopy,error),"unclosed flow is rejected before applying actions");
    auto types=macro_text::actionIds();check(types.size()==macros::actionLabels().size(),"all action type IDs have documentation");
    QFile guide(QDir::current().absoluteFilePath("build/crosshair-templates-fast-20261022/宏文本格式说明.json"));check(guide.open(QIODevice::WriteOnly),"guide file opens");guide.write(macro_text::guide().toUtf8());guide.close();
    macros::Action one,two,three;one.a=11;two.a=22;three.a=33;complete.actions={one,two,three};timeline->setProgram(complete);timeline->moveActionTo(0,3);
    check(changed.actions[0].a==22&&changed.actions[1].a==33&&changed.actions[2].a==11,"drag insertion moves a whole action to the bottom");
    timeline->moveActionTo(2,0);check(changed.actions==complete.actions,"drag insertion moves a whole action to the top");
    check(timeline->findChild<QWidget*>("macroActionDrag0")&&timeline->findChild<QWidget*>("macroImportActionsText"),"drag handle and text controls are visible");
    std::cout<<"PASS macro full/action text roundtrip, malformed input rejection, flow validation, all action documentation and drag reordering.\n";
    std::cout << "PASS macro selector behavior checks.\n" << std::flush;
    panel.resize(920, 860); layout->activate(); app.processEvents();
    check(panel.grab().save(QDir::current().absoluteFilePath("macro-selectors.png")), "selector preview saved");
    std::cout << "PASS macro dropdowns: chord save/load, optional second key, imported keys, sequences, conditions and actions.\n" << std::flush;
    trigger->changed = nullptr; conditions->changed = nullptr; timeline->changed = nullptr;
    advanced.changed = nullptr;
}
