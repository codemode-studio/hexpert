#include "desktopplan.h"
#include "desktop.h"
#include "windowdriver.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

namespace {

const QHash<QString, QString> roles{
    {"org.gnome.TextEditor.desktop", "editor"},
    {"org.gnome.gedit.desktop", "editor"},
    {"org.gnome.Calculator.desktop", "calculator"},
    {"org.kde.kcalc.desktop", "calculator"},
    {"omacalc.desktop", "calculator"},
    {"org.gnome.Evince.desktop", "viewer"},
    {"org.gnome.Papers.desktop", "viewer"},
    {"chromium.desktop", "zoom"},
    {"firefox.desktop", "zoom"},
};

bool hasControlChars(const QString &value) {
    for (const QChar ch : value) {
        const ushort code = ch.unicode();
        if (code < 0x20 || code == 0x7f || (code >= 0x80 && code <= 0x9f))
            return true;
    }
    return false;
}

QString supportedRole(const QString &appId) {
    if (!roles.contains(appId) || Desktop::protectedWindow({{"class", appId}})
        || WindowDriver::isProtectedName(appId) || WindowDriver::isTerminalName(appId))
        return {};
    return roles.value(appId);
}

QStringList newWindowModifiers(const QString &editorAppId) {
    // GNOME Text Editor opens a new window with Ctrl+Shift+N (Ctrl+N opens a tab in the same window).
    if (editorAppId == QStringLiteral("org.gnome.TextEditor.desktop"))
        return {QStringLiteral("ctrl"), QStringLiteral("shift")};
    return {QStringLiteral("ctrl")};
}

QVector<DesktopPlan::StepSpec> newDocumentSteps(const QString &editorAppId, const QString &text) {
    DesktopPlan::StepSpec newWin;
    newWin.action = QStringLiteral("new_window");
    newWin.key = QStringLiteral("n");
    newWin.modifiers = newWindowModifiers(editorAppId);
    newWin.label = QStringLiteral("New document");

    DesktopPlan::StepSpec typeStep;
    typeStep.action = QStringLiteral("type");
    typeStep.text = text;

    DesktopPlan::StepSpec verifyStep;
    verifyStep.action = QStringLiteral("verify");
    verifyStep.text = text;

    return {std::move(newWin), std::move(typeStep), std::move(verifyStep)};
}

} // namespace

QJsonArray DesktopPlan::capabilities(const QJsonArray &apps) {
    QJsonArray out;
    QSet<QString> seen;
    for (const QJsonValue item : apps) {
        const auto id = item.toObject().value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || seen.contains(id))
            continue;
        const auto role = supportedRole(id);
        if (role.isEmpty())
            continue;
        seen.insert(id);
        out.append(QJsonObject{
            {QStringLiteral("id"), id},
            {QStringLiteral("role"), role},
        });
    }
    return out;
}

