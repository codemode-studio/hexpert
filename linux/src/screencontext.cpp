#include "screencontext.h"
#include "actions.h"
#include "apps.h"
#include "computeruse.h"
#include "windowdriver.h"
#include "settings.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <utility>

namespace {
constexpr int kMaxTitleChars = 160;
constexpr int kMaxScreenText = 600;
constexpr int kReadTimeoutMs = 3000;
constexpr qint64 kRefreshMs = 1200;
constexpr qint64 kContextTtlMs = 30000;

QString cleanText(const QString &raw) {
    QString cleaned;
    cleaned.reserve(raw.size());
    for (const QChar ch : raw)
        cleaned.append(ch.isNull() || ch.category() == QChar::Other_Control ? QLatin1Char(' ') : ch);
    return cleaned.simplified();
}

QString clampPrefix(const QString &text, int limit) {
    if (limit <= 0)
        return {};
    if (text.size() <= limit)
        return text;
    int end = limit;
    if (end > 0 && text.at(end - 1).isHighSurrogate())
        --end;
    return text.left(end).trimmed();
}

QString clampSuffix(const QString &text, int limit) {
    if (limit <= 0)
        return {};
    if (text.size() <= limit)
        return text;
    int start = text.size() - limit;
    if (start < text.size() && text.at(start).isLowSurrogate())
        ++start;
    return text.mid(start).trimmed();
}

const QRegularExpression titleSeparator(QStringLiteral(R"(\s+[—–|·-]\s+)"));

QString normalizedKey(const QString &raw) {
    const auto decomposed = raw.normalized(QString::NormalizationForm_D);
    QString out;
    out.reserve(decomposed.size());
    for (const QChar ch : decomposed) {
        if (ch.isSpace() || ch.category() == QChar::Mark_NonSpacing
            || ch.category() == QChar::Mark_SpacingCombining
            || ch.category() == QChar::Mark_Enclosing)
            continue;
        out.append(ch.toCaseFolded());
    }
    return out;
}

bool validActiveWindow(const QJsonObject &window) {
    return window[QStringLiteral("active")].toBool()
        && !window[QStringLiteral("window_id")].toString().isEmpty()
        && !window[QStringLiteral("address")].toString().isEmpty()
        && !window[QStringLiteral("class")].toString().isEmpty()
        && !window[QStringLiteral("executable")].toString().isEmpty()
        && window[QStringLiteral("pid")].toInteger() > 1
        && window[QStringLiteral("start_time")].toInteger() > 0;
}

bool sameWindow(const QJsonObject &a, const QJsonObject &b) {
    return validActiveWindow(a) && validActiveWindow(b) && WindowDriver::sameWindow(a, b);
}

QJsonObject activeTarget(const Apps &apps, const QJsonObject &policy) {
    QJsonObject active;
    for (const auto &candidate : apps.targets(policy)) {
        if (!candidate[QStringLiteral("active")].toBool())
            continue;
        if (!active.isEmpty())
            return {};
        active = candidate;
    }
    return active;
}

QString summarizeLines(const QStringList &rawLines) {
    QStringList lines;
    QSet<QString> seen;
    for (const auto &raw : rawLines) {
        const auto line = cleanText(raw);
        if (line.isEmpty())
            continue;
        const auto key = line.toCaseFolded();
        if (seen.contains(key))
            continue;
        seen.insert(key);
        lines.append(line);
    }
    if (lines.isEmpty())
        return {};
    const auto separator = QStringLiteral(" | ");
    const auto joined = lines.join(separator);
    if (joined.size() <= kMaxScreenText)
        return joined;
    const auto ellipsis = QStringLiteral(" … ");
    const int headBudget = std::max(80, (kMaxScreenText - static_cast<int>(ellipsis.size())) * 42 / 100);
    const int tailBudget = std::max(80, kMaxScreenText - static_cast<int>(ellipsis.size()) - headBudget);
    QStringList head;
    int headLen = 0;
    qsizetype headCount = 0;
    for (const auto &line : lines) {
        const int cost = static_cast<int>(line.size()) + (head.isEmpty() ? 0 : static_cast<int>(separator.size()));
        if (!head.isEmpty() && headLen + cost > headBudget)
            break;
        head.append(line);
        headLen += cost;
        ++headCount;
        if (headLen >= headBudget)
            break;
    }
    QStringList tail;
    int tailLen = 0;
    for (qsizetype i = lines.size() - 1; i >= headCount; --i) {
        const auto &line = lines.at(i);
        const int cost = static_cast<int>(line.size()) + (tail.isEmpty() ? 0 : static_cast<int>(separator.size()));
        if (!tail.isEmpty() && tailLen + cost > tailBudget)
            break;
        tail.append(line);
        tailLen += cost;
        if (tailLen >= tailBudget)
            break;
    }
    std::reverse(tail.begin(), tail.end());
    if (tail.isEmpty())
        return clampPrefix(joined, kMaxScreenText);
    const auto headText = head.join(separator);
    const auto tailText = tail.join(separator);
    const auto combined = headText + ellipsis + tailText;
    if (combined.size() <= kMaxScreenText)
        return combined;
    const auto clampedHead = clampPrefix(headText, headBudget);
    const auto clampedTail = clampSuffix(tailText, std::max(0, kMaxScreenText - static_cast<int>(clampedHead.size()) - static_cast<int>(ellipsis.size())));
    return clampedHead + ellipsis + clampedTail;
}

}

