#pragma once
#include "macro/rule_logic.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QString>
#include <set>
#include <stdexcept>

namespace macro_text {
inline QString q(const std::string& s){return QString::fromStdString(s);}
inline QStringList actionIds(){return QStringLiteral("Delay KeyDown KeyUp KeyPress MouseMove MouseDown MouseUp MouseClick Wheel PidReset PidResetX PidResetY Loop EndLoop While If Else EndIf Break Continue WaitCondition Stop SetVariable AddVariable Log Call EnableRule DisableRule PauseRule ResumeRule Text AbsoluteMove SmoothMove CurveMove MoveToTarget MoveToPrediction LockTarget UnlockTarget NextTarget ClearTarget AimPart AimClass AimPriority Prediction Smoothing SpeedLimit Sound Vibration Notification SwitchProfile ExportConfig ImportConfig Parallel EndParallel Retry ForTargets Switch Case EndSwitch Jump block_key").split(' ');}
inline QJsonObject actionObject(const macros::Action& a){return {{"type",actionIds().value(int(a.type))},{"key",q(a.key)},{"a",a.a},{"b",a.b},{"c",a.c},{"d",a.d},{"value",a.value},{"text",q(a.text)}};}
inline QJsonArray actions(const std::vector<macros::Action>& data){QJsonArray out;for(const auto& a:data)out.push_back(actionObject(a));return out;}
inline QJsonObject programObject(const macros::Program& p){
    QJsonArray conditions,classes;QJsonObject options;
    for(const auto& c:p.conditions)conditions.push_back(QJsonObject{{"metric",q(c.metric)},{"comparison",q(c.comparison)},{"text",q(c.text)},{"value",c.value},{"upper",c.upper},{"class_id",c.classId},{"parent",c.parent},{"region",QJsonArray{c.region[0],c.region[1],c.region[2],c.region[3]}}});
    for(int id:p.classes)classes.push_back(id);for(const auto& [k,v]:p.options)options[q(k)]=q(v);
    const QStringList modes{"Once","Hold","Toggle","Sequence"};
    return {{"id",q(p.id)},{"name",q(p.name)},{"enabled",p.enabled},{"trigger",q(p.trigger)},{"block_trigger",p.blockTrigger},{"mode",modes.value(int(p.mode))},{"loop_interval_ms",p.loopIntervalMs},
        {"target_only",p.targetOnly},{"height_filter",p.heightFilter},{"min_height_percent",p.minHeightPercent},{"max_height_percent",p.maxHeightPercent},{"classes",classes},{"options",options},{"conditions",conditions},{"actions",actions(p.actions)}};
}
inline QString encode(const std::vector<macros::Program>& data){QJsonArray programs;for(const auto& p:data)programs.push_back(programObject(p));return QString::fromUtf8(QJsonDocument(QJsonObject{{"format","apotheosis-macros"},{"version",1},{"programs",programs}}).toJson(QJsonDocument::Indented));}
inline QString encodeActions(const std::vector<macros::Action>& data){return QString::fromUtf8(QJsonDocument(QJsonObject{{"format","apotheosis-actions"},{"version",1},{"actions",actions(data)}}).toJson(QJsonDocument::Indented));}
inline void fail(const QString& text){throw std::runtime_error(text.toStdString());}
inline void known(const QJsonObject& o,const QStringList& keys){for(auto it=o.begin();it!=o.end();++it)if(!keys.contains(it.key()))fail(QStringLiteral("未知字段：%1").arg(it.key()));}
inline QString string(const QJsonObject& o,const char* key,const QString& fallback={}){if(!o.contains(key))return fallback;if(!o[key].isString())fail(QStringLiteral("%1 必须是字符串").arg(key));auto v=o[key].toString();if(v.size()>4096)fail(QStringLiteral("%1 超过 4096 字符").arg(key));return v;}
inline double number(const QJsonObject& o,const char* key,double fallback=0){if(!o.contains(key))return fallback;if(!o[key].isDouble()||!std::isfinite(o[key].toDouble()))fail(QStringLiteral("%1 必须是有限数值").arg(key));return o[key].toDouble();}
inline int integer(const QJsonObject& o,const char* key,int fallback=0){const double v=number(o,key,fallback);if(v!=std::floor(v)||v<-1000000||v>1000000)fail(QStringLiteral("%1 必须是 -1000000～1000000 的整数").arg(key));return int(v);}
inline bool boolean(const QJsonObject& o,const char* key,bool fallback=false){if(!o.contains(key))return fallback;if(!o[key].isBool())fail(QStringLiteral("%1 必须是 true 或 false").arg(key));return o[key].toBool();}
inline QJsonArray array(const QJsonObject& o,const char* key,int limit){if(!o.contains(key))return {};if(!o[key].isArray())fail(QStringLiteral("%1 必须是数组").arg(key));const auto a=o[key].toArray();if(a.size()>limit)fail(QStringLiteral("%1 超过 %2 项上限").arg(key).arg(limit));return a;}
inline QJsonObject object(const QJsonValue& v){if(!v.isObject())fail(QStringLiteral("需要 JSON 对象"));return v.toObject();}
inline std::vector<macros::Action> parseActions(const QJsonArray& rows){
    std::vector<macros::Action> result;if(rows.size()>macros::maxActions)fail(QStringLiteral("动作超过 512 项"));
    for(const auto& row:rows){const auto o=object(row);known(o,{"type","key","a","b","c","d","value","text"});const auto id=string(o,"type");const int type=actionIds().indexOf(id);if(type<0)fail(QStringLiteral("不支持的动作类型：%1").arg(id));
        macros::Action a;a.type=static_cast<macros::ActionType>(type);a.key=string(o,"key","Key1").toStdString();a.a=integer(o,"a",100);a.b=integer(o,"b",100);a.c=integer(o,"c");a.d=integer(o,"d");a.value=number(o,"value");a.text=string(o,"text").toStdString();
        if(a.type==macros::ActionType::BlockKey||a.type==macros::ActionType::KeyPress||a.type==macros::ActionType::KeyDown||a.type==macros::ActionType::KeyUp){for(const auto& key:macros::split(a.key,'+'))if(macros::hidKey(key)<=0)fail(QStringLiteral("无效键盘键：%1").arg(q(key)));if(macros::split(a.key,'+').empty())fail(QStringLiteral("键盘动作缺少 key"));}
        result.push_back(a);
    }return result;
}
inline QJsonObject root(QString text,const QString& format){
    if(text.size()>2*1024*1024)fail(QStringLiteral("文本超过 2 MiB"));text=text.trimmed();
    if(text.startsWith("```")){const auto nl=text.indexOf('\n');if(nl<0||!text.endsWith("```"))fail(QStringLiteral("代码块未闭合"));text=text.mid(nl+1,text.size()-nl-4).trimmed();}
    QJsonParseError error;const auto document=QJsonDocument::fromJson(text.toUtf8(),&error);
    if(error.error!=QJsonParseError::NoError)fail(QStringLiteral("JSON 第 %1 字节：%2").arg(error.offset).arg(error.errorString()));
    const auto r=object(document.object());if(string(r,"format")!=format||integer(r,"version")!=1)fail(QStringLiteral("格式或版本不支持，需要 %1 / version 1").arg(format));return r;
}
inline bool decode(const QString& text,std::vector<macros::Program>& output,QString& error){try{
    const auto r=root(text,"apotheosis-macros");known(r,{"format","version","programs"});std::vector<macros::Program> parsed;std::set<std::string> ids;
    for(const auto& row:array(r,"programs",macros::maxPrograms)){const auto o=object(row);known(o,{"id","name","enabled","trigger","block_trigger","mode","loop_interval_ms","target_only","height_filter","min_height_percent","max_height_percent","classes","options","conditions","actions"});macros::Program p;
        p.id=string(o,"id").toStdString();p.name=string(o,"name").toStdString();if(p.id.empty()||p.name.empty()||!ids.insert(p.id).second)fail(QStringLiteral("每条宏需要非空且唯一的 id 和 name"));
        p.enabled=boolean(o,"enabled");p.trigger=string(o,"trigger").toStdString();p.blockTrigger=boolean(o,"block_trigger");
        const int mode=QStringList{"Once","Hold","Toggle","Sequence"}.indexOf(string(o,"mode","Once"));if(mode<0)fail(QStringLiteral("mode 不支持"));p.mode=static_cast<macros::Mode>(mode);
        p.loopIntervalMs=integer(o,"loop_interval_ms",20);p.targetOnly=boolean(o,"target_only");p.heightFilter=boolean(o,"height_filter");p.minHeightPercent=integer(o,"min_height_percent");p.maxHeightPercent=integer(o,"max_height_percent",100);
        for(const auto& id:array(o,"classes",1024)){if(!id.isDouble()||id.toDouble()!=id.toInt())fail(QStringLiteral("classes 只能包含整数"));p.classes.push_back(id.toInt());}
        if(o.contains("options")){const auto opts=object(o["options"]);if(opts.size()>64)fail(QStringLiteral("options 超过 64 项"));for(auto it=opts.begin();it!=opts.end();++it){if(!it.value().isString())fail(QStringLiteral("options 中的值必须是字符串"));p.options[it.key().toStdString()]=it.value().toString().toStdString();}}
        p.options["concurrency_version"]="2";
        if(p.options.size()>64)fail(QStringLiteral("options 超过上限（含版本字段）"));
        for(const auto& row:array(o,"conditions",macros::maxConditions)){const auto c=object(row);known(c,{"metric","comparison","text","value","upper","class_id","parent","region"});macros::Condition condition;
            condition.metric=string(c,"metric","target.exists").toStdString();condition.comparison=string(c,"comparison","==").toStdString();condition.text=string(c,"text").toStdString();condition.value=number(c,"value",1);condition.upper=number(c,"upper",1);condition.classId=integer(c,"class_id",-1);condition.parent=integer(c,"parent",-1);
            const auto region=array(c,"region",4);if(!region.empty()&&region.size()!=4)fail(QStringLiteral("region 必须含 x,y,w,h 四个整数"));for(int i=0;i<region.size();++i){if(!region[i].isDouble()||region[i].toDouble()!=region[i].toInt())fail(QStringLiteral("region 只能含整数"));condition.region[i]=region[i].toInt();}p.conditions.push_back(condition);}
        for(size_t i=0;i<p.conditions.size();++i){int parent=p.conditions[i].parent;size_t depth=0;while(parent>=0){if(parent>=static_cast<int>(p.conditions.size())||parent==int(i)||++depth>p.conditions.size())fail(QStringLiteral("条件父级越界或形成循环"));parent=p.conditions[parent].parent;}}
        p.actions=parseActions(array(o,"actions",macros::maxActions));const auto before=p;macros::normalize(p);
        if(p.actions!=before.actions||p.conditions!=before.conditions||p.options!=before.options||p.name!=before.name||p.id!=before.id||p.trigger!=before.trigger||p.loopIntervalMs!=before.loopIntervalMs)fail(QStringLiteral("%1：参数超出允许范围").arg(q(p.name)));
        const auto flow=macros::compileFlow(p);if(!flow.error.empty())fail(q(p.name)+"："+q(flow.error));parsed.push_back(std::move(p));
    }output=std::move(parsed);error.clear();return true;
}catch(const std::exception& e){error=QString::fromUtf8(e.what());return false;}}
inline bool decodeActions(const QString& text,const macros::Program& current,std::vector<macros::Action>& output,QString& error){try{
    const auto r=root(text,"apotheosis-actions");known(r,{"format","version","actions"});auto data=parseActions(array(r,"actions",macros::maxActions));auto p=current;p.actions=data;macros::normalize(p);if(p.actions!=data)fail(QStringLiteral("动作参数超出允许范围"));const auto flow=macros::compileFlow(p);if(!flow.error.empty())fail(q(flow.error));output=std::move(data);error.clear();return true;
}catch(const std::exception& e){error=QString::fromUtf8(e.what());return false;}}
inline QString guide(){
    QJsonArray types,events,metrics,keys;
    for(int i=0;i<actionIds().size();++i){const auto fields=macros::actionFields(static_cast<macros::ActionType>(i));QJsonObject params;
        const char* names[]={"a","b","c","d","value","text"};const char* descriptions[]={fields.a,fields.b,fields.c,fields.d,fields.value,fields.text};
        for(int j=0;j<6;++j)if(*descriptions[j])params[names[j]]=QString::fromUtf8(descriptions[j]);
        if(i==0)params={{"a","最短等待 ms"},{"b","最长等待 ms；固定延时则 a=b"}};
        if(i==1||i==2||i==3)params={{"key","键盘 ID，以 + 连接为同时按住的组合键"},{"b","KeyPress 的保持时长 ms，1～60000"}};
        if(i>=5&&i<=7)params={{"a","鼠标按钮 1 左 / 2 右 / 3 中 / 4、5 侧键"},{"b","MouseClick 的保持时长 ms"}};
        if(i==4)params={{"a","X 设备计数，右为正"},{"b","Y 设备计数，下为正"}};
        types.push_back(QJsonObject{{"type",actionIds()[i]},{"label",QString::fromUtf8(macros::actionLabels()[i])},{"parameters",params},{"help",QString::fromUtf8(fields.help)}});
    }
    for(const auto& item:macros::events())events.push_back(QJsonObject{{"id",item.id},{"label",QString::fromUtf8(item.label)}});
    for(const auto& item:macros::metrics())metrics.push_back(QJsonObject{{"id",item.id},{"label",QString::fromUtf8(item.label)}});
    for(const auto& key:macros::keys())keys.push_back(q(key.id));
    macros::Program example;example.id="trigger-y";example.name=u8"扳机启动点按 Y";example.enabled=true;example.options={{"event","trigger_start"},{"parallel","1"},{"concurrency_version","2"}};macros::Action a;a.type=macros::ActionType::KeyPress;a.key="Y";a.b=30;example.actions={a};
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"instructions",QStringLiteral("为 Apotheosis 生成 UTF-8 JSON；只返回 JSON。整套宏使用 format=apotheosis-macros, version=1, programs 数组；动作片段使用 format=apotheosis-actions, version=1, actions 数组。字段名严格区分大小写。options 的值全部是字符串；options.event 选择触发事件。条件 parent=-1 为根 AND，其他值为父条件的零起始下标；动作中的条件编号按界面为 1 起始。模式 Once/Hold/Toggle/Sequence；每套最多 64 宏、每宏 512 动作、128 条件。parallel 默认 1；mutex 同名组互斥。新 id 不得与现有宏重复，更新同 id 时勾选覆盖。动作单独导入会替换当前动作列表，条件仍使用当前宏。")},
        {"example",QJsonDocument::fromJson(encode({example}).toUtf8()).object()},{"action_types",types},{"events",events},{"condition_metrics",metrics},{"keyboard_ids",keys}}).toJson(QJsonDocument::Indented));
}
}
