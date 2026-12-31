#include "localtask.h"
#include "actions.h"
#include "apps.h"
#include "computeruse.h"
#include "desktop.h"
#include "desktopplan.h"
#include "integrations.h"
#include "router.h"
#include "windowdriver.h"

#include <QRegularExpression>
#include <QSet>
#include <cmath>

namespace {

constexpr int kMaxPlanSteps = 12;
constexpr int kMaxTargetLen = 256;
constexpr int kMaxTypeChars = 1000;
constexpr int kMaxTypeUtf8Bytes = 4000;
constexpr int kMaxReadControls = 300;
constexpr int kDefaultScrollAmount = 3;
constexpr int kFocusPollAttempts = 4;
constexpr int kFocusPollMs = 100;
constexpr int kLaunchPollAttempts = 12;
constexpr int kLaunchPollMs = 250;

bool hasDisallowedControlChars(const QString &value, bool allowMultiline) {
    for (const QChar ch : value) {
        const ushort code = ch.unicode();
        if (code == 0 || code == 0x7f || (code >= 0x80 && code <= 0x9f))
            return true;
        if (code < 0x20 && !(allowMultiline && (code == '\n' || code == '\t')))
            return true;
    }
    return false;
}

bool isValidDesktopId(const QString &id) {
    static const QRegularExpression re(QStringLiteral(R"(\A[A-Za-z0-9_][A-Za-z0-9_.+@-]*\.desktop\z)"));
    return id.size() <= 255 && re.match(id).hasMatch();
}

bool isValidDirection(const QString &dir) {
    return dir == QStringLiteral("up") || dir == QStringLiteral("down")
        || dir == QStringLiteral("left") || dir == QStringLiteral("right");
}

bool isValidTargetString(const QString &target) {
    return !target.isEmpty() && target.size() <= kMaxTargetLen && !hasDisallowedControlChars(target, false);
}

bool isValidTypeText(const QString &text, bool submit) {
    if (text.isEmpty() || text.size() > kMaxTypeChars || text.toUtf8().size() > kMaxTypeUtf8Bytes)
        return false;
    return !hasDisallowedControlChars(text, !submit);
}

QString normalizeKeyName(const QString &raw) {
    const auto key = raw.trimmed().toLower();
    static const QSet<QString> named{
        QStringLiteral("return"), QStringLiteral("enter"), QStringLiteral("escape"), QStringLiteral("esc"),
        QStringLiteral("tab"), QStringLiteral("space"), QStringLiteral("backspace"), QStringLiteral("delete"),
        QStringLiteral("del"), QStringLiteral("up"), QStringLiteral("down"), QStringLiteral("left"),
        QStringLiteral("right"), QStringLiteral("home"), QStringLiteral("end"), QStringLiteral("page_up"),
        QStringLiteral("pageup"), QStringLiteral("page_down"), QStringLiteral("pagedown"),
    };
    if (named.contains(key))
        return key;
    static const QRegularExpression singleAlphaNum(QStringLiteral(R"(\A[a-z0-9]\z)"));
    if (singleAlphaNum.match(key).hasMatch())
        return key;
    static const QRegularExpression fnKey(QStringLiteral(R"(\Af([1-9]|1[0-2])\z)"));
    if (fnKey.match(key).hasMatch())
        return key;
    return {};
}

bool normalizeHotkeyModifiers(const QString &key, const QString &label, const QJsonArray &rawMods,
                              QStringList &outMods, bool &isNewWindow, QString &error) {
    isNewWindow = false;
    QStringList raw;
    raw.reserve(rawMods.size());
    for (const QJsonValue v : rawMods) {
        if (!v.isString()) {
            error = QStringLiteral("Invalid keyboard shortcut modifiers.");
            return false;
        }
        raw.append(v.toString().trimmed().toLower());
    }

    // Translate macOS-style Cmd shortcuts emitted by Rust rules for standard app actions to Ctrl on Linux.
    static const QSet<QString> standardKeys{QStringLiteral("n"), QStringLiteral("t"), QStringLiteral("w"), QStringLiteral("f")};
    static const QSet<QString> standardLabels{
        QStringLiteral("New document"), QStringLiteral("New tab"), QStringLiteral("Close tab"), QStringLiteral("Find"),
    };
    if (raw.size() == 1 && raw.first() == QStringLiteral("cmd")
        && standardKeys.contains(key) && standardLabels.contains(label)) {
        outMods = {QStringLiteral("ctrl")};
        isNewWindow = (key == QStringLiteral("n") && label == QStringLiteral("New document"));
        return true;
    }

    bool hasCtrl = false;
    bool hasAlt = false;
    bool hasShift = false;
    for (const auto &mod : raw) {
        if (mod == QStringLiteral("ctrl") || mod == QStringLiteral("control")) {
            if (!hasCtrl) {
                outMods.append(QStringLiteral("ctrl"));
                hasCtrl = true;
            }
        } else if (mod == QStringLiteral("shift")) {
            if (!hasShift) {
                outMods.append(QStringLiteral("shift"));
                hasShift = true;
            }
        } else if (mod == QStringLiteral("alt") || mod == QStringLiteral("option")) {
            if (!hasAlt) {
                outMods.append(QStringLiteral("alt"));
                hasAlt = true;
            }
        } else {
            error = QStringLiteral("That keyboard shortcut modifier isn't supported on Linux.");
            return false;
        }
    }

    if ((hasAlt && key == QStringLiteral("f4"))
        || (hasCtrl && hasAlt && (key == QStringLiteral("delete") || key == QStringLiteral("del") || key == QStringLiteral("backspace")))) {
        error = QStringLiteral("That keyboard shortcut is blocked.");
        return false;
    }
    return true;
}

QString replyError(const QJsonObject &reply, const QString &fallback) {
    const auto err = reply.value(QStringLiteral("error")).toString().trimmed();
    return err.isEmpty() ? fallback : err;
}

QString pickerRole(const QString &atspiRole) {
    const auto role = atspiRole.trimmed().toLower();
    if (role == QStringLiteral("push button") || role == QStringLiteral("toggle button")
        || role == QStringLiteral("push button menu"))
        return QStringLiteral("AXButton");
    if (role == QStringLiteral("link"))
        return QStringLiteral("AXLink");
    if (role == QStringLiteral("menu item") || role == QStringLiteral("check menu item")
        || role == QStringLiteral("radio menu item") || role == QStringLiteral("menu"))
        return QStringLiteral("AXMenuItem");
    if (role == QStringLiteral("page tab"))
        return QStringLiteral("AXTab");
    if (role == QStringLiteral("radio button"))
        return QStringLiteral("AXRadioButton");
    if (role == QStringLiteral("list item"))
        return QStringLiteral("AXRow");
    if (role == QStringLiteral("tree item"))
        return QStringLiteral("AXOutlineRow");
    if (role == QStringLiteral("table cell"))
        return QStringLiteral("AXCell");
    if (role == QStringLiteral("check box"))
        return QStringLiteral("AXCheckBox");
    if (role == QStringLiteral("combo box"))
        return QStringLiteral("AXPopUpButton");
    if (role == QStringLiteral("window") || role == QStringLiteral("frame") || role == QStringLiteral("dialog"))
        return QStringLiteral("AXWindow");
    if (role == QStringLiteral("menu bar"))
        return QStringLiteral("AXMenuBar");
    return atspiRole;
}

bool hasSemanticClickAction(const QJsonArray &actions) {
    static const QSet<QString> supported{
        QStringLiteral("click"), QStringLiteral("press"), QStringLiteral("activate"),
        QStringLiteral("toggle"), QStringLiteral("trigger"), QStringLiteral("jump"),
        QStringLiteral("open"), QStringLiteral("select"), QStringLiteral("push"),
        QStringLiteral("invoke"), QStringLiteral("check"), QStringLiteral("link.open"),
    };
    for (const QJsonValue item : actions) {
        if (supported.contains(item.toString().trimmed().toLower()))
            return true;
    }
    return false;
}

bool isClickableControl(const QJsonObject &control) {
    if (!control[QStringLiteral("visible")].toBool() || !control[QStringLiteral("enabled")].toBool())
        return false;
    if (control[QStringLiteral("id")].toString().isEmpty())
        return false;
    const auto role = control[QStringLiteral("role")].toString().trimmed().toLower();
    if (role == QStringLiteral("window") || role == QStringLiteral("frame") || role == QStringLiteral("dialog")
        || role == QStringLiteral("menu bar") || role == QStringLiteral("scroll bar")
        || role == QStringLiteral("scroll pane"))
        return false;
    return hasSemanticClickAction(control[QStringLiteral("actions")].toArray())
        || control.contains(QStringLiteral("selected"))
        || control[QStringLiteral("editable")].toBool();
}

bool isEditableControl(const QJsonObject &control) {
    return control[QStringLiteral("editable")].toBool()
        && control[QStringLiteral("visible")].toBool()
        && control[QStringLiteral("enabled")].toBool()
        && !control[QStringLiteral("id")].toString().isEmpty();
}

QString controlDisplayLabel(const QJsonObject &control, bool includePlaceholder) {
    const auto name = control[QStringLiteral("name")].toString().simplified();
    if (!name.isEmpty())
        return name;
    if (includePlaceholder) {
        const auto placeholder = control[QStringLiteral("placeholder")].toString().simplified();
        if (!placeholder.isEmpty())
            return placeholder;
    }
    return control[QStringLiteral("description")].toString().simplified();
}

QJsonObject workflowControlTarget(const QJsonObject &control) {
    return {
        {QStringLiteral("id"), control.value(QStringLiteral("id")).toString()},
        {QStringLiteral("role"), control.value(QStringLiteral("role")).toString()},
        {QStringLiteral("label"), controlDisplayLabel(control, true)},
    };
}

QString buildReadFilterQuery(const QString &query) {
    static const QRegularExpression splitter(QStringLiteral(R"([^\p{L}\p{N}_-]+)"));
    QStringList terms;
    for (const auto &token : query.toLower().split(splitter, Qt::SkipEmptyParts)) {
        if (token.size() >= 2 && !terms.contains(token))
            terms.append(token);
        if (terms.size() >= 8)
            break;
    }
    if (terms.isEmpty()) {
        const auto trimmed = query.simplified();
        if (!trimmed.isEmpty())
            terms.append(trimmed.left(64));
    }
    return terms.join(QLatin1Char('|')).left(200);
}

QString shortenForSummary(const QString &text) {
    const auto clean = text.simplified();
    return clean.size() > 80 ? clean.left(79) + QStringLiteral("…") : clean;
}

bool parseExactIndex(const QJsonValue &val, int count, int &indexOut) {
    if (!val.isDouble())
        return false;
    const double raw = val.toDouble();
    if (!std::isfinite(raw) || std::floor(raw) != raw)
        return false;
    const int idx = static_cast<int>(raw);
    if (idx < 0 || idx >= count)
        return false;
    indexOut = idx;
    return true;
}

QString formatContactsFallback(const QString &query, const QJsonArray &contacts) {
    QStringList lines;
    for (const QJsonValue item : contacts) {
        const auto c = item.toObject();
        QStringList fields;
        if (const auto name = c[QStringLiteral("name")].toString(); !name.isEmpty())
            fields.append(name);
        if (const auto org = c[QStringLiteral("organization")].toString(); !org.isEmpty())
            fields.append(org);
        for (const QJsonValue phone : c[QStringLiteral("phones")].toArray())
            if (const auto p = phone.toString(); !p.isEmpty())
                fields.append(p);
        for (const QJsonValue email : c[QStringLiteral("emails")].toArray())
            if (const auto e = email.toString(); !e.isEmpty())
                fields.append(e);
        if (!fields.isEmpty())
            lines.append(fields.join(QStringLiteral(" · ")));
    }
    return lines.isEmpty() ? QStringLiteral("No contacts found for “%1”.").arg(query) : lines.join(QLatin1Char('\n'));
}

QString formatFilesFallback(const QString &query, const QJsonArray &files) {
    QStringList paths;
    for (const QJsonValue item : files) {
        if (const auto path = item.toObject()[QStringLiteral("path")].toString(); !path.isEmpty())
            paths.append(path);
    }
    return paths.isEmpty() ? QStringLiteral("No files found for “%1”.").arg(query) : paths.join(QLatin1Char('\n'));
}

QString formatShortcutsFallback(const QJsonArray &shortcuts) {
    QStringList names;
    for (const QJsonValue item : shortcuts) {
        if (const auto name = item.toString(); !name.isEmpty())
            names.append(name);
    }
    return names.isEmpty() ? QStringLiteral("No shortcuts found.") : names.join(QLatin1Char('\n'));
}

} // namespace

