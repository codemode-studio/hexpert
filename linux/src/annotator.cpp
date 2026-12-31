#include "annotator.h"
#include "settings.h"
#include "speech.h"
#include "storage.h"
#include "transcriber.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
constexpr qint64 limitMs = 30 * 60 * 1000;
// How long the pointer rests before what's under it is outlined.
constexpr qint64 dwellMs = 380;
constexpr qint64 settleMs = 200;
// How old a look may be before a resting pointer asks for another.
constexpr qint64 freshMs = 1200;
constexpr qint64 staleMs = 4000;

// Starting hyprctl for this would be too slow to follow a drawing.
std::optional<QPoint> cursor() {
    static const auto path = qEnvironmentVariable("XDG_RUNTIME_DIR") + "/hypr/" + qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE") + "/.socket.sock";
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const auto name = path.toLocal8Bit();
    if (qsizetype(name.size()) >= qsizetype(sizeof address.sun_path))
        return std::nullopt;
    std::copy(name.begin(), name.end(), address.sun_path);
    const int file = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (file < 0)
        return std::nullopt;
    const timeval patience{0, 100000};
    ::setsockopt(file, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    ::setsockopt(file, SOL_SOCKET, SO_SNDTIMEO, &patience, sizeof patience);
    char reply[64];
    ssize_t size = -1;
    if (::connect(file, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0 && ::send(file, "cursorpos", 9, MSG_NOSIGNAL) == 9)
        size = ::recv(file, reply, sizeof reply, 0);
    ::close(file);
    const auto parts = QByteArray(reply, std::max<ssize_t>(0, size)).split(',');
    bool x = false, y = false;
    const QPoint at(parts.value(0).trimmed().toInt(&x), parts.value(1).trimmed().toInt(&y));
    return x && y ? std::optional(at) : std::nullopt;
}

QRect rect(const QJsonValue &value) {
    return {value[0].toInt(), value[1].toInt(), value[2].toInt(), value[3].toInt()};
}
}

Annotator::Annotator(Settings &settings, Transcriber &transcriber) : m_settings(settings), m_transcriber(transcriber) {
    m_tick.setTimerType(Qt::PreciseTimer);
    m_tick.setInterval(16);
    connect(&m_tick, &QTimer::timeout, this, &Annotator::follow);
    m_seconds.setInterval(1000);
    connect(&m_seconds, &QTimer::timeout, this, &Annotator::changed);
    m_overdue.setSingleShot(true);
    connect(&m_overdue, &QTimer::timeout, this, &Annotator::write);
    connect(&m_transcriber, &Transcriber::finished, this, &Annotator::transcribed);
}

Annotator::~Annotator() {
    blockSignals(true);
    end(State::Idle);
}

QString Annotator::root() { return Storage::root() + "/annotations"; }

bool Annotator::saved() const { return !QDir(root()).isEmpty(); }

QString Annotator::duration() const {
    const auto seconds = m_clock.isValid() ? m_clock.elapsed() / 1000 : 0;
    return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QChar('0'));
}

QVariantList Annotator::notes() const {
    QVariantList rows;
    for (const auto &note : m_notes) {
        const auto names = note.names();
        rows.append(QVariantMap{{"said", note.said}, {"picture", note.picture.isEmpty() ? QUrl{} : QUrl::fromLocalFile(m_folder + '/' + note.picture)},
            {"subject", names.isEmpty() ? QString{} : !note.strokes.isEmpty() ? tr("Drew on %1").arg(names) : note.clicked ? tr("Clicked %1").arg(names) : names}});
    }
    return rows;
}

QPolygonF Annotator::stroke() const {
    QPolygonF shape;
    for (const auto &point : m_stroke)
        shape.append(point.at);
    return shape;
}

