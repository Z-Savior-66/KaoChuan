#include "pages/AutoCapturePage.h"

#include <QDesktopServices>
#include <QListWidget>
#include <QTimer>
#include <QSignalBlocker>
#include "capture/capture_destination.h"
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <mutex>
#include <sstream>
#include <string>

#include "capture/auto_capture.h"
#include "macro/macro_config.h"
#include "capture/image_format.h"
#include "config.h"
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include "widgets/ToggleSwitch.h"

extern Config config;
extern std::recursive_mutex configMutex;

AutoCapturePage::AutoCapturePage(QWidget* parent)
    : QWidget(parent)
{
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);

    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(14);
    scroll->setWidget(content);

    auto* topCard = new CardWidget(
        QString::fromUtf8("\xe8\x87\xaa\xe5\x8a\xa8\xe9\x87\x87\xe9\x9b\x86"),
        QString::fromUtf8("camera"));
    auto* tcl = topCard->contentLayout();
    tcl->addWidget(FormKit::toggleRow(
        QString::fromUtf8("\xe5\x90\xaf\xe7\x94\xa8\xe8\x87\xaa\xe5\x8a\xa8\xe9\x87\x87\xe9\x9b\x86"),
        false, m_enabled));
    m_configHint = new QLabel;
    tcl->addWidget(FormKit::toggleRow(QStringLiteral("识别到目标时采集"), true, m_onDetection));
    m_onDetection->setObjectName("autoCaptureOnDetection");
    m_onDetection->setToolTip(QStringLiteral("检测到可采集类别即可保存当前帧，可在下方选择置信度范围。"));
    tcl->addWidget(FormKit::toggleRow(QStringLiteral("按住瞄准热键时采集"), false, m_aimOnly));
    m_aimOnly->setObjectName("autoCaptureAimOnly");
    m_aimOnly->setToolTip(QStringLiteral("采集时读取当前瞄准热键，按住期间也可保存没有目标的画面。"));
    tcl->addWidget(FormKit::toggleRow(QStringLiteral("自动扳机开火期间持续采集"), false, m_triggerOnly));
    m_triggerOnly->setObjectName("autoCaptureTriggerOnly");
    m_triggerOnly->setToolTip(QStringLiteral("自动扳机成功按下开火后，持续按采集间隔保存新的画面和标签，松开开火后停止。首发画面仍保留；不会重复保存同一帧。可与识别和热键采集同时开启。"));
    m_configHint->setObjectName("autoCaptureConfigHint");
    m_configHint->setWordWrap(true);
    tcl->addWidget(m_configHint);
    layout->addWidget(topCard);

    auto* thCard = new CardWidget(
        QString::fromUtf8("\xe7\xbd\xae\xe4\xbf\xa1\xe5\xba\xa6\xe9\x97\xa8\xe6\xa7\x9b"),
        QString::fromUtf8("gauge"));
    auto* thcl = thCard->contentLayout();

    thcl->addWidget(FormKit::toggleRow(QStringLiteral("按置信度区间筛选（仅针对「识别到目标时采集」）"), false, m_filterDetection));
    m_filterDetection->setToolTip(QStringLiteral("关闭时，任意未排除类别的检测框均触发采集；开启后仅采集置信度落在 [最低, 最高] 区间内的画面，高于最高置信度的重复画面自动跳过。扳机采集与热键采集不看置信度。"));

    QSlider* minSl = nullptr;
    thcl->addWidget(FormKit::sliderRowD(
        QStringLiteral("最低置信度（≥ 此值才采集）"),
        0.0, 1.0, 0.10, 0.01, 2, minSl, m_minConf));
    m_minConf->setObjectName("autoCaptureMinConf");
    m_minConf->setToolTip(QStringLiteral("低于此置信度的画面视为噪点不采集（例如设 0.10）。"));

    QSlider* maxSl = nullptr;
    thcl->addWidget(FormKit::sliderRowD(
        QStringLiteral("最高置信度（> 此值不采集）"),
        0.0, 1.0, 0.50, 0.01, 2, maxSl, m_maxConf));
    m_maxConf->setObjectName("autoCaptureMaxConf");
    m_maxConf->setToolTip(QStringLiteral("高于此置信度的画面自动跳过，过滤大量已识别稳定的重复图片（例如设 0.40 或 0.50）。"));

    m_confBandHint = new QLabel;
    m_confBandHint->setWordWrap(true);
    m_confBandHint->setStyleSheet(QStringLiteral("color:#ABA697; font-size:12px;"));
    thcl->addWidget(m_confBandHint);



    QSlider* cdSl = nullptr;
    thcl->addWidget(FormKit::sliderRow(
        QString::fromUtf8("\xe9\x87\x87\xe9\x9b\x86\xe9\x97\xb4\xe9\x9a\x94"),
        0, 5000, 200, cdSl, m_cooldownMs, QString::fromUtf8(" ms")));
    m_cooldownMs->setSingleStep(50);

    m_excluded=new QListWidget;m_excluded->setObjectName("autoCaptureExcludedClasses");m_excluded->setMaximumHeight(150);
    thcl->addWidget(FormKit::fieldRow(QStringLiteral("不采集的类别（勾选排除）"),m_excluded));
    auto* excludeHint=new QLabel(QStringLiteral("排除类别不触发自动采集，也不写入标签；扳机针对排除类别开火时不保存，仅含排除类别的扳机画面不保存。混合画面只保留其他类别的标签。强制采集键仍可保存背景画面。"));
    excludeHint->setWordWrap(true);thcl->addWidget(excludeHint);
    layout->addWidget(thCard);

    auto* fkCard = new CardWidget(
        QString::fromUtf8("\xe5\xbc\xba\xe5\x88\xb6\xe9\x87\x87\xe9\x9b\x86"),
        QString::fromUtf8("hand"));
    auto* fkcl = fkCard->contentLayout();

    const QString fkHint = QStringLiteral("任意模式下按住一个勾选键即可强制采集；组合模式下需同时按住全部勾选键。强制采集与上方三个条件独立，共用采集间隔。");
    fkCard->setToolTip(fkHint);

    m_forceKeys = new QListWidget;m_forceKeys->setObjectName("autoCaptureForceKeys");m_forceKeys->setMaximumHeight(210);
    const std::pair<const char*,const char*> mouseKeys[]={{"LeftMouseButton",u8"鼠标左键"},{"RightMouseButton",u8"鼠标右键"},{"MiddleMouseButton",u8"鼠标中键"},{"X1MouseButton",u8"鼠标侧键 1"},{"X2MouseButton",u8"鼠标侧键 2"}};
    for(const auto& key:mouseKeys){auto* item=new QListWidgetItem(QString::fromUtf8(key.second),m_forceKeys);item->setData(Qt::UserRole,QString::fromLatin1(key.first));item->setFlags(item->flags()|Qt::ItemIsUserCheckable);item->setCheckState(Qt::Unchecked);}
    for(const auto& key:macros::keys()){if(key.id.empty()||key.id=="None")continue;
        auto* item=new QListWidgetItem(QString::fromStdString(key.label),m_forceKeys);
        item->setData(Qt::UserRole,QString::fromStdString(key.id));item->setFlags(item->flags()|Qt::ItemIsUserCheckable);item->setCheckState(Qt::Unchecked);}

    m_forceKeys->setToolTip(fkHint);
    m_forceMode=new QComboBox;m_forceMode->setObjectName("autoCaptureForceMode");
    m_forceMode->addItems({QStringLiteral("任意勾选键按住时采集"),QStringLiteral("组合键：全部勾选键同时按住才采集")});
    fkcl->addWidget(FormKit::fieldRow(QStringLiteral("按键采集方式"),m_forceMode));
    connect(m_forceMode,&QComboBox::currentIndexChanged,this,[this]{saveToConfig();});
    fkcl->addWidget(FormKit::fieldRow(
        QString::fromUtf8("\xe5\xbc\xba\xe5\x88\xb6\xe6\x8c\x89\xe9\x94\xae"),
        m_forceKeys));

    layout->addWidget(fkCard);

    auto* outCard = new CardWidget(
        QString::fromUtf8("\xe8\xbe\x93\xe5\x87\xba"),
        QString::fromUtf8("folder"));
    auto* ocl = outCard->contentLayout();
    m_imageFormat = new QComboBox;
    m_imageFormat->setObjectName("autoCaptureImageFormat");
    m_imageFormat->addItem(QStringLiteral("JPEG · 有损压缩"), "jpg");
    m_imageFormat->addItem(QStringLiteral("PNG · 无损"), "png");
    m_imageFormat->addItem(QStringLiteral("WebP · 有损压缩"), "webp");
    m_imageFormat->addItem(QStringLiteral("BMP · 无损，文件较大"), "bmp");
    ocl->addWidget(FormKit::fieldRow(QStringLiteral("图片格式"), m_imageFormat));
    m_imageQuality = new QSpinBox;
    m_imageQuality->setObjectName("autoCaptureImageQuality");
    m_imageQuality->setRange(1, 100); m_imageQuality->setValue(92);
    ocl->addWidget(FormKit::fieldRow(QStringLiteral("图片质量 / 清晰度"), m_imageQuality));
    m_imageQualityHint = new QLabel;
    m_imageQualityHint->setWordWrap(true); ocl->addWidget(m_imageQualityHint);

    m_outputDir = new QLineEdit;
    m_outputDir->setPlaceholderText(QString::fromUtf8("screenshots/auto"));
    ocl->addWidget(FormKit::fieldRow(
        QString::fromUtf8("\xe8\xbe\x93\xe5\x87\xba\xe7\x9b\xae\xe5\xbd\x95"),
        m_outputDir));

    ocl->addWidget(FormKit::toggleRow(
        QString::fromUtf8("\xe5\x90\x8c\xe6\x97\xb6\xe5\x86\x99 YOLO \xe6\xa0\x87\xe7\xad\xbe (.txt)"),
        true, m_saveLabel));

    ocl->addWidget(FormKit::toggleRow(QStringLiteral("按当前方案名建立子文件夹"),true,m_profileSubdir));m_profileSubdir->setObjectName("autoCaptureProfileSubdir");
    ocl->addWidget(FormKit::toggleRow(QStringLiteral("按每天日期建立子文件夹"),true,m_dateSubdir));
    m_dateSubdir->setObjectName("autoCaptureDateSubdir");
    m_dateSubdir->setToolTip(QStringLiteral("按本机日期保存到 YYYY-MM-DD 子目录，跨天自动切换。开启方案子目录时，路径为 输出目录/方案名/日期；图片与标签保存在同一个日期目录。"));
    m_effectiveDir=new QLabel;m_effectiveDir->setWordWrap(true);m_effectiveDir->setObjectName("autoCaptureEffectiveDir");ocl->addWidget(m_effectiveDir);
    m_openDirBtn = new QPushButton(QString::fromUtf8("\xe6\x89\x93\xe5\xbc\x80\xe7\x9b\xae\xe5\xbd\x95"));
    ocl->addWidget(m_openDirBtn);

    layout->addWidget(outCard);

    auto* stCard = new CardWidget(
        QString::fromUtf8("\xe7\x8a\xb6\xe6\x80\x81"),
        QString::fromUtf8("activity"));
    auto* scl = stCard->contentLayout();

    m_forceHeldLabel = new QLabel(QString::fromUtf8("\xe5\xbc\xba\xe5\x88\xb6\xe9\x94\xae: -"));
    scl->addWidget(m_forceHeldLabel);

    m_savedSessionLabel = new QLabel(QString::fromUtf8("\xe6\x9c\xac\xe6\xac\xa1\xe5\xad\x98\xe7\x9b\x98: 0"));
    scl->addWidget(m_savedSessionLabel);

    m_savedTotalLabel = new QLabel(QString::fromUtf8("\xe7\xb4\xaf\xe8\xae\xa1\xe5\xad\x98\xe7\x9b\x98: 0"));
    scl->addWidget(m_savedTotalLabel);

    m_resetBtn = new QPushButton(QString::fromUtf8("\xe9\x87\x8d\xe7\xbd\xae\xe6\x9c\xac\xe6\xac\xa1\xe8\xae\xa1\xe6\x95\xb0"));
    scl->addWidget(m_resetBtn);

    layout->addWidget(stCard);
    layout->addStretch();

    auto wire_save = [this](auto* w, auto sig) {
        connect(w, sig, this, &AutoCapturePage::saveToConfig);
    };
    wire_save(m_profileSubdir,&ToggleSwitch::toggled);
    wire_save(m_dateSubdir,&ToggleSwitch::toggled);
    connect(m_excluded,&QListWidget::itemChanged,this,&AutoCapturePage::saveToConfig);
    const auto updateFilters = [this, minSl, maxSl] {
        m_filterDetection->setEnabled(m_onDetection->isChecked());
        const bool filtered = m_onDetection->isChecked() && m_filterDetection->isChecked();
        minSl->setEnabled(filtered);
        m_minConf->setEnabled(filtered);
        maxSl->setEnabled(filtered);
        m_maxConf->setEnabled(filtered);
    };
    for (auto* toggle : {m_onDetection, m_filterDetection})
        connect(toggle, &ToggleSwitch::toggled, this, updateFilters);
    updateFilters();
    wire_save(m_enabled,       &ToggleSwitch::toggled);
    wire_save(m_onDetection, &ToggleSwitch::toggled);
    wire_save(m_triggerOnly,   &ToggleSwitch::toggled);
    wire_save(m_aimOnly,       &ToggleSwitch::toggled);
    connect(m_imageFormat, &QComboBox::currentIndexChanged, this, &AutoCapturePage::saveToConfig);
    connect(m_imageQuality, &QSpinBox::valueChanged, this, &AutoCapturePage::saveToConfig);
    wire_save(m_filterDetection,  &ToggleSwitch::toggled);
    wire_save(m_saveLabel,     &ToggleSwitch::toggled);
    connect(m_minConf, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double v) {
        if (!m_loading && v > m_maxConf->value()) {
            const QSignalBlocker b(m_maxConf);
            m_maxConf->setValue(v);
        }
        saveToConfig();
    });
    connect(m_maxConf, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double v) {
        if (!m_loading && v < m_minConf->value()) {
            const QSignalBlocker b(m_minConf);
            m_minConf->setValue(v);
        }
        saveToConfig();
    });
    connect(m_cooldownMs, QOverload<int>::of(&QSpinBox::valueChanged),
            this, &AutoCapturePage::saveToConfig);
    connect(m_forceKeys,  &QListWidget::itemChanged,
            this, &AutoCapturePage::saveToConfig);
    connect(m_outputDir,  &QLineEdit::editingFinished,
            this, &AutoCapturePage::saveToConfig);
    connect(m_openDirBtn, &QPushButton::clicked,
            this, &AutoCapturePage::onOpenDir);
    connect(m_resetBtn,   &QPushButton::clicked,
            this, &AutoCapturePage::onResetCounter);

    auto* classesTimer=new QTimer(this);classesTimer->setInterval(500);connect(classesTimer,&QTimer::timeout,this,&AutoCapturePage::refreshClasses);classesTimer->start();
    connect(classesTimer, &QTimer::timeout, this, &AutoCapturePage::refreshConfigHint);
    onLoadConfig();

    connect(&ConfigManager::instance(), &ConfigManager::configLoaded,
            this, &AutoCapturePage::onLoadConfig);
}

