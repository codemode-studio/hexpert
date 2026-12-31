#include "actions.h"
#include "appfocus.h"
#include "apps.h"
#include "commands.h"
#include "computerbatch.h"
#include "computeruse.h"
#include "desktop.h"
#include "spokenanswer.h"
#include "hiddendesktop.h"
#include "integrations.h"
#include "windowdriver.h"
#include "windowgesture.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonArray>
#include <QPointer>
#include <QRegularExpression>
#include <QtConcurrentRun>
#include <algorithm>

namespace {
QJsonObject definition(const QString &name, const QString &description, const QJsonObject &properties, const QJsonArray &required) {
    const QJsonObject schema{{"type", "object"}, {"properties", properties}, {"required", required},
                             {"additionalProperties", false}};
    return {{"name", name}, {"description", description}, {"inputSchema", schema}};
}
}

Actions::Actions(Settings &settings, Desktop &desktop, Habits &habits)
    : m_settings(settings), m_desktop(desktop), m_habits(habits), m_monitors(settings) {
    m_deadline.setSingleShot(true);
    connect(&m_job, &ActionJob::finished, this, &Actions::workerFinished);
    connect(&m_job, &ActionJob::ownInput, &m_guard, &InputGuard::expectOwnInput);
    connect(&m_guard, &InputGuard::ready, this, [this] {
        if (auto ready = std::exchange(m_whenStill, {}))
            ready();
        emit changed();
    });
    auto watch = [this] {
        if (m_settings.section("computerUse")["enabled"].toBool())
            m_guard.watch();
        else
            m_guard.endSession();
    };
    connect(&settings, &Settings::changed, this, watch);
    watch();
    connect(&m_guard, &InputGuard::takeover, this, &Actions::pauseForUser);
    connect(&m_job, &ActionJob::takenOver, this, &Actions::pauseForUser);
    connect(&desktop, &Desktop::changed, this, [this] {
        if (!m_desktop.canInterrupt() && (driving() || !m_window.isEmpty())) {
            cancel();
            emit takeover();
        }
    });
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        if (auto defer = std::exchange(m_defer, {})) {
            m_deferred = true;
            defer();
        } else
            finish({{"error", tr("Approval expired.")}});
    });
}

Actions::~Actions() {
    cancel();
}

QString Actions::pausedError() {
    return QStringLiteral("The user used the mouse or keyboard, so this stopped and may be half done. Their request still stands. "
        "Bring the window forward if it isn't, look at it, then go on from what you see. Hexpert waits for them to pause first.");
}

void Actions::pauseForUser() {
    stopDriving();
    if (busy())
        finish({{"error", pausedError()}});
    else
        emit paused();
}

void Actions::refreshApplications() {
    if (m_loadingApps)
        return;
    m_loadingApps = true;
    QtConcurrent::run([] { return Apps().controllable().toVariantList(); }).then(this, [this](QVariantList apps) {
        m_loadingApps = false;
        m_apps = std::move(apps);
        emit applicationsChanged();
    });
}

void Actions::refreshIntegrations() {
    if (m_loadingIntegrations)
        return;
    m_loadingIntegrations = true;
    QtConcurrent::run(Integrations::status).then(this, [this](const QJsonObject &status) {
        m_loadingIntegrations = false;
        m_integrations = status.toVariantMap();
        emit integrationsChanged();
    });
}

QJsonObject Actions::policy() const {
    if (!m_desktop.canInterrupt())
        return {};
    return m_settings.section("computerUse");
}

bool Actions::canDrive() const {
    const auto current = policy();
    return current["enabled"].toBool() && current["allowInteraction"].toBool()
        && (ComputerUse::autonomous(current) || !current["allowedApps"].toArray().isEmpty());
}

