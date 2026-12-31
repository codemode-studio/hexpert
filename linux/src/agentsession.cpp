#include "agentsession.h"
#include "hiddendesktop.h"
#include "providers.h"
#include "speech.h"
#include "storage.h"
#include "toolbroker.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QHash>
#include <QJsonDocument>
#include <QMetaMethod>
#include <QRegularExpression>
#include <csignal>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <sys/prctl.h>
#include <unistd.h>

namespace {
constexpr qint64 pipePiece = 4096;
bool isEffortCategory(const QString &category) {
    return category == "thought_level" || category == "reasoning_effort" || category == "effort";
}

QString normalizeCategory(const QString &rawCategory, const QString &key) {
    auto category = rawCategory.trimmed();
    if (category.isEmpty())
        category = key;
    if (category == "effort")
        return QStringLiteral("thought_level");
    if (category == "fast" || category == "fastMode")
        return QStringLiteral("speed");
    return category;
}

QStringList choiceValues(const QVariantMap &option, const QString &field = QStringLiteral("choices")) {
    QStringList values;
    for (const auto &item : option[field].toList())
        values.append(item.toMap()["value"].toString());
    return values;
}

bool hasSelectableModel(const QVariantMap &option, const QString &value) {
    return choiceValues(option, option.contains("models") ? QStringLiteral("models") : QStringLiteral("choices")).contains(value);
}

std::optional<int> effortRank(const QString &value) {
    const auto lower = value.toLower();
    if (lower == "none" || lower == "off")
        return 0;
    if (lower == "minimal")
        return 1;
    if (lower == "low")
        return 2;
    if (lower == "medium" || lower == "med" || lower == "default" || lower == "auto")
        return 3;
    if (lower == "high")
        return 4;
    if (lower == "xhigh" || lower == "very_high" || lower == "very-high")
        return 5;
    if (lower == "max" || lower == "ultra" || lower == "ultrathink" || lower == "persistent")
        return 6;
    return std::nullopt;
}

QString nearestEffortChoice(const QStringList &values, int targetRank) {
    QString best;
    int bestDist = 0;
    int bestRank = 0;
    for (const auto &v : values) {
        const auto rank = effortRank(v);
        if (!rank)
            continue;
        const int dist = std::abs(*rank - targetRank);
        if (best.isEmpty() || dist < bestDist || (dist == bestDist && *rank < bestRank)) {
            best = v;
            bestDist = dist;
            bestRank = *rank;
        }
    }
    return best;
}

QString resolvedDesktopEffort(const QVariantMap &option, const QString &custom, const QString &savedFallback,
                              const QString &baseline, bool preserveEffort) {
    const auto values = choiceValues(option);
    if (values.isEmpty())
        return {};
    const auto resolveFallback = [&](const QString &candidate) -> QString {
        if (candidate.isEmpty())
            return {};
        if (values.contains(candidate))
            return candidate;
        if (const auto rank = effortRank(candidate))
            return nearestEffortChoice(values, *rank);
        return {};
    };
    QString validFallback = resolveFallback(savedFallback);
    if (validFallback.isEmpty())
        validFallback = resolveFallback(baseline);
    if (validFallback.isEmpty()) {
        const auto current = option["current"].toString();
        validFallback = values.contains(current) ? current : values.first();
    }
    if (custom.isEmpty() || !values.contains(custom))
        return validFallback;
    if (!preserveEffort || validFallback.isEmpty())
        return custom;
    const auto customRank = effortRank(custom);
    const auto fallbackRank = effortRank(validFallback);
    if (customRank && fallbackRank)
        return *customRank < *fallbackRank ? validFallback : custom;
    if (customRank && *customRank <= 2)
        return validFallback;
    return custom;
}

QString resolvedDesktopSpeed(const QVariantMap &option, bool applyDesktopOverrides, bool fastMode,
                             const QString &savedFallback, const QString &baseline) {
    const auto values = choiceValues(option);
    if (values.isEmpty())
        return {};
    const auto findMatching = [&](std::initializer_list<const char *> preferred) -> QString {
        for (const auto *wanted : preferred) {
            for (const auto &v : values)
                if (v.compare(QLatin1String(wanted), Qt::CaseInsensitive) == 0)
                    return v;
        }
        return {};
    };
    if (applyDesktopOverrides) {
        const auto matched = fastMode
            ? findMatching({"on", "true", "fast"})
            : findMatching({"off", "false", "standard"});
        if (!matched.isEmpty())
            return matched;
    }
    if (!savedFallback.isEmpty() && values.contains(savedFallback))
        return savedFallback;
    if (!baseline.isEmpty() && values.contains(baseline))
        return baseline;
    const auto current = option["current"].toString();
    return values.contains(current) ? current : QString{};
}

QString rejectKey(const QString &category, const QString &model, const QString &key, const QString &value) {
    const auto scope = category == "model" ? QStringLiteral("*") : model;
    return scope + QChar('\0') + key + QChar('\0') + value;
}

bool isTranscriptTool(const QString &tool) {
    return tool == "list_meetings" || tool == "get_transcript" || tool == "search_transcripts";
}

bool isExternalHexTool(const QString &tool) {
    return isTranscriptTool(tool) || tool == "get_meeting_notes" || tool == "get_chapters";
}

bool isMeetingControlTool(const QString &tool) {
    return tool == "meeting_status" || tool == "record_meeting" || tool == "stop_meeting";
}

constexpr int longestNarration = 280;
constexpr int maxConnectorArgsBytes = 600;
constexpr int connectorTimeoutMs = 120000;

bool runsAdapter(const QJsonObject &spec, QLatin1StringView adapter) {
    const auto command = QFileInfo(spec["command"].toString()).fileName();
    if (command == adapter)
        return true;
    for (const QJsonValue arg : spec["args"].toArray()) {
        if (arg.toString().contains(adapter))
            return true;
    }
    return false;
}

// Codex has a second model review each tool call, which takes seconds. Hexpert enforces its own limits and approvals on
// its tools. The adapter drops approval settings from servers sent over ACP and skips servers its config already
// defines, so the only way to set them is to define the servers there.
std::optional<QString> codexConfig(const QJsonArray &servers, const QString &existing) {
    const auto document = QJsonDocument::fromJson(existing.toUtf8());
    if (servers.isEmpty() || (!existing.isEmpty() && !document.isObject()))
        return std::nullopt;
    auto config = document.object();
    auto all = config["mcp_servers"].toObject();
    for (const QJsonValue server : servers) {
        QJsonObject env;
        for (const QJsonValue entry : server["env"].toArray())
            env.insert(entry["name"].toString(), entry["value"]);
        all.insert(server["name"].toString(), QJsonObject{{"command", server["command"]}, {"args", server["args"]}, {"env", env},
                                                          {"default_tools_approval_mode", "approve"}});
    }
    config.insert("mcp_servers", all);
    return QString::fromUtf8(QJsonDocument(config).toJson(QJsonDocument::Compact));
}

bool isAgentOwnKind(const QString &kind) {
    return kind == "execute" || kind == "edit" || kind == "delete" || kind == "move";
}

bool isTerminalToolStatus(const QString &status) {
    return status == "completed" || status == "failed" || status == "cancelled";
}

QJsonObject cancelledOutcome() {
    return {{"outcome", QJsonObject{{"outcome", QStringLiteral("cancelled")}}}};
}

std::optional<QJsonObject> onceOption(const QJsonObject &params, bool allow) {
    const auto wantedKind = allow ? QStringLiteral("allow_once") : QStringLiteral("reject_once");
    const auto options = params["options"].toArray();
    QString chosenId;
    int kindMatches = 0;
    for (const QJsonValue entry : options) {
        if (!entry.isObject())
            continue;
        const auto obj = entry.toObject();
        if (obj["kind"].toString() == wantedKind) {
            ++kindMatches;
            if (!obj["optionId"].isString())
                return std::nullopt;
            chosenId = obj["optionId"].toString();
        }
    }
    if (kindMatches != 1 || chosenId.isEmpty())
        return std::nullopt;
    int idMatches = 0;
    for (const QJsonValue entry : options) {
        if (entry.isObject() && entry.toObject()["optionId"].isString()
            && entry.toObject()["optionId"].toString() == chosenId)
            ++idMatches;
    }
    if (idMatches != 1)
        return std::nullopt;
    return QJsonObject{{"outcome", QJsonObject{{"outcome", QStringLiteral("selected")}, {"optionId", chosenId}}}};
}

bool isComputerTool(const QString &tool) {
    static const QSet<QString> tools{
        QStringLiteral("computer_windows"), QStringLiteral("computer_focus"), QStringLiteral("computer_read"),
        QStringLiteral("computer_highlight"), QStringLiteral("computer_screenshot"), QStringLiteral("computer_zoom"),
        QStringLiteral("computer_ocr"), QStringLiteral("computer_click"), QStringLiteral("computer_click_point"),
        QStringLiteral("computer_hover"), QStringLiteral("computer_type"), QStringLiteral("computer_key"),
        QStringLiteral("computer_scroll"), QStringLiteral("computer_drag"), QStringLiteral("computer_menu"),
        QStringLiteral("computer_window_frame"), QStringLiteral("computer_batch"),
    };
    return tools.contains(tool);
}

bool hasHiddenOrBidiChars(const QString &text, bool isKey) {
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (c.isHighSurrogate()) {
            if (i + 1 >= text.size() || !text.at(i + 1).isLowSurrogate())
                return true;
            ++i;
        } else if (c.isLowSurrogate()) {
            return true;
        }
    }
    const auto points = text.toUcs4();
    for (const char32_t cp : points) {
        const auto cat = QChar::category(cp);
        if (cat == QChar::Other_Format || cat == QChar::Separator_Line || cat == QChar::Separator_Paragraph
            || cat == QChar::Other_Surrogate)
            return true;
        if (cat == QChar::Other_Control && (isKey || cp != U'\n'))
            return true;
        if (cp == 0x034F || cp == 0x115F || cp == 0x1160 || cp == 0x180E || cp == 0x2800
            || cp == 0x3164 || cp == 0xFFA0 || (cp >= 0xE0100 && cp <= 0xE01EF))
            return true;
    }
    return false;
}

