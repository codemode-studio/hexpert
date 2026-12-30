#include "hexfollower.h"
#include "history.h"
#include "speech.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStandardPaths>

HexFollower::HexFollower() {
    m_hex.setStandardErrorFile(QProcess::nullDevice());
    m_timer.setInterval(3000);
    m_timeout.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &HexFollower::check);
    connect(&m_timeout, &QTimer::timeout, &m_hex, &QProcess::kill);
    connect(&m_hex, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_timeout.stop();
            if (m_timer.isActive())
                emit failed(tr("Could not check for recordings in Hex."));
        }
    });
    connect(&m_hex, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        m_timeout.stop();
        const auto records = QJsonDocument::fromJson(m_hex.readAllStandardOutput()).object().value("meetings");
        if (!m_timer.isActive())
            return;
        if (status != QProcess::NormalExit || code || !records.isArray()) {
            emit failed(tr("Could not check for recordings in Hex."));
            return;
        }
        const auto entry = records[0].toObject();
        if (entry.value("in_progress").toBool() && validId(entry.value("id").toString()))
            load(entry);
        else {
            m_id.clear();
            emit snapshot({}, {}, {}, 0);
        }
    });
}

HexFollower::~HexFollower() {
    enable(false);
}

void HexFollower::enable(bool enabled) {
    if (enabled == m_timer.isActive())
        return;
    if (enabled) {
        m_timer.start();
        check();
        return;
    }
    m_id.clear();
    m_timer.stop();
    m_timeout.stop();
    if (m_hex.state() != QProcess::NotRunning) {
        m_hex.kill();
        m_hex.waitForFinished(500);
    }
}

void HexFollower::check() {
    if (m_hex.state() != QProcess::NotRunning)
        return;
    const auto program = Speech::executable();
    if (program.isEmpty()) {
        if (m_timer.isActive())
            emit failed(tr("Could not check for recordings in Hex."));
        return;
    }
    m_hex.start(program, {"meetings", "list", "--json", "--limit", "1"});
    m_timeout.start(6000);
}

bool HexFollower::validId(const QString &id) {
    static const QRegularExpression allowed(R"(\A[0-9]{10,16}-[0-9]{1,15}\z)");
    return allowed.match(id).hasMatch();
}

void HexFollower::load(const QJsonObject &meeting) {
    const auto id = meeting["id"].toString();
    const auto root = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/hex/meetings/";
    QFile file(root + id + "/transcript.rolling.ndjson");
    const QFileInfo info(file);
    if (id != m_id) {
        m_id = id;
        m_modified = -1;
        m_size = -1;
        emit snapshot(meeting, {}, {}, 0);
    }
    if (info.isSymLink() || QFileInfo(root + id).isSymLink() || !info.isFile() || info.size() > 16 * 1024 * 1024
        || (m_modified == info.lastModified().toMSecsSinceEpoch() && m_size == info.size())
        || !file.open(QIODevice::ReadOnly))
        return;
    QMultiMap<qint64, QString> lines;
    QString latest;
    qint64 last = -1;
    while (!file.atEnd()) {
        const auto row = QJsonDocument::fromJson(file.readLine()).object();
        const auto source = row.value("source").toString();
        const auto text = row.value("text").toString().trimmed();
        const auto start = row.value("start_ms").toInteger();
        if (text.isEmpty() || (source != "microphone" && source != "system"))
            continue;
        lines.insert(start, History::speaker(source) + ": " + text);
        if (source == "system" && start > last) {
            latest = text;
            last = start;
        }
    }
    m_modified = info.lastModified().toMSecsSinceEpoch();
    m_size = info.size();
    emit snapshot(meeting, lines.values().join('\n'), latest, last / 1000);
}
