#pragma once

#include <QJsonObject>
#include <QList>
#include <QStringList>

// The replies on screen, oldest first. Each stays until the user closes it or their next request replaces it, unless
// it's kept. ReplyBoard.swift is the same list on the Mac.
class ReplyBoard {
public:
    static constexpr int limit = 8;
    QStringList ids() const;
    QStringList kept() const;
    // News nobody asked for leaves the last answer up, because the user may not have read it yet.
    void show(const QString &id, bool asked);
    // The user went on to something else.
    void moveOn();
    void close(const QString &id);
    void clear();
    // Applies a keep_replies call. Returns what is wrong with it, if anything.
    QString apply(const QJsonObject &arguments);

private:
    struct Entry {
        QString id;
        bool kept = false;
    };
    QList<Entry> m_entries;
    bool m_keepsAll = false;
};