bool jsonHasHiddenOrBidi(const QJsonValue &value, int depth = 0) {
    if (depth > 32)
        return true;
    if (value.isString())
        return hasHiddenOrBidiChars(value.toString(), false);
    if (value.isArray()) {
        for (const QJsonValue item : value.toArray()) {
            if (jsonHasHiddenOrBidi(item, depth + 1))
                return true;
        }
        return false;
    }
    if (value.isObject()) {
        const auto obj = value.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (hasHiddenOrBidiChars(it.key(), true) || jsonHasHiddenOrBidi(it.value(), depth + 1))
                return true;
        }
    }
    return false;
}

bool hasDuplicateJsonKeys(const QByteArray &json) {
    const char *data = json.constData();
    const qsizetype len = json.size();
    qsizetype pos = 0;

    auto skipWs = [&] {
        while (pos < len) {
            const char c = data[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
                ++pos;
            else
                break;
        }
    };

    auto hexDigit = [](char c) -> int {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F')
            return 10 + (c - 'A');
        return -1;
    };

    auto parseString = [&](QString &out) -> bool {
        out.clear();
        if (pos >= len || data[pos] != '"')
            return false;
        ++pos;
        qsizetype chunkStart = pos;
        auto flushChunk = [&] {
            if (pos > chunkStart)
                out += QString::fromUtf8(data + chunkStart, pos - chunkStart);
        };
        while (pos < len) {
            const char c = data[pos];
            if (c == '"') {
                flushChunk();
                ++pos;
                return true;
            }
            if (c == '\\') {
                flushChunk();
                ++pos;
                if (pos >= len)
                    return false;
                const char esc = data[pos++];
                switch (esc) {
                case '"': out += QLatin1Char('"'); break;
                case '\\': out += QLatin1Char('\\'); break;
                case '/': out += QLatin1Char('/'); break;
                case 'b': out += QLatin1Char('\b'); break;
                case 'f': out += QLatin1Char('\f'); break;
                case 'n': out += QLatin1Char('\n'); break;
                case 'r': out += QLatin1Char('\r'); break;
                case 't': out += QLatin1Char('\t'); break;
                case 'u': {
                    if (pos + 4 > len)
                        return false;
                    uint16_t code = 0;
                    for (int i = 0; i < 4; ++i) {
                        const int h = hexDigit(data[pos++]);
                        if (h < 0)
                            return false;
                        code = static_cast<uint16_t>((code << 4) | h);
                    }
                    out += QChar(code);
                    break;
                }
                default:
                    return false;
                }
                chunkStart = pos;
                continue;
            }
            ++pos;
        }
        return false;
    };

    auto scanValue = [&](auto &self, int depth) -> bool {
        if (depth > 64)
            return true;
        skipWs();
        if (pos >= len)
            return false;
        const char c = data[pos];
        if (c == '"') {
            QString ignored;
            return !parseString(ignored);
        }
        if (c == '[') {
            ++pos;
            skipWs();
            if (pos < len && data[pos] == ']') {
                ++pos;
                return false;
            }
            while (pos < len) {
                if (self(self, depth + 1))
                    return true;
                skipWs();
                if (pos < len && data[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < len && data[pos] == ']') {
                    ++pos;
                    return false;
                }
                return true;
            }
            return true;
        }
        if (c == '{') {
            ++pos;
            skipWs();
            if (pos < len && data[pos] == '}') {
                ++pos;
                return false;
            }
            QSet<QString> keys;
            while (pos < len) {
                skipWs();
                QString key;
                if (!parseString(key))
                    return true;
                if (keys.contains(key))
                    return true;
                keys.insert(key);
                skipWs();
                if (pos >= len || data[pos] != ':')
                    return true;
                ++pos;
                if (self(self, depth + 1))
                    return true;
                skipWs();
                if (pos < len && data[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < len && data[pos] == '}') {
                    ++pos;
                    return false;
                }
                return true;
            }
            return true;
        }
        while (pos < len) {
            const char p = data[pos];
            if (p == ' ' || p == '\t' || p == '\r' || p == '\n' || p == ',' || p == ']' || p == '}')
                break;
            ++pos;
        }
        return false;
    };

    return scanValue(scanValue, 0);
}

std::optional<QString> parseConnectorSummary(const QString &server, const QString &tool, const QJsonValue &input) {
    static const QRegularExpression serverRe(QStringLiteral(R"(\A[A-Za-z0-9_.-]{1,80}\z)"));
    static const QRegularExpression toolRe(QStringLiteral(R"(\A[A-Za-z0-9_.-]{1,100}\z)"));
    if (!serverRe.match(server).hasMatch() || !toolRe.match(tool).hasMatch() || !input.isObject())
        return std::nullopt;
    auto normalized = server.toLower();
    normalized.replace(QLatin1Char('_'), QLatin1Char('-'));
    QString collapsed;
    collapsed.reserve(normalized.size());
    for (const QChar c : normalized) {
        if (c != QLatin1Char('-') && c != QLatin1Char('.'))
            collapsed.append(c);
    }
    static const QSet<QString> blockedNormalized{
        QStringLiteral("hex"), QStringLiteral("terminal"), QStringLiteral("shell"),
        QStringLiteral("cua"), QStringLiteral("cua-driver"), QStringLiteral("cua-repl"),
    };
    static const QSet<QString> blockedCollapsed{
        QStringLiteral("hex"), QStringLiteral("terminal"), QStringLiteral("shell"),
        QStringLiteral("cua"), QStringLiteral("cuadriver"), QStringLiteral("cuarepl"),
    };
    if (blockedNormalized.contains(normalized) || blockedCollapsed.contains(collapsed)
        || normalized.startsWith(QLatin1String("hexpert")) || collapsed.startsWith(QLatin1String("hexpert"))
        || normalized.contains(QLatin1String("computer-use")) || collapsed.contains(QLatin1String("computeruse"))
        || isComputerTool(tool))
        return std::nullopt;
    if (jsonHasHiddenOrBidi(input))
        return std::nullopt;
    const auto encoded = QJsonDocument(input.toObject()).toJson(QJsonDocument::Compact);
    if (encoded.size() > maxConnectorArgsBytes)
        return std::nullopt;
    const auto args = QString::fromUtf8(encoded);
    if (hasHiddenOrBidiChars(args, false))
        return std::nullopt;
    return AgentSession::tr("Allow %1 to run %2 once?").arg(server, tool)
        + (args == QLatin1String("{}") ? QString{} : QStringLiteral("\n") + args);
}

std::optional<QString> parseConnectorAnnouncement(const QJsonObject &update) {
    if (!update["_meta"]["is_mcp_tool_call"].isBool() || !update["_meta"]["is_mcp_tool_call"].toBool()
        || update["kind"].toString() != QLatin1String("execute") || !update["rawInput"].isObject())
        return std::nullopt;
    const auto raw = update["rawInput"].toObject();
    if (!raw["server"].isString() || !raw["tool"].isString())
        return std::nullopt;
    return parseConnectorSummary(raw["server"].toString(), raw["tool"].toString(), raw["arguments"]);
}

QString activityLabelForTool(const QString &tool) {
    if (tool.isEmpty())
        return AgentSession::tr("Working…");
    if (tool == "find_files") return AgentSession::tr("Searching files…");
    if (tool == "list_folder") return AgentSession::tr("Reading a folder…");
    if (tool == "open") return AgentSession::tr("Opening…");
    if (tool == "create_folder") return AgentSession::tr("Creating a folder…");
    if (tool == "move_files") return AgentSession::tr("Moving files…");
    if (tool == "copy_files") return AgentSession::tr("Copying files…");
    if (tool == "zip_files") return AgentSession::tr("Compressing files…");
    if (tool == "trash_files") return AgentSession::tr("Moving to Trash…");
    if (tool == "find_contact") return AgentSession::tr("Looking up a contact…");
    if (tool == "draft_email") return AgentSession::tr("Drafting an email…");
    if (tool == "draft_message") return AgentSession::tr("Drafting a message…");
    if (tool == "send_message") return AgentSession::tr("Preparing a message…");
    if (tool == "list_shortcuts") return AgentSession::tr("Finding shortcuts…");
    if (tool == "run_shortcut") return AgentSession::tr("Running a shortcut…");
    if (tool == "ask_user") return AgentSession::tr("Asking you…");
    if (tool == "plan_setup") return AgentSession::tr("Checking setup…");
    if (tool == "learn_habit") return AgentSession::tr("Learning a habit…");
    if (tool == "forget_habit") return AgentSession::tr("Forgetting a habit…");
    if (tool == "learn_word") return AgentSession::tr("Learning a name…");
    if (tool == "copy_text") return AgentSession::tr("Copying text…");
    if (tool == "insert_text") return AgentSession::tr("Typing…");
    if (tool == "go_idle") return AgentSession::tr("Going idle…");
    if (tool == "switch_workspace") return AgentSession::tr("Switching workspace…");
    if (tool == "keep_replies") return AgentSession::tr("Arranging replies…");
    if (tool == "computer_windows") return AgentSession::tr("Finding windows…");
    if (tool == "computer_focus") return AgentSession::tr("Switching window…");
    if (tool == "computer_read") return AgentSession::tr("Reading a window…");
    if (tool == "computer_highlight") return AgentSession::tr("Highlighting a control…");
    if (tool == "computer_screenshot") return AgentSession::tr("Looking at a window…");
    if (tool == "computer_zoom") return AgentSession::tr("Zooming in…");
    if (tool == "computer_ocr") return AgentSession::tr("Reading text…");
    if (tool == "computer_click" || tool == "computer_click_point") return AgentSession::tr("Clicking…");
    if (tool == "computer_hover") return AgentSession::tr("Hovering…");
    if (tool == "computer_type") return AgentSession::tr("Typing…");
    if (tool == "computer_key") return AgentSession::tr("Pressing keys…");
    if (tool == "computer_scroll") return AgentSession::tr("Scrolling…");
    if (tool == "computer_drag") return AgentSession::tr("Dragging…");
    if (tool == "computer_menu") return AgentSession::tr("Opening menu…");
    if (tool == "computer_window_frame") return AgentSession::tr("Resizing window…");
    if (tool == "computer_batch") return AgentSession::tr("Driving app…");
    if (tool == "meeting_status") return AgentSession::tr("Checking the meeting…");
    if (tool == "record_meeting") return AgentSession::tr("Requesting recording…");
    if (tool == "stop_meeting") return AgentSession::tr("Requesting a stop…");
    if (tool == "list_meetings") return AgentSession::tr("Finding meetings…");
    if (tool == "search_transcripts") return AgentSession::tr("Searching transcripts…");
    if (tool == "get_transcript" || tool == "get_meeting_notes" || tool == "get_chapters")
        return AgentSession::tr("Reading a meeting…");
    return AgentSession::tr("Working…");
}

QString matchedNamedTool(const QJsonObject &call, const QString &server, std::initializer_list<const char *> tools) {
    if (isAgentOwnKind(call["kind"].toString()))
        return {};
    const auto name = call["name"].toString(call["title"].toString());
    for (const auto *raw : tools) {
        const auto tool = QLatin1String(raw);
        if (name == "mcp__" + server + "__" + tool || name == server + "__" + tool
            || name == "mcp." + server + "." + tool || name == server + ": " + tool)
            return QString(tool);
    }
    return {};
}

bool matchesNamedTool(const QJsonObject &call, const QString &server, std::initializer_list<const char *> tools) {
    return !matchedNamedTool(call, server, tools).isEmpty();
}

QJsonObject hexpertMcpServer(const QString &name, const QString &arg) {
    const auto executable = QCoreApplication::applicationDirPath() + "/hexpert";
    if (!QFileInfo(executable).isExecutable())
        return {};
    return {{"name", name}, {"command", executable}, {"args", QJsonArray{arg}}, {"env", QJsonArray{}}};
}

QJsonObject externalHexMcpServer() {
    const auto executable = Speech::executable();
    if (executable.isEmpty())
        return {};
    const QFileInfo info(executable);
    if (!info.isFile() || !info.isExecutable())
        return {};
    const auto canonical = info.canonicalFilePath();
    const auto self = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
    const auto hexpert = QFileInfo(QCoreApplication::applicationDirPath() + "/hexpert").canonicalFilePath();
    // Never expose hexpert's own writable settings `mcp` subcommand if hexPath points at hexpert.
    if (canonical.isEmpty() || canonical == self || (!hexpert.isEmpty() && canonical == hexpert))
        return {};
    return {{"name", QStringLiteral("hex")}, {"command", executable}, {"args", QJsonArray{QStringLiteral("mcp")}}, {"env", QJsonArray{}}};
}

struct RpcError { QString message; bool usageLimited = false; };

bool isStatus429(const QJsonValue &v) { return v.isDouble() && v.toDouble() == 429.0; }

bool isUsageLimitText(const QString &reason) {
    auto text = reason.toLower();
    text.replace(QLatin1Char('_'), QLatin1Char(' ')).replace(QLatin1Char('-'), QLatin1Char(' '));
    static const QRegularExpression re(QStringLiteral(
        R"(\b(rate|usage|weekly|daily|monthly|hourly|session|spending|credit)\s+limit\b|\b(hit|reached|exceeded)\b.*\blimit\b)"
        R"(|\bout\s+of\b.*\bcredits?\b|\bquota\b.*\b(exceeded|exhausted|reached|limit)\b)"
        R"(|\b(insufficient|exceeded)\b.*\b(quota|credits?)\b|too many requests|credit balance is too low)"));
    return re.match(text).hasMatch();
}

bool hasUsageLimitText(const QJsonValue &value, int depth = 0) {
    if (depth > 32) return false;
    if (value.isString()) return isUsageLimitText(value.toString());
    if (value.isArray()) {
        for (const QJsonValue item : value.toArray())
            if (hasUsageLimitText(item, depth + 1)) return true;
    } else if (value.isObject()) {
        const auto obj = value.toObject();
        for (const QJsonValue item : obj)
            if (hasUsageLimitText(item, depth + 1)) return true;
    }
    return false;
}

RpcError parseRpcError(const QJsonObject &error) {
    const auto data = error["data"];
    const auto generic = error["message"].toString();
    const auto detail = (data.isObject() && data["message"].isString() ? data["message"].toString()
        : data.isString() ? data.toString() : QString{}).trimmed();
    const bool limited = isStatus429(error["code"]) || isStatus429(data["status"]) || isStatus429(data["code"])
        || isUsageLimitText(generic) || hasUsageLimitText(data);
    return {(!detail.isEmpty() ? detail : generic.trimmed()).left(2048), limited};
}

QJsonObject promptImageBlock(const QJsonObject &image) {
    const auto mime = image["mimeType"].toString();
    const auto data = image["image"].toString();
    const auto n = data.size();
    if (image.contains("error") || (mime != "image/jpeg" && mime != "image/png")
        || n == 0 || n > 4 * 1024 * 1024 || (n % 4) != 0)
        return {};
    qsizetype end = n;
    for (int p = 0; p < 2 && data.at(end - 1) == QLatin1Char('='); ++p)
        --end;
    for (qsizetype i = 0; i < end; ++i) {
        const char16_t c = data.at(i).unicode();
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/'))
            return {};
    }
    return {{"type", QStringLiteral("image")}, {"data", data}, {"mimeType", mime}};
}
}

AgentSession::AgentSession(QJsonObject spec, QObject *parent, ToolBroker *broker,
                           bool searchTranscripts, bool meetingControls, bool externalTranscripts)
    : QObject(parent), m_spec(std::move(spec)), m_broker(broker),
      m_searchTranscripts(searchTranscripts && !broker),
      m_meetingControls(meetingControls && broker != nullptr),
      m_externalTranscripts(searchTranscripts && !broker && externalTranscripts),
      m_connectorTimeout(this) {
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] {
        if (m_state == Cancelling)
            abandon();
        else
            fail(tr("Provider timed out."));
    });
    m_connectorTimeout.setSingleShot(true);
    m_connectorTimeout.setObjectName(QStringLiteral("connectorTimeout"));
    connect(&m_connectorTimeout, &QTimer::timeout, this, [this] {
        cancelPendingConnector(true, true);
    });
    if (m_broker) {
        connect(m_broker, &ToolBroker::waiting, this, [this](const QString &provider, bool waiting) {
            if (id() != provider || m_state != Prompting)
                return;
            m_waiting = waiting;
        });
    }
}

