#include "computerbatch.h"
#include "actions.h"
#include "appfocus.h"
#include "computeruse.h"
#include "localworkflow.h"
#include "screenreader.h"
#include "windowdriver.h"

#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <cmath>
#include <utility>

namespace {

constexpr int kMaxSteps = 30;
constexpr int kMaxReadControls = 300;
constexpr int kMaxTypeChars = 1000;
constexpr int kMaxTypeUtf8Bytes = 4000;
constexpr int kMaxQueryLen = 256;
constexpr int kMaxIdLen = 128;
constexpr int kMaxWindowIdLen = 256;
constexpr int kMaxMenuDepth = 16;
constexpr int kMaxMenuLabelLen = 200;
constexpr int kMinWaitMs = 50;
constexpr int kMaxWaitMs = 2000;
constexpr int kDefaultWaitMs = 250;
constexpr int kDefaultScrollAmount = 3;

bool hasDisallowedControlChars(const QString &value, bool allowMultiline = false) {
    for (const QChar ch : value) {
        const ushort code = ch.unicode();
        if (code == 0 || code == 0x7f || (code >= 0x80 && code <= 0x9f))
            return true;
        if (code < 0x20 && !(allowMultiline && (code == '\n' || code == '\t')))
            return true;
    }
    return false;
}

bool hasWhitespace(const QString &value) {
    for (const QChar ch : value) {
        if (ch.isSpace())
            return true;
    }
    return false;
}

bool parseExactInt(const QJsonValue &val, int minVal, int maxVal, int &out) {
    if (!val.isDouble())
        return false;
    const double raw = val.toDouble();
    if (!std::isfinite(raw) || std::floor(raw) != raw)
        return false;
    if (raw < static_cast<double>(minVal) || raw > static_cast<double>(maxVal))
        return false;
    out = static_cast<int>(raw);
    return true;
}

bool validateNoExtraKeys(const QJsonObject &obj, const QSet<QString> &allowed, const QString &context, QString &error) {
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (!allowed.contains(it.key())) {
            error = QStringLiteral("Unexpected %1 argument: %2").arg(context, it.key());
            return false;
        }
    }
    return true;
}

bool validateOpaqueId(const QJsonValue &val, int maxLen, const QString &field, QString &out, QString &error) {
    if (!val.isString()) {
        error = QStringLiteral("%1 must be a string.").arg(field);
        return false;
    }
    const auto str = val.toString();
    if (str.isEmpty() || str.size() > maxLen || hasDisallowedControlChars(str) || hasWhitespace(str)) {
        error = QStringLiteral("Invalid %1.").arg(field);
        return false;
    }
    out = str;
    return true;
}

bool validateNonEmptyText(const QJsonValue &val, int maxLen, const QString &field, QString &out, QString &error) {
    if (!val.isString()) {
        error = QStringLiteral("%1 must be a string.").arg(field);
        return false;
    }
    const auto str = val.toString().trimmed();
    if (str.isEmpty() || str.size() > maxLen || hasDisallowedControlChars(str)) {
        error = QStringLiteral("Invalid %1.").arg(field);
        return false;
    }
    out = str;
    return true;
}

QString normalizeAllowedKey(const QString &raw) {
    const auto k = raw.trimmed().toLower();
    static const QSet<QString> named{
        QStringLiteral("return"), QStringLiteral("enter"), QStringLiteral("escape"), QStringLiteral("esc"),
        QStringLiteral("tab"), QStringLiteral("space"), QStringLiteral("="), QStringLiteral("-"),
        QStringLiteral("+"), QStringLiteral("*"), QStringLiteral("/"), QStringLiteral("backspace"),
        QStringLiteral("delete"), QStringLiteral("del"), QStringLiteral("up"), QStringLiteral("down"),
        QStringLiteral("left"), QStringLiteral("right"), QStringLiteral("home"), QStringLiteral("end"),
        QStringLiteral("page_up"), QStringLiteral("pageup"), QStringLiteral("page_down"), QStringLiteral("pagedown"),
    };
    if (named.contains(k))
        return k;
    static const QRegularExpression singleAlphaNum(QStringLiteral(R"(\A[a-z0-9]\z)"));
    if (singleAlphaNum.match(k).hasMatch())
        return k;
    static const QRegularExpression fnKey(QStringLiteral(R"(\Af([1-9]|1[0-2])\z)"));
    if (fnKey.match(k).hasMatch())
        return k;
    return {};
}

bool normalizeKeyModifiers(const QString &key, const QJsonArray &rawMods, QStringList &outMods, QString &error) {
    bool hasCtrl = false;
    bool hasShift = false;
    bool hasAlt = false;
    for (const QJsonValue item : rawMods) {
        if (!item.isString()) {
            error = QStringLiteral("modifiers must contain strings.");
            return false;
        }
        const auto m = item.toString().trimmed().toLower();
        if (m == QStringLiteral("ctrl")) {
            if (!hasCtrl) {
                outMods.append(QStringLiteral("ctrl"));
                hasCtrl = true;
            }
        } else if (m == QStringLiteral("shift")) {
            if (!hasShift) {
                outMods.append(QStringLiteral("shift"));
                hasShift = true;
            }
        } else if (m == QStringLiteral("alt")) {
            if (!hasAlt) {
                outMods.append(QStringLiteral("alt"));
                hasAlt = true;
            }
        } else {
            error = QStringLiteral("Modifier '%1' is not permitted on Linux.").arg(item.toString());
            return false;
        }
    }
    if ((hasAlt && key == QStringLiteral("f4"))
        || (hasCtrl && hasAlt
            && (key == QStringLiteral("delete") || key == QStringLiteral("del") || key == QStringLiteral("backspace")))) {
        error = QStringLiteral("Key combination is blocked.");
        return false;
    }
    return true;
}

QString replyError(const QJsonObject &reply, const QString &fallback) {
    const auto err = reply.value(QStringLiteral("error")).toString().trimmed();
    return err.isEmpty() ? fallback : err;
}

QString normalizeLabel(const QString &raw) {
    QString s = raw;
    s.replace(QStringLiteral("…"), QStringLiteral("..."));
    return s.simplified().toLower();
}

bool isSegmentSeparator(QChar ch) {
    return ch == QLatin1Char('\n') || ch == QLatin1Char('|') || ch == QLatin1Char('-')
        || ch == QChar(0x00B7) || ch == QChar(0x2022) || ch == QChar(0x2013) || ch == QChar(0x2014);
}

bool matchesControlLabel(const QString &text, const QString &term, bool textInputOnly) {
    if (textInputOnly)
        return text.contains(term);
    qsizetype pos = 0;
    while ((pos = text.indexOf(term, pos)) != -1) {
        qsizetype b = pos - 1;
        while (b >= 0 && text.at(b).isSpace())
            --b;
        const bool beforeOk = (b < 0) || isSegmentSeparator(text.at(b));
        qsizetype a = pos + term.size();
        while (a < text.size() && text.at(a).isSpace())
            ++a;
        const bool afterOk = (a >= text.size()) || isSegmentSeparator(text.at(a));
        if (beforeOk && afterOk)
            return true;
        pos += 1;
    }
    return false;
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
    if (!control.value(QStringLiteral("visible")).toBool() || !control.value(QStringLiteral("enabled")).toBool())
        return false;
    if (control.value(QStringLiteral("id")).toString().isEmpty())
        return false;
    const auto role = control.value(QStringLiteral("role")).toString().trimmed().toLower();
    if (role == QStringLiteral("window") || role == QStringLiteral("frame") || role == QStringLiteral("dialog")
        || role == QStringLiteral("menu bar") || role == QStringLiteral("scroll bar")
        || role == QStringLiteral("scroll pane")) {
        return false;
    }
    return hasSemanticClickAction(control.value(QStringLiteral("actions")).toArray())
        || control.contains(QStringLiteral("selected"))
        || control.value(QStringLiteral("editable")).toBool();
}

bool isSafeEditableControl(const QJsonObject &control) {
    return control.value(QStringLiteral("editable")).toBool()
        && control.value(QStringLiteral("visible")).toBool()
        && control.value(QStringLiteral("enabled")).toBool()
        && !control.value(QStringLiteral("id")).toString().isEmpty();
}

bool isScrollableControl(const QJsonObject &control, const QString &direction) {
    if (!control.value(QStringLiteral("visible")).toBool() || !control.value(QStringLiteral("enabled")).toBool())
        return false;
    if (control.value(QStringLiteral("id")).toString().isEmpty())
        return false;
    const auto role = control.value(QStringLiteral("role")).toString().trimmed().toLower();
    if (role == QStringLiteral("scroll bar")) {
        const bool vertical = (direction == QStringLiteral("up") || direction == QStringLiteral("down"));
        const auto orient = control.value(QStringLiteral("orientation")).toString().trimmed().toLower();
        return orient.isEmpty() || orient == (vertical ? QStringLiteral("vertical") : QStringLiteral("horizontal"));
    }
    return role == QStringLiteral("scroll pane") || control.contains(QStringLiteral("bounds"));
}

enum class MatchStatus { Found, NotFound, Ambiguous };