static QString joinKeys(const std::vector<std::string>& keys) {
    QString out;
    for (size_t i = 0; i < keys.size(); ++i) {
        if (i > 0) out.append(',');
        out.append(QString::fromStdString(keys[i]));
    }
    return out;
}

static std::vector<std::string> splitKeysQ(const QString& s) {
    std::vector<std::string> out;
    for (const auto& part : s.split(',', Qt::SkipEmptyParts)) {
        const QString trimmed = part.trimmed();
        if (!trimmed.isEmpty()) out.push_back(trimmed.toStdString());
    }
    return out;
}

void AutoCapturePage::onLoadConfig()
{
    m_loading = true;
    std::lock_guard<std::recursive_mutex> lk(configMutex);

    m_forceMode->setCurrentIndex(config.auto_capture_force_all?1:0);
    m_enabled->setChecked(config.auto_capture_enabled);
    m_onDetection->setChecked(config.auto_capture_on_detection);
    m_triggerOnly->setChecked(config.auto_capture_trigger_only);
    m_aimOnly->setChecked(config.auto_capture_aim_only);
    m_imageFormat->setCurrentIndex(std::max(0, m_imageFormat->findData(QString::fromStdString(AutoCapture::imageFormat(config.auto_capture_format)))));
    m_imageQuality->setValue(config.auto_capture_quality);
    m_minConf->setValue(static_cast<double>(config.auto_capture_min_conf));
    m_maxConf->setValue(static_cast<double>(config.auto_capture_max_conf));
    m_filterDetection->setChecked(!config.auto_capture_any_detection);
    m_cooldownMs->setValue(config.auto_capture_cooldown_ms);
    {QSignalBlocker block(m_forceKeys);
        for(const auto& key:config.auto_capture_force_keys){bool found=false;
            for(int i=0;i<m_forceKeys->count();++i)found|=m_forceKeys->item(i)->data(Qt::UserRole).toString()==QString::fromStdString(key);
            if(!found&&!key.empty()){auto* item=new QListWidgetItem(QString::fromStdString(key),m_forceKeys);item->setData(Qt::UserRole,QString::fromStdString(key));item->setFlags(item->flags()|Qt::ItemIsUserCheckable);}}
        for(int i=0;i<m_forceKeys->count();++i){auto* item=m_forceKeys->item(i);const auto key=item->data(Qt::UserRole).toString().toStdString();
            item->setCheckState(std::find(config.auto_capture_force_keys.begin(),config.auto_capture_force_keys.end(),key)!=config.auto_capture_force_keys.end()?Qt::Checked:Qt::Unchecked);}
    }
    m_outputDir->setText(QString::fromStdString(config.auto_capture_output_dir));
    m_saveLabel->setChecked(config.auto_capture_save_label);
    m_profileSubdir->setChecked(config.auto_capture_profile_subdir);refreshClasses();
    m_dateSubdir->setChecked(config.auto_capture_date_subdir);

    m_loading = false;
    refreshConfigHint();
}