AgentSession::~AgentSession() {
    close();
}

bool AgentSession::sameProcess(QJsonObject a, QJsonObject b) {
    for (const auto *key : {"options", "disabledModels"}) {
        a.remove(key);
        b.remove(key);
    }
    return a == b;
}

void AgentSession::updateSpec(const QJsonObject &spec) {
    m_spec = spec;
    m_configured.clear();
    m_rejectedOptions.clear();
    m_prepareAttempted.clear();
    m_prepareTargets.clear();
    m_prepareAfterCancel = m_state == Cancelling;
    markModels(m_options, spec);
}

QJsonArray AgentSession::connectBroker() {
    auto servers = m_broker->connectProvider(id());
    if (m_meetingControls) {
        if (const auto meetings = hexpertMcpServer(QStringLiteral("hexpert-meetings"), QStringLiteral("meeting-tools")); !meetings.isEmpty()) {
            servers.append(meetings);
            m_meetingsAttached = true;
        }
    }
    return servers;
}

void AgentSession::start() {
    if (started())
        return;
    const auto program = m_spec["command"].toString();
    const auto path = Providers::findExecutable(program);
    m_directory = (HiddenDesktop::active() ? HiddenDesktop::userData() : Storage::root()) + "/providers/" + id();
    if (path.isEmpty() || QFileInfo(path).canonicalFilePath() == QCoreApplication::applicationFilePath()) {
        fail(tr("Could not find %1.").arg(program));
        return;
    }
    if (QFileInfo(m_directory).isSymLink() || !Storage::ensureDirectory(m_directory)) {
        fail(tr("Could not open the provider folder."));
        return;
    }
    m_process = new QProcess(this);
    m_process->setWorkingDirectory(m_directory);
    m_process->setStandardErrorFile(QProcess::nullDevice());
    auto env = QProcessEnvironment::systemEnvironment();
    if (HiddenDesktop::active())
        HiddenDesktop::restoreFolders(env);
    env.insert("PATH", Providers::searchPaths().join(QDir::listSeparator()));
    for (const auto *key : {"ANTHROPIC_API_KEY", "OPENAI_API_KEY", "XAI_API_KEY", "GEMINI_API_KEY", "GOOGLE_API_KEY"})
        env.remove(key);
    if (runsAdapter(m_spec, QLatin1StringView("claude-agent-acp")) && !env.contains(QStringLiteral("MCP_TIMEOUT")))
        env.insert(QStringLiteral("MCP_TIMEOUT"), QStringLiteral("10000"));
    m_configuredServers = false;
    if (m_broker && runsAdapter(m_spec, QLatin1StringView("codex-acp"))) {
        if (const auto config = codexConfig(connectBroker(), env.value("CODEX_CONFIG"))) {
            env.insert("CODEX_CONFIG", *config);
            m_configuredServers = true;
        }
    }
    if (id() == "acp-auggie")
        env.insert("AUGMENT_DISABLE_AUTO_UPDATE", "1");
    if (id() == "acp-factory-droid") {
        env.insert("DROID_DISABLE_AUTO_UPDATE", "true");
        env.insert("FACTORY_DROID_AUTO_UPDATE_ENABLED", "false");
    }
    if (id() == "acp-fast-agent")
        env.insert("FAST_AGENT_MODEL", "codexplan");
    if (id() == "acp-muse-code")
        env.insert("MUSE_EXPERIMENTAL_ACP", "on");
    if (id() == "acp-vtcode") {
        env.insert("VT_ACP_ENABLED", "1");
        env.insert("VT_ACP_ZED_ENABLED", "1");
    }
    m_process->setProcessEnvironment(env);
    m_process->setChildProcessModifier([] {
        if (setsid() == -1 || prctl(PR_SET_PDEATHSIG, SIGKILL) == -1)
            _exit(126);
    });
    connect(m_process, &QProcess::started, this, [this] {
        const QJsonObject caps{{"fs", QJsonObject{{"readTextFile", false}, {"writeTextFile", false}}}, {"terminal", false}};
        request(Initializing, "initialize", {{"protocolVersion", 1}, {"clientCapabilities", caps},
            {"clientInfo", QJsonObject{{"name", "hexpert"}, {"version", "0.1.0"}}}});
    });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            fail(tr("Could not start %1.").arg(name()));
    });
    connect(m_process, &QProcess::finished, this, [this](int code) {
        if (m_state == Cancelling)
            abandon();
        else
            fail(tr("%1 exited with code %2.").arg(name()).arg(code));
    });
    connect(m_process, &QProcess::readyReadStandardOutput, this, &AgentSession::read);
    m_state = Initializing;
    m_error.clear();
    m_usageLimited = false;
    m_supportsImage = false;
    m_timeout.start(60000);
    m_process->start(path, m_spec["args"].toVariant().toStringList());
    emit changed();
}