void Annotator::start() {
    if (active())
        return;
    end(State::Recording);
    m_recording = {};
    m_speech = {};
    m_queue.clear();
    m_previous.clear();
    m_previousEnd = 0;
    m_heardFrom = -1;
    m_heard.clear();
    m_problem.clear();
    m_pointer = {};
    m_window = 1;
    m_movedAt = m_windowAt = m_lookedAt = 0;
    m_lookedWindow = 0;
    m_unseen = false;
    m_folder.clear();
    m_notes.clear();
    m_date = QDateTime::currentDateTime();
    m_pictures = std::make_unique<QTemporaryDir>(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/hexpert-annotation-XXXXXX");
    m_clock.start();

    m_looker = new QProcess(this);
    m_looker->setStandardErrorFile(QProcess::nullDevice());
    connect(m_looker, &QProcess::readyReadStandardOutput, this, &Annotator::looked);
    connect(m_looker, &QProcess::finished, this, [this] {
        m_looking = false;
        writeWhenDone();
    });
    m_looker->start(QCoreApplication::applicationFilePath(), {"--annotation-look"});

    m_recorder = new QProcess(this);
    m_recorder->setStandardErrorFile(QProcess::nullDevice());
    connect(m_recorder, &QProcess::readyReadStandardOutput, this, [this] { listen(false); });
    connect(m_recorder, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !recording())
            return;
        m_problem = tr("Install pw-record to use the microphone.");
        stop();
    }, Qt::QueuedConnection);
    connect(m_recorder, &QProcess::finished, this, [this] {
        listen(true);
        if (recording()) {
            m_problem = tr("Could not record audio. Check the microphone.");
            stop();
        } else
            writeWhenDone();
    });
    Speech::record(*m_recorder, m_settings.microphone(), 0);
    m_tick.start();
    m_seconds.start();
    emit changed();
}

void Annotator::windowChanged() {
    if (!recording())
        return;
    ++m_window;
    m_windowAt = m_clock.elapsed();
    setOutline({});
}

void Annotator::click() {
    if (recording() && m_pointer.window)
        m_recording.clicks.append({m_clock.elapsed(), m_pointer.at, m_window});
}

void Annotator::draw(bool down) {
    if (!recording() || down == m_drawing)
        return;
    if (!down)
        return finishStroke();
    m_drawing = true;
    setOutline({});
    m_stroke = {{m_clock.elapsed(), m_pointer.at, m_window}};
    emit strokeChanged();
}

void Annotator::finishStroke() {
    if (!std::exchange(m_drawing, false))
        return;
    const auto shape = stroke();
    const auto points = std::exchange(m_stroke, {});
    emit strokeChanged();
    const auto size = Annotation::bounds(points).size();
    if (std::max(size.width(), size.height()) <= 8)
        return;
    m_recording.strokes.append(points);
    emit drew(shape);
    look();
}

void Annotator::follow() {
    const auto ms = m_clock.elapsed();
    if (ms > limitMs)
        return stop();
    const auto at = cursor();
    if (!at)
        return;
    const bool ours = !m_drawing && overOverlay && overOverlay(*at);
    const Annotation::Point point{ms, *at, ours ? 0 : m_window};
    const bool moved = m_recording.pointer.isEmpty() || (point.at - m_pointer.at).manhattanLength() > 3;
    if (moved)
        m_movedAt = ms;
    if (moved || point.window != m_pointer.window || point.at != m_pointer.at)
        m_recording.pointer.append(point);
    m_pointer = point;
    if (moved)
        emit this->moved(*at);
    if (m_drawing) {
        if ((point.at - m_stroke.last().at).manhattanLength() > 3) {
            m_stroke.append(point);
            emit strokeChanged();
        }
        return;
    }
    const auto still = ms - m_movedAt;
    const bool unseen = m_lookedWindow != m_window && ms - m_windowAt > settleMs / 2;
    const bool rested = still > settleMs && ms - m_lookedAt > (m_movedAt > m_lookedAt ? freshMs : staleMs);
    if (!ours && (rested || (unseen && ms - m_lookedAt > freshMs / 2)))
        look();
    const auto target = Annotation::targetAt(m_recording.looks, point);
    const auto frame = target ? target->frame : QRect{};
    if (still >= dwellMs && !ours)
        setOutline(frame);
    else if (frame != m_outline)
        setOutline({});
}