void AutoCapturePage::saveToConfig()
{
    if (m_loading) return;

    {
        std::lock_guard<std::recursive_mutex> lk(configMutex);
        config.auto_capture_enabled     = m_enabled->isChecked();
        config.auto_capture_on_detection = m_onDetection->isChecked();
        config.auto_capture_trigger_only = m_triggerOnly->isChecked();
        config.auto_capture_aim_only = m_aimOnly->isChecked();
        config.auto_capture_format = m_imageFormat->currentData().toString().toStdString();
        config.auto_capture_quality = m_imageQuality->value();
        config.auto_capture_min_conf    = static_cast<float>(std::min(m_minConf->value(), m_maxConf->value()));
        config.auto_capture_max_conf    = static_cast<float>(std::max(m_minConf->value(), m_maxConf->value()));
        config.auto_capture_any_detection  = !m_filterDetection->isChecked();
        config.auto_capture_cooldown_ms = m_cooldownMs->value();
        config.auto_capture_force_all=m_forceMode->currentIndex()==1;
        config.auto_capture_force_keys.clear();
        for(int i=0;i<m_forceKeys->count();++i){const auto* item=m_forceKeys->item(i);
            if(item->checkState()==Qt::Checked)config.auto_capture_force_keys.push_back(item->data(Qt::UserRole).toString().toStdString());}
        config.auto_capture_output_dir  = m_outputDir->text().trimmed().toStdString();
        if (config.auto_capture_output_dir.empty())
            config.auto_capture_output_dir = "screenshots/auto";
        config.auto_capture_save_label  = m_saveLabel->isChecked();
        config.auto_capture_profile_subdir=m_profileSubdir->isChecked();config.auto_capture_excluded_classes.clear();
        config.auto_capture_date_subdir=m_dateSubdir->isChecked();
        for(int i=0;i<m_excluded->count();++i){const auto* item=m_excluded->item(i);if(item->checkState()==Qt::Checked)config.auto_capture_excluded_classes.push_back(item->data(Qt::UserRole).toInt());}
    }
    ConfigBridge::instance().markDirty();
    refreshConfigHint();
}

