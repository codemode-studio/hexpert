#include "setupneeds.h"

#include "assistant.h"
#include "calendar.h"
#include "desktop.h"
#include "router.h"
#include "settings.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <algorithm>

SetupNeeds::SetupNeeds(Settings &settings, Assistant &assistant, Router &router, Desktop &desktop)
    : m_settings(settings), m_assistant(assistant), m_router(router), m_desktop(desktop) {
    connect(&settings, &Settings::changed, this, &SetupNeeds::update);
    connect(&settings, &Settings::modelsChanged, this, &SetupNeeds::update);
    connect(&settings, &Settings::inputsChanged, this, &SetupNeeds::update);
    connect(settings.modelStore(), &ModelStore::changed, this, &SetupNeeds::update);
    connect(&assistant, &Assistant::providersChanged, this, &SetupNeeds::update);
    connect(&router, &Router::changed, this, &SetupNeeds::update);
    connect(&desktop, &Desktop::changed, this, &SetupNeeds::update);
}

QStringList SetupNeeds::missing(const QVariantMap &config, const Ready &ready) {
    const bool controlsApps = config["computerUse"].toMap()["enabled"].toBool();
    const bool reminds = config["meetingsEnabled"].toBool() && config["meetingReminders"].toBool()
        && !config["privateMode"].toBool();
    QStringList needs;
    const auto need = [&](bool missing, const QString &name) {
        if (missing)
            needs.append(name);
    };
    need(!ready.hex, "hex");
    need(ready.hex && !ready.speechModel, "speechModel");
    need(!ready.microphone, "microphone");
    need(!ready.provider && !(config["localRouting"].toBool() && ready.localModel), "provider");
    need(controlsApps && !ready.stopKey, "stopKey");
    need(controlsApps && !ready.accessibility, "accessibility");
    need(reminds && !ready.calendar, "calendar");
    return needs;
}

void SetupNeeds::refresh() {
    m_settings.refreshSpeech();
    checkAccessibility();
    update();
}

void SetupNeeds::update() {
    if (const auto status = m_settings.modelStatus(); !status.isEmpty() && status != "loading") {
        const auto models = m_settings.models();
        const auto chosen = m_settings.speechModel();
        m_speechModel = chosen.isEmpty()
            ? !models.isEmpty() && !m_settings.defaultModel().isEmpty()
            : std::any_of(models.begin(), models.end(), [&](const QVariant &model) {
                  return model.toMap()["value"] == chosen;
              });
    }
    const auto providers = m_assistant.providers();
    Ready ready;
    ready.hex = m_settings.hexAvailable();
    ready.microphone = !m_settings.withoutMicrophone();
    ready.speechModel = m_speechModel;
    ready.provider = std::any_of(providers.begin(), providers.end(), [](const QVariant &provider) {
        return provider.toMap()["enabled"].toBool();
    });
    ready.localModel = m_router.status() == "ready" || m_router.status() == "loading";
    ready.stopKey = m_desktop.canInterrupt();
    ready.accessibility = m_accessibility;
    const auto values = m_settings.values();
    ready.calendar = Calendar::isValidPath(values["calendarPath"].toString());
    const auto needs = missing(values, ready);
    if (needs == m_missing)
        return;
    m_missing = needs;
    emit changed();
}

void SetupNeeds::checkAccessibility() {
    const auto call = QDBusMessage::createMethodCall("org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress");
    auto *reply = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(call, 3000), this);
    connect(reply, &QDBusPendingCallWatcher::finished, this, [this, reply] {
        const QDBusPendingReply<QString> address = *reply;
        m_accessibility = !address.isError() && !address.value().isEmpty();
        reply->deleteLater();
        update();
    });
}