MatchStatus findControlByQuery(const QJsonArray &controls, const QString &query, bool textInputOnly,
                               const QString &scrollDirection, QJsonObject &out) {
    const auto needle = normalizeLabel(query);
    if (needle.isEmpty())
        return MatchStatus::NotFound;

    QStringList terms;
    for (const auto &part : needle.split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
        const auto t = part.trimmed();
        if (!t.isEmpty())
            terms.append(t);
    }
    if (terms.isEmpty())
        return MatchStatus::NotFound;

    static const QSet<QString> interactiveRoles{
        QStringLiteral("push button"), QStringLiteral("toggle button"), QStringLiteral("menu item"),
        QStringLiteral("check menu item"), QStringLiteral("radio menu item"), QStringLiteral("menu"),
        QStringLiteral("push button menu"), QStringLiteral("link"), QStringLiteral("page tab"),
        QStringLiteral("combo box"), QStringLiteral("check box"), QStringLiteral("radio button"),
    };

    int bestScore = 0;
    QVector<QJsonObject> best;
    for (const QJsonValue item : controls) {
        const auto c = item.toObject();
        const bool eligible = !scrollDirection.isEmpty()
            ? isScrollableControl(c, scrollDirection)
            : (textInputOnly ? isSafeEditableControl(c) : isClickableControl(c));
        if (!eligible)
            continue;

        QStringList labels;
        for (const auto *field : {"name", "description", "placeholder"}) {
            const auto val = normalizeLabel(c.value(QLatin1String(field)).toString());
            if (!val.isEmpty())
                labels.append(val);
        }
        if (textInputOnly && c.value(QStringLiteral("value")).isString()) {
            const auto v = c.value(QStringLiteral("value")).toString();
            if (v.size() <= 80) {
                const auto nv = normalizeLabel(v);
                if (!nv.isEmpty())
                    labels.append(nv);
            }
        }

        int score = 0;
        for (const auto &label : labels) {
            for (const auto &term : terms) {
                if (label == term)
                    score = std::max(score, 100);
                else if (matchesControlLabel(label, term, textInputOnly))
                    score = std::max(score, label.startsWith(term) ? 70 : 50);
            }
        }
        if (score == 0)
            continue;
        if (textInputOnly && c.value(QStringLiteral("editable")).toBool())
            score += 20;
        else if (!textInputOnly && scrollDirection.isEmpty()
                 && interactiveRoles.contains(c.value(QStringLiteral("role")).toString().trimmed().toLower()))
            score += 15;

        if (score > bestScore) {
            bestScore = score;
            best = {c};
        } else if (score == bestScore) {
            best.append(c);
        }
    }

    if (best.isEmpty())
        return MatchStatus::NotFound;
    if (textInputOnly && best.size() > 1) {
        QVector<QJsonObject> focused;
        for (const auto &c : best) {
            if (c.value(QStringLiteral("focused")).toBool())
                focused.append(c);
        }
        if (focused.size() == 1)
            best = focused;
    }
    if (best.size() > 1)
        return MatchStatus::Ambiguous;
    out = best.first();
    return MatchStatus::Found;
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

const QString kOpenedPageHint = QStringLiteral(
    "Another page opened. Its title and fields can repeat the request without matching it. Compare the names, codes and dates in its "
    "results with what was asked. If any differ, the app chose something else: don't report these results, choose again.");

void attachReadFields(QJsonObject &payload, const QJsonObject &readReply) {
    if (readReply.isEmpty() || !readReply.value(QStringLiteral("ok")).toBool())
        return;
    if (readReply["source"] == "screen") {
        for (auto it = readReply.begin(); it != readReply.end(); ++it)
            if (!payload.contains(it.key()))
                payload.insert(it.key(), it.value());
        return;
    }
    if (readReply.contains(QStringLiteral("snapshot")))
        payload.insert(QStringLiteral("snapshot"), readReply.value(QStringLiteral("snapshot")));
    if (readReply.contains(QStringLiteral("controls")))
        payload.insert(QStringLiteral("controls"), readReply.value(QStringLiteral("controls")));
    if (readReply.contains(QStringLiteral("text")))
        payload.insert(QStringLiteral("text"), readReply.value(QStringLiteral("text")));
    if (readReply.contains(QStringLiteral("focused")))
        payload.insert(QStringLiteral("focused"), readReply.value(QStringLiteral("focused")));
    if (readReply.contains(QStringLiteral("truncated")))
        payload.insert(QStringLiteral("truncated"), readReply.value(QStringLiteral("truncated")));
}

} // namespace

ComputerBatch::ComputerBatch(Actions &actions, QObject *parent)
    : QObject(parent), m_actions(actions) {
    m_timer.setSingleShot(true);
    connect(&m_actions, &Actions::takeover, this, &ComputerBatch::cancel);
    connect(&m_actions, &Actions::paused, this, [this] {
        if (m_active)
            finishError(Actions::pausedError());
    });
}

ComputerBatch::~ComputerBatch() {
    m_timer.stop();
    ++m_generation;
    const bool hadStepInFlight = m_active && m_stepInFlight;
    m_active = false;
    m_stepInFlight = false;
    m_reply = {};
    clearState();
    if (hadStepInFlight && m_actions.busy())
        m_actions.cancel();
}

QJsonObject ComputerBatch::definition() {
    const QJsonObject str{{"type", "string"}};
    const QJsonObject boolean{{"type", "boolean"}};
    const QJsonObject stepProps{
        {"app", str},
        {"action", QJsonObject{
            {"type", "string"},
            {"enum", QJsonArray{"click", "type", "key", "keys", "scroll", "menu", "wait", "verify", "focus"}},
        }},
        {"window_id", QJsonObject{
            {"type", "string"},
            {"description", "Allowed window_id from computer_windows to focus immediately after verify."},
        }},
        {"id", QJsonObject{
            {"type", "string"},
            {"description", "Control id from computer_read (requires snapshot)."},
        }},
        {"element", QJsonObject{
            {"type", "integer"},
            {"minimum", 0},
            {"description", "0-based control index from the latest computer_read (requires snapshot)."},
        }},
        {"snapshot", QJsonObject{
            {"type", "string"},
            {"description", "Snapshot ID from computer_read when targeting by id or element."},
        }},
        {"expected_name", str},
        {"expected_role", str},
        {"query", QJsonObject{
            {"type", "string"},
            {"description", "Full control label or unique segment for click/type/scroll, or optional field name for verify."},
        }},
        {"text", QJsonObject{
            {"type", "string"},
            {"minLength", 1},
            {"maxLength", kMaxTypeChars},
            {"description", "Literal text for type, or exact expected value for verify."},
        }},
        {"replace", boolean},
        {"expected_text", str},
        {"expected_length", QJsonObject{{"type", "integer"}, {"minimum", 0}}},
        {"expected_caret", QJsonObject{{"type", "integer"}, {"minimum", 0}}},
        {"submit", QJsonObject{
            {"type", "boolean"},
            {"description", "Verify exact typed text in the same focused safe editable field before pressing Return."},
        }},
        {"key", QJsonObject{
            {"type", "string"},
            {"description", "Allowed key name (return, escape, tab, space, backspace, delete, up, down, left, right, home, end, page_up, page_down, a-z, 0-9, f1-f12)."},
        }},
        {"modifiers", QJsonObject{
            {"type", "array"},
            {"items", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"ctrl", "shift", "alt"}}}},
        }},
        {"keys", QJsonObject{
            {"type", "array"},
            {"items", str},
            {"minItems", 1},
            {"maxItems", kMaxSteps},
            {"description", "Unmodified allowed keys in order. Each key counts as one step toward the 30-step limit."},
        }},
        {"direction", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"up", "down", "left", "right"}}}},
        {"amount", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 50}}},
        {"path", QJsonObject{
            {"type", "array"},
            {"items", QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", kMaxMenuLabelLen}}},
            {"minItems", 1},
            {"maxItems", kMaxMenuDepth},
        }},
        {"ms", QJsonObject{{"type", "integer"}, {"minimum", kMinWaitMs}, {"maximum", kMaxWaitMs}}},
    };
    const QJsonObject stepSchema{
        {"type", "object"},
        {"properties", stepProps},
        {"required", QJsonArray{"action"}},
        {"additionalProperties", false},
    };
    const QJsonObject props{
        {"app", QJsonObject{{"type", "string"}, {"description", "Exact app name or ID instead of window_id."}}},
        {"window_id", QJsonObject{
            {"type", "string"},
            {"description", "Optional initial window_id from computer_windows. Defaults to the active allowed window."},
        }},
        {"snapshot", QJsonObject{
            {"type", "string"},
            {"description", "Optional snapshot ID from computer_read when referencing controls by id or element."},
        }},
        {"steps", QJsonObject{
            {"type", "array"},
            {"minItems", 1},
            {"maxItems", kMaxSteps},
            {"items", stepSchema},
        }},
    };
    const QJsonObject schema{
        {"type", "object"},
        {"properties", props},
        {"required", QJsonArray{"steps"}},
        {"additionalProperties", false},
    };
    return {
        {"name", QStringLiteral("computer_batch")},
        {"description", QStringLiteral(
            "Execute up to 30 verified desktop steps in Autonomous mode on an allowed window. "
            "Supports click (by query, or id/element with snapshot), type (safe editable fields only; submit verifies exact text in the same focused field before pressing Return), "
            "key, keys, scroll, menu, wait, verify, and focus (by allowed window_id or app immediately after verify). "
            "Inspect returned state before continuing and never repeat completed steps.")},
        {"inputSchema", schema},
    };
}

bool ComputerBatch::Target::parse(const QJsonObject &obj, QString &error) {
    if (obj.contains("app")) {
        if (obj.contains("window_id")) {
            error = "Specify only one of app and window_id.";
            return false;
        }
        return validateNonEmptyText(obj["app"], 255, "app", app, error);
    }
    return validateOpaqueId(obj["window_id"], kMaxWindowIdLen, "window_id", windowId, error);
}

QJsonObject ComputerBatch::Target::resolve(const QJsonObject &policy) const {
    return app.isEmpty() ? ComputerUse::target(policy, windowId) : AppFocus::resolve(policy, {{"app", app}});
}