QJsonObject LocalTask::Step::workflowOperation() const {
    switch (kind) {
    case StepKind::OpenApp:
        return {{QStringLiteral("action"), QStringLiteral("open")},
                {QStringLiteral("app"), appId}};
    case StepKind::ClickControl:
        return {{QStringLiteral("action"), QStringLiteral("click")},
                {QStringLiteral("query"), target}};
    case StepKind::TypeText:
        return {{QStringLiteral("action"), QStringLiteral("type")},
                {QStringLiteral("query"), target.isEmpty() ? QJsonValue::Null : QJsonValue(target)},
                {QStringLiteral("text"), text},
                {QStringLiteral("submit"), submit}};
    case StepKind::Scroll:
        return {{QStringLiteral("action"), QStringLiteral("scroll")},
                {QStringLiteral("direction"), direction}};
    case StepKind::Hotkey:
        // Rust workflow.rs recognizes cmd+n as Step::NewWindow (requiring a new window id in the same process).
        if (newWindow) {
            return {{QStringLiteral("action"), QStringLiteral("key")},
                    {QStringLiteral("key"), QStringLiteral("n")},
                    {QStringLiteral("modifiers"), QJsonArray{QStringLiteral("cmd")}}};
        }
        return {{QStringLiteral("action"), QStringLiteral("key")},
                {QStringLiteral("key"), key},
                {QStringLiteral("modifiers"), QJsonArray::fromStringList(modifiers)}};
    case StepKind::Keys:
        return {{QStringLiteral("action"), QStringLiteral("keys")},
                {QStringLiteral("keys"), QJsonArray::fromStringList(keys)}};
    case StepKind::Verify:
        return {{QStringLiteral("action"), QStringLiteral("verify")},
                {QStringLiteral("text"), text}};
    }
    return {};
}

QJsonArray LocalTask::batchApps(const QJsonArray &apps) {
    return DesktopPlan::capabilities(apps);
}

LocalTask::LocalTask(Actions &actions, Router &router, QObject *parent)
    : QObject(parent), m_actions(actions), m_router(router), m_workflow(router) {
    m_pollTimer.setSingleShot(true);
}

LocalTask::~LocalTask() {
    cancel();
}

void LocalTask::clearState() {
    m_steps.clear();
    m_stepIndex = 0;
    m_request.clear();
    m_cloudTask.clear();
    m_planSummary.clear();
    m_completed.clear();
    m_windowTarget = {};
    m_windowId.clear();
    m_windowApp.clear();
    m_windowAppId.clear();
    m_destination.clear();
    m_lastTypedControlId.clear();
}

void LocalTask::cancel() {
    if (!m_active)
        return;
    m_active = false;
    ++m_generation;
    m_pollTimer.stop();
    m_pollTimer.disconnect(this);
    m_workflow.end(true);
    clearState();
    m_router.cancelPick();
    m_actions.cancel();
}

void LocalTask::complete(QString answer, QString error, QString handoff) {
    if (!m_active)
        return;
    m_active = false;
    ++m_generation;
    m_pollTimer.stop();
    m_pollTimer.disconnect(this);
    m_workflow.end(false);
    clearState();
    m_router.cancelPick();
    m_actions.cancel();
    emit finished(answer, error, handoff);
}

// In Hands-Free the assistant may use the same apps, so it finishes what the quick steps couldn't.
void LocalTask::fail(const QString &error) {
    const bool goesOn = !m_steps.isEmpty() && m_actions.canDrive() && ComputerUse::autonomous(m_actions.policy());
    complete({}, error.isEmpty() ? QStringLiteral("Could not finish that action.") : error, goesOn ? remainingRequest() : QString{});
}

QString LocalTask::remainingRequest() const {
    return m_completed.isEmpty() ? m_request
        : m_request + QStringLiteral("\n\nAlready done: ") + m_completed.join(QStringLiteral(", ")) + QLatin1Char('.');
}

void LocalTask::failUnavailable(const QString &error) {
    if (!m_active)
        return;
    const quint64 gen = m_generation;
    m_workflow.unavailable([this, gen, error](LocalWorkflow::Directive) {
        if (!m_active || gen != m_generation)
            return;
        fail(error);
    });
}

// Without real controls the quick steps can't check their own work, so the assistant takes over and looks at the window.
bool LocalTask::leaveToAssistant(const QJsonObject &read) {
    if (read.value(QStringLiteral("source")) != QLatin1String("screen"))
        return false;
    complete(m_completed.join(QStringLiteral(". ")), {}, remainingRequest());
    return true;
}

void LocalTask::handleActionError(const QJsonObject &reply, const QString &fallback) {
    if (m_workflow.directive() == LocalWorkflow::Directive::Approve)
        m_workflow.deny();
    if (reply["declined"].toBool())
        return complete({}, replyError(reply, fallback), {});
    fail(replyError(reply, fallback));
}

