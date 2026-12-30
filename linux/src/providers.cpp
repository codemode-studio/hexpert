#include "providers.h"
#include "chatgpt.h"
#include "instructions.h"
#include "presets.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <sys/stat.h>
#include <unistd.h>

namespace {
QJsonObject preset(const QString &id, const QString &name, const QString &command, const QStringList &args) {
    return {{"id", id}, {"name", name}, {"command", command}, {"args", QJsonArray::fromStringList(args)}, {"enabled", false}};
}

const QList<QJsonObject> packages{
    preset("claude", "Claude", "npx", {"-y", "@agentclientprotocol/claude-agent-acp@0.113.0"}),
    preset("codex", "Codex", "npx", {"-y", "@agentclientprotocol/codex-acp@2.12.1"}),
    preset("gemini", "Gemini CLI", "npx", {"-y", "@google/gemini-cli@0.61.0", "--acp"}),
    preset("copilot", "GitHub Copilot", "npx", {"-y", "@github/copilot@1.0.88", "--acp"})
};

const QList<QJsonObject> local{
    preset(ChatGpt::id, "ChatGPT", ChatGpt::command, {"agent"}),
    preset("claude", "Claude", "claude-agent-acp", {}),
    preset("codex", "Codex", "codex-acp", {}),
    preset("gemini", "Gemini CLI", "gemini", {"--acp"}),
    preset("copilot", "GitHub Copilot", "copilot", {"--acp"}),
    preset("grok", "Grok Build", "grok", {"agent", "stdio"}),
    preset("antigravity", "Antigravity", "agy", {"acp"}),
    preset("opencode", "OpenCode", "opencode", {"acp"})
};

QString cleanAbsoluteDir(const QString &raw) {
    if (raw.isEmpty() || raw.contains(QChar::Null) || !QDir::isAbsolutePath(raw))
        return {};
    const auto clean = QDir::cleanPath(raw);
    return clean.isEmpty() || clean == QLatin1String("/") ? QString{} : clean;
}

bool isSafeUserDir(const QString &dir) {
    if (dir.isEmpty())
        return false;
    struct stat st{};
    if (::stat(QFile::encodeName(dir).constData(), &st) != 0)
        return false;
    return S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & S_IWOTH) == 0;
}

QString safeEnvDir(const char *name) {
    const auto dir = cleanAbsoluteDir(qEnvironmentVariable(name));
    return isSafeUserDir(dir) ? dir : QString{};
}
}

QStringList Providers::presetIds() {
    QStringList ids;
    for (const QJsonValue item : Presets::all())
        ids.append(item["id"].toString());
    return ids;
}

QString Providers::meetingInstructions(const QJsonObject &config) {
    const auto id = config["preset"].toString();
    const auto guide = Presets::instructions(id);
    const auto extra = config["instructions"].toString().trimmed().left(32000);
    QStringList parts;
    if (!guide.isEmpty())
        parts << "Preset: " + id + "\n" + guide;
    if (!extra.isEmpty())
        parts << "The user's own instructions take precedence over the preset.\n" + extra;
    return parts.join("\n\n");
}

