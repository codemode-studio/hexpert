#pragma once

#include <QImage>
#include <QJsonObject>
#include <QString>

namespace WindowDriver { struct PinnedTarget; }

namespace WindowCapture {

bool image(const QJsonObject &window, WindowDriver::PinnedTarget &pinned, QImage &out, QString *error,
           bool *hidden = nullptr, int *firstButtonY = nullptr);
QJsonObject perform(const QJsonObject &window, const QString &tool, const QJsonObject &arguments);

}