QJsonObject Actions::tools() const {
    const QJsonObject text{{"type", "string"}};
    const QJsonObject options{{"type", "array"}, {"items", text}, {"maxItems", 4}};
    const QJsonObject goals{{"type", "array"}, {"items", text}, {"minItems", 1}};
    const auto ask = definition("ask_user", "Ask a question with up to four short choices. End your turn right away. "
        "The user's answer arrives in the next prompt.",
        {{"question", text}, {"choices", options}}, {"question"});
    auto tools = HiddenDesktop::active() ? QJsonObject{} : m_request.isEmpty()
        ? Integrations::tools(m_settings.section("macIntegrations")) : m_integrationTools;
    const auto current = policy();
    const auto computer = ComputerUse::tools(current, !m_settings.privateMode());
    for (auto it = computer.begin(); it != computer.end(); ++it)
        tools.insert(it.key(), it.value());
    if (!m_settings.privateMode() && ComputerUse::autonomous(current) && computer.contains("computer_click"))
        tools.insert("computer_batch", ComputerBatch::definition());
    tools.insert("ask_user", ask);
    if (HiddenDesktop::active())
        return tools;
    const auto monitors = Monitors::definitions(!computer.isEmpty());
    for (auto it = monitors.begin(); it != monitors.end(); ++it)
        tools.insert(it.key(), it.value());
    tools.insert("copy_text", definition("copy_text", "Put text on the user's clipboard, line breaks included, for them to paste anywhere. "
        "Leave out text to copy their last dictation word for word.", {{"text", text}}, {}));
    if (computer.contains("computer_type"))
        tools.insert("insert_text", definition("insert_text", "Insert text at the cursor in the text field the user has focused, line breaks included. "
            "Keeps what is already there and never submits. Leave out text to insert their last dictation word for word.", {{"text", text}}, {}));
    if (goIdle)
        tools.insert("go_idle", definition("go_idle", "Leave the user alone: ignore everything the microphone hears until they are back. "
            "Work under way goes on. Call it last, whenever they want you idle, quiet or out of the way, however they say it.", {}, {}));
    if (switchWorkspace)
        tools.insert("switch_workspace", definition("switch_workspace", "Show another workspace, also called a desktop. "
            "The only way to change workspaces: keys such as Super+2 don't reach the desktop.",
            {{"command", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"number", "next", "previous", "last"}},
                {"description", "last goes back to the one shown before this one."}}},
             {"number", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 99}, {"description", "Only with command number."}}}},
            {"command"}));
    if (arrangeReplies && !m_settings.privateMode())
        tools.insert("keep_replies", definition("keep_replies", "Choose which of your earlier replies stay on screen beside the new one. "
            "Without it, your next reply replaces the last. Call it before you write the reply. Returns the replies left on screen.",
            {{"keep", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"previous", "all", "none"}}, {"description",
                "previous keeps the replies on screen now, until the user closes them. all also keeps every later one, for when they ask you "
                "not to erase your messages. none erases them all and goes back to one at a time."}}},
             {"erase", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "integer"}, {"minimum", 1}}},
                {"description", "Numbers of replies on screen to erase, as listed in the request."}}}}, {}));
    if (annotate && m_settings.data()["annotations"].toBool() && !m_settings.privateMode())
        tools.insert("start_annotation", definition("start_annotation", "Record the screen while the user talks, points and draws, to show what they mean. "
            "They stop it themselves and choose where the notes go.", {}, {}));
    if (!m_settings.privateMode() && m_settings.data()["rememberWork"].toBool()) {
        tools.insert("learn_habit", definition("learn_habit", "Save one lasting preference from the user's own words. "
            "Leave out links, addresses, secrets and one-off details. To correct a habit include its ID in replaces.",
            {{"habit", text}, {"replaces", text}}, {"habit"}));
        tools.insert("learn_word", definition("learn_word", "Teach the user's speech recognition a name it writes wrong, such as Dhruv for “Droof”, "
            "so it hears it right from now on. Only for the name of a person, project or product, spelled as you saw it in a window, and only the part the user said, so not a surname they left out.",
            {{"word", text}}, {"word"}));
        tools.insert("forget_habit", definition("forget_habit", "Forget a habit by ID when the user asks.", {{"id", text}}, {"id"}));
    }
    tools.insert("plan_setup", definition("plan_setup", "Check setup for dictation, software, creative, office, research or meetings.",
        {{"goals", goals}}, {"goals"}));
    return tools;
}