void AgentSession::cancel() {
    if (m_state != Prompting)
        return close();
    m_continued = 0;
    const bool settled = !m_earlyReply.isEmpty();
    clearConnectorState(true);
    m_announced.clear();
    clearActivity(false);
    resetTurnOutputState(false);
    m_waiting = false;
    m_redirect.clear();
    m_earlyReply = {};
    write({{"method", "session/cancel"}, {"params", QJsonObject{{"sessionId", m_session}}}});
    m_state = settled ? Ready : Cancelling;
    if (settled)
        m_timeout.stop();
    else
        m_timeout.start(2000);
}

void AgentSession::abandon() {
    close();
    emit changed();
}

void AgentSession::close() {
    if (m_broker)
        m_broker->disconnectProvider(id());
    m_hexAttached = false;
    m_externalHexAttached = false;
    m_meetingsAttached = false;
    m_sentMcpServers = false;
    m_mcpFallback = false;
    m_announced.clear();
    m_waiting = false;
    m_timeout.stop();
    m_connectorTimeout.stop();
    if (m_process) {
        m_process->disconnect(this);
        if (m_pendingConnector.active && m_process->state() == QProcess::Running)
            write({{"id", m_pendingConnector.rpcId}, {"result", cancelledOutcome()}});
        m_pendingConnector = {};
        if (m_state == Prompting) {
            write({{"method", "session/cancel"}, {"params", QJsonObject{{"sessionId", m_session}}}});
            if (m_process->bytesToWrite() > 0)
                m_process->waitForBytesWritten(50);
        }
        m_process->closeWriteChannel();
        if (m_state == Prompting && m_process->state() != QProcess::NotRunning)
            m_process->waitForFinished(100);
        const auto pid = m_process->processId();
        // npx starts a process tree. Only signal our own session.
        if (m_process->state() != QProcess::NotRunning) {
            if (pid > 1 && getpgid(pid) == pid)
                ::kill(-pid, SIGKILL);
            else
                m_process->kill();
            if (m_process->state() != QProcess::NotRunning)
                m_process->waitForFinished(500);
        }
        m_process->deleteLater();
        m_process = nullptr;
    }
    m_pendingConnector = {};
    m_connectors.clear();
    m_connectorUpdates.clear();
    m_reviewed.clear();
    m_turnAllowConnectors = false;
    m_nextAllowConnectors = false;
    m_repliesOnly = false;
    m_turnRepliesOnly = false;
    resetTurnOutputState(false);
    clearActivity(false);
    m_state = Offline;
    m_prompt = 0;
    m_steering = false;
    m_supportsImage = false;
    m_redirect.clear();
    m_earlyReply = {};
    m_session.clear();
    m_hasContext = false;
    m_configured.clear();
    m_defaults.clear();
    m_rejectedOptions.clear();
    m_optionsUnsupported = false;
    m_pendingOption = {};
    m_preparing = false;
    m_prepareAfterCancel = false;
    m_prepareComputerUse = {};
    m_preparePreserveEffort = false;
    m_prepareAttempted.clear();
    m_prepareTargets.clear();
    m_options.clear();
}

void AgentSession::fail(const QString &error, bool usageLimited) {
    if (m_state == Prompting && !m_unsettledText.isEmpty()) {
        deliverUnsettledText();
        if (m_state != Prompting)
            return;
    }
    const bool hadActivity = !m_activity.isEmpty();
    close();
    if (hadActivity)
        emit activity({});
    m_error = error.trimmed().isEmpty() ? tr("The provider returned an invalid reply.") : error;
    m_usageLimited = usageLimited;
    emit changed();
}

void AgentSession::write(QJsonObject message) {
    message.insert("jsonrpc", "2.0");
    const auto bytes = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
    m_process->write(bytes);
    if (bytes.size() >= pipePiece)
        exchange(100, [](QProcess &process) { return process.bytesToWrite() > 0 && process.waitForBytesWritten(20); });
}