void Annotator::setOutline(const QRect &outline) {
    if (m_outline == outline)
        return;
    m_outline = outline;
    emit outlineChanged();
}

void Annotator::look() {
    if (m_looking) {
        m_lookAgain = true;
        return;
    }
    if (!m_looker || m_looker->state() == QProcess::NotRunning)
        return;
    m_looking = true;
    m_lookFor = {m_clock.elapsed(), {}, m_window};
    const auto path = m_pictures->filePath(QString::number(m_recording.looks.size()) + ".jpg");
    m_looker->write(QJsonDocument(QJsonObject{{"picture", path}}).toJson(QJsonDocument::Compact) + '\n');
}

void Annotator::looked() {
    if (!m_looker->canReadLine())
        return;
    const auto reply = QJsonDocument::fromJson(m_looker->readLine()).object();
    m_looking = false;
    m_lookedAt = m_clock.elapsed();
    m_lookedWindow = m_lookFor.window;
    if (const bool unseen = reply.isEmpty(); m_lookFor.window == m_window && unseen != m_unseen) {
        m_unseen = unseen;
        emit changed();
    }
    if (!reply.isEmpty() && m_lookFor.window == m_window) {
        Annotation::Look look{m_lookFor.ms, m_lookFor.window, reply["app"].toString(), reply["title"].toString(), rect(reply["frame"]),
                              m_pictures->filePath(QString::number(m_recording.looks.size()) + ".jpg"), {}};
        for (const QJsonValue element : reply["elements"].toArray())
            look.elements.append({element["role"].toString(), element["label"].toString(), rect(element["frame"])});
        m_recording.looks.append(look);
    }
    if (std::exchange(m_lookAgain, false))
        look();
    else
        writeWhenDone();
}

void Annotator::listen(bool final) {
    const auto audio = m_recorder->readAllStandardOutput();
    if (m_heardFrom < 0 && !audio.isEmpty())
        m_heardFrom = std::max<qint64>(0, m_clock.elapsed() - audio.size() / (Speech::rate / 500));
    m_queue += m_speech.feed("microphone", audio, final);
    transcribeNext();
}

void Annotator::transcribeNext() {
    if (m_transcribing || m_queue.isEmpty())
        return;
    m_transcribing = true;
    m_current = m_queue.takeFirst();
    m_transcriber.recognize(m_current.audio, m_settings.modelInUse(), m_settings.languageInUse());
}

void Annotator::transcribed(const QString &raw, const QString &problem) {
    if (!std::exchange(m_transcribing, false))
        return;
    if (!problem.isEmpty())
        m_problem = problem;
    const auto text = m_current.deduplicate(raw, m_previous, m_previousEnd);
    if (!text.isEmpty()) {
        m_previous = raw;
        m_previousEnd = m_current.speechEnd;
        const auto time = [this](qint64 sample) { return m_heardFrom + sample * 1000 / Speech::rate; };
        m_recording.lines += Annotation::sentences({time(m_current.speechStart), time(m_current.speechEnd), text});
        if (recording() && ends) {
            const auto last = m_recording.lines.last();
            ends(last.text, [this, last](bool stops) {
                if (!stops)
                    return;
                m_recording.lines.removeIf([&](const Annotation::Line &line) { return line.startMs == last.startMs && line.text == last.text; });
                stop();
            });
        }
        m_heard = m_recording.lines.last().text;
        emit changed();
    }
    transcribeNext();
    writeWhenDone();
}