bool ComputerBatch::parseArgs(const QJsonObject &args, Plan &plan, QString &error) {
    static const QSet<QString> topKeys{"window_id", "app", "snapshot", "steps"};
    if (!validateNoExtraKeys(args, topKeys, QStringLiteral("computer_batch"), error))
        return false;

    if ((args.contains("window_id") || args.contains("app")) && !plan.target.parse(args, error))
        return false;

    QString topSnapshot;
    if (args.contains(QStringLiteral("snapshot"))) {
        if (!validateOpaqueId(args.value(QStringLiteral("snapshot")), kMaxIdLen,
                              QStringLiteral("snapshot"), topSnapshot, error))
            return false;
    }

    if (!args.contains(QStringLiteral("steps")) || !args.value(QStringLiteral("steps")).isArray()) {
        error = QStringLiteral("Pass 1 to 30 steps.");
        return false;
    }
    const auto rawSteps = args.value(QStringLiteral("steps")).toArray();
    if (rawSteps.isEmpty() || rawSteps.size() > kMaxSteps) {
        error = QStringLiteral("Pass 1 to 30 steps, counting each key separately.");
        return false;
    }

    bool switchedWindow = false;
    auto parseControlTarget = [&](const QJsonObject &obj, Step &step, bool required) -> bool {
        const bool hasQuery = obj.contains(QStringLiteral("query"));
        const bool hasId = obj.contains(QStringLiteral("id"));
        const bool hasElem = obj.contains(QStringLiteral("element"));
        const int modeCount = int(hasQuery) + int(hasId) + int(hasElem);
        if (modeCount > 1) {
            error = QStringLiteral("Specify only one of query, id, or element.");
            return false;
        }
        if (required && modeCount == 0) {
            error = QStringLiteral("%1 step requires query, or id/element with snapshot.").arg(step.actionName);
            return false;
        }
        const bool hasStepSnap = obj.contains(QStringLiteral("snapshot"));
        QString stepSnap;
        if (hasStepSnap
            && !validateOpaqueId(obj.value(QStringLiteral("snapshot")), kMaxIdLen,
                                 QStringLiteral("snapshot"), stepSnap, error)) {
            return false;
        }
        if (hasQuery) {
            if (hasStepSnap || obj.contains(QStringLiteral("expected_name")) || obj.contains(QStringLiteral("expected_role"))) {
                error = QStringLiteral("Do not combine query with snapshot, expected_name, or expected_role.");
                return false;
            }
            return validateNonEmptyText(obj.value(QStringLiteral("query")), kMaxQueryLen,
                                        QStringLiteral("query"), step.query, error);
        }
        if (hasId || hasElem) {
            if (hasId
                && !validateOpaqueId(obj.value(QStringLiteral("id")), kMaxIdLen,
                                     QStringLiteral("id"), step.controlId, error)) {
                return false;
            }
            if (hasElem && !parseExactInt(obj.value(QStringLiteral("element")), 0, 10000, step.element)) {
                error = QStringLiteral("element must be a non-negative integer.");
                return false;
            }
            if (hasStepSnap && !switchedWindow && !topSnapshot.isEmpty() && stepSnap != topSnapshot) {
                error = QStringLiteral("Step snapshot does not match top-level snapshot.");
                return false;
            }
            step.snapshot = hasStepSnap ? stepSnap : (switchedWindow ? QString{} : topSnapshot);
            if (step.snapshot.isEmpty() && !ScreenReader::owns(step.controlId)) {
                error = QStringLiteral("%1 with id or element requires snapshot.").arg(step.actionName);
                return false;
            }
            if (obj.contains(QStringLiteral("expected_name"))) {
                if (!obj.value(QStringLiteral("expected_name")).isString()
                    || obj.value(QStringLiteral("expected_name")).toString().size() > kMaxQueryLen
                    || hasDisallowedControlChars(obj.value(QStringLiteral("expected_name")).toString())) {
                    error = QStringLiteral("Invalid expected_name.");
                    return false;
                }
                step.hasExpectedName = true;
                step.expectedName = obj.value(QStringLiteral("expected_name")).toString();
            }
            if (obj.contains(QStringLiteral("expected_role"))) {
                if (!obj.value(QStringLiteral("expected_role")).isString()
                    || obj.value(QStringLiteral("expected_role")).toString().size() > kMaxIdLen
                    || hasDisallowedControlChars(obj.value(QStringLiteral("expected_role")).toString())) {
                    error = QStringLiteral("Invalid expected_role.");
                    return false;
                }
                step.hasExpectedRole = true;
                step.expectedRole = obj.value(QStringLiteral("expected_role")).toString();
            }
            return true;
        }
        if (obj.contains(QStringLiteral("expected_name")) || obj.contains(QStringLiteral("expected_role"))) {
            error = QStringLiteral("expected_name and expected_role require id or element.");
            return false;
        }
        if (hasStepSnap) {
            if (!switchedWindow && !topSnapshot.isEmpty() && stepSnap != topSnapshot) {
                error = QStringLiteral("Step snapshot does not match top-level snapshot.");
                return false;
            }
            step.snapshot = stepSnap;
        }
        return true;
    };

    for (qsizetype at = 0; at < rawSteps.size(); ++at) {
        const auto raw = rawSteps.at(at);
        if (!raw.isObject()) {
            error = QStringLiteral("Each batch step must be an object.");
            return false;
        }
        const auto obj = raw.toObject();
        const auto actionVal = obj.value(QStringLiteral("action"));
        if (!actionVal.isString() || actionVal.toString().isEmpty()) {
            error = QStringLiteral("Each batch step requires an action.");
            return false;
        }
        const auto action = actionVal.toString();

        if (action == QStringLiteral("click")) {
            static const QSet<QString> keys{
                QStringLiteral("action"), QStringLiteral("query"), QStringLiteral("id"), QStringLiteral("element"),
                QStringLiteral("snapshot"), QStringLiteral("expected_name"), QStringLiteral("expected_role"),
            };
            if (!validateNoExtraKeys(obj, keys, QStringLiteral("click"), error))
                return false;
            Step step;
            step.kind = StepKind::Click;
            step.actionName = action;
            if (!parseControlTarget(obj, step, /*required=*/true))
                return false;
            plan.steps.append(std::move(step));
        } else if (action == QStringLiteral("type")) {
            static const QSet<QString> keys{
                QStringLiteral("action"), QStringLiteral("text"), QStringLiteral("query"), QStringLiteral("id"),
                QStringLiteral("element"), QStringLiteral("snapshot"), QStringLiteral("expected_name"),
                QStringLiteral("expected_role"), QStringLiteral("replace"), QStringLiteral("expected_text"),
                QStringLiteral("expected_length"), QStringLiteral("expected_caret"), QStringLiteral("submit"),
            };
            if (!validateNoExtraKeys(obj, keys, QStringLiteral("type"), error))
                return false;
            Step step;
            step.kind = StepKind::Type;
            step.actionName = action;
            if (obj.contains(QStringLiteral("submit"))) {
                if (!obj.value(QStringLiteral("submit")).isBool()) {
                    error = QStringLiteral("submit must be a boolean.");
                    return false;
                }
                step.submit = obj.value(QStringLiteral("submit")).toBool();
            }
            if (obj.contains(QStringLiteral("replace"))) {
                if (!obj.value(QStringLiteral("replace")).isBool()) {
                    error = QStringLiteral("replace must be a boolean.");
                    return false;
                }
                step.replace = obj.value(QStringLiteral("replace")).toBool();
            }
            const auto textVal = obj.value(QStringLiteral("text"));
            if (!textVal.isString()) {
                error = QStringLiteral("type step requires text.");
                return false;
            }
            step.text = textVal.toString();
            if (step.text.isEmpty() || step.text.size() > kMaxTypeChars || step.text.toUtf8().size() > kMaxTypeUtf8Bytes) {
                error = QStringLiteral("Pass between 1 and 1000 characters of text.");
                return false;
            }
            if (hasDisallowedControlChars(step.text, /*allowMultiline=*/!step.submit)) {
                error = step.submit
                    ? QStringLiteral("Control characters and newlines are not allowed when submit is true.")
                    : QStringLiteral("Text contains disallowed control characters.");
                return false;
            }
            if (obj.contains(QStringLiteral("expected_text"))) {
                if (!obj.value(QStringLiteral("expected_text")).isString()
                    || obj.value(QStringLiteral("expected_text")).toString().size() > kMaxTypeUtf8Bytes
                    || hasDisallowedControlChars(obj.value(QStringLiteral("expected_text")).toString(), true)) {
                    error = QStringLiteral("Invalid expected_text.");
                    return false;
                }
                step.hasExpectedText = true;
                step.expectedText = obj.value(QStringLiteral("expected_text")).toString();
            }
            if (obj.contains(QStringLiteral("expected_length"))) {
                if (!parseExactInt(obj.value(QStringLiteral("expected_length")), 0, 1000000, step.expectedLength)) {
                    error = QStringLiteral("expected_length must be a non-negative integer.");
                    return false;
                }
                step.hasExpectedLength = true;
            }
            if (obj.contains(QStringLiteral("expected_caret"))) {
                if (!parseExactInt(obj.value(QStringLiteral("expected_caret")), 0, 1000000, step.expectedCaret)) {
                    error = QStringLiteral("expected_caret must be a non-negative integer.");
                    return false;
                }
                step.hasExpectedCaret = true;
            }
            if (!parseControlTarget(obj, step, /*required=*/false))
                return false;
            plan.steps.append(std::move(step));
        } else if (action == QStringLiteral("key")) {
            static const QSet<QString> keys{QStringLiteral("action"), QStringLiteral("key"), QStringLiteral("modifiers")};
            if (!validateNoExtraKeys(obj, keys, QStringLiteral("key"), error))
                return false;
            const auto keyVal = obj.value(QStringLiteral("key"));
            if (!keyVal.isString() || keyVal.toString().size() > 24) {
                error = QStringLiteral("key step requires a valid key name.");
                return false;
            }
            const auto normalized = normalizeAllowedKey(keyVal.toString());
            if (normalized.isEmpty()) {
                error = QStringLiteral("Unsupported or invalid key name.");
                return false;
            }
            QStringList mods;
            if (obj.contains(QStringLiteral("modifiers"))) {
                if (!obj.value(QStringLiteral("modifiers")).isArray()) {
                    error = QStringLiteral("modifiers must be an array.");
                    return false;
                }
                if (!normalizeKeyModifiers(normalized, obj.value(QStringLiteral("modifiers")).toArray(), mods, error))
                    return false;
            }
            Step step;
            step.kind = StepKind::Key;
            step.actionName = action;
            step.key = normalized;
            step.modifiers = std::move(mods);
            plan.steps.append(std::move(step));
        } else if (action == QStringLiteral("keys")) {
            static const QSet<QString> keys{QStringLiteral("action"), QStringLiteral("keys")};
            if (!validateNoExtraKeys(obj, keys, QStringLiteral("keys"), error))
                return false;
            if (!obj.value(QStringLiteral("keys")).isArray()) {
                error = QStringLiteral("keys step requires a non-empty array of key names.");
                return false;
            }
            const auto arr = obj.value(QStringLiteral("keys")).toArray();
            if (arr.isEmpty() || arr.size() > kMaxSteps - plan.steps.size()) {
                error = QStringLiteral("Pass 1 to 30 steps, counting each key separately.");
                return false;
            }
            for (const QJsonValue item : arr) {
                if (!item.isString() || item.toString().size() > 24) {
                    error = QStringLiteral("Invalid key name in keys.");
                    return false;
                }
                const auto normalized = normalizeAllowedKey(item.toString());
                if (normalized.isEmpty()) {
                    error = QStringLiteral("Unsupported or invalid key name in keys.");
                    return false;
                }
                Step step;
                step.kind = StepKind::Key;
                step.actionName = QStringLiteral("key");
                step.key = normalized;
                plan.steps.append(std::move(step));
            }
        } else if (action == QStringLiteral("scroll")) {
            static const QSet<QString> keys{
                QStringLiteral("action"), QStringLiteral("direction"), QStringLiteral("amount"),
                QStringLiteral("query"), QStringLiteral("id"), QStringLiteral("element"),
                QStringLiteral("snapshot"), QStringLiteral("expected_name"), QStringLiteral("expected_role"),
            };
            if (!validateNoExtraKeys(obj, keys, QStringLiteral("scroll"), error))
                return false;
            const auto dir = obj.value(QStringLiteral("direction")).toString().trimmed().toLower();
            if (dir != QStringLiteral("up") && dir != QStringLiteral("down")
                && dir != QStringLiteral("left") && dir != QStringLiteral("right")) {
                error = QStringLiteral("scroll step requires direction up, down, left, or right.");
                return false;
            }
            int amount = kDefaultScrollAmount;
            if (obj.contains(QStringLiteral("amount"))
                && !parseExactInt(obj.value(QStringLiteral("amount")), 1, 50, amount)) {
                error = QStringLiteral("scroll amount must be an integer from 1 to 50.");
                return false;
            }
            Step step;
            step.kind = StepKind::Scroll;
            step.actionName = action;
            step.direction = dir;
            step.amount = amount;
            if (!parseControlTarget(obj, step, /*required=*/false))
                return false;
            plan.steps.append(std::move(step));
        } else if (action == QStringLiteral("menu")) {
            static const QSet<QString> keys{QStringLiteral("action"), QStringLiteral("path")};
            if (!validateNoExtraKeys(obj, keys, QStringLiteral("menu"), error))
                return false;
            if (!obj.value(QStringLiteral("path")).isArray()) {
                error = QStringLiteral("menu step requires a non-empty path array.");
                return false;
            }
            const auto arr = obj.value(QStringLiteral("path")).toArray();
            if (arr.isEmpty() || arr.size() > kMaxMenuDepth) {
                error = QStringLiteral("Pass 1 to 16 menu path labels.");
                return false;
            }
            QStringList path;
            for (const QJsonValue item : arr) {
                if (!item.isString()) {
                    error = QStringLiteral("Each menu path label must be a string.");
                    return false;
                }
                const auto label = item.toString().simplified();
                if (label.isEmpty() || label.size() > kMaxMenuLabelLen || hasDisallowedControlChars(label)) {
                    error = QStringLiteral("Each menu path label must be a non-empty string up to 200 characters.");
                    return false;
                }
                path.append(label);
            }
            Step step;
            step.kind = StepKind::Menu;
            step.actionName = action;
            step.path = std::move(path);
            plan.steps.append(std::move(step));
        } else if (action == QStringLiteral("wait")) {
            static const QSet<QString> keys{QStringLiteral("action"), QStringLiteral("ms")};
            if (!validateNoExtraKeys(obj, keys, QStringLiteral("wait"), error))
                return false;
            int ms = kDefaultWaitMs;
            if (obj.contains(QStringLiteral("ms"))
                && !parseExactInt(obj.value(QStringLiteral("ms")), kMinWaitMs, kMaxWaitMs, ms)) {
                error = QStringLiteral("wait ms must be an integer from 50 to 2000.");
                return false;
            }
            Step step;
            step.kind = StepKind::Wait;
            step.actionName = action;
            step.ms = ms;
            plan.steps.append(std::move(step));
        } else if (action == QStringLiteral("verify")) {
            static const QSet<QString> keys{QStringLiteral("action"), QStringLiteral("text"), QStringLiteral("query")};
            if (!validateNoExtraKeys(obj, keys, QStringLiteral("verify"), error))
                return false;
            Step step;
            step.kind = StepKind::Verify;
            step.actionName = action;
            if (obj.contains(QStringLiteral("query"))
                && !validateNonEmptyText(obj.value(QStringLiteral("query")), kMaxQueryLen,
                                         QStringLiteral("query"), step.query, error)) {
                return false;
            }
            if (obj.contains(QStringLiteral("text"))) {
                if (!obj.value(QStringLiteral("text")).isString()) {
                    error = QStringLiteral("verify text must be a string.");
                    return false;
                }
                step.text = obj.value(QStringLiteral("text")).toString().trimmed();
            } else if (!plan.steps.isEmpty() && plan.steps.last().kind == StepKind::Type && !plan.steps.last().submit) {
                step.text = plan.steps.last().text.trimmed();
            } else if (!plan.steps.isEmpty() && plan.steps.last().kind != StepKind::Type && at + 1 == rawSteps.size()) {
                // Asking to verify without saying what, as the last step, asks to see the result, which every batch returns.
                continue;
            }
            if (step.text.isEmpty() || step.text.size() > kMaxTypeChars || hasDisallowedControlChars(step.text, true)) {
                error = QStringLiteral("Pass the expected visible value as text for verify.");
                return false;
            }
            plan.steps.append(std::move(step));
        } else if (action == QStringLiteral("focus")) {
            static const QSet<QString> keys{"action", "window_id", "app"};
            if (!validateNoExtraKeys(obj, keys, QStringLiteral("focus"), error))
                return false;
            if (plan.steps.isEmpty() || plan.steps.last().kind != StepKind::Verify) {
                error = QStringLiteral("Use focus immediately after verify.");
                return false;
            }
            Step step;
            step.kind = StepKind::Focus;
            step.actionName = action;
            if (!step.target.parse(obj, error))
                return false;
            switchedWindow = true;
            plan.steps.append(std::move(step));
        } else {
            error = QStringLiteral("Unsupported batch action: %1").arg(action);
            return false;
        }

        if (plan.steps.size() > kMaxSteps) {
            error = QStringLiteral("Pass 1 to 30 steps, counting each key separately.");
            return false;
        }
    }

    if (plan.steps.isEmpty() || plan.steps.size() > kMaxSteps) {
        error = QStringLiteral("Pass 1 to 30 steps, counting each key separately.");
        return false;
    }
    return true;
}

