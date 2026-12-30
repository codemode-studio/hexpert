#pragma once

#include "speechcatalog.h"
#include "modelstore.h"
#include <QFileSystemWatcher>
#include <QJsonObject>
#include <QProcess>
#include <QUrl>
#include <QVariantList>

class Knowledge;
Q_MOC_INCLUDE("knowledge.h")

class Settings : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString position READ position WRITE setPosition NOTIFY changed)
    Q_PROPERTY(QString microphone READ microphone WRITE setMicrophone NOTIFY changed)
    Q_PROPERTY(QString speechModel READ speechModel WRITE setSpeechModel NOTIFY changed)
    Q_PROPERTY(QString speechLanguage READ speechLanguage WRITE setSpeechLanguage NOTIFY changed)
    Q_PROPERTY(bool saveFailed READ saveFailed NOTIFY changed)
    Q_PROPERTY(QVariantMap values READ values NOTIFY changed)
    Q_PROPERTY(Knowledge *knowledge READ knowledge CONSTANT)
    Q_PROPERTY(QString speechProblem READ speechProblem NOTIFY modelsChanged)
    Q_PROPERTY(bool hexAppInstalled READ hexAppInstalled NOTIFY modelsChanged)
    Q_PROPERTY(QVariantList presets READ presets CONSTANT)
    Q_PROPERTY(QVariantList inputs READ inputs NOTIFY inputsChanged)
    Q_PROPERTY(QVariantList models READ models NOTIFY modelsChanged)
    Q_PROPERTY(QVariantList languages READ languages NOTIFY languagesChanged)
    Q_PROPERTY(QString defaultModel READ defaultModel NOTIFY modelsChanged)
    Q_PROPERTY(QString modelStatus READ modelStatus NOTIFY modelsChanged)
    Q_PROPERTY(ModelStore *modelStore READ modelStore CONSTANT)

public:
    Settings();
    ~Settings() override;
    const QJsonObject &data() const { return m_config; }
    bool save(const QJsonObject &changes);
    bool privateMode() const { return m_config.value("privateMode").toBool(); }
    bool meetingsEnabled() const { return m_config.value("meetingsEnabled").toBool(); }
    bool meetingReminders() const { return m_config["meetingReminders"].toBool(m_config["calendarReminders"].toBool()); }
    bool hideFromSharing() const { return m_config.value("hideFromSharing").toBool(true); }
    QJsonObject section(const QString &key) const;
    QVariantMap values() const;
    Knowledge *knowledge();
    QString speechProblem() const;
    bool hexAppInstalled() const;
    QVariantList presets() const;
    Q_INVOKABLE QStringList localPaths(const QList<QUrl> &urls) const;
    Q_INVOKABLE bool updateKnowledge(const QStringList &paths, bool remove);
    static QString folder();
    static QString hexPath();
    Q_INVOKABLE bool changeKnowledge(const QString &id, bool enabled, bool remove);
    Q_INVOKABLE bool setValue(const QString &key, const QJsonValue &value);
    Q_INVOKABLE void setSleep(int seconds);
    Q_INVOKABLE QStringList automaticVocabulary() const;
    static QJsonObject defaults();
    static bool valid(const QString &key, const QJsonValue &value);
    // The values a setting picks from. Empty for any other setting.
    static QStringList choices(const QString &key);
    QString position() const;
    QString microphone() const { return m_config.value("microphone").toString(); }
    QString speechModel() const { return m_config.value("speechModel").toString(); }
    QString speechLanguage() const { return m_config.value("speechLanguage").toString(); }
    QString modelInUse() const { return speechModel().isEmpty() ? m_defaultModelId : speechModel(); }
    QString languageInUse() const;
    bool saveFailed() const { return m_saveFailed; }
    QVariantList inputs() const { return m_inputs; }
    bool withoutMicrophone() const { return m_inputsRead && m_inputs.isEmpty(); }
    QVariantList models() const { return m_models; }
    QVariantList languages() const;
    Q_INVOKABLE QVariantMap speechLanguagePlan(const QString &language) const;
    Q_INVOKABLE bool applySpeechLanguage(const QString &language, const QString &modelId = {});
    QString defaultModel() const { return m_defaultModel; }
    QString modelStatus() const { return m_status; }
    ModelStore *modelStore() { return &m_store; }
    void setPosition(const QString &position);
    void setMicrophone(const QString &name);
    void setSpeechModel(const QString &id);
    void setSpeechLanguage(const QString &language);
    Q_INVOKABLE void refreshSpeech();

signals:
    void changed();
    void inputsChanged();
    void modelsChanged();
    void languagesChanged();

private:
    void watchConfig();
    void reload();
    QFileSystemWatcher m_watcher;
    Knowledge *m_knowledge = nullptr;
    void loadModels(const QJsonValue &models, const QString &defaultName);
    QJsonObject m_config;
    bool m_saveFailed = false;
    QProcess m_devices;
    SpeechCatalog m_catalog;
    ModelStore m_store;
    QJsonValue m_catalogModels;
    QString m_catalogDefault;
    QVariantList m_inputs;
    bool m_inputsRead = false;
    QVariantList m_models;
    QHash<QString, QStringList> m_languages;
    struct SpeechModelInfo {
        QString id, name, size;
        QStringList languages;
        bool installed = false, downloadable = false, wildcard = false;
        bool supports(const QString &code) const {
            return code.isEmpty() || (code == "auto" ? languages.contains("auto") : (wildcard || languages.contains(code)));
        }
    };
    struct PendingLanguage {
        QString model, language;
        QMetaObject::Connection done, changed;
        void clear() { QObject::disconnect(done); QObject::disconnect(changed); done = {}; changed = {}; model.clear(); language.clear(); }
        ~PendingLanguage() { clear(); }
    };
    bool currentModelSupports(const QString &language) const;
    QList<SpeechModelInfo> m_speechModels;
    QString m_defaultModelId;
    PendingLanguage m_pendingLanguage;
    QString m_defaultModel;
    QString m_status;
};