void Annotator::stop() {
    if (!recording())
        return;
    finishStroke();
    setOutline({});
    m_state = State::Writing;
    m_recording.durationMs = m_clock.elapsed();
    m_tick.stop();
    m_seconds.stop();
    if (m_recorder->state() != QProcess::NotRunning) {
        m_recorder->terminate();
        QTimer::singleShot(2000, m_recorder, &QProcess::kill);
    }
    m_overdue.start(60000);
    emit changed();
    QTimer::singleShot(0, this, &Annotator::writeWhenDone);
}

void Annotator::writeWhenDone() {
    if (writing() && m_recorder->state() == QProcess::NotRunning && !m_looking && !m_transcribing && m_queue.isEmpty())
        write();
}

void Annotator::write() {
    if (!writing())
        return;
    auto notes = Annotation::notes(m_recording);
    const auto folder = root() + '/' + m_date.toString("yyyy-MM-dd'T'HHmmss");
    if (notes.isEmpty()) {
        end(State::Idle);
        emit failed(m_problem.isEmpty() ? tr("Nothing to note. Talk, click or draw while recording.") : m_problem);
        return emit ended();
    }
    bool written = Storage::ensureDirectory(root()) && Storage::ensureDirectory(folder) && Storage::ensureDirectory(folder + "/pictures");
    for (qsizetype i = 0; written && i < notes.size(); ++i) {
        auto &note = notes[i];
        const auto *look = Annotation::lookAt(m_recording.looks, {note.frameMs, note.pointer.at, note.pointer.window});
        const auto name = QStringLiteral("pictures/%1.jpg").arg(i + 1);
        if (look && Annotation::picture(note, *look, m_recording.pointer).save(folder + '/' + name, "JPG", 90))
            note.picture = name;
    }
    written = written && Storage::write(folder + "/notes.md", Annotation::markdown(notes, m_date).toUtf8());
    if (!written)
        QDir(folder).removeRecursively();
    m_folder = written ? folder : QString{};
    m_notes = written ? notes : QList<Annotation::Note>{};
    end(written ? State::Ready : State::Idle);
    if (!written)
        emit failed(tr("Could not save the annotation."));
    else if (!m_problem.isEmpty())
        emit failed(m_problem);
    emit ended();
}

void Annotator::end(State state) {
    m_tick.stop();
    m_seconds.stop();
    m_overdue.stop();
    for (auto **process : {&m_recorder, &m_looker})
        if (auto *old = std::exchange(*process, nullptr)) {
            old->disconnect(this);
            if (old->state() != QProcess::NotRunning) {
                old->kill();
                old->waitForFinished(500);
            }
            old->deleteLater();
        }
    m_looking = m_lookAgain = m_transcribing = m_drawing = false;
    m_queue.clear();
    m_stroke.clear();
    m_pictures.reset();
    m_state = state;
    emit changed();
}

QString Annotator::handOff() const {
    return m_folder.isEmpty() ? QString{} : QStringLiteral("Do what I asked in my annotation. Read %1/notes.md and the pictures next to it.").arg(m_folder);
}

void Annotator::close() {
    if (ready())
        end(State::Idle);
}

void Annotator::copy() {
    if (!ready())
        return;
    QGuiApplication::clipboard()->setText(Annotation::markdown(m_notes, m_date, m_folder));
    close();
}

void Annotator::openPicture(int index) const {
    if (const auto name = m_notes.value(index).picture; !name.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_folder + '/' + name));
}

void Annotator::openFolder() const { QDesktopServices::openUrl(QUrl::fromLocalFile(root())); }

bool Annotator::discard(bool all) {
    if (active() || (!all && m_folder.isEmpty()))
        return false;
    if (!QFile::moveToTrash(all ? root() : m_folder)) {
        emit failed(tr("Could not move the notes to the Trash."));
        return false;
    }
    m_folder.clear();
    m_notes.clear();
    end(State::Idle);
    return true;
}
