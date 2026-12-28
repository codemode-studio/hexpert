#include "localworkflow.h"
#include "computeruse.h"
#include "router.h"
#include "windowdriver.h"

#include <QFileInfo>
#include <QUuid>
#include <cmath>

namespace {

bool textNamesDestination(const QString &haystack, const QString &needle) {
    auto normalize = [](const QString &raw) {
        QString s = raw.toLower();
        s.replace(QStringLiteral("…"), QStringLiteral("..."));
        return s;
    };
    const auto lower = normalize(haystack);
    const auto target = normalize(needle.trimmed());
    if (target.isEmpty() || lower.isEmpty())
        return false;
    qsizetype pos = 0;
    while ((pos = lower.indexOf(target, pos)) != -1) {
        const bool beforeOk = (pos == 0) || !lower.at(pos - 1).isLetterOrNumber();
        const qsizetype afterIdx = pos + target.size();
        const bool afterOk = (afterIdx >= lower.size()) || !lower.at(afterIdx).isLetterOrNumber();
        if (beforeOk && afterOk)
            return true;
        pos += 1;
    }
    return false;
}

int countTextOccurrences(const QString &haystack, const QString &needle) {
    const auto target = needle.trimmed();
    if (target.isEmpty() || haystack.isEmpty())
        return 0;
    int count = 0;
    qsizetype pos = 0;
    while ((pos = haystack.indexOf(target, pos)) != -1) {
        ++count;
        pos += target.size();
    }
    return count;
}

} // namespace

LocalWorkflow::LocalWorkflow(Router &router) : m_router(router) {}

LocalWorkflow::~LocalWorkflow() {
    end(true);
}

std::optional<int> LocalWorkflow::next() const {
    if (m_directive == Directive::Prepare)
        return m_index;
    return std::nullopt;
}

bool LocalWorkflow::isActiveDirective(Directive directive) {
    return directive == Directive::Prepare
        || directive == Directive::Approve
        || directive == Directive::Execute
        || directive == Directive::Submit;
}

bool LocalWorkflow::active() const {
    return m_started && (m_inFlight || isActiveDirective(m_directive));
}

LocalWorkflow::Directive LocalWorkflow::parseDirective(const QString &raw) {
    if (raw == QStringLiteral("prepare"))
        return Directive::Prepare;
    if (raw == QStringLiteral("approve"))
        return Directive::Approve;
    if (raw == QStringLiteral("execute"))
        return Directive::Execute;
    if (raw == QStringLiteral("submit"))
        return Directive::Submit;
    if (raw == QStringLiteral("complete"))
        return Directive::Complete;
    if (raw == QStringLiteral("handoff"))
        return Directive::Handoff;
    if (raw == QStringLiteral("partial"))
        return Directive::Partial;
    if (raw == QStringLiteral("stop"))
        return Directive::Stop;
    if (raw == QStringLiteral("blocked"))
        return Directive::Blocked;
    if (raw == QStringLiteral("stale"))
        return Directive::Stale;
    if (raw == QStringLiteral("verify"))
        return Directive::Verify;
    return Directive::None;
}

QJsonObject LocalWorkflow::windowObject(const QJsonObject &target) {
    const auto winId = target.value(QStringLiteral("window_id")).toString().trimmed();
    const qint64 pid = target.value(QStringLiteral("pid")).toInteger(0);
    if (winId.isEmpty() || pid < 1)
        return {};
    QString app = target.value(QStringLiteral("desktopId")).toString().trimmed();
    if (app.isEmpty())
        app = target.value(QStringLiteral("app_id")).toString().trimmed();
    if (app.isEmpty())
        app = target.value(QStringLiteral("class")).toString().trimmed();
    if (app.isEmpty())
        app = target.value(QStringLiteral("app")).toString().trimmed();
    if (app.isEmpty())
        return {};

    auto it = m_windowIds.constFind(winId);
    qint64 numericId = 0;
    if (it != m_windowIds.constEnd()) {
        numericId = it.value();
    } else {
        numericId = ++m_nextWindowId;
        m_windowIds.insert(winId, numericId);
    }

    const auto rawTitle = target.value(QStringLiteral("title")).toString();
    const auto lasting = WindowDriver::lastingTitle(rawTitle);
    return {
        {QStringLiteral("app"), app},
        {QStringLiteral("pid"), pid},
        {QStringLiteral("id"), numericId},
        {QStringLiteral("title"), lasting.isEmpty() ? rawTitle : lasting},
    };
}