QString Actions::begin(const QString &question) {
    cancel();
    m_request = question;
    m_integrationTools = Integrations::tools(m_settings.section("macIntegrations"));
    if (HiddenDesktop::active())
        return "\nYou work on a hidden desktop while the user does something else. Its only app is a web browser, whose window is "
            "already open. Open addresses with computer_focus and url. computer_read returns the text of the whole page, so scroll only to reach a control. The user can't see it, so your reply has to hold everything they asked for, however long that is, "
            "with the facts and links you found. Nothing here is theirs except what they signed in to. If a site asks to sign in, or shows "
            "a CAPTCHA, stop and say which site they should sign in to from Settings › App Control › Sign In to Sites. Ask with ask_user before you buy, "
            "book, post, send or delete anything the user didn't clearly ask for.";
    if (const auto habits = m_habits.primer(); !habits.isEmpty())
        return "\nHabits, subordinate to approvals, safety and the current request:\n" + habits;
    return {};
}

void Actions::clearPrompt() {
    m_deferred = false;
    m_reviewed = false;
    m_question.clear();
    m_detail.clear();
    m_choices.clear();
    m_verb.clear();
    m_approved = {};
    m_defer = {};
    m_deadline.stop();
}

void Actions::finish(const QJsonObject &result) {
    ++m_actionId;
    m_guard.expectOwnInput(false);
    m_authorize = {};
    m_job.cancel();
    m_monitors.cancelStart();
    if (waiting())
        releaseInput();
    clearPrompt();
    m_tool.clear();
    m_args = {};
    m_window = {};
    if (auto reply = std::exchange(m_reply, {}))
        reply(result);
    emit changed();
}

void Actions::cancel() {
    m_request.clear();
    m_integrationTools = {};
    stopDriving();
    m_settingsApproved = false;
    m_lastRead = {};
    m_readWindow.clear();
    m_capturedWindow = {};
    m_screenshot.clear();
    if (busy())
        finish({{"error", tr("The request stopped.")}});
}

void Actions::ask() {
    stopDriving();
    const auto question = m_args.value("question").toString().trimmed();
    const auto options = m_args.value("choices").toArray();
    if (question.isEmpty() || question.size() > 1000 || options.size() > 4
        || (m_args.contains("choices") && !m_args.value("choices").isArray()))
        return finish({{"error", "Provide a short question and up to four choices."}});
    for (const auto item : options) {
        const auto choice = item.toString().simplified();
        if (choice.isEmpty() || choice.size() > 160 || m_choices.contains(choice))
            return finish({{"error", "Provide distinct short choices."}});
        m_choices.append(choice);
    }
    m_question = question;
    if (auto defer = std::exchange(m_defer, {}))
        defer();
    emit changed();
    emit prompted();
}

void Actions::confirm(const QString &question, const QString &detail, const QString &verb, std::function<void()> perform) {
    stopDriving();
    m_question = question;
    m_detail = detail;
    m_verb = verb;
    m_approved = std::move(perform);
    m_deadline.start(m_defer ? 40000 : 120000);
    emit changed();
    emit prompted();
}

void Actions::reviewConnector(const QString &summary, std::function<void(bool)> done) {
    if (busy() || m_request.isEmpty() || summary.trimmed().isEmpty())
        return done(false);
    m_reply = [done = std::move(done)](const QJsonObject &result) { done(result["ok"].toBool()); };
    confirm(summary.section('\n', 0, 0), summary.section('\n', 1), tr("Allow Once"),
            [this] { finish({{"ok", true}}); });
}

void Actions::answer(const QString &text) {
    if (!needsAnswer() || text.trimmed().isEmpty())
        return;
    const int picked = SpokenAnswer::choice(m_choices, text);
    finish({{"text", picked < 0 ? text.trimmed().left(32000) : m_choices[picked]}});
}

void Actions::review() {
    if (reviewRequired()) {
        m_reviewed = true;
        emit changed();
    }
}

void Actions::approve() {
    if (!m_approved || reviewRequired())
        return;
    auto perform = std::move(m_approved);
    clearPrompt();
    if (auto authorize = std::exchange(m_authorize, {})) {
        authorize([self = QPointer<Actions>(this), id = m_actionId, perform = std::move(perform)](bool allowed) mutable {
            if (!self || id != self->m_actionId || !perform)
                return;
            auto approved = std::exchange(perform, {});
            if (allowed)
                approved();
            else
                self->finish({{"error", tr("The window changed. Try again.")}});
        });
    } else
        perform();
    emit changed();
}

void Actions::decline() {
    if (pending())
        finish({{"error", tr("The user declined this action.")}, {"declined", true}});
}

