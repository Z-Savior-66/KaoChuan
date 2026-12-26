#pragma once

#include <QObject>
#include "auto_save.h"

class QTimer;

class ConfigBridge : public QObject {
    Q_OBJECT

public:
    static ConfigBridge& instance();

    void syncToRuntime();
    void syncFromRuntime();
    void markDirty();
    void flush();
    void discardPendingSave();
    static bool autoSavePreference();
    bool autoSaveEnabled() const { return m_autoSaver.enabled(); }
    void setAutoSaveEnabled(bool enabled);

signals:
    void autoSaveChanged(bool enabled);

private slots:
    void onSaveTimeout();

private:
    ConfigBridge();
    ConfigAutoSaver m_autoSaver;
};