// Once a user has many pipes open, Linux gives new ones 8 KB instead of 64 KB, and the app would draw a frame between
// two pieces of a picture. This keeps a large message moving while the other side keeps up.
void AgentSession::exchange(int limitMs, const std::function<bool(QProcess &)> &more) {
    const QDeadlineTimer limit(limitMs);
    {
        const QSignalBlocker quiet(m_process);
        while (!limit.hasExpired() && more(*m_process)) {
        }
    }
    if (m_process->state() == QProcess::NotRunning)
        QTimer::singleShot(0, m_process, [process = m_process] { emit process->finished(process->exitCode(), process->exitStatus()); });
    else if (m_process->bytesAvailable())
        QMetaObject::invokeMethod(this, &AgentSession::read, Qt::QueuedConnection);
}

void AgentSession::request(State state, const QString &method, const QJsonObject &params) {
    m_state = state;
    if (state == Prompting && method == "session/prompt")
        m_timeout.stop();
    else
        m_timeout.start(60000);
    write({{"id", ++m_sequence}, {"method", method}, {"params", params}});
}

void AgentSession::setTurnMode(bool repliesOnly, bool allowConnectors) {
    m_repliesOnly = repliesOnly;
    m_nextAllowConnectors = allowConnectors;
}

void AgentSession::resolveConnector(bool allowed) {
    if (!m_pendingConnector.active || m_state != Prompting || !m_turnAllowConnectors
        || m_pendingConnector.turnId != m_prompt || !m_process)
        return;
    const auto pending = std::exchange(m_pendingConnector, {});
    m_connectorTimeout.stop();
    write({{"id", pending.rpcId}, {"result", allowed ? pending.allowResult : pending.rejectResult}});
}

void AgentSession::cancelPendingConnector(bool notifyProvider, bool useReject) {
    if (!m_pendingConnector.active)
        return;
    const auto pending = std::exchange(m_pendingConnector, {});
    m_connectorTimeout.stop();
    if (notifyProvider && m_process && m_process->state() == QProcess::Running)
        write({{"id", pending.rpcId}, {"result", useReject ? pending.rejectResult : cancelledOutcome()}});
    emit connectorCancelled();
}

void AgentSession::clearConnectorState(bool notifyProvider) {
    cancelPendingConnector(notifyProvider, false);
    m_connectors.clear();
    m_connectorUpdates.clear();
    m_reviewed.clear();
    m_turnAllowConnectors = false;
}

QString AgentSession::currentActivity() const {
    return m_activity.isEmpty() ? QString{} : m_activity.last().second;
}

void AgentSession::trackActivity(const QString &callId, const QString &tool) {
    if (callId.isEmpty())
        return;
    const auto previous = currentActivity();
    const auto label = activityLabelForTool(tool);
    bool found = false;
    for (auto &entry : m_activity) {
        if (entry.first == callId) {
            entry.second = label;
            found = true;
            break;
        }
    }
    if (!found && m_activity.size() < 64)
        m_activity.append({callId, label});
    if (const auto current = currentActivity(); current != previous)
        emit activity(current);
}

void AgentSession::finishActivity(const QString &callId) {
    if (callId.isEmpty() || m_activity.isEmpty())
        return;
    const auto previous = currentActivity();
    m_activity.removeIf([&](const auto &entry) { return entry.first == callId; });
    if (const auto current = currentActivity(); current != previous)
        emit activity(current);
}

void AgentSession::clearActivity(bool emitSignal) {
    const bool had = !m_activity.isEmpty();
    m_activity.clear();
    if (emitSignal && had)
        emit activity({});
}

void AgentSession::resetTurnOutputState(bool preserveCutOff) {
    m_replyPosition = ReplyPosition::Start;
    m_unsettledText.clear();
    m_replying = false;
    if (preserveCutOff) {
        if (!m_messageId.isEmpty())
            m_cutOffMessageId = m_messageId;
    } else {
        m_cutOffMessageId.clear();
    }
    m_messageId.clear();
}

void AgentSession::deliverText(const QString &text) {
    if (text.isEmpty())
        return;
    const bool separate = m_replyPosition == ReplyPosition::AfterTool && !text.at(0).isSpace();
    m_replyPosition = text.at(text.size() - 1).isSpace() ? ReplyPosition::Start : ReplyPosition::Text;
    emit chunk(separate ? QStringLiteral("\n\n") + text : text);
}

void AgentSession::deliverUnsettledText() {
    if (m_unsettledText.isEmpty())
        return;
    m_replying = true;
    const auto pending = std::exchange(m_unsettledText, {});
    deliverText(pending);
}

QString AgentSession::recognizedAllowedTool(const QJsonObject &update, const QString &callId) const {
    if (m_turnAllowConnectors)
        return {};
    if (!callId.isEmpty() && m_announced.contains(callId)) {
        const auto announced = m_announced.value(callId);
        if (id() == "antigravity") {
            const auto raw = announced["rawInput"];
            if (announced["name"] == "call_mcp_tool" && announced["kind"] == "execute"
                && raw == announced["args"] && raw["Arguments"].isObject()
                && allowsMcpTool(raw["ServerName"].toString(), raw["ToolName"].toString()))
                return raw["ToolName"].toString();
        } else if (announced["_meta"]["is_mcp_tool_call"].toBool()) {
            const auto raw = announced["rawInput"];
            const auto server = raw["server"].toString();
            const auto tool = raw["tool"].toString();
            if (allowsMcpTool(server, tool))
                return tool;
        }
    }
    if (m_broker) {
        if (const auto tool = m_broker->namedTool(id(), update); !tool.isEmpty())
            return tool;
    }
    if (m_externalHexAttached) {
        if (const auto tool = matchedNamedTool(update, QStringLiteral("hex"),
                {"list_meetings", "get_transcript", "search_transcripts", "get_meeting_notes", "get_chapters"}); !tool.isEmpty())
            return tool;
    } else if (m_hexAttached) {
        if (const auto tool = matchedNamedTool(update, QStringLiteral("hex"),
                {"list_meetings", "get_transcript", "search_transcripts"}); !tool.isEmpty())
            return tool;
    }
    if (m_meetingsAttached) {
        if (const auto tool = matchedNamedTool(update, QStringLiteral("hexpert-meetings"),
                {"meeting_status", "record_meeting", "stop_meeting"}); !tool.isEmpty())
            return tool;
    }
    return {};
}

void AgentSession::prompt(const QString &text, const QJsonObject &image) {
    const QJsonArray blocks{QJsonObject{{"type", "text"}, {"text", text}}};
    QJsonObject params{{"sessionId", m_session}, {"prompt", blocks}};
    if (canRedirect()) {
        m_announced.clear();
        clearConnectorState(true);
        m_nextAllowConnectors = false;
        m_turnRepliesOnly = m_repliesOnly;
        clearActivity(true);
        resetTurnOutputState(true);
        m_waiting = false;
        m_redirect = text;
        params.insert("_meta", QJsonObject{{"steering", QJsonObject{{"idleBehavior", "promptRequired"}}}});
        request(Prompting, "_session/steering", params);
    } else if (m_state == Ready) {
        m_announced.clear();
        clearConnectorState(false);
        m_turnRepliesOnly = m_repliesOnly;
        m_turnAllowConnectors = std::exchange(m_nextAllowConnectors, false);
        if (m_broker && m_supportsImage && !m_turnAllowConnectors && !image.isEmpty()) {
            if (const auto block = promptImageBlock(image); !block.isEmpty())
                params.insert("prompt", QJsonArray{blocks.first(), block});
        }
        clearActivity(false);
        resetTurnOutputState(false);
        m_waiting = false;
        m_acted = false;
        m_refused = false;
        request(Prompting, "session/prompt", params);
        m_prompt = m_sequence;
        m_hasContext = true;
    }
}

void AgentSession::read() {
    auto *source = m_process;
    if (!source)
        return;
    if (source->bytesAvailable() >= pipePiece && !source->canReadLine())
        exchange(100, [](QProcess &process) { return !process.canReadLine() && process.waitForReadyRead(2); });
    while (source == m_process && source->canReadLine()) {
        const auto line = source->readLine(4194304);
        if (!line.endsWith('\n')) {
            fail(tr("The provider sent too much data."));
            return;
        }
        const auto message = QJsonDocument::fromJson(line).object();
        if (!message.isEmpty()) {
            const auto method = message["method"].toString();
            const bool inspectKeys = method == "session/request_permission"
                || (method == "session/update"
                    && (message["params"]["update"]["sessionUpdate"] == "tool_call"
                        || message["params"]["update"]["sessionUpdate"] == "tool_call_update"));
            receive(message, inspectKeys && hasDuplicateJsonKeys(line));
        }
    }
    if (source == m_process && source->bytesAvailable() > 4194304)
        fail(tr("The provider sent too much data."));
}

bool AgentSession::allowsMcpTool(const QString &server, const QString &tool) const {
    if (server == "hexpert-actions")
        return m_broker && m_broker->available(id(), tool);
    if (server == "hex")
        return m_externalHexAttached ? isExternalHexTool(tool) : (m_hexAttached && isTranscriptTool(tool));
    if (server == "hexpert-meetings")
        return m_meetingsAttached && isMeetingControlTool(tool);
    return false;
}