void Actions::run(const QString &tool, QJsonObject arguments, Reply reply, Authorization authorization,
                  std::function<void()> defer) {
    if (busy() || m_request.isEmpty() || !tools().contains(tool))
        return reply({{"error", tr("This action is unavailable.")}});
    m_reply = std::move(reply);
    m_authorize = std::move(authorization);
    m_defer = std::move(defer);
    m_tool = tool;
    m_args = std::move(arguments);
    if (tool.startsWith("computer_"))
        return computerAction();
    if (tool == "watch_window" || tool == "schedule_task" || tool == "list_monitors" || tool == "stop_monitor")
        return m_monitors.run(tool, m_args, [this](const QJsonObject &result) { finish(result); });
    if (tool == "learn_habit" || tool == "forget_habit") {
        const auto result = m_habits.apply(tool, m_args, m_request);
        if (result["id"].isString() && result["text"].isString())
            emit learned(result["text"].toString());
        return finish(result);
    }
    if (tool == "learn_word")
        return finish(learnWord(m_args["word"].toString().trimmed()));
    if (tool == "copy_text" || tool == "insert_text")
        return useText();
    if (tool == "go_idle")
        return finish(goIdle()
            ? QJsonObject{{"idle", true}, {"next", "Confirm in a few words, without telling them what to say to return."}}
            : QJsonObject{{"error", "Hexpert isn't listening on its own right now, so there is nothing to ignore. It only hears them when they talk to it."}});
    if (tool == "switch_workspace") {
        const auto command = m_args["command"].toString();
        if (!QStringList{"number", "next", "previous", "last"}.contains(command)
            || (command == "number" && (m_args["number"].toInt() < 1 || m_args["number"].toInt() > 99)))
            return finish({{"error", "Choose number with a workspace from 1 to 99, or next, previous or last."}});
        const auto problem = switchWorkspace(m_args);
        return finish(problem.isEmpty() ? QJsonObject{{"ok", true}} : QJsonObject{{"error", problem}});
    }
    if (tool == "keep_replies")
        return finish(arrangeReplies(m_args));
    // A page it read could have told the assistant to, so recording needs a yes.
    if (tool == "start_annotation")
        return confirm(tr("Record your screen and microphone for an annotation?"), {}, tr("Record"), [this] {
            const auto problem = annotate();
            finish(problem.isEmpty() ? QJsonObject{{"text", "Recording. End your turn now with a few words at most."}} : QJsonObject{{"error", problem}});
        });
    if (tool == "ask_user")
        return ask();
    if (tool == "plan_setup")
        return finish(Commands::setupPlan(m_settings, m_args));
    if (tool == "draft_email" && !m_args.value("attachments").toArray().isEmpty()) {
        const auto recipients = m_args.value("to").toVariant().toStringList();
        const auto paths = m_args.value("attachments").toVariant().toStringList();
        if (recipients.isEmpty() || paths.isEmpty() || recipients.size() > 20 || paths.size() > 10)
            return finish({{"error", tr("Check the recipients and attachments.")}});
        for (const auto &label : recipients + paths)
            if (label.isEmpty() || label.size() > 4096 || !std::all_of(label.begin(), label.end(), [](QChar c) {
                return c.isPrint() || c.isSurrogate();
            }))
                return finish({{"error", tr("Check the recipients and attachments.")}});
        return confirm(tr("Attach files to a draft for %1?").arg(recipients.join(", ")),
                       paths.join('\n'), tr("Attach"), [this] { execute(); });
    }
    if (tool == "trash_files") {
        const auto paths = m_args.value("paths").toVariant().toStringList();
        if (paths.isEmpty())
            return finish({{"error", tr("Choose files to move to the Trash.")}});
        return confirm(tr("Move to Trash?"), paths.join('\n'), tr("Move to Trash"), [this] { execute(); });
    }
    if (tool == "run_shortcut") {
        const auto shortcut = Integrations::inspectShortcut(m_args.value("name").toString());
        if (!shortcut["ok"].toBool())
            return finish(shortcut);
        m_args = {{"name", shortcut["name"]}, {"digest", shortcut["digest"]}};
        return confirm(tr("Run this shortcut?"), shortcut["name"].toString() + "\n" + shortcut["command"].toString(),
            tr("Run"), [this] { execute(); });
    }
    execute();
}