QJsonObject LocalWorkflow::buildScope(const QJsonObject &windowTarget, const QJsonValue &target,
                                      bool empty, bool destination) {
    const auto winObj = windowObject(windowTarget);
    if (winObj.isEmpty())
        return {};
    return {
        {QStringLiteral("window"), winObj},
        {QStringLiteral("target"), target},
        {QStringLiteral("empty"), empty},
        {QStringLiteral("destination"), destination},
        {QStringLiteral("sensitive"), isSensitiveWindow(windowTarget)},
    };
}

void LocalWorkflow::start(const QJsonArray &steps, const QString &mode, bool handoff, Callback cb) {
    end(true);
    m_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_directive = Directive::None;
    m_index = 0;
    m_scope = QJsonValue::Null;
    m_started = true;
    m_windowIds.clear();
    m_nextWindowId = 0;

    sendEvent(QStringLiteral("start"), {
        {QStringLiteral("steps"), steps},
        {QStringLiteral("mode"), mode},
        {QStringLiteral("handoff"), handoff},
    }, std::move(cb));
}

void LocalWorkflow::observeOpen(const QString &appId, bool allowed, Callback cb) {
    m_scope = QJsonObject{{QStringLiteral("app"), appId}};
    sendEvent(QStringLiteral("observe"), {{QStringLiteral("allowed"), allowed}}, std::move(cb));
}

void LocalWorkflow::observe(const QJsonObject &windowTarget, const QJsonValue &target, bool empty,
                            bool destination, bool allowed, Callback cb) {
    const auto scopeObj = buildScope(windowTarget, target, empty, destination);
    if (scopeObj.isEmpty()) {
        end(false);
        if (cb)
            cb(Directive::Stale);
        return;
    }
    m_scope = scopeObj;
    sendEvent(QStringLiteral("observe"), {{QStringLiteral("allowed"), allowed}}, std::move(cb));
}

void LocalWorkflow::approved(const QJsonObject &windowTarget, const QJsonValue &target, bool empty,
                             bool destination, bool allowed, Callback cb) {
    const auto liveScope = buildScope(windowTarget, target, empty, destination);
    if (liveScope.isEmpty()) {
        end(false);
        if (cb)
            cb(Directive::Stale);
        return;
    }
    m_scope = liveScope;
    sendEvent(QStringLiteral("approved"), {{QStringLiteral("allowed"), allowed}}, std::move(cb));
}

void LocalWorkflow::readback(const QString &value, bool focused, bool allowed, Callback cb) {
    sendEvent(QStringLiteral("readback"), {
        {QStringLiteral("value"), value.isNull() ? QJsonValue::Null : QJsonValue(value)},
        {QStringLiteral("focused"), focused},
        {QStringLiteral("allowed"), allowed},
    }, std::move(cb));
}

void LocalWorkflow::confirm(const QJsonObject &windowTarget, bool receipt, bool allowed, Callback cb) {
    const auto winObj = windowObject(windowTarget);
    if (winObj.isEmpty()) {
        end(false);
        if (cb)
            cb(Directive::Verify);
        return;
    }
    sendEvent(receipt ? QStringLiteral("receipt") : QStringLiteral("confirmed"), {
        {QStringLiteral("window"), winObj},
        {QStringLiteral("allowed"), allowed},
    }, std::move(cb));
}

void LocalWorkflow::unavailable(Callback cb) {
    if (!m_started || m_directive != Directive::Prepare) {
        end(false);
        if (cb)
            cb(Directive::Partial);
        return;
    }
    sendEvent(QStringLiteral("unavailable"), {}, std::move(cb));
}

void LocalWorkflow::deny() {
    if (!m_started || m_directive != Directive::Approve)
        return;
    ++m_generation;
    m_inFlight = false;
    m_router.cancelWorkflow();
    const QJsonObject params{
        {QStringLiteral("workflowId"), m_id},
        {QStringLiteral("index"), m_index},
        {QStringLiteral("event"), QStringLiteral("denied")},
        {QStringLiteral("scope"), m_scope},
    };
    m_directive = Directive::Stop;
    m_started = false;
    m_router.workflow(params, {});
}

