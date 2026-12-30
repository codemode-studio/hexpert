#include "agentsession.h"
#include "actions.h"
#include "background.h"
#include "desktop.h"
#include "habits.h"
#include "providers.h"
#include "settings.h"
#include "toolbroker.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace {
QString providerScript() {
    const auto found = QFINDTESTDATA("optionprovider.py");
    return found.isEmpty() ? QDir::current().filePath(QStringLiteral("linux/tests/optionprovider.py")) : found;
}

QJsonObject makeSpec(const QString &id, const QString &mode, const QJsonObject &options = {},
                     const QJsonArray &disabledModels = {}) {
    return {{"id", id}, {"name", id}, {"command", QStringLiteral("/usr/bin/python3")},
            {"args", QJsonArray{QStringLiteral("-u"), providerScript(), mode}},
            {"options", options}, {"disabledModels", disabledModels}};
}

QJsonObject fullComputerUse(const QJsonValue &model, const QJsonValue &effort = QJsonValue::Null,
                            bool fastMode = true, bool enabled = true) {
    return {{"enabled", enabled}, {"autonomy", QStringLiteral("autonomous")}, {"allowedApps", QJsonArray{}},
            {"allowInteraction", true}, {"showCursor", true}, {"model", model}, {"effort", effort},
            {"fastMode", fastMode}};
}

QJsonObject runPrompt(AgentSession &session, const QString &text, const QJsonObject &computerUse = {},
                      bool preserveEffort = false, int *prepareCalls = nullptr) {
    bool inPrepare = false;
    bool reentered = false;
    int calls = 0;
    bool sent = false;
    QString reply;
    bool done = false;
    QString completionReason;

    auto advance = [&] {
        if (inPrepare) {
            reentered = true;
            return;
        }
        if (sent || !session.error().isEmpty() || !session.ready())
            return;
        inPrepare = true;
        ++calls;
        const bool ok = session.prepareOptions(computerUse, preserveEffort);
        inPrepare = false;
        if (!ok)
            return;
        sent = true;
        session.prompt(text);
    };

    const auto c1 = QObject::connect(&session, &AgentSession::changed, &session, advance);
    const auto c2 = QObject::connect(&session, &AgentSession::chunk, &session, [&](const QString &chunk) {
        reply += chunk;
    });
    const auto c3 = QObject::connect(&session, &AgentSession::completed, &session, [&](const QString &reason) {
        completionReason = reason;
        done = true;
    });

    advance();
    const bool finished = QTest::qWaitFor([&] { return done || !session.error().isEmpty(); }, 5000);
    QObject::disconnect(c1);
    QObject::disconnect(c2);
    QObject::disconnect(c3);

    if (prepareCalls)
        *prepareCalls = calls;
    if (!finished || reentered || !session.error().isEmpty() || completionReason != "end_turn")
        return {{"_failed", true}, {"_reentered", reentered}, {"_error", session.error()}, {"_reason", completionReason}};
    return QJsonDocument::fromJson(reply.toUtf8()).object();
}

QJsonObject namedCheck(const QString &name, const QString &kind = QStringLiteral("other"), bool useTitle = false,
                       const QString &sessionId = QStringLiteral("local")) {
    QJsonObject call{{"kind", kind}};
    call.insert(useTitle ? QStringLiteral("title") : QStringLiteral("name"), name);
    return {{"permission", QJsonObject{{"sessionId", sessionId}, {"toolCall", call}}}};
}

QJsonObject codexCheck(const QString &callId, const QString &server, const QString &tool, bool announce = true,
                       const QString &kind = QStringLiteral("execute"), bool isMcpCall = true) {
    QJsonObject check{
        {"permission", QJsonObject{
            {"_meta", QJsonObject{{"is_mcp_tool_approval", true}}},
            {"toolCall", QJsonObject{{"toolCallId", callId}, {"kind", kind}}},
        }}
    };
    if (announce) {
        check.insert("announce", QJsonObject{
            {"sessionUpdate", QStringLiteral("tool_call")},
            {"toolCallId", callId},
            {"_meta", QJsonObject{{"is_mcp_tool_call", isMcpCall}}},
            {"rawInput", QJsonObject{{"server", server}, {"tool", tool}}},
        });
    }
    return check;
}

QJsonObject antigravityCheck(const QString &callId, const QString &server, const QString &tool, bool announce = true,
                             bool tamper = false) {
    const QJsonObject raw{{"ServerName", server}, {"ToolName", tool}, {"Arguments", QJsonObject{}}};
    const QJsonObject announcedRaw = tamper
        ? QJsonObject{{"ServerName", server}, {"ToolName", QStringLiteral("list_meetings")}, {"Arguments", QJsonObject{}}}
        : raw;
    QJsonObject check{
        {"permission", QJsonObject{
            {"toolCall", QJsonObject{
                {"toolCallId", callId}, {"name", QStringLiteral("call_mcp_tool")},
                {"kind", QStringLiteral("execute")}, {"args", raw}, {"rawInput", raw},
            }},
        }}
    };
    if (announce) {
        check.insert("announce", QJsonObject{
            {"sessionUpdate", QStringLiteral("tool_call")},
            {"toolCallId", callId}, {"name", QStringLiteral("call_mcp_tool")},
            {"kind", QStringLiteral("execute")}, {"args", announcedRaw}, {"rawInput", announcedRaw},
        });
    }
    return check;
}

QString outcomeChoice(const QJsonValue &outcome) {
    const auto obj = outcome.toObject();
    return obj["outcome"].toString() == "selected" ? obj["optionId"].toString() : obj["outcome"].toString();
}

struct EnvVarGuard {
    QByteArray name;
    QByteArray saved;
    bool hadValue = false;
    explicit EnvVarGuard(const char *key)
        : name(key), saved(qgetenv(key)), hadValue(qEnvironmentVariableIsSet(key)) {}
    EnvVarGuard(const char *key, const QByteArray &value) : EnvVarGuard(key) {
        qputenv(key, value);
    }
    ~EnvVarGuard() {
        if (hadValue)
            qputenv(name.constData(), saved);
        else
            qunsetenv(name.constData());
    }
};

using EnvPathGuard = struct EnvPathGuardImpl;
struct EnvPathGuardImpl : EnvVarGuard {
    explicit EnvPathGuardImpl(const QByteArray &path) : EnvVarGuard("PATH", path) {}
};

bool writeFile(const QString &path, const QByteArray &contents) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size();
}

bool writeExecutableScript(const QString &path, const QByteArray &contents) {
    return writeFile(path, contents)
        && QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

bool writeFakeExecutable(const QString &path) {
    return writeExecutableScript(path, "#!/bin/sh\nexit 0\n");
}

QByteArray fakeAcpProviderScript(const QByteArray &sourceTag, const QByteArray &lookupTool) {
    return QByteArray(
        "#!/bin/sh\n"
        "exec /usr/bin/python3 -u -c '\n"
        "import json, os, shutil, sys\n"
        "def send(**msg):\n"
        "    print(json.dumps({\"jsonrpc\": \"2.0\", **msg}), flush=True)\n"
        "for line in sys.stdin:\n"
        "    req = json.loads(line)\n"
        "    method = req.get(\"method\")\n"
        "    if method == \"session/cancel\":\n"
        "        break\n"
        "    seq = req[\"id\"]\n"
        "    if method == \"initialize\":\n"
        "        send(id=seq, result={\"protocolVersion\": 1})\n"
        "    elif method == \"session/new\":\n"
        "        send(id=seq, result={\"sessionId\": \"local\"})\n"
        "    elif method == \"session/prompt\":\n"
        "        raw_path = os.environ.get(\"PATH\", \"\")\n"
        "        keys = [k for k in (\"ANTHROPIC_API_KEY\", \"OPENAI_API_KEY\", \"XAI_API_KEY\", \"GEMINI_API_KEY\", \"GOOGLE_API_KEY\") if k in os.environ]\n"
        "        payload = {\n"
        "            \"source\": \"") + sourceTag + QByteArray("\",\n"
        "            \"args\": sys.argv[1:],\n"
        "            \"pathRaw\": raw_path,\n"
        "            \"pathEntries\": raw_path.split(\":\") if raw_path else [],\n"
        "            \"helperFound\": shutil.which(\"") + lookupTool + QByteArray("\") or \"\",\n"
        "            \"apiKeysPresent\": keys,\n"
        "        }\n"
        "        send(method=\"session/update\", params={\"sessionId\": \"local\", \"update\": {\"sessionUpdate\": \"agent_message_chunk\", \"content\": {\"type\": \"text\", \"text\": json.dumps(payload)}}})\n"
        "        send(id=seq, result={\"stopReason\": \"end_turn\"})\n"
        "    else:\n"
        "        send(id=seq, error={\"code\": -32601, \"message\": \"unsupported\"})\n"
        "' \"$@\"\n");
}

QString hexConfigPath() {
    return Settings::folder() + QStringLiteral("/config.json");
}

bool writeHexConfig(const QJsonObject &object) {
    return writeFile(hexConfigPath(), QJsonDocument(object).toJson());
}

void clearHexState() {
    QFile::remove(hexConfigPath());
    for (const auto &rel : {"bin", ".local/bin", ".cargo/bin", ".local/share/mise/shims", ".nix-profile/bin", "custom-hex", "path-hex"})
        QDir(QDir::home().filePath(rel)).removeRecursively();
}
}