QString ComputerBatch::requiredTool(const Step &step) {
    switch (step.kind) {
    case StepKind::Click:
        return QStringLiteral("computer_click");
    case StepKind::Type:
        return QStringLiteral("computer_type");
    case StepKind::Key:
        return QStringLiteral("computer_key");
    case StepKind::Scroll:
        return QStringLiteral("computer_scroll");
    case StepKind::Menu:
        return QStringLiteral("computer_menu");
    case StepKind::Wait:
    case StepKind::Verify:
        return QStringLiteral("computer_read");
    case StepKind::Focus:
        return QStringLiteral("computer_focus");
    }
    return {};
}

void ComputerBatch::clearState() {
    m_steps.clear();
    m_stepIndex = 0;
    m_completed = 0;
    m_verified = {};
    m_outcomes = {};
    m_windowTarget = {};
    m_windowId.clear();
    m_cachedRead = {};
    m_lastTypedControlId.clear();
    m_unproven.clear();
    m_choosing = false;
    m_initialTarget = {};
}

bool ComputerBatch::checkPolicy(QString &error, const QString &tool) const {
    const auto policy = m_actions.policy();
    if (!m_actions.canDrive() || !ComputerUse::autonomous(policy)) {
        error = QStringLiteral("Computer batch requires Autonomous Computer Use with interaction enabled.");
        return false;
    }
    const auto tools = m_actions.tools();
    if (!tools.contains(QStringLiteral("computer_batch"))) {
        error = QStringLiteral("Computer batch is unavailable for this request.");
        return false;
    }
    if (!tool.isEmpty() && !tools.contains(tool)) {
        error = QStringLiteral("Required Computer Use action '%1' is unavailable.").arg(tool);
        return false;
    }
    return true;
}

bool ComputerBatch::ensureWindowReady(QString &error, bool requireSameTitle) {
    if (!checkPolicy(error))
        return false;
    const auto liveTarget = ComputerUse::target(m_actions.policy(), m_windowId);
    if (liveTarget.isEmpty() || !liveTarget.value(QStringLiteral("active")).toBool()) {
        error = QStringLiteral("The active window changed or is no longer allowed.");
        return false;
    }
    if (!m_windowTarget.isEmpty() && !WindowDriver::sameWindow(m_windowTarget, liveTarget, requireSameTitle)) {
        error = QStringLiteral("The active window changed. Stopped before sending more input.");
        return false;
    }
    m_windowTarget = liveTarget;
    m_windowId = liveTarget.value(QStringLiteral("window_id")).toString();
    return true;
}

void ComputerBatch::runAction(const QString &tool, const QJsonObject &args,
                              std::function<void(const QJsonObject &)> cb) {
    if (!m_active)
        return;
    QString err;
    if (!checkPolicy(err, tool))
        return finishError(err);
    m_stepInFlight = true;
    const quint64 gen = m_generation;
    m_actions.run(tool, args, [self = QPointer<ComputerBatch>(this), gen, read = tool == "computer_read", cb = std::move(cb)](const QJsonObject &reply) mutable {
        if (!self || !self->m_active || self->m_generation != gen)
            return;
        self->m_stepInFlight = false;
        if (read && reply["source"] == "screen" && self->m_stepIndex < self->m_steps.size())
            return self->runFromPicture();
        cb(reply);
    });
}

// The app hides its controls, so the rest of the steps run on its picture in one action.
void ComputerBatch::runFromPicture() {
    QJsonArray steps;
    for (const auto &step : m_steps.mid(m_stepIndex)) {
        if (step.kind == StepKind::Menu || step.kind == StepKind::Focus)
            break;
        QJsonObject next{{"query", step.query}, {"id", step.controlId}, {"text", step.text},
            {"replace", step.replace}, {"submit", step.submit}, {"key", step.key}, {"modifiers", QJsonArray::fromStringList(step.modifiers)},
            {"direction", step.direction}, {"amount", step.amount}, {"ms", step.ms}};
        next.insert("action", QStringList{"click", "type", "key", "scroll", "menu", "wait", "verify"}.value(int(step.kind)));
        steps.append(next);
    }
    if (steps.isEmpty())
        return finishError(QStringLiteral("This app hides its controls, so use its picture for this step."));
    const int before = m_completed, left = int(m_steps.size()) - m_stepIndex - int(steps.size());
    runAction(QStringLiteral("computer_batch"), {{"window_id", m_windowId}, {"steps", steps}}, [this, before, left](const QJsonObject &reply) {
        if (!reply["ok"].toBool())
            return finishError(replyError(reply, QStringLiteral("The steps stopped.")), false, reply["uncertain"].toBool());
        auto answer = reply;
        answer.insert("completed", before + reply["completed"].toInt());
        answer.insert("steps", m_steps.size());
        if (left && !answer.contains("stopped"))
            answer.insert("stopped", "The next step isn't possible from a picture. Do it on its own.");
        deliverReply(answer);
    });
}

