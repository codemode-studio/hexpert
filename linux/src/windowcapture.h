#pragma once

#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace WindowDriver { struct PinnedTarget; }

namespace WindowCapture {

bool image(const QJsonObject &window, WindowDriver::PinnedTarget &pinned, QImage &out, QString *error,
           bool *hidden = nullptr, int *firstButtonY = nullptr, QJsonArray *controls = nullptr,
           bool allowNameless = false);
QImage forProvider(const QImage &image);
QJsonObject encoded(const QImage &image);
QJsonObject perform(const QJsonObject &window, const QString &tool, const QJsonObject &arguments);

}
