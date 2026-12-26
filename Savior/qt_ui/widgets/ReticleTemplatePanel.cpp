#include "ReticleTemplatePanel.h"
#include "capture/capture.h"
#include "config/ConfigManager.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include "crosshair/hitmarker_filter.h"
#include "crosshair/reticle_templates.h"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QUuid>
#include <algorithm>
namespace {
QPixmap thumbnail(const crosshair::ReticleTemplate& t,QSize size){
    QImage source(QString::fromStdString(t.imagePath));
    // Transparent source alpha contains only optical strokes.
    QPixmap image(size);image.fill(QColor("#19191C"));QPainter painter(&image);
    const double scale=std::min(double(size.width()-12)/source.width(),double(size.height()-12)/source.height());
    const QSizeF target(source.width()*scale,source.height()*scale);const QPointF offset((size.width()-target.width())/2,(size.height()-target.height())/2);
    painter.drawImage(QRectF(offset,target),source);
    const QPointF anchor=offset+QPointF((t.anchor.x+.5)*scale,(t.anchor.y+.5)*scale);
    painter.setPen(QPen(QColor("#57E5BC"),1));painter.drawEllipse(anchor,3,3);
    painter.drawLine(anchor+QPointF(-7,0),anchor+QPointF(-4,0));painter.drawLine(anchor+QPointF(4,0),anchor+QPointF(7,0));
    return image;
}
bool writeDocument(const QString& path,const QJsonObject& root){QSaveFile file(path);if(!file.open(QIODevice::WriteOnly))return false;
    const auto data=QJsonDocument(root).toJson(QJsonDocument::Indented);if(file.write(data)!=data.size())return false;return file.commit();}
}
ReticleTemplatePanel::ReticleTemplatePanel(QWidget* parent):QWidget(parent){
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    auto* card=new CardWidget(QStringLiteral("异形准星模板"),QStringLiteral("focus"));layout->addWidget(card);auto* content=card->contentLayout();
    enabled_=new QCheckBox(QStringLiteral("启用异形模板适配（五套算法通用）"));enabled_->setObjectName("crosshairTemplateEnabled");content->addWidget(enabled_);
    auto* hint=new QLabel(QStringLiteral("提前勾选要用的准星；绿色圆点为图案内的瞄点。模板不包含网页截图相对屏幕中心的偏移。未匹配到已选模板时视为未找到。"));hint->setWordWrap(true);hint->setStyleSheet("color:#ABA697;font-size:12px;");content->addWidget(hint);
    scale_=new QDoubleSpinBox;scale_->setObjectName("crosshairTemplateScale");scale_->setRange(.25,3);scale_->setDecimals(2);scale_->setSingleStep(.05);scale_->setSuffix(QStringLiteral(" 倍"));
    scale_->setToolTip(QStringLiteral("原始模板按 1920×1080 截图提取。按实际采集后的准星像素大小调整；缩放在配置修改时预先计算。取样范围必须容纳完整模板。"));content->addWidget(FormKit::fieldRow(QStringLiteral("模板尺寸缩放"),scale_));
    auto* bar=new QHBoxLayout;auto* search=new QLineEdit;search->setPlaceholderText(QStringLiteral("搜索瞄具名称"));auto* reload=new QPushButton(QStringLiteral("重新载入"));reload->setObjectName("crosshairTemplateReload");auto* import=new QPushButton(QStringLiteral("导入透明 PNG"));
    auto* captureLive=new QPushButton(QStringLiteral("从画面截取新模板"));captureLive->setObjectName("crosshairTemplateCaptureLive");
    captureLive->setToolTip(QStringLiteral("开镜对着纯色墙点一下：直接按当前找色掩码扣出实时画面中心准星，自动保存并激活为自定义异形模板。"));
    remove_=new QPushButton(QStringLiteral("删除导入模板"));remove_->setObjectName("crosshairTemplateDelete");remove_->setEnabled(false);
    for(auto* btn:{captureLive,import,remove_,reload}) FormKit::matchInputHeight(btn,search);
    bar->addWidget(search,1);bar->addWidget(captureLive);bar->addWidget(import);bar->addWidget(remove_);bar->addWidget(reload);content->addLayout(bar);
    list_=new QListWidget;list_->setObjectName("crosshairTemplateList");list_->setViewMode(QListView::IconMode);list_->setResizeMode(QListView::Adjust);list_->setMovement(QListView::Static);list_->setIconSize({118,82});list_->setGridSize({170,128});list_->setWordWrap(true);list_->setFixedHeight(280);content->addWidget(list_);
    auto* details=new QHBoxLayout;preview_=new QLabel;preview_->setFixedSize(170,140);details->addWidget(preview_);
    auto* fields=new QVBoxLayout;status_=new QLabel;status_->setWordWrap(true);fields->addWidget(status_);
    auto* centres=new QHBoxLayout;x_=new QDoubleSpinBox;y_=new QDoubleSpinBox;
    x_->setObjectName("crosshairTemplateAnchorX");y_->setObjectName("crosshairTemplateAnchorY");
    for(auto* spin:{x_,y_}){spin->setRange(0,511);spin->setDecimals(2);spin->setSingleStep(.25);}
    centres->addWidget(new QLabel(QStringLiteral("中心 X")));centres->addWidget(x_);centres->addWidget(new QLabel(QStringLiteral("Y")));centres->addWidget(y_);
    auto* save=new QPushButton(QStringLiteral("保存中心"));save->setObjectName("crosshairTemplateSaveAnchor");centres->addWidget(save);fields->addLayout(centres);
    auto* actionRow=new QHBoxLayout;
    auto* fitBtn=new QPushButton(QStringLiteral("一键适配当前画面"));fitBtn->setObjectName("crosshairTemplateAutoFit");
    fitBtn->setToolTip(QStringLiteral("选中已有镜子并在游戏里开镜后点一下：自动扫描 0.5x~2.0x 最佳缩放倍数并同步建议配色。"));
    auto* palette=new QPushButton(QStringLiteral("添加此模板建议配色"));palette->setObjectName("crosshairTemplateApplyColors");palette->setToolTip(QStringLiteral("将模板建议范围追加到当前绑定热键的现有颜色列表，相同范围不重复添加；保留已有颜色。"));
    actionRow->addWidget(fitBtn);actionRow->addWidget(palette);actionRow->addStretch();
    fields->addLayout(actionRow);details->addLayout(fields,1);content->addLayout(details);
    connect(enabled_,&QCheckBox::toggled,this,[this](bool v){if(!loading_)ConfigManager::instance().setCrosshairTemplateEnabled(v);});
    connect(scale_,QOverload<double>::of(&QDoubleSpinBox::valueChanged),this,[this](double v){if(!loading_)ConfigManager::instance().setCrosshairTemplateScale(v);});
    connect(list_,&QListWidget::itemChanged,this,[this](QListWidgetItem*){if(loading_)return;QStringList ids;
        for(int i=0;i<list_->count();++i){auto* item=list_->item(i);if(item->checkState()==Qt::Checked)ids.push_back(item->data(Qt::UserRole).toString());}
        ConfigManager::instance().setCrosshairTemplateIds(ids.join(','));});
    connect(list_,&QListWidget::currentRowChanged,this,[this]{detail();});
    connect(search,&QLineEdit::textChanged,this,[this](const QString& text){for(int i=0;i<list_->count();++i)list_->item(i)->setHidden(!list_->item(i)->text().contains(text,Qt::CaseInsensitive));});
    connect(reload,&QPushButton::clicked,this,[this]{crosshair::reticleCatalog(true);rebuild();auto& cfg=ConfigManager::instance();cfg.setCrosshairTemplateIds(cfg.crosshairTemplateIds());});
    connect(save,&QPushButton::clicked,this,[this]{saveAnchor();});connect(import,&QPushButton::clicked,this,[this]{importTemplate();});
    connect(captureLive,&QPushButton::clicked,this,[this]{captureLiveTemplate();});
    connect(fitBtn,&QPushButton::clicked,this,[this]{autoFitCurrentTemplate();});
    connect(remove_,&QPushButton::clicked,this,[this]{removeTemplate();});
    connect(palette,&QPushButton::clicked,this,[this]{auto* item=list_->currentItem();if(!item)return;for(const auto& t:crosshair::reticleCatalog()->entries)if(item->data(Qt::UserRole).toString()==QString::fromStdString(t.id)){
        if(t.colors.empty()){status_->setText(QStringLiteral("此模板未附带建议配色，请使用屏幕取色。"));return;}auto colors=ConfigManager::instance().crosshairColors();
        for(const auto& b:t.colors){ConfigManager::ColorProfile c;c.name=QString::fromStdString(t.name);c.exactHsv=true;c.hLow=b.h_low;c.hHigh=b.h_high;c.sMin=b.s_min;c.sMax=b.s_max;c.vMin=b.v_min;c.vMax=b.v_max;
            const bool exists=std::any_of(colors.begin(),colors.end(),[&](const auto& old){return old.enabled&&old.exactHsv&&old.hLow==c.hLow&&old.hHigh==c.hHigh&&old.sMin==c.sMin&&old.sMax==c.sMax&&old.vMin==c.vMin&&old.vMax==c.vMax;});
            if(!exists)colors.push_back(c);}ConfigManager::instance().setCrosshairColors(colors);ConfigManager::instance().crosshairEditorChanged();break;}});
    connect(&ConfigManager::instance(),&ConfigManager::configLoaded,this,[this]{load();});
    connect(&ConfigManager::instance(),&ConfigManager::crosshairEditorChanged,this,[this]{load();});load();
}
void ReticleTemplatePanel::load(){loading_=true;auto& cfg=ConfigManager::instance();enabled_->setChecked(cfg.crosshairTemplateEnabled());scale_->setValue(cfg.crosshairTemplateScale());loading_=false;rebuild();}
void ReticleTemplatePanel::rebuild(){const auto prior=list_->currentItem()?list_->currentItem()->data(Qt::UserRole).toString():QString();loading_=true;const auto source=crosshair::reticleCatalog();const auto selected=ConfigManager::instance().crosshairTemplateIds().split(',');
    list_->clear();for(const auto& t:source->entries){auto* item=new QListWidgetItem(QIcon(thumbnail(t,{118,82})),QString::fromStdString(t.name)+QStringLiteral("\n%1 × %2").arg(t.mask.cols).arg(t.mask.rows),list_);
        item->setData(Qt::UserRole,QString::fromStdString(t.id));item->setFlags(item->flags()|Qt::ItemIsUserCheckable);item->setCheckState(selected.contains(QString::fromStdString(t.id))?Qt::Checked:Qt::Unchecked);item->setToolTip(QString::fromStdString(t.name)+QStringLiteral("\n中心 (%1, %2)，模板内坐标").arg(t.anchor.x).arg(t.anchor.y));}
    loading_=false;if(list_->count()){int row=0;for(int i=0;i<list_->count();++i)if(list_->item(i)->data(Qt::UserRole).toString()==prior)row=i;list_->setCurrentRow(row);}else {status_->setText(QStringLiteral("模板库未加载：%1\n%2").arg(QString::fromStdString(source->error),QString::fromStdString(source->directory)));preview_->clear();}detail();}