void LocalTask::start(const QString &request, const QJsonObject &decision) {
    if (m_active)
        cancel();

    m_active = true;
    ++m_generation;
    clearState();

    const auto trimmedRequest = request.trimmed();
    m_request = trimmedRequest;
    m_actions.begin(trimmedRequest);

    if (trimmedRequest.isEmpty())
        return fail(QStringLiteral("Missing request text."));

    const auto action = decision.value(QStringLiteral("action")).toString();
    if (action == QStringLiteral("integration"))
        return startIntegration(decision);

    if (action == QStringLiteral("desktop_batch")) {
        const auto policy = m_actions.policy();
        if (!m_actions.canDrive() || !ComputerUse::autonomous(policy))
            return fail(QStringLiteral("Desktop batch actions require Autonomous Computer Use."));
        const auto source = decision.value(QStringLiteral("source")).toString();
        const double confidence = decision.value(QStringLiteral("confidence")).toDouble(-1.0);
        if (source != QStringLiteral("systemone") || !std::isfinite(confidence)
            || confidence < 0.8 || confidence > 1.0) {
            return fail(QStringLiteral("This desktop batch action cannot run automatically."));
        }
        const auto parsed = DesktopPlan::parse(decision);
        if (!parsed.has_value())
            return fail(QStringLiteral("This desktop batch action isn't supported on Linux."));

        QVector<Step> steps;
        steps.reserve(parsed->steps.size());
        for (const auto &spec : parsed->steps) {
            Step s;
            if (spec.action == QStringLiteral("open")) {
                s.kind = StepKind::OpenApp;
                s.appId = spec.appId;
                s.appName = spec.appId;
            } else if (spec.action == QStringLiteral("new_window")) {
                s.kind = StepKind::Hotkey;
                s.key = spec.key;
                s.modifiers = spec.modifiers;
                s.label = spec.label;
                s.newWindow = true;
            } else if (spec.action == QStringLiteral("key")) {
                s.kind = StepKind::Hotkey;
                s.key = spec.key;
                s.modifiers = spec.modifiers;
                s.label = spec.label;
            } else if (spec.action == QStringLiteral("keys")) {
                s.kind = StepKind::Keys;
                s.keys = spec.keys;
            } else if (spec.action == QStringLiteral("type")) {
                s.kind = StepKind::TypeText;
                s.text = spec.text;
                s.submit = false;
                s.requireEmpty = true;
            } else if (spec.action == QStringLiteral("verify")) {
                s.kind = StepKind::Verify;
                s.text = spec.text;
            } else {
                return fail(QStringLiteral("Unsupported step in desktop batch."));
            }
            steps.append(std::move(s));
        }
        return startDesktopPlan(std::move(steps), {}, parsed->summary);
    }

    if (action == QStringLiteral("click_control")) {
        const auto target = decision.value(QStringLiteral("target")).toString().trimmed();
        if (!isValidTargetString(target))
            return fail(QStringLiteral("Missing control target."));
        Step step;
        step.kind = StepKind::ClickControl;
        step.target = target;
        return startDesktopPlan({step}, {});
    }

    if (action == QStringLiteral("open_in_app")) {
        const auto appId = decision.value(QStringLiteral("appId")).toString().trimmed();
        const auto appName = decision.value(QStringLiteral("appName")).toString().trimmed();
        const auto target = decision.value(QStringLiteral("target")).toString().trimmed();
        if (!isValidDesktopId(appId) || !isValidTargetString(target))
            return fail(QStringLiteral("Missing target app or control."));
        Step open;
        open.kind = StepKind::OpenApp;
        open.appId = appId;
        open.appName = appName.isEmpty() ? appId : appName;
        Step click;
        click.kind = StepKind::ClickControl;
        click.target = target;
        return startDesktopPlan({open, click}, {});
    }

    if (action == QStringLiteral("scroll_window")) {
        const auto direction = decision.value(QStringLiteral("direction")).toString().trimmed().toLower();
        if (!isValidDirection(direction))
            return fail(QStringLiteral("Invalid scroll direction."));
        QVector<Step> steps;
        if (decision.contains(QStringLiteral("appId")) && !decision.value(QStringLiteral("appId")).isNull()) {
            const auto appId = decision.value(QStringLiteral("appId")).toString().trimmed();
            if (!isValidDesktopId(appId))
                return fail(QStringLiteral("Invalid target application."));
            Step open;
            open.kind = StepKind::OpenApp;
            open.appId = appId;
            open.appName = decision.value(QStringLiteral("appName")).toString().trimmed();
            if (open.appName.isEmpty())
                open.appName = appId;
            steps.append(open);
        }
        Step scroll;
        scroll.kind = StepKind::Scroll;
        scroll.direction = direction;
        steps.append(scroll);
        return startDesktopPlan(std::move(steps), {});
    }

    if (action == QStringLiteral("type_in_app")) {
        if (!decision.value(QStringLiteral("submit")).isBool())
            return fail(QStringLiteral("Missing submit flag for typing action."));
        const bool submit = decision.value(QStringLiteral("submit")).toBool();
        const auto text = decision.value(QStringLiteral("text")).toString();
        if (!isValidTypeText(text, submit))
            return fail(QStringLiteral("Text cannot be typed safely."));
        QString target;
        if (decision.contains(QStringLiteral("target")) && !decision.value(QStringLiteral("target")).isNull()) {
            target = decision.value(QStringLiteral("target")).toString().trimmed();
            if (!isValidTargetString(target))
                return fail(QStringLiteral("Invalid target field."));
        }
        QVector<Step> steps;
        if (decision.contains(QStringLiteral("appId")) && !decision.value(QStringLiteral("appId")).isNull()) {
            const auto appId = decision.value(QStringLiteral("appId")).toString().trimmed();
            if (!isValidDesktopId(appId))
                return fail(QStringLiteral("Invalid target application."));
            Step open;
            open.kind = StepKind::OpenApp;
            open.appId = appId;
            open.appName = decision.value(QStringLiteral("appName")).toString().trimmed();
            if (open.appName.isEmpty())
                open.appName = appId;
            steps.append(open);
        }
        // Match LocalWorkflow.swift: a named channel/thread/field target is clicked first, then typed into.
        if (!target.isEmpty()) {
            Step click;
            click.kind = StepKind::ClickControl;
            click.target = target;
            steps.append(click);
        }
        Step typeStep;
        typeStep.kind = StepKind::TypeText;
        typeStep.text = text;
        typeStep.submit = submit;
        steps.append(typeStep);
        return startDesktopPlan(std::move(steps), {});
    }

    if (action == QStringLiteral("plan")) {
        const auto rawStepsVal = decision.value(QStringLiteral("localTask"));
        if (!rawStepsVal.isArray())
            return fail(QStringLiteral("The local plan is missing steps."));
        const auto rawSteps = rawStepsVal.toArray();
        if (rawSteps.isEmpty() || rawSteps.size() > kMaxPlanSteps)
            return fail(QStringLiteral("The local plan has an unsupported number of steps."));

        QString cloudTask;
        if (decision.contains(QStringLiteral("cloudTask")) && !decision.value(QStringLiteral("cloudTask")).isNull()) {
            if (!decision.value(QStringLiteral("cloudTask")).isString())
                return fail(QStringLiteral("Invalid cloud handoff task."));
            cloudTask = decision.value(QStringLiteral("cloudTask")).toString().trimmed();
        }

        QVector<Step> steps;
        steps.reserve(rawSteps.size());
        for (const QJsonValue item : rawSteps) {
            if (!item.isObject())
                return fail(QStringLiteral("Invalid step in local plan."));
            const auto obj = item.toObject();
            const auto kind = obj.value(QStringLiteral("step")).toString();
            Step step;
            if (kind == QStringLiteral("open_app")) {
                const auto appId = obj.value(QStringLiteral("appId")).toString().trimmed();
                const auto appName = obj.value(QStringLiteral("appName")).toString().trimmed();
                if (!isValidDesktopId(appId))
                    return fail(QStringLiteral("Invalid application in local plan."));
                step.kind = StepKind::OpenApp;
                step.appId = appId;
                step.appName = appName.isEmpty() ? appId : appName;
            } else if (kind == QStringLiteral("click_control")) {
                const auto target = obj.value(QStringLiteral("target")).toString().trimmed();
                if (!isValidTargetString(target))
                    return fail(QStringLiteral("Invalid click target in local plan."));
                step.kind = StepKind::ClickControl;
                step.target = target;
            } else if (kind == QStringLiteral("type_text")) {
                if (!obj.value(QStringLiteral("submit")).isBool())
                    return fail(QStringLiteral("Invalid typing step in local plan."));
                const bool submit = obj.value(QStringLiteral("submit")).toBool();
                const auto text = obj.value(QStringLiteral("text")).toString();
                if (!isValidTypeText(text, submit))
                    return fail(QStringLiteral("Text in local plan cannot be typed safely."));
                QString target;
                if (obj.contains(QStringLiteral("target")) && !obj.value(QStringLiteral("target")).isNull()) {
                    target = obj.value(QStringLiteral("target")).toString().trimmed();
                    if (!isValidTargetString(target))
                        return fail(QStringLiteral("Invalid target field in local plan."));
                }
                step.kind = StepKind::TypeText;
                step.target = target;
                step.text = text;
                step.submit = submit;
            } else if (kind == QStringLiteral("scroll")) {
                const auto direction = obj.value(QStringLiteral("direction")).toString().trimmed().toLower();
                if (!isValidDirection(direction))
                    return fail(QStringLiteral("Invalid scroll direction in local plan."));
                step.kind = StepKind::Scroll;
                step.direction = direction;
            } else if (kind == QStringLiteral("hotkey")) {
                const auto key = normalizeKeyName(obj.value(QStringLiteral("key")).toString());
                if (key.isEmpty() || !obj.value(QStringLiteral("modifiers")).isArray())
                    return fail(QStringLiteral("Unsupported keyboard shortcut in local plan."));
                const auto label = obj.value(QStringLiteral("label")).toString().trimmed();
                QStringList mods;
                bool isNewWin = false;
                QString modErr;
                if (!normalizeHotkeyModifiers(key, label, obj.value(QStringLiteral("modifiers")).toArray(),
                                              mods, isNewWin, modErr)) {
                    return fail(modErr);
                }
                step.kind = StepKind::Hotkey;
                step.key = key;
                step.modifiers = mods;
                step.label = label;
                step.newWindow = isNewWin;
            } else {
                return fail(QStringLiteral("Unsupported step in local plan."));
            }
            steps.append(std::move(step));
        }

        return startDesktopPlan(std::move(steps), cloudTask);
    }

    fail(QStringLiteral("This local action isn't supported on Linux."));
}

void LocalTask::startIntegration(const QJsonObject &decision) {
    const auto tool = decision.value(QStringLiteral("tool")).toString().trimmed();
    const auto target = decision.value(QStringLiteral("target")).toString().trimmed();
    const auto text = decision.value(QStringLiteral("text")).toString();

    static const QSet<QString> supported{
        QStringLiteral("find_files"), QStringLiteral("find_contact"), QStringLiteral("list_shortcuts"),
        QStringLiteral("run_shortcut"), QStringLiteral("draft_message"), QStringLiteral("send_message"),
    };
    if (!supported.contains(tool))
        return fail(QStringLiteral("This integration action isn't supported."));

    if (decision.contains(QStringLiteral("source"))) {
        const auto source = decision.value(QStringLiteral("source")).toString();
        const bool allowedSource = source == QStringLiteral("rules")
            || (source == QStringLiteral("systemone")
                && (tool == QStringLiteral("find_contact") || tool == QStringLiteral("find_files")));
        if (!allowedSource)
            return fail(QStringLiteral("This integration action cannot run automatically."));
    }

    if (tool != QStringLiteral("list_shortcuts") && (!isValidTargetString(target) || target.startsWith(QLatin1Char('-'))))
        return fail(QStringLiteral("Missing target for integration action."));

    const quint64 gen = m_generation;
    const auto tools = m_actions.tools();

    if (tool == QStringLiteral("find_files")) {
        if (!tools.contains(QStringLiteral("find_files")))
            return fail(QStringLiteral("File search is unavailable. Enable it in Settings."));
        m_actions.run(QStringLiteral("find_files"),
            {{QStringLiteral("query"), target}, {QStringLiteral("names_only"), true}, {QStringLiteral("limit"), 5}},
            [this, gen, target](const QJsonObject &reply) {
                if (!m_active || gen != m_generation)
                    return;
                if (reply.contains(QStringLiteral("error")))
                    return fail(replyError(reply, QStringLiteral("Could not search files.")));
                const auto answer = reply.value(QStringLiteral("text")).toString();
                complete(answer.isEmpty() ? formatFilesFallback(target, reply.value(QStringLiteral("files")).toArray()) : answer, {}, {});
            });
        return;
    }

    if (tool == QStringLiteral("find_contact")) {
        if (!tools.contains(QStringLiteral("find_contact")))
            return fail(QStringLiteral("Contacts search is unavailable. Enable Contacts in Settings."));
        m_actions.run(QStringLiteral("find_contact"), {{QStringLiteral("name"), target}},
            [this, gen, target](const QJsonObject &reply) {
                if (!m_active || gen != m_generation)
                    return;
                if (reply.contains(QStringLiteral("error")))
                    return fail(replyError(reply, QStringLiteral("Could not search contacts.")));
                const auto answer = reply.value(QStringLiteral("text")).toString();
                complete(answer.isEmpty() ? formatContactsFallback(target, reply.value(QStringLiteral("contacts")).toArray()) : answer, {}, {});
            });
        return;
    }

    if (tool == QStringLiteral("list_shortcuts")) {
        if (!tools.contains(QStringLiteral("list_shortcuts")))
            return fail(QStringLiteral("Shortcuts are unavailable. Enable Shortcuts in Settings."));
        m_actions.run(QStringLiteral("list_shortcuts"), {},
            [this, gen](const QJsonObject &reply) {
                if (!m_active || gen != m_generation)
                    return;
                if (reply.contains(QStringLiteral("error")))
                    return fail(replyError(reply, QStringLiteral("Could not list shortcuts.")));
                const auto answer = reply.value(QStringLiteral("text")).toString();
                complete(answer.isEmpty() ? formatShortcutsFallback(reply.value(QStringLiteral("shortcuts")).toArray()) : answer, {}, {});
            });
        return;
    }

    if (tool == QStringLiteral("run_shortcut")) {
        if (!tools.contains(QStringLiteral("run_shortcut")))
            return fail(QStringLiteral("Shortcuts are unavailable. Enable Shortcuts in Settings."));
        m_actions.run(QStringLiteral("run_shortcut"), {{QStringLiteral("name"), target}},
            [this, gen, target](const QJsonObject &reply) {
                if (!m_active || gen != m_generation)
                    return;
                if (reply.contains(QStringLiteral("error")))
                    return fail(replyError(reply, QStringLiteral("Could not run shortcut.")));
                const auto answer = reply.value(QStringLiteral("text")).toString();
                complete(answer.isEmpty() ? QStringLiteral("Launched shortcut “%1”.").arg(target) : answer, {}, {});
            });
        return;
    }

    if (tool == QStringLiteral("draft_message") || tool == QStringLiteral("send_message")) {
        if (text.trimmed().isEmpty())
            return fail(QStringLiteral("Missing message text."));
        startMessageDraft(target, text, tool == QStringLiteral("send_message"));
        return;
    }

    fail(QStringLiteral("This integration action isn't supported."));
}

