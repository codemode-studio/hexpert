#pragma once

#include <QJsonObject>
#include <QObject>
#include <QStringList>

class Assistant;
class Desktop;
class Router;
class Settings;

// What the features the user turned on still need before they work.
class SetupNeeds : public QObject {
    Q_OBJECT
    Q_PROPERTY(QStringList missing READ missing NOTIFY changed)

public:
    struct Ready {
        bool hex = false;
        bool microphone = false;
        bool speechModel = false;
        bool provider = false;
        bool localModel = false;
        bool stopKey = false;
        bool accessibility = false;
        bool calendar = false;
    };

    SetupNeeds(Settings &settings, Assistant &assistant, Router &router, Desktop &desktop);
    QStringList missing() const { return m_missing; }
    static QStringList missing(const QVariantMap &config, const Ready &ready);
    Q_INVOKABLE void refresh();

signals:
    void changed();

private:
    void update();
    void checkAccessibility();

    Settings &m_settings;
    Assistant &m_assistant;
    Router &m_router;
    Desktop &m_desktop;
    QStringList m_missing;
    bool m_speechModel = true;
    bool m_accessibility = true;
};