void ReticleTemplatePanel::detail(){auto* current=list_->currentItem();remove_->setEnabled(current&&current->data(Qt::UserRole).toString().startsWith("custom-"));if(!current)return;const auto source=crosshair::reticleCatalog();
    for(const auto& t:source->entries)if(current->data(Qt::UserRole).toString()==QString::fromStdString(t.id)){
        preview_->setPixmap(thumbnail(t,preview_->size()));x_->setMaximum(t.mask.cols-1);y_->setMaximum(t.mask.rows-1);x_->setValue(t.anchor.x);y_->setValue(t.anchor.y);
        status_->setText(QString::fromStdString(t.name)+QStringLiteral("\n%1 × %2 px · 中心为模板内坐标\n中心保存在外部模板库，可独立修正。").arg(t.mask.cols).arg(t.mask.rows));break;}}
void ReticleTemplatePanel::saveAnchor(){auto* item=list_->currentItem();if(!item)return;const auto source=crosshair::reticleCatalog();const auto path=QString::fromStdString(source->directory)+"/calibration.json";
    QFile file(path);QJsonObject root;if(file.open(QIODevice::ReadOnly)){root=QJsonDocument::fromJson(file.readAll()).object();file.close();}auto rows=root["centres"].toArray();
    const QJsonObject saved{{"id",item->data(Qt::UserRole).toString()},{"anchor",QJsonArray{x_->value(),y_->value()}}};bool found=false;
    for(int i=0;i<rows.size();++i)if(rows[i].toObject()["id"].toString()==item->data(Qt::UserRole).toString()){rows[i]=saved;found=true;break;}
    if(!found)rows.push_back(saved);root["centres"]=rows;if(!writeDocument(path,root)){status_->setText(QStringLiteral("保存失败，请检查模板库文件写入权限"));return;}
    const auto id=item->data(Qt::UserRole);crosshair::reticleCatalog(true);rebuild();for(int i=0;i<list_->count();++i)if(list_->item(i)->data(Qt::UserRole)==id)list_->setCurrentRow(i);
    auto& cfg=ConfigManager::instance();cfg.setCrosshairTemplateIds(cfg.crosshairTemplateIds());}