class AgentSessionTest : public QObject {
    Q_OBJECT

private slots:
    void hiddenDesktopOffersOnlyItsBrowser() {
        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        const auto others = [&] {
            const auto names = Actions(settings, desktop, habits).tools().keys();
            return std::count_if(names.begin(), names.end(), [](const QString &name) {
                return name != "ask_user" && !name.startsWith("computer_");
            });
        };
        QVERIFY(others() > 0);
        qputenv("HEXPERT_HIDDEN_DESKTOP", "1");
        const auto hidden = others();
        qunsetenv("HEXPERT_HIDDEN_DESKTOP");
        QCOMPARE(hidden, 0);
    }
    void backgroundTasksRespectPrivateModeAndAskFirst() {
        Settings settings;
        Background background(settings);
        const QJsonObject handsFree{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}};
        QVERIFY(settings.save({{"privateMode", true}, {"computerUse", handsFree}}));
        QVERIFY(!background.start("Check the price").isEmpty());
        QVERIFY(settings.save({{"privateMode", false}, {"computerUse", QJsonObject{{"autonomy", "supervised"}}}}));
        QVERIFY(!background.start("Check the price").isEmpty());
        QVERIFY(!background.busy());
    }
    void exposesCategoryDeduplicatesGroupedChoicesAndFiltersClaudeDefault() {
        AgentSession session(makeSpec(QStringLiteral("claude"), QStringLiteral("claude-desktop"),
                                      {{"thinking", QStringLiteral("high")}}, {QStringLiteral("opus")}),
                             this);
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        QVERIFY2(session.error().isEmpty(), qPrintable(session.error()));

        const auto options = session.options();
        QCOMPARE(options.size(), 2); // sonnet has no speed option; unrelated "mode" option excluded
        const auto modelOpt = options[0].toMap();
        QCOMPARE(modelOpt["id"].toString(), QStringLiteral("model"));
        QCOMPARE(modelOpt["category"].toString(), QStringLiteral("model"));
        QCOMPARE(modelOpt["current"].toString(), QStringLiteral("sonnet"));

        // Claude omits "default" when concrete models exist, deduplicates "sonnet", hides disabled "opus" in choices.
        QStringList modelValues, visibleValues;
        for (const auto &item : modelOpt["models"].toList())
            modelValues.append(item.toMap()["value"].toString());
        for (const auto &item : modelOpt["choices"].toList())
            visibleValues.append(item.toMap()["value"].toString());
        QCOMPARE(modelValues, (QStringList{"sonnet", "opus", "haiku"}));
        QCOMPARE(visibleValues, (QStringList{"sonnet", "haiku"}));

        const auto effortOpt = options[1].toMap();
        QCOMPARE(effortOpt["id"].toString(), QStringLiteral("thinking"));
        QCOMPARE(effortOpt["category"].toString(), QStringLiteral("thought_level"));
        QCOMPARE(effortOpt["current"].toString(), QStringLiteral("high"));
    }

    void switchesModelFirstAppliesDesktopOverridesPreservesEffortAndRestoresDefaults() {
        // Default model resolves to sonnet (opus is disabled in assistant picker, still selectable for desktop).
        AgentSession session(makeSpec(QStringLiteral("claude"), QStringLiteral("claude-desktop"), {}, {QStringLiteral("opus")}),
                             this);
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        QVERIFY2(session.error().isEmpty(), qPrintable(session.error()));
        QCOMPARE(session.selectedOptions()["model"].toString(), QStringLiteral("sonnet"));

        // 1) Desktop task using disabled model "opus" with low effort + fastMode:
        //    switches model FIRST, then discovers "turbo" (speed) and applies effort + speed.
        const auto desktopOpus = fullComputerUse(QStringLiteral("opus"), QStringLiteral("low"), true);
        int calls = 0;
        const auto r1 = runPrompt(session, QStringLiteral("click"), desktopOpus, false, &calls);
        QVERIFY2(!r1.value("_failed").toBool(), qPrintable(QJsonDocument(r1).toJson(QJsonDocument::Compact)));
        QVERIFY(!r1.value("_reentered").toBool());
        QCOMPARE(calls, 2); // first call starts async apply, second call on changed() returns true
        QCOMPARE(r1["state"]["model"].toString(), QStringLiteral("opus"));
        QCOMPARE(r1["state"]["thinking"].toString(), QStringLiteral("low"));
        QCOMPARE(r1["state"]["turbo"].toString(), QStringLiteral("on"));
        QCOMPARE(session.selectedOptions()["model"].toString(), QStringLiteral("opus"));
        QCOMPARE(session.selectedOptions()["thinking"].toString(), QStringLiteral("low"));
        QCOMPARE(session.selectedOptions()["turbo"].toString(), QStringLiteral("on"));

        // Verify model was set BEFORE thinking and turbo after startup model=sonnet.
        const auto callLog1 = r1["calls"].toArray();
        QCOMPARE(callLog1.size(), 4);
        QCOMPARE(callLog1[0].toString(), QStringLiteral("model=sonnet"));
        QCOMPARE(callLog1[1].toString(), QStringLiteral("model=opus"));
        QCOMPARE(callLog1[2].toString(), QStringLiteral("thinking=low"));
        QCOMPARE(callLog1[3].toString(), QStringLiteral("turbo=on"));

        // Exposed options now include speed category for UI inspection.
        bool sawSpeed = false;
        for (const auto &entry : session.options()) {
            const auto map = entry.toMap();
            if (map["id"].toString() == "turbo" && map["category"].toString() == "speed")
                sawSpeed = true;
        }
        QVERIFY(sawSpeed);

        // 2) Repeated desktop task with identical options needs zero extra RPCs (ready immediately).
        calls = 0;
        const auto r2 = runPrompt(session, QStringLiteral("click again"), desktopOpus, false, &calls);
        QVERIFY(!r2.value("_failed").toBool());
        QCOMPARE(calls, 1);
        QCOMPARE(r2["calls"].toArray().size(), 4);

        // 3) Complex desktop task (preserveEffort=true) must NOT downgrade to "low"; uses baseline "high".
        const auto r3 = runPrompt(session, QStringLiteral("draw diagram"), desktopOpus, true);
        QVERIFY(!r3.value("_failed").toBool());
        QCOMPARE(r3["state"]["model"].toString(), QStringLiteral("opus"));
        QCOMPARE(r3["state"]["thinking"].toString(), QStringLiteral("high"));
        QCOMPARE(r3["state"]["turbo"].toString(), QStringLiteral("on"));

        // 4) Switch back to routine desktop task with fastMode=false and minimal effort.
        const auto desktopSlow = fullComputerUse(QStringLiteral("haiku"), QStringLiteral("minimal"), false);
        const auto r4 = runPrompt(session, QStringLiteral("scroll"), desktopSlow, false);
        QVERIFY(!r4.value("_failed").toBool());
        QCOMPARE(r4["state"]["model"].toString(), QStringLiteral("haiku"));
        QCOMPARE(r4["state"]["thinking"].toString(), QStringLiteral("minimal"));
        QCOMPARE(r4["state"]["turbo"].toString(), QStringLiteral("off"));

        // 5) Normal prompt ({}) restores default model ("sonnet") and baseline effort ("high"), skipping absent "turbo".
        const auto r5 = runPrompt(session, QStringLiteral("normal question"), {}, false);
        QVERIFY(!r5.value("_failed").toBool());
        QCOMPARE(r5["state"]["model"].toString(), QStringLiteral("sonnet"));
        QCOMPARE(r5["state"]["thinking"].toString(), QStringLiteral("high"));
        QCOMPARE(session.selectedOptions()["model"].toString(), QStringLiteral("sonnet"));
        QCOMPARE(session.selectedOptions()["thinking"].toString(), QStringLiteral("high"));
        QVERIFY(!session.selectedOptions().contains("turbo"));

        // 6) Desktop task with "Same as Assistant" (model: null) does NOT apply desktop effort/speed overrides.
        const auto sameModelDesktop = fullComputerUse(QJsonValue::Null, QStringLiteral("low"), true);
        const auto r6 = runPrompt(session, QStringLiteral("same model"), sameModelDesktop, false);
        QVERIFY(!r6.value("_failed").toBool());
        QCOMPARE(r6["state"]["model"].toString(), QStringLiteral("sonnet"));
        QCOMPARE(r6["state"]["thinking"].toString(), QStringLiteral("high"));

        // 7) Disabled computerUse section behaves like normal prompt.
        const auto disabledCu = fullComputerUse(QStringLiteral("haiku"), QStringLiteral("low"), true, false);
        const auto r7 = runPrompt(session, QStringLiteral("cu off"), disabledCu, false);
        QVERIFY(!r7.value("_failed").toBool());
        QCOMPARE(r7["state"]["model"].toString(), QStringLiteral("sonnet"));
        QCOMPARE(r7["state"]["thinking"].toString(), QStringLiteral("high"));
    }

    void clampsSavedFallbackEffortAcrossModelsAndPreservesHigherCustomEffort() {
        // Saved effort "max" isn't offered by sonnet (high/medium/low), so preserveEffort clamps to "high".
        AgentSession session(makeSpec(QStringLiteral("claude"), QStringLiteral("claude-desktop"),
                                      {{"thinking", QStringLiteral("max")}}),
                             this);
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        QVERIFY(session.error().isEmpty());

        // Routine desktop task on sonnet uses custom "low".
        const auto cuLow = fullComputerUse(QStringLiteral("sonnet"), QStringLiteral("low"), true);
        const auto r1 = runPrompt(session, QStringLiteral("routine"), cuLow, false);
        QVERIFY(!r1.value("_failed").toBool());
        QCOMPARE(r1["state"]["thinking"].toString(), QStringLiteral("low"));

        // Complex desktop task clamps saved "max" -> "high", overriding custom "low".
        const auto r2 = runPrompt(session, QStringLiteral("complex"), cuLow, true);
        QVERIFY(!r2.value("_failed").toBool());
        QCOMPARE(r2["state"]["thinking"].toString(), QStringLiteral("high"));

        // Explicit custom "high" with lower saved fallback isn't downgraded even on descending arrays.
        AgentSession s2(makeSpec(QStringLiteral("claude"), QStringLiteral("claude-desktop"),
                                 {{"thinking", QStringLiteral("minimal")}}),
                        this);
        s2.start();
        QVERIFY(QTest::qWaitFor([&] { return s2.ready() || !s2.error().isEmpty(); }, 5000));
        const auto cuHigh = fullComputerUse(QStringLiteral("opus"), QStringLiteral("high"), true);
        const auto r3 = runPrompt(s2, QStringLiteral("complex high"), cuHigh, true);
        QVERIFY(!r3.value("_failed").toBool());
        QCOMPARE(r3["state"]["thinking"].toString(), QStringLiteral("high"));

        // Normal prompt restores clamped "minimal" -> "low" on sonnet (which omits "minimal").
        const auto r4 = runPrompt(s2, QStringLiteral("normal"), {}, false);
        QVERIFY(!r4.value("_failed").toBool());
        QCOMPARE(r4["state"]["model"].toString(), QStringLiteral("sonnet"));
        QCOMPARE(r4["state"]["thinking"].toString(), QStringLiteral("low"));
    }

    void appliesDesktopEffortAndSpeedWhenProviderHasNoModelOption() {
        AgentSession session(makeSpec(QStringLiteral("custom"), QStringLiteral("no-model")), this);
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        QVERIFY2(session.error().isEmpty(), qPrintable(session.error()));
        QCOMPARE(session.options().size(), 2);
        QCOMPARE(session.options()[0].toMap()["category"].toString(), QStringLiteral("thought_level"));
        QCOMPARE(session.options()[1].toMap()["category"].toString(), QStringLiteral("speed"));

        // No model option -> desktop overrides apply even when computerUse.model is null!
        const auto cu = fullComputerUse(QJsonValue::Null, QStringLiteral("low"), true);
        const auto r1 = runPrompt(session, QStringLiteral("desktop"), cu, false);
        QVERIFY(!r1.value("_failed").toBool());
        QCOMPARE(r1["state"]["effort"].toString(), QStringLiteral("low"));
        QCOMPARE(r1["state"]["fast"].toString(), QStringLiteral("fast"));

        // Normal prompt restores baseline "high" and "standard".
        const auto r2 = runPrompt(session, QStringLiteral("normal"), {}, false);
        QVERIFY(!r2.value("_failed").toBool());
        QCOMPARE(r2["state"]["effort"].toString(), QStringLiteral("high"));
        QCOMPARE(r2["state"]["fast"].toString(), QStringLiteral("standard"));
    }

    void handlesUnsupportedSetOptionWithoutKillingSessionOrRetryStorm() {
        AgentSession session(makeSpec(QStringLiteral("codex"), QStringLiteral("unsupported-method"),
                                      {{"model", QStringLiteral("haiku")}, {"effort", QStringLiteral("low")}}),
                             this);
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        QVERIFY2(session.ready(), qPrintable(session.error()));
        QVERIFY(session.error().isEmpty());

        // -32601 on startup marks selection unsupported -> prepareOptions returns true immediately with 0 extra calls!
        const auto cu = fullComputerUse(QStringLiteral("haiku"), QStringLiteral("low"), true);
        int calls = 0;
        const auto r1 = runPrompt(session, QStringLiteral("first"), cu, false, &calls);
        QVERIFY(!r1.value("_failed").toBool());
        QCOMPARE(calls, 1);
        QCOMPARE(r1["calls"].toArray().size(), 1); // only the single initial startup probe

        const auto r2 = runPrompt(session, QStringLiteral("second"), {}, false, &calls);
        QVERIFY(!r2.value("_failed").toBool());
        QCOMPARE(calls, 1);
        QCOMPARE(r2["calls"].toArray().size(), 1); // still 1: zero retry storm
    }

    void avoidsRetryStormOnRejectedIgnoredAndOscillatingOptions() {
        // 1) Reject speed on sonnet (-32602), silently ignore model="broken", yet allow speed on opus!
        AgentSession session(makeSpec(QStringLiteral("codex"), QStringLiteral("reject-and-ignore")), this);
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        QVERIFY(session.error().isEmpty());

        // Try speed=on on sonnet (rejected with -32602) and model="broken" (silently ignored).
        const auto cuBroken = fullComputerUse(QStringLiteral("broken"), QStringLiteral("low"), true);
        const auto r1 = runPrompt(session, QStringLiteral("one"), cuBroken, false);
        QVERIFY(!r1.value("_failed").toBool());
        QCOMPARE(r1["state"]["model"].toString(), QStringLiteral("sonnet"));
        QCOMPARE(r1["state"]["effort"].toString(), QStringLiteral("low"));
        QCOMPARE(r1["state"]["turbo"].toString(), QStringLiteral("off"));
        const int countAfterFirst = r1["calls"].toArray().size();

        // Repeat exact same request -> zero additional set_config_option RPCs!
        int calls = 0;
        const auto r2 = runPrompt(session, QStringLiteral("two"), cuBroken, false, &calls);
        QVERIFY(!r2.value("_failed").toBool());
        QCOMPARE(calls, 1);
        QCOMPARE(r2["calls"].toArray().size(), countAfterFirst);

        // Switch to "opus" where turbo=on IS supported -> succeeds because rejection was scoped to sonnet!
        const auto cuOpus = fullComputerUse(QStringLiteral("opus"), QStringLiteral("low"), true);
        const auto r3 = runPrompt(session, QStringLiteral("three"), cuOpus, false);
        QVERIFY(!r3.value("_failed").toBool());
        QCOMPARE(r3["state"]["model"].toString(), QStringLiteral("opus"));
        QCOMPARE(r3["state"]["turbo"].toString(), QStringLiteral("on"));

        // 2) Oscillating provider (setting turbo=on reverts effort=high) must terminate cleanly without looping.
        AgentSession osc(makeSpec(QStringLiteral("codex"), QStringLiteral("oscillate")), this);
        osc.start();
        QVERIFY(QTest::qWaitFor([&] { return osc.ready() || !osc.error().isEmpty(); }, 5000));
        const auto cuOsc = fullComputerUse(QStringLiteral("haiku"), QStringLiteral("low"), true);
        const auto o1 = runPrompt(osc, QStringLiteral("osc1"), cuOsc, false);
        QVERIFY(!o1.value("_failed").toBool());
        QCOMPARE(o1["state"]["turbo"].toString(), QStringLiteral("on"));
        const int oscCalls = o1["calls"].toArray().size();

        // Repeated call must not re-attempt the reverted effort=low in a loop.
        int oscPrepareCalls = 0;
        const auto o2 = runPrompt(osc, QStringLiteral("osc2"), cuOsc, false, &oscPrepareCalls);
        QVERIFY(!o2.value("_failed").toBool());
        QCOMPARE(oscPrepareCalls, 1);
        QCOMPARE(o2["calls"].toArray().size(), oscCalls);
    }

    void tracksEmptyRepliesRepeatedPrepareCallsSteeringAndFatalErrors() {
        // 1) Provider returning {} on session/set_config_option + repeated prepareOptions while in-flight.
        AgentSession empty(makeSpec(QStringLiteral("codex"), QStringLiteral("empty-reply")), this);
        empty.start();
        QVERIFY(QTest::qWaitFor([&] { return empty.ready() || !empty.error().isEmpty(); }, 5000));
        const auto cu = fullComputerUse(QStringLiteral("haiku"), QStringLiteral("low"), true);
        QVERIFY(!empty.prepareOptions(cu, false));
        QVERIFY(!empty.prepareOptions(cu, false)); // safe repeated call while async applying
        QVERIFY(QTest::qWaitFor([&] { return empty.ready() || !empty.error().isEmpty(); }, 5000));
        QVERIFY(empty.prepareOptions(cu, false)); // now ready immediately
        QCOMPARE(empty.selectedOptions()["model"].toString(), QStringLiteral("haiku"));
        QCOMPARE(empty.selectedOptions()["effort"].toString(), QStringLiteral("low"));
        QCOMPARE(empty.selectedOptions()["turbo"].toString(), QStringLiteral("on"));

        // Restores defaults on normal prompt even with {} responses.
        const auto rNorm = runPrompt(empty, QStringLiteral("norm"), {}, false);
        QVERIFY(!rNorm.value("_failed").toBool());
        QCOMPARE(rNorm["state"]["model"].toString(), QStringLiteral("sonnet"));
        QCOMPARE(rNorm["state"]["effort"].toString(), QStringLiteral("high"));
        QCOMPARE(rNorm["state"]["turbo"].toString(), QStringLiteral("off"));

        // 2) Steering while Prompting: prepareOptions returns true immediately and preserves steering!
        AgentSession steer(makeSpec(QStringLiteral("codex"), QStringLiteral("steering")), this);
        steer.start();
        QVERIFY(QTest::qWaitFor([&] { return steer.ready() || !steer.error().isEmpty(); }, 5000));
        QString chunks;
        bool finished = false;
        connect(&steer, &AgentSession::chunk, this, [&](const QString &c) { chunks += c; });
        connect(&steer, &AgentSession::completed, this, [&](const QString &) { finished = true; });
        QVERIFY(steer.prepareOptions({}, false));
        steer.prompt(QStringLiteral("first turn"));
        QVERIFY(QTest::qWaitFor([&] { return chunks.contains("initial"); }, 5000));
        QVERIFY(steer.canRedirect());
        QVERIFY(steer.prepareOptions(cu, false)); // MUST return true without disrupting Prompting/steering
        QVERIFY(steer.canRedirect());
        steer.prompt(QStringLiteral("redirected"));
        QVERIFY(QTest::qWaitFor([&] { return finished; }, 5000));
        QVERIFY(chunks.contains("steered:redirected"));

        // 3) Fatal crash during prepareOptions emits changed() with error().
        AgentSession crash(makeSpec(QStringLiteral("codex"), QStringLiteral("crash-on-set")), this);
        crash.start();
        QVERIFY(QTest::qWaitFor([&] { return crash.ready() || !crash.error().isEmpty(); }, 5000));
        QSignalSpy changedSpy(&crash, &AgentSession::changed);
        QVERIFY(!crash.prepareOptions(cu, false));
        QCOMPARE(changedSpy.size(), 0); // no synchronous changed() emission
        QVERIFY(QTest::qWaitFor([&] { return !crash.error().isEmpty(); }, 5000));
        QVERIFY(changedSpy.size() >= 1);
        QVERIFY(!crash.ready());
    }

    void preservesExistingChoicesStartupAndHandlesClaudeDefaultAndMidFlightRetarget() {
        // Offline / not-yet-ready returns false.
        AgentSession offline(makeSpec(QStringLiteral("claude"), QStringLiteral("claude-desktop")), this);
        QVERIFY(!offline.prepareOptions({}, false));

        // Claude ignores desktop model="default" when concrete models exist (treats as Same as Assistant).
        offline.start();
        QVERIFY(QTest::qWaitFor([&] { return offline.ready() || !offline.error().isEmpty(); }, 5000));
        const auto cuDefault = fullComputerUse(QStringLiteral("default"), QStringLiteral("low"), true);
        const auto rDef = runPrompt(offline, QStringLiteral("claude default"), cuDefault, false);
        QVERIFY(!rDef.value("_failed").toBool());
        QCOMPARE(rDef["state"]["model"].toString(), QStringLiteral("sonnet"));
        QCOMPARE(rDef["state"]["thinking"].toString(), QStringLiteral("high"));

        // Mid-flight retarget: start switching to opus/low, immediately retarget to normal {} before reply -> converges to sonnet/high.
        const auto cuOpus = fullComputerUse(QStringLiteral("opus"), QStringLiteral("low"), true);
        QVERIFY(!offline.prepareOptions(cuOpus, false));
        QVERIFY(!offline.prepareOptions({}, false));
        QVERIFY(QTest::qWaitFor([&] { return offline.ready() || !offline.error().isEmpty(); }, 5000));
        QVERIFY(offline.error().isEmpty());
        QVERIFY(offline.prepareOptions({}, false));
        QCOMPARE(offline.selectedOptions()["model"].toString(), QStringLiteral("sonnet"));
        QCOMPARE(offline.selectedOptions()["thinking"].toString(), QStringLiteral("high"));

        // Existing provider.py "choices" mode keeps initial startup behavior intact.
        const auto legacyScript = QFINDTESTDATA("provider.py");
        const auto scriptPath = legacyScript.isEmpty() ? QDir::current().filePath(QStringLiteral("linux/tests/provider.py")) : legacyScript;
        const QJsonObject legacySpec{
            {"id", QStringLiteral("choices")}, {"name", QStringLiteral("choices")},
            {"command", QStringLiteral("/usr/bin/python3")}, {"args", QJsonArray{scriptPath, QStringLiteral("choices")}},
            {"options", QJsonObject{{"model", QStringLiteral("fast")}, {"speed", QStringLiteral("quick")}, {"effort", QStringLiteral("low")}}},
            {"disabledModels", QJsonArray{QStringLiteral("slow")}}
        };
        AgentSession legacy(legacySpec, this);
        legacy.start();
        QVERIFY(QTest::qWaitFor([&] { return legacy.ready() || !legacy.error().isEmpty(); }, 5000));
        QVERIFY2(legacy.error().isEmpty(), qPrintable(legacy.error()));
        QCOMPARE(legacy.selectedOptions()["model"].toString(), QStringLiteral("fast"));
        QCOMPARE(legacy.selectedOptions()["speed"].toString(), QStringLiteral("quick"));
        QCOMPARE(legacy.selectedOptions()["effort"].toString(), QStringLiteral("low"));
        QVERIFY(legacy.prepareOptions({}, false));
    }

    void wiresReadOnlyTranscriptServerAndEnforcesExactPermissions() {
        const auto hexpertBin = QCoreApplication::applicationDirPath() + "/hexpert";
        QVERIFY2(QFileInfo(hexpertBin).isExecutable(), qPrintable(hexpertBin));

        // Default session (no broker, both flags false) advertises nothing and denies meeting/transcript tools.
        AgentSession plain(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this);
        plain.start();
        QVERIFY(QTest::qWaitFor([&] { return plain.ready() || !plain.error().isEmpty(); }, 5000));
        QVERIFY2(plain.error().isEmpty(), qPrintable(plain.error()));
        const auto plainReply = runPrompt(plain, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
            namedCheck(QStringLiteral("mcp__hex__list_meetings")),
            namedCheck(QStringLiteral("mcp__hexpert-meetings__record_meeting")),
            namedCheck(QStringLiteral("mcp__hexpert-actions__ask_user")),
        }}}).toJson(QJsonDocument::Compact)));
        QVERIFY(!plainReply.value("_failed").toBool());
        QCOMPARE(plainReply["mcpServers"].toArray().size(), 0);
        for (const auto &outcome : plainReply["outcomes"].toArray())
            QCOMPARE(outcomeChoice(outcome), QStringLiteral("deny"));

        // meetingControls=true with broker=nullptr stays disabled (does not wire hexpert-meetings).
        AgentSession noBrokerControls(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, nullptr, false, true);
        noBrokerControls.start();
        QVERIFY(QTest::qWaitFor([&] { return noBrokerControls.ready() || !noBrokerControls.error().isEmpty(); }, 5000));
        const auto noBrokerReply = runPrompt(noBrokerControls, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
            namedCheck(QStringLiteral("mcp__hexpert-meetings__meeting_status")),
        }}}).toJson(QJsonDocument::Compact)));
        QVERIFY(!noBrokerReply.value("_failed").toBool());
        QCOMPARE(noBrokerReply["mcpServers"].toArray().size(), 0);
        QCOMPARE(outcomeChoice(noBrokerReply["outcomes"].toArray()[0]), QStringLiteral("deny"));

        // searchTranscripts=true with broker=nullptr wires only "hex" -> hexpert ["transcripts"].
        AgentSession transcripts(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, nullptr, true, false);
        transcripts.start();
        QVERIFY(QTest::qWaitFor([&] { return transcripts.ready() || !transcripts.error().isEmpty(); }, 5000));
        QVERIFY2(transcripts.error().isEmpty(), qPrintable(transcripts.error()));

        QJsonObject spoofNameOverTitle{
            {"permission", QJsonObject{
                {"toolCall", QJsonObject{{"name", QStringLiteral("rm -rf /")}, {"title", QStringLiteral("mcp__hex__list_meetings")}, {"kind", QStringLiteral("other")}}}
            }}
        };
        const QJsonArray checks{
            namedCheck(QStringLiteral("mcp__hex__list_meetings")),
            namedCheck(QStringLiteral("hex__get_transcript"), QStringLiteral("read"), true),
            namedCheck(QStringLiteral("mcp.hex.search_transcripts")),
            namedCheck(QStringLiteral("hex: search_transcripts"), QStringLiteral("other"), true),
            namedCheck(QStringLiteral("mcp__hex__search_transcripts"), QStringLiteral("execute")),
            namedCheck(QStringLiteral("mcp__hex__list_meetings"), QStringLiteral("edit")),
            namedCheck(QStringLiteral("mcp__hex__get_transcript"), QStringLiteral("delete")),
            namedCheck(QStringLiteral("mcp__hex__search_transcripts"), QStringLiteral("move")),
            namedCheck(QStringLiteral("mcp__hex__search_transcripts extra")),
            namedCheck(QStringLiteral("prefix mcp__hex__search_transcripts")),
            namedCheck(QStringLiteral("mcp__hex__record_meeting")),
            namedCheck(QStringLiteral("mcp__hex__update_settings")),
            namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
            namedCheck(QStringLiteral("mcp__hex__get_chapters")),
            namedCheck(QStringLiteral("mcp__hexpert-meetings__record_meeting")),
            namedCheck(QStringLiteral("mcp__other__list_meetings")),
            spoofNameOverTitle,
            namedCheck(QStringLiteral("mcp__hex__list_meetings"), QStringLiteral("other"), false, QStringLiteral("other-session")),
            codexCheck(QStringLiteral("c1"), QStringLiteral("hex"), QStringLiteral("search_transcripts")),
            codexCheck(QStringLiteral("c1"), QStringLiteral("hex"), QStringLiteral("search_transcripts"), false), // replay denied
            codexCheck(QStringLiteral("c2"), QStringLiteral("hex"), QStringLiteral("record_meeting")),
            codexCheck(QStringLiteral("c2b"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes")),
            codexCheck(QStringLiteral("c2c"), QStringLiteral("hex"), QStringLiteral("get_chapters")),
            codexCheck(QStringLiteral("c3"), QStringLiteral("hexpert-meetings"), QStringLiteral("record_meeting")),
            codexCheck(QStringLiteral("c4"), QStringLiteral("other"), QStringLiteral("list_meetings")),
        };
        const auto reply = runPrompt(transcripts, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", checks}}).toJson(QJsonDocument::Compact)));
        QVERIFY2(!reply.value("_failed").toBool(), qPrintable(QJsonDocument(reply).toJson(QJsonDocument::Compact)));
        const auto servers = reply["mcpServers"].toArray();
        QCOMPARE(servers.size(), 1);
        QCOMPARE(servers[0]["name"].toString(), QStringLiteral("hex"));
        QCOMPARE(servers[0]["command"].toString(), hexpertBin);
        QCOMPARE(servers[0]["args"].toArray(), QJsonArray{QStringLiteral("transcripts")});
        QCOMPARE(servers[0]["env"].toArray(), QJsonArray{});

        const QStringList expected{
            "allow", "allow", "allow", "allow",
            "deny", "deny", "deny", "deny",
            "deny", "deny", "deny", "deny", "deny", "deny", "deny", "deny", "deny",
            "cancelled",
            "allow", "deny", "deny", "deny", "deny", "deny", "deny",
        };
        const auto outcomes = reply["outcomes"].toArray();
        QCOMPARE(outcomes.size(), expected.size());
        for (int i = 0; i < expected.size(); ++i)
            QCOMPARE(outcomeChoice(outcomes[i]), expected[i]);

        // Antigravity call_mcp_tool permission validation for "hex" transcripts.
        AgentSession agy(makeSpec(QStringLiteral("antigravity"), QStringLiteral("mcp-probe")), this, nullptr, true, false);
        agy.start();
        QVERIFY(QTest::qWaitFor([&] { return agy.ready() || !agy.error().isEmpty(); }, 5000));
        const QJsonArray agyChecks{
            antigravityCheck(QStringLiteral("a1"), QStringLiteral("hex"), QStringLiteral("get_transcript")),
            antigravityCheck(QStringLiteral("a1"), QStringLiteral("hex"), QStringLiteral("get_transcript"), false),
            antigravityCheck(QStringLiteral("a2"), QStringLiteral("hex"), QStringLiteral("record_meeting")),
            antigravityCheck(QStringLiteral("a2b"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes")),
            antigravityCheck(QStringLiteral("a2c"), QStringLiteral("hex"), QStringLiteral("get_chapters")),
            antigravityCheck(QStringLiteral("a3"), QStringLiteral("hexpert-meetings"), QStringLiteral("meeting_status")),
            antigravityCheck(QStringLiteral("a4"), QStringLiteral("hex"), QStringLiteral("get_transcript"), true, true),
        };
        const auto agyReply = runPrompt(agy, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", agyChecks}}).toJson(QJsonDocument::Compact)));
        QVERIFY(!agyReply.value("_failed").toBool());
        const QStringList agyExpected{"allow", "deny", "deny", "deny", "deny", "deny", "deny"};
        for (int i = 0; i < agyExpected.size(); ++i)
            QCOMPARE(outcomeChoice(agyReply["outcomes"].toArray()[i]), agyExpected[i]);
    }

    void wiresMeetingControlsForPersonalAssistantOnlyWithBroker() {
        const auto hexpertBin = QCoreApplication::applicationDirPath() + "/hexpert";
        QVERIFY2(QFileInfo(hexpertBin).isExecutable(), qPrintable(hexpertBin));

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ToolBroker broker(actions);

        // broker!=nullptr with searchTranscripts=true, meetingControls=false wires ONLY hexpert-actions (no hex, no hexpert-meetings).
        AgentSession actionsOnly(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, &broker, true, false);
        actionsOnly.start();
        QVERIFY(QTest::qWaitFor([&] { return actionsOnly.ready() || !actionsOnly.error().isEmpty(); }, 5000));
        QVERIFY2(actionsOnly.error().isEmpty(), qPrintable(actionsOnly.error()));
        broker.begin(QStringLiteral("claude"), QStringLiteral("req-1"), QStringLiteral("test"));
        const auto onlyReply = runPrompt(actionsOnly, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
            namedCheck(QStringLiteral("mcp__hexpert-actions__ask_user")),
            namedCheck(QStringLiteral("mcp__hex__list_meetings")),
            namedCheck(QStringLiteral("mcp__hexpert-meetings__record_meeting")),
        }}}).toJson(QJsonDocument::Compact)));
        broker.end(QStringLiteral("claude"), QStringLiteral("req-1"));
        QVERIFY(!onlyReply.value("_failed").toBool());
        const auto onlyServers = onlyReply["mcpServers"].toArray();
        QCOMPARE(onlyServers.size(), 1);
        QCOMPARE(onlyServers[0]["name"].toString(), QStringLiteral("hexpert-actions"));
        QCOMPARE(outcomeChoice(onlyReply["outcomes"].toArray()[0]), QStringLiteral("allow"));
        QCOMPARE(outcomeChoice(onlyReply["outcomes"].toArray()[1]), QStringLiteral("deny"));
        QCOMPARE(outcomeChoice(onlyReply["outcomes"].toArray()[2]), QStringLiteral("deny"));
        actionsOnly.close();

        // broker!=nullptr with meetingControls=true wires both hexpert-actions and hexpert-meetings ("meeting-tools").
        AgentSession personal(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, &broker, false, true);
        personal.start();
        QVERIFY(QTest::qWaitFor([&] { return personal.ready() || !personal.error().isEmpty(); }, 5000));
        QVERIFY2(personal.error().isEmpty(), qPrintable(personal.error()));
        broker.begin(QStringLiteral("claude"), QStringLiteral("req-2"), QStringLiteral("record"));
        const QJsonArray checks{
            namedCheck(QStringLiteral("mcp__hexpert-actions__ask_user")),
            namedCheck(QStringLiteral("mcp__hexpert-meetings__meeting_status")),
            namedCheck(QStringLiteral("hexpert-meetings__record_meeting"), QStringLiteral("other"), true),
            namedCheck(QStringLiteral("mcp.hexpert-meetings.stop_meeting")),
            namedCheck(QStringLiteral("hexpert-meetings: record_meeting"), QStringLiteral("other"), true),
            namedCheck(QStringLiteral("mcp__hexpert-meetings__record_meeting"), QStringLiteral("execute")),
            namedCheck(QStringLiteral("mcp__hexpert-meetings__stop_meeting"), QStringLiteral("delete")),
            namedCheck(QStringLiteral("mcp__hexpert-meetings__record_meeting extra")),
            namedCheck(QStringLiteral("mcp__hexpert-meetings__list_meetings")),
            namedCheck(QStringLiteral("mcp__hex__list_meetings")),
            codexCheck(QStringLiteral("m1"), QStringLiteral("hexpert-meetings"), QStringLiteral("record_meeting")),
            codexCheck(QStringLiteral("m2"), QStringLiteral("hexpert-meetings"), QStringLiteral("list_meetings")),
            codexCheck(QStringLiteral("m3"), QStringLiteral("hex"), QStringLiteral("list_meetings")),
        };
        const auto reply = runPrompt(personal, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", checks}}).toJson(QJsonDocument::Compact)));
        broker.end(QStringLiteral("claude"), QStringLiteral("req-2"));
        QVERIFY2(!reply.value("_failed").toBool(), qPrintable(QJsonDocument(reply).toJson(QJsonDocument::Compact)));

        const auto servers = reply["mcpServers"].toArray();
        QCOMPARE(servers.size(), 2);
        QCOMPARE(servers[0]["name"].toString(), QStringLiteral("hexpert-actions"));
        QCOMPARE(servers[0]["args"].toArray(), QJsonArray{QStringLiteral("assistant-tools")});
        QCOMPARE(servers[1]["name"].toString(), QStringLiteral("hexpert-meetings"));
        QCOMPARE(servers[1]["command"].toString(), hexpertBin);
        QCOMPARE(servers[1]["args"].toArray(), QJsonArray{QStringLiteral("meeting-tools")});
        QCOMPARE(servers[1]["env"].toArray(), QJsonArray{});

        const QStringList expected{
            "allow", "allow", "allow", "allow", "allow",
            "deny", "deny", "deny", "deny", "deny",
            "allow", "deny", "deny",
        };
        const auto outcomes = reply["outcomes"].toArray();
        QCOMPARE(outcomes.size(), expected.size());
        for (int i = 0; i < expected.size(); ++i)
            QCOMPARE(outcomeChoice(outcomes[i]), expected[i]);
        personal.close();

        // Antigravity call_mcp_tool permission validation for "hexpert-meetings".
        AgentSession agy(makeSpec(QStringLiteral("antigravity"), QStringLiteral("mcp-probe")), this, &broker, false, true);
        agy.start();
        QVERIFY(QTest::qWaitFor([&] { return agy.ready() || !agy.error().isEmpty(); }, 5000));
        const QJsonArray agyChecks{
            antigravityCheck(QStringLiteral("ma1"), QStringLiteral("hexpert-meetings"), QStringLiteral("stop_meeting")),
            antigravityCheck(QStringLiteral("ma2"), QStringLiteral("hexpert-meetings"), QStringLiteral("get_transcript")),
            antigravityCheck(QStringLiteral("ma3"), QStringLiteral("hex"), QStringLiteral("list_meetings")),
        };
        const auto agyReply = runPrompt(agy, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", agyChecks}}).toJson(QJsonDocument::Compact)));
        QVERIFY(!agyReply.value("_failed").toBool());
        QCOMPARE(outcomeChoice(agyReply["outcomes"].toArray()[0]), QStringLiteral("allow"));
        QCOMPARE(outcomeChoice(agyReply["outcomes"].toArray()[1]), QStringLiteral("deny"));
        QCOMPARE(outcomeChoice(agyReply["outcomes"].toArray()[2]), QStringLiteral("deny"));
    }

    void degradesGracefullyWhenProviderLacksMcpSupport() {
        // 1) Provider rejects session/new with non-empty mcpServers -> falls back once to [] and denies MCP permissions.
        AgentSession fallback(makeSpec(QStringLiteral("codex"), QStringLiteral("mcp-unsupported")), this, nullptr, true, false);
        fallback.start();
        QVERIFY(QTest::qWaitFor([&] { return fallback.ready() || !fallback.error().isEmpty(); }, 5000));
        QVERIFY2(fallback.ready() && fallback.error().isEmpty(), qPrintable(fallback.error()));
        const auto r1 = runPrompt(fallback, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
            namedCheck(QStringLiteral("mcp__hex__search_transcripts")),
        }}}).toJson(QJsonDocument::Compact)));
        QVERIFY(!r1.value("_failed").toBool());
        QCOMPARE(r1["newCalls"].toArray().size(), 2);
        QCOMPARE(r1["newCalls"].toArray()[0].toArray().size(), 1);
        QCOMPARE(r1["newCalls"].toArray()[1].toArray().size(), 0);
        QCOMPARE(r1["mcpServers"].toArray().size(), 0);
        QCOMPARE(outcomeChoice(r1["outcomes"].toArray()[0]), QStringLiteral("deny"));

        // 2) Same graceful fallback for personal assistant with broker + meetingControls (disconnects broker cleanly too).
        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ToolBroker broker(actions);
        AgentSession brokerFallback(makeSpec(QStringLiteral("codex"), QStringLiteral("mcp-unsupported")), this, &broker, false, true);
        brokerFallback.start();
        QVERIFY(QTest::qWaitFor([&] { return brokerFallback.ready() || !brokerFallback.error().isEmpty(); }, 5000));
        QVERIFY2(brokerFallback.ready() && brokerFallback.error().isEmpty(), qPrintable(brokerFallback.error()));
        const auto r2 = runPrompt(brokerFallback, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
            namedCheck(QStringLiteral("mcp__hexpert-meetings__record_meeting")),
            namedCheck(QStringLiteral("mcp__hexpert-actions__ask_user")),
        }}}).toJson(QJsonDocument::Compact)));
        QVERIFY(!r2.value("_failed").toBool());
        QCOMPARE(r2["newCalls"].toArray().size(), 2);
        QCOMPARE(r2["newCalls"].toArray()[0].toArray().size(), 2);
        QCOMPARE(r2["newCalls"].toArray()[1].toArray().size(), 0);
        QCOMPARE(outcomeChoice(r2["outcomes"].toArray()[0]), QStringLiteral("deny"));
        QCOMPARE(outcomeChoice(r2["outcomes"].toArray()[1]), QStringLiteral("deny"));

        // 3) Provider declaring agentCapabilities.mcpCapabilities.stdio=false skips MCP upfront.
        AgentSession capDisabled(makeSpec(QStringLiteral("codex"), QStringLiteral("mcp-cap-disabled")), this, nullptr, true, false);
        capDisabled.start();
        QVERIFY(QTest::qWaitFor([&] { return capDisabled.ready() || !capDisabled.error().isEmpty(); }, 5000));
        QVERIFY2(capDisabled.ready() && capDisabled.error().isEmpty(), qPrintable(capDisabled.error()));
        const auto r3 = runPrompt(capDisabled, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
            namedCheck(QStringLiteral("mcp__hex__list_meetings")),
        }}}).toJson(QJsonDocument::Compact)));
        QVERIFY(!r3.value("_failed").toBool());
        QCOMPARE(r3["newCalls"].toArray().size(), 1);
        QCOMPARE(r3["mcpServers"].toArray().size(), 0);
        QCOMPARE(outcomeChoice(r3["outcomes"].toArray()[0]), QStringLiteral("deny"));
    }

    void wiresExternalHexReadOnlyMcpAndScopesPermissionsExactly() {
        clearHexState();
        const auto pathDir = QDir::home().filePath(QStringLiteral("path-hex"));
        const auto pathHex = pathDir + QStringLiteral("/hex");
        const auto customHex = QDir::home().filePath(QStringLiteral("custom-hex/fake-hex"));
        QVERIFY(writeFakeExecutable(pathHex));
        QVERIFY(writeFakeExecutable(customHex));
        EnvPathGuard pathGuard(pathDir.toUtf8());

        // Configured hexPath takes precedence over PATH.
        QVERIFY(writeHexConfig({{"hexPath", customHex}}));

        // 1) Gating: externalTranscripts=true with searchTranscripts=false stays completely disabled.
        {
            AgentSession noSearch(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, nullptr, false, false, true);
            noSearch.start();
            QVERIFY(QTest::qWaitFor([&] { return noSearch.ready() || !noSearch.error().isEmpty(); }, 5000));
            QVERIFY2(noSearch.error().isEmpty(), qPrintable(noSearch.error()));
            const auto reply = runPrompt(noSearch, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hex__list_meetings")),
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
            }}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!reply.value("_failed").toBool());
            QCOMPARE(reply["mcpServers"].toArray().size(), 0);
            for (const auto &outcome : reply["outcomes"].toArray())
                QCOMPARE(outcomeChoice(outcome), QStringLiteral("deny"));
        }

        // 2) Gating: broker!=nullptr ignores externalTranscripts (never wires hex or widens personal permissions).
        {
            Settings settings;
            Desktop desktop(settings);
            Habits habits(settings);
            Actions actions(settings, desktop, habits);
            ToolBroker broker(actions);

            AgentSession personal(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, &broker, true, true, true);
            personal.start();
            QVERIFY(QTest::qWaitFor([&] { return personal.ready() || !personal.error().isEmpty(); }, 5000));
            QVERIFY2(personal.error().isEmpty(), qPrintable(personal.error()));
            broker.begin(QStringLiteral("claude"), QStringLiteral("req-ext"), QStringLiteral("test"));
            const auto reply = runPrompt(personal, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hexpert-actions__ask_user")),
                namedCheck(QStringLiteral("mcp__hexpert-meetings__meeting_status")),
                namedCheck(QStringLiteral("mcp__hex__list_meetings")),
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
                codexCheck(QStringLiteral("pe1"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes")),
            }}}).toJson(QJsonDocument::Compact)));
            broker.end(QStringLiteral("claude"), QStringLiteral("req-ext"));
            QVERIFY(!reply.value("_failed").toBool());
            const auto servers = reply["mcpServers"].toArray();
            QCOMPARE(servers.size(), 2);
            QCOMPARE(servers[0]["name"].toString(), QStringLiteral("hexpert-actions"));
            QCOMPARE(servers[1]["name"].toString(), QStringLiteral("hexpert-meetings"));
            const QStringList expected{"allow", "allow", "deny", "deny", "deny", "deny"};
            for (int i = 0; i < expected.size(); ++i)
                QCOMPARE(outcomeChoice(reply["outcomes"].toArray()[i]), expected[i]);
        }

        // 3) External followed meeting: searchTranscripts=true, broker=nullptr, externalTranscripts=true
        //    wires Speech::executable() with ["mcp"] and authorizes exact Mac hexTools list only.
        {
            AgentSession external(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, nullptr, true, false, true);
            external.start();
            QVERIFY(QTest::qWaitFor([&] { return external.ready() || !external.error().isEmpty(); }, 5000));
            QVERIFY2(external.error().isEmpty(), qPrintable(external.error()));

            QJsonObject spoofNameOverTitle{
                {"permission", QJsonObject{
                    {"toolCall", QJsonObject{{"name", QStringLiteral("bash")}, {"title", QStringLiteral("mcp__hex__get_chapters")}, {"kind", QStringLiteral("other")}}}
                }}
            };
            QJsonObject completedAnnounce = codexCheck(QStringLiteral("ec-stale"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes"));
            completedAnnounce.insert("updates", QJsonArray{QJsonObject{
                {"sessionUpdate", QStringLiteral("tool_call_update")},
                {"toolCallId", QStringLiteral("ec-stale")},
                {"status", QStringLiteral("completed")},
            }});

            const QJsonArray checks{
                // All 5 Mac hexTools across supported naming formats
                namedCheck(QStringLiteral("mcp__hex__list_meetings")),
                namedCheck(QStringLiteral("hex__search_transcripts"), QStringLiteral("read"), true),
                namedCheck(QStringLiteral("mcp.hex.get_transcript")),
                namedCheck(QStringLiteral("hex: get_meeting_notes"), QStringLiteral("other"), true),
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
                namedCheck(QStringLiteral("mcp.hex.get_meeting_notes")),
                namedCheck(QStringLiteral("hex__get_chapters"), QStringLiteral("other"), true),
                // Disallowed tool kinds
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes"), QStringLiteral("execute")),
                namedCheck(QStringLiteral("mcp__hex__get_chapters"), QStringLiteral("edit")),
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes"), QStringLiteral("delete")),
                namedCheck(QStringLiteral("mcp__hex__get_chapters"), QStringLiteral("move")),
                // Prefix/suffix/spoofing/writable/recording/ambient/wrong server
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes extra")),
                namedCheck(QStringLiteral("prefix mcp__hex__get_chapters")),
                spoofNameOverTitle,
                namedCheck(QStringLiteral("mcp__hex__record_meeting")),
                namedCheck(QStringLiteral("mcp__hex__stop_meeting")),
                namedCheck(QStringLiteral("mcp__hex__delete_meeting")),
                namedCheck(QStringLiteral("mcp__hex__update_settings")),
                namedCheck(QStringLiteral("mcp__hex__write_file")),
                namedCheck(QStringLiteral("mcp__hex__read_file")),
                namedCheck(QStringLiteral("mcp__hexpert-meetings__record_meeting")),
                namedCheck(QStringLiteral("mcp__hexpert-actions__ask_user")),
                namedCheck(QStringLiteral("mcp__other__get_meeting_notes")),
                namedCheck(QStringLiteral("mcp__other__get_chapters")),
                // Wrong sessionId
                namedCheck(QStringLiteral("mcp__hex__get_chapters"), QStringLiteral("other"), false, QStringLiteral("wrong-session")),
                // Codex MCP approval
                codexCheck(QStringLiteral("ec1"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes")),
                codexCheck(QStringLiteral("ec2"), QStringLiteral("hex"), QStringLiteral("get_chapters")),
                codexCheck(QStringLiteral("ec1"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes"), false), // replay denied
                completedAnnounce, // stale completed status clears announcement
                codexCheck(QStringLiteral("ec3"), QStringLiteral("hex"), QStringLiteral("get_chapters"), true, QStringLiteral("execute"), false),
                codexCheck(QStringLiteral("ec4"), QStringLiteral("hex"), QStringLiteral("record_meeting")),
                codexCheck(QStringLiteral("ec5"), QStringLiteral("hex"), QStringLiteral("delete_meeting")),
                codexCheck(QStringLiteral("ec6"), QStringLiteral("hexpert-meetings"), QStringLiteral("meeting_status")),
                codexCheck(QStringLiteral("ec7"), QStringLiteral("other"), QStringLiteral("get_chapters")),
            };

            const auto reply = runPrompt(external, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", checks}}).toJson(QJsonDocument::Compact)));
            QVERIFY2(!reply.value("_failed").toBool(), qPrintable(QJsonDocument(reply).toJson(QJsonDocument::Compact)));
            const auto servers = reply["mcpServers"].toArray();
            QCOMPARE(servers.size(), 1);
            QCOMPARE(servers[0]["name"].toString(), QStringLiteral("hex"));
            QCOMPARE(servers[0]["command"].toString(), customHex);
            QCOMPARE(servers[0]["args"].toArray(), QJsonArray{QStringLiteral("mcp")});
            QCOMPARE(servers[0]["env"].toArray(), QJsonArray{});

            const QStringList expected{
                "allow", "allow", "allow", "allow", "allow", "allow", "allow",
                "deny", "deny", "deny", "deny",
                "deny", "deny", "deny", "deny", "deny", "deny", "deny", "deny", "deny", "deny", "deny", "deny", "deny",
                "cancelled",
                "allow", "allow", "deny", "deny", "deny", "deny", "deny", "deny", "deny",
            };
            const auto outcomes = reply["outcomes"].toArray();
            QCOMPARE(outcomes.size(), expected.size());
            for (int i = 0; i < expected.size(); ++i)
                QCOMPARE(outcomeChoice(outcomes[i]), expected[i]);
        }

        // 4) Antigravity call_mcp_tool permission validation for external "hex".
        {
            AgentSession agy(makeSpec(QStringLiteral("antigravity"), QStringLiteral("mcp-probe")), this, nullptr, true, false, true);
            agy.start();
            QVERIFY(QTest::qWaitFor([&] { return agy.ready() || !agy.error().isEmpty(); }, 5000));
            const QJsonArray agyChecks{
                antigravityCheck(QStringLiteral("ea1"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes")),
                antigravityCheck(QStringLiteral("ea2"), QStringLiteral("hex"), QStringLiteral("get_chapters")),
                antigravityCheck(QStringLiteral("ea3"), QStringLiteral("hex"), QStringLiteral("search_transcripts")),
                antigravityCheck(QStringLiteral("ea1"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes"), false),
                antigravityCheck(QStringLiteral("ea4"), QStringLiteral("hex"), QStringLiteral("get_chapters"), true, true),
                antigravityCheck(QStringLiteral("ea5"), QStringLiteral("hex"), QStringLiteral("record_meeting")),
                antigravityCheck(QStringLiteral("ea6"), QStringLiteral("hex"), QStringLiteral("update_settings")),
                antigravityCheck(QStringLiteral("ea7"), QStringLiteral("hexpert-meetings"), QStringLiteral("meeting_status")),
                antigravityCheck(QStringLiteral("ea8"), QStringLiteral("other"), QStringLiteral("get_meeting_notes")),
            };
            const auto agyReply = runPrompt(agy, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", agyChecks}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!agyReply.value("_failed").toBool());
            const QStringList agyExpected{"allow", "allow", "allow", "deny", "deny", "deny", "deny", "deny", "deny"};
            for (int i = 0; i < agyExpected.size(); ++i)
                QCOMPARE(outcomeChoice(agyReply["outcomes"].toArray()[i]), agyExpected[i]);
        }

        // 5) Unset hexPath resolves isolated PATH hex executable cleanly.
        QFile::remove(hexConfigPath());
        {
            AgentSession fromPath(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, nullptr, true, false, true);
            fromPath.start();
            QVERIFY(QTest::qWaitFor([&] { return fromPath.ready() || !fromPath.error().isEmpty(); }, 5000));
            const auto reply = runPrompt(fromPath, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
            }}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!reply.value("_failed").toBool());
            const auto servers = reply["mcpServers"].toArray();
            QCOMPARE(servers.size(), 1);
            QCOMPARE(servers[0]["command"].toString(), pathHex);
            QCOMPARE(servers[0]["args"].toArray(), QJsonArray{QStringLiteral("mcp")});
            QCOMPARE(outcomeChoice(reply["outcomes"].toArray()[0]), QStringLiteral("allow"));
        }

        clearHexState();
    }

    void handlesUnavailableExternalHexStaleStateAndUnsupportedProviders() {
        clearHexState();
        const auto pathDir = QDir::home().filePath(QStringLiteral("path-hex"));
        const auto hexA = QDir::home().filePath(QStringLiteral("custom-hex/hex-a"));
        const auto hexB = QDir::home().filePath(QStringLiteral("custom-hex/hex-b"));
        const auto nonExec = QDir::home().filePath(QStringLiteral("custom-hex/non-exec"));
        const auto hexpertLink = QDir::home().filePath(QStringLiteral("custom-hex/hexpert-link"));
        const auto hexpertBin = QCoreApplication::applicationDirPath() + QStringLiteral("/hexpert");
        QVERIFY(writeFakeExecutable(hexA));
        QVERIFY(writeFakeExecutable(hexB));
        QVERIFY(writeFile(nonExec, "#!/bin/sh\nexit 0\n"));
        QVERIFY(QFile::setPermissions(nonExec, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        QVERIFY(QFile::link(hexpertBin, hexpertLink));

        // 1) Completely absent hex executable: falls back to empty mcpServers (NEVER local hexpert transcripts) and denies all hex tools.
        {
            EnvPathGuard emptyPath("");
            AgentSession missing(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, nullptr, true, false, true);
            missing.start();
            QVERIFY(QTest::qWaitFor([&] { return missing.ready() || !missing.error().isEmpty(); }, 5000));
            QVERIFY2(missing.ready() && missing.error().isEmpty(), qPrintable(missing.error()));
            const auto reply = runPrompt(missing, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hex__list_meetings")),
                namedCheck(QStringLiteral("mcp__hex__search_transcripts")),
                namedCheck(QStringLiteral("mcp__hex__get_transcript")),
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
                codexCheck(QStringLiteral("m1"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes")),
            }}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!reply.value("_failed").toBool());
            QCOMPARE(reply["mcpServers"].toArray().size(), 0);
            for (const auto &outcome : reply["outcomes"].toArray())
                QCOMPARE(outcomeChoice(outcome), QStringLiteral("deny"));
        }

        // 2) Invalid configured hexPath (non-executable or missing) does NOT fall back to PATH or hexpert transcripts.
        QVERIFY(writeFakeExecutable(pathDir + QStringLiteral("/hex")));
        {
            EnvPathGuard pathGuard(pathDir.toUtf8());
            for (const auto &badPath : {nonExec, QStringLiteral("/nonexistent/hex-missing"), QStringLiteral("relative/hex"), hexpertBin, hexpertLink}) {
                QVERIFY(writeHexConfig({{"hexPath", badPath}}));
                AgentSession invalid(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, nullptr, true, false, true);
                invalid.start();
                QVERIFY(QTest::qWaitFor([&] { return invalid.ready() || !invalid.error().isEmpty(); }, 5000));
                QVERIFY2(invalid.ready() && invalid.error().isEmpty(), qPrintable(invalid.error()));
                const auto reply = runPrompt(invalid, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                    namedCheck(QStringLiteral("mcp__hex__list_meetings")),
                    namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
                    namedCheck(QStringLiteral("mcp__hex__get_chapters")),
                }}}).toJson(QJsonDocument::Compact)));
                QVERIFY(!reply.value("_failed").toBool());
                QCOMPARE(reply["mcpServers"].toArray().size(), 0);
                for (const auto &outcome : reply["outcomes"].toArray())
                    QCOMPARE(outcomeChoice(outcome), QStringLiteral("deny"));
            }
        }

        // 3) Stale state across close/restart when hexPath changes or becomes unavailable.
        {
            EnvPathGuard emptyPath("");
            QVERIFY(writeHexConfig({{"hexPath", hexA}}));
            AgentSession session(makeSpec(QStringLiteral("claude"), QStringLiteral("mcp-probe")), this, nullptr, true, false, true);
            session.start();
            QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
            const auto rA = runPrompt(session, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
            }}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!rA.value("_failed").toBool());
            const auto serversA = rA["mcpServers"].toArray();
            QCOMPARE(serversA.size(), 1);
            QCOMPARE(serversA[0]["command"].toString(), hexA);
            QCOMPARE(outcomeChoice(rA["outcomes"].toArray()[0]), QStringLiteral("allow"));

            // Switch hexPath to hex-b and restart -> must pick up hex-b, never stale hex-a.
            session.close();
            QVERIFY(writeHexConfig({{"hexPath", hexB}}));
            session.start();
            QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
            const auto rB = runPrompt(session, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
            }}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!rB.value("_failed").toBool());
            const auto serversB = rB["mcpServers"].toArray();
            QCOMPARE(serversB.size(), 1);
            QCOMPARE(serversB[0]["command"].toString(), hexB);
            QCOMPARE(outcomeChoice(rB["outcomes"].toArray()[0]), QStringLiteral("allow"));

            // Revoke/invalidate executable and restart -> must detach MCP and deny all 5 tools.
            session.close();
            QVERIFY(writeHexConfig({{"hexPath", QStringLiteral("/nonexistent/revoked-hex")}}));
            session.start();
            QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
            const auto rRevoked = runPrompt(session, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hex__list_meetings")),
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
                codexCheck(QStringLiteral("rev1"), QStringLiteral("hex"), QStringLiteral("get_chapters")),
            }}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!rRevoked.value("_failed").toBool());
            QCOMPARE(rRevoked["mcpServers"].toArray().size(), 0);
            for (const auto &outcome : rRevoked["outcomes"].toArray())
                QCOMPARE(outcomeChoice(outcome), QStringLiteral("deny"));
        }

        // 4) Provider lacking MCP support with externalTranscripts=true degrades gracefully and clears external permissions.
        {
            EnvPathGuard emptyPath("");
            QVERIFY(writeHexConfig({{"hexPath", hexA}}));

            // 4a) Rejects session/new with mcpServers -> retries once with [] and denies all 5 hex tools.
            AgentSession unsupported(makeSpec(QStringLiteral("codex"), QStringLiteral("mcp-unsupported")), this, nullptr, true, false, true);
            unsupported.start();
            QVERIFY(QTest::qWaitFor([&] { return unsupported.ready() || !unsupported.error().isEmpty(); }, 5000));
            QVERIFY2(unsupported.ready() && unsupported.error().isEmpty(), qPrintable(unsupported.error()));
            const auto r1 = runPrompt(unsupported, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hex__list_meetings")),
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
                codexCheck(QStringLiteral("u1"), QStringLiteral("hex"), QStringLiteral("get_meeting_notes")),
            }}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!r1.value("_failed").toBool());
            const auto firstCallServers = r1["newCalls"].toArray()[0].toArray();
            QCOMPARE(r1["newCalls"].toArray().size(), 2);
            QCOMPARE(firstCallServers.size(), 1);
            QCOMPARE(firstCallServers[0]["command"].toString(), hexA);
            QCOMPARE(firstCallServers[0]["args"].toArray(), QJsonArray{QStringLiteral("mcp")});
            QCOMPARE(r1["newCalls"].toArray()[1].toArray().size(), 0);
            QCOMPARE(r1["mcpServers"].toArray().size(), 0);
            for (const auto &outcome : r1["outcomes"].toArray())
                QCOMPARE(outcomeChoice(outcome), QStringLiteral("deny"));

            // 4b) Declares agentCapabilities.mcpCapabilities.stdio=false -> skips MCP upfront.
            AgentSession capDisabled(makeSpec(QStringLiteral("codex"), QStringLiteral("mcp-cap-disabled")), this, nullptr, true, false, true);
            capDisabled.start();
            QVERIFY(QTest::qWaitFor([&] { return capDisabled.ready() || !capDisabled.error().isEmpty(); }, 5000));
            const auto r2 = runPrompt(capDisabled, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
            }}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!r2.value("_failed").toBool());
            QCOMPARE(r2["newCalls"].toArray().size(), 1);
            QCOMPARE(r2["mcpServers"].toArray().size(), 0);
            for (const auto &outcome : r2["outcomes"].toArray())
                QCOMPARE(outcomeChoice(outcome), QStringLiteral("deny"));

            // 4c) Declares agentCapabilities.mcp=false -> skips MCP upfront.
            AgentSession boolDisabled(makeSpec(QStringLiteral("codex"), QStringLiteral("mcp-bool-disabled")), this, nullptr, true, false, true);
            boolDisabled.start();
            QVERIFY(QTest::qWaitFor([&] { return boolDisabled.ready() || !boolDisabled.error().isEmpty(); }, 5000));
            const auto r3 = runPrompt(boolDisabled, QString::fromUtf8(QJsonDocument(QJsonObject{{"checks", QJsonArray{
                namedCheck(QStringLiteral("mcp__hex__get_meeting_notes")),
                namedCheck(QStringLiteral("mcp__hex__get_chapters")),
            }}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!r3.value("_failed").toBool());
            QCOMPARE(r3["newCalls"].toArray().size(), 1);
            QCOMPARE(r3["mcpServers"].toArray().size(), 0);
            for (const auto &outcome : r3["outcomes"].toArray())
                QCOMPARE(outcomeChoice(outcome), QStringLiteral("deny"));
        }

        clearHexState();
    }

    void detectsUserInstalledProvidersAndNpxWithoutActivation() {
        QTemporaryDir sandbox;
        QVERIFY(sandbox.isValid());
        const QDir home(sandbox.path());
        const auto barePathDir = home.filePath(QStringLiteral("bare-sysbin"));
        QVERIFY(QDir().mkpath(barePathDir));

        EnvVarGuard homeGuard("HOME", home.path().toUtf8());
        EnvVarGuard pathGuard("PATH", barePathDir.toUtf8());
        EnvVarGuard stateGuard("XDG_STATE_HOME");
        EnvVarGuard dataGuard("XDG_DATA_HOME");
        EnvVarGuard configGuard("XDG_CONFIG_HOME", home.filePath(QStringLiteral(".config")).toUtf8());
        EnvVarGuard miseGuard("MISE_DATA_DIR");
        EnvVarGuard npmGuard("NPM_CONFIG_PREFIX");
        EnvVarGuard pnpmGuard("PNPM_HOME");
        EnvVarGuard bunGuard("BUN_INSTALL");
        EnvVarGuard cargoGuard("CARGO_HOME");
        for (const auto *key : {"XDG_STATE_HOME", "XDG_DATA_HOME", "MISE_DATA_DIR", "NPM_CONFIG_PREFIX", "PNPM_HOME", "BUN_INSTALL", "CARGO_HOME"})
            qunsetenv(key);

        const auto activatedMarker = home.filePath(QStringLiteral("activated"));
        const QByteArray refuse = "#!/bin/sh\necho launched >>\"" + activatedMarker.toUtf8() + "\"\nexit 42\n";

        QVERIFY(writeExecutableScript(home.filePath(QStringLiteral(".local/state/omarchy/agent-accounts/bin/claude")), refuse));
        QVERIFY(writeExecutableScript(home.filePath(QStringLiteral(".local/state/omarchy/agent-accounts/bin/codex")), refuse));
        QVERIFY(writeExecutableScript(home.filePath(QStringLiteral(".local/state/omarchy/agent-accounts/bin/grok")), refuse));
        QVERIFY(writeExecutableScript(home.filePath(QStringLiteral(".local/share/mise/shims/npx")), refuse));
        QVERIFY(writeExecutableScript(home.filePath(QStringLiteral(".local/bin/agy")), refuse));
        QVERIFY(writeExecutableScript(home.filePath(QStringLiteral(".cargo/bin/opencode")), refuse));
        QVERIFY(writeExecutableScript(home.filePath(QStringLiteral(".npm-global/bin/gemini")), refuse));

        Settings settings;
        QHash<QString, QJsonObject> byId;
        for (const auto &spec : Providers::list(settings)) {
            QVERIFY(!spec["enabled"].toBool());
            byId.insert(spec["id"].toString(), spec);
        }

        const auto claudeAvail = Providers::availability(byId.value(QStringLiteral("claude")));
        QVERIFY(claudeAvail.installed);
        QVERIFY(claudeAvail.runnable);
        QVERIFY(claudeAvail.needsAdapter);
        QCOMPARE(byId.value(QStringLiteral("claude"))["command"].toString(), QStringLiteral("npx"));

        const auto codexAvail = Providers::availability(byId.value(QStringLiteral("codex")));
        QVERIFY(codexAvail.installed);
        QVERIFY(codexAvail.runnable);
        QVERIFY(codexAvail.needsAdapter);
        QCOMPARE(byId.value(QStringLiteral("codex"))["command"].toString(), QStringLiteral("npx"));

        const auto grokAvail = Providers::availability(byId.value(QStringLiteral("grok")));
        QVERIFY(grokAvail.installed);
        QVERIFY(grokAvail.runnable);
        QVERIFY(!grokAvail.needsAdapter);

        const auto agyAvail = Providers::availability(byId.value(QStringLiteral("antigravity")));
        QVERIFY(agyAvail.installed);
        QVERIFY(agyAvail.runnable);

        const auto opencodeAvail = Providers::availability(byId.value(QStringLiteral("opencode")));
        QVERIFY(opencodeAvail.installed);
        QVERIFY(opencodeAvail.runnable);

        const auto geminiAvail = Providers::availability(byId.value(QStringLiteral("gemini")));
        QVERIFY(geminiAvail.installed);
        QVERIFY(geminiAvail.runnable);
        QCOMPARE(byId.value(QStringLiteral("gemini"))["command"].toString(), QStringLiteral("gemini"));

        const auto copilotAvail = Providers::availability(byId.value(QStringLiteral("copilot")));
        QVERIFY(!copilotAvail.installed);
        QVERIFY(copilotAvail.runnable);

        QVERIFY(!QFileInfo::exists(activatedMarker));
        QVERIFY(!QFileInfo::exists(home.filePath(QStringLiteral(".config/hexpert/config.json"))));

        // Remove mise shim and verify mise/installs/node/lts/bin works, while arbitrary version folders are NOT scanned.
        QVERIFY(QFile::remove(home.filePath(QStringLiteral(".local/share/mise/shims/npx"))));
        const auto versionedBin = home.filePath(QStringLiteral(".local/share/mise/installs/node/22.14.0/bin"));
        QVERIFY(writeExecutableScript(versionedBin + QStringLiteral("/npx"), refuse));
        QVERIFY(!Providers::availability(byId.value(QStringLiteral("claude"))).runnable);
        QVERIFY(Providers::availability(byId.value(QStringLiteral("claude"))).installed);

        const auto ltsLink = home.filePath(QStringLiteral(".local/share/mise/installs/node/lts"));
        QVERIFY(QFile::link(QStringLiteral("22.14.0"), ltsLink));
        QVERIFY(Providers::availability(byId.value(QStringLiteral("claude"))).runnable);
        QVERIFY(QFile::remove(ltsLink));
        QVERIFY(!Providers::availability(byId.value(QStringLiteral("claude"))).runnable);

        // Honor XDG_DATA_HOME and MISE_DATA_DIR when safe; ignore relative or world-writable roots.
        const auto customData = home.filePath(QStringLiteral("custom-data"));
        QVERIFY(writeExecutableScript(customData + QStringLiteral("/mise/shims/npx"), refuse));
        qputenv("XDG_DATA_HOME", customData.toUtf8());
        QVERIFY(Providers::availability(byId.value(QStringLiteral("claude"))).runnable);
        qunsetenv("XDG_DATA_HOME");
        QVERIFY(!Providers::availability(byId.value(QStringLiteral("claude"))).runnable);

        const auto customMise = home.filePath(QStringLiteral("custom-mise"));
        QVERIFY(writeExecutableScript(customMise + QStringLiteral("/shims/npx"), refuse));
        qputenv("MISE_DATA_DIR", customMise.toUtf8());
        QVERIFY(Providers::availability(byId.value(QStringLiteral("claude"))).runnable);

        qputenv("MISE_DATA_DIR", "relative/mise");
        QVERIFY(!Providers::availability(byId.value(QStringLiteral("claude"))).runnable);

        QVERIFY(QFile::setPermissions(customMise,
            QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
            | QFileDevice::ReadGroup | QFileDevice::ExeGroup
            | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther));
        qputenv("MISE_DATA_DIR", customMise.toUtf8());
        QVERIFY(!Providers::availability(byId.value(QStringLiteral("claude"))).runnable);
        qunsetenv("MISE_DATA_DIR");

        // Honor XDG_STATE_HOME when safe and reject relative XDG_STATE_HOME.
        QVERIFY(QFile::remove(home.filePath(QStringLiteral(".local/state/omarchy/agent-accounts/bin/grok"))));
        QVERIFY(!Providers::availability(byId.value(QStringLiteral("grok"))).installed);
        const auto customState = home.filePath(QStringLiteral("custom-state"));
        QVERIFY(writeExecutableScript(customState + QStringLiteral("/omarchy/agent-accounts/bin/grok"), refuse));
        qputenv("XDG_STATE_HOME", customState.toUtf8());
        QVERIFY(Providers::availability(byId.value(QStringLiteral("grok"))).installed);
        qputenv("XDG_STATE_HOME", "relative/state");
        QVERIFY(!Providers::availability(byId.value(QStringLiteral("grok"))).installed);
        qunsetenv("XDG_STATE_HOME");

        // Reject relative and empty PATH entries and non-executable files; preserve registry and absolute command behavior.
        const auto prevCwd = QDir::currentPath();
        QVERIFY(QDir::setCurrent(home.path()));
        QVERIFY(writeExecutableScript(home.filePath(QStringLiteral("relbin/grok")), refuse));
        qputenv("PATH", ".:./relbin::");
        const auto relPathAvail = Providers::availability(byId.value(QStringLiteral("grok")));
        QVERIFY(QDir::setCurrent(prevCwd));
        QVERIFY(!relPathAvail.installed);

        const auto nonExecGrok = home.filePath(QStringLiteral(".local/bin/grok"));
        QVERIFY(writeFile(nonExecGrok, refuse));
        QVERIFY(QFile::setPermissions(nonExecGrok, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        QVERIFY(!Providers::availability(byId.value(QStringLiteral("grok"))).installed);

        QVERIFY(writeExecutableScript(home.filePath(QStringLiteral(".local/bin/uvx")), refuse));
        const QJsonObject registryUvx{
            {"id", QStringLiteral("acp-demo")}, {"command", QStringLiteral("uvx")},
            {"args", QJsonArray{QStringLiteral("demo-acp@1.0.0")}}, {"registrySource", QStringLiteral("PyPI · demo-acp@1.0.0")},
        };
        const auto uvxAvail = Providers::availability(registryUvx);
        QVERIFY(!uvxAvail.installed);
        QVERIFY(uvxAvail.runnable);
        QVERIFY(!uvxAvail.needsAdapter);

        const auto absBinary = home.filePath(QStringLiteral("registry-agent/agent"));
        QVERIFY(writeExecutableScript(absBinary, refuse));
        qputenv("PATH", "");
        const auto absAvail = Providers::availability(QJsonObject{{"id", QStringLiteral("acp-bin")}, {"command", absBinary}});
        QVERIFY(absAvail.installed);
        QVERIFY(absAvail.runnable);
        const auto relAvail = Providers::availability(QJsonObject{{"id", QStringLiteral("rel-bin")}, {"command", QStringLiteral("./relbin/grok")}});
        QVERIFY(!relAvail.installed);
        QVERIFY(!relAvail.runnable);

        QVERIFY(!QFileInfo::exists(activatedMarker));
    }

    void startsAndChecksPrivateFakeAcpProviderUsingAugmentedPath() {
        QTemporaryDir sandbox;
        QVERIFY(sandbox.isValid());
        const QDir home(sandbox.path());
        const auto barePathDir = home.filePath(QStringLiteral("bare-sysbin"));
        QVERIFY(QDir().mkpath(barePathDir));

        EnvVarGuard homeGuard("HOME", home.path().toUtf8());
        EnvVarGuard pathGuard("PATH", (":" + barePathDir + ":.:./relbin:").toUtf8());
        EnvVarGuard stateGuard("XDG_STATE_HOME");
        EnvVarGuard dataGuard("XDG_DATA_HOME", home.filePath(QStringLiteral(".local/share")).toUtf8());
        EnvVarGuard configGuard("XDG_CONFIG_HOME", home.filePath(QStringLiteral(".config")).toUtf8());
        EnvVarGuard miseGuard("MISE_DATA_DIR");
        EnvVarGuard npmGuard("NPM_CONFIG_PREFIX");
        EnvVarGuard pnpmGuard("PNPM_HOME");
        EnvVarGuard bunGuard("BUN_INSTALL");
        EnvVarGuard cargoGuard("CARGO_HOME");
        for (const auto *key : {"XDG_STATE_HOME", "MISE_DATA_DIR", "NPM_CONFIG_PREFIX", "PNPM_HOME", "BUN_INSTALL", "CARGO_HOME"})
            qunsetenv(key);

        EnvVarGuard k1("ANTHROPIC_API_KEY", "test-secret-1");
        EnvVarGuard k2("OPENAI_API_KEY", "test-secret-2");
        EnvVarGuard k3("XAI_API_KEY", "test-secret-3");
        EnvVarGuard k4("GEMINI_API_KEY", "test-secret-4");
        EnvVarGuard k5("GOOGLE_API_KEY", "test-secret-5");

        const auto omarchyBin = home.filePath(QStringLiteral(".local/state/omarchy/agent-accounts/bin"));
        const auto miseShims = home.filePath(QStringLiteral(".local/share/mise/shims"));
        const auto nodeVerBin = home.filePath(QStringLiteral(".local/share/mise/installs/node/22.14.0/bin"));
        const auto nodeLtsLink = home.filePath(QStringLiteral(".local/share/mise/installs/node/lts"));
        const auto nodeLtsBin = home.filePath(QStringLiteral(".local/share/mise/installs/node/lts/bin"));

        QVERIFY(writeExecutableScript(omarchyBin + QStringLiteral("/grok"), fakeAcpProviderScript("omarchy-wrapper", "mise-node-tool")));
        QVERIFY(writeExecutableScript(nodeVerBin + QStringLiteral("/mise-node-tool"), "#!/bin/sh\nexit 0\n"));
        QVERIFY(QFile::link(QStringLiteral("22.14.0"), nodeLtsLink));
        QVERIFY(writeExecutableScript(miseShims + QStringLiteral("/npx"), fakeAcpProviderScript("mise-npx", "mise-node-tool")));

        // 1) Wrapper outside bare PATH starts as a real ACP session and receives the augmented, sanitized PATH with API keys stripped.
        const QJsonObject grokSpec{
            {"id", QStringLiteral("grok")}, {"name", QStringLiteral("Grok Build")},
            {"command", QStringLiteral("grok")}, {"args", QJsonArray{QStringLiteral("agent"), QStringLiteral("stdio")}},
        };
        AgentSession grok(grokSpec, this);
        grok.start();
        QVERIFY(QTest::qWaitFor([&] { return grok.ready() || !grok.error().isEmpty(); }, 5000));
        QVERIFY2(grok.error().isEmpty(), qPrintable(grok.error()));

        const auto r1 = runPrompt(grok, QStringLiteral("hello"));
        QVERIFY2(!r1.value("_failed").toBool(), qPrintable(QJsonDocument(r1).toJson(QJsonDocument::Compact)));
        QCOMPARE(r1["source"].toString(), QStringLiteral("omarchy-wrapper"));
        QCOMPARE(r1["args"].toArray(), QJsonArray({QStringLiteral("agent"), QStringLiteral("stdio")}));
        QCOMPARE(r1["helperFound"].toString(), nodeLtsBin + QStringLiteral("/mise-node-tool"));
        QCOMPARE(r1["apiKeysPresent"].toArray().size(), 0);

        const auto entries = r1["pathEntries"].toVariant().toStringList();
        QVERIFY(!entries.isEmpty());
        QCOMPARE(entries.first(), barePathDir);
        QVERIFY(entries.contains(omarchyBin));
        QVERIFY(entries.contains(miseShims));
        QVERIFY(entries.contains(nodeLtsBin));
        QVERIFY(!entries.contains(QString{}));
        QVERIFY(!entries.contains(QStringLiteral(".")));
        QVERIFY(!entries.contains(QStringLiteral("./relbin")));
        QVERIFY(!r1["pathRaw"].toString().contains(QStringLiteral("::")));

        // 2) Existing PATH takes precedence over appended user locations on re-check (close + start).
        QVERIFY(writeExecutableScript(barePathDir + QStringLiteral("/grok"), fakeAcpProviderScript("path-first", "mise-node-tool")));
        grok.close();
        grok.start();
        QVERIFY(QTest::qWaitFor([&] { return grok.ready() || !grok.error().isEmpty(); }, 5000));
        QVERIFY2(grok.error().isEmpty(), qPrintable(grok.error()));
        const auto r2 = runPrompt(grok, QStringLiteral("check"));
        QVERIFY2(!r2.value("_failed").toBool(), qPrintable(QJsonDocument(r2).toJson(QJsonDocument::Compact)));
        QCOMPARE(r2["source"].toString(), QStringLiteral("path-first"));
        grok.close();

        // 3) Package provider using npx from mise shims starts and sees node/tools in augmented PATH.
        const QJsonObject claudeSpec{
            {"id", QStringLiteral("claude")}, {"name", QStringLiteral("Claude")},
            {"command", QStringLiteral("npx")}, {"args", QJsonArray{QStringLiteral("-y"), QStringLiteral("@agentclientprotocol/claude-agent-acp@0.113.0")}},
        };
        AgentSession claude(claudeSpec, this);
        claude.start();
        QVERIFY(QTest::qWaitFor([&] { return claude.ready() || !claude.error().isEmpty(); }, 5000));
        QVERIFY2(claude.error().isEmpty(), qPrintable(claude.error()));
        const auto r3 = runPrompt(claude, QStringLiteral("hello npx"));
        QVERIFY2(!r3.value("_failed").toBool(), qPrintable(QJsonDocument(r3).toJson(QJsonDocument::Compact)));
        QCOMPARE(r3["source"].toString(), QStringLiteral("mise-npx"));
        QCOMPARE(r3["helperFound"].toString(), nodeLtsBin + QStringLiteral("/mise-node-tool"));
        QCOMPARE(r3["apiKeysPresent"].toArray().size(), 0);
        claude.close();

        // 4) Relative command fails cleanly instead of executing from CWD.
        const QJsonObject relativeSpec{
            {"id", QStringLiteral("bad")}, {"name", QStringLiteral("Bad")},
            {"command", QStringLiteral("./bare-sysbin/grok")}, {"args", QJsonArray{}},
        };
        AgentSession relative(relativeSpec, this);
        const auto prevCwd = QDir::currentPath();
        QVERIFY(QDir::setCurrent(home.path()));
        relative.start();
        QVERIFY(QDir::setCurrent(prevCwd));
        QVERIFY(!relative.ready());
        QVERIFY(!relative.error().isEmpty());
    }

    void setsMcpTimeoutOnlyForClaudeAdapter() {
        QTemporaryDir sandbox;
        QVERIFY(sandbox.isValid());
        const QDir root(sandbox.path());
        const auto binDir = root.filePath(QStringLiteral("bin"));
        QVERIFY(QDir().mkpath(binDir));

        const QByteArray envProbeScript = QByteArray(
            "#!/bin/sh\n"
            "exec /usr/bin/python3 -u -c '\n"
            "import json, os, sys\n"
            "def send(**msg):\n"
            "    print(json.dumps({\"jsonrpc\": \"2.0\", **msg}), flush=True)\n"
            "for line in sys.stdin:\n"
            "    req = json.loads(line)\n"
            "    method = req.get(\"method\")\n"
            "    if method == \"session/cancel\":\n"
            "        break\n"
            "    seq = req[\"id\"]\n"
            "    if method == \"initialize\":\n"
            "        send(id=seq, result={\"protocolVersion\": 1})\n"
            "    elif method == \"session/new\":\n"
            "        send(id=seq, result={\"sessionId\": \"local\"})\n"
            "    elif method == \"session/prompt\":\n"
            "        payload = {\n"
            "            \"hasMcpTimeout\": \"MCP_TIMEOUT\" in os.environ,\n"
            "            \"mcpTimeout\": os.environ.get(\"MCP_TIMEOUT\", \"\"),\n"
            "        }\n"
            "        send(method=\"session/update\", params={\"sessionId\": \"local\", \"update\": {\"sessionUpdate\": \"agent_message_chunk\", \"content\": {\"type\": \"text\", \"text\": json.dumps(payload)}}})\n"
            "        send(id=seq, result={\"stopReason\": \"end_turn\"})\n"
            "' \"$@\"\n");

        QVERIFY(writeExecutableScript(binDir + QStringLiteral("/npx"), envProbeScript));
        QVERIFY(writeExecutableScript(binDir + QStringLiteral("/claude-agent-acp"), envProbeScript));
        QVERIFY(writeExecutableScript(binDir + QStringLiteral("/grok"), envProbeScript));
        QVERIFY(writeExecutableScript(binDir + QStringLiteral("/plain-claude"), envProbeScript));

        EnvPathGuard pathGuard(binDir.toUtf8());
        EnvVarGuard timeoutGuard("MCP_TIMEOUT");
        qunsetenv("MCP_TIMEOUT");

        auto probe = [&](const QJsonObject &spec) {
            AgentSession session(spec, this);
            session.start();
            const bool ready = QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000);
            if (!ready || !session.error().isEmpty())
                return QJsonObject{{"_failed", true}, {"_error", session.error()}};
            return runPrompt(session, QStringLiteral("env"));
        };

        // 1) npx claude-agent-acp receives MCP_TIMEOUT=10000 when unset.
        const auto npxClaude = probe({
            {"id", QStringLiteral("claude")}, {"name", QStringLiteral("Claude")},
            {"command", QStringLiteral("npx")},
            {"args", QJsonArray{QStringLiteral("-y"), QStringLiteral("@agentclientprotocol/claude-agent-acp@0.113.0")}},
        });
        QVERIFY2(!npxClaude.value("_failed").toBool(), qPrintable(QJsonDocument(npxClaude).toJson(QJsonDocument::Compact)));
        QVERIFY(npxClaude["hasMcpTimeout"].toBool());
        QCOMPARE(npxClaude["mcpTimeout"].toString(), QStringLiteral("10000"));

        // 2) Direct claude-agent-acp executable receives MCP_TIMEOUT=10000 when unset.
        const auto binClaude = probe({
            {"id", QStringLiteral("claude")}, {"name", QStringLiteral("Claude")},
            {"command", QStringLiteral("claude-agent-acp")}, {"args", QJsonArray{}},
        });
        QVERIFY(!binClaude.value("_failed").toBool());
        QVERIFY(binClaude["hasMcpTimeout"].toBool());
        QCOMPARE(binClaude["mcpTimeout"].toString(), QStringLiteral("10000"));

        // 3) Existing MCP_TIMEOUT in environment is preserved, never overwritten.
        qputenv("MCP_TIMEOUT", "25000");
        const auto customTimeout = probe({
            {"id", QStringLiteral("claude")}, {"name", QStringLiteral("Claude")},
            {"command", QStringLiteral("npx")},
            {"args", QJsonArray{QStringLiteral("-y"), QStringLiteral("@agentclientprotocol/claude-agent-acp@0.113.0")}},
        });
        QVERIFY(!customTimeout.value("_failed").toBool());
        QCOMPARE(customTimeout["mcpTimeout"].toString(), QStringLiteral("25000"));
        qunsetenv("MCP_TIMEOUT");

        // 4) Non-Claude adapters never receive MCP_TIMEOUT.
        const auto codex = probe({
            {"id", QStringLiteral("codex")}, {"name", QStringLiteral("Codex")},
            {"command", QStringLiteral("npx")},
            {"args", QJsonArray{QStringLiteral("-y"), QStringLiteral("@agentclientprotocol/codex-acp@2.12.1")}},
        });
        QVERIFY(!codex.value("_failed").toBool());
        QVERIFY(!codex["hasMcpTimeout"].toBool());

        const auto grok = probe({
            {"id", QStringLiteral("grok")}, {"name", QStringLiteral("Grok")},
            {"command", QStringLiteral("grok")}, {"args", QJsonArray{QStringLiteral("agent"), QStringLiteral("stdio")}},
        });
        QVERIFY(!grok.value("_failed").toBool());
        QVERIFY(!grok["hasMcpTimeout"].toBool());

        const auto plainClaude = probe({
            {"id", QStringLiteral("claude")}, {"name", QStringLiteral("Claude")},
            {"command", QStringLiteral("plain-claude")}, {"args", QJsonArray{}},
        });
        QVERIFY(!plainClaude.value("_failed").toBool());
        QVERIFY(!plainClaude["hasMcpTimeout"].toBool());
    }

    void codexSkipsItsReviewOfHexpertsOwnToolsOnly() {
        QTemporaryDir sandbox;
        const auto script = sandbox.filePath("codex-acp");
        QVERIFY(writeExecutableScript(script, R"(#!/usr/bin/python3 -u
import json, os, sys
for line in sys.stdin:
    req = json.loads(line)
    method = req.get("method")
    if method == "session/cancel":
        break
    result = {"protocolVersion": 1}
    if method == "session/new":
        servers = req["params"]["mcpServers"]
        result = {"sessionId": "local"}
    elif method == "session/prompt":
        text = json.dumps({"config": json.loads(os.environ["CODEX_CONFIG"]), "servers": servers})
        print(json.dumps({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": "local", "update":
            {"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": text}}}}))
        result = {"stopReason": "end_turn"}
    print(json.dumps({"jsonrpc": "2.0", "id": req["id"], "result": result}))
)"));
        EnvVarGuard guard("CODEX_CONFIG");
        qputenv("CODEX_CONFIG", R"({"model":"m","mcp_servers":{"mine":{"command":"/bin/mine"}}})");
        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ToolBroker broker(actions);
        AgentSession session({{"id", "codex"}, {"name", "Codex"}, {"command", script}, {"args", QJsonArray{}}}, this, &broker, false, true);
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        const auto seen = runPrompt(session, "env");
        QCOMPARE(seen["servers"].toArray(), QJsonArray{});
        QCOMPARE(seen["config"]["model"].toString(), "m");
        const auto servers = seen["config"]["mcp_servers"];
        QCOMPARE(servers["mine"].toObject(), (QJsonObject{{"command", "/bin/mine"}}));
        for (const auto *name : {"hexpert-actions", "hexpert-meetings"})
            QCOMPARE(servers[name]["default_tools_approval_mode"].toString(), "approve");
        QVERIFY(servers["hexpert-actions"]["env"].toObject().size() == 2);
    }

    void emitsSanitizedOverlappingToolActivityAndClearsOnCompletion() {
        QTemporaryDir sandbox;
        QVERIFY(sandbox.isValid());
        const auto scriptPath = sandbox.filePath(QStringLiteral("activity_provider.py"));
        QVERIFY(writeFile(scriptPath, QByteArray(
            "import json, sys\n"
            "def send(**msg):\n"
            "    print(json.dumps({\"jsonrpc\": \"2.0\", **msg}), flush=True)\n"
            "def upd(u, sid=\"local\"):\n"
            "    send(method=\"session/update\", params={\"sessionId\": sid, \"update\": u})\n"
            "for line in sys.stdin:\n"
            "    req = json.loads(line)\n"
            "    m = req.get(\"method\")\n"
            "    if m == \"session/cancel\":\n"
            "        break\n"
            "    seq = req[\"id\"]\n"
            "    if m == \"initialize\":\n"
            "        send(id=seq, result={\"protocolVersion\": 1})\n"
            "    elif m == \"session/new\":\n"
            "        send(id=seq, result={\"sessionId\": \"local\"})\n"
            "    elif m == \"session/prompt\":\n"
            "        mode = req[\"params\"][\"prompt\"][0][\"text\"]\n"
            "        if mode == \"overlap\":\n"
            "            upd({\"sessionUpdate\": \"agent_message_chunk\", \"content\": {\"type\": \"text\", \"text\": \"Checking.\"}})\n"
            "            upd({\"sessionUpdate\": \"tool_call\", \"toolCallId\": \"b\", \"name\": \"mcp__hexpert-actions__ask_user\", \"title\": \"Secret private query\", \"status\": \"pending\"})\n"
            "            upd({\"sessionUpdate\": \"tool_call\", \"toolCallId\": \"a\", \"kind\": \"execute\", \"_meta\": {\"is_mcp_tool_call\": True}, \"rawInput\": {\"server\": \"hexpert-actions\", \"tool\": \"plan_setup\"}})\n"
            "            upd({\"sessionUpdate\": \"tool_call_update\", \"toolCallId\": \"a\", \"status\": \"completed\"})\n"
            "            upd({\"sessionUpdate\": \"tool_call\", \"toolCallId\": \"a\", \"kind\": \"execute\", \"_meta\": {\"is_mcp_tool_call\": True}, \"rawInput\": {\"server\": \"hexpert-actions\", \"tool\": \"send_message\"}})\n"
            "            upd({\"sessionUpdate\": \"tool_call_update\", \"toolCallId\": \"a\", \"status\": \"completed\"})\n"
            "            upd({\"sessionUpdate\": \"tool_call_update\", \"toolCallId\": \"b\", \"status\": \"failed\"})\n"
            "            upd({\"sessionUpdate\": \"agent_message_chunk\", \"content\": {\"type\": \"text\", \"text\": \"Rep\"}})\n"
            "            upd({\"sessionUpdate\": \"agent_message_chunk\", \"content\": {\"type\": \"text\", \"text\": \"ly\"}})\n"
            "        elif mode == \"refine-and-dangling\":\n"
            "            upd({\"sessionUpdate\": \"tool_call\", \"toolCallId\": \"x\", \"title\": \"Private command\"})\n"
            "            upd({\"sessionUpdate\": \"tool_call_update\", \"toolCallId\": \"x\", \"name\": \"mcp__hexpert-actions__plan_setup\", \"status\": \"in_progress\"})\n"
            "            upd({\"sessionUpdate\": \"tool_call_update\", \"toolCallId\": \"x\", \"status\": \"in_progress\"})\n"
            "            upd({\"sessionUpdate\": \"tool_call\", \"toolCallId\": \"wrong\", \"name\": \"mcp__hexpert-actions__ask_user\"}, sid=\"other\")\n"
            "            upd({\"sessionUpdate\": \"agent_message_chunk\", \"content\": {\"type\": \"text\", \"text\": \"Done\"}})\n"
            "        elif mode == \"antigravity\":\n"
            "            raw = {\"ServerName\": \"hexpert-meetings\", \"ToolName\": \"meeting_status\", \"Arguments\": {}}\n"
            "            upd({\"sessionUpdate\": \"tool_call\", \"toolCallId\": \"ag1\", \"name\": \"call_mcp_tool\", \"kind\": \"execute\", \"title\": \"Secret\", \"rawInput\": raw, \"args\": raw})\n"
            "            upd({\"sessionUpdate\": \"tool_call_update\", \"toolCallId\": \"ag1\", \"status\": \"completed\"})\n"
            "            upd({\"sessionUpdate\": \"agent_message_chunk\", \"content\": {\"type\": \"text\", \"text\": \"Ok\"}})\n"
            "        send(id=seq, result={\"stopReason\": \"end_turn\"})\n")));

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ToolBroker broker(actions);

        const QJsonObject spec{
            {"id", QStringLiteral("claude")}, {"name", QStringLiteral("Claude")},
            {"command", QStringLiteral("/usr/bin/python3")}, {"args", QJsonArray{QStringLiteral("-u"), scriptPath}},
        };
        AgentSession session(spec, this, &broker, false, true);
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        QVERIFY2(session.error().isEmpty(), qPrintable(session.error()));

        QStringList events;
        connect(&session, &AgentSession::chunk, this, [&](const QString &t) { events.append(QStringLiteral("text:") + t); });
        connect(&session, &AgentSession::activity, this, [&](const QString &l) { events.append(QStringLiteral("act:") + l); });
        bool done = false;
        connect(&session, &AgentSession::completed, this, [&](const QString &) { done = true; });

        broker.begin(QStringLiteral("claude"), QStringLiteral("req-act-1"), QStringLiteral("test"));
        session.prompt(QStringLiteral("overlap"));
        QVERIFY(QTest::qWaitFor([&] { return done || !session.error().isEmpty(); }, 5000));
        broker.end(QStringLiteral("claude"), QStringLiteral("req-act-1"));

        const QStringList expectedOverlap{
            QStringLiteral("text:Checking."),
            QStringLiteral("act:Asking you…"),
            QStringLiteral("act:Checking setup…"),
            QStringLiteral("act:Asking you…"),
            QStringLiteral("act:Working…"),
            QStringLiteral("act:Asking you…"),
            QStringLiteral("act:"),
            QStringLiteral("text:\n\nRep"),
            QStringLiteral("text:ly"),
        };
        QCOMPARE(events, expectedOverlap);
        for (const auto &ev : events)
            QVERIFY(!ev.contains(QStringLiteral("Secret")));

        // Tool refinement and clearing dangling activity on turn end without duplicate clears.
        events.clear();
        done = false;
        broker.begin(QStringLiteral("claude"), QStringLiteral("req-act-2"), QStringLiteral("test"));
        session.prompt(QStringLiteral("refine-and-dangling"));
        QVERIFY(QTest::qWaitFor([&] { return done || !session.error().isEmpty(); }, 5000));
        broker.end(QStringLiteral("claude"), QStringLiteral("req-act-2"));
        QCOMPARE(events, (QStringList{
            QStringLiteral("act:Working…"),
            QStringLiteral("act:Checking setup…"),
            QStringLiteral("text:Done"),
            QStringLiteral("act:"),
        }));
        session.close();

        // Antigravity tool activity.
        const QJsonObject agySpec{
            {"id", QStringLiteral("antigravity")}, {"name", QStringLiteral("Antigravity")},
            {"command", QStringLiteral("/usr/bin/python3")}, {"args", QJsonArray{QStringLiteral("-u"), scriptPath}},
        };
        AgentSession agy(agySpec, this, &broker, false, true);
        agy.start();
        QVERIFY(QTest::qWaitFor([&] { return agy.ready() || !agy.error().isEmpty(); }, 5000));
        QStringList agyActs;
        bool agyDone = false;
        connect(&agy, &AgentSession::activity, this, [&](const QString &l) { agyActs.append(l); });
        connect(&agy, &AgentSession::completed, this, [&](const QString &) { agyDone = true; });
        agy.prompt(QStringLiteral("antigravity"));
        QVERIFY(QTest::qWaitFor([&] { return agyDone || !agy.error().isEmpty(); }, 5000));
        QCOMPARE(agyActs, (QStringList{QStringLiteral("Checking the meeting…"), QString{}}));
    }

    void finishesARequestAfterRefusingOneOfTheProvidersOwnTools() {
        QTemporaryDir sandbox;
        QVERIFY(sandbox.isValid());
        const auto scriptPath = sandbox.filePath(QStringLiteral("refused_provider.py"));
        QVERIFY(writeFile(scriptPath, R"(import json, sys
def send(**msg):
    print(json.dumps({"jsonrpc": "2.0", **msg}), flush=True)
def say(text):
    send(method="session/update", params={"sessionId": "local", "update": {"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": text}}})
turns = 0
for line in sys.stdin:
    req = json.loads(line)
    seq, method = req.get("id"), req.get("method")
    if method == "initialize":
        send(id=seq, result={"protocolVersion": 1})
    elif method == "session/new":
        send(id=seq, result={"sessionId": "local"})
    elif method == "session/prompt":
        turns += 1
        text = req["params"]["prompt"][0]["text"]
        if text == "stubborn" or turns == 1:
            stubborn = text == "stubborn"
        if turns == 1 or stubborn:
            send(id=90, method="session/request_permission", params={"sessionId": "local",
                 "toolCall": {"toolCallId": f"t{turns}", "kind": "execute", "title": "Execute `ls`"},
                 "options": [{"kind": "allow_once", "optionId": "allow"}, {"kind": "reject_once", "optionId": "reject"}]})
            assert json.loads(next(sys.stdin))["result"]["outcome"]["optionId"] == "reject"
            send(id=seq, result={"stopReason": "cancelled"})
        else:
            say("The answer")
            send(id=seq, result={"stopReason": "end_turn"})
)"));
        const QJsonObject spec{{"id", "grok"}, {"name", "Grok"}, {"command", "/usr/bin/python3"}, {"args", QJsonArray{"-u", scriptPath}}};
        for (const auto &[request, wanted, ending] : {std::tuple{"ask", "The answer", "end_turn"}, std::tuple{"stubborn", "", "cancelled"}}) {
            AgentSession session(spec, this);
            session.start();
            QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
            QString text;
            QStringList endings;
            connect(&session, &AgentSession::chunk, this, [&](const QString &part) { text += part; });
            connect(&session, &AgentSession::completed, this, [&](const QString &reason) { endings.append(reason); });
            session.prompt(request);
            QVERIFY(QTest::qWaitFor([&] { return !endings.isEmpty() || !session.error().isEmpty(); }, 5000));
            QCOMPARE(text, QString(wanted));
            QCOMPARE(endings, QStringList{ending});
        }
    }

    void suppressesPreToolNarrationWhenRepliesOnlyAndPreservesLongAndFinalReplies() {
        QTemporaryDir sandbox;
        QVERIFY(sandbox.isValid());
        const auto scriptPath = sandbox.filePath(QStringLiteral("replies_only_provider.py"));
        const QString longAnswer = QStringLiteral("A detailed answer. ").repeated(20) + QStringLiteral("End");
        QVERIFY(longAnswer.size() > 280);
        QVERIFY(writeFile(scriptPath, QByteArray(
            "import json, sys\n"
            "long_text = sys.argv[1]\n"
            "def send(**msg):\n"
            "    print(json.dumps({\"jsonrpc\": \"2.0\", **msg}), flush=True)\n"
            "def say(text, mid=None):\n"
            "    u = {\"sessionUpdate\": \"agent_message_chunk\", \"content\": {\"type\": \"text\", \"text\": text}}\n"
            "    if mid:\n"
            "        u[\"messageId\"] = mid\n"
            "    send(method=\"session/update\", params={\"sessionId\": \"local\", \"update\": u})\n"
            "def tool():\n"
            "    send(method=\"session/update\", params={\"sessionId\": \"local\", \"update\": {\"sessionUpdate\": \"tool_call\", \"toolCallId\": \"a\", \"status\": \"completed\"}})\n"
            "original = None\n"
            "for line in sys.stdin:\n"
            "    req = json.loads(line)\n"
            "    m = req.get(\"method\")\n"
            "    if m == \"session/cancel\":\n"
            "        break\n"
            "    seq = req[\"id\"]\n"
            "    if m == \"initialize\":\n"
            "        send(id=seq, result={\"protocolVersion\": 1, \"_meta\": {\"steering\": {\"supported\": True}}})\n"
            "    elif m == \"session/new\":\n"
            "        send(id=seq, result={\"sessionId\": \"local\"})\n"
            "    elif m == \"_session/steering\":\n"
            "        say(\" leftover\", \"m1\")\n"
            "        send(id=seq, result={\"outcome\": \"injected\"})\n"
            "        say(\"Updated reply\", \"m2\")\n"
            "        send(id=original, result={\"stopReason\": \"end_turn\"})\n"
            "    elif m == \"session/prompt\":\n"
            "        mode = req[\"params\"][\"prompt\"][0][\"text\"]\n"
            "        if mode == \"narration\":\n"
            "            say(\"I will check \"); say(\"where the file ends.\"); tool(); say(\"Now adding it.\"); tool(); say(\"Added \"); say(\"the line.\")\n"
            "            send(id=seq, result={\"stopReason\": \"end_turn\"})\n"
            "        elif mode == \"long\":\n"
            "            say(long_text); tool(); say(\"Saved.\")\n"
            "            send(id=seq, result={\"stopReason\": \"end_turn\"})\n"
            "        elif mode == \"cancelled\":\n"
            "            say(\"Should not flush\")\n"
            "            send(id=seq, result={\"stopReason\": \"cancelled\"})\n"
            "        elif mode == \"steer-start\":\n"
            "            original = seq\n"
            "            say(\"Checking first\", \"m1\")\n"
            "            say(\"\", None)\n"
            "            send(method=\"session/update\", params={\"sessionId\": \"local\", \"update\": {\"sessionUpdate\": \"tool_call\", \"toolCallId\": \"s1\", \"status\": \"pending\"}})\n")));

        const QJsonObject spec{
            {"id", QStringLiteral("codex")}, {"name", QStringLiteral("Codex")},
            {"command", QStringLiteral("/usr/bin/python3")},
            {"args", QJsonArray{QStringLiteral("-u"), scriptPath, longAnswer}},
        };

        // 1) Default (repliesOnly=false) preserves existing streaming of short pre-tool text.
        {
            AgentSession defaultSession(spec, this);
            defaultSession.start();
            QVERIFY(QTest::qWaitFor([&] { return defaultSession.ready() || !defaultSession.error().isEmpty(); }, 5000));
            QString text;
            bool done = false;
            connect(&defaultSession, &AgentSession::chunk, this, [&](const QString &c) { text += c; });
            connect(&defaultSession, &AgentSession::completed, this, [&](const QString &) { done = true; });
            defaultSession.prompt(QStringLiteral("narration"));
            QVERIFY(QTest::qWaitFor([&] { return done; }, 5000));
            QCOMPARE(text, QStringLiteral("I will check where the file ends.\n\nNow adding it.\n\nAdded the line."));
        }

        // 2) repliesOnly=true drops pre-tool narration, streams long answers, flushes final short reply, drops cancelled buffer, and handles steering.
        {
            AgentSession session(spec, this);
            session.start();
            QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));

            QString text;
            QStringList chunks;
            bool done = false;
            QString reason;
            connect(&session, &AgentSession::chunk, this, [&](const QString &c) { text += c; chunks.append(c); });
            connect(&session, &AgentSession::completed, this, [&](const QString &r) { reason = r; done = true; });

            session.setTurnMode(true, false);
            session.prompt(QStringLiteral("narration"));
            QVERIFY(QTest::qWaitFor([&] { return done; }, 5000));
            QCOMPARE(reason, QStringLiteral("end_turn"));
            QCOMPARE(text, QStringLiteral("Added the line."));

            text.clear();
            chunks.clear();
            done = false;
            session.setTurnMode(true, false);
            session.prompt(QStringLiteral("long"));
            QVERIFY(QTest::qWaitFor([&] { return done; }, 5000));
            QCOMPARE(text, longAnswer + QStringLiteral("\n\nSaved."));
            QCOMPARE(chunks.first(), longAnswer);

            text.clear();
            done = false;
            session.setTurnMode(true, false);
            session.prompt(QStringLiteral("cancelled"));
            QVERIFY(QTest::qWaitFor([&] { return done; }, 5000));
            QCOMPARE(reason, QStringLiteral("cancelled"));
            QVERIFY(text.isEmpty());

            // Steering drops buffered narration and ignores late chunks from cut-off messageId.
            text.clear();
            done = false;
            bool sawTool = false;
            connect(&session, &AgentSession::activity, this, [&](const QString &l) {
                if (!l.isEmpty())
                    sawTool = true;
            });
            session.setTurnMode(true, false);
            session.prompt(QStringLiteral("steer-start"));
            QVERIFY(QTest::qWaitFor([&] { return sawTool; }, 5000));
            QVERIFY(text.isEmpty());
            QVERIFY(session.canRedirect());
            // Requesting connectors for the next turn blocks steering into the running turn; clearing restores steering.
            session.setTurnMode(true, true);
            QVERIFY(!session.canRedirect());
            session.setTurnMode(true, false);
            QVERIFY(session.canRedirect());
            session.prompt(QStringLiteral("correction"));
            QVERIFY(QTest::qWaitFor([&] { return done; }, 5000));
            QCOMPARE(text, QStringLiteral("Updated reply"));
        }
    }

    void enforcesExplicitOneTimeConnectorApprovalsAndRejectsSpoofingAndDuplicates() {
        QTemporaryDir sandbox;
        QVERIFY(sandbox.isValid());
        const auto scriptPath = sandbox.filePath(QStringLiteral("connector_provider.py"));
        QVERIFY(writeFile(scriptPath, QByteArray(
            "import json, sys\n"
            "def send(**msg):\n"
            "    print(json.dumps({\"jsonrpc\": \"2.0\", **msg}), flush=True)\n"
            "def send_raw(raw_line):\n"
            "    print(raw_line, flush=True)\n"
            "for line in sys.stdin:\n"
            "    req = json.loads(line)\n"
            "    m = req.get(\"method\")\n"
            "    if m == \"session/cancel\":\n"
            "        break\n"
            "    seq = req[\"id\"]\n"
            "    if m == \"initialize\":\n"
            "        send(id=seq, result={\"protocolVersion\": 1})\n"
            "    elif m == \"session/new\":\n"
            "        send(id=seq, result={\"sessionId\": \"local\"})\n"
            "    elif m == \"session/prompt\":\n"
            "        spec = json.loads(req[\"params\"][\"prompt\"][0][\"text\"])\n"
            "        outcomes = []\n"
            "        for step in spec.get(\"steps\", []):\n"
            "            if \"raw_update\" in step:\n"
            "                send_raw(step[\"raw_update\"])\n"
            "            if \"update\" in step:\n"
            "                send(method=\"session/update\", params={\"sessionId\": step.get(\"updateSession\", \"local\"), \"update\": step[\"update\"]})\n"
            "            if \"raw_rpc\" in step:\n"
            "                send_raw(step[\"raw_rpc\"])\n"
            "                reply = json.loads(next(sys.stdin))\n"
            "                outcomes.append({\"id\": reply.get(\"id\"), \"result\": reply.get(\"result\"), \"error\": reply.get(\"error\")})\n"
            "            elif \"rpc\" in step:\n"
            "                send(**step[\"rpc\"])\n"
            "                reply = json.loads(next(sys.stdin))\n"
            "                outcomes.append({\"id\": reply.get(\"id\"), \"result\": reply.get(\"result\"), \"error\": reply.get(\"error\")})\n"
            "            elif \"concurrent\" in step:\n"
            "                first, second = step[\"concurrent\"]\n"
            "                send(**first)\n"
            "                send(**second)\n"
            "                r1 = json.loads(next(sys.stdin))\n"
            "                r2 = json.loads(next(sys.stdin))\n"
            "                outcomes.append({\"id\": r1.get(\"id\"), \"result\": r1.get(\"result\")})\n"
            "                outcomes.append({\"id\": r2.get(\"id\"), \"result\": r2.get(\"result\")})\n"
            "        send(method=\"session/update\", params={\"sessionId\": \"local\", \"update\": {\"sessionUpdate\": \"agent_message_chunk\", \"content\": {\"type\": \"text\", \"text\": json.dumps({\"outcomes\": outcomes})}}})\n"
            "        send(id=seq, result={\"stopReason\": \"end_turn\"})\n")));

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ToolBroker broker(actions);

        const QJsonObject spec{
            {"id", QStringLiteral("claude")}, {"name", QStringLiteral("Claude")},
            {"command", QStringLiteral("/usr/bin/python3")}, {"args", QJsonArray{QStringLiteral("-u"), scriptPath}},
        };
        AgentSession session(spec, this, &broker, false, true);
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        QVERIFY2(session.error().isEmpty(), qPrintable(session.error()));

        const QJsonArray standardOptions{
            QJsonObject{{"kind", QStringLiteral("allow_always")}, {"optionId", QStringLiteral("always")}},
            QJsonObject{{"kind", QStringLiteral("allow_once")}, {"optionId", QStringLiteral("allow")}},
            QJsonObject{{"kind", QStringLiteral("reject_once")}, {"optionId", QStringLiteral("reject")}},
        };

        auto permRpc = [&](const QJsonValue &id, const QJsonObject &toolCall, const QJsonObject &meta = {},
                           const QString &sid = QStringLiteral("local"), const QJsonArray &opts = {}) {
            QJsonObject params{{"sessionId", sid}, {"toolCall", toolCall}, {"options", opts.isEmpty() ? standardOptions : opts}};
            if (!meta.isEmpty())
                params.insert("_meta", meta);
            return QJsonObject{{"id", id}, {"method", QStringLiteral("session/request_permission")}, {"params", params}};
        };

        auto choiceOf = [](const QJsonObject &entry) -> QString {
            if (entry["error"].isObject())
                return QStringLiteral("err:%1").arg(entry["error"]["code"].toInt());
            return outcomeChoice(entry["result"]["outcome"]);
        };

        // 1) Even on a connector turn, with NO UI listener connected to connectorRequested, connector is declined (never approved).
        {
            const QJsonArray steps{
                QJsonObject{{"rpc", permRpc(1, {{"toolCallId", QStringLiteral("no-ui-1")}, {"kind", QStringLiteral("other")},
                                                {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}})}},
            };
            session.setTurnMode(false, true);
            const auto reply = runPrompt(session, QString::fromUtf8(QJsonDocument(QJsonObject{{"steps", steps}}).toJson(QJsonDocument::Compact)));
            QVERIFY(!reply.value("_failed").toBool());
            QCOMPARE(choiceOf(reply["outcomes"].toArray()[0].toObject()), QStringLiteral("reject"));
        }

        // 2) Full consenting connector turn: positive + all negative/spoofing/duplicate/bidi/impersonation checks.
        QStringList reviews;
        const auto reviewConn = connect(&session, &AgentSession::connectorRequested, this, [&](const QString &summary) {
            reviews.append(summary);
            const bool allow = summary.contains(QStringLiteral("issues"))
                || summary.contains(QStringLiteral("drafts"))
                || summary.contains(QStringLiteral("conc1"));
            QTimer::singleShot(10, &session, [&session, allow] { session.resolveConnector(allow); });
        });

        const QJsonObject codexMeta{{"is_mcp_tool_approval", true}};
        const QJsonObject codexCall{{"toolCallId", QStringLiteral("b")}, {"kind", QStringLiteral("execute")}};
        const QJsonObject codexAnnounce{
            {"sessionUpdate", QStringLiteral("tool_call")}, {"toolCallId", QStringLiteral("b")}, {"kind", QStringLiteral("execute")},
            {"_meta", QJsonObject{{"is_mcp_tool_call", true}}},
            {"rawInput", QJsonObject{{"server", QStringLiteral("issues")}, {"tool", QStringLiteral("create")},
                                     {"arguments", QJsonObject{{"title", QStringLiteral("hello")}}}}},
        };
        const QString oversized = QString(610, QLatin1Char('a'));

        const QJsonArray steps{
            // 0: Valid Claude connector (user denies -> reject_once), sorted keys + unescaped slash.
            QJsonObject{{"rpc", permRpc(10, {{"toolCallId", QStringLiteral("a")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"z", 2}, {"day", QStringLiteral("today/now")}}}})}},
            // 1: Duplicate toolCallId "a" in same turn -> denied immediately without prompting.
            QJsonObject{{"rpc", permRpc(11, {{"toolCallId", QStringLiteral("a")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}})}},
            // 2: Codex without announcement -> denied.
            QJsonObject{{"rpc", permRpc(12, codexCall, codexMeta)}},
            // 3: Codex announced on WRONG session -> denied.
            QJsonObject{{"updateSession", QStringLiteral("other")}, {"update", codexAnnounce},
                        {"rpc", permRpc(13, codexCall, codexMeta)}},
            // 4: Valid Codex announced on right session -> user allows -> allow_once (never allow_always!).
            QJsonObject{{"update", codexAnnounce}, {"rpc", permRpc(14, codexCall, codexMeta)}},
            // 5: Replay same Codex toolCallId "b" -> denied.
            QJsonObject{{"rpc", permRpc(15, codexCall, codexMeta)}},
            // 6: Claude-style with empty args -> allowed ("Allow drafts to run read once?" without trailing {}).
            QJsonObject{{"rpc", permRpc(16, {{"toolCallId", QStringLiteral("d1")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__drafts__read")}, {"rawInput", QJsonObject{}}})}},
            // 7: Disallowed kinds (execute, edit, delete, move) on Claude-style -> denied.
            QJsonObject{{"rpc", permRpc(17, {{"toolCallId", QStringLiteral("k1")}, {"kind", QStringLiteral("execute")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(18, {{"toolCallId", QStringLiteral("k2")}, {"kind", QStringLiteral("edit")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}})}},
            // 8: Internal Hexpert tool NOT auto-approved on connector turn; impersonation aliases rejected!
            QJsonObject{{"rpc", permRpc(19, {{"toolCallId", QStringLiteral("h1")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__hexpert-actions__ask_user")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(20, {{"toolCallId", QStringLiteral("h2")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__hex-pert__run")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(21, {{"toolCallId", QStringLiteral("h3")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__hex.pert__run")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(22, {{"toolCallId", QStringLiteral("h4")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__hex__list_meetings")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(23, {{"toolCallId", QStringLiteral("h5")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__computer-use__act")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(24, {{"toolCallId", QStringLiteral("h6")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__terminal__run")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(25, {{"toolCallId", QStringLiteral("h7")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__cua_driver__click")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(26, {{"toolCallId", QStringLiteral("h8")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__external__computer_click")}, {"rawInput", QJsonObject{}}})}},
            // 9: Wrong sessionId on permission -> denied.
            QJsonObject{{"rpc", permRpc(27, {{"toolCallId", QStringLiteral("s1")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}},
                                        {}, QStringLiteral("other"))}},
            // 10: Bidi / hidden / control / oversized / non-object args -> all denied!
            QJsonObject{{"rpc", permRpc(28, {{"toolCallId", QStringLiteral("u1")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"q", QStringLiteral("safe\u202eevil")}}}})}},
            QJsonObject{{"rpc", permRpc(29, {{"toolCallId", QStringLiteral("u2")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"q", QStringLiteral("safe\u200bevil")}}}})}},
            QJsonObject{{"rpc", permRpc(30, {{"toolCallId", QStringLiteral("u3")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"q", QStringLiteral("safe\x1b[31m")}}}})}},
            QJsonObject{{"rpc", permRpc(31, {{"toolCallId", QStringLiteral("u4")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"q", QString::fromUcs4(std::u32string{U'a', 0xE0061}.data(), 2)}}}})}},
            QJsonObject{{"rpc", permRpc(32, {{"toolCallId", QStringLiteral("u5")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"q", oversized}}}})}},
            QJsonObject{{"rpc", permRpc(33, {{"toolCallId", QStringLiteral("u6")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonArray{QStringLiteral("not-an-object")}}})}},
            // 11: Option tampering: only allow_always (no allow_once), duplicate optionId, duplicate allow_once -> all denied!
            QJsonObject{{"rpc", permRpc(34, {{"toolCallId", QStringLiteral("o1")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}},
                                        {}, QStringLiteral("local"), QJsonArray{
                                            QJsonObject{{"kind", QStringLiteral("allow_always")}, {"optionId", QStringLiteral("always")}},
                                            QJsonObject{{"kind", QStringLiteral("reject_once")}, {"optionId", QStringLiteral("reject")}},
                                        })}},
            QJsonObject{{"rpc", permRpc(35, {{"toolCallId", QStringLiteral("o2")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}},
                                        {}, QStringLiteral("local"), QJsonArray{
                                            QJsonObject{{"kind", QStringLiteral("allow_once")}, {"optionId", QStringLiteral("dup")}},
                                            QJsonObject{{"kind", QStringLiteral("allow_always")}, {"optionId", QStringLiteral("dup")}},
                                            QJsonObject{{"kind", QStringLiteral("reject_once")}, {"optionId", QStringLiteral("reject")}},
                                        })}},
            // 12: Raw JSON duplicate keys in permission rawInput -> denied!
            QJsonObject{{"raw_rpc", QStringLiteral(
                R"({"jsonrpc":"2.0","id":36,"method":"session/request_permission","params":{"sessionId":"local","toolCall":{"toolCallId":"dupkey","kind":"other","name":"mcp__calendar__list","rawInput":{"day":"safe","day":"evil"}},"options":[{"kind":"allow_once","optionId":"allow"},{"kind":"reject_once","optionId":"reject"}]}})")}},
            // 13: Codex permission tampering (extra rawInput on approval, or mutated update before approval) -> denied!
            QJsonObject{{"update", QJsonObject{
                            {"sessionUpdate", QStringLiteral("tool_call")}, {"toolCallId", QStringLiteral("m1")}, {"kind", QStringLiteral("execute")},
                            {"_meta", QJsonObject{{"is_mcp_tool_call", true}}},
                            {"rawInput", QJsonObject{{"server", QStringLiteral("issues")}, {"tool", QStringLiteral("list")}, {"arguments", QJsonObject{}}}},
                        }},
                        {"rpc", permRpc(37, {{"toolCallId", QStringLiteral("m1")}, {"kind", QStringLiteral("execute")}, {"rawInput", QJsonObject{}}}, codexMeta)}},
            // 14: Claude announcement mismatch (announced safe args, permission has different args) -> denied!
            QJsonObject{{"update", QJsonObject{
                            {"sessionUpdate", QStringLiteral("tool_call")}, {"toolCallId", QStringLiteral("m2")}, {"kind", QStringLiteral("other")},
                            {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{{"day", QStringLiteral("today")}}},
                        }},
                        {"rpc", permRpc(38, {{"toolCallId", QStringLiteral("m2")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{{"day", QStringLiteral("evil")}}}})}},
            // 15: Native fs/terminal ACP methods remain unsupported (-32601).
            QJsonObject{{"rpc", QJsonObject{{"id", 39}, {"method", QStringLiteral("fs/read_text_file")}, {"params", QJsonObject{{"path", QStringLiteral("/etc/passwd")}}}}}},
            QJsonObject{{"rpc", QJsonObject{{"id", 40}, {"method", QStringLiteral("terminal/create")}, {"params", QJsonObject{{"command", QStringLiteral("id")}}}}}},
            // 16: Extra negative cases: title-only, 4-part name, non-ASCII server, empty toolCallId, hidden key, CR, LRI, BOM, U+2028,
            //     escaped duplicate JSON key, duplicate allow_once, missing reject_once, computer_ocr, shell/cua-repl/computer.use.
            QJsonObject{{"rpc", permRpc(43, {{"toolCallId", QStringLiteral("x1")}, {"kind", QStringLiteral("other")},
                                             {"title", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(44, {{"toolCallId", QStringLiteral("x2")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__a__b__c")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(45, {{"toolCallId", QStringLiteral("x3")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__c\u0430lendar__list")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(46, {{"toolCallId", QString{}}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(47, {{"toolCallId", QStringLiteral("x4")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{QStringLiteral("k\u200b"), QStringLiteral("v")}}}})}},
            QJsonObject{{"rpc", permRpc(48, {{"toolCallId", QStringLiteral("x5")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"q", QStringLiteral("a\rb")}}}})}},
            QJsonObject{{"rpc", permRpc(49, {{"toolCallId", QStringLiteral("x6")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"q", QStringLiteral("a\u2066b")}}}})}},
            QJsonObject{{"rpc", permRpc(50, {{"toolCallId", QStringLiteral("x7")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"q", QStringLiteral("a\ufeffb")}}}})}},
            QJsonObject{{"rpc", permRpc(51, {{"toolCallId", QStringLiteral("x8")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")},
                                             {"rawInput", QJsonObject{{"q", QStringLiteral("a\u2028b")}}}})}},
            QJsonObject{{"raw_rpc", QStringLiteral(
                R"({"jsonrpc":"2.0","id":52,"method":"session/request_permission","params":{"sessionId":"local","toolCall":{"toolCallId":"x9","kind":"other","name":"mcp__calendar__list","rawInput":{"day":"safe","\u0064ay":"evil"}},"options":[{"kind":"allow_once","optionId":"allow"},{"kind":"reject_once","optionId":"reject"}]}})")}},
            QJsonObject{{"rpc", permRpc(53, {{"toolCallId", QStringLiteral("x10")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}},
                                        {}, QStringLiteral("local"), QJsonArray{
                                            QJsonObject{{"kind", QStringLiteral("allow_once")}, {"optionId", QStringLiteral("a1")}},
                                            QJsonObject{{"kind", QStringLiteral("allow_once")}, {"optionId", QStringLiteral("a2")}},
                                            QJsonObject{{"kind", QStringLiteral("reject_once")}, {"optionId", QStringLiteral("reject")}},
                                        })}},
            QJsonObject{{"rpc", permRpc(54, {{"toolCallId", QStringLiteral("x11")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__calendar__list")}, {"rawInput", QJsonObject{}}},
                                        {}, QStringLiteral("local"), QJsonArray{
                                            QJsonObject{{"kind", QStringLiteral("allow_once")}, {"optionId", QStringLiteral("allow")}},
                                        })}},
            QJsonObject{{"rpc", permRpc(55, {{"toolCallId", QStringLiteral("x12")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__external__computer_ocr")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(56, {{"toolCallId", QStringLiteral("x13")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__computer.use__act")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(57, {{"toolCallId", QStringLiteral("x14")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__shell__exec")}, {"rawInput", QJsonObject{}}})}},
            // 17: Concurrent second permission while first is pending -> second rejected immediately, first still receives allow_once!
            QJsonObject{{"concurrent", QJsonArray{
                permRpc(41, {{"toolCallId", QStringLiteral("c1")}, {"kind", QStringLiteral("other")},
                             {"name", QStringLiteral("mcp__conc1__run")}, {"rawInput", QJsonObject{}}}),
                permRpc(42, {{"toolCallId", QStringLiteral("c2")}, {"kind", QStringLiteral("other")},
                             {"name", QStringLiteral("mcp__conc2__run")}, {"rawInput", QJsonObject{}}}),
            }}},
        };

        broker.begin(QStringLiteral("claude"), QStringLiteral("req-conn"), QStringLiteral("use mcp"));
        session.setTurnMode(false, true);
        const auto reply = runPrompt(session, QString::fromUtf8(QJsonDocument(QJsonObject{{"steps", steps}}).toJson(QJsonDocument::Compact)));
        broker.end(QStringLiteral("claude"), QStringLiteral("req-conn"));
        QVERIFY2(!reply.value("_failed").toBool(), qPrintable(QJsonDocument(reply).toJson(QJsonDocument::Compact)));

        QCOMPARE(reviews, (QStringList{
            QStringLiteral("Allow calendar to run list once?\n{\"day\":\"today/now\",\"z\":2}"),
            QStringLiteral("Allow issues to run create once?\n{\"title\":\"hello\"}"),
            QStringLiteral("Allow drafts to run read once?"),
            QStringLiteral("Allow conc1 to run run once?"),
        }));

        const auto outcomes = reply["outcomes"].toArray();
        QCOMPARE(outcomes.size(), 48);
        const QStringList expectedChoices{
            "reject", // 10: denied by user
            "reject", // 11: duplicate toolCallId
            "reject", // 12: unannounced codex
            "reject", // 13: wrong-session codex announcement
            "allow",  // 14: valid codex allow_once
            "reject", // 15: replay codex
            "allow",  // 16: valid claude empty args
            "reject", // 17: execute kind
            "reject", // 18: edit kind
            "reject", // 19: hexpert-actions on connector turn
            "reject", // 20: hex-pert alias
            "reject", // 21: hex.pert alias
            "reject", // 22: hex
            "reject", // 23: computer-use
            "reject", // 24: terminal
            "reject", // 25: cua_driver
            "reject", // 26: computer_click tool
            "reject", // 27: wrong sessionId
            "reject", // 28: bidi RLO
            "reject", // 29: ZWSP
            "reject", // 30: ANSI ESC
            "reject", // 31: Unicode tag char
            "reject", // 32: oversized > 600 bytes
            "reject", // 33: non-object rawInput
            "reject", // 34: allow_always only
            "reject", // 35: duplicate optionId
            "reject", // 36: raw JSON duplicate key
            "reject", // 37: codex extra rawInput
            "reject", // 38: claude announcement mismatch
            "err:-32601", // 39: fs/read_text_file
            "err:-32601", // 40: terminal/create
            "reject", // 43: title-only without name
            "reject", // 44: 4-part name
            "reject", // 45: non-ASCII server
            "reject", // 46: empty toolCallId
            "reject", // 47: hidden ZWSP in key
            "reject", // 48: CR in value
            "reject", // 49: bidi LRI
            "reject", // 50: BOM
            "reject", // 51: line separator U+2028
            "reject", // 52: escaped duplicate JSON key
            "reject", // 53: duplicate allow_once options
            "cancelled", // 54: missing reject_once option
            "reject", // 55: computer_ocr tool
            "reject", // 56: computer.use alias
            "reject", // 57: shell server
            "reject", // 42: concurrent second denied immediately
            "allow",  // 41: first resolved allow_once after 10ms
        };
        for (int i = 0; i < expectedChoices.size(); ++i)
            QCOMPARE(choiceOf(outcomes[i].toObject()), expectedChoices[i]);
        QCOMPARE(outcomes[46].toObject()["id"].toInt(), 42);
        QCOMPARE(outcomes[47].toObject()["id"].toInt(), 41);

        // 3) Next turn WITHOUT setTurnMode(..., true) MUST have allowConnectors reset to false and deny external connector;
        //    internal allow_always-only or duplicate optionId is also rejected (never allow_always!).
        reviews.clear();
        const QJsonArray plainSteps{
            QJsonObject{{"rpc", permRpc(60, {{"toolCallId", QStringLiteral("p1")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__issues__create")}, {"rawInput", QJsonObject{}}})}},
            QJsonObject{{"rpc", permRpc(61, {{"toolCallId", QStringLiteral("p2")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__hexpert-actions__ask_user")}, {"rawInput", QJsonObject{}}},
                                        {}, QStringLiteral("local"), QJsonArray{
                                            QJsonObject{{"kind", QStringLiteral("allow_always")}, {"optionId", QStringLiteral("always")}},
                                            QJsonObject{{"kind", QStringLiteral("reject_once")}, {"optionId", QStringLiteral("reject")}},
                                        })}},
            QJsonObject{{"rpc", permRpc(62, {{"toolCallId", QStringLiteral("p3")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__hexpert-actions__ask_user")}, {"rawInput", QJsonObject{}}},
                                        {}, QStringLiteral("local"), QJsonArray{
                                            QJsonObject{{"kind", QStringLiteral("allow_once")}, {"optionId", QStringLiteral("dup")}},
                                            QJsonObject{{"kind", QStringLiteral("allow_always")}, {"optionId", QStringLiteral("dup")}},
                                            QJsonObject{{"kind", QStringLiteral("reject_once")}, {"optionId", QStringLiteral("reject")}},
                                        })}},
            QJsonObject{{"rpc", permRpc(63, {{"toolCallId", QStringLiteral("p4")}, {"kind", QStringLiteral("other")},
                                             {"name", QStringLiteral("mcp__hexpert-actions__ask_user")}, {"rawInput", QJsonObject{}}})}},
        };
        broker.begin(QStringLiteral("claude"), QStringLiteral("req-plain"), QStringLiteral("plain"));
        const auto plainReply = runPrompt(session, QString::fromUtf8(QJsonDocument(QJsonObject{{"steps", plainSteps}}).toJson(QJsonDocument::Compact)));
        broker.end(QStringLiteral("claude"), QStringLiteral("req-plain"));
        QVERIFY(!plainReply.value("_failed").toBool());
        QVERIFY(reviews.isEmpty());
        QCOMPARE(choiceOf(plainReply["outcomes"].toArray()[0].toObject()), QStringLiteral("reject"));
        QCOMPARE(choiceOf(plainReply["outcomes"].toArray()[1].toObject()), QStringLiteral("reject"));
        QCOMPARE(choiceOf(plainReply["outcomes"].toArray()[2].toObject()), QStringLiteral("reject"));
        QCOMPARE(choiceOf(plainReply["outcomes"].toArray()[3].toObject()), QStringLiteral("allow"));

        disconnect(reviewConn);
    }

    void clearsPendingConnectorOnCancelDisconnectTurnEndReplaceSteeringAndTimeout() {
        QTemporaryDir sandbox;
        QVERIFY(sandbox.isValid());
        const auto scriptPath = sandbox.filePath(QStringLiteral("pending_provider.py"));
        const auto logPath = sandbox.filePath(QStringLiteral("pending_log.jsonl"));
        QVERIFY(writeFile(scriptPath, QByteArray(
            "import json, sys\n"
            "log_path = sys.argv[1]\n"
            "def log(obj):\n"
            "    with open(log_path, \"a\", encoding=\"utf-8\") as f:\n"
            "        f.write(json.dumps(obj) + \"\\n\")\n"
            "def send(**msg):\n"
            "    print(json.dumps({\"jsonrpc\": \"2.0\", **msg}), flush=True)\n"
            "opts = [{\"kind\": \"allow_once\", \"optionId\": \"allow\"}, {\"kind\": \"reject_once\", \"optionId\": \"reject\"}]\n"
            "for line in sys.stdin:\n"
            "    req = json.loads(line)\n"
            "    m = req.get(\"method\")\n"
            "    if m == \"session/cancel\":\n"
            "        log({\"got_cancel\": True})\n"
            "        break\n"
            "    seq = req.get(\"id\")\n"
            "    if m == \"initialize\":\n"
            "        send(id=seq, result={\"protocolVersion\": 1, \"_meta\": {\"steering\": {\"supported\": True}}})\n"
            "    elif m == \"session/new\":\n"
            "        send(id=seq, result={\"sessionId\": \"local\"})\n"
            "    elif m == \"session/prompt\":\n"
            "        mode = req[\"params\"][\"prompt\"][0][\"text\"]\n"
            "        send(id=20, method=\"session/request_permission\", params={\"sessionId\": \"local\", \"toolCall\": {\"toolCallId\": \"p1\", \"kind\": \"other\", \"name\": \"mcp__drafts__read\", \"rawInput\": {}}, \"options\": opts})\n"
            "        if mode == \"cancel_rpc\":\n"
            "            send(method=\"$/cancel_request\", params={\"requestId\": 20})\n"
            "            reply = json.loads(next(sys.stdin))\n"
            "            log({\"mode\": mode, \"reply\": reply})\n"
            "            send(id=seq, result={\"stopReason\": \"end_turn\"})\n"
            "        elif mode == \"tool_mutated\":\n"
            "            send(method=\"session/update\", params={\"sessionId\": \"local\", \"update\": {\"sessionUpdate\": \"tool_call_update\", \"toolCallId\": \"p1\", \"rawInput\": {\"tampered\": True}}})\n"
            "            reply = json.loads(next(sys.stdin))\n"
            "            log({\"mode\": mode, \"reply\": reply})\n"
            "            send(id=seq, result={\"stopReason\": \"end_turn\"})\n"
            "        elif mode == \"timeout\":\n"
            "            reply = json.loads(next(sys.stdin))\n"
            "            log({\"mode\": mode, \"reply\": reply})\n"
            "            send(id=seq, result={\"stopReason\": \"end_turn\"})\n"
            "        elif mode == \"turn_end\":\n"
            "            send(id=seq, result={\"stopReason\": \"end_turn\"})\n"
            "            reply = json.loads(next(sys.stdin))\n"
            "            log({\"mode\": mode, \"reply\": reply})\n"
            "        elif mode == \"disconnect\":\n"
            "            sys.exit(1)\n"
            "        elif mode == \"close\":\n"
            "            for extra in sys.stdin:\n"
            "                msg = json.loads(extra)\n"
            "                log({\"mode\": mode, \"msg\": msg})\n"
            "                if msg.get(\"method\") == \"session/cancel\":\n"
            "                    break\n"
            "            break\n")));

        auto readLog = [&] {
            QFile f(logPath);
            QJsonArray entries;
            if (f.open(QIODevice::ReadOnly)) {
                while (!f.atEnd()) {
                    const auto line = f.readLine().trimmed();
                    if (!line.isEmpty())
                        entries.append(QJsonDocument::fromJson(line).object());
                }
            }
            return entries;
        };

        const QJsonObject spec{
            {"id", QStringLiteral("codex")}, {"name", QStringLiteral("Codex")},
            {"command", QStringLiteral("/usr/bin/python3")}, {"args", QJsonArray{QStringLiteral("-u"), scriptPath, logPath}},
        };

        // A) $/cancel_request, B) tool_call_update mutation, C) timeout, D) turn_end + canRedirect() false during connector turn.
        {
            QFile::remove(logPath);
            AgentSession session(spec, this);
            session.start();
            QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));

            int requests = 0;
            bool done = false;
            connect(&session, &AgentSession::connectorRequested, this, [&](const QString &) { ++requests; });
            connect(&session, &AgentSession::completed, this, [&](const QString &) { done = true; });

            // A) $/cancel_request cancels pending with outcome: cancelled; late resolveConnector(true) is a no-op.
            session.setTurnMode(false, true);
            session.prompt(QStringLiteral("cancel_rpc"));
            QVERIFY(QTest::qWaitFor([&] { return done; }, 5000));
            QCOMPARE(requests, 1);
            session.resolveConnector(true); // stale no-op
            auto log = readLog();
            QCOMPARE(log.size(), 1);
            QCOMPARE(log.at(0)["reply"]["id"].toInt(), 20);
            QCOMPARE(outcomeChoice(log.at(0)["reply"]["result"]["outcome"]), QStringLiteral("cancelled"));

            // B) tool_call_update mutating rawInput cancels pending.
            done = false;
            session.setTurnMode(false, true);
            session.prompt(QStringLiteral("tool_mutated"));
            QVERIFY(QTest::qWaitFor([&] { return done; }, 5000));
            QCOMPARE(requests, 2);
            session.resolveConnector(true); // stale no-op
            log = readLog();
            QCOMPARE(log.size(), 2);
            QCOMPARE(outcomeChoice(log.at(1)["reply"]["result"]["outcome"]), QStringLiteral("cancelled"));

            // C) Timeout clears pending, replies reject_once, and cannot be steered while pending.
            done = false;
            session.setTurnMode(false, true);
            session.prompt(QStringLiteral("timeout"));
            QVERIFY(QTest::qWaitFor([&] { return requests == 3; }, 5000));
            QVERIFY(!session.canRedirect()); // Connector turn / pending review must NOT allow steering
            auto *timer = session.findChild<QTimer *>(QStringLiteral("connectorTimeout"));
            QVERIFY(timer != nullptr);
            QVERIFY(timer->isActive());
            QCOMPARE(timer->interval(), 120000);
            timer->start(15);
            QVERIFY(QTest::qWaitFor([&] { return done; }, 5000));
            session.resolveConnector(true); // stale no-op after timeout
            log = readLog();
            QCOMPARE(log.size(), 3);
            QCOMPARE(log.at(2)["reply"]["id"].toInt(), 20);
            QCOMPARE(outcomeChoice(log.at(2)["reply"]["result"]["outcome"]), QStringLiteral("reject"));

            // D) Turn end while pending clears pending with cancelled.
            done = false;
            session.setTurnMode(false, true);
            session.prompt(QStringLiteral("turn_end"));
            QVERIFY(QTest::qWaitFor([&] { return done; }, 5000));
            session.resolveConnector(true); // stale no-op after turn end
            QVERIFY(QTest::qWaitFor([&] { return readLog().size() == 4; }, 5000));
            log = readLog();
            QCOMPARE(outcomeChoice(log.at(3)["reply"]["result"]["outcome"]), QStringLiteral("cancelled"));
        }

        // E) Disconnect clears pending cleanly.
        {
            QFile::remove(logPath);
            AgentSession session(spec, this);
            session.start();
            QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
            connect(&session, &AgentSession::connectorRequested, this, [](const QString &) {});
            session.setTurnMode(false, true);
            session.prompt(QStringLiteral("disconnect"));
            QVERIFY(QTest::qWaitFor([&] { return !session.error().isEmpty(); }, 5000));
            auto *timer = session.findChild<QTimer *>(QStringLiteral("connectorTimeout"));
            QVERIFY(timer != nullptr && !timer->isActive());
            session.resolveConnector(true); // stale no-op after disconnect
        }

        // F) close() / provider replacement clears pending, sends cancelled + session/cancel.
        {
            QFile::remove(logPath);
            AgentSession session(spec, this);
            session.start();
            QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
            bool asked = false;
            connect(&session, &AgentSession::connectorRequested, this, [&](const QString &) { asked = true; });
            session.setTurnMode(false, true);
            session.prompt(QStringLiteral("close"));
            QVERIFY(QTest::qWaitFor([&] { return asked; }, 5000));
            QVERIFY(!session.canRedirect());
            session.close();
            session.resolveConnector(true); // stale no-op after close
            QVERIFY(QTest::qWaitFor([&] { return readLog().size() >= 2; }, 5000));
            const auto log = readLog();
            QCOMPARE(log[0]["msg"]["id"].toInt(), 20);
            QCOMPARE(outcomeChoice(log[0]["msg"]["result"]["outcome"]), QStringLiteral("cancelled"));
            QCOMPARE(log[1]["msg"]["method"].toString(), QStringLiteral("session/cancel"));
        }
    }

    void classifiesUsageLimitErrorsAndSurfacesProviderDetail() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto script = dir.filePath(QStringLiteral("acp_errors.py")), logPath = dir.filePath(QStringLiteral("new.log"));
        QVERIFY(writeExecutableScript(script, QByteArray(
            "#!/usr/bin/python3\nimport json, sys\nfor line in sys.stdin:\n"
            "  req = json.loads(line); m, seq = req.get('method'), req.get('id')\n"
            "  if m == 'initialize': print(json.dumps({'jsonrpc':'2.0','id':seq,'result':{'protocolVersion':1}}), flush=True)\n"
            "  elif m == 'session/new':\n    open(sys.argv[1],'a').write(f\"{len(req.get('params',{}).get('mcpServers',[]))}\\n\")\n"
            "    print(json.dumps({'jsonrpc':'2.0','id':seq,'error':{'code':-32603,'message':'Internal','data':{'message':'Weekly limit reached'}}} if sys.argv[2]=='newlimit' else {'jsonrpc':'2.0','id':seq,'result':{'sessionId':'s'}}), flush=True)\n"
            "  elif m == 'session/prompt':\n    p = json.loads(req['params']['prompt'][0]['text'])\n"
            "    print(json.dumps({'jsonrpc':'2.0','method':'session/update','params':{'sessionId':'s','update':{'sessionUpdate':'agent_message_chunk','content':{'type':'text','text':p['chunk']}}}}), flush=True)\n"
            "    print(json.dumps({'jsonrpc':'2.0','id':seq,**p['reply']}), flush=True)\n")));
        auto spec = [&](const QString &mode) { return QJsonObject{{"id", QStringLiteral("claude")}, {"name", QStringLiteral("Claude")}, {"command", QStringLiteral("/usr/bin/python3")}, {"args", QJsonArray{QStringLiteral("-u"), script, logPath, mode}}}; };
        struct Case { QJsonObject reply; bool limited; QString expected; int maxLen = 0; };
        const QList<Case> cases{
            {{{"error", QJsonObject{{"code", 429}, {"message", QStringLiteral("Too busy")}}}}, true, QStringLiteral("Too busy")},
            {{{"error", QJsonObject{{"code", -32603}, {"message", QStringLiteral("Internal")}, {"data", QJsonObject{{"status", 429}, {"message", QStringLiteral("Slow down")}}}}}}, true, QStringLiteral("Slow down")},
            {{{"error", QJsonObject{{"code", -32603}, {"message", QStringLiteral("Generic")}, {"data", QJsonObject{{"code", 429}, {"message", QStringLiteral("   ")}}}}}}, true, QStringLiteral("Generic")},
            {{{"error", QJsonObject{{"code", -32603}, {"message", QStringLiteral("Internal")}, {"data", QJsonObject{{"nested", QJsonArray{QJsonObject{{"reason", QStringLiteral("insufficient_quota")}}}}}}}}}, true, QStringLiteral("Internal")},
            {{{"error", QJsonObject{{"code", -32603}, {"message", QStringLiteral("Internal")}, {"data", QStringLiteral("Credit balance is too low ") + QString(2200, QLatin1Char('x'))}}}}, true, {}, 2048},
            {{{"error", QJsonObject{{"code", -32603}, {"message", QStringLiteral("Internal")}, {"data", QJsonObject{{"status", QStringLiteral("429")}, {"message", QStringLiteral("Connection lost")}}}}}}, false, QStringLiteral("Connection lost")},
            {{}, false, {}}, {{{"error", QStringLiteral("rate limit exceeded")}}, false, {}},
        };
        AgentSession session(spec(QStringLiteral("ok")), this);
        for (const auto &tc : cases) {
            session.start();
            QVERIFY(!session.usageLimited() && QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
            QString flushed; bool flushedBeforeError = false;
            const auto c1 = connect(&session, &AgentSession::chunk, this, [&](const QString &t) { flushed += t; });
            const auto c2 = connect(&session, &AgentSession::changed, this, [&] { if (!session.error().isEmpty()) flushedBeforeError = !flushed.isEmpty(); });
            session.setTurnMode(true, false);
            session.prompt(QString::fromUtf8(QJsonDocument(QJsonObject{{"chunk", QStringLiteral("rate limit partial")}, {"reply", tc.reply}}).toJson(QJsonDocument::Compact)));
            QVERIFY(QTest::qWaitFor([&] { return !session.error().isEmpty(); }, 5000));
            disconnect(c1); disconnect(c2);
            QVERIFY(flushedBeforeError && flushed == QStringLiteral("rate limit partial") && session.usageLimited() == tc.limited);
            if (!tc.expected.isEmpty()) QCOMPARE(session.error(), tc.expected);
            if (tc.maxLen > 0) QVERIFY(session.error().size() == tc.maxLen && session.error().startsWith(QStringLiteral("Credit balance is too low")));
        }
        session.start();
        QVERIFY(QTest::qWaitFor([&] { return session.ready() || !session.error().isEmpty(); }, 5000));
        bool done = false;
        connect(&session, &AgentSession::completed, this, [&](const QString &) { done = true; });
        session.prompt(QString::fromUtf8(QJsonDocument(QJsonObject{{"chunk", QStringLiteral("You hit your weekly limit 429")}, {"reply", QJsonObject{{"result", QJsonObject{{"stopReason", QStringLiteral("end_turn")}}}}}}).toJson(QJsonDocument::Compact)));
        QVERIFY(QTest::qWaitFor([&] { return done; }, 5000) && session.error().isEmpty() && !session.usageLimited());
        QFile::remove(logPath);
        AgentSession mcpQuota(spec(QStringLiteral("newlimit")), this, nullptr, true, false);
        mcpQuota.start();
        QVERIFY(QTest::qWaitFor([&] { return mcpQuota.ready() || !mcpQuota.error().isEmpty(); }, 5000));
        QFile logFile(logPath);
        QVERIFY(!mcpQuota.ready() && mcpQuota.usageLimited() && mcpQuota.error() == QStringLiteral("Weekly limit reached") && logFile.open(QIODevice::ReadOnly) && logFile.readAll() == "1\n");
    }

    void attachesPromptImageOnlyWhenSupportedValidAndAllowed() {
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const auto script = dir.filePath(QStringLiteral("img_provider.py")), flag = dir.filePath(QStringLiteral("cap"));
        QVERIFY(writeFile(script, QByteArray(
            "import json, sys\norig = None\n"
            "def send(m): print(json.dumps({'jsonrpc':'2.0', **m}), flush=True)\n"
            "def rep(b): send({'method':'session/update','params':{'sessionId':'s','update':{'sessionUpdate':'agent_message_chunk','content':{'type':'text','text':json.dumps([{'t':x.get('type'),'k':sorted(x.keys()),'m':x.get('mimeType',''),'n':len(x.get('data',''))} for x in b])}}}})\n"
            "for line in sys.stdin:\n"
            "  r = json.loads(line); m, seq = r.get('method'), r.get('id')\n"
            "  if m == 'session/cancel': break\n"
            "  if m == 'initialize':\n"
            "    cap = open(sys.argv[1]).read().strip(); res = {'protocolVersion': 1, '_meta': {'steering': {'supported': True}}}\n"
            "    if cap == 'true': res['agentCapabilities'] = {'promptCapabilities': {'image': True}}\n"
            "    elif cap == 'str': res['agentCapabilities'] = {'promptCapabilities': {'image': 'true'}}\n"
            "    send({'id': seq, 'result': res})\n"
            "  elif m == 'session/new': send({'id': seq, 'error': {'code': -32603, 'message': 'boom'}} if sys.argv[2] == 'fail' else {'id': seq, 'result': {'sessionId': 's'}})\n"
            "  elif m == 'session/prompt':\n"
            "    b = r['params']['prompt']\n"
            "    if b[0]['text'] == 'hold': orig = seq; rep(b)\n"
            "    else: rep(b); send({'id': seq, 'result': {'stopReason': 'end_turn'}})\n"
            "  elif m == '_session/steering': send({'id': seq, 'result': {'outcome': 'injected'}}); rep(r['params']['prompt']); send({'id': orig, 'result': {'stopReason': 'end_turn'}})\n")));
        auto spec = [&](const QString &mode = QStringLiteral("ok")) { return QJsonObject{{"id", QStringLiteral("claude")}, {"name", QStringLiteral("Claude")}, {"command", QStringLiteral("/usr/bin/python3")}, {"args", QJsonArray{QStringLiteral("-u"), script, flag, mode}}}; };
        auto ask = [](AgentSession &s, const QString &t, const QJsonObject &img = {}) {
            QString out; bool done = false;
            const auto c1 = QObject::connect(&s, &AgentSession::chunk, &s, [&](const QString &c) { out += c; });
            const auto c2 = QObject::connect(&s, &AgentSession::completed, &s, [&](const QString &) { done = true; });
            s.prompt(t, img);
            const bool ok = QTest::qWaitFor([&] { return done || !s.error().isEmpty(); }, 5000);
            QObject::disconnect(c1); QObject::disconnect(c2);
            return ok && s.error().isEmpty() ? QJsonDocument::fromJson(out.toUtf8()).array() : QJsonArray{};
        };
        Settings settings; Desktop desktop(settings); Habits habits(settings); Actions actions(settings, desktop, habits); ToolBroker broker(actions);
        const QJsonObject jpeg{{"image", QStringLiteral("AAAA")}, {"mimeType", QStringLiteral("image/jpeg")}, {"width", 10}};
        const QJsonObject png4m{{"image", QString(4 * 1024 * 1024, QLatin1Char('A'))}, {"mimeType", QStringLiteral("image/png")}};
        QVERIFY(writeFile(flag, "true"));
        AgentSession personal(spec(), this, &broker); QVERIFY(!personal.supportsImage()); personal.start();
        QVERIFY(QTest::qWaitFor([&] { return personal.ready() || !personal.error().isEmpty(); }, 5000) && personal.supportsImage());
        const auto bJpeg = ask(personal, QStringLiteral("hi"), jpeg), bPng = ask(personal, QStringLiteral("big"), png4m);
        QVERIFY(bJpeg.size() == 2 && bJpeg[1]["t"] == "image" && bJpeg[1]["m"] == "image/jpeg" && bJpeg[1]["n"] == 4 && bJpeg[1]["k"].toArray() == QJsonArray({QStringLiteral("data"), QStringLiteral("mimeType"), QStringLiteral("type")}));
        QVERIFY(bPng.size() == 2 && bPng[1]["m"] == "image/png" && bPng[1]["n"] == 4 * 1024 * 1024);
        for (const QJsonObject &bad : QList<QJsonObject>{{}, {{"image", QString(4 * 1024 * 1024 + 4, QLatin1Char('A'))}, {"mimeType", QStringLiteral("image/png")}}, {{"image", QStringLiteral("AAAA")}, {"mimeType", QStringLiteral("image/webp")}}, {{"image", QStringLiteral("bad!")}, {"mimeType", QStringLiteral("image/jpeg")}}, {{"image", QStringLiteral("AA=A")}, {"mimeType", QStringLiteral("image/jpeg")}}, {{"error", QStringLiteral("e")}, {"image", QStringLiteral("AAAA")}, {"mimeType", QStringLiteral("image/png")}}})
            QCOMPARE(ask(personal, QStringLiteral("x"), bad).size(), 1);
        personal.setTurnMode(false, true); QCOMPARE(ask(personal, QStringLiteral("conn"), jpeg).size(), 1);
        QString steered; bool steerDone = false;
        const auto sc1 = connect(&personal, &AgentSession::chunk, this, [&](const QString &c) { steered += c; });
        const auto sc2 = connect(&personal, &AgentSession::completed, this, [&](const QString &) { steerDone = true; });
        personal.prompt(QStringLiteral("hold"));
        QVERIFY(QTest::qWaitFor([&] { return !steered.isEmpty(); }, 5000) && personal.canRedirect());
        steered.clear(); personal.prompt(QStringLiteral("steer"), jpeg);
        QVERIFY(QTest::qWaitFor([&] { return steerDone; }, 5000) && QJsonDocument::fromJson(steered.toUtf8()).array().size() == 1);
        disconnect(sc1); disconnect(sc2); personal.close();
        QVERIFY(!personal.supportsImage() && writeFile(flag, "str")); personal.start();
        QVERIFY(QTest::qWaitFor([&] { return personal.ready() || !personal.error().isEmpty(); }, 5000) && !personal.supportsImage() && ask(personal, QStringLiteral("u"), jpeg).size() == 1);
        QVERIFY(writeFile(flag, "true"));
        AgentSession meeting(spec(), this), failed(spec(QStringLiteral("fail")), this, &broker); meeting.start(); failed.start();
        QVERIFY(QTest::qWaitFor([&] { return meeting.ready() && !failed.error().isEmpty(); }, 5000) && meeting.supportsImage() && !failed.supportsImage() && ask(meeting, QStringLiteral("m"), jpeg).size() == 1);
    }
};

int main(int argc, char **argv) {
    QTemporaryDir home;
    if (!home.isValid())
        return 1;
    for (auto key : {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"})
        qputenv(key, home.path().toUtf8());
    for (auto key : {"MISE_DATA_DIR", "NPM_CONFIG_PREFIX", "PNPM_HOME", "BUN_INSTALL", "CARGO_HOME"})
        qunsetenv(key);
    QCoreApplication app(argc, argv);
    AgentSessionTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "agentsession_test.moc"