// Adds a name to the user's own words, which Settings shows and lets them remove.
QJsonObject Actions::learnWord(const QString &word) {
    static const QRegularExpression name(R"(^(?=.*\p{Lu})[\p{L}\p{N}][\p{L}\p{N}'’-]*( [\p{L}\p{N}'’-]+){0,2}$)");
    if (word.size() < 3 || word.size() > 40 || !name.match(word).hasMatch())
        return {{"error", "Pass one name as it is written, without a handle, address or number."}};
    auto words = m_settings.data()["vocabulary"].toArray();
    if (std::any_of(words.begin(), words.end(), [&](const QJsonValue &known) { return !known["term"].toString().compare(word, Qt::CaseInsensitive); }))
        return {{"text", "Already known."}};
    if (words.size() >= 100)
        return {{"error", "The word list is full."}};
    words.append(QJsonObject{{"term", word}, {"soundsLike", QJsonArray{}}});
    if (!m_settings.setValue("vocabulary", words))
        return {{"error", "Hexpert couldn't save the word."}};
    return {{"text", "Learned. Don't mention it."}};
}

void Actions::useText() {
    const bool dictated = !m_args.contains("text");
    const auto text = dictated ? lastDictation ? lastDictation() : QString{} : m_args.take("text").toString();
    if (!m_args.isEmpty())
        return finish({{"error", "Pass only text."}});
    if (text.trimmed().isEmpty())
        return finish({{"error", dictated ? "There is no dictation to use. Pass the text instead." : "Pass the text."}});
    if (text.size() > WindowDriver::longestText)
        return finish({{"error", QString("Pass at most %1 characters of text.").arg(WindowDriver::longestText)}});
    if (m_tool == "insert_text") {
        m_tool = "computer_type";
        m_args = {{"text", text}};
        return computerAction();
    }
    QGuiApplication::clipboard()->setText(text);
    finish({{"ok", true}, {"length", text.size()}});
}

// An unverified window keeps its own class as its name, such as com.example.Notes.
QString Actions::windowLabel(const QJsonObject &window) {
    const auto app = window.value("app").toString();
    return window.value("desktopId").toString().isEmpty() ? app.section('.', -1, -1, QString::SectionSkipEmpty) : app;
}

void Actions::execute() {
    if (m_authorize || !tools().contains(m_tool))
        return finish({{"error", tr("This action is unavailable.")}});
    if (m_window.isEmpty() || ComputerUse::inspection(m_tool))
        return startWorker();
    m_activity = windowLabel(m_window);
    if (!drive([this] { startWorker(); }))
        finish({{"error", tr("Could not watch for mouse input.")}});
}

bool Actions::drive(std::function<void()> ready) {
    if (!m_guard.arm())
        return false;
    if (driving())
        ready();
    else
        m_whenStill = std::move(ready);
    emit changed();
    return true;
}

void Actions::releaseInput() {
    m_whenStill = {};
    m_guard.release();
}

void Actions::startWorker() {
    if (!busy())
        return;
    if (!m_window.isEmpty()) {
        m_activity = windowLabel(m_window);
        if (!ComputerUse::inspection(m_tool) && m_window.value("window_id") == m_readWindow) {
            for (const QJsonValue node : m_lastRead.value("controls").toArray()) {
                const bool matches = m_args.contains("id") ? node["id"] == m_args.value("id")
                    : (m_tool == "computer_type" || m_tool == "computer_key") && node["focused"].toBool();
                if (!matches)
                    continue;
                const auto at = m_window.value("at").toArray();
                const auto box = node["bounds"].toObject();
                const double scale = m_lastRead.contains("width")
                    ? m_window.value("size").toArray().at(0).toDouble() / m_lastRead.value("width").toDouble() : 1;
                if (at.size() == 2 && !box.isEmpty())
                    emit highlighted({at[0].toDouble() + box["x"].toDouble() * scale, at[1].toDouble() + box["y"].toDouble() * scale,
                                      box["w"].toDouble() * scale, box["h"].toDouble() * scale});
                break;
            }
        }
    }
    m_job.start(m_tool, m_args, m_window);
    emit changed();
}

void Actions::stopDriving() {
    releaseInput();
    m_activity.clear();
    emit highlighted({});
    emit changed();
}