void ReticleTemplatePanel::importTemplate(){const auto path=QFileDialog::getOpenFileName(this,QStringLiteral("选择仅含准星的透明图像"),{},QStringLiteral("PNG (*.png)"));if(path.isEmpty())return;
    QImage image(path);if(image.isNull()||!image.hasAlphaChannel()||image.width()>512||image.height()>512||image.width()<2||image.height()<2){status_->setText(QStringLiteral("需要 2～512 px 的透明 PNG；透明区作为背景，保留区作为准星。"));return;}
    const auto source=crosshair::reticleCatalog();const auto directory=QString::fromStdString(source->directory);QDir().mkpath(directory);
    const auto id="custom-"+QUuid::createUuid().toString(QUuid::WithoutBraces);const auto imageName=id+".png";
    QFile file(directory+"/custom.json");QJsonObject root;if(file.open(QIODevice::ReadOnly)){root=QJsonDocument::fromJson(file.readAll()).object();file.close();}root["version"]=1;
    auto rows=root["templates"].toArray();rows.push_back(QJsonObject{{"id",id},{"name",QFileInfo(path).completeBaseName()},{"image",imageName},{"anchor",QJsonArray{(image.width()-1)/2.,(image.height()-1)/2.}},{"color","custom"}});root["templates"]=rows;
    if(!image.save(directory+"/"+imageName)||!writeDocument(directory+"/custom.json",root)){status_->setText(QStringLiteral("导入失败，请检查模板库写入权限。"));return;}
    crosshair::reticleCatalog(true);rebuild();for(int i=0;i<list_->count();++i)if(list_->item(i)->data(Qt::UserRole).toString()==id)list_->setCurrentRow(i);
    status_->setText(QStringLiteral("已导入，请先修正图案内的瞄点并保存中心，再勾选激活。"));
}