void LocalWorkflow::end(bool cancelled) {
    const bool notify = active();
    const bool uncertain = !cancelled && (m_directive == Directive::Execute || m_directive == Directive::Submit);
    const auto id = m_id;
    const int idx = m_index;

    ++m_generation;
    m_inFlight = false;
    m_started = false;
    m_directive = Directive::None;
    m_index = 0;
    m_scope = QJsonValue::Null;
    m_id.clear();
    m_windowIds.clear();
    m_nextWindowId = 0;
    m_router.cancelWorkflow();

    if (notify && !id.isEmpty()) {
        m_router.workflow({
            {QStringLiteral("workflowId"), id},
            {QStringLiteral("index"), idx},
            {QStringLiteral("event"), uncertain ? QStringLiteral("uncertain") : QStringLiteral("cancel")},
        }, {});
    }
}

void LocalWorkflow::sendEvent(const QString &name, QJsonObject fields, Callback cb) {
    if (!m_started || m_id.isEmpty()) {
        if (cb)
            cb(Directive::Stop);
        return;
    }
    fields.insert(QStringLiteral("workflowId"), m_id);
    fields.insert(QStringLiteral("index"), m_index);
    fields.insert(QStringLiteral("event"), name);
    fields.insert(QStringLiteral("scope"), m_scope);

    const quint64 gen = ++m_generation;
    m_inFlight = true;
    m_router.workflow(fields, [this, gen, cb = std::move(cb)](const QJsonObject &reply) {
        if (gen != m_generation)
            return;
        m_inFlight = false;
        const auto dir = parseDirective(reply.value(QStringLiteral("directive")).toString());
        const auto rawIdx = reply.value(QStringLiteral("index"));
        if (dir == Directive::None || !rawIdx.isDouble()) {
            m_directive = Directive::Stop;
            m_started = false;
            if (cb)
                cb(Directive::Stop);
            return;
        }
        const double num = rawIdx.toDouble();
        if (!std::isfinite(num) || std::floor(num) != num || num < 0.0 || num > 1000000.0) {
            m_directive = Directive::Stop;
            m_started = false;
            if (cb)
                cb(Directive::Stop);
            return;
        }
        m_directive = dir;
        m_index = static_cast<int>(num);
        if (!isActiveDirective(dir))
            m_started = false;
        if (cb)
            cb(dir);
    });
}

bool LocalWorkflow::isSensitiveWindow(const QJsonObject &target) {
    if (ComputerUse::systemSettings(target))
        return true;
    for (const auto *key : {"class", "initialClass", "desktopId", "app", "executable"}) {
        const auto raw = target.value(QLatin1String(key)).toString();
        if (raw.isEmpty())
            continue;
        if (WindowDriver::isTerminalName(raw) || WindowDriver::isTerminalName(QFileInfo(raw).fileName()))
            return true;
    }
    return false;
}

bool LocalWorkflow::policyAllowsApp(const QJsonObject &policy, const QString &appId) {
    if (!policy.value(QStringLiteral("enabled")).toBool()
        || !policy.value(QStringLiteral("allowInteraction")).toBool())
        return false;
    if (ComputerUse::autonomous(policy))
        return true;
    if (appId.isEmpty())
        return false;
    for (const QJsonValue entry : policy.value(QStringLiteral("allowedApps")).toArray()) {
        if (entry.toString() == appId)
            return true;
    }
    return false;
}

bool LocalWorkflow::policyAllowsWindow(const QJsonObject &policy, const QJsonObject &target) {
    if (target.isEmpty() || target.value(QStringLiteral("window_id")).toString().isEmpty())
        return false;
    return policyAllowsApp(policy, target.value(QStringLiteral("desktopId")).toString());
}

bool LocalWorkflow::showsDestination(const QString &destination, const QString &windowTitle,
                                     const QJsonObject &readReply, const QJsonObject &control) {
    const auto trimmed = destination.trimmed();
    if (trimmed.isEmpty())
        return true;

    if (textNamesDestination(windowTitle, trimmed))
        return true;
    if (textNamesDestination(readReply.value(QStringLiteral("window")).toObject().value(QStringLiteral("title")).toString(), trimmed))
        return true;

    for (const auto *field : {"name", "placeholder", "description"}) {
        if (textNamesDestination(control.value(QLatin1String(field)).toString(), trimmed))
            return true;
    }

    for (const QJsonValue item : readReply.value(QStringLiteral("controls")).toArray()) {
        const auto node = item.toObject();
        const auto role = node.value(QStringLiteral("role")).toString().trimmed().toLower();
        const bool titleBearing = role == QStringLiteral("window")
            || role == QStringLiteral("frame")
            || role == QStringLiteral("document web")
            || role == QStringLiteral("document frame")
            || role == QStringLiteral("heading")
            || (role == QStringLiteral("page tab") && node.value(QStringLiteral("selected")).toBool());
        if (!titleBearing)
            continue;
        if (textNamesDestination(node.value(QStringLiteral("name")).toString(), trimmed)
            || textNamesDestination(node.value(QStringLiteral("description")).toString(), trimmed)) {
            return true;
        }
    }
    return false;
}

