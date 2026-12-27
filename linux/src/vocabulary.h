#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QList>
#include <QString>
#include <QStringList>

class Vocabulary {
public:
    struct Alias {
        QString spoken;
        QString appId;
        QString appName;

        bool operator==(const Alias &other) const {
            return spoken == other.spoken && appId == other.appId && appName == other.appName;
        }
    };

    struct Entry {
        QString term;
        QStringList soundsLike;

        bool operator==(const Entry &other) const {
            return term == other.term && soundsLike == other.soundsLike;
        }
    };

    static bool learn(const QString &spoken, const QString &appId, const QString &appName);
    static QJsonArray attach(const QJsonArray &apps);
    static bool sync(const QJsonArray &apps, const QStringList &windowTitles = {}, const QJsonArray &own = {});
    static bool validWords(const QJsonValue &words);
    // The words the engine expects besides the user's own.
    static QStringList automaticTerms(const QJsonArray &own);

    static QList<Alias> loadAliases();
    static QList<Entry> loadHexVocabulary();
    static QString baseAppName(const QString &name);
    static bool shouldIncludeAppTerm(const QString &baseName);
    static QStringList extractWindowTerms(const QStringList &titles, int maxTerms = 24);
    static QList<Entry> merge(const QList<Alias> &learned,
                              const QList<Entry> &hexEntries,
                              const QJsonArray &apps,
                              const QStringList &windowTerms = {},
                              int maxEntries = 120,
                              const QList<Entry> &own = {});
    static QJsonArray attachAliases(const QList<Alias> &aliases, const QJsonArray &apps);

    static QString engineDirectory();
    static bool syncModelDirectory(const QString &modelDirectory);
    static QByteArray settingsStamp(const QString &directory);
};