QString ScreenContext::summarizeText(const QJsonObject &result) {
    QStringList names;
    for (const auto &entry : result[QStringLiteral("controls")].toArray()) {
        const auto obj = entry.toObject();
        if (obj[QStringLiteral("visible")].toBool())
            names.append(obj[QStringLiteral("name")].toString());
    }
    names.append(result["text"].toString().split('\n', Qt::SkipEmptyParts));
    return summarizeLines(names);
}

ScreenContext::ScreenContext(Settings &settings, Actions &actions)
    : m_settings(settings), m_actions(actions) {
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, &ScreenContext::clear);
    connect(&m_job, &ActionJob::finished, this, &ScreenContext::finish);
    const auto sync = [this] {
        if (!allowed()
            || (!m_policy.isEmpty() && m_actions.policy() != m_policy)
            || (!m_pendingPolicy.isEmpty() && m_actions.policy() != m_pendingPolicy))
            clear();
    };
    connect(&m_settings, &Settings::changed, this, sync);
    connect(&m_actions, &Actions::changed, this, sync);
    connect(&m_actions, &Actions::takeover, this, &ScreenContext::clear);
}

ScreenContext::~ScreenContext() {
    clear();
}

bool ScreenContext::allowed() const {
    return !m_settings.privateMode()
        && m_settings.data().value(QStringLiteral("localRouting")).toBool(true)
        && m_actions.canDrive();
}

void ScreenContext::clear() {
    m_timeout.stop();
    m_job.cancel();
    m_policy = {};
    m_window = {};
    m_pendingPolicy = {};
    m_pending = {};
    m_text.clear();
    m_capturedAt.invalidate();
}

void ScreenContext::prepare() {
    if (!allowed()) {
        clear();
        return;
    }
    const auto policy = m_actions.policy();
    const auto window = ComputerUse::target(policy, {});
    if (!validActiveWindow(window)) {
        clear();
        return;
    }
    if (!m_pending.isEmpty() && m_pendingPolicy == policy && sameWindow(m_pending, window))
        return;
    if (!m_window.isEmpty() && m_policy == policy && sameWindow(m_window, window)
        && m_capturedAt.isValid() && !m_capturedAt.hasExpired(kRefreshMs))
        return;
    if (!m_window.isEmpty() && (m_policy != policy || !sameWindow(m_window, window)
        || !m_capturedAt.isValid() || m_capturedAt.hasExpired(kContextTtlMs))) {
        m_window = {};
        m_policy = {};
        m_text.clear();
        m_capturedAt.invalidate();
    }
    m_timeout.stop();
    m_job.cancel();
    m_pending = window;
    m_pendingPolicy = policy;
    m_timeout.start(kReadTimeoutMs);
    m_job.start(QStringLiteral("computer_read"),
                QJsonObject{{"max_controls", 32}, {"max_text", 2400}, {"controls_only", true}}, window);
}