bool LocalWorkflow::showsSubmission(const QString &text, const QString &controlId,
                                    const QString &expectedName, const QString &expectedRole,
                                    const QString &destination, const QString &windowTitle,
                                    const QJsonObject &beforeRead, const QJsonObject &afterRead) {
    if (text.trimmed().isEmpty() || controlId.isEmpty())
        return false;
    if (beforeRead.value(QStringLiteral("truncated")).toBool()
        || afterRead.value(QStringLiteral("truncated")).toBool()) {
        return false;
    }

    QVector<QJsonObject> matches;
    for (const QJsonValue item : afterRead.value(QStringLiteral("controls")).toArray()) {
        const auto control = item.toObject();
        if (control.value(QStringLiteral("id")).toString() == controlId)
            matches.append(control);
    }
    if (matches.size() != 1)
        return false;

    const auto cleared = matches.first();
    if (!cleared.value(QStringLiteral("editable")).toBool()
        || !cleared.value(QStringLiteral("empty")).toBool()
        || cleared.value(QStringLiteral("name")).toString() != expectedName
        || cleared.value(QStringLiteral("role")).toString() != expectedRole
        || cleared.value(QStringLiteral("value")).toString().trimmed() == text.trimmed()) {
        return false;
    }

    if (!showsDestination(destination, windowTitle, afterRead, cleared))
        return false;

    // Before Return, the editor held one copy of `text` inside `beforeRead.text`.
    // After Return clears the editor, at least as many copies must remain in `afterRead.text`.
    const int beforeCount = countTextOccurrences(beforeRead.value(QStringLiteral("text")).toString(), text);
    const int afterCount = countTextOccurrences(afterRead.value(QStringLiteral("text")).toString(), text);
    return beforeCount >= 1 && afterCount >= beforeCount;
}

QJsonObject LocalWorkflow::verificationRead(const QString &windowId, const QString &controlId, bool editorsOnly) {
    QJsonObject args{{"window_id", windowId}, {"max_controls", 300}};
    if (!controlId.isEmpty())
        args.insert("query", controlId);
    else if (editorsOnly)
        args.insert("query", "text|entry|paragraph");
    return args;
}

bool LocalWorkflow::hasExpectedOutput(const QJsonObject &readReply, const QString &expectedText,
                                      const QString &controlId, const QString &label,
                                      const std::function<bool(const QJsonObject &)> &echoes) {
    const auto wanted = expectedText.trimmed();
    if (wanted.isEmpty())
        return false;

    const auto normalized = [](QString text) {
        return text.replace(QStringLiteral("…"), "...").simplified().toCaseFolded();
    };
    const auto name = normalized(label);
    int repeats = 0;
    for (const QJsonValue item : readReply["controls"].toArray()) {
        const auto control = item.toObject();
        if (!control["visible"].toBool() || control["secure"].toBool()
            || (!controlId.isEmpty() && control["id"].toString() != controlId))
            continue;
        if (!name.isEmpty() && normalized(control["name"].toString()) != name
            && normalized(control["placeholder"].toString()) != name
            && normalized(control["description"].toString()) != name)
            continue;
        if (control["value"].toString().trimmed() != wanted)
            continue;
        if (!echoes || !echoes(control))
            return true;
        ++repeats;
    }
    if (!controlId.isEmpty() || !name.isEmpty())
        return false;
    const auto lines = readReply["text"].toString().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    // The window's text repeats what its fields hold.
    return std::count_if(lines.begin(), lines.end(), [&](const QString &line) { return line.trimmed() == wanted; }) > repeats;
}

QString LocalWorkflow::stoppedError() {
    return QStringLiteral("The window or permission changed. I stopped before sending more input.");
}

QString LocalWorkflow::unverifiedError() {
    return QStringLiteral("I couldn't confirm the result. Check the window before trying again.");
}

QString LocalWorkflow::readbackError() {
    return QStringLiteral("I couldn't verify the draft and its destination. I didn't press Return.");
}