void LocalTask::startMessageDraft(const QString &target, const QString &text, bool requestedSend) {
    const auto tools = m_actions.tools();
    if (!tools.contains(QStringLiteral("draft_message")))
        return fail(QStringLiteral("Message drafting is unavailable. Enable Messages and configure a messaging app in Settings."));

    if (Integrations::isAddress(target))
        return runMessageDraft(target, text, requestedSend);

    if (!tools.contains(QStringLiteral("find_contact")))
        return fail(QStringLiteral("Contacts search is unavailable. Use a phone number or messaging address."));

    const quint64 gen = m_generation;
    m_actions.run(QStringLiteral("find_contact"), {{QStringLiteral("name"), target}},
        [this, gen, target, text, requestedSend](const QJsonObject &reply) {
            if (!m_active || gen != m_generation)
                return;
            if (reply.contains(QStringLiteral("error")))
                return fail(replyError(reply, QStringLiteral("Could not look up that contact.")));
            const auto resolved = Integrations::resolveRecipient(target, reply.value(QStringLiteral("contacts")).toArray());
            const auto address = resolved.value(QStringLiteral("address")).toString().trimmed();
            if (resolved.contains(QStringLiteral("error")) || address.isEmpty())
                return fail(replyError(resolved, QStringLiteral("Could not identify one recipient for “%1”.").arg(target)));
            runMessageDraft(address, text, requestedSend);
        });
}

void LocalTask::runMessageDraft(const QString &recipient, const QString &text, bool requestedSend) {
    const quint64 gen = m_generation;
    m_actions.run(QStringLiteral("draft_message"),
        {{QStringLiteral("to"), recipient}, {QStringLiteral("text"), text}},
        [this, gen, requestedSend](const QJsonObject &reply) {
            if (!m_active || gen != m_generation)
                return;
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return fail(replyError(reply, QStringLiteral("Could not open a message draft.")));
            const auto app = reply.value(QStringLiteral("app")).toString().trimmed();
            if (requestedSend) {
                const auto msg = app.isEmpty()
                    ? QStringLiteral("Prepared an unsent message draft (sending automatically isn't supported on Linux; review and send it in your messaging app).")
                    : QStringLiteral("Prepared an unsent message draft in %1 (sending automatically isn't supported on Linux; review and send it there).").arg(app);
                return complete(msg, {}, {});
            }
            const auto answer = reply.value(QStringLiteral("text")).toString().trimmed();
            complete(answer.isEmpty() ? QStringLiteral("Opened an unsent message draft.") : answer, {}, {});
        });
}

void LocalTask::startDesktopPlan(QVector<Step> steps, const QString &cloudTask, const QString &planSummary) {
    if (steps.isEmpty())
        return fail(QStringLiteral("No desktop steps to run."));

    const auto policy = m_actions.policy();
    const auto tools = m_actions.tools();
    if (!m_actions.canDrive() || !tools.contains(QStringLiteral("computer_windows")))
        return fail(QStringLiteral("Computer Use isn't allowed for this request."));

    QJsonArray workflowSteps;
    for (const auto &step : steps) {
        switch (step.kind) {
        case StepKind::OpenApp:
            if (!tools.contains(QStringLiteral("computer_focus")))
                return fail(QStringLiteral("Computer Use interaction isn't allowed for this request."));
            break;
        case StepKind::ClickControl:
            if (!tools.contains(QStringLiteral("computer_read")) || !tools.contains(QStringLiteral("computer_click")))
                return fail(QStringLiteral("Computer Use interaction isn't allowed for this request."));
            break;
        case StepKind::TypeText:
            if (!tools.contains(QStringLiteral("computer_read")) || !tools.contains(QStringLiteral("computer_type"))
                || (step.submit && !tools.contains(QStringLiteral("computer_key"))))
                return fail(QStringLiteral("Computer Use interaction isn't allowed for this request."));
            break;
        case StepKind::Scroll:
            if (!tools.contains(QStringLiteral("computer_read")) || !tools.contains(QStringLiteral("computer_scroll")))
                return fail(QStringLiteral("Computer Use interaction isn't allowed for this request."));
            break;
        case StepKind::Hotkey:
        case StepKind::Keys:
            if (!tools.contains(QStringLiteral("computer_key")))
                return fail(QStringLiteral("Computer Use interaction isn't allowed for this request."));
            break;
        case StepKind::Verify:
            if (!tools.contains(QStringLiteral("computer_read")))
                return fail(QStringLiteral("Computer Use interaction isn't allowed for this request."));
            break;
        }
        workflowSteps.append(step.workflowOperation());
    }

    m_steps = std::move(steps);
    m_stepIndex = 0;
    m_cloudTask = cloudTask;
    m_planSummary = planSummary;

    const auto mode = ComputerUse::autonomous(policy) ? QStringLiteral("autonomous") : QStringLiteral("supervised");
    const quint64 gen = m_generation;
    m_workflow.start(workflowSteps, mode, !cloudTask.isEmpty(), [this, gen](LocalWorkflow::Directive) {
        if (!m_active || gen != m_generation)
            return;
        if (m_workflow.next() != 0)
            return fail(LocalWorkflow::stoppedError());
        runNextStep();
    });
}

void LocalTask::runNextStep() {
    if (!m_active)
        return;
    if (m_workflow.finished() && m_stepIndex == m_steps.size())
        return finishPlan();
    if (m_workflow.next() != m_stepIndex || m_stepIndex < 0 || m_stepIndex >= m_steps.size())
        return fail(LocalWorkflow::stoppedError());

    const Step step = m_steps.at(m_stepIndex);
    switch (step.kind) {
    case StepKind::OpenApp:
        return stepOpenApp(step);
    case StepKind::ClickControl:
        return stepClickControl(step);
    case StepKind::TypeText:
        return stepTypeText(step);
    case StepKind::Scroll:
        return stepScroll(step);
    case StepKind::Hotkey:
        return stepHotkey(step);
    case StepKind::Keys:
        return stepKeys(step);
    case StepKind::Verify:
        return stepVerify(step);
    }
}

void LocalTask::finishPlan() {
    if (!m_workflow.finished() || m_stepIndex != m_steps.size())
        return fail(LocalWorkflow::stoppedError());
    if (!m_cloudTask.isEmpty() && !m_workflow.handoff())
        return fail(LocalWorkflow::stoppedError());

    QString summary;
    if (!m_planSummary.isEmpty()) {
        summary = m_planSummary;
    } else if (m_steps.size() == 1 && m_steps.first().kind != StepKind::OpenApp
               && m_completed.size() == 1 && !m_windowApp.isEmpty()) {
        summary = m_completed.first() + QStringLiteral(" in ") + m_windowApp + QLatin1Char('.');
    } else if (!m_completed.isEmpty()) {
        summary = m_completed.join(QStringLiteral(" → ")) + QLatin1Char('.');
    } else {
        summary = QStringLiteral("Done.");
    }
    complete(summary, {}, m_workflow.handoff() ? m_cloudTask : QString{});
}

bool LocalTask::ensureWindowReady(QString &error) {
    const auto policy = m_actions.policy();
    if (!m_actions.canDrive()) {
        error = QStringLiteral("Computer Use isn't allowed for this request.");
        return false;
    }
    const auto target = ComputerUse::target(policy, m_windowId);
    if (target.isEmpty() || !target.value(QStringLiteral("active")).toBool()
        || !LocalWorkflow::policyAllowsWindow(policy, target)) {
        error = m_windowId.isEmpty()
            ? QStringLiteral("No active allowed window is available.")
            : LocalWorkflow::stoppedError();
        return false;
    }
    if (!m_windowTarget.isEmpty() && !WindowDriver::sameWindow(m_windowTarget, target)) {
        error = LocalWorkflow::stoppedError();
        return false;
    }
    if (m_workflow.windowObject(target).isEmpty()) {
        error = QStringLiteral("Could not verify the active window identity.");
        return false;
    }
    m_windowTarget = target;
    m_windowId = target.value(QStringLiteral("window_id")).toString();
    m_windowApp = target.value(QStringLiteral("app")).toString();
    m_windowAppId = target.value(QStringLiteral("desktopId")).toString();
    return true;
}

std::function<void(std::function<void(bool)>)> LocalTask::makeApprovalContinuation(
    const QJsonObject &expectedTarget, const QJsonValue &scopeTarget, bool empty, bool destination) {
    const quint64 gen = m_generation;
    const auto windowId = expectedTarget.value(QStringLiteral("window_id")).toString();
    return [this, gen, windowId, expectedTarget, scopeTarget, empty, destination](std::function<void(bool)> done) mutable {
        if (!m_active || gen != m_generation) {
            done(false);
            return;
        }
        const auto policy = m_actions.policy();
        const auto liveTarget = ComputerUse::target(policy, windowId);
        const bool allowed = m_actions.canDrive()
            && !liveTarget.isEmpty()
            && liveTarget.value(QStringLiteral("active")).toBool()
            && LocalWorkflow::policyAllowsWindow(policy, liveTarget)
            && WindowDriver::sameWindow(expectedTarget, liveTarget);
        const auto observedTarget = liveTarget.isEmpty() ? expectedTarget : liveTarget;
        m_workflow.approved(observedTarget, scopeTarget, empty, destination, allowed,
                            [this, gen, done = std::move(done)](LocalWorkflow::Directive dir) mutable {
            if (!m_active || gen != m_generation) {
                done(false);
                return;
            }
            done(dir == LocalWorkflow::Directive::Execute);
        });
    };
}

