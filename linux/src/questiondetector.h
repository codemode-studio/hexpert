#pragma once

#include <QList>
#include <QSet>
#include <QString>
#include <optional>

class QuestionDetector {
public:
    bool accept(const QString &text, qint64 seconds, const QString &userName = {});
    void clear();

private:
    struct Line {
        QString text;
        qint64 seconds = 0;
    };

    struct Recent {
        QSet<QString> tokens;
        qint64 seconds = 0;
    };

    QString recentWindow() const;

    QList<Line> m_lines;
    QList<Recent> m_recent;
    std::optional<qint64> m_lastFired;
};
