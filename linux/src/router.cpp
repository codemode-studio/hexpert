#include "router.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <csignal>
#include <utility>
#include <unistd.h>

namespace {
QByteArray message(int id, const QString &method, const QJsonObject &params) {
    const QJsonObject request{{"id", id}, {"method", method}, {"params", params}};
    return QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
}
}

Router::Router(Settings &settings) : m_settings(settings) {
    m_pickTimeout.setSingleShot(true);
    connect(&m_pickTimeout, &QTimer::timeout, this, [this] { completePick({}); });
    m_workflowTimeout.setSingleShot(true);
    connect(&m_workflowTimeout, &QTimer::timeout, this, [this] { completeWorkflow({}); });
    connect(&settings, &Settings::changed, this, &Router::update);
    connect(&m_store, &DecisionStore::reconfigure, this, &Router::configure);
    configure();
}

Router::~Router() {
    cancel();
    cancelPick();
    cancelWorkflow();
    stop(m_model);
    stop(m_rules);
}

void Router::update() {
    const auto &config = m_settings.data();
    const auto server = config["llamaServerPath"].toString();
    const auto model = config["decisionModelPath"].toString();
    const auto custom = !server.isEmpty() || !model.isEmpty();
    const bool managed = m_store.installed();
    const bool enabled = config["localRouting"].toBool(true);
    const auto nextServer = enabled ? (!server.isEmpty() ? server : managed ? m_store.serverPath() : QString{}) : QString{};
    const auto nextFile = enabled ? (!model.isEmpty() ? model : managed ? m_store.modelPath() : QString{}) : QString{};
    if (!m_status.isEmpty() && m_custom == custom && nextFile == m_file && nextServer == m_server)
        return;
    if (m_model && m_pending == m_model)
        complete({});
    if (m_model && m_picker == m_model)
        completePick({});
    stop(m_model);
    m_server = nextServer;
    m_file = nextFile;
    m_custom = custom;
    if (!enabled || (!custom && !managed))
        m_status = "rules";
    else if (!QFileInfo(m_server).isAbsolute() || !QFileInfo(m_server).isExecutable()
             || !QFileInfo(m_file).isAbsolute() || !QFileInfo(m_file).isFile())
        m_status = "unavailable";
    else {
        m_status = "loading";
        m_model = start(true);
        QJsonObject options{{"llamaServerPath", m_server}, {"modelPath", m_file}};
        auto models = QFileInfo(m_file).absoluteDir();
        if (!m_custom)
            models.cdUp();
        const QFileInfo extractor(models.filePath("extractor.gguf"));
        if (extractor.isFile() && extractor.isReadable())
            options.insert("extractorModelPath", extractor.absoluteFilePath());
        m_model->write(message(0, "configure", options));
    }
    emit changed();
}

void Router::configure() {
    m_status.clear();
    update();
}

QProcess *Router::start(bool model) {
    auto *process = new QProcess(this);
    process->setStandardErrorFile(QProcess::nullDevice());
    if (model)
        process->setChildProcessModifier([] { if (setsid() == -1) _exit(126); });
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] { read(process); });
    connect(process, &QProcess::finished, this, [this, process] { exited(process); });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            exited(process);
    }, Qt::QueuedConnection);
    process->start(QCoreApplication::applicationDirPath() + "/hexpert-decide", QStringList{});
    return process;
}

void Router::stop(QProcess *&process) {
    if (!process)
        return;
    process->disconnect(this);
    process->closeWriteChannel();
    if (process->state() != QProcess::NotRunning && !process->waitForFinished(350)) {
        const auto pid = process->processId();
        if (pid > 1 && getpgid(pid) == pid)
            ::kill(-pid, SIGKILL);
        else
            process->kill();
        process->waitForFinished(500);
    }
    process->deleteLater();
    process = nullptr;
}

void Router::exited(QProcess *process) {
    if (process == m_picker)
        completePick({});
    if (process == m_model) {
        m_model = nullptr;
        m_status = "unavailable";
        emit changed();
        if (m_pending == process) {
            if (!m_rules)
                m_rules = start(false);
            request(m_rules);
        }
    } else if (process == m_rules) {
        m_rules = nullptr;
        completeWorkflow({});
        if (m_pending == process)
            complete({});
    }
    process->deleteLater();
}

void Router::read(QProcess *process) {
    QPointer<QProcess> alive(process);
    while (alive && process->canReadLine()) {
        const auto result = QJsonDocument::fromJson(process->readLine()).object();
        const auto id = result["id"].toInt(-1);
        if (process == m_model && id == 0) {
            m_status = result["result"]["modelReady"].toBool() ? "ready" : "unavailable";
            emit changed();
        } else if (process == m_rules && m_workflow && id == m_workflowId)
            completeWorkflow(result["result"].toObject());
        else if (m_prepared && id == m_prepareId)
            std::exchange(m_prepared, {})(result["result"].toObject());
        else if (m_picker == process && id == m_pickId)
            completePick(result["result"].toObject());
        else if (m_pending == process && id == m_id)
            complete(result["result"].toObject());
    }
}