QStringList Providers::searchPaths() {
    QStringList dirs;
    QSet<QString> seen;
    auto add = [&](const QString &dir) {
        if (!dir.isEmpty() && !seen.contains(dir)) {
            seen.insert(dir);
            dirs.append(dir);
        }
    };

    const auto inherited = qEnvironmentVariable("PATH");
    for (const auto &entry : inherited.split(QDir::listSeparator(), Qt::SkipEmptyParts))
        add(cleanAbsoluteDir(entry));

    auto addUserDir = [&](const QString &raw) {
        const auto dir = cleanAbsoluteDir(raw);
        if (isSafeUserDir(dir))
            add(dir);
    };

    const auto home = cleanAbsoluteDir(QDir::homePath());
    const bool safeHome = isSafeUserDir(home);

    if (const auto stateHome = safeEnvDir("XDG_STATE_HOME"); !stateHome.isEmpty())
        addUserDir(stateHome + QStringLiteral("/omarchy/agent-accounts/bin"));
    if (safeHome) {
        addUserDir(home + QStringLiteral("/.local/state/omarchy/agent-accounts/bin"));
        addUserDir(home + QStringLiteral("/.local/bin"));
        addUserDir(home + QStringLiteral("/bin"));
    }

    const auto dataHome = safeEnvDir("XDG_DATA_HOME");
    auto addMiseRoot = [&](const QString &root) {
        if (!isSafeUserDir(root))
            return;
        addUserDir(root + QStringLiteral("/shims"));
        addUserDir(root + QStringLiteral("/installs/node/lts/bin"));
    };
    if (const auto miseData = safeEnvDir("MISE_DATA_DIR"); !miseData.isEmpty())
        addMiseRoot(miseData);
    if (!dataHome.isEmpty())
        addMiseRoot(dataHome + QStringLiteral("/mise"));
    if (safeHome)
        addMiseRoot(home + QStringLiteral("/.local/share/mise"));

    if (const auto npmPrefix = safeEnvDir("NPM_CONFIG_PREFIX"); !npmPrefix.isEmpty())
        addUserDir(npmPrefix + QStringLiteral("/bin"));
    if (safeHome)
        addUserDir(home + QStringLiteral("/.npm-global/bin"));
    if (!dataHome.isEmpty())
        addUserDir(dataHome + QStringLiteral("/npm/bin"));
    if (safeHome)
        addUserDir(home + QStringLiteral("/.local/share/npm/bin"));

    if (const auto pnpmHome = safeEnvDir("PNPM_HOME"); !pnpmHome.isEmpty())
        addUserDir(pnpmHome);
    if (!dataHome.isEmpty())
        addUserDir(dataHome + QStringLiteral("/pnpm"));
    if (safeHome)
        addUserDir(home + QStringLiteral("/.local/share/pnpm"));

    if (const auto bunInstall = safeEnvDir("BUN_INSTALL"); !bunInstall.isEmpty())
        addUserDir(bunInstall + QStringLiteral("/bin"));
    if (safeHome) {
        addUserDir(home + QStringLiteral("/.bun/bin"));
        addUserDir(home + QStringLiteral("/.yarn/bin"));
    }

    if (const auto cargoHome = safeEnvDir("CARGO_HOME"); !cargoHome.isEmpty())
        addUserDir(cargoHome + QStringLiteral("/bin"));
    if (safeHome)
        addUserDir(home + QStringLiteral("/.cargo/bin"));

    return dirs;
}

QString Providers::findExecutable(const QString &command) {
    if (command.isEmpty() || command.contains(QChar::Null))
        return {};
    auto usable = [](const QString &candidate) -> QString {
        const QFileInfo info(candidate);
        if (!info.exists() || !info.isFile() || !info.isExecutable())
            return {};
        return QDir::cleanPath(info.absoluteFilePath());
    };
    if (QDir::isAbsolutePath(command))
        return usable(command);
    if (command == QLatin1String(ChatGpt::command))
        return usable(ChatGpt::helper());
    if (command.contains(QLatin1Char('/')))
        return {};
    for (const auto &dir : searchPaths()) {
        if (const auto found = usable(QDir(dir).filePath(command)); !found.isEmpty())
            return found;
    }
    return {};
}

Providers::Availability Providers::availability(const QJsonObject &spec) {
    const auto command = spec["command"].toString();
    const bool runnable = !findExecutable(command).isEmpty();
    if (command != "npx" && command != "uvx")
        return {runnable, runnable, false};
    for (const auto &package : packages) {
        if (package["command"] != command || package["args"] != spec["args"])
            continue;
        const auto cli = package["id"].toString();
        return {!findExecutable(cli).isEmpty(), runnable, cli == "claude" || cli == "codex"};
    }
    return {false, runnable, false};
}

QString Providers::displayCommand(const QJsonObject &spec) {
    const auto command = spec["command"].toString();
    static const auto presets = local + packages;
    for (const auto &preset : presets) {
        if (preset["command"] == command && preset["args"] == spec["args"])
            return (QStringList{command} + preset["args"].toVariant().toStringList()).join(' ');
    }
    if (spec["registrySource"].isString() && (command == "npx" || command == "uvx")) {
        const auto args = spec["args"].toArray();
        const int index = command == "npx" ? 1 : 0;
        static const QRegularExpression package(R"(\A(?:@[a-zA-Z0-9_-]+/)?[a-zA-Z0-9][a-zA-Z0-9._-]*@[0-9][a-zA-Z0-9.+_-]*\z)");
        if (args.size() > index && package.match(args[index].toString()).hasMatch())
            return command + ' ' + args[index].toString();
    }
    return command;
}

QStringList Providers::builtInIds() {
    QStringList ids;
    for (const auto &spec : local)
        ids.append(spec["id"].toString());
    return ids;
}

QList<QJsonObject> Providers::list(const Settings &settings, bool includeHidden) {
    QList<QJsonObject> result;
    QSet<QString> used;
    static const QRegularExpression safe(R"(\A[a-zA-Z0-9][a-zA-Z0-9_.-]{0,100}\z)");
    for (const QJsonValue item : settings.data()["agents"].toArray()) {
        const auto id = item["id"].toString();
        if (!safe.match(id).hasMatch() || used.contains(id) || item["command"].toString().isEmpty())
            continue;
        used.insert(id);
        result.append(item.toObject());
    }
    const auto hidden = settings.data()["hiddenProviders"].toArray();
    for (const auto &spec : local) {
        const auto id = spec["id"].toString();
        if (used.contains(id) || (!includeHidden && hidden.contains(id)))
            continue;
        const auto package = std::find_if(packages.cbegin(), packages.cend(),
            [&](const auto &entry) { return entry["id"] == id; });
        if (availability(spec).installed)
            result.append(spec);
        else if (package != packages.cend())
            result.append(*package);
        else if (id != "opencode")
            result.append(spec);
    }
    return result;
}

