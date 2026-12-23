#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

class DesktopPlan {
public:
    struct StepSpec {
        QString action;
        QString appId;
        QString key;
        QStringList modifiers;
        QStringList keys;
        QString text;
        QString label;
    };

    static constexpr int kStepLimit = 11;

    static QJsonArray capabilities(const QJsonArray &apps);
    static std::optional<DesktopPlan> parse(const QJsonObject &decision);

    QString appId;
    QString destination;
    QVector<StepSpec> steps;
    QString summary;
};
