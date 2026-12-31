#pragma once

#include <QDateTime>
#include <QImage>
#include <QList>
#include <QPoint>
#include <QRect>
#include <QString>
#include <optional>

// Turns what someone said, pointed at and drew into notes for an agent. Times are milliseconds from the start and
// positions are on the whole desktop.
namespace Annotation {

struct Target {
    QString app;
    QString window;
    QString role;
    QString label;
    QRect frame;
    QString name() const;
    bool operator==(const Target &other) const;
    bool operator!=(const Target &other) const { return !(*this == other); }
};

// `window` numbers each time a window came to the front, so a look at another one never explains this one.
struct Point {
    qint64 ms = 0;
    QPoint at;
    int window = 0;
};

struct Look {
    qint64 ms = 0;
    int window = 0;
    QString app;
    QString title;
    QRect frame;
    QString picture;
    struct Element {
        QString role;
        QString label;
        QRect frame;
    };
    QList<Element> elements;
};

struct Line {
    qint64 startMs = 0;
    qint64 endMs = 0;
    QString text;
};

struct Recording {
    qint64 durationMs = 0;
    QList<Point> pointer;
    QList<Look> looks;
    QList<Point> clicks;
    QList<QList<Point>> strokes;
    QList<Line> lines;
};

struct Note {
    qint64 startMs = 0;
    qint64 endMs = 0;
    QString said;
    std::optional<Target> target;
    // What else was pointed at while this was said, as in "these two buttons".
    QList<Target> others;
    bool clicked = false;
    QList<QList<Point>> strokes;
    // The moment to show in the picture, and where the pointer was.
    qint64 frameMs = 0;
    Point pointer;
    QString picture;
    QString names() const;
};

const Look *lookAt(const QList<Look> &looks, const Point &point);
std::optional<Target> targetAt(const QList<Look> &looks, const Point &point);
QRect bounds(const QList<Point> &points);
QList<Line> sentences(const Line &line);
QList<Note> notes(const Recording &recording);
// The part of a window its picture shows. The rest may hold something the user didn't mean to share.
QRect view(const Note &note, const QRect &window);
QImage picture(const Note &note, const Look &look, const QList<Point> &path);
QString markdown(const QList<Note> &notes, const QDateTime &date, const QString &folder = {});

}
