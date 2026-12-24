#include "modelstore.h"
#include "speech.h"
#include "storage.h"
#include "vocabulary.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>
#include <QTimer>

namespace {
QString engine() {
    return Storage::root() + "/engine";
}

bool safe(const QString &id) {
    static const QRegularExpression pattern(R"(\A[a-zA-Z0-9][a-zA-Z0-9_.-]{0,127}\z)");
    return pattern.match(id).hasMatch();
}

QJsonObject receipt(const QString &id) {
    if (!safe(id) || QFileInfo(engine()).isSymLink())
        return {};
    const auto path = engine() + '/' + id;
    QFile file(path + "/hexpert-model.json");
    if (QFileInfo(path).isSymLink() || QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly))
        return {};
    const auto model = QJsonDocument::fromJson(file.read(65536)).object();
    return model["id"] == id ? model : QJsonObject{};
}
}

ModelStore::~ModelStore() {
    cancel();
}

QString ModelStore::directory(const QString &id) {
    return receipt(id).isEmpty() ? QString{} : engine() + '/' + id;
}

QProcessEnvironment ModelStore::environment(const QString &path) {
    auto env = QProcessEnvironment::systemEnvironment();
    for (const auto key : {"HEX_APPLICATION_SUPPORT_DIR", "HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"})
        env.insert(key, path);
    return env;
}

QJsonArray ModelStore::merge(const QJsonArray &catalog) {
    auto models = catalog;
    m_downloads.clear();
    m_available.clear();
    QSet<QString> ids;
    for (const QJsonValue model : catalog)
        ids.insert(model["id"].toString());
    for (const auto &id : QDir(engine()).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        const auto model = receipt(id);
        if (!ids.contains(id) && !model.isEmpty())
            models.append(model);
    }
    QJsonArray installed;
    for (const QJsonValue item : models) {
        const auto id = item["id"].toString();
        if (!safe(id))
            continue;
        const bool managed = !directory(id).isEmpty();
        const bool shared = item["installed"].toBool() && item["verified"].toBool(true);
        if (shared || managed)
            installed.append(item);
        if (shared && !managed)
            continue;
        if (!managed && item["source"].toString("download") != "download" && !item["downloadBytes"].toInteger())
            continue;
        const auto bytes = item["downloadBytes"].toInteger();
        const auto size = bytes > 0 ? QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeSIFormat) : item["size"].toString();
        m_available.insert(id == defaultId ? 0 : m_available.size(),
            QVariantMap{{"id", id}, {"name", item["name"].toString(id)}, {"size", size}, {"managed", managed}});
        if (!managed)
            m_downloads.insert(id, item.toObject());
    }
    emit changed();
    return installed;
}

void ModelStore::fail(const QString &reason) {
    m_problem = reason;
    emit changed();
}

void ModelStore::install(const QString &id) {
    if (m_process || !m_downloads.contains(id))
        return;
    const auto program = Speech::executable();
    if (program.isEmpty()) {
        fail(tr("Model installation failed. Check your connection and disk space."));
        return;
    }
    if (!Storage::ensureDirectory(engine()) || QFileInfo(engine()).isSymLink() || QFileInfo::exists(engine() + '/' + id)) {
        fail(tr("Could not create the model folder."));
        return;
    }
    m_staging = std::make_unique<QTemporaryDir>(engine() + "/.install-XXXXXX");
    if (!m_staging->isValid()) {
        fail(tr("Could not create the model folder."));
        return;
    }
    m_problem.clear();
    m_job = m_downloads.value(id);
    m_process = new QProcess(this);
    m_process->setProcessEnvironment(environment(m_staging->path()));
    m_process->setStandardOutputFile(QProcess::nullDevice());
    m_process->setStandardErrorFile(QProcess::nullDevice());
    connect(m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        finish(!code && status == QProcess::NormalExit);
    });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish(false);
    });
    QTimer::singleShot(3600000, m_process, &QProcess::kill);
    m_process->start(program, {"model", "install", id});
    emit changed();
}

void ModelStore::finish(bool success) {
    const auto id = installing();
    const auto path = m_staging->path();
    success = success && !QDir(path + "/models").entryList(QDir::Files | QDir::NoSymLinks).isEmpty()
        && Storage::write(path + "/hexpert-model.json", QJsonDocument(m_job).toJson())
        && QDir().rename(path, engine() + '/' + id);
    if (success) {
        m_staging->setAutoRemove(false);
        Vocabulary::syncModelDirectory(engine() + '/' + id);
    }
    m_process->deleteLater();
    m_process = nullptr;
    m_staging.reset();
    m_job = {};
    if (!success) {
        fail(tr("Model installation failed. Check your connection and disk space."));
        return;
    }
    emit installed(id);
    emit changed();
}

void ModelStore::cancel() {
    if (!m_process)
        return;
    m_process->disconnect(this);
    m_process->kill();
    m_process->waitForFinished(2000);
    m_process->deleteLater();
    m_process = nullptr;
    m_staging.reset();
    m_job = {};
    emit changed();
}

void ModelStore::remove(const QString &id) {
    const auto path = directory(id);
    if (m_process || path.isEmpty())
        return;
    m_problem.clear();
    if (!QDir(path).removeRecursively()) {
        fail(tr("Could not remove the model."));
        return;
    }
    emit removed(id);
    emit changed();
}
