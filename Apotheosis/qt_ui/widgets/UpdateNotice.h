#pragma once
#include <QDialog>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QSettings>
#include <QTextBrowser>
#include <QVBoxLayout>
namespace update_notice {
inline constexpr const char* version="2026.12.05-ballistic-library";
inline QString notes(){return QStringLiteral(
    "<h3>本次更新 · 2026-12-05</h3><ul>"
    "<li>组合第二键仅在第一键按住时屏蔽，单按第二键可正常使用。</li>"
    "<li>弹道压枪按时间输出相对鼠标位移，可新建武器、编辑分段、导入弹道及复制粘贴。</li>"
    "<li>转火等待期间保留可见目标，快速拉动中按连续观测和鼠标反馈维持同一目标。</li>"
    "<li>Five Box 分开处理移动写入和实体按键回读，端口正在发送时延后 D/E 口查询。</li>"
    "<li>OliverBox 配套固件可回报 D/E 口实体按键，瞄准热键直接读取盒子状态，回报过期时暂停触发。</li>"
    "<li>Five Box 连接后自动识别键鼠。</li>"
    "<li>自动识镜恢复倍率保持。可指定开镜键并选择长按或点按，结束开镜时使用 1 倍参数。</li>"
    "<li>热键列表高亮已启用和当前生效的热键，转火延迟从新目标进入基本瞄准范围后开始计时。</li>"
    "<li>世界模型距离分段在各热键的默认、第二套及开镜参数下独立开关。新增 X 轴开火弱化与左右边界。</li>"
    "<li>1–2 倍圆镜读取枪身下方的 1x / 2x 字样自动同步档位。字样短暂消失时保留上次倍率。</li>"
    "<li>确认镜型后持续记住倍率，换镜须重新确认。开镜稳定后可读取 2–4 倍镜右侧字样同步倍率。</li>"
    "<li>识镜优先使用较宽的采集源区域读取字样，切换键和归位键仍可手动同步档位。</li>"
    "<li>统一各页面导航、卡片、表单和间距；预测页用一个倍率选择器集中设置，近远共用变向/平滑。</li>"
    "<li>新增预测 PID，原观测 PID 恢复单项提前量。</li>"
    "<li>预测设置和瞄点偏移整理到瞄准设置内，预测响应按倍率独立调节。</li>"
    "<li>增加开镜准星识别与变倍镜切换键监听。</li>"
    "<li>监控增加运行日志写入开关，减少日志积累。</li>"
    "<li>自动采集支持全部勾选键同时按住才采集。</li>"
    "<li>扳机冷却随机浮动独立设置，预测范围参与扳机判断。</li>"
    "<li>Y轴弱化支持上下边界，瞄准增加换目标延迟。</li>"
    "<li>XY瞄点偏移支持比例/像素切换，两套数值分别保留。</li>"
    "<li>宏支持分享码和方案、热键状态条件。</li>"
    "<li>加密模型构建后缓存引擎；加密器记住设置，Token由Windows当前账户保护。</li>"
    "<li>补充悬停说明，鼠标移开后关闭说明。</li></ul>"
    "<p>每次更新后首次进入主程序显示本窗口。</p>");}
inline void show(QWidget* parent){
    QSettings settings;if(settings.value("updates/lastSeen").toString()==QString::fromLatin1(version))return;
    auto* dialog=new QDialog(parent);dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->setWindowTitle(QStringLiteral("本次更新内容"));dialog->resize(640,480);dialog->setWindowModality(Qt::ApplicationModal);
    auto* layout=new QVBoxLayout(dialog);auto* body=new QTextBrowser;body->setHtml(notes());layout->addWidget(body);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok);buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("知道了"));layout->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::accepted,dialog,&QDialog::accept);
    QObject::connect(dialog,&QDialog::finished,parent,[](int){QSettings settings;settings.setValue("updates/lastSeen",QString::fromLatin1(version));});dialog->show();
}
}
