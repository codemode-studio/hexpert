#pragma once

#include "annotation.h"
#include "speechsegments.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPolygonF>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <QVariantList>
#include <functional>
#include <memory>

class Settings;
class Transcriber;

// Follows what the user says, points at and draws, then writes notes they can hand to an agent.
class Annotator : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool recording READ recording NOTIFY changed)
    Q_PROPERTY(bool writing READ writing NOTIFY changed)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(QString duration READ duration NOTIFY changed)
    Q_PROPERTY(QString heard READ heard NOTIFY changed)
    Q_PROPERTY(bool unseen READ unseen NOTIFY changed)
    Q_PROPERTY(QVariantList notes READ notes NOTIFY changed)
    Q_PROPERTY(bool saved READ saved NOTIFY changed)
    Q_PROPERTY(QRect outline READ outline NOTIFY outlineChanged)
    Q_PROPERTY(QPolygonF stroke READ stroke NOTIFY strokeChanged)

public:
    Annotator(Settings &settings, Transcriber &transcriber);
    ~Annotator() override;
    bool recording() const { return m_state == State::Recording; }
    bool writing() const { return m_state == State::Writing; }
    bool active() const { return recording() || writing(); }
    // Words are waiting to be written down.
    bool hearing() const { return m_transcribing; }
    // The notes are on screen.
    bool ready() const { return m_state == State::Ready; }
    // Whether any notes are kept on this computer.
    bool saved() const;
    QString duration() const;
    QString heard() const { return m_heard; }
    // The window in front can't be pictured, such as a terminal or one that asks for a password.
    bool unseen() const { return recording() && m_unseen; }
    QVariantList notes() const;
    QRect outline() const { return m_outline; }
    QPolygonF stroke() const;
    void start();
    void windowChanged();
    void click();
    void draw(bool down);
    // The line that hands the latest notes to another tool. It has nothing from the screen, since it may be typed anywhere.
    QString handOff() const;
    Q_INVOKABLE void stop();
    Q_INVOKABLE void close();
    Q_INVOKABLE void copy();
    Q_INVOKABLE void openPicture(int index) const;
    Q_INVOKABLE void openFolder() const;
    Q_INVOKABLE bool discard(bool all = false);
    // Whether these words end the recording.
    std::function<void(const QString &, std::function<void(bool)>)> ends;
    // Whether the pointer is over Hexpert itself.
    std::function<bool(const QPoint &)> overOverlay;
    static QString root();

signals:
    void changed();
    void outlineChanged();
    void strokeChanged();
    void drew(const QPolygonF &stroke);
    void ended();
    void moved(const QPoint &at);
    void failed(const QString &message);

private:
    enum class State { Idle, Recording, Writing, Ready };
    void follow();
    void look();
    void looked();
    void listen(bool final);
    void transcribeNext();
    void transcribed(const QString &text, const QString &problem);
    void setOutline(const QRect &outline);
    void finishStroke();
    void writeWhenDone();
    void write();
    void end(State state);

    Settings &m_settings;
    Transcriber &m_transcriber;
    State m_state = State::Idle;
    Annotation::Recording m_recording;
    QElapsedTimer m_clock;
    QTimer m_tick;
    QTimer m_seconds;
    QTimer m_overdue;
    std::unique_ptr<QTemporaryDir> m_pictures;
    QProcess *m_recorder = nullptr;
    QProcess *m_looker = nullptr;
    SpeechSegments m_speech;
    QList<Utterance> m_queue;
    Utterance m_current;
    bool m_transcribing = false;
    QString m_previous;
    qint64 m_previousEnd = 0;
    qint64 m_heardFrom = -1;
    QString m_heard;
    QString m_problem;
    Annotation::Point m_pointer;
    int m_window = 1;
    qint64 m_movedAt = 0;
    qint64 m_windowAt = 0;
    bool m_looking = false;
    bool m_lookAgain = false;
    Annotation::Point m_lookFor;
    qint64 m_lookedAt = 0;
    int m_lookedWindow = 0;
    bool m_unseen = false;
    QRect m_outline;
    QList<Annotation::Point> m_stroke;
    bool m_drawing = false;
    QString m_folder;
    QList<Annotation::Note> m_notes;
    QDateTime m_date;
};