void AutoCapturePage::refreshConfigHint()
{
    {std::lock_guard lock(configMutex);const auto path=AutoCapture::captureDirectory(m_outputDir->text().toUtf8().toStdString(),config.configPath(),m_profileSubdir->isChecked(),m_dateSubdir->isChecked()).u8string();
        m_effectiveDir->setText(QStringLiteral("当前保存到：%1").arg(QDir::toNativeSeparators(QString::fromUtf8(reinterpret_cast<const char*>(path.data()),int(path.size())))));}
    const bool quality = AutoCapture::hasLossyQuality(m_imageFormat->currentData().toString().toStdString());
    m_imageQuality->setEnabled(quality);
    m_imageQualityHint->setText(quality ? QStringLiteral("质量 1–100，越高压缩损失越小、文件通常越大；不改变采集分辨率。")
        : QStringLiteral("此格式无损保存，质量数值不适用；保持原始采集分辨率。"));
    if (m_confBandHint) {
        if (m_onDetection->isChecked() && m_filterDetection->isChecked()) {
            m_confBandHint->setText(
                QStringLiteral("当前规则：仅「识别到目标时采集」受限，保存 %1 ≤ 置信度 ≤ %2 的画面（高于 %2 自动跳过）；扳机采集与热键采集不看置信度。")
                    .arg(m_minConf->value(), 0, 'f', 2)
                    .arg(m_maxConf->value(), 0, 'f', 2));
        } else {
            m_confBandHint->setText(QStringLiteral("未开启置信度区间筛选：识别到任意未排除类别均采集；扳机采集与热键采集不看置信度。"));
        }
    }
    m_configHint->setText(m_enabled->isChecked()
        ? QStringLiteral("启用条件满足任意一项即可采集。多个条件同时满足时，同一帧只保存一次。")
        : QStringLiteral("自动采集已关闭。"));
}

