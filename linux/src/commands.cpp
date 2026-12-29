#include "commands.h"
#include "control.h"
#include "decisionstore.h"
#include "knowledge.h"
#include "desktop.h"
#include "providers.h"
#include "presets.h"
#include "storage.h"
#include "toolbroker.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>
#include <cstdio>
#include <optional>

namespace {
enum class Mode { Settings, Actions, Transcripts, MeetingTools };

struct Reply {
    QJsonValue result;
    QString error;
};

Reply failed(const QString &message) { return {{}, message}; }

QByteArray json(const QJsonValue &value) {
    auto wrapped = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return wrapped.mid(1, wrapped.size() - 2);
}

QJsonObject shortcuts(const Settings &settings) {
    auto keys = Desktop::shortcuts();
    for (const auto &key : keys.keys())
        if (settings.data().contains(key))
            keys.insert(key, settings.data()[key]);
    return keys;
}

QString providerName(const QJsonObject &spec) { return spec["name"].toString().isEmpty() ? spec["id"].toString() : spec["name"].toString(); }

QJsonArray disabledModels(const QJsonValue &value) {
    QJsonArray models;
    for (const QJsonValue item : value.toArray())
        if (!item.toString().isEmpty()) models.append(item.toString());
    return models;
}

QJsonArray noteTitles() {
    const QFileInfo root(Settings::folder()), folder(Settings::folder() + "/notes");
    if (root.isSymLink() || !folder.isDir() || folder.isSymLink()) return {};
    const auto rootPath = root.canonicalFilePath(), folderPath = folder.canonicalFilePath();
    if (rootPath.isEmpty() || folderPath != rootPath + "/notes") return {};
    QStringList titles;
    for (const auto &entry : QDir(folderPath).entryInfoList(QDir::Files | QDir::NoSymLinks | QDir::NoDotAndDotDot)) {
        const auto name = entry.fileName(), title = name.endsWith(".md") ? name.chopped(3) : QString{};
        if (!entry.isSymLink() && entry.isFile() && entry.canonicalFilePath() == folderPath + '/' + name
            && !title.isEmpty() && !title.startsWith('.') && !title.contains('/') && !title.contains(QChar::Null))
            titles.append(title);
    }
    titles.sort();
    return QJsonArray::fromStringList(titles);
}

QJsonObject configuration(const Settings &settings) {
    auto values = QJsonObject::fromVariantMap(settings.values());
    const auto keys = shortcuts(settings);
    for (auto it = keys.begin(); it != keys.end(); ++it)
        values.insert(it.key(), it.value());
    QJsonArray agents;
    for (const auto &spec : Providers::list(settings))
        agents.append(QJsonObject{{"id", spec["id"]}, {"name", providerName(spec)},
            {"enabled", spec["enabled"].toBool()}, {"installed", Providers::availability(spec).installed},
            {"disabledModels", disabledModels(spec["disabledModels"])}});
    values.insert("agents", agents);
    values.insert("knowledge", Knowledge::summary(settings.data()["knowledge"].toArray()));
    values.insert("notes", noteTitles());
    values.insert("presets", Presets::all());
    values.insert("presetDetails", Presets::all());
    values.insert("presetIds", QJsonArray::fromStringList(Providers::presetIds()));
    for (auto key : {"assistant", "preferredAssistant", "preset", "decisionModelPath", "llamaServerPath"})
        if (values.value(key).toString().isEmpty())
            values.insert(key, QJsonValue::Null);
    return values;
}

Reply update(Settings &settings, const QJsonObject &args) {
    auto keys = shortcuts(settings);
    const auto defaults = Settings::defaults();
    QStringList enabled;
    for (const auto &agent : Providers::list(settings))
        if (agent["enabled"].toBool())
            enabled.append(agent["id"].toString());
    bool updatingKeys = false;
    for (auto it = args.begin(); it != args.end(); ++it) {
        const auto &key = it.key();
        const auto &value = it.value();
        if (value.isNull() && defaults.value(key).isString() && Settings::choices(key).isEmpty())
            continue;
        if (!Settings::valid(key, value))
            return failed("Invalid setting: " + key);
        if (key == "llamaServerPath" && !value.toString().isEmpty()) {
            const auto path = value.toString();
            if (path != Providers::findExecutable("llama-server")
                && !(path == DecisionStore::serverPath() && DecisionStore::installed()))
                return failed("Choose the installed llama-server or configure a custom executable in config.json.");
        }
        if (key == "decisionModelPath" && !value.toString().isEmpty()) {
            const QFileInfo model(value.toString());
            if (!model.isReadable() || !model.isFile() || model.suffix().toLower() != "gguf")
                return failed("Choose a readable GGUF model.");
        }
        if ((key == "assistant" || key == "preferredAssistant") && !enabled.contains(value.toString()))
            return failed("Choose an enabled provider or null.");
        if (key == "preset" && !Providers::presetIds().contains(value.toString()))
            return failed("Choose a meeting preset or null.");
        if (keys.contains(key)) {
            updatingKeys = true;
            keys.insert(key, value);
        }
    }
    if (updatingKeys && !Desktop::uniqueShortcuts(keys))
        return failed("Choose different shortcuts for each action.");
    if (!args.isEmpty() && !settings.save(args))
        return failed("Could not save settings.");
    return {configuration(settings), {}};
}

Reply writeNote(Settings &settings, const QJsonObject &args) {
    auto title = args["title"].toString().simplified();
    const auto text = args["text"].toString();
    if (title.isEmpty() || title.startsWith('.') || title.contains('/') || title.contains(QChar::Null)
        || title.toUtf8().size() > 240 || text.isEmpty() || text.toUtf8().size() > 96000)
        return failed("Pass a short file name and Markdown text.");
    const auto notes = Settings::folder() + "/notes";
    if (QFileInfo(Settings::folder()).isSymLink() || !Storage::ensureDirectory(notes)
        || QFileInfo(notes).canonicalFilePath() != QFileInfo(Settings::folder()).canonicalFilePath() + "/notes")
        return failed("Could not create the notes folder.");
    const QFileInfo file(notes + '/' + title + ".md");
    if (file.isSymLink() || (file.exists() && (!file.isFile() || !file.isWritable()))
        || !Storage::write(file.filePath(), text.toUtf8()))
        return failed("Could not save the note.");
    if (!settings.updateKnowledge({notes}, false))
        return failed("The note was saved, but the notes folder could not be added to Memory.");
    return {configuration(settings), {}};
}

QString selectedProvider(const QList<QJsonObject> &providers, const QJsonObject &values) {
    for (const auto *key : {"assistant", "preferredAssistant"})
        for (const auto &spec : providers)
            if (!values[key].toString().isEmpty() && spec["enabled"].toBool() && spec["id"] == values[key]) return providerName(spec);
    for (const auto &spec : providers)
        if (spec["enabled"].toBool()) return providerName(spec);
    return {};
}

Reply plan(const Settings &settings, const QJsonObject &args) {
    const auto values = QJsonObject::fromVariantMap(settings.values());
    const auto goals = args["goals"].toArray();
    if (goals.isEmpty())
        return failed("Choose at least one setup goal.");
    const QJsonObject guidance{
        {"dictation", "Select a microphone and model in Speech. Test Dictate in an editable document. No provider is needed."},
        {"software", "Choose a provider for coding questions. Review App Control and allow only the apps you need."},
        {"creative", "Set up a provider and add reference text in Memory with the user's permission."},
        {"office", "Use enabled desktop integrations where applicable. Check the text before sending it in another app."},
        {"research", values["localRouting"].toBool() ? "Check the local decision model in Assistant, confirm provider search and stop before checkout." : "Local routing is off in Assistant. Check provider search and stop before checkout."},
        {"meetings", values["meetingsEnabled"].toBool() ? "Check the microphone in Speech and review enabled providers and shared knowledge. Never start a recording to test setup." : "Meetings are off. Review Meetings, enabled providers and shared knowledge before enabling them."}
    };
    QJsonObject checks;
    for (const QJsonValue goal : goals) {
        const auto name = goal.toString();
        if (checks.contains(name) || !guidance.contains(name))
            return failed("Choose each supported setup goal only once.");
        checks.insert(name, guidance[name]);
    }
    QJsonObject result{{"checks", checks}};
    if (checks.contains("dictation")) {
        result.insert("selectedSpeechModel", values["speechModel"]);
        result.insert("talkMode", values["talkMode"]);
        result.insert("dictationShortcut", shortcuts(settings)["dictationKey"]);
        result.insert("shortcutsEnabled", values["shortcutsEnabled"]);
    }
    if (!checks.contains("dictation") || checks.size() > 1) {
        const auto providers = Providers::list(settings);
        QJsonArray enabled;
        for (const auto &spec : providers)
            if (spec["enabled"].toBool()) enabled.append(providerName(spec));
        result.insert("enabledProviders", enabled);
        const auto provider = selectedProvider(providers, values);
        result.insert("providerCheck", provider.isEmpty()
            ? QStringLiteral("No provider is enabled. Ask which service the user prefers, then guide them through Settings → Assistant and sign-in.")
            : QStringLiteral("Settings currently select %1. Verify sign-in and each required connection separately. Ask before connecting another account.").arg(provider));
    }
    if (checks.contains("office")) {
        static constexpr struct { const char *key, *name; } items[] = {{"finder", "Files"}, {"spotlight", "File Search"},
            {"contacts", "Contacts"}, {"mail", "Mail"}, {"messages", "Messages"}, {"shortcuts", "Shortcuts"}};
        QJsonArray enabled;
        for (const auto &item : items)
            if (values["macIntegrations"][item.key].toBool()) enabled.append(QString::fromLatin1(item.name));
        result.insert("enabledIntegrations", enabled);
    }
    if (checks.contains("software") || checks.contains("creative") || checks.contains("office")) {
        const auto control = values["computerUse"].toObject();
        const auto active = control["enabled"].toBool(), autonomous = control["autonomy"] == "autonomous";
        result.insert("computerUse", active ? control["autonomy"].toString("supervised") : QStringLiteral("off"));
        result.insert("interactionEnabled", active && (autonomous || !control["allowedApps"].toArray().isEmpty())
            && control["allowInteraction"].toBool() && values["setupComplete"].toBool());
    }
    return {result, {}};
}

Reply meeting(const Settings &settings, const QString &name, const QJsonObject &args) {
    if (!settings.meetingsEnabled() || settings.privateMode())
        return failed("Meeting access is off in Settings.");
    const auto id = args["id"].toString();
    if (args.contains("id") && (QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces).compare(id, Qt::CaseInsensitive)))
        return failed("Pass a meeting UUID.");
    if (name == "meeting_status" || name == "record_meeting" || name == "stop_meeting") {
        if (args.contains("title") && (!args["title"].isString() || args["title"].toString().size() > 200))
            return failed("Pass a title of up to 200 characters.");
        auto result = Control::call(name, args);
        return {result, result.value("error").toString()};
    }
    if (!settings.data().value("searchMeetings").toBool())
        return failed("Meeting search is off in Settings.");
    if (name == "get_transcript") {
        const auto key = History::manifest(id).isEmpty() ? id.toLower() : id;
        if (History::manifest(key).isEmpty())
            return failed("Meeting not found.");
        return {History::transcriptLines(key, true).join('\n'), {}};
    }
    const auto query = args["query"].toString().trimmed();
    if (name == "search_transcripts" && query.isEmpty())
        return failed("Pass text to search for.");
    if (name != "list_meetings" && name != "search_transcripts")
        return failed("Unknown meeting tool.");
    QJsonArray records;
    for (const auto &item : History::recordings()) {
        const auto id = item["id"].toString();
        if (name == "list_meetings") {
            records.append(History::summary(id));
            if (records.size() == 50)
                break;
        } else {
            for (const auto &line : History::transcriptLines(id, true, query)) {
                records.append(QJsonObject{{"id", id}, {"title", item["title"]}, {"line", line}});
                if (records.size() == 30)
                    return {records, {}};
            }
        }
    }
    return {records, {}};
}