void ReticleTemplatePanel::removeTemplate(){
    const auto* item=list_->currentItem();if(!item)return;const QString id=item->data(Qt::UserRole).toString();if(!id.startsWith("custom-"))return;
    const QDir directory(QString::fromStdString(crosshair::reticleCatalog()->directory));
    QFile manifest(directory.filePath("custom.json"));if(!manifest.open(QIODevice::ReadOnly)){status_->setText(QStringLiteral("无法读取导入模板列表。"));return;}
    auto root=QJsonDocument::fromJson(manifest.readAll()).object();manifest.close();auto rows=root["templates"].toArray();QString imageName;bool found=false;
    for(int i=rows.size()-1;i>=0;--i)if(rows[i].toObject()["id"].toString()==id){imageName=rows[i].toObject()["image"].toString();rows.removeAt(i);found=true;}
    if(!found)return;root["templates"]=rows;if(!writeDocument(manifest.fileName(),root)){status_->setText(QStringLiteral("删除失败，模板列表无法写入。"));return;}
    // Delete only the imported file owned by this ID, directly in this library.
    const QFileInfo image(directory.filePath(imageName));const bool shared=std::any_of(rows.begin(),rows.end(),[&](const auto& row){return row.toObject()["image"].toString()==imageName;});
    bool imageRemoved=true;
    if(!shared&&imageName==id+".png"&&!image.isSymLink()&&image.canonicalPath()==QFileInfo(directory.absolutePath()).canonicalFilePath())
        imageRemoved=!image.exists()||QFile::remove(image.absoluteFilePath());
    QFile calibration(directory.filePath("calibration.json"));if(calibration.open(QIODevice::ReadOnly)){auto centresRoot=QJsonDocument::fromJson(calibration.readAll()).object();calibration.close();auto centres=centresRoot["centres"].toArray();for(int i=centres.size()-1;i>=0;--i)if(centres[i].toObject()["id"].toString()==id)centres.removeAt(i);centresRoot["centres"]=centres;writeDocument(calibration.fileName(),centresRoot);}
    crosshair::reticleCatalog(true);ConfigManager::instance().removeCrosshairTemplateId(id);rebuild();
    status_->setText(imageRemoved?QStringLiteral("已删除导入模板。"):QStringLiteral("模板已移除，图片文件暂时无法删除，请检查文件占用。"));
}