void ScreenContext::finish(const QJsonObject &result) {
    m_timeout.stop();
    m_job.cancel();
    const auto window = std::exchange(m_pending, {});
    const auto policy = std::exchange(m_pendingPolicy, {});
    if (window.isEmpty() || !allowed() || m_actions.policy() != policy || !result[QStringLiteral("ok")].toBool()) {
        clear();
        return;
    }
    const auto summary = result[QStringLiteral("window")].toObject();
    if (!summary[QStringLiteral("active")].toBool()
        || summary[QStringLiteral("window_id")].toString() != window[QStringLiteral("window_id")].toString()
        || summary[QStringLiteral("app")].toString() != window[QStringLiteral("app")].toString()
        || !WindowDriver::sameWindowTitle(summary["title"].toString(), window["title"].toString().left(256))
        || summary[QStringLiteral("app_id")].toString() != window[QStringLiteral("desktopId")].toString()) {
        clear();
        return;
    }
    const auto current = ComputerUse::target(policy, window[QStringLiteral("window_id")].toString());
    if (!sameWindow(window, current)) {
        clear();
        return;
    }
    m_window = current;
    m_policy = policy;
    m_text = summarizeText(result);
    m_capturedAt.start();
}

void ScreenContext::addTo(QJsonObject &params, const Apps &apps) {
    if (!allowed()) {
        clear();
        return;
    }
    const auto policy = m_actions.policy();
    if (ComputerUse::autonomous(policy))
        params.insert(QStringLiteral("checkWindow"), true);
    const auto current = activeTarget(apps, policy);
    if (!validActiveWindow(current)) {
        clear();
        return;
    }
    if (const auto app = clampPrefix(cleanText(current[QStringLiteral("app")].toString()), kMaxTitleChars); !app.isEmpty())
        params.insert(QStringLiteral("focusedApp"), app);
    if (const auto title = clampPrefix(cleanText(current[QStringLiteral("title")].toString()), kMaxTitleChars); !title.isEmpty())
        params.insert(QStringLiteral("windowTitle"), title);
    if (!m_pending.isEmpty() && (m_pendingPolicy != policy || !sameWindow(m_pending, current))) {
        m_timeout.stop();
        m_job.cancel();
        m_pending = {};
        m_pendingPolicy = {};
    }
    if (m_window.isEmpty())
        return;
    if (m_policy != policy || !sameWindow(m_window, current)
        || !m_capturedAt.isValid() || m_capturedAt.hasExpired(kContextTtlMs)) {
        m_window = {};
        m_policy = {};
        m_text.clear();
        m_capturedAt.invalidate();
        return;
    }
    if (!m_text.isEmpty())
        params.insert(QStringLiteral("screenText"), m_text);
}

QJsonObject ScreenContext::mentionedWindow(const QString &request, const Apps &apps) const {
    if (!allowed() || !ComputerUse::autonomous(m_actions.policy()))
        return {};
    for (const auto &window : apps.targets(m_actions.policy())) {
        if (!window[QStringLiteral("active")].toBool() || !WindowDriver::isSafeWindowMetadata(window))
            continue;
        auto names = window[QStringLiteral("title")].toString().split(titleSeparator, Qt::SkipEmptyParts);
        names.append(Actions::windowLabel(window));
        const auto said = normalizedKey(request);
        const bool named = std::any_of(names.begin(), names.end(), [&](const QString &name) {
            const auto key = normalizedKey(name);
            return key.size() >= 4 && said.contains(key);
        });
        return named ? window : QJsonObject{};
    }
    return {};
}

QJsonObject ScreenContext::matchingWindow(const QString &name, const Apps &apps) const {
    if (name.isEmpty() || !allowed())
        return {};
    const auto policy = m_actions.policy();
    if (!ComputerUse::autonomous(policy))
        return {};
    const auto needle = normalizedKey(name);
    if (needle.isEmpty())
        return {};
    QJsonObject target;
    for (const auto &window : apps.targets(policy)) {
        if (!WindowDriver::isSafeWindowMetadata(window))
            continue;
        bool matched = normalizedKey(window[QStringLiteral("app")].toString()) == needle;
        if (!matched) {
            const auto title = window[QStringLiteral("title")].toString();
            if (normalizedKey(title) == needle) {
                matched = true;
            } else {
                const auto parts = title.split(titleSeparator, Qt::SkipEmptyParts);
                for (const auto &part : parts) {
                    if (normalizedKey(part) == needle) {
                        matched = true;
                        break;
                    }
                }
            }
        }
        if (!matched)
            continue;
        if (!target.isEmpty())
            return {};
        target = window;
    }
    return target;
}
