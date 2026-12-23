#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QPoint>
#include <QString>
#include <QVector>

class WindowGesture {
public:
    struct Geometry {
        int winX = 0;
        int winY = 0;
        int winW = 0;
        int winH = 0;
        int imageW = 0;
        int imageH = 0;
    };

    struct Plan {
        QString operation;
        int count = 1;
        QVector<QPoint> points;
    };

    static QString stamp(const QJsonObject &screenshot);
    static bool plan(const QString &tool, const QJsonObject &args, const Geometry &geometry,
                     Plan &out, QString *error = nullptr);
    static QByteArray formatCommand(qint64 pid, const QString &address, const QString &stableId,
                                    const Geometry &geometry, const Plan &plan,
                                    QString *error = nullptr);
    static QJsonObject perform(const QJsonObject &window, const QString &tool, const QJsonObject &args);
};
