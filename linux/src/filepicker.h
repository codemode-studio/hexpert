#pragma once

#include <QObject>
#include <QUrl>

class FilePicker : public QObject {
    Q_OBJECT

public:
    Q_INVOKABLE virtual void open(bool folder) = 0;
    Q_INVOKABLE virtual void cancel() = 0;

signals:
    void selected(const QList<QUrl> &urls);
    void failed();
};
