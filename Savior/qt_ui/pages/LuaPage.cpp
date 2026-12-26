#include "pages/LuaPage.h"
#include "widgets/CardWidget.h"
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "config/config.h"
#include "lua/lua_engine.h"
#include "lua/lua_runtime.h"
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTimer>
#include <QInputDialog>
#include <QStringDecoder>
#include <QLineEdit>
#include <QFileInfo>
#include <QUuid>
#include <QVBoxLayout>
#include <mutex>
extern Config config;
extern std::recursive_mutex configMutex;
namespace {
QString starter(){return QStringLiteral(
    "-- Lua 5.1 / 罗技常用脚本接口\n"
    "EnablePrimaryMouseButtonEvents(true)\n\n"
    "function OnEvent(event, arg, family)\n"
    "    if event == \"PROFILE_ACTIVATED\" then\n"
    "        OutputLogMessage(\"脚本已启动，F12 停止\\n\")\n"
    "    elseif event == \"MOUSE_BUTTON_PRESSED\" then\n"
    "        OutputLogMessage(\"鼠标按下：%d\\n\", arg)\n"
    "    elseif event == \"PROFILE_DEACTIVATED\" then\n"
    "        OutputLogMessage(\"脚本已停止\\n\")\n"
    "    end\n"
    "end\n");}
}
LuaPage::LuaPage(QWidget* parent):QWidget(parent){
    auto* outer=new QVBoxLayout(this);outer->setContentsMargins(0,0,0,0);
    auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);outer->addWidget(scroll);
    auto* content=new QWidget;auto* layout=new QVBoxLayout(content);layout->setContentsMargins(16,16,16,16);layout->setSpacing(14);scroll->setWidget(content);
    auto* control=new CardWidget(QStringLiteral("Lua 脚本 · 罗技 5.1"),QStringLiteral("terminal-2"));layout->addWidget(control);
    enabled_=new QCheckBox(QStringLiteral("启用当前 Lua 脚本"));enabled_->setObjectName("luaEnabled");control->contentLayout()->addWidget(enabled_);
    auto* library=new QHBoxLayout;control->contentLayout()->addLayout(library);
    scripts_=new QComboBox;scripts_->setObjectName("luaScripts");library->addWidget(scripts_,1);
    auto* create=new QPushButton(QStringLiteral("新建"));create->setObjectName("luaNew");library->addWidget(create);
    auto* save=new QPushButton(QStringLiteral("保存脚本"));save->setObjectName("luaSave");library->addWidget(save);
    auto* rename=new QPushButton(QStringLiteral("重命名"));library->addWidget(rename);
    auto* remove=new QPushButton(QStringLiteral("删除"));library->addWidget(remove);
    auto* libraryHint=new QLabel(QStringLiteral("可保存多个脚本，每次仅运行选中的一个。切换脚本会保存当前编辑并停止运行。"));
    libraryHint->setWordWrap(true);control->contentLayout()->addWidget(libraryHint);
    auto* toolbar=new QHBoxLayout;control->contentLayout()->addLayout(toolbar);
    auto* run=new QPushButton(QStringLiteral("应用并运行"));run->setObjectName("luaApply");toolbar->addWidget(run);
    auto* stop=new QPushButton(QStringLiteral("停止并松键"));stop->setObjectName("luaStop");toolbar->addWidget(stop);
    auto* check=new QPushButton(QStringLiteral("检查语法"));check->setObjectName("luaCheck");toolbar->addWidget(check);
    auto* import=new QPushButton(QStringLiteral("导入 .lua"));toolbar->addWidget(import);
    auto* exportButton=new QPushButton(QStringLiteral("导出 .lua"));toolbar->addWidget(exportButton);toolbar->addStretch();
    toolbar->addWidget(new QLabel(QStringLiteral("停止键")));stopKey_=new QComboBox;stopKey_->setObjectName("luaStopKey");
    stopKey_->addItems({"F12","F11","F10","F9","F8","Escape"});toolbar->addWidget(stopKey_);
    status_=new QLabel;status_->setObjectName("luaStatus");status_->setWordWrap(true);control->contentLayout()->addWidget(status_);
    auto* code=new CardWidget(QStringLiteral("脚本编辑器"),QStringLiteral("terminal-2"));layout->addWidget(code);
    editor_=new QPlainTextEdit;editor_->setObjectName("luaSource");editor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor_->setLineWrapMode(QPlainTextEdit::NoWrap);editor_->setMinimumHeight(380);editor_->setTabStopDistance(editor_->fontMetrics().horizontalAdvance(' ')*4);
    code->contentLayout()->addWidget(editor_);
    auto* help=new QLabel(QStringLiteral("支持 OnEvent、鼠标按下/释放与配置激活事件、Sleep、键鼠发送与状态查询、日志，以及 Lua 5.1 的基础/string/table/math 库。鼠标编号：1 左、2 中、3 右、4/5 侧键。编辑后点击“应用并运行”；隐藏本页仍继续运行。输出使用当前硬件，绝对定位仅 Windows 输入可用。罗技专有 G/M 实体按键、灯光、LCD 和 DPI 控制不模拟。"));
    help->setWordWrap(true);code->contentLayout()->addWidget(help);
    auto* logs=new CardWidget(QStringLiteral("运行日志"),QStringLiteral("terminal-2"));layout->addWidget(logs);
    log_=new QPlainTextEdit;log_->setObjectName("luaLog");log_->setReadOnly(true);log_->setMinimumHeight(150);logs->contentLayout()->addWidget(log_);
    layout->addStretch();
    connect(run,&QPushButton::clicked,this,[this]{apply(true);});
    connect(check,&QPushButton::clicked,this,[this]{const auto error=lua_scripts::Engine::check(editor_->toPlainText().toUtf8().toStdString());status_->setText(error.empty()?QStringLiteral("语法检查通过 · Lua 5.1"):QString::fromStdString(error));status_->setProperty("syntaxResult",true);});
    connect(stop,&QPushButton::clicked,this,[this]{enabled_->setChecked(false);lua_scripts::stop();poll();});
    connect(enabled_,&QCheckBox::toggled,this,[this](bool enabled){if(loading_)return;if(enabled)apply(true);else apply(false);});
    connect(stopKey_,&QComboBox::currentTextChanged,this,[this](const QString& key){if(loading_)return;{std::lock_guard lock(configMutex);config.lua_stop_key=key.toStdString();}ConfigBridge::instance().markDirty();});
    connect(save,&QPushButton::clicked,this,[this]{if(saveCurrent()){ConfigBridge::instance().markDirty();load();status_->setText(QStringLiteral("已保存"));status_->setProperty("syntaxResult",true);}});
    connect(scripts_,&QComboBox::currentIndexChanged,this,[this](int index){
        if(loading_||index<0)return;const auto id=scripts_->itemData(index).toString().toStdString();
        if(!saveCurrent()){std::lock_guard lock(configMutex);const QSignalBlocker block(scripts_);scripts_->setCurrentIndex(scripts_->findData(QString::fromStdString(config.lua_active_script)));return;}lua_scripts::stop();
        {std::lock_guard lock(configMutex);config.lua_enabled=false;config.lua_active_script=id;
            config.lua_script=lua_scripts::selectedSource(config.lua_scripts,id,config.lua_script);}
        ConfigBridge::instance().markDirty();load();
    });
    connect(create,&QPushButton::clicked,this,[this]{
        bool ok=false;auto name=QInputDialog::getText(this,QStringLiteral("新建 Lua"),QStringLiteral("脚本名称"),QLineEdit::Normal,QStringLiteral("新脚本"),&ok).trimmed();
        if(!ok||name.isEmpty())return;if((editor_->document()->isModified()||scripts_->count()>0)&&!saveCurrent())return;lua_scripts::stop();
        {std::lock_guard lock(configMutex);if(config.lua_scripts.size()>=128){status_->setText(QStringLiteral("最多保存 128 个脚本"));return;}
            config.lua_active_script=QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();config.lua_enabled=false;config.lua_script=starter().toStdString();
            config.lua_scripts.push_back({config.lua_active_script,name.toUtf8().toStdString(),config.lua_script});}
        ConfigBridge::instance().markDirty();load();
    });
    connect(rename,&QPushButton::clicked,this,[this]{
        bool ok=false;const auto name=QInputDialog::getText(this,QStringLiteral("重命名 Lua"),QStringLiteral("脚本名称"),QLineEdit::Normal,scripts_->currentText(),&ok).trimmed();
        if(!ok||name.isEmpty()||!saveCurrent())return;
        {std::lock_guard lock(configMutex);for(auto& entry:config.lua_scripts)if(entry.id==config.lua_active_script)entry.name=name.toUtf8().toStdString();}
        ConfigBridge::instance().markDirty();load();
    });
    connect(remove,&QPushButton::clicked,this,[this]{
        lua_scripts::stop();{std::lock_guard lock(configMutex);const auto id=config.lua_active_script;
            std::erase_if(config.lua_scripts,[&](const auto& entry){return entry.id==id;});config.lua_enabled=false;
            config.lua_active_script=config.lua_scripts.empty()?"":config.lua_scripts.front().id;
            config.lua_script=config.lua_scripts.empty()?"":config.lua_scripts.front().source;}
        ConfigBridge::instance().markDirty();load();
    });
    connect(import,&QPushButton::clicked,this,[this]{
        importFiles(QFileDialog::getOpenFileNames(this,QStringLiteral("导入多个 Lua 脚本"),{},"Lua (*.lua);;All files (*)"));
    });
    connect(exportButton,&QPushButton::clicked,this,[this]{const auto path=QFileDialog::getSaveFileName(this,QStringLiteral("导出 Lua 脚本"),"script.lua","Lua (*.lua)");if(path.isEmpty())return;QFile file(path);if(file.open(QIODevice::WriteOnly|QIODevice::Truncate)){const auto bytes=editor_->toPlainText().toUtf8();if(file.write(bytes)!=bytes.size())status_->setText(file.errorString());}else status_->setText(file.errorString());});
    connect(&ConfigManager::instance(),&ConfigManager::configLoaded,this,&LuaPage::load);
    auto* timer=new QTimer(this);timer->setInterval(200);connect(timer,&QTimer::timeout,this,&LuaPage::poll);timer->start();load();poll();
}
void LuaPage::load(){
    loading_=true;std::lock_guard lock(configMutex);
    scripts_->clear();for(const auto& entry:config.lua_scripts)scripts_->addItem(QString::fromUtf8(entry.name.c_str()),QString::fromStdString(entry.id));
    scripts_->setCurrentIndex(scripts_->findData(QString::fromStdString(config.lua_active_script)));
    enabled_->setChecked(config.lua_enabled);const auto& selected=lua_scripts::selectedSource(config.lua_scripts,config.lua_active_script,config.lua_script);
    editor_->setPlainText(selected.empty()&&!lua_scripts::selectedScript(config.lua_scripts,config.lua_active_script)?starter():QString::fromStdString(selected));
    loadedProfile_=config.configPath();loadedSource_=config.lua_script;loadedId_=config.lua_active_script;
    if(stopKey_->findText(QString::fromStdString(config.lua_stop_key))<0)stopKey_->addItem(QString::fromStdString(config.lua_stop_key));stopKey_->setCurrentText(QString::fromStdString(config.lua_stop_key));loading_=false;
}
bool LuaPage::saveCurrent(){
    const auto source=editor_->toPlainText().toUtf8().toStdString();
    if(source.size()>1024*1024){status_->setText(QStringLiteral("脚本超过 1 MiB，未保存"));status_->setProperty("syntaxResult",true);return false;}
    std::unique_lock lock(configMutex);size_t bytes=source.size();
    for(const auto& entry:config.lua_scripts)if(entry.id!=config.lua_active_script)bytes+=entry.source.size();
    if(bytes>32*1024*1024){status_->setText(QStringLiteral("脚本库超过 32 MiB，未保存"));return false;}
    auto it=std::find_if(config.lua_scripts.begin(),config.lua_scripts.end(),[&](const auto& entry){return entry.id==config.lua_active_script;});
    if(it==config.lua_scripts.end()){
        if(config.lua_scripts.size()>=128)return false;
        config.lua_active_script=QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        config.lua_scripts.push_back({config.lua_active_script,QStringLiteral("脚本").toStdString(),source});
    }else it->source=source;
    config.lua_script=source;loadedSource_=source;config.lua_enabled=false;
    lock.unlock();lua_scripts::stop();{const QSignalBlocker block(enabled_);enabled_->setChecked(false);}return true;
}
void LuaPage::apply(bool run){
    if(!run){
        {std::lock_guard lock(configMutex);config.lua_enabled=false;config.lua_stop_key=stopKey_->currentText().toStdString();}
        {const QSignalBlocker block(enabled_);enabled_->setChecked(false);}
        status_->setProperty("syntaxResult",false);ConfigBridge::instance().markDirty();lua_scripts::stop();poll();return;
    }
    const auto source=editor_->toPlainText().toUtf8().toStdString();const auto error=run?lua_scripts::Engine::check(source):std::string{};
    if(!error.empty()){status_->setText(QString::fromStdString(error));status_->setProperty("syntaxResult",true);const QSignalBlocker block(enabled_);enabled_->setChecked(lua_scripts::status().running);return;}
    if(!saveCurrent())return;
    {std::lock_guard lock(configMutex);config.lua_enabled=run;if(run)config.lua_script=source;config.lua_stop_key=stopKey_->currentText().toStdString();}
    {const QSignalBlocker block(enabled_);enabled_->setChecked(run);}status_->setProperty("syntaxResult",false);ConfigBridge::instance().markDirty();
    if(run)lua_scripts::restart();else lua_scripts::stop();load();poll();
}
void LuaPage::poll(){
    bool externalChange;{std::lock_guard lock(configMutex);externalChange=loadedProfile_!=config.configPath()||loadedSource_!=config.lua_script||loadedId_!=config.lua_active_script;}
    if(externalChange)load();
    const auto state=lua_scripts::status();if(!status_->property("syntaxResult").toBool())status_->setText(QString::fromStdString(state.message));
    status_->setStyleSheet(state.running?"color:#7bd3a8;":"color:#D5B56B;");QString text;for(const auto& line:state.log){text+=QString::fromStdString(line);if(!text.endsWith('\n'))text+='\n';}
    if(text!=lastLog_){log_->setPlainText(text);lastLog_=text;auto cursor=log_->textCursor();cursor.movePosition(QTextCursor::End);log_->setTextCursor(cursor);}
}