std::optional<DesktopPlan> DesktopPlan::parse(const QJsonObject &decision) {
    const auto appId = decision.value(QStringLiteral("appId")).toString().trimmed();
    const auto role = supportedRole(appId);
    if (role.isEmpty())
        return std::nullopt;

    const auto intent = decision.value(QStringLiteral("intent")).toString().trimmed();
    const auto argumentVal = decision.value(QStringLiteral("argument"));
    if (intent.isEmpty() || !argumentVal.isString())
        return std::nullopt;
    const auto argument = argumentVal.toString();

    const bool hasDest = decision.contains(QStringLiteral("destination"))
        && !decision.value(QStringLiteral("destination")).isNull();
    if (hasDest && intent != QStringLiteral("transfer"))
        return std::nullopt;

    DesktopPlan plan;
    plan.appId = appId;

    StepSpec openStep;
    openStep.action = QStringLiteral("open");
    openStep.appId = appId;
    plan.steps.append(openStep);

    QVector<StepSpec> body;
    if (intent == QStringLiteral("document")) {
        if (role != QStringLiteral("editor"))
            return std::nullopt;
        if (argument.isEmpty() || argument.toUtf8().size() > 900
            || argument.trimmed() != argument || hasControlChars(argument)) {
            return std::nullopt;
        }
        body = newDocumentSteps(appId, argument);
        plan.summary = QStringLiteral("Wrote the text in a new document.");
    } else if (intent == QStringLiteral("calculate") || intent == QStringLiteral("transfer")) {
        if (role != QStringLiteral("calculator"))
            return std::nullopt;
        const int maxLen = (intent == QStringLiteral("transfer")) ? 3 : 7;
        if (argument.toUtf8().size() > maxLen)
            return std::nullopt;
        static const QRegularExpression exprRe(QStringLiteral(R"(\A([0-9]+)([-+*/])([0-9]+)\z)"));
        const auto match = exprRe.match(argument);
        if (!match.hasMatch())
            return std::nullopt;
        bool okA = false;
        bool okB = false;
        const qint64 a = match.captured(1).toLongLong(&okA);
        const qint64 b = match.captured(3).toLongLong(&okB);
        if (!okA || !okB)
            return std::nullopt;
        const auto op = match.captured(2);
        qint64 result = 0;
        if (op == QStringLiteral("+"))
            result = a + b;
        else if (op == QStringLiteral("-"))
            result = a - b;
        else if (op == QStringLiteral("*"))
            result = a * b;
        else if (op == QStringLiteral("/") && b != 0 && (a % b) == 0)
            result = a / b;
        else
            return std::nullopt;

        const auto resultText = QString::number(result);
        QStringList keys{QStringLiteral("escape"), QStringLiteral("escape")};
        for (const QChar ch : argument)
            keys.append(QString(ch));
        keys.append(QStringLiteral("="));

        StepSpec keysStep;
        keysStep.action = QStringLiteral("keys");
        keysStep.keys = keys;
        body.append(std::move(keysStep));

        StepSpec verifyStep;
        verifyStep.action = QStringLiteral("verify");
        verifyStep.text = resultText;
        body.append(std::move(verifyStep));

        if (intent == QStringLiteral("transfer")) {
            const auto dest = decision.value(QStringLiteral("destination")).toString().trimmed();
            if (supportedRole(dest) != QStringLiteral("editor"))
                return std::nullopt;
            plan.destination = dest;
            StepSpec focusDest;
            focusDest.action = QStringLiteral("open");
            focusDest.appId = dest;
            body.append(std::move(focusDest));
            const auto docSteps = newDocumentSteps(dest, resultText);
            for (const auto &s : docSteps)
                body.append(s);
            plan.summary = QStringLiteral("Wrote %1 in a new document.").arg(resultText);
        } else {
            plan.summary = resultText;
        }
    } else if (intent == QStringLiteral("zoom_in") || intent == QStringLiteral("zoom_out")
               || intent == QStringLiteral("rotate_left") || intent == QStringLiteral("rotate_right")) {
        const bool isZoom = (intent == QStringLiteral("zoom_in") || intent == QStringLiteral("zoom_out"));
        if (role != QStringLiteral("viewer") && !(role == QStringLiteral("zoom") && isZoom))
            return std::nullopt;
        bool okCount = false;
        const int count = argument.toInt(&okCount);
        if (!okCount || count < 1 || count > 4)
            return std::nullopt;

        QString key;
        QString displayKey;
        if (intent == QStringLiteral("zoom_in")) {
            key = QStringLiteral("=");
            displayKey = QStringLiteral("Ctrl+=");
        } else if (intent == QStringLiteral("zoom_out")) {
            key = QStringLiteral("-");
            displayKey = QStringLiteral("Ctrl+-");
        } else if (intent == QStringLiteral("rotate_left")) {
            key = QStringLiteral("left");
            displayKey = QStringLiteral("Ctrl+Left");
        } else {
            key = QStringLiteral("right");
            displayKey = QStringLiteral("Ctrl+Right");
        }
        for (int i = 0; i < count; ++i) {
            StepSpec keyStep;
            keyStep.action = QStringLiteral("key");
            keyStep.key = key;
            keyStep.modifiers = {QStringLiteral("ctrl")};
            keyStep.label = QStringLiteral("Press ") + displayKey;
            body.append(std::move(keyStep));
        }
        plan.summary = (count == 1)
            ? QStringLiteral("Pressed %1.").arg(displayKey)
            : QStringLiteral("Pressed %1 %2 times.").arg(displayKey).arg(count);
    } else {
        return std::nullopt;
    }

    if (body.isEmpty() || body.size() > kStepLimit)
        return std::nullopt;
    for (auto &s : body)
        plan.steps.append(std::move(s));
    return plan;
}