void LocalTask::confirmStep(const QJsonObject &afterTarget, bool receipt, const QString &completedLabel,
                            bool clearDestination, const QString &newDestination,
                            const QString &typedControlId) {
    const auto policy = m_actions.policy();
    const bool allowed = m_actions.canDrive()
        && !afterTarget.isEmpty()
        && afterTarget.value(QStringLiteral("active")).toBool()
        && LocalWorkflow::policyAllowsWindow(policy, afterTarget);
    if (!allowed)
        return fail(LocalWorkflow::unverifiedError());

    const quint64 gen = m_generation;
    const int previous = m_stepIndex;
    m_workflow.confirm(afterTarget, receipt, allowed,
        [this, gen, previous, afterTarget, completedLabel, clearDestination, newDestination, typedControlId](LocalWorkflow::Directive) {
            if (!m_active || gen != m_generation)
                return;
            if (m_workflow.index() != previous + 1 || (!m_workflow.next().has_value() && !m_workflow.finished()))
                return fail(LocalWorkflow::unverifiedError());

            m_windowTarget = afterTarget;
            m_windowId = afterTarget.value(QStringLiteral("window_id")).toString();
            const auto appName = afterTarget.value(QStringLiteral("app")).toString();
            if (!appName.isEmpty())
                m_windowApp = appName;
            m_windowAppId = afterTarget.value(QStringLiteral("desktopId")).toString();
            m_lastTypedControlId = typedControlId;
            if (clearDestination) {
                m_destination.clear();
            } else if (!newDestination.isEmpty()) {
                m_destination = newDestination;
            }
            if (!completedLabel.isEmpty())
                m_completed.append(completedLabel);
            m_stepIndex = previous + 1;
            runNextStep();
        });
}

void LocalTask::focusWindowAndVerify(const QString &windowId, const QString &appId, const QString &appLabel,
                                     std::function<void(const QJsonObject &)> handle) {
    const quint64 gen = m_generation;
    m_actions.run(QStringLiteral("computer_focus"), {{QStringLiteral("window_id"), windowId}},
        [this, gen, windowId, appId, appLabel, handle = std::move(handle)](const QJsonObject &reply) mutable {
            if (!m_active || gen != m_generation)
                return;
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return handleActionError(reply, QStringLiteral("Could not focus %1.").arg(appLabel));
            waitForWindowActive(windowId, appId, appLabel, kFocusPollAttempts, kFocusPollMs, true, std::move(handle));
        });
}

void LocalTask::waitForWindowActive(const QString &expectedWindowId, const QString &expectedAppId,
                                    const QString &appLabel, int remainingAttempts, int intervalMs,
                                    bool checkImmediately, std::function<void(const QJsonObject &)> handle) {
    const quint64 gen = m_generation;
    auto check = [this, gen, expectedWindowId, expectedAppId, appLabel, remainingAttempts, intervalMs,
                  handle = std::move(handle)]() mutable {
        if (!m_active || gen != m_generation)
            return;
        const auto policy = m_actions.policy();
        if (!m_actions.canDrive())
            return fail(LocalWorkflow::stoppedError());

        QList<QJsonObject> matches;
        if (!expectedWindowId.isEmpty()) {
            const auto target = ComputerUse::target(policy, expectedWindowId);
            if (!target.isEmpty())
                matches.append(target);
        } else {
            for (const auto &win : Apps().targets(policy)) {
                if (win.value(QStringLiteral("desktopId")).toString() == expectedAppId
                    && !win.value(QStringLiteral("window_id")).toString().isEmpty()) {
                    matches.append(win);
                }
            }
        }

        if (!matches.isEmpty() && matches.first().value(QStringLiteral("active")).toBool()) {
            const auto verified = ComputerUse::target(policy, matches.first().value(QStringLiteral("window_id")).toString());
            if (!verified.isEmpty() && verified.value(QStringLiteral("active")).toBool()
                && verified.value(QStringLiteral("desktopId")).toString() == expectedAppId) {
                return handle(verified);
            }
        }
        if (remainingAttempts <= 0) {
            return fail(expectedWindowId.isEmpty()
                ? QStringLiteral("Opened %1, but its window did not become ready in time.").arg(appLabel)
                : QStringLiteral("Could not verify that %1 became active.").arg(appLabel));
        }
        waitForWindowActive(expectedWindowId, expectedAppId, appLabel, remainingAttempts - 1, intervalMs, false,
                            std::move(handle));
    };

    if (checkImmediately) {
        check();
        return;
    }
    m_pollTimer.stop();
    m_pollTimer.disconnect(this);
    connect(&m_pollTimer, &QTimer::timeout, this, std::move(check));
    m_pollTimer.start(intervalMs);
}

void LocalTask::waitForNewWindow(const QJsonObject &beforeTarget, const QSet<QString> &previousIds,
                                 const QVector<int> &delays, int attempt,
                                 std::function<void(const QJsonObject &)> handle) {
    const quint64 gen = m_generation;
    auto check = [this, gen, beforeTarget, previousIds, delays, attempt, handle = std::move(handle)]() mutable {
        if (!m_active || gen != m_generation)
            return;
        const auto policy = m_actions.policy();
        if (!m_actions.canDrive())
            return fail(LocalWorkflow::stoppedError());

        const qint64 pid = beforeTarget.value(QStringLiteral("pid")).toInteger(0);
        const auto appId = beforeTarget.value(QStringLiteral("desktopId")).toString();
        for (const auto &win : Apps().targets(policy)) {
            const auto id = win.value(QStringLiteral("window_id")).toString();
            if (id.isEmpty() || previousIds.contains(id) || !win.value(QStringLiteral("active")).toBool())
                continue;
            if (win.value(QStringLiteral("pid")).toInteger(0) != pid)
                continue;
            if (!appId.isEmpty() && win.value(QStringLiteral("desktopId")).toString() != appId)
                continue;
            const auto verified = ComputerUse::target(policy, id);
            if (!verified.isEmpty() && verified.value(QStringLiteral("active")).toBool())
                return handle(verified);
        }

        if (attempt >= delays.size())
            return fail(LocalWorkflow::unverifiedError());

        const int delay = delays.at(attempt);
        m_pollTimer.stop();
        m_pollTimer.disconnect(this);
        connect(&m_pollTimer, &QTimer::timeout, this,
                [this, gen, beforeTarget, previousIds, delays, attempt, handle = std::move(handle)]() mutable {
            if (!m_active || gen != m_generation)
                return;
            waitForNewWindow(beforeTarget, previousIds, delays, attempt + 1, std::move(handle));
        });
        m_pollTimer.start(delay);
    };
    check();
}

void LocalTask::stepOpenApp(const Step &step) {
    const quint64 gen = m_generation;
    const auto appLabel = step.appName.isEmpty() ? step.appId : step.appName;
    const auto policy = m_actions.policy();
    const bool allowed = m_actions.canDrive() && LocalWorkflow::policyAllowsApp(policy, step.appId);

    m_workflow.observeOpen(step.appId, allowed, [this, gen, step, appLabel, allowed](LocalWorkflow::Directive dir) {
        if (!m_active || gen != m_generation)
            return;
        if (!allowed)
            return fail(QStringLiteral("%1 isn't allowed for Computer Use.").arg(appLabel));
        if (dir != LocalWorkflow::Directive::Execute)
            return fail(LocalWorkflow::stoppedError());

        const auto livePolicy = m_actions.policy();
        if (!m_actions.canDrive() || !LocalWorkflow::policyAllowsApp(livePolicy, step.appId))
            return fail(QStringLiteral("%1 isn't allowed for Computer Use.").arg(appLabel));

        QList<QJsonObject> matches;
        for (const auto &win : Apps().targets(livePolicy)) {
            if (win.value(QStringLiteral("desktopId")).toString() == step.appId
                && !win.value(QStringLiteral("window_id")).toString().isEmpty()) {
                matches.append(win);
            }
        }
        // The one used last comes first.
        if (!matches.isEmpty()) {
            const auto win = matches.first();
            const auto winId = win.value(QStringLiteral("window_id")).toString();
            const auto winApp = win.value(QStringLiteral("app")).toString();
            const auto label = winApp.isEmpty() ? appLabel : winApp;
            if (win.value(QStringLiteral("active")).toBool()) {
                const auto verified = ComputerUse::target(livePolicy, winId);
                if (verified.isEmpty() || !verified.value(QStringLiteral("active")).toBool()
                    || verified.value(QStringLiteral("desktopId")).toString() != step.appId) {
                    return fail(LocalWorkflow::unverifiedError());
                }
                return confirmStep(verified, false, QStringLiteral("Opened ") + label, true);
            }
            return focusWindowAndVerify(winId, step.appId, label, [this, gen, label](const QJsonObject &verified) {
                if (!m_active || gen != m_generation)
                    return;
                confirmStep(verified, false, QStringLiteral("Opened ") + label, true);
            });
        }

        // Independent app recheck before launching a new instance.
        const Apps apps;
        QString verifiedName;
        for (const QJsonValue entry : apps.controllable()) {
            const auto obj = entry.toObject();
            if (obj.value(QStringLiteral("id")).toString() == step.appId) {
                verifiedName = obj.value(QStringLiteral("name")).toString();
                break;
            }
        }
        if (verifiedName.isEmpty()
            || Desktop::protectedWindow({{QStringLiteral("class"), step.appId}})
            || WindowDriver::isProtectedName(step.appId + QLatin1Char(' ') + verifiedName)
            || WindowDriver::isTerminalName(step.appId + QLatin1Char(' ') + verifiedName)) {
            return fail(QStringLiteral("%1 can't be opened automatically.").arg(appLabel));
        }
        if (!apps.window(step.appId).isEmpty())
            return fail(QStringLiteral("%1 is already open, but its window isn't controllable.").arg(verifiedName));
        if (!apps.launch(step.appId))
            return fail(QStringLiteral("Could not open %1.").arg(verifiedName));

        waitForWindowActive({}, step.appId, verifiedName, kLaunchPollAttempts, kLaunchPollMs, false,
                            [this, gen, verifiedName](const QJsonObject &verified) {
            if (!m_active || gen != m_generation)
                return;
            confirmStep(verified, false, QStringLiteral("Opened ") + verifiedName, true);
        });
    });
}