void Router::speculate(const QJsonObject &params) {
    if (m_model && m_status == "ready" && !m_pending && !m_picker)
        m_model->write(message(++m_sequence, "speculate", params));
}

void Router::prepare(const QJsonObject &params, std::function<void(QJsonObject)> handle) {
    m_prepared = std::move(handle);
    m_prepareId = ++m_sequence;
    decider()->write(message(m_prepareId, "prepare", params));
}

void Router::cancelPrepare() {
    m_prepared = {};
}

void Router::decide(const QJsonObject &params, std::function<void(QJsonObject)> handle) {
    ask("decide", params, std::move(handle));
}

void Router::ask(const QString &method, const QJsonObject &params, std::function<void(QJsonObject)> handle) {
    m_handler = std::move(handle);
    m_method = method;
    m_params = params;
    request(decider());
}

QProcess *Router::decider() {
    if (m_model && m_status == "ready")
        return m_model;
    if (!m_rules)
        m_rules = start(false);
    return m_rules;
}

void Router::request(QProcess *process) {
    m_pending = process;
    m_id = ++m_sequence;
    process->write(message(m_id, m_method, m_params));
}

void Router::askRules(const QString &method, const QJsonObject &params, std::function<void(QJsonObject)> handle) {
    m_handler = std::move(handle);
    m_method = method;
    m_params = params;
    if (!m_rules)
        m_rules = start(false);
    request(m_rules);
}

void Router::dictate(const QString &text, const QString &previous, const QString &style, const QString &language,
                     std::function<void(QJsonObject)> handle) {
    askRules("dictation", {{"text", text}, {"previous", previous}, {"style", style}, {"language", language}}, std::move(handle));
}

void Router::style(const QString &text, const QString &style, const QString &language, std::function<void(QJsonObject)> handle) {
    askRules("style", {{"text", text}, {"style", style}, {"language", language}}, std::move(handle));
}

void Router::addressed(const QString &text, bool continues, bool answering, std::function<void(QJsonObject)> handle) {
    ask("on_call", {{"text", text}, {"continues", continues}, {"answering", answering}}, std::move(handle));
}

void Router::returned(const QString &text, bool onCall, std::function<void(QJsonObject)> handle) {
    ask("returned", {{"text", text}, {"onCall", onCall}}, std::move(handle));
}

void Router::endsAnnotation(const QString &text, std::function<void(bool)> handle) {
    askRules("decide", {{"text", text}, {"annotating", true}}, [handle = std::move(handle)](const QJsonObject &result) {
        handle(result["action"] == "stop_annotation");
    });
}

void Router::pickControl(const QString &query, const QJsonArray &controls, std::function<void(QJsonObject)> handle) {
    cancelPick();
    m_pick = std::move(handle);
    m_picker = decider();
    m_pickId = ++m_sequence;
    m_pickTimeout.start(6000);
    m_picker->write(message(m_pickId, "pick_control", {{"query", query}, {"controls", controls}}));
}

void Router::cancelPick() {
    m_pickTimeout.stop();
    m_picker = nullptr;
    m_pick = {};
}

void Router::completePick(const QJsonObject &result) {
    auto handler = std::move(m_pick);
    cancelPick();
    if (handler)
        handler(result);
}

void Router::workflow(const QJsonObject &params, std::function<void(QJsonObject)> handle) {
    if (!handle) {
        if (m_rules && m_rules->state() != QProcess::NotRunning)
            m_rules->write(message(++m_sequence, QStringLiteral("workflow"), params));
        return;
    }
    cancelWorkflow();
    m_workflow = std::move(handle);
    if (!m_rules)
        m_rules = start(false);
    m_workflowId = ++m_sequence;
    m_workflowTimeout.start(5000);
    m_rules->write(message(m_workflowId, QStringLiteral("workflow"), params));
}

void Router::cancelWorkflow() {
    m_workflowTimeout.stop();
    m_workflowId = 0;
    m_workflow = {};
}

void Router::completeWorkflow(const QJsonObject &result) {
    auto handler = std::move(m_workflow);
    cancelWorkflow();
    if (handler)
        handler(result);
}

void Router::cancel() {
    m_pending = nullptr;
    m_params = {};
    m_handler = {};
}

void Router::complete(const QJsonObject &result) {
    auto handler = std::move(m_handler);
    cancel();
    if (handler)
        handler(result);
}
