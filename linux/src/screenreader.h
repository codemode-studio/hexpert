#pragma once

#include <QImage>
#include <QJsonArray>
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
// What a watch compares: the text in the picture, one row per line.
QJsonObject content(const QJsonObject &window);
// The line that shows a text the assistant expects, or -1 with the reason.
int find(const QList<Line> &lines, const QString &wanted, QString *error);
bool visible(const QList<Line> &lines, const QString &text);
bool labelled(const QList<Line> &lines, const QRect &box);
// Several steps in one go. Before each it waits for the text it names, and it stops as soon as something isn't as expected.
QJsonObject steps(const QJsonObject &window, const QJsonArray &steps);
}
