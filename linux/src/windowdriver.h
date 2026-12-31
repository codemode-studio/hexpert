#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

typedef struct _AtspiAccessible AtspiAccessible;

namespace WindowDriver {

constexpr qsizetype longestText = 20000;

struct ProcessIdentity {
    qint64 pid = 0;
    qint64 startTime = 0;
    QString executable;
    QString comm;
    bool valid = false;
};

struct PinnedTarget {
    QString address;
    QString stableId;
    qint64 pid = 0;
    QString windowClass;
    QString initialClass;
    QString title;
    QString initialTitle;
    QString executable;
    qint64 startTime = 0;
    int winX = 0;
    int winY = 0;
    int winW = 0;
    int winH = 0;
    int samePidClientCount = 0;
    int samePidSameTitleCount = 0;
    int sameClassSameTitleCount = 0;

    QJsonObject summary() const;
};

struct PinOptions {
    bool requireProcessIdentity = false;
    bool requireWaylandDisplay = false;
    // Accepts a window whose app doesn't say what it is called. Its program is still checked.
    bool allowNameless = false;
};

bool isProtectedName(const QString &raw);
bool isProtectedTitle(const QString &raw);
bool isTerminalName(const QString &raw);
QString lastingTitle(const QString &title);
bool sameWindowTitle(const QString &a, const QString &b);
bool sameWindow(const QJsonObject &a, const QJsonObject &b, bool requireSameTitle = true);
bool isSafeWindowMetadata(const QJsonObject &window, QString *error = nullptr, bool allowNameless = false);
ProcessIdentity verifyProcess(qint64 pid, QString *error = nullptr);
QJsonObject activeWindow(QString *error = nullptr);
QString extractStableId(const QJsonObject &window);
QString windowId(const QJsonObject &window, qint64 startTime);
bool pinTarget(const QJsonObject &window, PinnedTarget &out, QString *error = nullptr,
               const PinOptions &options = {});
bool recheckTarget(const PinnedTarget &pinned, QString *error = nullptr);
bool focusedField(AtspiAccessible *field, const QString &toolkit = QStringLiteral("Chromium"));
bool secretWebField(AtspiAccessible *field);
bool pressKey(const QString &address, qint64 pid, const QString &mods, const QString &key, int count = 1);
bool verifyCaptureAccessibility(const PinnedTarget &pinned, QString *error = nullptr, int *firstButtonY = nullptr,
                                bool *hidden = nullptr, QJsonArray *controls = nullptr);

// Reads a window that may be in the background. Sends no input and never focuses it.
QJsonObject content(const QJsonObject &window);
// The reply has "hidden" when the app keeps its controls to itself. A blind key press skips looking for a password field.
QJsonObject perform(const QJsonObject &window, const QString &tool, const QJsonObject &arguments, bool blind = false);

}