QJsonObject tools(const Settings &settings, Mode mode) {
    QJsonObject result;
    auto add = [&result](const QString &name, const QString &description, const QJsonObject &props = {}, const QJsonArray &required = {}) {
        const QJsonObject schema{{"type", "object"}, {"properties", props}, {"required", required}, {"additionalProperties", false}};
        result.insert(name, QJsonObject{{"name", name}, {"description", description}, {"inputSchema", schema}});
    };
    const QJsonObject text{{"type", "string"}};
    const QJsonObject strings{{"type", "array"}, {"items", text}, {"minItems", 1}};
    if (mode == Mode::Settings) {
        QJsonObject editable;
        const auto defaults = Settings::defaults();
        for (auto it = defaults.begin(); it != defaults.end(); ++it) {
            if (it.key() == "launcherCenter" || it.key() == "detachedAt") {
                const QJsonObject axis{{"type", "number"}, {"minimum", -100000}, {"maximum", 100000}};
                editable.insert(it.key(), QJsonObject{{"type", QJsonArray{"object", "null"}},
                    {"properties", QJsonObject{{"x", axis}, {"y", axis}}}, {"required", QJsonArray{"x", "y"}},
                    {"additionalProperties", false}});
                continue;
            }
            if (it.value().isObject()) {
                QJsonObject fields;
                const auto section = it.value().toObject();
                for (auto field = section.begin(); field != section.end(); ++field) {
                    if (field.key() == "allowedApps")
                        fields.insert(field.key(), QJsonObject{{"type", "array"}, {"items", text}, {"uniqueItems", true},
                            {"maxItems", 512}, {"description", "Exact .desktop filenames. Protected apps cannot be added."}});
                    else if (field.key() == "autonomy")
                        fields.insert(field.key(), QJsonObject{{"type", "string"}, {"enum", QJsonArray{"supervised", "autonomous"}}});
                    else if (field.value().isNull())
                        fields.insert(field.key(), QJsonObject{{"type", QJsonArray{"string", "null"}}, {"maxLength", 255}});
                    else
                        fields.insert(field.key(), QJsonObject{{"type", "boolean"}});
                }
                editable.insert(it.key(), QJsonObject{{"type", "object"}, {"properties", fields}, {"additionalProperties", false}});
                continue;
            }
            if (it.key() == "autoSleepSeconds") {
                editable.insert(it.key(), QJsonObject{{"type", "integer"}, {"minimum", 10}, {"maximum", 3600}});
                continue;
            }
            if (it.key() == "hiddenProviders") {
                const QJsonObject item{{"type", "string"}, {"enum", QJsonArray::fromStringList(Providers::builtInIds())}};
                editable.insert(it.key(), QJsonObject{{"type", "array"}, {"items", item}, {"uniqueItems", true},
                    {"description", "Built-in provider IDs to skip during discovery. Configured agents are unaffected."}});
                continue;
            }
            if (it.key() == "vocabulary") {
                const QJsonObject word{{"type", "object"}, {"properties", QJsonObject{{"term", text}, {"soundsLike", QJsonObject{{"type", "array"}, {"items", text}}}}},
                    {"required", QJsonArray{"term"}}, {"additionalProperties", false}};
                editable.insert(it.key(), QJsonObject{{"type", "array"}, {"items", word},
                    {"description", "Replace the user's own words to spell a certain way in speech and dictation. Read settings first and pass back the words to keep. soundsLike lists what the speech model writes instead, such as TL draw for tldraw. Leave out ordinary phrases, because each one is replaced."}});
                continue;
            }
            if (const auto choices = Settings::choices(it.key()); !choices.isEmpty()) {
                QJsonObject choice{{"type", "string"}, {"enum", QJsonArray::fromStringList(choices)}};
                if (it.key() == "dictationStyle")
                    choice.insert("description", "How dictated text is written. polished: full sentences, fillers trimmed. casual: lowercase start, no final period. notes: short lines, a list for several items. verbatim: exact words from the speech model.");
                editable.insert(it.key(), choice);
                continue;
            }
            editable.insert(it.key(), QJsonObject{{"type", it.value().isString() ? QJsonValue(QJsonArray{"string", "null"})
                : QJsonValue(it.value().isBool() ? "boolean" : "string")}});
        }
        const QJsonObject modifiers{{"type", "array"}, {"items", QJsonObject{{"type", "string"},
            {"enum", QJsonArray{"control", "option", "shift", "command"}}}}};
        for (const auto &key : Desktop::shortcuts().keys())
            editable.insert(key, QJsonObject{{"type", "object"}, {"properties", QJsonObject{{"key", text}, {"modifiers", modifiers}}},
                {"required", QJsonArray{"key", "modifiers"}}, {"additionalProperties", false}});
        add("get_settings", "Read settings and provider states without exposing provider commands.");
        add("plan_setup", "Return setup checks for dictation, software, creative, office, research or meetings.", {{"goals", strings}}, {"goals"});
        add("update_settings", "Change only the supplied preferences. Read settings first. Ask before enabling desktop control, changing permissions or sharing content.", editable);
        add("add_knowledge", "Share text files or folders with providers. Ask before sharing.", {{"paths", strings}}, {"paths"});
        add("remove_knowledge", "Remove knowledge sources without deleting files.", {{"paths", strings}}, {"paths"});
        add("write_note", "Create or replace a Markdown note by title. Ask before sharing the notes folder with providers.",
            {{"title", text}, {"text", text}}, {"title", "text"});
    }
    if (settings.saveFailed() || !settings.meetingsEnabled() || settings.privateMode())
        return result;
    if (mode == Mode::Settings || mode == Mode::MeetingTools) {
        add("meeting_status", "Check the current recording.");
        add("record_meeting", "Ask the user to approve recording microphone and system audio.", {{"title", text}});
        add("stop_meeting", "Ask to stop recording and wait for local transcription.", {{"id", text}});
    }
    if ((mode == Mode::Settings || mode == Mode::Transcripts) && settings.data().value("searchMeetings").toBool()) {
        add("list_meetings", "List the latest 50 recordings.");
        add("get_transcript", "Read a timestamped transcript.", {{"id", text}}, {"id"});
        add("search_transcripts", "Return up to 30 matching lines.", {{"query", text}}, {"query"});
    }
    return result;
}

