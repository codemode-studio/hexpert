#pragma once

#include <QObject>
#include <QString>
#include <QVariantMap>

class ReplyText : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    Q_INVOKABLE QVariantMap format(const QString &text) const;
};