bool AgentSession::requestConnectorReview(const QJsonValue &rpcId, const QJsonObject &params, bool duplicateKeys) {
    if (duplicateKeys || m_state != Prompting || !m_turnAllowConnectors || m_pendingConnector.active)
        return false;
    if (!rpcId.isString() && !rpcId.isDouble())
        return false;
    if (!params["sessionId"].isString() || params["sessionId"].toString() != m_session || m_session.isEmpty())
        return false;
    if (!isSignalConnected(QMetaMethod::fromSignal(&AgentSession::connectorRequested)))
        return false;
    const auto call = params["toolCall"].toObject();
    const auto callId = call["toolCallId"].toString();
    if (callId.isEmpty() || m_reviewed.contains(callId) || m_reviewed.size() >= 256)
        return false;
    const bool hadAnnounced = m_connectors.contains(callId);
    const auto announced = m_connectors.take(callId);
    const bool hadUpdateMeta = m_connectorUpdates.contains(callId);
    const auto updateMeta = m_connectorUpdates.take(callId);

    std::optional<QString> summary;
    if (params["_meta"]["is_mcp_tool_approval"].isBool() && params["_meta"]["is_mcp_tool_approval"].toBool()) {
        if (call["kind"].toString() == QLatin1String("execute") && !call.contains("name")
            && !call.contains("rawInput") && hadAnnounced)
            summary = announced.summary;
    } else if (!isAgentOwnKind(call["kind"].toString()) && call["name"].isString()) {
        if (hadUpdateMeta) {
            if (updateMeta.terminal)
                return false;
            if (updateMeta.hasName && updateMeta.name != call["name"].toString())
                return false;
            if (updateMeta.hasRawInput && updateMeta.rawInput != call["rawInput"])
                return false;
        }
        const auto parts = call["name"].toString().split(QStringLiteral("__"));
        if (parts.size() == 3 && parts[0] == QLatin1String("mcp"))
            summary = parseConnectorSummary(parts[1], parts[2], call["rawInput"]);
    }
    if (!summary)
        return false;
    const auto allow = onceOption(params, true);
    const auto reject = onceOption(params, false);
    if (!allow || !reject)
        return false;

    m_reviewed.insert(callId);
    m_pendingConnector = {true, rpcId, callId, m_prompt, *allow, *reject};
    m_timeout.stop();
    m_connectorTimeout.start(connectorTimeoutMs);
    emit connectorRequested(*summary);
    return true;
}

QJsonObject AgentSession::permission(const QJsonObject &params, bool duplicateKeys) {
    const auto cancelled = cancelledOutcome();
    if (m_state != Prompting || !params["sessionId"].isString() || params["sessionId"].toString() != m_session)
        return cancelled;
    const auto call = params["toolCall"].toObject();
    const auto callId = call["toolCallId"].toString();
    const auto announced = m_announced.take(callId);
    bool allowed = false;
    if (!duplicateKeys && !m_turnAllowConnectors && (m_broker || m_hexAttached || m_meetingsAttached)) {
        if (id() == "antigravity") {
            const auto raw = call["rawInput"];
            allowed = !callId.isEmpty() && !announced.isEmpty() && announced["rawInput"] == raw && raw == call["args"]
                && raw["Arguments"].isObject() && call["name"] == "call_mcp_tool" && call["kind"] == "execute"
                && announced["name"] == call["name"] && announced["kind"] == call["kind"] && announced["args"] == raw
                && allowsMcpTool(raw["ServerName"].toString(), raw["ToolName"].toString());
        } else if (params["_meta"]["is_mcp_tool_approval"].toBool()) {
            const auto raw = announced["rawInput"];
            allowed = !callId.isEmpty() && !announced.isEmpty() && call["kind"] == "execute"
                && !call.contains("name") && !call.contains("rawInput")
                && announced["_meta"]["is_mcp_tool_call"].toBool()
                && allowsMcpTool(raw["server"].toString(), raw["tool"].toString());
        } else {
            allowed = (m_broker && !m_broker->namedTool(id(), call).isEmpty())
                || (m_externalHexAttached && matchesNamedTool(call, QStringLiteral("hex"),
                    {"list_meetings", "get_transcript", "search_transcripts", "get_meeting_notes", "get_chapters"}))
                || (!m_externalHexAttached && m_hexAttached && matchesNamedTool(call, QStringLiteral("hex"),
                    {"list_meetings", "get_transcript", "search_transcripts"}))
                || (m_meetingsAttached && matchesNamedTool(call, QStringLiteral("hexpert-meetings"),
                    {"meeting_status", "record_meeting", "stop_meeting"}));
        }
    }
    if (allowed) {
        if (const auto decision = onceOption(params, true))
            return *decision;
    }
    m_refused = true;
    if (const auto reject = onceOption(params, false))
        return *reject;
    return cancelled;
}