Reply call(Settings &settings, Mode mode, const QString &name, const QJsonObject &args, const QJsonObject &schema) {
    if (settings.saveFailed())
        return failed("Could not read settings.");
    for (auto key : args.keys())
        if (!schema["properties"].toObject().contains(key))
            return failed("Unexpected argument: " + key);
    for (const QJsonValue key : schema["required"].toArray())
        if (!args.contains(key.toString()))
            return failed("Missing argument: " + key.toString());
    if (mode != Mode::Settings)
        return meeting(settings, name, args);
    if (name == "get_settings")
        return {configuration(settings), {}};
    if (name == "update_settings")
        return update(settings, args);
    if (name == "plan_setup")
        return plan(settings, args);
    if (name == "write_note")
        return writeNote(settings, args);
    if (name == "add_knowledge" || name == "remove_knowledge") {
        QStringList paths;
        for (const QJsonValue path : args["paths"].toArray()) {
            if (path.toString().trimmed().isEmpty())
                return failed("Pass file or folder paths.");
            paths.append(path.toString());
        }
        if (!settings.updateKnowledge(paths, name == "remove_knowledge"))
            return failed("Could not update knowledge sources. Check the paths and available text files.");
        return {configuration(settings), {}};
    }
    return meeting(settings, name, args);
}