void LocalTask::readAndPickControl(const QString &query, bool editableOnly, bool filteredFallback,
                                   const QString &notFoundError,
                                   std::function<void(const QJsonObject &, const QString &, const QJsonObject &)> handle) {
    const quint64 gen = m_generation;
    QJsonObject readArgs{
        {QStringLiteral("window_id"), m_windowId},
        {QStringLiteral("max_controls"), kMaxReadControls},
    };
    if (filteredFallback) {
        const auto filter = buildReadFilterQuery(query);
        if (filter.isEmpty())
            return failUnavailable(notFoundError);
        readArgs.insert(QStringLiteral("query"), filter);
    }

    m_actions.run(QStringLiteral("computer_read"), readArgs,
        [this, gen, query, editableOnly, filteredFallback, notFoundError,
         handle = std::move(handle)](const QJsonObject &reply) mutable {
            if (!m_active || gen != m_generation)
                return;
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return fail(replyError(reply, QStringLiteral("Could not read the active window.")));
            if (reply.value(QStringLiteral("source")) == QLatin1String("screen")) {
                QJsonObject only;
                int matches = 0;
                for (const QJsonValue item : reply.value(QStringLiteral("controls")).toArray())
                    if (QString::compare(item[QStringLiteral("name")].toString().simplified(), query.simplified(), Qt::CaseInsensitive) == 0) {
                        only = item.toObject();
                        ++matches;
                    }
                if (matches == 1 && !editableOnly && m_steps.size() == 1)
                    return handle(only, {}, reply);
                leaveToAssistant(reply);
                return;
            }

            const auto snapshot = reply.value(QStringLiteral("snapshot")).toString();
            const bool truncated = reply.value(QStringLiteral("truncated")).toBool();
            QVector<QJsonObject> candidates;
            QJsonArray pickerControls;

            for (const QJsonValue item : reply.value(QStringLiteral("controls")).toArray()) {
                const auto control = item.toObject();
                const bool eligible = editableOnly ? isEditableControl(control) : isClickableControl(control);
                if (!eligible)
                    continue;
                const auto label = controlDisplayLabel(control, editableOnly);
                if (label.isEmpty())
                    continue;
                const int idx = candidates.size();
                candidates.append(control);
                pickerControls.append(QJsonObject{
                    {QStringLiteral("index"), idx},
                    {QStringLiteral("label"), label},
                    {QStringLiteral("role"), editableOnly ? QStringLiteral("AXTextField")
                                                          : pickerRole(control.value(QStringLiteral("role")).toString())},
                });
            }

            if (candidates.isEmpty()) {
                if (truncated && !filteredFallback)
                    return readAndPickControl(query, editableOnly, true, notFoundError, std::move(handle));
                return failUnavailable(notFoundError);
            }

            m_router.pickControl(query, pickerControls,
                [this, gen, candidates = std::move(candidates), snapshot, reply, truncated, filteredFallback,
                 query, editableOnly, notFoundError, handle = std::move(handle)](const QJsonObject &picked) mutable {
                    if (!m_active || gen != m_generation)
                        return;
                    int idx = -1;
                    if (!parseExactIndex(picked.value(QStringLiteral("elementIndex")), candidates.size(), idx)) {
                        if (truncated && !filteredFallback)
                            return readAndPickControl(query, editableOnly, true, notFoundError, std::move(handle));
                        return failUnavailable(notFoundError);
                    }
                    handle(candidates.at(idx), snapshot, reply);
                });
        });
}

void LocalTask::stepClickControl(const Step &step) {
    QString err;
    if (!ensureWindowReady(err))
        return fail(err);

    const quint64 gen = m_generation;
    const auto windowLabel = m_windowApp.isEmpty() ? QStringLiteral("the active window") : m_windowApp;
    const auto notFound = QStringLiteral("Couldn't find “%1” in %2.").arg(step.target, windowLabel);
    readAndPickControl(step.target, false, false, notFound,
        [this, gen, step](const QJsonObject &control, const QString &snapshot, const QJsonObject &) {
            if (!m_active || gen != m_generation)
                return;
            QString winErr;
            const bool stillReady = ensureWindowReady(winErr);
            const auto expectedTarget = m_windowTarget;
            const auto scopeTarget = workflowControlTarget(control);
            const auto label = controlDisplayLabel(control, false);
            const auto display = label.isEmpty() ? step.target : label;

            m_workflow.observe(expectedTarget, scopeTarget, false, false, stillReady,
                [this, gen, step, control, snapshot, expectedTarget, scopeTarget, display](LocalWorkflow::Directive dir) {
                    if (!m_active || gen != m_generation)
                        return;
                    if (dir != LocalWorkflow::Directive::Execute && dir != LocalWorkflow::Directive::Approve)
                        return fail(LocalWorkflow::stoppedError());

                    QJsonObject clickArgs{
                        {QStringLiteral("window_id"), m_windowId},
                        {QStringLiteral("id"), control.value(QStringLiteral("id")).toString()},
                        {QStringLiteral("expected_name"), control.value(QStringLiteral("name")).toString()},
                        {QStringLiteral("expected_role"), control.value(QStringLiteral("role")).toString()},
                    };
                    if (!snapshot.isEmpty())
                        clickArgs.insert(QStringLiteral("snapshot"), snapshot);

                    auto onReply = [this, gen, step, expectedTarget, display](const QJsonObject &reply) {
                        if (!m_active || gen != m_generation)
                            return;
                        if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                            return handleActionError(reply, QStringLiteral("Couldn't click “%1”.").arg(display));
                        const auto afterTarget = ComputerUse::target(m_actions.policy(), m_windowId);
                        if (!WindowDriver::sameWindow(expectedTarget, afterTarget, /*requireSameTitle=*/false))
                            return fail(LocalWorkflow::unverifiedError());
                        confirmStep(afterTarget, false, QStringLiteral("Clicked “%1”").arg(display),
                                    false, step.target);
                    };

                    if (dir == LocalWorkflow::Directive::Approve) {
                        m_actions.run(QStringLiteral("computer_click"), clickArgs, std::move(onReply),
                                      makeApprovalContinuation(expectedTarget, scopeTarget, false, false));
                    } else {
                        m_actions.run(QStringLiteral("computer_click"), clickArgs, std::move(onReply));
                    }
                });
        });
}

void LocalTask::stepTypeText(const Step &step) {
    QString err;
    if (!ensureWindowReady(err))
        return fail(err);

    const quint64 gen = m_generation;
    const auto windowLabel = m_windowApp.isEmpty() ? QStringLiteral("the active window") : m_windowApp;
    if (!step.target.isEmpty()) {
        const auto notFound = QStringLiteral("Couldn't identify the “%1” field in %2.").arg(step.target, windowLabel);
        readAndPickControl(step.target, true, false, notFound,
            [this, gen, step](const QJsonObject &control, const QString &snapshot, const QJsonObject &readReply) {
                if (!m_active || gen != m_generation)
                    return;
                typeIntoControl(control, snapshot, readReply, step);
            });
        return;
    }

    m_actions.run(QStringLiteral("computer_read"),
        {{QStringLiteral("window_id"), m_windowId}, {QStringLiteral("max_controls"), kMaxReadControls}},
        [this, gen, step, windowLabel](const QJsonObject &reply) {
            if (!m_active || gen != m_generation)
                return;
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return fail(replyError(reply, QStringLiteral("Could not read the active window.")));
            if (leaveToAssistant(reply))
                return;

            QVector<QJsonObject> editables;
            for (const QJsonValue item : reply.value(QStringLiteral("controls")).toArray()) {
                const auto control = item.toObject();
                if (isEditableControl(control))
                    editables.append(control);
            }
            if (editables.isEmpty())
                return failUnavailable(QStringLiteral("No editable text field was found in %1.").arg(windowLabel));
            if (editables.size() > 1) {
                const auto focused = reply[QStringLiteral("focused")].toObject();
                if (!step.submit && focused[QStringLiteral("editable")].toBool())
                    editables.removeIf([&](const auto &field) { return field[QStringLiteral("id")] != focused[QStringLiteral("id")]; });
                if (editables.size() != 1)
                    return failUnavailable(QStringLiteral("Multiple text fields are visible in %1. Name the field you want to type in.").arg(windowLabel));
            }
            if (reply.value(QStringLiteral("truncated")).toBool())
                return failUnavailable(QStringLiteral("Could not verify a unique text field in %1. Name the field you want to type in.").arg(windowLabel));

            typeIntoControl(editables.first(), reply.value(QStringLiteral("snapshot")).toString(), reply, step);
        });
}