void AutoCapturePage::setForceHeld(bool held)
{
    m_forceHeldLabel->setText(held
        ? QString::fromUtf8("\xe5\xbc\xba\xe5\x88\xb6\xe9\x94\xae: \xe6\x8c\x89\xe4\xbd\x8f\xe4\xb8\xad")
        : QString::fromUtf8("\xe5\xbc\xba\xe5\x88\xb6\xe9\x94\xae: -"));
}

void AutoCapturePage::setSavedCounts(int session, int total)
{
    m_savedSessionLabel->setText(QString::fromUtf8("\xe6\x9c\xac\xe6\xac\xa1\xe5\xad\x98\xe7\x9b\x98: %1").arg(session));
    m_savedTotalLabel->setText(QString::fromUtf8("\xe7\xb4\xaf\xe8\xae\xa1\xe5\xad\x98\xe7\x9b\x98: %1").arg(total));
}

void AutoCapturePage::onResetCounter()
{
    AutoCapture::reset_session_counter();
}

void AutoCapturePage::onOpenDir()
{
    QString dir = m_outputDir->text().trimmed();
    if (dir.isEmpty()) dir = QString::fromUtf8("screenshots/auto");
    {std::lock_guard lock(configMutex);const auto path=AutoCapture::captureDirectory(dir.toUtf8().toStdString(),config.configPath(),m_profileSubdir->isChecked(),m_dateSubdir->isChecked()).u8string();dir=QString::fromUtf8(reinterpret_cast<const char*>(path.data()),int(path.size()));}
    QDir().mkpath(dir);
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(dir).absoluteFilePath()));
}