QJsonObject rpc(const QByteArray &line, Mode mode) {
    QJsonParseError parse;
    const auto input = QJsonDocument::fromJson(line, &parse).object();
    QJsonObject reply{{"jsonrpc", "2.0"}, {"id", input.contains("id") ? input["id"] : QJsonValue::Null}};
    auto error = [&](int code, const QString &message) {
        reply.insert("error", QJsonObject{{"code", code}, {"message", message}});
        return reply;
    };
    if (parse.error)
        return error(-32700, "Parse error");
    if (!input.value("method").isString())
        return error(-32600, "Invalid request");
    if (!input.contains("id"))
        return {};
    const auto method = input["method"].toString();
    const auto params = input["params"].toObject();
    QJsonObject result;
    if (method == "initialize") {
        const QStringList versions{"2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25"};
        const auto version = params["protocolVersion"].toString();
        result = {{"protocolVersion", versions.contains(version) ? version : versions.last()},
            {"capabilities", QJsonObject{{"tools", QJsonObject{}}}},
            {"serverInfo", QJsonObject{{"name", "hexpert"}, {"title", "Hexpert"}, {"version", "0.1.0"}}},
            {"instructions", "Read settings first. Ask before changing privacy, enabling meeting access or sharing files with providers."}};
        if (mode == Mode::Actions) {
            result.insert("serverInfo", QJsonObject{{"name", "hexpert-actions"}, {"version", "0.1.0"}});
            result.insert("instructions", "Pass the current Request ID to every tool. Respect refusals. Never repeat a completed action.");
        } else if (mode == Mode::Transcripts) {
            result.insert("serverInfo", QJsonObject{{"name", "hex"}, {"title", "Hexpert Meetings"}, {"version", "0.1.0"}});
            result.insert("instructions", "Read local meeting transcripts when needed to answer a question.");
        } else if (mode == Mode::MeetingTools) {
            result.insert("serverInfo", QJsonObject{{"name", "hexpert-meetings"}, {"title", "Hexpert Meetings"}, {"version", "0.1.0"}});
            result.insert("instructions", "Only request a recording when the user asks. Hexpert confirms recording changes in its overlay.");
        }
    } else if (mode == Mode::Actions && (method == "tools/list" || method == "tools/call")) {
        result = ToolBroker::forward(method, params);
    } else if (method == "tools/list" || method == "tools/call") {
        Settings settings;
        const auto available = tools(settings, mode);
        if (method == "tools/list") {
            QJsonArray entries;
            for (const auto &entry : available)
                entries.append(entry);
            result.insert("tools", entries);
        } else {
            const auto name = params["name"].toString();
            if (!available.contains(name))
                return error(-32602, "Unknown or disabled tool: " + name);
            if (params.contains("arguments") && !params["arguments"].isObject())
                return error(-32602, "Pass arguments as an object.");
            const auto output = call(settings, mode, name, params["arguments"].toObject(), available[name]["inputSchema"].toObject());
            const auto text = !output.error.isEmpty() ? output.error : output.result.isString() ?
                output.result.toString() : QString::fromUtf8(json(output.result));
            result.insert("content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}});
            if (!output.error.isEmpty())
                result.insert("isError", true);
        }
    } else if (method != "ping")
        return error(-32601, "Method not found");
    reply.insert("result", result);
    return reply;
}

Reply cli(const QStringList &args) {
    const auto command = args.value(0);
    Settings settings;
    if (settings.saveFailed())
        return failed("Could not read settings.");
    if (args.size() == 1) {
        if (command == "list")
            return meeting(settings, "list_meetings", {});
        if (command == "status")
            return meeting(settings, "meeting_status", {});
        if (command == "record" || command == "stop")
            return meeting(settings, command + "_meeting", {});
    }
    if (command == "record" && args.size() == 3 && args[1] == "--title")
        return meeting(settings, "record_meeting", {{"title", args[2]}});
    if (command == "stop" && args.size() == 3 && args[1] == "--id")
        return meeting(settings, "stop_meeting", {{"id", args[2]}});
    if (command == "transcript" && args.size() == 2)
        return meeting(settings, "get_transcript", {{"id", args[1]}});
    if (command == "search" && args.size() == 2)
        return meeting(settings, "search_transcripts", {{"query", args[1]}});
    return failed("Usage: hexpert meetings status | record [--title NAME] | stop [--id UUID] | list | transcript UUID | search TEXT");
}
}