namespace {
cv::Mat buildLiveCrosshairMask(const cv::Mat& frame, int rw, int rh, int offsetY,
                               const QList<ConfigManager::ColorProfile>& colors,
                               const std::vector<crosshair::UnifiedBand>* fallbackBands,
                               cv::Mat& outBgrPatch) {
    if (frame.empty() || frame.cols < 16 || frame.rows < 16) return {};
    rw = std::clamp(rw, 16, std::min(320, frame.cols));
    rh = std::clamp(rh, 16, std::min(320, frame.rows));
    const int cx = frame.cols / 2;
    const int cy = std::clamp(frame.rows / 2 + offsetY, 0, frame.rows - 1);
    const int x0 = std::clamp(cx - rw / 2, 0, frame.cols - rw);
    const int y0 = std::clamp(cy - rh / 2, 0, frame.rows - rh);
    cv::Mat patch = frame(cv::Rect(x0, y0, rw, rh));
    if (patch.channels() == 4) cv::cvtColor(patch, outBgrPatch, cv::COLOR_BGRA2BGR);
    else if (patch.channels() == 1) cv::cvtColor(patch, outBgrPatch, cv::COLOR_GRAY2BGR);
    else outBgrPatch = patch.clone();
    cv::Mat hsv;
    cv::cvtColor(outBgrPatch, hsv, cv::COLOR_BGR2HSV);
    cv::Mat mask = cv::Mat::zeros(hsv.size(), CV_8UC1);
    auto applyBand = [&](int hLo, int hHi, int sMin, int sMax, int vMin, int vMax) {
        cv::Mat band;
        if (hLo <= hHi) {
            cv::inRange(hsv, cv::Scalar(hLo, sMin, vMin), cv::Scalar(hHi, sMax, vMax), band);
        } else {
            cv::Mat b1, b2;
            cv::inRange(hsv, cv::Scalar(hLo, sMin, vMin), cv::Scalar(179, sMax, vMax), b1);
            cv::inRange(hsv, cv::Scalar(0, sMin, vMin), cv::Scalar(hHi, sMax, vMax), b2);
            cv::bitwise_or(b1, b2, band);
        }
        cv::bitwise_or(mask, band, mask);
    };
    int used = 0;
    for (const auto& c : colors) {
        if (!c.enabled) continue;
        applyBand(c.hLow, c.hHigh, c.sMin, c.sMax, c.vMin, c.vMax);
        ++used;
    }
    if (used == 0 && fallbackBands) {
        for (const auto& b : *fallbackBands)
            applyBand(b.h_low, b.h_high, b.s_min, b.s_max, b.v_min, b.v_max);
    }
    crosshair::suppressHitmarkerX(mask.data, mask.cols, mask.rows, mask.cols * 0.5, mask.rows * 0.5);
    return mask;
}
} // namespace

