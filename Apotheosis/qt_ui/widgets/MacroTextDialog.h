#pragma once
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QFileDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QVBoxLayout>
#include <QCheckBox>
#include <functional>
namespace macro_text {
inline void dialog(QWidget* parent,const QString& title,const QString& text,
    std::function<QString(const QString&,bool)> apply={},bool showOverwrite=true){
    QDialog window(parent);window.setWindowTitle(title);window.resize(850,650);auto* layout=new QVBoxLayout(&window);
    auto* editor=new QPlainTextEdit;editor->setObjectName("macroTextEditor");editor->setPlainText(text);editor->setReadOnly(!apply);layout->addWidget(editor,1);
    auto* status=new QLabel;status->setWordWrap(true);layout->addWidget(status);
    auto* overwrite=new QCheckBox(QStringLiteral("覆盖相同 ID 的宏（其余宏保留）"));overwrite->setObjectName("macroTextOverwrite");overwrite->setVisible(bool(apply)&&showOverwrite);layout->addWidget(overwrite);
    auto* bar=new QHBoxLayout;auto* copy=new QPushButton(QStringLiteral("复制文本"));auto* save=new QPushButton(QStringLiteral("保存为文件"));auto* open=new QPushButton(QStringLiteral("读取文件"));auto* ok=new QPushButton(apply?QStringLiteral("校验并导入"):QStringLiteral("关闭"));
    bar->addWidget(copy);bar->addWidget(save);if(apply)bar->addWidget(open);bar->addStretch();bar->addWidget(ok);layout->addLayout(bar);
    QObject::connect(copy,&QPushButton::clicked,&window,[&]{qApp->clipboard()->setText(editor->toPlainText());status->setText(QStringLiteral("已复制"));});
    QObject::connect(save,&QPushButton::clicked,&window,[&]{const auto path=QFileDialog::getSaveFileName(&window,QStringLiteral("保存 UTF-8 JSON"),"macro.json","JSON (*.json);;文本 (*.txt)");if(path.isEmpty())return;QSaveFile file(path);const auto data=editor->toPlainText().toUtf8();if(!file.open(QIODevice::WriteOnly)||file.write(data)!=data.size()||!file.commit())status->setText(QStringLiteral("文件保存失败"));else status->setText(QStringLiteral("已保存"));});
    QObject::connect(open,&QPushButton::clicked,&window,[&]{const auto path=QFileDialog::getOpenFileName(&window,QStringLiteral("读取宏文本"),{},"JSON / 文本 (*.json *.txt)");if(path.isEmpty())return;QFile file(path);if(!file.open(QIODevice::ReadOnly)||file.size()>2*1024*1024){status->setText(QStringLiteral("读取失败或文件超过 2 MiB"));return;}editor->setPlainText(QString::fromUtf8(file.readAll()));});
    QObject::connect(ok,&QPushButton::clicked,&window,[&]{if(apply){const auto error=apply(editor->toPlainText(),overwrite->isChecked());if(!error.isEmpty()){status->setText(error);return;}}window.accept();});window.exec();
}
}