QJsonObject Commands::setupPlan(const Settings &settings, const QJsonObject &arguments) {
    const auto reply = plan(settings, arguments);
    return reply.error.isEmpty() ? reply.result.toObject() : QJsonObject{{"error", reply.error}};
}

int Commands::run(const QStringList &arguments) {
    if (arguments.isEmpty())
        return 1;
    const auto &command = arguments.first();
    if (command == "--help") {
        std::puts("Usage: hexpert [--settings | --setup | --show | --hide | --toggle | --hidden | mcp | meetings COMMAND]");
        return 0;
    }
    const auto mode = command == "mcp" ? std::optional(Mode::Settings)
        : command == "assistant-tools" ? std::optional(Mode::Actions)
        : command == "transcripts" ? std::optional(Mode::Transcripts)
        : command == "meeting-tools" ? std::optional(Mode::MeetingTools)
        : std::nullopt;
    if (mode) {
        QFile input;
        if (arguments.size() != 1 || !input.open(stdin, QIODevice::ReadOnly))
            return 1;
        for (;;) {
            const auto line = input.readLine(2 * 1024 * 1024);
            if (line.isEmpty())
                break;
            if (!line.endsWith('\n') && line.size() >= 2 * 1024 * 1024 - 1)
                return 1;
            if (line.trimmed().isEmpty())
                continue;
            const auto reply = rpc(line, *mode);
            if (!reply.isEmpty()) {
                std::puts(json(reply).constData());
                std::fflush(stdout);
            }
        }
        return 0;
    }
    const auto output = cli(arguments.mid(1));
    if (!output.error.isEmpty()) {
        std::fprintf(stderr, "%s\n", json(QJsonObject{{"error", output.error}}).constData());
        return 1;
    }
    std::puts(json(output.result).constData());
    return 0;
}
