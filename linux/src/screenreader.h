#pragma once

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QRect>
#include <QString>

// Works a window from its picture, for apps that keep their controls from accessibility tools.
namespace ScreenReader {
struct Line {
    QString text;
    QRect box;
};

QList<Line> recognize(const QImage &image, QString *error = nullptr, QList<Line> *symbols = nullptr);
bool asksForPassword(const QList<Line> &lines);
bool asksForPassword(const QImage &image, const QPoint &around);
bool shows(const QList<Line> &lines, const QString &text);
QString controlId(const QImage &image, const QRect &box);
QRect locate(const QImage &image, const QString &id);
bool owns(const QString &id);
// The window as the assistant sees it: a picture with numbered icons, and everything on it that can be clicked.
QJsonObject picture(const QJsonObject &window);
QJsonObject perform(const QJsonObject &window, const QString &tool, const QJsonObject &args);
}