void LocalTask::typeIntoControl(const QJsonObject &control, const QString &snapshot,
                                const QJsonObject &readReply, const Step &step) {
    QString winErr;
    const bool stillReady = ensureWindowReady(winErr);
    if (!stillReady)
        return fail(winErr);

    const bool isEmpty = control.value(QStringLiteral("empty")).toBool();
    if ((step.submit || step.requireEmpty) && !isEmpty)
        return failUnavailable(QStringLiteral("The text field isn't empty, so nothing was typed or submitted."));
    if (!control.value(QStringLiteral("multiline")).toBool()
        && (step.text.contains(QLatin1Char('\n')) || step.text.contains(QLatin1Char('\r'))
            || step.text.contains(QLatin1Char('\t')))) {
        return failUnavailable(QStringLiteral("Multi-line text can't be typed into a single-line field."));
    }

    const QString destination = !m_destination.isEmpty() ? m_destination : step.target;
    const bool destinationVerified = LocalWorkflow::showsDestination(
        destination, m_windowTarget.value(QStringLiteral("title")).toString(), readReply, control);
    if (step.submit && !destinationVerified) {
        return failUnavailable(QStringLiteral("Couldn't verify the destination “%1” before typing.").arg(destination));
    }

    const auto expectedTarget = m_windowTarget;
    const auto scopeTarget = workflowControlTarget(control);
    const bool sendDestination = step.submit && destinationVerified;
    const quint64 gen = m_generation;

    m_workflow.observe(expectedTarget, scopeTarget, isEmpty, sendDestination, true,
        [this, gen, step, control, snapshot, expectedTarget, scopeTarget, isEmpty, sendDestination, destination](LocalWorkflow::Directive dir) {
            if (!m_active || gen != m_generation)
                return;
            if (dir != LocalWorkflow::Directive::Execute && dir != LocalWorkflow::Directive::Approve)
                return fail(LocalWorkflow::stoppedError());

            const auto controlId = control.value(QStringLiteral("id")).toString();
            const auto expectedName = control.value(QStringLiteral("name")).toString();
            const auto expectedRole = control.value(QStringLiteral("role")).toString();
            QJsonObject typeArgs{
                {QStringLiteral("window_id"), m_windowId},
                {QStringLiteral("id"), controlId},
                {QStringLiteral("text"), step.text},
                {QStringLiteral("expected_name"), expectedName},
                {QStringLiteral("expected_role"), expectedRole},
            };
            if (!snapshot.isEmpty())
                typeArgs.insert(QStringLiteral("snapshot"), snapshot);
            if (control.contains(QStringLiteral("length")) && control.value(QStringLiteral("length")).isDouble())
                typeArgs.insert(QStringLiteral("expected_length"), control.value(QStringLiteral("length")).toInt());
            if (control.contains(QStringLiteral("caret")) && control.value(QStringLiteral("caret")).isDouble())
                typeArgs.insert(QStringLiteral("expected_caret"), control.value(QStringLiteral("caret")).toInt());

            auto onReply = [this, gen, step, expectedTarget, controlId, expectedName, expectedRole, destination](const QJsonObject &reply) {
                if (!m_active || gen != m_generation)
                    return;
                if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                    return handleActionError(reply, QStringLiteral("Could not type into the text field."));
                if (!step.submit) {
                    const auto afterTarget = ComputerUse::target(m_actions.policy(), m_windowId);
                    if (!WindowDriver::sameWindow(expectedTarget, afterTarget, /*requireSameTitle=*/false))
                        return fail(LocalWorkflow::unverifiedError());
                    return confirmStep(afterTarget, false,
                                       QStringLiteral("Typed “%1”").arg(shortenForSummary(step.text)),
                                       false, {}, controlId);
                }
                verifyReadbackAndSubmit(controlId, expectedName, expectedRole, destination, step.text);
            };

            if (dir == LocalWorkflow::Directive::Approve) {
                m_actions.run(QStringLiteral("computer_type"), typeArgs, std::move(onReply),
                              makeApprovalContinuation(expectedTarget, scopeTarget, isEmpty, sendDestination));
            } else {
                m_actions.run(QStringLiteral("computer_type"), typeArgs, std::move(onReply));
            }
        });
}

void LocalTask::verifyReadbackAndSubmit(const QString &controlId, const QString &expectedName,
                                        const QString &expectedRole, const QString &destination,
                                        const QString &text) {
    QString winErr;
    if (!ensureWindowReady(winErr))
        return fail(LocalWorkflow::readbackError());

    const quint64 gen = m_generation;
    const auto expectedTarget = m_windowTarget;
    const auto readArgs = LocalWorkflow::verificationRead(m_windowId, controlId);
    m_actions.run(QStringLiteral("computer_read"), readArgs,
        [this, gen, expectedTarget, controlId, expectedName, expectedRole, destination, text](const QJsonObject &reply) {
            if (!m_active || gen != m_generation)
                return;
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return fail(LocalWorkflow::readbackError());

            const auto liveTarget = ComputerUse::target(m_actions.policy(), m_windowId);
            const bool windowOk = m_actions.canDrive()
                && !liveTarget.isEmpty()
                && liveTarget.value(QStringLiteral("active")).toBool()
                && LocalWorkflow::policyAllowsWindow(m_actions.policy(), liveTarget)
                && WindowDriver::sameWindow(expectedTarget, liveTarget);

            const auto focusedVal = reply.value(QStringLiteral("focused"));
            const auto focused = focusedVal.toObject();
            const bool focusedMatches = focusedVal.isObject()
                && focused.value(QStringLiteral("id")).toString() == controlId
                && focused.value(QStringLiteral("editable")).toBool();

            QVector<QJsonObject> matches;
            for (const QJsonValue item : reply.value(QStringLiteral("controls")).toArray()) {
                const auto control = item.toObject();
                if (control.value(QStringLiteral("id")).toString() == controlId)
                    matches.append(control);
            }

            QString value;
            bool fieldOk = false;
            bool destOk = false;
            if (matches.size() == 1 && !reply.value(QStringLiteral("truncated")).toBool()) {
                const auto control = matches.first();
                fieldOk = focusedMatches
                    && control.value(QStringLiteral("editable")).toBool()
                    && control.value(QStringLiteral("focused")).toBool()
                    && control.value(QStringLiteral("name")).toString() == expectedName
                    && control.value(QStringLiteral("role")).toString() == expectedRole;
                value = control.value(QStringLiteral("value")).toString();
                destOk = LocalWorkflow::showsDestination(
                    destination, liveTarget.value(QStringLiteral("title")).toString(), reply, control);
            }

            m_workflow.readback(fieldOk ? value : QString{}, fieldOk, windowOk && destOk,
                [this, gen, controlId, expectedName, expectedRole, destination, text, reply](LocalWorkflow::Directive dir) {
                    if (!m_active || gen != m_generation)
                        return;
                    if (dir != LocalWorkflow::Directive::Submit)
                        return fail(LocalWorkflow::readbackError());

                    QString preKeyErr;
                    if (!ensureWindowReady(preKeyErr))
                        return fail(LocalWorkflow::readbackError());

                    m_actions.run(QStringLiteral("computer_key"),
                        {{QStringLiteral("window_id"), m_windowId}, {QStringLiteral("key"), QStringLiteral("return")}},
                        [this, gen, controlId, expectedName, expectedRole, destination, text, beforeRead = reply](const QJsonObject &keyReply) {
                            if (!m_active || gen != m_generation)
                                return;
                            if (keyReply.contains(QStringLiteral("error")) || !keyReply.value(QStringLiteral("ok")).toBool())
                                return fail(QStringLiteral("Typed the text, but submitting failed: %1")
                                                .arg(replyError(keyReply, QStringLiteral("Return key was not delivered."))));
                            waitForSubmissionReceipt(controlId, expectedName, expectedRole, destination, text,
                                                     beforeRead, {0, 60, 120, 240}, 0);
                        });
                });
        });
}

void LocalTask::waitForSubmissionReceipt(const QString &controlId, const QString &expectedName,
                                         const QString &expectedRole, const QString &destination,
                                         const QString &text, const QJsonObject &beforeRead,
                                         const QVector<int> &delays, int attempt) {
    if (!m_active)
        return;
    const quint64 gen = m_generation;
    auto probe = [this, gen, controlId, expectedName, expectedRole, destination, text, beforeRead, delays, attempt]() {
        if (!m_active || gen != m_generation)
            return;
        QString winErr;
        if (!ensureWindowReady(winErr))
            return fail(LocalWorkflow::unverifiedError());

        const auto afterTarget = m_windowTarget;
        m_actions.run(QStringLiteral("computer_read"),
            {{QStringLiteral("window_id"), m_windowId}, {QStringLiteral("max_controls"), kMaxReadControls}},
            [this, gen, afterTarget, controlId, expectedName, expectedRole, destination, text, beforeRead, delays, attempt](const QJsonObject &afterRead) {
                if (!m_active || gen != m_generation)
                    return;
                if (afterRead.contains(QStringLiteral("error")) || !afterRead.value(QStringLiteral("ok")).toBool())
                    return fail(LocalWorkflow::unverifiedError());

                const auto liveTarget = ComputerUse::target(m_actions.policy(), m_windowId);
                if (!WindowDriver::sameWindow(afterTarget, liveTarget)
                    || !liveTarget.value(QStringLiteral("active")).toBool()) {
                    return fail(LocalWorkflow::unverifiedError());
                }

                if (LocalWorkflow::showsSubmission(text, controlId, expectedName, expectedRole, destination,
                                                   liveTarget.value(QStringLiteral("title")).toString(),
                                                   beforeRead, afterRead)) {
                    return confirmStep(liveTarget, /*receipt=*/true,
                                       QStringLiteral("Submitted “%1”").arg(shortenForSummary(text)));
                }

                if (attempt + 1 >= delays.size())
                    return fail(LocalWorkflow::unverifiedError());
                waitForSubmissionReceipt(controlId, expectedName, expectedRole, destination, text,
                                         beforeRead, delays, attempt + 1);
            });
    };

    const int delay = (attempt < delays.size()) ? delays.at(attempt) : 0;
    if (delay <= 0) {
        probe();
        return;
    }
    m_pollTimer.stop();
    m_pollTimer.disconnect(this);
    connect(&m_pollTimer, &QTimer::timeout, this, std::move(probe));
    m_pollTimer.start(delay);
}

