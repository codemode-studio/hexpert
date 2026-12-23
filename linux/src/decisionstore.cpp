#include "decisionstore.h"
#include "storage.h"

namespace {
struct Asset {
    const char *url;
    const char *hash;
    qint64 size;
};

constexpr Asset gguf{
    "https://huggingface.co/LiquidAI/d1-2B-GGUF/resolve/4a181094d1b6addfaa3a0956f78e7ab2aa406a0c/d1-2B-Q4_K_M.gguf",
    "adca5789ad30ae6027e8e936749bb9f19673097492ab26fa1c5b69643ca50b4b", 1099629888};
#if defined(Q_PROCESSOR_ARM_64)
constexpr Asset server{
    "https://github.com/ggml-org/llama.cpp/releases/download/b13373/llama-b13373-bin-ubuntu-vulkan-arm64.tar.gz",
    "2976e44662c16626433720bdc5d14ad231839a436bf81a5365dc038fe53d1a4f", 24437062};
#else
constexpr Asset server{
    "https://github.com/ggml-org/llama.cpp/releases/download/b13373/llama-b13373-bin-ubuntu-vulkan-x64.tar.gz",
    "edc4b5f5b91d4255d3be6c3197fd0b039acf1271afbe77d1397473d8833719c0", 29047655};
#endif

QString directory() {
    return Storage::root() + "/decision/d1-2B";
}

bool owned() {
    if (QFileInfo(directory()).isSymLink() || QFileInfo(Storage::root() + "/decision").isSymLink())
        return false;
    QFile marker(directory() + "/hexpert-install");
    return !QFileInfo(marker).isSymLink() && marker.open(QIODevice::ReadOnly) && marker.read(128) == gguf.hash;
}
}

DecisionStore::DecisionStore() {
    connect(&m_download, &Download::failed, this, &DecisionStore::fail);
    connect(&m_download, &Download::finished, this, [this] {
        if (m_model)
            publish();
        else
            unpack();
    });
    connect(&m_download, &Download::progress, this, [this](qint64 bytes) {
        const double fraction = double((m_model ? server.size : 0) + bytes) / (server.size + gguf.size);
        if (fraction - m_progress > 0.003 || fraction >= 1) {
            m_progress = fraction;
            emit progressChanged();
        }
    });
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] { fail(tr("The download timed out.")); });
}

DecisionStore::~DecisionStore() {
    clear();
}

QString DecisionStore::modelPath() { return directory() + "/d1-2B-Q4_K_M.gguf"; }
QString DecisionStore::serverPath() { return directory() + "/llama-b13373/llama-server"; }

bool DecisionStore::supported() {
#if defined(Q_PROCESSOR_ARM_64) || defined(Q_PROCESSOR_X86_64)
    return true;
#else
    return false;
#endif
}

bool DecisionStore::installed() {
    return owned() && QFileInfo(modelPath()).size() == gguf.size && QFileInfo(serverPath()).isExecutable();
}

void DecisionStore::install() {
    if (installing() || !supported() || installed())
        return;
    const auto root = Storage::root() + "/decision";
    if (!Storage::ensureDirectory(root) || QFileInfo(root).isSymLink() || QFileInfo::exists(directory())) {
        fail(tr("Could not create the model folder."));
        return;
    }
    if (QStandardPaths::findExecutable("bsdtar").isEmpty()) {
        fail(tr("Install bsdtar to unpack llama.cpp."));
        return;
    }
    m_stage = std::make_unique<QTemporaryDir>(root + "/.download-XXXXXX");
    if (!m_stage->isValid()) {
        fail(tr("Could not create the model folder."));
        return;
    }
    m_problem.clear();
    m_progress = 0;
    emit changed();
    emit progressChanged();
    download(false);
}

void DecisionStore::download(bool model) {
    m_model = model;
    const auto &asset = model ? gguf : server;
    const auto path = m_stage->filePath(model ? "d1-2B-Q4_K_M.gguf" : "server.tar.gz");
    m_download.file(QUrl(asset.url), path, asset.hash, asset.size, true);
}

void DecisionStore::unpack() {
    m_unpack = new QProcess(this);
    m_unpack->setWorkingDirectory(m_stage->path());
    m_unpack->setStandardErrorFile(QProcess::nullDevice());
    connect(m_unpack, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            fail(tr("Could not unpack llama.cpp."));
    });
    connect(m_unpack, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (code || status != QProcess::NormalExit || !QFileInfo(m_stage->filePath("llama-b13373/llama-server")).isExecutable()) {
            fail(tr("Could not unpack llama.cpp."));
            return;
        }
        m_timeout.stop();
        m_unpack->deleteLater();
        m_unpack = nullptr;
        QFile::remove(m_stage->filePath("server.tar.gz"));
        download(true);
    });
    m_timeout.start(120000);
    m_unpack->start("bsdtar", {"--no-same-owner", "-xf", "server.tar.gz", "llama-b13373/llama-server", "llama-b13373/*.so*"});
}

void DecisionStore::publish() {
    if (!Storage::write(m_stage->filePath("hexpert-install"), gguf.hash)
        || !QDir().rename(m_stage->path(), directory())) {
        fail(tr("Could not create the model folder."));
        return;
    }
    m_stage->setAutoRemove(false);
    clear();
    emit changed();
    emit reconfigure();
}

void DecisionStore::clear() {
    m_timeout.stop();
    m_download.cancel();
    if (m_unpack) {
        m_unpack->disconnect(this);
        m_unpack->kill();
        m_unpack->waitForFinished(1500);
        m_unpack->deleteLater();
        m_unpack = nullptr;
    }
    m_stage.reset();
}

void DecisionStore::cancel() {
    clear();
    emit changed();
}

void DecisionStore::fail(const QString &message) {
    m_problem = message;
    cancel();
}

void DecisionStore::remove() {
    if (installing() || !owned())
        return;
    m_problem.clear();
    if (!QDir(directory()).removeRecursively())
        m_problem = tr("Could not remove the model.");
    emit reconfigure();
    emit changed();
}