void ComputerBatch::schedule(int delayMs, std::function<void()> cb) {
    m_timer.stop();
    m_timer.disconnect(this);
    const quint64 gen = m_generation;
    connect(&m_timer, &QTimer::timeout, this, [self = QPointer<ComputerBatch>(this), gen, cb = std::move(cb)]() mutable {
        if (!self || !self->m_active || self->m_generation != gen)
            return;
        cb();
    });
    m_timer.start(delayMs);
}

void ComputerBatch::run(const QJsonObject &args, std::function<void(QJsonObject)> reply) {
    if (m_active || m_actions.busy()) {
        if (reply)
            reply({{"error", QStringLiteral("Wait for the previous action.")}});
        return;
    }

    Plan plan;
    QString error;
    if (!parseArgs(args, plan, error)) {
        if (reply)
            reply({{"error", error}});
        return;
    }

    if (!checkPolicy(error, QStringLiteral("computer_read"))) {
        if (reply)
            reply({{"error", error}});
        return;
    }
    const auto policy = m_actions.policy();
    const auto tools = m_actions.tools();
    for (const auto &step : plan.steps) {
        const auto tool = requiredTool(step);
        if (!tools.contains(tool) || (step.kind == StepKind::Type && step.submit && !tools.contains(QStringLiteral("computer_key")))) {
            if (reply)
                reply({{"error", QStringLiteral("Required Computer Use action is unavailable for this request.")}});
            return;
        }
    }

    const auto initialTarget = plan.target.resolve(policy);
    if (initialTarget.isEmpty() || initialTarget.contains("error")) {
        if (reply)
            reply({{"error", initialTarget["error"].toString(plan.target.windowId.isEmpty()
                ? "Choose an active, allowed window." : "The requested window is unavailable or not allowed.")}});
        return;
    }
    const bool needsInitialFocus = !initialTarget.value(QStringLiteral("active")).toBool();
    if (needsInitialFocus && !tools.contains(QStringLiteral("computer_focus"))) {
        if (reply)
            reply({{"error", QStringLiteral("Required Computer Use action 'computer_focus' is unavailable.")}});
        return;
    }

    ++m_generation;
    clearState();
    m_active = true;
    m_reply = std::move(reply);
    m_steps = std::move(plan.steps);
    m_windowTarget = initialTarget;
    m_initialTarget = initialTarget;
    m_windowId = initialTarget.value(QStringLiteral("window_id")).toString();

    if (needsInitialFocus) {
        focusAndVerify(initialTarget, false);
        return;
    }
    if (m_actions.readsPicture(m_windowId))
        return runFromPicture();
    runNextStep();
}

void ComputerBatch::cancel() {
    if (!m_active)
        return;
    finishError(QStringLiteral("The request stopped."), /*cancelled=*/true);
}

void ComputerBatch::deliverReply(const QJsonObject &payload) {
    const bool hadStepInFlight = m_stepInFlight;
    ++m_generation;
    m_timer.stop();
    m_timer.disconnect(this);
    m_active = false;
    m_stepInFlight = false;
    auto reply = std::exchange(m_reply, {});
    clearState();
    if (hadStepInFlight && m_actions.busy())
        m_actions.cancel();
    if (reply)
        reply(payload);
}

void ComputerBatch::finishError(const QString &message, bool cancelled, bool uncertain) {
    QString errorText = message;
    if (m_completed > 0 || uncertain) {
        const auto stepLabel = (m_stepIndex >= 0 && m_stepIndex < m_steps.size())
            ? QStringLiteral(" at step %1 (%2)").arg(m_stepIndex).arg(m_steps.at(m_stepIndex).actionName)
            : QString{};
        errorText = QStringLiteral("Completed %1 of %2 steps; stopped%3: %4 Do not repeat completed steps.")
            .arg(m_completed)
            .arg(m_steps.size())
            .arg(stepLabel, message);
    }

    QJsonObject payload{
        {QStringLiteral("error"), errorText},
        {QStringLiteral("completed"), m_completed},
        {QStringLiteral("step_error"), message},
        {QStringLiteral("verified"), m_verified},
        {QStringLiteral("outcomes"), m_outcomes},
    };
    if (m_stepIndex >= 0 && m_stepIndex < m_steps.size())
        payload.insert(QStringLiteral("failed_step"), m_stepIndex);
    if (!m_windowTarget.isEmpty())
        payload.insert(QStringLiteral("window"), ComputerUse::summary(m_windowTarget));
    if (cancelled || message == QStringLiteral("The request stopped."))
        payload.insert(QStringLiteral("cancelled"), true);
    if (uncertain)
        payload.insert(QStringLiteral("uncertain"), true);
    deliverReply(payload);
}

void ComputerBatch::finishRecovery(const QString &message, const QJsonObject &readReply, bool uncertain) {
    auto finalize = [this, message, uncertain](const QJsonObject &liveRead) {
        QJsonObject payload{
            {QStringLiteral("status"), QStringLiteral("needs_recovery")},
            {QStringLiteral("completed"), m_completed},
            {QStringLiteral("failed_step"), m_stepIndex},
            {QStringLiteral("step_error"), message},
            {QStringLiteral("verified"), m_verified},
            {QStringLiteral("outcomes"), m_outcomes},
            {QStringLiteral("hint"), QStringLiteral("Inspect the live state. Do not repeat completed steps or any input whose effect is uncertain.")},
        };
        if (!m_windowTarget.isEmpty())
            payload.insert(QStringLiteral("window"), ComputerUse::summary(m_windowTarget));
        if (openedPage())
            payload.insert("hint", kOpenedPageHint + QStringLiteral(" Do not repeat completed steps or any input whose effect is uncertain."));
        if (uncertain)
            payload.insert(QStringLiteral("uncertain"), true);
        attachReadFields(payload, liveRead);
        deliverReply(payload);
    };

    if (!readReply.isEmpty() && readReply.value(QStringLiteral("ok")).toBool()) {
        finalize(readReply);
        return;
    }

    QString err;
    if (!ensureWindowReady(err, /*requireSameTitle=*/false) || !checkPolicy(err, QStringLiteral("computer_read"))) {
        finalize({});
        return;
    }
    runAction(QStringLiteral("computer_read"),
        {{QStringLiteral("window_id"), m_windowId}, {QStringLiteral("max_controls"), kMaxReadControls}},
        [finalize](const QJsonObject &reply) { finalize(reply); });
}

bool ComputerBatch::openedPage() const {
    return WindowDriver::sameWindow(m_initialTarget, m_windowTarget, /*requireSameTitle=*/false)
        && !WindowDriver::sameWindow(m_initialTarget, m_windowTarget, /*requireSameTitle=*/true);
}

void ComputerBatch::finishWindowChanged(const QString &message, bool uncertain) {
    QString err;
    if (ensureWindowReady(err, /*requireSameTitle=*/false))
        return finishRecovery(message, {}, uncertain);
    finishError(message, /*cancelled=*/false, uncertain);
}

// Suggestions are looked up as you type, so read until they arrive and stop changing.
void ComputerBatch::readSuggestions(const QString &previous, bool arrived, int reads) {
    QString err;
    if (!ensureWindowReady(err, /*requireSameTitle=*/false))
        return finishSuccess();
    runAction(QStringLiteral("computer_read"), {{"window_id", m_windowId}, {"max_controls", kMaxReadControls}},
        [this, previous, arrived, reads](const QJsonObject &reply) {
            const auto snapshot = reply["snapshot"].toString();
            const bool changed = !previous.isEmpty() && snapshot != previous;
            if (reply["ok"].toBool())
                m_cachedRead = reply;
            if (!reply["ok"].toBool() || reads <= 1 || (arrived && !changed))
                return finishSuccess();
            schedule(150, [this, snapshot, next = arrived || changed, reads] { readSuggestions(snapshot, next, reads - 1); });
        });
}

void ComputerBatch::finishSuccess() {
    auto finalize = [this](const QJsonObject &liveRead, const QString &readErr) {
        QJsonObject payload{
            {QStringLiteral("ok"), true},
            {QStringLiteral("status"), QStringLiteral("completed")},
            {QStringLiteral("completed"), m_completed},
            {QStringLiteral("outcomes"), m_outcomes},
        };
        if (!m_windowTarget.isEmpty())
            payload.insert(QStringLiteral("window"), ComputerUse::summary(m_windowTarget));
        if (!m_verified.isEmpty())
            payload.insert(QStringLiteral("verified"), m_verified);
        if (!m_unproven.isEmpty())
            payload.insert("verification_warning", m_unproven);
        if (m_choosing)
            payload.insert("hint", "If this field offers suggestions, typing hasn't chosen one yet. Click the right one from this result. "
                                   "Don't type it again or press Return to choose.");
        else if (openedPage())
            payload.insert("hint", kOpenedPageHint);
        attachReadFields(payload, liveRead);
        if (!readErr.isEmpty())
            payload.insert(QStringLiteral("read_error"), readErr);
        deliverReply(payload);
    };

    if (!m_cachedRead.isEmpty() && m_cachedRead.value(QStringLiteral("ok")).toBool()) {
        finalize(m_cachedRead, {});
        return;
    }

    QString err;
    if (!ensureWindowReady(err, /*requireSameTitle=*/false) || !checkPolicy(err, QStringLiteral("computer_read"))) {
        finalize({}, err);
        return;
    }
    runAction(QStringLiteral("computer_read"),
        {{QStringLiteral("window_id"), m_windowId}, {QStringLiteral("max_controls"), kMaxReadControls}},
        [finalize](const QJsonObject &reply) {
            if (reply.value(QStringLiteral("ok")).toBool())
                finalize(reply, {});
            else
                finalize({}, replyError(reply, QStringLiteral("Post-batch read failed.")));
        });
}

void ComputerBatch::completeStep(const QJsonObject &outcome) {
    QJsonObject entry = outcome;
    entry.insert(QStringLiteral("step"), m_stepIndex);
    entry.insert(QStringLiteral("ok"), true);
    m_outcomes.append(entry);
    ++m_completed;
    ++m_stepIndex;
    runNextStep();
}