namespace {
// The order lives in the agents list itself, so versions without an ordered page still follow it.
QJsonArray arranged(const QJsonArray &agents, const QStringList &ids) {
    QJsonArray first, rest;
    for (const auto &id : ids)
        for (const QJsonValue agent : agents)
            if (agent["id"] == id)
                first.append(agent);
    for (const QJsonValue agent : agents)
        if (!ids.contains(agent["id"].toString()))
            rest.append(agent);
    for (const QJsonValue agent : std::as_const(rest))
        first.append(agent);
    return first;
}
}

QStringList Providers::order(const Settings &settings) {
    QStringList ids;
    for (const auto &spec : list(settings))
        if (spec["enabled"].toBool())
            ids.append(spec["id"].toString());
    for (const auto *key : {"preferredAssistant", "assistant"})
        if (const auto id = settings.data()[QLatin1String(key)].toString(); ids.removeOne(id))
            ids.prepend(id);
    return ids;
}

bool Providers::reorder(Settings &settings, const QStringList &ids) {
    auto known = order(settings), wanted = ids;
    known.sort();
    wanted.sort();
    if (ids.isEmpty() || known != wanted)
        return false;
    QJsonObject patch{{"agents", arranged(settings.data()["agents"].toArray(), ids)}, {"preferredAssistant", QJsonValue::Null}};
    if (!settings.data()["assistant"].toString().isEmpty())
        patch.insert("assistant", ids.first());
    return settings.save(patch);
}

bool Providers::update(Settings &settings, const QString &id, const QJsonObject &changes, bool select, const QString &expectedCommand) {
    const auto original = settings.data()["agents"];
    if (!original.isUndefined() && !original.isArray())
        return false;
    auto agents = original.toArray();
    for (auto spec : list(settings)) {
        if (spec.value("id") != id)
            continue;
        if (!expectedCommand.isEmpty() && displayCommand(spec) != expectedCommand)
            return false;
        for (auto it = changes.constBegin(); it != changes.constEnd(); ++it)
            spec.insert(it.key(), it.value());
        int i = 0;
        while (i < agents.size() && agents.at(i)["id"] != id)
            ++i;
        if (i < agents.size())
            agents.replace(i, spec);
        else
            agents.append(spec);
        const auto connected = order(settings);
        const bool joins = spec.value("enabled").toBool() && !connected.contains(id);
        QJsonObject patch{{"agents", joins ? arranged(agents, connected + QStringList{id}) : agents}};
        if (joins)
            patch.insert("preferredAssistant", QJsonValue::Null);
        if (select)
            patch.insert("assistant", id);
        if (!spec.value("enabled").toBool())
            for (auto key : {"assistant", "preferredAssistant"})
                if (settings.data().value(key) == id)
                    patch.insert(key, QJsonValue::Null);
        return settings.save(patch);
    }
    return false;
}

QString Providers::primer(const QJsonObject &config, bool meeting, const QStringList &tools, const QStringList &documents,
                          const QString &earlierWork) {
    const auto text = [&config](const char *key) { return config[QLatin1String(key)].toString().trimmed().left(32000); };
    const auto name = text("name");
    QHash<QString, QString> values{{"name", name.isEmpty() ? "the user" : name}, {"about", text("about")}, {"facts", text("facts")},
                                   {"knowledge", documents.join("\n\n")}};
    QSet<QString> conditions{"linux"};
    if (meeting) {
        values.insert("abstain", abstain);
        if (config["searchMeetings"].toBool())
            conditions.insert("search_meetings");
        if (config.contains("externalHexPath"))
            conditions.insert("hex_notes");
        return Instructions::render(Instructions::File::Meeting, values, conditions);
    }
    values.insert("abstain", abstain);
    values.insert("computer", "Linux computer");
    values.insert("integrations", "Hexpert's own app tools");
    values.insert("tools", tools.join(", "));
    values.insert("earlier_work", earlierWork);
    conditions.unite({tools.begin(), tools.end()});
    if (tools.contains("computer_windows"))
        conditions.insert(tools.contains("computer_batch") ? "autonomous" : "supervised");
    if (config["meetingControls"].toBool())
        conditions.insert("meeting_tools");
    return Instructions::render(Instructions::File::Assistant, values, conditions);
}
