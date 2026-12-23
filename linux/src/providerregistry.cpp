#include "providerregistry.h"
#include "providers.h"
#include "storage.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSysInfo>
#include <optional>
#include <sys/resource.h>
#include <unistd.h>

namespace {
QString root() { return Storage::root() + "/agents"; }

bool validId(const QString &id) {
    static const QRegularExpression safe(R"(\Aacp-[a-z0-9][a-z0-9-]{0,63}\z)");
    return safe.match(id).hasMatch();
}

std::optional<RegistryProvider> decodeEntry(const QJsonValue &entry) {
    static const QSet<QString> skip{"claude-acp", "codex-acp", "gemini", "github-copilot-cli", "antigravity-acp",
                                    "grok-build", "opencode-v2"};
    static const QRegularExpression version(R"(\A[0-9][a-zA-Z0-9.+_-]{0,79}\z)");
    static const QRegularExpression npm(R"(\A(?:@[a-zA-Z0-9_-]+/)?[a-zA-Z0-9][a-zA-Z0-9._-]*@[0-9][a-zA-Z0-9.+_-]*\z)");
    static const QRegularExpression python(R"(\A([a-zA-Z0-9][a-zA-Z0-9._-]*)(?:==|@)([0-9][a-zA-Z0-9.+_-]*)\z)");
    static const QRegularExpression digest(R"(\A[a-f0-9]{64}\z)");
    static const QRegularExpression executable(R"(\A\./[a-zA-Z0-9_][a-zA-Z0-9_.+-]*(?:/[a-zA-Z0-9_][a-zA-Z0-9_.+-]*)*\z)");
    static const QHash<QString, QString> installed{{"cursor", "cursor-agent"}, {"cortex-code", "cortex"},
        {"devin", "devin"}, {"corust-agent", "corust-agent-acp"}, {"junie", "junie"}, {"stakpak", "stakpak"}, {"vtcode", "vtcode"}};
    RegistryProvider provider;
    const auto key = entry["id"].toString();
    provider.id = "acp-" + key;
    provider.name = entry["name"].toString().simplified();
    provider.version = entry["version"].toString();
    provider.description = entry["description"].toString().simplified().left(300);
    if (skip.contains(key) || !validId(provider.id) || !version.match(provider.version).hasMatch()
        || provider.name.isEmpty() || provider.name.size() > 100)
        return {};
    const auto dist = entry["distribution"];
    const auto node = dist["npx"]["package"].toString();
    const auto match = python.match(dist["uvx"]["package"].toString());
    QJsonValue target;
    if (npm.match(node).hasMatch() && node.endsWith("@" + provider.version)) {
        provider.command = "npx";
        provider.args = {"-y", node};
        target = dist["npx"];
    } else if (match.hasMatch() && match.captured(2) == provider.version) {
        provider.command = "uvx";
        provider.args = {match.captured(1) + "@" + provider.version};
        target = dist["uvx"];
    } else {
        const auto cpu = QSysInfo::currentCpuArchitecture();
        target = dist["binary"]["linux-" + (cpu == "arm64" ? "aarch64" : cpu)];
        const auto cmd = target["cmd"].toString();
        if (!executable.match(cmd).hasMatch())
            return {};
        if (!target["sha256"].isUndefined()) {
            const QUrl url(target["archive"].toString(), QUrl::StrictMode);
            provider.digest = target["sha256"].toString().toLatin1().toLower();
            if (!digest.match(QString::fromLatin1(provider.digest)).hasMatch() || !url.isValid() || url.scheme() != "https"
                || url.host().isEmpty() || !url.userInfo().isEmpty())
                return {};
            provider.archive = url;
            provider.member = cmd.mid(2);
            provider.command = root() + '/' + provider.id + "/agent";
        } else {
            provider.command = installed.value(key);
            if (provider.command.isEmpty() || !cmd.endsWith('/' + provider.command))
                return {};
        }
    }
    if (!target["args"].isUndefined() && !target["args"].isArray())
        return {};
    for (const QJsonValue arg : target["args"].toArray()) {
        if (!arg.isString() || arg.toString().contains(QChar::Null) || arg.toString().size() > 2048 || provider.args.size() >= 32)
            return {};
        provider.args.append(arg.toString());
    }
    return provider;
}

bool owned(const QString &id) {
    const auto path = root() + '/' + id;
    QFile receipt(path + "/hexpert-install");
    return validId(id) && !QFileInfo(root()).isSymLink() && !QFileInfo(path).isSymLink()
        && !QFileInfo(receipt).isSymLink() && receipt.open(QIODevice::ReadOnly) && receipt.read(128) == id.toUtf8();
}

bool removeFiles(const QString &id) {
    if (!owned(id))
        return true;
    QDir dir(root() + '/' + id);
    if (dir.exists("agent") && !dir.remove("agent"))
        return false;
    if (!dir.remove("hexpert-install"))
        return false;
    return QDir().rmdir(dir.path());
}
}