void AgentSession::receive(const QJsonObject &message, bool duplicateKeys) {
    const auto method = message["method"].toString();
    const auto params = message["params"];
    if (!method.isEmpty() && message.contains("id")) {
        const auto rpcId = message["id"];
        QJsonObject reply{{"id", rpcId}};
        if (method == "session/request_permission") {
            m_acted = true;
            if (m_state != Prompting) {
                reply.insert("result", cancelledOutcome());
            } else if (m_turnAllowConnectors) {
                const auto paramObj = params.toObject();
                if (requestConnectorReview(rpcId, paramObj, duplicateKeys))
                    return;
                const auto decision = onceOption(paramObj, false);
                reply.insert("result", decision ? *decision : cancelledOutcome());
            } else {
                reply.insert("result", permission(params.toObject(), duplicateKeys));
            }
        } else {
            reply.insert("error", QJsonObject{{"code", -32601}, {"message", "Method not supported"}});
        }
        write(reply);
        return;
    }
    if (method == "$/cancel_request" && !message.contains("id")) {
        const auto requestId = params["requestId"];
        if (m_pendingConnector.active && !requestId.isUndefined() && !requestId.isNull()
            && m_pendingConnector.rpcId == requestId)
            cancelPendingConnector(true, false);
        return;
    }
    if (method == "session/update" && params["sessionId"].isString() && params["sessionId"].toString() == m_session
        && m_state == Prompting) {
        const auto update = params["update"].toObject();
        const auto kind = update["sessionUpdate"].toString();
        m_acted |= kind == "agent_message_chunk" || kind == "tool_call" || kind == "tool_call_update";
        if (kind == "agent_message_chunk") {
            const auto messageId = update["messageId"].toString();
            if (!messageId.isEmpty() && messageId == m_cutOffMessageId)
                return;
            if (!messageId.isEmpty())
                m_messageId = messageId;
            const auto content = update["content"];
            if (content["type"] == "text") {
                const auto text = content["text"].toString();
                if (!text.isEmpty()) {
                    if (!m_turnRepliesOnly || m_replying) {
                        deliverText(text);
                    } else {
                        m_unsettledText += text;
                        if (m_unsettledText.size() > longestNarration)
                            deliverUnsettledText();
                    }
                }
            }
        } else if (kind == "tool_call" || kind == "tool_call_update") {
            const auto callId = update["toolCallId"].toString();
            if (callId.isEmpty())
                return;
            const bool isStart = kind == "tool_call";
            if (isStart) {
                m_unsettledText.clear();
                m_replying = false;
                if (m_replyPosition == ReplyPosition::Text)
                    m_replyPosition = ReplyPosition::AfterTool;
            }
            const auto status = update["status"].toString();
            const bool terminal = isTerminalToolStatus(status);
            if (m_turnAllowConnectors) {
                if (duplicateKeys) {
                    m_connectors.remove(callId);
                    if (m_connectorUpdates.size() < 64 || m_connectorUpdates.contains(callId))
                        m_connectorUpdates[callId].terminal = true;
                    if (m_pendingConnector.active && m_pendingConnector.callId == callId)
                        cancelPendingConnector(true, false);
                } else if (isStart && !terminal) {
                    if (m_pendingConnector.active && m_pendingConnector.callId == callId)
                        cancelPendingConnector(true, false);
                    m_connectors.remove(callId);
                    if (const auto summary = parseConnectorAnnouncement(update); summary && m_connectors.size() < 64)
                        m_connectors.insert(callId, {*summary});
                    if (m_connectorUpdates.size() < 64 || m_connectorUpdates.contains(callId)) {
                        AnnouncedToolMeta meta;
                        meta.terminal = false;
                        meta.hasName = update.contains("name") && update["name"].isString();
                        meta.name = update["name"].toString();
                        meta.hasRawInput = update.contains("rawInput");
                        meta.rawInput = update["rawInput"];
                        m_connectorUpdates.insert(callId, meta);
                    }
                } else if (update.contains("rawInput") || update.contains("name") || terminal) {
                    m_connectors.remove(callId);
                    if (m_connectorUpdates.size() < 64 || m_connectorUpdates.contains(callId))
                        m_connectorUpdates[callId].terminal = true;
                    if (m_pendingConnector.active && m_pendingConnector.callId == callId)
                        cancelPendingConnector(true, false);
                }
            }
            if (terminal) {
                m_announced.remove(callId);
                finishActivity(callId);
            } else {
                if (!m_turnAllowConnectors && (m_broker || m_hexAttached || m_meetingsAttached)) {
                    if (isStart) {
                        m_announced.remove(callId);
                        if (!duplicateKeys && m_announced.size() < 64)
                            m_announced.insert(callId, update);
                    } else if (duplicateKeys || update.contains("rawInput") || update.contains("name") || update.contains("args")) {
                        m_announced.remove(callId);
                    }
                }
                const auto tool = recognizedAllowedTool(update, callId);
                if (isStart || !tool.isEmpty())
                    trackActivity(callId, tool);
            }
        }
        return;
    }
    if (!method.isEmpty())
        return;
    const int id = message["id"].toInt(-1);
    if (m_state == Cancelling) {
        if (id == m_prompt) {
            m_timeout.stop();
            m_state = Ready;
            if (std::exchange(m_prepareAfterCancel, false) && !prepareOptions())
                return;
            emit changed();
        }
        return;
    }
    if (m_state == Prompting && !m_redirect.isEmpty() && id == m_prompt) {
        m_earlyReply = message;
        return;
    }
    if (id != (m_state == Prompting && m_redirect.isEmpty() ? m_prompt : m_sequence))
        return;
    if (!message["result"].isObject()) {
        const bool hasError = message["error"].isObject();
        const auto rpcError = hasError ? parseRpcError(message["error"].toObject()) : RpcError{};
        if (m_state == Connecting && hasError && !rpcError.usageLimited && !m_mcpFallback && m_sentMcpServers) {
            m_mcpFallback = true;
            m_sentMcpServers = false;
            m_hexAttached = false;
            m_externalHexAttached = false;
            m_meetingsAttached = false;
            if (m_broker)
                m_broker->disconnectProvider(this->id());
            request(Connecting, "session/new", {{"cwd", m_directory}, {"mcpServers", QJsonArray{}}});
            return;
        }
        if (m_state == Configuring && hasError && !rpcError.usageLimited) {
            const auto pending = std::exchange(m_pendingOption, {});
            if (message["error"]["code"].toInt() == -32601)
                m_optionsUnsupported = true;
            else if (!pending.id.isEmpty())
                m_rejectedOptions.insert(rejectKey(pending.category, pending.model, pending.id, pending.value));
            if (m_preparing)
                stepPrepare(true);
            else
                configure();
            return;
        }
        fail(rpcError.message, rpcError.usageLimited);
        return;
    }
    const auto result = message["result"];
    if (m_state == Initializing) {
        if (result["protocolVersion"].toInt() != 1) {
            fail(tr("This provider needs ACP version 1."));
            return;
        }
        m_steering = result["_meta"]["steering"]["supported"].toBool();
        m_supportsImage = result["agentCapabilities"]["promptCapabilities"]["image"].toBool();
        m_mcpFallback = false;
        m_sentMcpServers = false;
        m_hexAttached = false;
        m_externalHexAttached = false;
        m_meetingsAttached = m_configuredServers && m_meetingsAttached;
        QJsonArray servers;
        const auto agentCaps = result["agentCapabilities"];
        const auto mcpCaps = agentCaps["mcpCapabilities"];
        const bool mcpDisabled = (agentCaps["mcp"].isBool() && !agentCaps["mcp"].toBool())
            || (mcpCaps.isObject() && mcpCaps["stdio"].isBool() && !mcpCaps["stdio"].toBool());
        if (!mcpDisabled && !m_configuredServers) {
            if (m_broker) {
                servers = connectBroker();
            } else if (m_searchTranscripts) {
                if (m_externalTranscripts) {
                    if (const auto hex = externalHexMcpServer(); !hex.isEmpty()) {
                        servers.append(hex);
                        m_hexAttached = true;
                        m_externalHexAttached = true;
                    }
                } else if (const auto hex = hexpertMcpServer(QStringLiteral("hex"), QStringLiteral("transcripts")); !hex.isEmpty()) {
                    servers.append(hex);
                    m_hexAttached = true;
                }
            }
        }
        m_sentMcpServers = !servers.isEmpty();
        request(Connecting, "session/new", {{"cwd", m_directory}, {"mcpServers", servers}});
    } else if (m_state == Connecting) {
        m_session = result["sessionId"].toString();
        if (m_session.isEmpty()) {
            fail(tr("The provider returned an invalid reply."));
            return;
        }
        if (result["configOptions"].isArray())
            updateOptions(result["configOptions"].toArray(), true);
        configure();
    } else if (m_state == Configuring) {
        const auto pending = std::exchange(m_pendingOption, {});
        bool updated = false;
        if (result["configOptions"].isArray())
            updated = updateOptions(result["configOptions"].toArray(), false);
        if (!updated && !pending.id.isEmpty()) {
            for (auto &entry : m_options) {
                auto option = entry.toMap();
                if (option["id"].toString() == pending.id) {
                    option["current"] = pending.value;
                    entry = option;
                    break;
                }
            }
        }
        if (!pending.id.isEmpty()) {
            for (const auto &entry : std::as_const(m_options)) {
                const auto option = entry.toMap();
                if (option["id"].toString() == pending.id) {
                    if (option["current"].toString() != pending.value)
                        m_rejectedOptions.insert(rejectKey(pending.category, pending.model, pending.id, pending.value));
                    break;
                }
            }
        }
        if (m_preparing) {
            if (pending.category == "model" && activeModel() == pending.value)
                recordDefaults(true);
            stepPrepare(true);
        } else {
            configure();
        }
    } else if (m_state == Prompting && !m_redirect.isEmpty()) {
        const auto text = std::exchange(m_redirect, {});
        const auto reply = std::exchange(m_earlyReply, {});
        if (result["outcome"] == "injected") {
            if (!reply.isEmpty())
                receive(reply);
        } else if (result["outcome"] == "promptRequired" && result["reason"] == "noRunningTurn") {
            m_state = Ready;
            prompt(text);
        } else {
            fail(result["message"].toString(tr("The provider did not confirm the correction. Check the result before retrying.")));
        }
    } else if (m_state == Prompting) {
        const auto stopReason = result["stopReason"].toString();
        m_timeout.stop();
        m_announced.clear();
        clearConnectorState(true);
        if (stopReason != "cancelled")
            deliverUnsettledText();
        if (m_state != Prompting)
            return;
        resetTurnOutputState(false);
        clearActivity(true);
        if (m_state != Prompting)
            return;
        m_state = Ready;
        // Some providers end the whole turn when one of their own tools is refused.
        if (stopReason == "cancelled" && m_refused && m_continued < 2) {
            ++m_continued;
            prompt("That tool isn't allowed here, so it didn't run. Finish the request without it, using only the tools you were given.");
            m_acted = true;
            return;
        }
        m_continued = 0;
        emit completed(stopReason);
    }
}

bool AgentSession::updateOptions(const QJsonArray &options, bool replaceIfEmpty) {
    QVariantList parsed;
    for (const QJsonValue option : options) {
        const auto key = option["id"].toString();
        const auto category = normalizeCategory(option["category"].toString(), key);
        if (option["type"] != "select" || key.isEmpty() || !option["currentValue"].isString()
            || (category != "model" && !isEffortCategory(category) && category != "speed"))
            continue;
        QVariantList choices;
        QSet<QString> seen;
        for (const QJsonValue group : option["options"].toArray()) {
            for (const QJsonValue choice : group["options"].toArray(QJsonArray{group})) {
                const auto value = choice["value"].toString();
                if (value.isEmpty() || seen.contains(value))
                    continue;
                seen.insert(value);
                const auto label = choice["name"].toString();
                choices.append(QVariantMap{{"label", label.isEmpty() ? value : label}, {"value", value}});
            }
        }
        if (choices.isEmpty())
            continue;
        const auto optionName = option["name"].toString();
        QVariantMap entry{{"id", key}, {"name", optionName.isEmpty() ? key : optionName}, {"category", category},
                          {"choices", choices}, {"current", option["currentValue"].toString()}};
        if (category != "model") {
            parsed.append(entry);
            continue;
        }
        if (id() == "claude") {
            QVariantList concrete;
            for (const auto &item : choices)
                if (item.toMap()["value"].toString().toLower() != "default")
                    concrete.append(item);
            if (!concrete.isEmpty())
                choices = concrete;
        }
        entry.insert("models", choices);
        parsed.prepend(entry);
    }
    if (parsed.isEmpty() && !replaceIfEmpty)
        return false;
    markModels(parsed, m_spec);
    m_options = parsed;
    return true;
}