void LuaPage::importFiles(const QStringList& paths){
        if(paths.isEmpty())return;
        if((editor_->document()->isModified()||scripts_->count()>0)&&!saveCurrent())return;
        std::vector<lua_scripts::ScriptEntry> imported;QStringList errors;
        for(const auto& path:paths){QFile file(path);if(!file.open(QIODevice::ReadOnly)||file.size()>1024*1024){errors<<QFileInfo(path).fileName();continue;}
            const auto bytes=file.readAll();QStringDecoder decoder(QStringDecoder::Utf8);QString text=decoder(bytes);
            if(decoder.hasError())text=QString::fromLocal8Bit(bytes);if(text.startsWith(QChar(0xfeff)))text.remove(0,1);
            const auto source=text.toUtf8().toStdString();if(source.size()>1024*1024){errors<<QFileInfo(path).fileName();continue;}
            imported.push_back({QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(),QFileInfo(path).completeBaseName().toUtf8().toStdString(),source});}
        if(!imported.empty()){
            lua_scripts::stop();{std::lock_guard lock(configMutex);size_t bytes=0;for(const auto& entry:config.lua_scripts)bytes+=entry.source.size();
                std::string first;for(auto& entry:imported){if(config.lua_scripts.size()>=128||bytes+entry.source.size()>32*1024*1024){errors<<QString::fromStdString(entry.name);continue;}
                    bytes+=entry.source.size();if(first.empty())first=entry.id;config.lua_scripts.push_back(std::move(entry));}
                if(!first.empty()){config.lua_active_script=first;config.lua_script=lua_scripts::selectedSource(config.lua_scripts,first,config.lua_script);}config.lua_enabled=false;}
            load();
        }
        ConfigBridge::instance().markDirty();
        status_->setText(errors.isEmpty()?QStringLiteral("已导入并保存，选择一个脚本运行"):QStringLiteral("部分脚本未导入（读取失败或超过容量）：%1").arg(errors.join(", ")));status_->setProperty("syntaxResult",true);
}
