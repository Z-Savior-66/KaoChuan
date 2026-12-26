#pragma once
#include "janus/janus_serial.h"
#include <QComboBox>
#include <QSignalBlocker>
#include <QStandardItemModel>

// Loading an old unsupported rate must show its actual value without silently
// selecting the first preset or rewriting the user's saved configuration.
inline void selectJanusBaud(QComboBox* box, unsigned baud)
{
    const QSignalBlocker block(box);
    box->clear();
    for (const auto preset : janus::kSerialBaudPresets)
        box->addItem(QString::number(preset), preset);
    int index = box->findData(baud);
    if (index < 0) {
        const bool supported = janus::isSerialTargetBaudSupported(baud);
        box->addItem(QString::number(baud) + (supported ? QString() :
            QString::fromUtf8("（不支持，请重新选择）")), baud);
        index = box->count() - 1;
        if (!supported) {
            if (auto* model = qobject_cast<QStandardItemModel*>(box->model()))
                model->item(index)->setEnabled(false);
        }
    }
    box->setCurrentIndex(index);
}