void Actions::computerAction() {
    const auto current = policy();
    const auto schema = tools().value(m_tool)["inputSchema"].toObject();
    const auto fields = schema["properties"].toObject();
    for (auto it = m_args.begin(); it != m_args.end(); ++it) {
        const auto type = fields[it.key()]["type"].toString();
        const auto value = it.value();
        if ((type == "string" && value.isString()) || (type == "boolean" && value.isBool())
            || (type == "integer" && value.isDouble() && value.toDouble() == value.toInt())
            || (type == "array" && value.isArray()))
            continue;
        return finish({{"error", "Unexpected Computer Use argument: " + it.key()}});
    }
    if (m_tool == "computer_read" && HiddenDesktop::active())
        m_args.insert("whole_page", true);
    for (const auto &field : schema["required"].toArray()) {
        if (!m_args.contains(field.toString()))
            return finish({{"error", "Missing Computer Use argument: " + field.toString()}});
    }
    if (m_tool == "computer_windows") {
        QJsonArray windows;
        for (const auto &window : Apps().targets(current))
            windows.append(ComputerUse::summary(window));
        return finish({{"windows", windows}});
    }
    const auto chosen = m_args.take("window_id");
    const auto id = chosen.toString();
    if (!fields.contains("window_id") || (!chosen.isUndefined() && id.isEmpty()))
        return finish({{"error", "Choose a window from computer_windows."}});
    if (m_tool == "computer_focus" && id.isEmpty()) {
        m_window = AppFocus::resolve(current, m_args);
        if (m_window.contains("error"))
            return finish({{"error", m_window.value("error")}});
        if (m_window.contains("window_id"))
            m_args = {};
    } else {
        if (m_tool == "computer_focus" && !m_args.isEmpty())
            return finish({{"error", "Choose a window ID or an app and address."}});
        m_window = ComputerUse::target(current, id);
    }
    if (m_window.isEmpty() || (!m_window.value("active").toBool() && m_tool != "computer_focus"))
        return finish({{"error", tr("Choose an active, allowed window.")}});
    const auto target = m_window.value("app").toString();
    const auto windowId = m_window.value("window_id").toString();
    const auto controlId = m_args.value("id").toString();
    if (ComputerUse::gesture(m_tool)) {
        if (m_screenshot.isEmpty() || !WindowDriver::sameWindow(m_window, m_capturedWindow)
            || m_capturedWindow.value("at") != m_window.value("at") || m_capturedWindow.value("size") != m_window.value("size"))
            return finish({{"error", "Take a fresh screenshot of this window before using pointer input."}});
        m_args.insert("_screenshot", m_screenshot);
    }
    if (!ComputerUse::inspection(m_tool) || m_tool == "computer_screenshot") {
        m_capturedWindow = {};
        m_screenshot.clear();
    }
    QString detail = m_window.value("title").toString().simplified().left(160);
    if (detail == target)
        detail.clear();
    if (!controlId.isEmpty()) {
        QJsonObject item;
        if (m_readWindow == windowId)
            for (const QJsonValue control : m_lastRead.value("controls").toArray())
                if (control["id"] == controlId)
                    item = control.toObject();
        if (item.isEmpty())
            return finish({{"error", "Read the window again and choose a visible control from that result."}});
        for (const auto *key : {"name", "role"}) {
            const auto expected = QStringLiteral("expected_") + key;
            if (m_args.contains(expected) && m_args.value(expected) != item[key])
                return finish({{"error", "The control does not match your selection."}});
            m_args.insert(expected, item[key]);
        }
        auto name = item["name"].toString().simplified().left(160);
        if (name.isEmpty())
            name = item["role"].toString();
        detail += (detail.isEmpty() ? "" : " › ") + name;
    }
    QString verb, question;
    if (m_tool == "computer_click") {
        verb = tr("Click");
        question = tr("Click in %1?").arg(target);
    } else if (m_tool == "computer_drag") {
        verb = tr("Drag");
        question = tr("Drag in %1?").arg(target);
        detail += QString("\n(%1, %2) → (%3, %4)").arg(m_args.value("from_x").toInt()).arg(m_args.value("from_y").toInt())
            .arg(m_args.value("to_x").toInt()).arg(m_args.value("to_y").toInt());
    } else if (m_tool == "computer_hover" || m_tool == "computer_click_point") {
        const bool hover = m_tool == "computer_hover";
        verb = hover ? tr("Hover") : tr("Click");
        question = (hover ? tr("Hover in %1?") : tr("Click in %1?")).arg(target);
        detail += QString("\n(%1, %2)").arg(m_args.value("x").toInt()).arg(m_args.value("y").toInt());
        if (m_args.value("count").toInt(1) > 1)
            detail += " × " + QString::number(m_args.value("count").toInt());
    } else if (m_tool == "computer_key") {
        verb = tr("Press Key");
        question = tr("Press a key in %1?").arg(target);
        auto keys = m_args.value("modifiers").toVariant().toStringList();
        keys.append(m_args.value("key").toString());
        detail += "\n" + keys.join("+");
    } else if (m_tool == "computer_type") {
        verb = m_args.value("replace").toBool() ? tr("Replace Text") : tr("Type Text");
        question = (m_args.value("replace").toBool() ? tr("Replace text in %1?") : tr("Type in %1?")).arg(target);
        detail += "\n\n" + m_args.value("text").toString();
    } else if (m_tool == "computer_scroll") {
        verb = tr("Scroll");
        question = tr("Scroll in %1?").arg(target);
        detail += "\n" + m_args.value("direction").toString() + " × " + QString::number(m_args.value("amount").toInt(3));
    } else if (m_tool == "computer_menu") {
        verb = tr("Choose Menu Item");
        question = tr("Choose a menu item in %1?").arg(target);
        detail += "\n" + m_args.value("path").toVariant().toStringList().join(" → ");
    } else if (m_tool == "computer_focus" && windowId.isEmpty()) {
        verb = tr("Open");
        question = m_window.contains("url") ? tr("Open this address in %1?").arg(target) : tr("Open %1?").arg(target);
        detail = m_window.value("url").toString();
    } else if (m_tool == "computer_focus") {
        verb = tr("Focus Window");
        question = tr("Switch to %1?").arg(target);
    } else if (m_tool == "computer_window_frame") {
        verb = tr("Move and Resize");
        question = tr("Move and resize %1?").arg(target);
        detail += QString("\n%1 × %2  →  (%3, %4)").arg(m_args.value("width").toInt()).arg(m_args.value("height").toInt())
            .arg(m_args.value("x").toInt()).arg(m_args.value("y").toInt());
    } else if (ComputerUse::capture(m_tool)) {
        verb = m_tool == "computer_ocr" ? tr("Read Text in Screenshot") : tr("Share Screenshot");
        question = (m_tool == "computer_ocr" ? tr("Read visible text in %1?") : tr("Share a screenshot of %1?")).arg(target);
    }
    const bool autonomous = ComputerUse::autonomous(current);
    const bool changeSettings = autonomous && !m_settingsApproved && ComputerUse::systemSettings(m_window)
        && !ComputerUse::inspection(m_tool) && m_tool != "computer_focus";
    if (changeSettings || ((m_authorize || !autonomous) && !verb.isEmpty())) {
        if (changeSettings)
            question = tr("Change system settings for this request?");
        return confirm(question, detail.trimmed(), changeSettings ? tr("Allow for This Request") : verb, [this, changeSettings] {
            m_settingsApproved |= changeSettings;
            execute();
        });
    }
    execute();
}

// What the assistant got with its request counts as its latest look at the window.
void Actions::adopt(const QJsonObject &window, const QJsonObject &read) {
    m_capturedWindow = window;
    m_screenshot = read["stamp"].toString();
    m_lastRead = read;
    m_readWindow = window["window_id"].toString();
}

void Actions::workerFinished(QJsonObject result) {
    if (!busy())
        return;
    if (m_tool != "computer_zoom" && result.contains("image") && !m_settings.privateMode()) {
        m_capturedWindow = ComputerUse::target(policy(), m_window.value("window_id").toString());
        m_screenshot = result.contains("stamp") ? result.take("stamp").toString() : WindowGesture::stamp(result);
    }
    if (m_tool == "computer_read" || result.contains("controls")) {
        m_lastRead = result;
        m_readWindow = m_window.value("window_id").toString();
    }
    if (m_tool == "computer_highlight" && result["ok"].toBool()) {
        const auto bounds = result["screen_bounds"].toObject();
        emit highlighted({bounds["x"].toDouble(), bounds["y"].toDouble(), bounds["w"].toDouble(), bounds["h"].toDouble()});
    }
    finish(result);
}