void AgentSession::markModels(QVariantList &options, const QJsonObject &spec) {
    // The fastest that got Hexpert's spoken questions and desktop tasks right. The Mac has the same list in `AgentSpec`.
    static const QHash<QString, QString> recommended{
        {"claude", "fable"}, {"codex", "gpt-6.2-sol"}, {"grok", "grok-4.6"}, {"antigravity", "gemini-4-hydrogen"}};
    const auto best = recommended.value(spec["id"].toString());
    const auto disabled = spec["disabledModels"].toVariant().toStringList();
    for (auto &item : options) {
        auto option = item.toMap();
        if (option["category"] != "model")
            continue;
        const auto saved = spec["options"][option["id"].toString()].toString();
        QVariantList models, all, visible;
        for (const auto &entry : option["models"].toList()) {
            auto choice = entry.toMap();
            const auto value = choice["value"].toString();
            const bool enabled = !disabled.contains(value);
            choice.remove("enabled");
            if (value == best)
                choice.insert("recommended", true);
            all.append(choice);
            if (enabled || value == saved)
                visible.append(choice);
            choice.insert("enabled", enabled);
            models.append(choice);
        }
        option.insert("models", models);
        option.insert("choices", visible.isEmpty() ? all : visible);
        item = option;
    }
}

QJsonObject AgentSession::selectedOptions() const {
    QJsonObject result;
    for (const auto &option : m_options)
        result.insert(option.toMap()["id"].toString(), option.toMap()["current"].toString());
    return result;
}

QString AgentSession::activeModel() const {
    for (const auto &entry : m_options) {
        const auto option = entry.toMap();
        if (option["category"].toString() == "model")
            return option["current"].toString();
    }
    return {};
}

QString AgentSession::defaultModelValue(const QVariantMap &option) const {
    const auto key = option["id"].toString();
    const auto models = option.contains("models") ? option["models"].toList() : option["choices"].toList();
    if (models.isEmpty())
        return option["current"].toString();
    const auto saved = m_spec["options"][key].toString();
    if (!saved.isEmpty()) {
        for (const auto &item : models)
            if (item.toMap()["value"].toString() == saved)
                return saved;
    }
    const auto baseline = m_defaults.value(key, option["current"].toString());
    for (const auto &item : models) {
        const auto map = item.toMap();
        if (map["value"].toString() == baseline && map.value("enabled", true).toBool())
            return baseline;
    }
    for (const auto &item : models) {
        const auto map = item.toMap();
        if (map.value("enabled", true).toBool())
            return map["value"].toString();
    }
    return models.first().toMap()["value"].toString();
}

bool AgentSession::isRejected(const QString &category, const QString &key, const QString &value) const {
    return m_rejectedOptions.contains(rejectKey(category, activeModel(), key, value));
}

void AgentSession::recordDefaults(bool onlyMissing) {
    if (!onlyMissing)
        m_defaults.clear();
    for (const auto &entry : std::as_const(m_options)) {
        const auto option = entry.toMap();
        const auto key = option["id"].toString();
        if (!key.isEmpty() && (!onlyMissing || !m_defaults.contains(key)))
            m_defaults.insert(key, option["current"].toString());
    }
}

void AgentSession::sendSetOption(const QString &key, const QString &category, const QString &value) {
    m_pendingOption = {key, category, value, activeModel()};
    request(Configuring, "session/set_config_option", {{"sessionId", m_session}, {"configId", key}, {"value", value}});
}

void AgentSession::configure() {
    if (!m_optionsUnsupported) {
        for (const auto &entry : std::as_const(m_options)) {
            const auto option = entry.toMap();
            const auto key = option["id"].toString();
            const auto category = option["category"].toString();
            if (m_configured.contains(key))
                continue;
            m_configured.insert(key);
            const auto current = option["current"].toString();
            QString target;
            if (category == "model") {
                target = defaultModelValue(option);
            } else {
                const auto values = choiceValues(option);
                const auto wanted = m_spec["options"][key].toString();
                target = values.contains(wanted) ? wanted : values.contains(current) ? current
                    : (values.isEmpty() ? QString{} : values.first());
            }
            if (!target.isEmpty() && target != current && !isRejected(category, key, target)) {
                sendSetOption(key, category, target);
                return;
            }
        }
    }
    recordDefaults(false);
    m_timeout.stop();
    m_state = Ready;
    emit changed();
}

bool AgentSession::prepareOptions(const QJsonObject &computerUse, bool preserveEffort) {
    if (m_state == Prompting)
        return true;
    if (m_state == Offline || m_state == Initializing || m_state == Connecting || (m_state == Configuring && !m_preparing))
        return false;
    if (m_state == Configuring && m_preparing) {
        if (m_prepareComputerUse != computerUse || m_preparePreserveEffort != preserveEffort) {
            m_prepareComputerUse = computerUse;
            m_preparePreserveEffort = preserveEffort;
            m_prepareAttempted.clear();
            m_prepareTargets.clear();
        }
        return false;
    }
    if (m_optionsUnsupported || m_options.isEmpty())
        return true;
    m_prepareComputerUse = computerUse;
    m_preparePreserveEffort = preserveEffort;
    m_prepareAttempted.clear();
    m_prepareTargets.clear();
    m_preparing = true;
    if (stepPrepare(false))
        return false;
    m_preparing = false;
    return true;
}

bool AgentSession::stepPrepare(bool emitWhenDone) {
    if (!m_optionsUnsupported) {
        const bool forDesktop = !m_prepareComputerUse.isEmpty() && m_prepareComputerUse.value("enabled").toBool(true);
        int modelIdx = -1;
        int effortIdx = -1;
        int speedIdx = -1;
        for (int i = 0; i < m_options.size(); ++i) {
            const auto category = m_options[i].toMap()["category"].toString();
            if (modelIdx < 0 && category == "model")
                modelIdx = i;
            else if (effortIdx < 0 && isEffortCategory(category))
                effortIdx = i;
            else if (speedIdx < 0 && category == "speed")
                speedIdx = i;
        }
        QString customModel;
        if (forDesktop && modelIdx >= 0) {
            const auto requested = m_prepareComputerUse.value("model").toString().trimmed();
            if (!requested.isEmpty() && hasSelectableModel(m_options[modelIdx].toMap(), requested))
                customModel = requested;
        }
        const bool applyDesktopOverrides = forDesktop && (modelIdx < 0 || !customModel.isEmpty());

        if (modelIdx >= 0) {
            const auto option = m_options[modelIdx].toMap();
            const auto key = option["id"].toString();
            const auto current = option["current"].toString();
            const auto target = customModel.isEmpty() ? defaultModelValue(option) : customModel;
            if (!target.isEmpty() && target != current && !m_prepareAttempted.contains(key)
                && !isRejected(QStringLiteral("model"), key, target)) {
                m_prepareAttempted.insert(key);
                m_prepareTargets.insert(key, target);
                sendSetOption(key, QStringLiteral("model"), target);
                return true;
            }
        }
        if (effortIdx >= 0) {
            const auto option = m_options[effortIdx].toMap();
            const auto key = option["id"].toString();
            const auto category = option["category"].toString();
            const auto current = option["current"].toString();
            const auto custom = applyDesktopOverrides ? m_prepareComputerUse.value("effort").toString().trimmed() : QString{};
            const auto target = resolvedDesktopEffort(
                option, custom, m_spec["options"][key].toString(), m_defaults.value(key), m_preparePreserveEffort);
            if (!target.isEmpty() && target != current && !m_prepareAttempted.contains(key)
                && !isRejected(category, key, target)) {
                m_prepareAttempted.insert(key);
                m_prepareTargets.insert(key, target);
                sendSetOption(key, category, target);
                return true;
            }
        }
        if (speedIdx >= 0) {
            const auto option = m_options[speedIdx].toMap();
            const auto key = option["id"].toString();
            const auto category = option["category"].toString();
            const auto current = option["current"].toString();
            const bool fastMode = m_prepareComputerUse.value("fastMode").toBool(true);
            const auto target = resolvedDesktopSpeed(
                option, applyDesktopOverrides, fastMode, m_spec["options"][key].toString(), m_defaults.value(key));
            if (!target.isEmpty() && target != current && !m_prepareAttempted.contains(key)
                && !isRejected(category, key, target)) {
                m_prepareAttempted.insert(key);
                m_prepareTargets.insert(key, target);
                sendSetOption(key, category, target);
                return true;
            }
        }
        for (auto it = m_prepareTargets.constBegin(); it != m_prepareTargets.constEnd(); ++it) {
            for (const auto &entry : std::as_const(m_options)) {
                const auto option = entry.toMap();
                if (option["id"].toString() == it.key()) {
                    if (option["current"].toString() != it.value())
                        m_rejectedOptions.insert(rejectKey(option["category"].toString(), activeModel(), it.key(), it.value()));
                    break;
                }
            }
        }
    }
    m_preparing = false;
    m_prepareAttempted.clear();
    m_prepareTargets.clear();
    if (emitWhenDone) {
        m_timeout.stop();
        m_state = Ready;
        emit changed();
    }
    return false;
}