void ComputerBatch::runNextStep() {
    if (!m_active)
        return;
    if (m_stepIndex >= m_steps.size())
        return m_choosing ? readSuggestions({}, false, 6) : finishSuccess();

    const Step step = m_steps.at(m_stepIndex);
    QString err;
    if (!checkPolicy(err, requiredTool(step)))
        return finishError(err);
    if (step.kind != StepKind::Focus && !ensureWindowReady(err, /*requireSameTitle=*/false))
        return finishError(err);
    if (step.kind != StepKind::Verify)
        m_lastTypedControlId.clear();
    if (step.kind != StepKind::Verify && step.kind != StepKind::Wait)
        m_choosing = false;

    switch (step.kind) {
    case StepKind::Click:
        return runClickStep(step);
    case StepKind::Type:
        return runTypeStep(step);
    case StepKind::Key:
        return runKeyStep(step);
    case StepKind::Scroll:
        return runScrollStep(step);
    case StepKind::Menu:
        return runMenuStep(step);
    case StepKind::Wait:
        return runWaitStep(step);
    case StepKind::Verify:
        return runVerifyStep(step);
    case StepKind::Focus:
        return runFocusStep(step);
    }
}

void ComputerBatch::focusAndVerify(const QJsonObject &expectedTarget, bool isStep) {
    const auto windowId = expectedTarget["window_id"].toString();
    const auto args = windowId.isEmpty() ? QJsonObject{{"app", expectedTarget["desktopId"]}}
                                         : QJsonObject{{"window_id", windowId}};
    runAction("computer_focus", args,
        [this, windowId, expectedTarget, isStep](const QJsonObject &reply) {
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return finishError(replyError(reply, QStringLiteral("Could not focus the target window.")));
            if (windowId.isEmpty() && (reply["status"] != "launched" || reply["app_id"] != expectedTarget["desktopId"]))
                return finishError("The app changed during launch. Check the open windows before continuing.");
            waitForFocusActive(windowId, expectedTarget, isStep, {0, 60, 120, 200, 300, 600, 900}, 0);
        });
}

void ComputerBatch::waitForFocusActive(const QString &windowId, const QJsonObject &expectedTarget, bool isStep,
                                       const QVector<int> &delays, int attempt) {
    auto check = [this, windowId, expectedTarget, isStep, delays, attempt]() {
        QString err;
        if (!checkPolicy(err))
            return finishError(err);
        const auto live = windowId.isEmpty()
            ? AppFocus::resolve(m_actions.policy(), {{"app", expectedTarget["desktopId"]}})
            : ComputerUse::target(m_actions.policy(), windowId);
        const bool matched = windowId.isEmpty()
            ? live["desktopId"] == expectedTarget["desktopId"] && live["executable"] == expectedTarget["executable"]
            : WindowDriver::sameWindow(expectedTarget, live, false);
        if (matched && live["active"].toBool() && !live["window_id"].toString().isEmpty()) {
            m_windowTarget = live;
            m_windowId = live.value(QStringLiteral("window_id")).toString();
            m_cachedRead = {};
            m_lastTypedControlId.clear();
            if (isStep) {
                completeStep({{QStringLiteral("action"), QStringLiteral("focus")},
                              {QStringLiteral("window_id"), m_windowId}});
            } else {
                runNextStep();
            }
            return;
        }
        if (attempt + 1 >= delays.size())
            return finishError(QStringLiteral("Could not verify that the target window became active."));
        waitForFocusActive(windowId, expectedTarget, isStep, delays, attempt + 1);
    };

    const int delay = (attempt < delays.size()) ? delays.at(attempt) : 0;
    if (delay <= 0)
        check();
    else
        schedule(delay, std::move(check));
}

void ComputerBatch::runClickStep(const Step &step) {
    resolveClickTarget(step, /*filteredFallback=*/false, /*attempt=*/0);
}

void ComputerBatch::resolveClickTarget(const Step &step, bool filteredFallback, int attempt) {
    QJsonObject readArgs{
        {QStringLiteral("window_id"), m_windowId},
        {QStringLiteral("max_controls"), kMaxReadControls},
    };
    if (filteredFallback) {
        const auto filter = buildReadFilterQuery(step.query);
        if (filter.isEmpty())
            return finishRecovery(QStringLiteral("Couldn't find a unique match for “%1”.").arg(step.query));
        readArgs.insert(QStringLiteral("query"), filter);
    }

    runAction(QStringLiteral("computer_read"), readArgs, [this, step, filteredFallback, attempt](const QJsonObject &reply) {
        if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
            return finishError(replyError(reply, QStringLiteral("Could not read the active window.")));
        QString err;
        if (!ensureWindowReady(err, /*requireSameTitle=*/false))
            return finishError(err);
        const auto expectedTarget = m_windowTarget;
        const auto liveSnapshot = reply.value(QStringLiteral("snapshot")).toString();
        const auto controls = reply.value(QStringLiteral("controls")).toArray();

        QJsonObject control;
        if (!step.controlId.isEmpty() || step.element >= 0) {
            if (liveSnapshot != step.snapshot)
                return finishRecovery(QStringLiteral("Window state changed since snapshot. Read the window again."), reply);
            if (step.element >= 0) {
                if (step.element >= controls.size())
                    return finishRecovery(QStringLiteral("Control index is out of range for the current snapshot."), reply);
                control = controls.at(step.element).toObject();
            } else {
                int matches = 0;
                for (const QJsonValue item : controls) {
                    const auto c = item.toObject();
                    if (c.value(QStringLiteral("id")).toString() == step.controlId) {
                        control = c;
                        ++matches;
                    }
                }
                if (matches != 1)
                    return finishRecovery(QStringLiteral("Control no longer exists or changed. Read the window again."), reply);
            }
            if (!isClickableControl(control))
                return finishRecovery(QStringLiteral("Target control is not enabled and clickable."), reply);
            if (step.hasExpectedName && control.value(QStringLiteral("name")).toString() != step.expectedName)
                return finishRecovery(QStringLiteral("Control name changed since snapshot."), reply);
            if (step.hasExpectedRole && control.value(QStringLiteral("role")).toString() != step.expectedRole)
                return finishRecovery(QStringLiteral("Control role changed since snapshot."), reply);
        } else {
            const auto status = findControlByQuery(controls, step.query, /*textInputOnly=*/false, {}, control);
            if (status == MatchStatus::Ambiguous)
                return finishRecovery(QStringLiteral("Multiple controls match “%1”. Read the window and use id with snapshot.").arg(step.query),
                                      filteredFallback ? QJsonObject{} : reply);
            if (status == MatchStatus::NotFound) {
                if (reply.value(QStringLiteral("truncated")).toBool() && !filteredFallback)
                    return resolveClickTarget(step, /*filteredFallback=*/true, attempt);
                if (m_completed > 0 && attempt < 2) {
                    return schedule(attempt == 0 ? 80 : 160, [this, step, attempt] {
                        QString pollErr;
                        if (!ensureWindowReady(pollErr, /*requireSameTitle=*/false))
                            return finishError(pollErr);
                        resolveClickTarget(step, /*filteredFallback=*/false, attempt + 1);
                    });
                }
                return finishRecovery(QStringLiteral("Couldn't find a unique match for “%1”.").arg(step.query),
                                      filteredFallback ? QJsonObject{} : reply);
            }
        }

        if (!ensureWindowReady(err, /*requireSameTitle=*/true)
            || !WindowDriver::sameWindow(expectedTarget, m_windowTarget, /*requireSameTitle=*/true))
            return finishWindowChanged(QStringLiteral("The active window changed before clicking."));

        const auto controlId = control.value(QStringLiteral("id")).toString();
        QJsonObject clickArgs{
            {QStringLiteral("window_id"), m_windowId},
            {QStringLiteral("id"), controlId},
            {QStringLiteral("expected_name"), control.value(QStringLiteral("name")).toString()},
            {QStringLiteral("expected_role"), control.value(QStringLiteral("role")).toString()},
        };
        if (!liveSnapshot.isEmpty())
            clickArgs.insert(QStringLiteral("snapshot"), liveSnapshot);

        runAction(QStringLiteral("computer_click"), clickArgs, [this, controlId](const QJsonObject &clickReply) {
            m_cachedRead = {};
            if (clickReply.contains(QStringLiteral("error")) || !clickReply.value(QStringLiteral("ok")).toBool())
                return finishError(replyError(clickReply, QStringLiteral("Could not click the control.")));
            completeStep({{QStringLiteral("action"), QStringLiteral("click")}, {QStringLiteral("id"), controlId}});
        });
    });
}

void ComputerBatch::runTypeStep(const Step &step) {
    resolveTypeTarget(step, /*filteredFallback=*/false, /*attempt=*/0);
}