void AutoCapturePage::refreshClasses(){
    std::lock_guard lock(configMutex);
    std::vector<std::pair<int,QString>> classes;
    for(const auto& cf:config.class_filters)classes.emplace_back(cf.class_id,QStringLiteral("[%1] %2").arg(cf.class_id).arg(QString::fromUtf8(cf.class_name.c_str())));
    for(int id:config.auto_capture_excluded_classes)if(std::none_of(classes.begin(),classes.end(),[&](const auto& entry){return entry.first==id;}))classes.emplace_back(id,QStringLiteral("[%1] 未加载类别").arg(id));
    bool same=m_excluded->count()==int(classes.size());
    if(same)for(int i=0;i<m_excluded->count();++i){const auto* item=m_excluded->item(i);
        const bool checked=std::find(config.auto_capture_excluded_classes.begin(),config.auto_capture_excluded_classes.end(),classes[i].first)!=config.auto_capture_excluded_classes.end();
        if(item->data(Qt::UserRole).toInt()!=classes[i].first||item->text()!=classes[i].second||(item->checkState()==Qt::Checked)!=checked){same=false;break;}}
    if(same)return;
    const QSignalBlocker block(m_excluded);m_excluded->clear();
    for(const auto& [id,name]:classes){auto* item=new QListWidgetItem(name,m_excluded);item->setData(Qt::UserRole,id);item->setFlags(item->flags()|Qt::ItemIsUserCheckable);
        item->setCheckState(std::find(config.auto_capture_excluded_classes.begin(),config.auto_capture_excluded_classes.end(),id)!=config.auto_capture_excluded_classes.end()?Qt::Checked:Qt::Unchecked);}
}