QList<RegistryProvider> RegistryProvider::decode(const QByteArray &bytes) {
    QList<RegistryProvider> entries;
    QSet<QString> seen;
    const auto catalog = QJsonDocument::fromJson(bytes).object();
    for (const QJsonValue item : catalog["agents"].toArray()) {
        const auto provider = decodeEntry(item);
        if (provider && !seen.contains(provider->id)) {
            seen.insert(provider->id);
            entries.append(*provider);
        }
    }
    std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });
    return entries;
}

QString RegistryProvider::source() const {
    if (!archive.isEmpty())
        return archive.host() == "github.com" ? archive.host() + archive.path().section('/', 0, 2) : archive.host();
    if (command == "npx")
        return "npm · " + args.at(1);
    if (command == "uvx")
        return "PyPI · " + args.first();
    return command;
}

ProviderRegistry::ProviderRegistry(Settings &settings) : m_settings(settings) {
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] { fail(tr("The download timed out.")); });
    connect(&m_download, &Download::failed, this, &ProviderRegistry::fail);
    connect(&m_download, &Download::finished, this, [this](const QByteArray &bytes) {
        if (m_stage) {
            unpack();
            return;
        }
        m_items = RegistryProvider::decode(bytes);
        if (m_items.isEmpty())
            fail(tr("The ACP Registry returned no compatible providers."));
        else
            cancel();
    });
    connect(&settings, &Settings::changed, this, &ProviderRegistry::changed);
}

ProviderRegistry::~ProviderRegistry() {
    cancel();
}

bool ProviderRegistry::contains(const QString &id) const {
    for (const QJsonValue spec : m_settings.data()["agents"].toArray())
        if (spec["id"] == id)
            return true;
    return false;
}

QVariantList ProviderRegistry::items() const {
    QVariantList items;
    const auto hidden = m_settings.data()["hiddenProviders"].toArray();
    if (!hidden.isEmpty()) {
        for (const auto &spec : Providers::list(m_settings, true)) {
            const auto id = spec["id"].toString();
            if (hidden.contains(id) && !contains(id))
                items.append(QVariantMap{{"id", id}, {"name", spec["name"].toString()}, {"version", ""},
                    {"detail", ""}, {"source", Providers::displayCommand(spec)}, {"binary", false}});
        }
    }
    for (const auto &provider : m_items)
        if (!contains(provider.id))
            items.append(QVariantMap{{"id", provider.id}, {"name", provider.name}, {"version", provider.version},
                {"detail", provider.description}, {"source", provider.source()}, {"binary", !provider.archive.isEmpty()}});
    return items;
}

void ProviderRegistry::load() {
    if (m_busy)
        return;
    m_items.clear();
    m_problem.clear();
    m_busy = true;
    emit changed();
    m_timeout.start(20000);
    m_download.get(QUrl("https://cdn.agentclientprotocol.com/registry/v1/latest/registry.json"), 2000000);
}

void ProviderRegistry::add(const QString &id) {
    if (contains(id))
        return;
    auto hidden = m_settings.data()["hiddenProviders"].toVariant().toStringList();
    if (m_selected.id.isEmpty() && hidden.removeOne(id) && Providers::builtInIds().contains(id)) {
        if (m_settings.save({{"hiddenProviders", QJsonArray::fromStringList(hidden)}})) {
            m_problem.clear();
            emit changed();
            emit added(id);
        } else
            fail(tr("Could not save this provider."));
        return;
    }
    if (m_busy)
        return;
    const auto it = std::find_if(m_items.cbegin(), m_items.cend(), [&](const auto &provider) { return provider.id == id; });
    if (it == m_items.cend())
        return;
    m_selected = *it;
    m_problem.clear();
    if (m_selected.archive.isEmpty()) {
        save();
        return;
    }
    if (QFileInfo(root()).isSymLink() || !Storage::ensureDirectory(root()) || QFileInfo::exists(root() + '/' + id)) {
        fail(tr("Could not open the provider folder."));
        return;
    }
    m_stage = std::make_unique<QTemporaryDir>(root() + "/.download-XXXXXX");
    if (!m_stage->isValid()) {
        fail(tr("Could not open the provider folder."));
        return;
    }
    m_busy = true;
    emit changed();
    m_timeout.start(300000);
    m_download.file(m_selected.archive, m_stage->filePath("archive"), m_selected.digest, 512LL * 1024 * 1024);
}