void ReticleTemplatePanel::autoFitCurrentTemplate() {
    auto* item = list_->currentItem();
    if (!item) {
        status_->setText(QStringLiteral("请先在列表中选中一个已有镜子模板。"));
        return;
    }
    const QString qid = item->data(Qt::UserRole).toString();
    const std::string id = qid.toStdString();
    const auto cat = crosshair::reticleCatalog();
    const crosshair::ReticleTemplate* tmpl = nullptr;
    for (const auto& t : cat->entries) {
        if (t.id == id) { tmpl = &t; break; }
    }
    if (!tmpl) return;

    cv::Mat frameCopy;
    {
        std::lock_guard<std::mutex> lk(frameMutex);
        if (!latestFrame.empty()) frameCopy = latestFrame.clone();
    }
    if (frameCopy.empty()) {
        status_->setText(QStringLiteral("未获取到实时采集画面，请先开启会话并开镜再点「一键适配当前画面」。"));
        return;
    }

    auto& cfg = ConfigManager::instance();
    const int rw = std::max(cfg.crosshairRectW(), std::min(256, int(tmpl->mask.cols * 2) + 24));
    const int rh = std::max(cfg.crosshairRectH(), std::min(256, int(tmpl->mask.rows * 2) + 24));
    cv::Mat bgr;
    cv::Mat mask = buildLiveCrosshairMask(frameCopy, rw, rh, cfg.crosshairOffsetY(),
                                          cfg.crosshairColors(), &tmpl->colors, bgr);
    if (mask.empty() || cv::countNonZero(mask) < 3) {
        status_->setText(QStringLiteral("当前画面中心未提取到有效准星像素，请先确认已开镜并配置好准星颜色（或先点「添加此模板建议配色」）。"));
        return;
    }

    const auto fit = crosshair::fitReticleScale(id, mask, {mask.cols * 0.5f, mask.rows * 0.5f}, 0.50, 2.00, 0.05);
    if (!fit.matched) {
        status_->setText(QStringLiteral("在 0.50x～2.00x 范围内未匹配到「%1」。如果该镜子形状与预置素材差异较大，可直接点上方「从画面截取新模板」。")
                             .arg(QString::fromStdString(tmpl->name)));
        return;
    }

    // Sync template suggested colors if current hotkey does not already have them enabled.
    int addedColors = 0;
    if (!tmpl->colors.empty()) {
        auto colors = cfg.crosshairColors();
        for (const auto& b : tmpl->colors) {
            ConfigManager::ColorProfile c;
            c.name = QString::fromStdString(tmpl->name);
            c.enabled = true;
            c.exactHsv = true;
            c.hLow = b.h_low; c.hHigh = b.h_high;
            c.sMin = b.s_min; c.sMax = b.s_max;
            c.vMin = b.v_min; c.vMax = b.v_max;
            const bool exists = std::any_of(colors.begin(), colors.end(), [&](const auto& old) {
                return old.enabled && old.exactHsv && old.hLow == c.hLow && old.hHigh == c.hHigh &&
                       old.sMin == c.sMin && old.sMax == c.sMax && old.vMin == c.vMin && old.vMax == c.vMax;
            });
            if (!exists) {
                colors.push_back(c);
                ++addedColors;
            }
        }
        if (addedColors > 0) {
            cfg.setCrosshairColors(colors);
            emit cfg.crosshairEditorChanged();
        }
    }

    // Apply fitted scale, enable template mode, and ensure this template is checked.
    scale_->setValue(fit.scale);
    enabled_->setChecked(true);
    if (item->checkState() != Qt::Checked) item->setCheckState(Qt::Checked);
    status_->setText(QStringLiteral("适配成功：「%1」最佳缩放 %2 倍（匹配分 %3）%4，已自动应用并勾选启用。")
                         .arg(QString::fromStdString(tmpl->name))
                         .arg(fit.scale, 0, 'f', 2)
                         .arg(fit.score, 0, 'f', 0)
                         .arg(addedColors > 0 ? QStringLiteral("，并同步了 %1 条建议配色").arg(addedColors) : QString()));
}