void LocalTask::stepScroll(const Step &step) {
    QString err;
    if (!ensureWindowReady(err))
        return fail(err);

    const quint64 gen = m_generation;
    const auto windowLabel = m_windowApp.isEmpty() ? QStringLiteral("the active window") : m_windowApp;
    m_actions.run(QStringLiteral("computer_read"),
        {{QStringLiteral("window_id"), m_windowId}, {QStringLiteral("max_controls"), kMaxReadControls}},
        [this, gen, step, windowLabel](const QJsonObject &reply) {
            if (!m_active || gen != m_generation)
                return;
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return fail(replyError(reply, QStringLiteral("Could not read the active window.")));
            if (leaveToAssistant(reply))
                return;

            const bool vertical = (step.direction == QStringLiteral("up") || step.direction == QStringLiteral("down"));
            const auto wantedOrientation = vertical ? QStringLiteral("vertical") : QStringLiteral("horizontal");
            QVector<QJsonObject> bars;
            for (const QJsonValue item : reply.value(QStringLiteral("controls")).toArray()) {
                const auto control = item.toObject();
                if (control.value(QStringLiteral("role")).toString().trimmed().toLower() != QStringLiteral("scroll bar"))
                    continue;
                if (!control.value(QStringLiteral("visible")).toBool()
                    || !control.value(QStringLiteral("enabled")).toBool()
                    || control.value(QStringLiteral("id")).toString().isEmpty())
                    continue;
                const auto orientation = control.value(QStringLiteral("orientation")).toString().trimmed().toLower();
                if (!orientation.isEmpty() && orientation != wantedOrientation)
                    continue;
                bars.append(control);
            }

            if (bars.size() > 1)
                return failUnavailable(QStringLiteral("Multiple scrollable views exist in %1.").arg(windowLabel));
            if (bars.isEmpty() && !reply.value(QStringLiteral("truncated")).toBool())
                return failUnavailable(QStringLiteral("No scrollable view was found in %1.").arg(windowLabel));

            QString winErr;
            const bool stillReady = ensureWindowReady(winErr);
            const auto expectedTarget = m_windowTarget;
            const QJsonValue scopeTarget = (bars.size() == 1)
                ? QJsonValue(workflowControlTarget(bars.first()))
                : QJsonValue(step.workflowOperation());

            QJsonObject scrollArgs{
                {QStringLiteral("window_id"), m_windowId},
                {QStringLiteral("direction"), step.direction},
                {QStringLiteral("amount"), kDefaultScrollAmount},
            };
            if (bars.size() == 1) {
                const auto bar = bars.first();
                scrollArgs.insert(QStringLiteral("id"), bar.value(QStringLiteral("id")).toString());
                scrollArgs.insert(QStringLiteral("expected_name"), bar.value(QStringLiteral("name")).toString());
                scrollArgs.insert(QStringLiteral("expected_role"), bar.value(QStringLiteral("role")).toString());
                if (const auto snapshot = reply.value(QStringLiteral("snapshot")).toString(); !snapshot.isEmpty())
                    scrollArgs.insert(QStringLiteral("snapshot"), snapshot);
            }

            m_workflow.observe(expectedTarget, scopeTarget, false, false, stillReady,
                [this, gen, step, expectedTarget, scopeTarget, scrollArgs](LocalWorkflow::Directive dir) {
                    if (!m_active || gen != m_generation)
                        return;
                    if (dir != LocalWorkflow::Directive::Execute && dir != LocalWorkflow::Directive::Approve)
                        return fail(LocalWorkflow::stoppedError());

                    auto onReply = [this, gen, step, expectedTarget](const QJsonObject &scrollReply) {
                        if (!m_active || gen != m_generation)
                            return;
                        if (scrollReply.contains(QStringLiteral("error")) || !scrollReply.value(QStringLiteral("ok")).toBool())
                            return handleActionError(scrollReply, QStringLiteral("Could not scroll the window."));
                        const auto afterTarget = ComputerUse::target(m_actions.policy(), m_windowId);
                        if (!WindowDriver::sameWindow(expectedTarget, afterTarget))
                            return fail(LocalWorkflow::unverifiedError());
                        confirmStep(afterTarget, false, QStringLiteral("Scrolled ") + step.direction);
                    };

                    if (dir == LocalWorkflow::Directive::Approve) {
                        m_actions.run(QStringLiteral("computer_scroll"), scrollArgs, std::move(onReply),
                                      makeApprovalContinuation(expectedTarget, scopeTarget, false, false));
                    } else {
                        m_actions.run(QStringLiteral("computer_scroll"), scrollArgs, std::move(onReply));
                    }
                });
        });
}

void LocalTask::stepHotkey(const Step &step) {
    QString err;
    if (!ensureWindowReady(err))
        return fail(err);

    const quint64 gen = m_generation;
    const auto expectedTarget = m_windowTarget;
    const auto scopeTarget = step.workflowOperation();
    auto parts = step.modifiers;
    parts.append(step.key);
    const auto completedLabel = step.label.isEmpty()
        ? QStringLiteral("Pressed ") + parts.join(QLatin1Char('+'))
        : step.label;

    m_workflow.observe(expectedTarget, scopeTarget, false, false, true,
        [this, gen, step, expectedTarget, scopeTarget, completedLabel](LocalWorkflow::Directive dir) {
            if (!m_active || gen != m_generation)
                return;
            if (dir != LocalWorkflow::Directive::Execute && dir != LocalWorkflow::Directive::Approve)
                return fail(LocalWorkflow::stoppedError());

            QSet<QString> previousIds;
            if (step.newWindow) {
                const qint64 pid = expectedTarget.value(QStringLiteral("pid")).toInteger(0);
                for (const auto &win : Apps().targets(m_actions.policy())) {
                    if (win.value(QStringLiteral("pid")).toInteger(0) == pid)
                        previousIds.insert(win.value(QStringLiteral("window_id")).toString());
                }
                previousIds.insert(m_windowId);
            }

            QJsonObject keyArgs{
                {QStringLiteral("window_id"), m_windowId},
                {QStringLiteral("key"), step.key},
            };
            if (!step.modifiers.isEmpty())
                keyArgs.insert(QStringLiteral("modifiers"), QJsonArray::fromStringList(step.modifiers));

            auto onReply = [this, gen, step, expectedTarget, previousIds, completedLabel](const QJsonObject &reply) {
                if (!m_active || gen != m_generation)
                    return;
                if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                    return handleActionError(reply, QStringLiteral("Could not send the keyboard shortcut."));
                if (step.newWindow) {
                    return waitForNewWindow(expectedTarget, previousIds, {60, 120, 240, 400}, 0,
                        [this, gen, completedLabel](const QJsonObject &newTarget) {
                            if (!m_active || gen != m_generation)
                                return;
                            confirmStep(newTarget, false, completedLabel, true);
                        });
                }
                const auto afterTarget = ComputerUse::target(m_actions.policy(), m_windowId);
                if (!WindowDriver::sameWindow(expectedTarget, afterTarget))
                    return fail(LocalWorkflow::unverifiedError());
                confirmStep(afterTarget, false, completedLabel);
            };

            if (dir == LocalWorkflow::Directive::Approve) {
                m_actions.run(QStringLiteral("computer_key"), keyArgs, std::move(onReply),
                              makeApprovalContinuation(expectedTarget, scopeTarget, false, false));
            } else {
                m_actions.run(QStringLiteral("computer_key"), keyArgs, std::move(onReply));
            }
        });
}

void LocalTask::stepKeys(const Step &step) {
    if (step.keys.isEmpty())
        return fail(LocalWorkflow::stoppedError());
    QString err;
    if (!ensureWindowReady(err))
        return fail(err);

    const quint64 gen = m_generation;
    const auto expectedTarget = m_windowTarget;
    const auto scopeTarget = step.workflowOperation();
    const auto keys = step.keys;

    m_workflow.observe(expectedTarget, scopeTarget, false, false, true,
        [this, gen, keys, expectedTarget, scopeTarget](LocalWorkflow::Directive dir) {
            if (!m_active || gen != m_generation)
                return;
            if (dir != LocalWorkflow::Directive::Execute)
                return fail(LocalWorkflow::stoppedError());
            sendKeySequence(keys, 0, {});
        });
}

void LocalTask::sendKeySequence(const QStringList &keys, int keyIndex, const QString &completedLabel) {
    if (!m_active)
        return;
    if (keyIndex >= keys.size()) {
        const auto afterTarget = ComputerUse::target(m_actions.policy(), m_windowId);
        if (!WindowDriver::sameWindow(m_windowTarget, afterTarget))
            return fail(LocalWorkflow::unverifiedError());
        return confirmStep(afterTarget, false, completedLabel);
    }

    QString err;
    if (!ensureWindowReady(err))
        return fail(err);

    const quint64 gen = m_generation;
    m_actions.run(QStringLiteral("computer_key"),
        {{QStringLiteral("window_id"), m_windowId}, {QStringLiteral("key"), keys.at(keyIndex)}},
        [this, gen, keys, keyIndex, completedLabel](const QJsonObject &reply) {
            if (!m_active || gen != m_generation)
                return;
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return fail(replyError(reply, QStringLiteral("Could not send key input.")));
            sendKeySequence(keys, keyIndex + 1, completedLabel);
        });
}

void LocalTask::stepVerify(const Step &step) {
    QString err;
    if (!ensureWindowReady(err))
        return fail(err);

    const quint64 gen = m_generation;
    const auto expectedTarget = m_windowTarget;
    const auto scopeTarget = step.workflowOperation();

    m_workflow.observe(expectedTarget, scopeTarget, false, false, true,
        [this, gen, step](LocalWorkflow::Directive dir) {
            if (!m_active || gen != m_generation)
                return;
            if (dir != LocalWorkflow::Directive::Execute)
                return fail(LocalWorkflow::stoppedError());
            waitForVerifiedOutput(step.text, {0, 60, 120, 240}, 0);
        });
}

void LocalTask::waitForVerifiedOutput(const QString &expectedText, const QVector<int> &delays, int attempt,
                                      bool editorsOnly) {
    if (!m_active)
        return;
    const quint64 gen = m_generation;
    auto probe = [this, gen, expectedText, delays, attempt, editorsOnly]() {
        if (!m_active || gen != m_generation)
            return;
        QString err;
        if (!ensureWindowReady(err))
            return fail(LocalWorkflow::unverifiedError());

        const auto expectedTarget = m_windowTarget;
        const bool calculator = m_windowAppId == "omacalc.desktop" && m_lastTypedControlId.isEmpty();
        const auto args = calculator ? QJsonObject{{"window_id", m_windowId}}
                                     : LocalWorkflow::verificationRead(m_windowId, m_lastTypedControlId, editorsOnly);
        m_actions.run(calculator ? "computer_ocr" : "computer_read", args,
            [this, gen, expectedTarget, expectedText, delays, attempt, calculator, editorsOnly](const QJsonObject &reply) {
                if (!m_active || gen != m_generation)
                    return;
                if (reply.contains("error") || (!calculator && !reply["ok"].toBool()))
                    return fail(LocalWorkflow::unverifiedError());

                const auto afterTarget = ComputerUse::target(m_actions.policy(), m_windowId);
                if (!WindowDriver::sameWindow(expectedTarget, afterTarget))
                    return fail(LocalWorkflow::unverifiedError());

                if (calculator ? reply["text"].toString().trimmed() == expectedText
                               : LocalWorkflow::hasExpectedOutput(reply, expectedText, m_lastTypedControlId))
                    return confirmStep(afterTarget, false, {});

                if (!calculator && !editorsOnly && m_lastTypedControlId.isEmpty() && reply["truncated"].toBool())
                    return waitForVerifiedOutput(expectedText, delays, attempt, true);
                if (attempt + 1 >= (calculator ? 2 : delays.size()))
                    return fail(LocalWorkflow::unverifiedError());
                waitForVerifiedOutput(expectedText, delays, attempt + 1);
            });
    };

    const int delay = (attempt < delays.size()) ? delays.at(attempt) : 0;
    if (editorsOnly || delay <= 0) {
        probe();
        return;
    }
    m_pollTimer.stop();
    m_pollTimer.disconnect(this);
    connect(&m_pollTimer, &QTimer::timeout, this, std::move(probe));
    m_pollTimer.start(delay);
}