void ComputerBatch::resolveTypeTarget(const Step &step, bool filteredFallback, int attempt) {
    QJsonObject readArgs{
        {QStringLiteral("window_id"), m_windowId},
        {QStringLiteral("max_controls"), kMaxReadControls},
    };
    if (filteredFallback) {
        const auto filter = buildReadFilterQuery(step.query);
        if (filter.isEmpty())
            return finishRecovery(QStringLiteral("Couldn't find a safe editable field matching “%1”.").arg(step.query));
        readArgs.insert(QStringLiteral("query"), filter);
    }

    runAction(QStringLiteral("computer_read"), readArgs, [this, step, filteredFallback, attempt](const QJsonObject &reply) {
        if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
            return finishError(replyError(reply, QStringLiteral("Could not read the active window.")));
        QString err;
        if (!ensureWindowReady(err, /*requireSameTitle=*/false))
            return finishError(err);
        const auto expectedTarget = m_windowTarget;
        const auto liveSnapshot = reply.value(QStringLiteral("snapshot")).toString();
        const auto controls = reply.value(QStringLiteral("controls")).toArray();

        QJsonObject control;
        if (!step.controlId.isEmpty() || step.element >= 0) {
            if (liveSnapshot != step.snapshot)
                return finishRecovery(QStringLiteral("Window state changed since snapshot. Read the window again."), reply);
            if (step.element >= 0) {
                if (step.element >= controls.size())
                    return finishRecovery(QStringLiteral("Control index is out of range for the current snapshot."), reply);
                control = controls.at(step.element).toObject();
            } else {
                int matches = 0;
                for (const QJsonValue item : controls) {
                    const auto c = item.toObject();
                    if (c.value(QStringLiteral("id")).toString() == step.controlId) {
                        control = c;
                        ++matches;
                    }
                }
                if (matches != 1)
                    return finishRecovery(QStringLiteral("Control no longer exists or changed. Read the window again."), reply);
            }
            if (!isSafeEditableControl(control))
                return finishRecovery(QStringLiteral("Target control is not a verified safe editable text field."), reply);
            if (step.hasExpectedName && control.value(QStringLiteral("name")).toString() != step.expectedName)
                return finishRecovery(QStringLiteral("Control name changed since snapshot."), reply);
            if (step.hasExpectedRole && control.value(QStringLiteral("role")).toString() != step.expectedRole)
                return finishRecovery(QStringLiteral("Control role changed since snapshot."), reply);
        } else if (!step.query.isEmpty()) {
            const auto status = findControlByQuery(controls, step.query, /*textInputOnly=*/true, {}, control);
            if (status == MatchStatus::Ambiguous)
                return finishRecovery(QStringLiteral("Multiple editable fields match “%1”. Read the window and use id with snapshot.").arg(step.query),
                                      filteredFallback ? QJsonObject{} : reply);
            if (status == MatchStatus::NotFound) {
                if (reply.value(QStringLiteral("truncated")).toBool() && !filteredFallback)
                    return resolveTypeTarget(step, /*filteredFallback=*/true, attempt);
                if (m_completed > 0 && attempt < 2) {
                    return schedule(attempt == 0 ? 80 : 160, [this, step, attempt] {
                        QString pollErr;
                        if (!ensureWindowReady(pollErr, /*requireSameTitle=*/false))
                            return finishError(pollErr);
                        resolveTypeTarget(step, /*filteredFallback=*/false, attempt + 1);
                    });
                }
                return finishRecovery(QStringLiteral("Couldn't find a safe editable field matching “%1”.").arg(step.query),
                                      filteredFallback ? QJsonObject{} : reply);
            }
        } else {
            if (!step.snapshot.isEmpty() && liveSnapshot != step.snapshot)
                return finishRecovery(QStringLiteral("Window state changed since snapshot. Read the window again."), reply);
            QVector<QJsonObject> editables;
            for (const QJsonValue item : controls) {
                const auto c = item.toObject();
                if (isSafeEditableControl(c))
                    editables.append(c);
            }
            if (editables.isEmpty())
                return finishRecovery(QStringLiteral("No safe editable text field was found."), reply);
            if (editables.size() > 1) {
                const auto focused = reply.value(QStringLiteral("focused")).toObject();
                if (focused.value(QStringLiteral("editable")).toBool()) {
                    const auto focusedId = focused.value(QStringLiteral("id")).toString();
                    QVector<QJsonObject> matched;
                    for (const auto &c : editables) {
                        if (c.value(QStringLiteral("id")).toString() == focusedId && c.value(QStringLiteral("focused")).toBool())
                            matched.append(c);
                    }
                    editables = matched;
                }
                if (editables.size() != 1)
                    return finishRecovery(QStringLiteral("Multiple editable fields are visible. Specify query, id, or element."), reply);
            } else if (reply.value(QStringLiteral("truncated")).toBool() && !editables.first().value(QStringLiteral("focused")).toBool()) {
                return finishRecovery(QStringLiteral("Could not confirm a unique editable field. Specify query, id, or element."), reply);
            }
            control = editables.first();
        }

        if (!control.value(QStringLiteral("multiline")).toBool()
            && (step.text.contains(QLatin1Char('\n')) || step.text.contains(QLatin1Char('\t')))) {
            return finishRecovery(QStringLiteral("Multi-line text cannot be typed into a single-line field."), reply);
        }
        const bool isEmpty = control.value(QStringLiteral("empty")).toBool();
        if (step.submit && !step.replace && !isEmpty)
            return finishRecovery(QStringLiteral("The text field is not empty; nothing was typed or submitted."), reply);
        if (step.replace && !isEmpty && !step.hasExpectedText)
            return finishRecovery(QStringLiteral("replace requires expected_text when the field is non-empty."), reply);

        m_typed = {step.text.trimmed(), control, m_windowTarget};
        m_choosing = !step.submit && (control["role"] == "combo box" || control.contains("expanded"));
        if (m_choosing && !step.replace && control["value"].toString() == step.text) {
            m_lastTypedControlId = control["id"].toString();
            m_cachedRead = {};
            return completeStep({{"action", "type"}, {"id", m_lastTypedControlId}});
        }

        executeType(step, control, liveSnapshot, expectedTarget);
    });
}

void ComputerBatch::executeType(const Step &step, const QJsonObject &control, const QString &snapshot,
                                const QJsonObject &expectedTarget) {
    QString err;
    if (!ensureWindowReady(err, /*requireSameTitle=*/true)
        || !WindowDriver::sameWindow(expectedTarget, m_windowTarget, /*requireSameTitle=*/true))
        return finishWindowChanged(QStringLiteral("The active window changed before typing."));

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
    if (step.replace)
        typeArgs.insert(QStringLiteral("replace"), true);
    if (step.hasExpectedText)
        typeArgs.insert(QStringLiteral("expected_text"), step.expectedText);
    if (step.hasExpectedLength)
        typeArgs.insert(QStringLiteral("expected_length"), step.expectedLength);
    if (step.hasExpectedCaret)
        typeArgs.insert(QStringLiteral("expected_caret"), step.expectedCaret);

    runAction(QStringLiteral("computer_type"), typeArgs,
        [this, step, controlId, expectedName, expectedRole, expectedTarget](const QJsonObject &reply) {
            m_cachedRead = {};
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return finishError(replyError(reply, QStringLiteral("Could not type into the text field.")));
            if (!step.submit) {
                m_lastTypedControlId = controlId;
                completeStep({{QStringLiteral("action"), QStringLiteral("type")}, {QStringLiteral("id"), controlId}});
                return;
            }
            verifyTypedAndSubmit(step, controlId, expectedName, expectedRole, expectedTarget);
        });
}

void ComputerBatch::verifyTypedAndSubmit(const Step &step, const QString &controlId, const QString &expectedName,
                                         const QString &expectedRole, const QJsonObject &expectedTarget) {
    QString err;
    if (!ensureWindowReady(err, /*requireSameTitle=*/true)
        || !WindowDriver::sameWindow(expectedTarget, m_windowTarget, /*requireSameTitle=*/true)) {
        return finishWindowChanged(QStringLiteral("Typed text into the field, but did not press Return because the window changed."),
                                   /*uncertain=*/true);
    }

    runAction(QStringLiteral("computer_read"),
        LocalWorkflow::verificationRead(m_windowId, controlId),
        [this, step, controlId, expectedName, expectedRole, expectedTarget](const QJsonObject &readReply) {
            if (readReply.contains(QStringLiteral("error")) || !readReply.value(QStringLiteral("ok")).toBool()) {
                return finishError(QStringLiteral("Typed text into the field, but could not verify it before pressing Return: %1")
                                       .arg(replyError(readReply, QStringLiteral("Read failed."))),
                                   /*cancelled=*/false, /*uncertain=*/true);
            }

            QString winErr;
            if (!ensureWindowReady(winErr, /*requireSameTitle=*/true)
                || !WindowDriver::sameWindow(expectedTarget, m_windowTarget, /*requireSameTitle=*/true)) {
                return finishWindowChanged(QStringLiteral("Typed text into the field, but the window changed before pressing Return."),
                                           /*uncertain=*/true);
            }

            const auto focusedVal = readReply.value(QStringLiteral("focused"));
            const auto focusedObj = focusedVal.toObject();
            const bool focusedMatches = focusedVal.isObject()
                && focusedObj.value(QStringLiteral("id")).toString() == controlId
                && focusedObj.value(QStringLiteral("editable")).toBool();

            QVector<QJsonObject> matches;
            for (const QJsonValue item : readReply.value(QStringLiteral("controls")).toArray()) {
                const auto c = item.toObject();
                if (c.value(QStringLiteral("id")).toString() == controlId)
                    matches.append(c);
            }

            bool exactVerified = false;
            if (matches.size() == 1 && !readReply.value(QStringLiteral("truncated")).toBool()) {
                const auto c = matches.first();
                exactVerified = focusedMatches
                    && c.value(QStringLiteral("editable")).toBool()
                    && c.value(QStringLiteral("focused")).toBool()
                    && c.value(QStringLiteral("name")).toString() == expectedName
                    && c.value(QStringLiteral("role")).toString() == expectedRole
                    && c.value(QStringLiteral("value")).isString()
                    && c.value(QStringLiteral("value")).toString() == step.text;
            }

            if (!exactVerified) {
                return finishRecovery(
                    QStringLiteral("Typed text into the field, but did not press Return because the exact text in the same focused editable field could not be verified."),
                    readReply, /*uncertain=*/true);
            }

            QString preKeyErr;
            if (!ensureWindowReady(preKeyErr, /*requireSameTitle=*/true)
                || !WindowDriver::sameWindow(expectedTarget, m_windowTarget, /*requireSameTitle=*/true)) {
                return finishWindowChanged(QStringLiteral("Typed and verified text, but the window changed before pressing Return."),
                                           /*uncertain=*/true);
            }

            runAction(QStringLiteral("computer_key"),
                {{QStringLiteral("window_id"), m_windowId}, {QStringLiteral("key"), QStringLiteral("return")}},
                [this, controlId](const QJsonObject &keyReply) {
                    m_cachedRead = {};
                    if (keyReply.contains(QStringLiteral("error")) || !keyReply.value(QStringLiteral("ok")).toBool()) {
                        return finishError(QStringLiteral("Typed and verified text, but pressing Return failed: %1")
                                               .arg(replyError(keyReply, QStringLiteral("Return key was not delivered."))),
                                           /*cancelled=*/false, /*uncertain=*/true);
                    }
                    m_lastTypedControlId.clear();
                    m_typed.submitted = true;
                    completeStep({{QStringLiteral("action"), QStringLiteral("type")},
                                  {QStringLiteral("id"), controlId},
                                  {QStringLiteral("submitted"), true}});
                });
        });
}

void ComputerBatch::runKeyStep(const Step &step) {
    QJsonObject keyArgs{
        {QStringLiteral("window_id"), m_windowId},
        {QStringLiteral("key"), step.key},
    };
    if (!step.modifiers.isEmpty())
        keyArgs.insert(QStringLiteral("modifiers"), QJsonArray::fromStringList(step.modifiers));

    runAction(QStringLiteral("computer_key"), keyArgs, [this, step](const QJsonObject &reply) {
        m_cachedRead = {};
        if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
            return finishError(replyError(reply, QStringLiteral("Could not send key input.")));
        if (step.modifiers.isEmpty() && (step.key == "return" || step.key == "enter"))
            m_typed.submitted = true;
        QJsonObject out{{QStringLiteral("action"), QStringLiteral("key")}, {QStringLiteral("key"), step.key}};
        if (!step.modifiers.isEmpty())
            out.insert(QStringLiteral("modifiers"), QJsonArray::fromStringList(step.modifiers));
        completeStep(out);
    });
}

