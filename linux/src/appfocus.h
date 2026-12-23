#pragma once

#include <QJsonObject>

class AppFocus {
public:
    static QJsonObject resolve(const QJsonObject &policy, const QJsonObject &args);
    static QJsonObject launch(const QJsonObject &policy, const QJsonObject &approved, const QJsonObject &args);
};
