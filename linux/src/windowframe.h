#pragma once

#include <QJsonObject>

class WindowFrame {
public:
    static QJsonObject perform(const QJsonObject &window, const QJsonObject &arguments);
};