void ProviderRegistry::unpack() {
    static const QStringList archives{"zip", "gz", "bz2", "xz", "tgz", "zst"};
    if (!archives.contains(QFileInfo(m_selected.archive.path()).suffix())) {
        if (!QFile::rename(m_stage->filePath("archive"), m_stage->filePath("agent")))
            fail(tr("Could not install this provider."));
        else
            publish();
        return;
    }
    m_unpack = new QProcess(this);
    m_unpack->setWorkingDirectory(m_stage->path());
    m_unpack->setStandardOutputFile(m_stage->filePath("agent"));
    m_unpack->setStandardErrorFile(QProcess::nullDevice());
    m_unpack->setChildProcessModifier([] {
        const rlimit maximum{512ULL * 1024 * 1024, 512ULL * 1024 * 1024};
        if (setrlimit(RLIMIT_FSIZE, &maximum) != 0)
            _exit(126);
    });
    connect(m_unpack, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            fail(tr("Could not start bsdtar."));
    });
    connect(m_unpack, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        m_unpack->deleteLater();
        m_unpack = nullptr;
        if (code || status != QProcess::NormalExit || !QFile::remove(m_stage->filePath("archive")))
            fail(tr("Could not unpack this provider."));
        else
            publish();
    });
    m_unpack->start("bsdtar", {"-xOf", "archive", "--", m_selected.member});
}

void ProviderRegistry::publish() {
    QFile executable(m_stage->filePath("agent"));
    if (!executable.open(QIODevice::ReadOnly) || executable.read(4) != QByteArray("\x7f" "ELF", 4)
        || !executable.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)
        || !Storage::write(m_stage->filePath("hexpert-install"), m_selected.id.toUtf8())
        || !QDir().rename(m_stage->path(), root() + '/' + m_selected.id)) {
        fail(tr("Could not install this provider."));
        return;
    }
    m_stage->setAutoRemove(false);
    save();
}

void ProviderRegistry::save() {
    auto agents = m_settings.data()["agents"].toArray();
    agents.prepend(QJsonObject{{"id", m_selected.id}, {"name", m_selected.name}, {"command", m_selected.command},
        {"args", QJsonArray::fromStringList(m_selected.args)}, {"enabled", false}, {"registrySource", m_selected.source()},
        {"registryVersion", m_selected.version}});
    if (contains(m_selected.id) || (m_settings.data().contains("agents") && !m_settings.data()["agents"].isArray())
        || !m_settings.save({{"agents", agents}})) {
        if (m_stage)
            removeFiles(m_selected.id);
        fail(tr("Could not save this provider."));
        return;
    }
    const auto id = m_selected.id;
    cancel();
    emit added(id);
}

void ProviderRegistry::remove(const QString &id) {
    if (id.isEmpty() || m_busy)
        return;
    auto agents = m_settings.data()["agents"].toArray();
    QJsonObject patch;
    bool managed = false;
    for (int i = int(agents.size()) - 1; i >= 0; --i) {
        const auto spec = agents.at(i).toObject();
        if (spec["id"] != id)
            continue;
        if (spec["enabled"].toBool())
            return;
        managed |= spec["registrySource"].isString();
        agents.removeAt(i);
        patch.insert("agents", agents);
    }
    if (Providers::builtInIds().contains(id)) {
        auto hidden = m_settings.data()["hiddenProviders"].toArray();
        if (!hidden.contains(id))
            hidden.append(id);
        patch.insert("hiddenProviders", hidden);
    }
    if (patch.isEmpty())
        return;
    for (const auto key : {"assistant", "preferredAssistant"})
        if (m_settings.data()[key] == id)
            patch.insert(key, QJsonValue::Null);
    if (!m_settings.save(patch) || (managed && !removeFiles(id)))
        fail(tr("Could not remove this provider."));
    else {
        m_problem.clear();
        emit changed();
    }
}

void ProviderRegistry::cancel() {
    m_timeout.stop();
    m_download.cancel();
    if (m_unpack) {
        m_unpack->disconnect(this);
        m_unpack->kill();
        m_unpack->waitForFinished(1000);
        m_unpack->deleteLater();
        m_unpack = nullptr;
    }
    m_stage.reset();
    m_selected = {};
    m_busy = false;
    emit changed();
}

void ProviderRegistry::fail(const QString &message) {
    m_problem = message;
    cancel();
}