void ReticleTemplatePanel::captureLiveTemplate() {
    cv::Mat frameCopy;
    {
        std::lock_guard<std::mutex> lk(frameMutex);
        if (!latestFrame.empty()) frameCopy = latestFrame.clone();
    }
    if (frameCopy.empty()) {
        status_->setText(QStringLiteral("未获取到实时采集画面，请先开启会话并开镜对着纯色背景再截取。"));
        return;
    }

    auto& cfg = ConfigManager::instance();
    cv::Mat bgr;
    cv::Mat mask = buildLiveCrosshairMask(frameCopy, cfg.crosshairRectW(), cfg.crosshairRectH(),
                                          cfg.crosshairOffsetY(), cfg.crosshairColors(), nullptr, bgr);
    if (mask.empty() || cv::countNonZero(mask) < 3) {
        status_->setText(QStringLiteral("中心区域未提取到准星像素，请先启用对应找色色档（或点上方「一键中心取色」）再截取。"));
        return;
    }

    std::vector<cv::Point> pts;
    cv::findNonZero(mask, pts);
    cv::Rect box = cv::boundingRect(pts);
    // Pad 1px margin inside ROI
    const int x0 = std::max(0, box.x - 1);
    const int y0 = std::max(0, box.y - 1);
    const int x1 = std::min(mask.cols, box.x + box.width + 1);
    const int y1 = std::min(mask.rows, box.y + box.height + 1);
    const cv::Rect crop(x0, y0, x1 - x0, y1 - y0);
    if (crop.width < 2 || crop.height < 2 || crop.width > 512 || crop.height > 512) {
        status_->setText(QStringLiteral("截取到的区域尺寸无效（%1×%2），请缩小找色取样范围或避开同色背景。").arg(crop.width).arg(crop.height));
        return;
    }

    bool ok = false;
    const QString name = QInputDialog::getText(
        this, QStringLiteral("保存实机截取模板"),
        QStringLiteral("模板名称（例如：三角洲-绿倒T）："),
        QLineEdit::Normal, QStringLiteral("实机准星"), &ok).trimmed();
    if (!ok || name.isEmpty()) return;

    QImage outImg(crop.width, crop.height, QImage::Format_RGBA8888);
    outImg.fill(Qt::transparent);
    for (int y = 0; y < crop.height; ++y) {
        const auto* mrow = mask.ptr<unsigned char>(crop.y + y) + crop.x;
        const auto* brow = bgr.ptr<cv::Vec3b>(crop.y + y) + crop.x;
        for (int x = 0; x < crop.width; ++x) {
            if (mrow[x]) {
                const cv::Vec3b c = brow[x];
                outImg.setPixelColor(x, y, QColor(c[2], c[1], c[0], 255));
            }
        }
    }

    // Bullet point anchor = ROI center expressed in cropped template coordinates (clamped inside crop)
    const double anchorX = std::clamp(mask.cols * 0.5 - crop.x, 0.0, double(crop.width - 1));
    const double anchorY = std::clamp(mask.rows * 0.5 - crop.y, 0.0, double(crop.height - 1));

    const auto source = crosshair::reticleCatalog();
    const QString directory = QString::fromStdString(source->directory);
    QDir().mkpath(directory);
    const QString id = "custom-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString imageName = id + ".png";

    QFile file(directory + "/custom.json");
    QJsonObject root;
    if (file.open(QIODevice::ReadOnly)) {
        root = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
    }
    root["version"] = 1;
    auto rows = root["templates"].toArray();
    rows.push_back(QJsonObject{
        {"id", id},
        {"name", name},
        {"image", imageName},
        {"anchor", QJsonArray{anchorX, anchorY}},
        {"color", "custom"}
    });
    root["templates"] = rows;
    if (!outImg.save(directory + "/" + imageName) || !writeDocument(directory + "/custom.json", root)) {
        status_->setText(QStringLiteral("保存截取模板失败，请检查模板库写入权限。"));
        return;
    }

    crosshair::reticleCatalog(true);
    rebuild();
    for (int i = 0; i < list_->count(); ++i) {
        if (list_->item(i)->data(Qt::UserRole).toString() == id) {
            list_->setCurrentRow(i);
            list_->item(i)->setCheckState(Qt::Checked);
            break;
        }
    }
    scale_->setValue(1.0);
    enabled_->setChecked(true);
    status_->setText(QStringLiteral("已从实时画面截取「%1」（%2×%3 px）并自动启用；如需微调弹着点可修改下方中心 X/Y 后点保存。")
                         .arg(name).arg(crop.width).arg(crop.height));
}