void ComputerBatch::runScrollStep(const Step &step) {
    if (step.controlId.isEmpty() && step.element < 0 && step.query.isEmpty()) {
        runAction(QStringLiteral("computer_scroll"),
            {{QStringLiteral("window_id"), m_windowId},
             {QStringLiteral("direction"), step.direction},
             {QStringLiteral("amount"), step.amount}},
            [this, step](const QJsonObject &reply) {
                m_cachedRead = {};
                if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                    return finishError(replyError(reply, QStringLiteral("Could not scroll the window.")));
                completeStep({{QStringLiteral("action"), QStringLiteral("scroll")},
                              {QStringLiteral("direction"), step.direction},
                              {QStringLiteral("amount"), step.amount}});
            });
        return;
    }
    resolveScrollTarget(step, /*filteredFallback=*/false);
}

void ComputerBatch::resolveScrollTarget(const Step &step, bool filteredFallback) {
    QJsonObject readArgs{
        {QStringLiteral("window_id"), m_windowId},
        {QStringLiteral("max_controls"), kMaxReadControls},
    };
    if (filteredFallback) {
        const auto filter = buildReadFilterQuery(step.query);
        if (filter.isEmpty())
            return finishRecovery(QStringLiteral("Couldn't find a scrollable control matching “%1”.").arg(step.query));
        readArgs.insert(QStringLiteral("query"), filter);
    }

    runAction(QStringLiteral("computer_read"), readArgs, [this, step, filteredFallback](const QJsonObject &reply) {
        if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
            return finishError(replyError(reply, QStringLiteral("Could not read the active window.")));
        QString err;
        if (!ensureWindowReady(err, /*requireSameTitle=*/false))
            return finishError(err);
        const auto expectedTarget = m_windowTarget;
        const auto liveSnapshot = reply.value(QStringLiteral("snapshot")).toString();
        const auto controls = reply.value(QStringLiteral("controls")).toArray();

        QJsonObject control;
        if (!step.controlId.isEmpty() || step.element >= 0) {
            if (liveSnapshot != step.snapshot)
                return finishRecovery(QStringLiteral("Window state changed since snapshot. Read the window again."), reply);
            if (step.element >= 0) {
                if (step.element >= controls.size())
                    return finishRecovery(QStringLiteral("Control index is out of range for the current snapshot."), reply);
                control = controls.at(step.element).toObject();
            } else {
                int matches = 0;
                for (const QJsonValue item : controls) {
                    const auto c = item.toObject();
                    if (c.value(QStringLiteral("id")).toString() == step.controlId) {
                        control = c;
                        ++matches;
                    }
                }
                if (matches != 1)
                    return finishRecovery(QStringLiteral("Control no longer exists or changed. Read the window again."), reply);
            }
            if (!isScrollableControl(control, step.direction))
                return finishRecovery(QStringLiteral("Target control is not scrollable."), reply);
            if (step.hasExpectedName && control.value(QStringLiteral("name")).toString() != step.expectedName)
                return finishRecovery(QStringLiteral("Control name changed since snapshot."), reply);
            if (step.hasExpectedRole && control.value(QStringLiteral("role")).toString() != step.expectedRole)
                return finishRecovery(QStringLiteral("Control role changed since snapshot."), reply);
        } else {
            const auto status = findControlByQuery(controls, step.query, /*textInputOnly=*/false, step.direction, control);
            if (status == MatchStatus::Ambiguous)
                return finishRecovery(QStringLiteral("Multiple scrollable controls match “%1”.").arg(step.query),
                                      filteredFallback ? QJsonObject{} : reply);
            if (status == MatchStatus::NotFound) {
                if (reply.value(QStringLiteral("truncated")).toBool() && !filteredFallback)
                    return resolveScrollTarget(step, /*filteredFallback=*/true);
                return finishRecovery(QStringLiteral("Couldn't find a scrollable control matching “%1”.").arg(step.query),
                                      filteredFallback ? QJsonObject{} : reply);
            }
        }

        if (!ensureWindowReady(err, /*requireSameTitle=*/true)
            || !WindowDriver::sameWindow(expectedTarget, m_windowTarget, /*requireSameTitle=*/true))
            return finishWindowChanged(QStringLiteral("The active window changed before scrolling."));

        const auto controlId = control.value(QStringLiteral("id")).toString();
        QJsonObject scrollArgs{
            {QStringLiteral("window_id"), m_windowId},
            {QStringLiteral("id"), controlId},
            {QStringLiteral("expected_name"), control.value(QStringLiteral("name")).toString()},
            {QStringLiteral("expected_role"), control.value(QStringLiteral("role")).toString()},
            {QStringLiteral("direction"), step.direction},
            {QStringLiteral("amount"), step.amount},
        };
        if (!liveSnapshot.isEmpty())
            scrollArgs.insert(QStringLiteral("snapshot"), liveSnapshot);

        runAction(QStringLiteral("computer_scroll"), scrollArgs, [this, step, controlId](const QJsonObject &scrollReply) {
            m_cachedRead = {};
            if (scrollReply.contains(QStringLiteral("error")) || !scrollReply.value(QStringLiteral("ok")).toBool())
                return finishError(replyError(scrollReply, QStringLiteral("Could not scroll the control.")));
            completeStep({{QStringLiteral("action"), QStringLiteral("scroll")},
                          {QStringLiteral("id"), controlId},
                          {QStringLiteral("direction"), step.direction},
                          {QStringLiteral("amount"), step.amount}});
        });
    });
}

void ComputerBatch::runMenuStep(const Step &step) {
    runAction(QStringLiteral("computer_menu"),
        {{QStringLiteral("window_id"), m_windowId},
         {QStringLiteral("path"), QJsonArray::fromStringList(step.path)}},
        [this, step](const QJsonObject &reply) {
            m_cachedRead = {};
            if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("ok")).toBool())
                return finishError(replyError(reply, QStringLiteral("Could not invoke the menu item.")));
            completeStep({{QStringLiteral("action"), QStringLiteral("menu")},
                          {QStringLiteral("path"), QJsonArray::fromStringList(step.path)}});
        });
}

void ComputerBatch::runWaitStep(const Step &step) {
    m_cachedRead = {};
    auto wait = [this, step] {
        schedule(step.ms, [this, step] {
            QString err;
            if (!ensureWindowReady(err, /*requireSameTitle=*/false))
                return finishError(err);
            completeStep({{"action", "wait"}, {"ms", step.ms}});
        });
    };
    if (!m_actions.drive([this, wait, generation = m_generation] {
            if (m_active && generation == m_generation)
                wait();
        }))
        finishError("Could not watch for input.");
}

void ComputerBatch::runVerifyStep(const Step &step) {
    pollVerify(step, {0, 60, 120, 240}, 0);
}

void ComputerBatch::pollVerify(const Step &step, const QVector<int> &delays, int attempt, bool editorsOnly) {
    auto probe = [this, step, delays, attempt, editorsOnly]() {
        QString err;
        if (!ensureWindowReady(err, /*requireSameTitle=*/false))
            return finishError(err);
        runAction(QStringLiteral("computer_read"),
            LocalWorkflow::verificationRead(m_windowId, m_lastTypedControlId, editorsOnly),
            [this, step, delays, attempt, editorsOnly](const QJsonObject &readReply) {
                if (readReply.contains(QStringLiteral("error")) || !readReply.value(QStringLiteral("ok")).toBool())
                    return finishError(replyError(readReply, QStringLiteral("Could not read the active window for verification.")));
                QString winErr;
                if (!ensureWindowReady(winErr, /*requireSameTitle=*/false))
                    return finishError(winErr);
                const bool renamed = !WindowDriver::sameWindow(m_typed.window, m_windowTarget, /*requireSameTitle=*/true);
                std::function<bool(const QJsonObject &)> echoes;
                if (m_lastTypedControlId.isEmpty() && !m_typed.text.isEmpty() && step.text.trimmed() == m_typed.text
                    && WindowDriver::sameWindow(m_typed.window, m_windowTarget, /*requireSameTitle=*/false) && (m_typed.submitted || renamed)) {
                    echoes = [this, renamed](const QJsonObject &control) {
                        return control["editable"].toBool()
                            && (renamed || (control["role"] == m_typed.field["role"] && control["name"] == m_typed.field["name"]));
                    };
                }
                if (LocalWorkflow::hasExpectedOutput(readReply, step.text, m_lastTypedControlId, step.query, echoes)) {
                    m_verified.append(m_stepIndex);
                    m_cachedRead = readReply;
                    completeStep({{QStringLiteral("action"), QStringLiteral("verify")}, {QStringLiteral("text"), step.text}});
                    return;
                }
                if (!editorsOnly && m_lastTypedControlId.isEmpty() && readReply["truncated"].toBool())
                    return pollVerify(step, delays, attempt, true);
                if (attempt + 1 >= delays.size()) {
                    if (!echoes || !LocalWorkflow::hasExpectedOutput(readReply, step.text, {}, step.query))
                        return finishRecovery(QStringLiteral("Expected value not confirmed. No later steps ran."), readReply);
                    m_unproven = QStringLiteral("“%1” is only in the field it was typed into, which doesn't show what was chosen, found or sent. "
                                                "Compare the names, codes and dates in the results with what was asked. If any differ, the app chose "
                                                "something else: don't report these results, choose again.").arg(step.text.trimmed());
                    if (m_stepIndex + 1 < m_steps.size())
                        return finishRecovery(m_unproven, editorsOnly ? QJsonObject{} : readReply);
                    m_cachedRead = editorsOnly ? QJsonObject{} : readReply;
                    return finishSuccess();
                }
                pollVerify(step, delays, attempt + 1);
            });
    };

    const int delay = (attempt < delays.size()) ? delays.at(attempt) : 0;
    if (editorsOnly || delay <= 0)
        probe();
    else
        schedule(delay, std::move(probe));
}

void ComputerBatch::runFocusStep(const Step &step) {
    QString err;
    if (!checkPolicy(err, QStringLiteral("computer_focus")))
        return finishError(err);
    const auto nextTarget = step.target.resolve(m_actions.policy());
    if (nextTarget.isEmpty() || nextTarget.contains("error"))
        return finishError(nextTarget["error"].toString("Target window is unavailable or not allowed."));
    focusAndVerify(nextTarget, true);
}
