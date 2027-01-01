#include "backend.h"
#include "apps.h"
#include "computeruse.h"
#include "media.h"
#include "speech.h"
#include "spokenanswer.h"
#include "vocabulary.h"
#include "windowdriver.h"
#include "workspaces.h"

#include <QCoreApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtConcurrent/QtConcurrentRun>
#include <utility>

namespace {
constexpr int kMaxDraftAppChars = 48;
// How long a click waits after the words stop. Hands-free listening can hear the rest later, but this ends the recording.
constexpr double finishedSeconds = 1.5;
constexpr double unfinishedSeconds = 3.5;
constexpr double longestPauseSeconds = 2;

QString cleanDisplayName(const QString &raw) {
    QString cleaned;
    cleaned.reserve(raw.size());
    for (const QChar ch : raw) {
        const ushort code = ch.unicode();
        const bool bidiOverride = (code >= 0x202A && code <= 0x202E) || (code >= 0x2066 && code <= 0x2069);
        if (ch.isNull() || ch.category() == QChar::Other_Control || bidiOverride)
            cleaned.append(QLatin1Char(' '));
        else
            cleaned.append(ch);
    }
    cleaned = cleaned.simplified();
    if (cleaned.size() <= kMaxDraftAppChars)
        return cleaned;
    int end = kMaxDraftAppChars - 1;
    if (end > 0 && cleaned.at(end - 1).isHighSurrogate())
        --end;
    return cleaned.left(end).trimmed() + QChar(0x2026);
}

QString verifiedDraftApp(const Apps &apps, const QString &id, const QJsonObject &window) {
    if (id.isEmpty() || window.isEmpty())
        return {};
    if (Desktop::protectedWindow(window) || !WindowDriver::isSafeWindowMetadata(window))
        return {};
    Apps::ControllableApp info;
    if (!apps.controllableApp(id, info))
        return {};
    if (info.name.isEmpty() || info.name == id)
        return {};
    const auto name = cleanDisplayName(info.name);
    if (name.isEmpty() || name == id || name.endsWith(QStringLiteral(".desktop"), Qt::CaseInsensitive))
        return {};
    if (WindowDriver::isProtectedName(name) || WindowDriver::isTerminalName(name))
        return {};
    return name;
}

QString activeDraftApp(const Apps &apps, const std::atomic<bool> &cancelled) {
    if (cancelled.load() || qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))
        return {};
    const QJsonObject policy{{QStringLiteral("enabled"), true}, {QStringLiteral("autonomy"), QStringLiteral("autonomous")}};
    const auto targets = apps.targets(policy);
    if (cancelled.load())
        return {};
    QJsonObject active;
    for (const auto &candidate : targets) {
        if (!candidate[QStringLiteral("active")].toBool())
            continue;
        if (!active.isEmpty())
            return {};
        active = candidate;
    }
    if (!active.isEmpty())
        return verifiedDraftApp(apps, active[QStringLiteral("desktopId")].toString(), active);
    if (!targets.isEmpty() || !Desktop::windows().isEmpty() || cancelled.load())
        return {};
    const auto live = WindowDriver::activeWindow();
    if (cancelled.load() || live.isEmpty() || Desktop::protectedWindow(live) || !WindowDriver::isSafeWindowMetadata(live))
        return {};
    const auto proc = WindowDriver::verifyProcess(live[QStringLiteral("pid")].toInteger());
    if (cancelled.load() || !proc.valid)
        return {};
    QStringList candidates;
    for (const QJsonValue &entry : apps.controllable()) {
        const auto id = entry[QStringLiteral("id")].toString();
        Apps::ControllableApp info;
        if (apps.controllableApp(id, info) && info.executable == proc.executable)
            candidates.append(id);
    }
    if (candidates.isEmpty() || candidates.size() > 4)
        return {};
    QString matchedId;
    QJsonObject matchedWindow;
    for (const auto &id : candidates) {
        if (cancelled.load())
            return {};
        const auto verified = apps.activeWindow(id);
        if (verified.isEmpty())
            continue;
        if (verified[QStringLiteral("address")] != live[QStringLiteral("address")]
            || verified[QStringLiteral("pid")] != live[QStringLiteral("pid")]
            || verified[QStringLiteral("class")] != live[QStringLiteral("class")])
            return {};
        if (!matchedId.isEmpty())
            return {};
        matchedId = id;
        matchedWindow = verified;
    }
    return verifiedDraftApp(apps, matchedId, matchedWindow);
}
}

Backend::Backend() : m_placement(m_settings, QGuiApplication::platformName() == "offscreen") {
    m_draftPool.setMaxThreadCount(1);
    m_draftPool.setExpiryTimeout(-1);
    const auto updateStopKey = [this] {
        m_desktop.setInterruptible(listening() || transcribing() || routing() || m_state == Choosing
            || m_annotator.active() || m_assistant.busy() || m_assistant.showsReplies() || m_background.busy() || m_meeting.assistant()->busy() || m_control.pending() || m_actions.pending());
    };
    connect(this, &Backend::changed, this, updateStopKey);
    connect(&m_assistant, &Assistant::changed, this, updateStopKey);
    connect(m_meeting.assistant(), &Assistant::changed, this, updateStopKey);
    connect(&m_control, &Control::changed, this, updateStopKey);
    connect(&m_actions, &Actions::changed, this, updateStopKey);
    connect(&m_background, &Background::changed, this, updateStopKey);
    connect(&m_background, &Background::prompted, this, [this] {
        m_chimes.play(Chimes::Sound::Question);
        emit overlayRequested(false);
    });
    connect(&m_background, &Background::finished, this, [this](const QString &task, const QString &answer, const QString &error,
            const QString &provider, double seconds) {
        m_finished = Finished{task, answer, error, provider, seconds};
        deliverNews();
    });
    connect(&m_assistant, &Assistant::requested, this, [this] { m_lastRequestAt.restart(); });
    connect(&m_actions, &Actions::changed, this, [this, awaiting = false]() mutable {
        const bool now = m_actions.needsAnswer();
        if (awaiting && !now && m_assistant.busy())
            m_lastRequestAt.restart();
        awaiting = now;
    });
    connect(&m_actions, &Actions::prompted, this, [this] {
        m_prompted.start();
        if (!m_sleeping && !m_quitting && m_actions.needsAnswer()
            && m_lastRequestAt.isValid() && m_lastRequestAt.hasExpired(Chimes::questionDelayMs))
            m_chimes.play(Chimes::Sound::Question);
        emit overlayRequested(false);
    });
    connect(&m_actions, &Actions::takeover, this, [this] { stopRequests(false); });
    connect(m_actions.monitors(), &Monitors::news, this, [this](const Monitoring::Monitor &monitor, const Monitoring::News &news) {
        m_wake = Wake{monitor, news};
        deliverNews();
    }, Qt::QueuedConnection);
    connect(m_actions.monitors(), &Monitors::outdated, this, [this](const QStringList &titles) {
        m_outdated = titles;
        deliverNews();
    }, Qt::QueuedConnection);
    connect(this, &Backend::changed, this, &Backend::deliverNews, Qt::QueuedConnection);
    connect(&m_assistant, &Assistant::changed, this, &Backend::deliverNews, Qt::QueuedConnection);
    connect(&m_meeting, &Meeting::changed, this, &Backend::deliverNews, Qt::QueuedConnection);
    connect(&m_control, &Control::changed, this, &Backend::deliverNews, Qt::QueuedConnection);
    connect(&m_assistant, &Assistant::requested, this, [this] {
        if (m_wake && m_wake->asked)
            finishWake(Monitoring::Outcome::Told);
    });
    connect(&m_assistant, &Assistant::finished, this, [this] {
        if (m_wake && m_wake->asked && !m_assistant.busy())
            finishWake(m_actions.needsAnswer() ? Monitoring::Outcome::Told : m_assistant.wakeOutcome());
    }, Qt::QueuedConnection);
    connect(&m_desktop, &Desktop::activeWindowChanged, &m_screen, &ScreenContext::clear);
    connect(&m_desktop, &Desktop::activeWindowChanged, this, [this] {
        if (m_dictation && continuous())
            clearDraftTarget(true);
    });
    connect(&m_habits, &Habits::erased, &m_assistant, &Assistant::reset);
    connect(&m_actions, &Actions::learned, &m_assistant, &Assistant::learned);
    m_actions.switchWorkspace = [this](const QJsonObject &target) { return Workspaces::change(target, m_placement.screenName()); };
    m_actions.goIdle = [this] {
        if (!continuous())
            return false;
        if (!onStandby()) {
            ignoreSpeech();
            emit changed();
        }
        return true;
    };
    m_actions.lastDictation = [this] { return m_settings.privateMode() ? QString{} : m_lastDictation; };
    m_actions.annotate = [this] { return startAnnotation(); };
    m_actions.arrangeReplies = [this](const QJsonObject &arguments) { return m_assistant.arrangeReplies(arguments); };
    m_annotator.ends = [this](const QString &text, std::function<void(bool)> done) { m_router.endsAnnotation(text, std::move(done)); };
    m_annotator.overOverlay = [this](const QPoint &at) { return m_placement.covers(at); };
    connect(&m_annotator, &Annotator::changed, this, updateStopKey);
    connect(&m_annotator, &Annotator::changed, this, [this] { m_desktop.setAnnotating(m_annotator.recording()); });
    connect(&m_annotator, &Annotator::failed, this, [this](const QString &message) {
        if (!m_quitting)
            say(message);
    });
    connect(&m_annotator, &Annotator::ended, this, [this] {
        if (m_quitting)
            return QCoreApplication::quit();
        updateStandby();
        if (std::exchange(m_listensAfterAnnotation, false) && m_state == Idle && !continuous() && keepsListening()
            && !m_settings.privateMode() && !m_meeting.active() && m_settings.data()["localRouting"].toBool(true))
            beginCapture(false);
    }, Qt::QueuedConnection);
    connect(&m_desktop, &Desktop::activeWindowChanged, &m_annotator, &Annotator::windowChanged);
    connect(&m_assistant, &Assistant::cancelLocal, &m_localTask, &LocalTask::cancel);
    connect(&m_assistant, &Assistant::cancelLocal, this, [this] { m_routingLog.outcome("stopped", {}); });
    connect(&m_assistant, &Assistant::retryLocal, this, [this](const QString &question) {
        if (m_state == Idle && !m_transcriber.busy())
            decide(question, true);
    });
    connect(&m_localTask, &LocalTask::finished, this, [this](const QString &answer, const QString &error, const QString &handoff) {
        m_routingLog.outcome(error.isEmpty() ? "done" : "failed", error.isEmpty() ? answer : error);
        const bool goesOn = !handoff.isEmpty() && (error.isEmpty() || !m_settings.privateMode());
        m_assistant.finishLocal(answer, goesOn ? QString{} : error);
        if (goesOn)
            ask(handoff, error.isEmpty() ? QJsonObject{} : QJsonObject{{"stoppedAt", error}});
    });
    connect(&m_assistant, &Assistant::finished, this, &Backend::resumeQueue, Qt::QueuedConnection);
    m_settle.setSingleShot(true);
    connect(&m_settle, &QTimer::timeout, this, [this] {
        if (continuous() && !m_listener.speaking() && !m_transcriber.busy() && !m_unfinished.isEmpty() && m_state == Idle)
            settlePhrase();
    });
    connect(&m_transcriber, &Transcriber::finished, this, &Backend::transcribed);
    connect(&m_microphone, &Microphone::paused, this, &Backend::preview);
    connect(&m_microphone, &Microphone::quiet, this, &Backend::sendWhenDone);
    connect(&m_transcriber, &Transcriber::previewReady, this, [this](const QString &text) {
        if (continuous())
            return prepareDecision(text);
        if (text.isEmpty() || m_state != Listening || m_dictation || m_meeting.active())
            return;
        if (!m_settings.privateMode() && !m_actions.pending() && m_appChoice == AppChoice::None
            && m_router.status() == "ready" && m_settings.data()["localRouting"].toBool(true))
            m_router.speculate({{"text", text}, {"apps", Apps().choices()}, {"computerUseAllowed", m_actions.canDrive()}});
        if (m_held)
            return;
        m_router.addressed(text, true, true, [this](const QJsonObject &result) {
            m_sendAfter = result["open"].toBool() ? unfinishedSeconds : finishedSeconds;
            sendWhenDone();
        });
    });
    connect(&m_microphone, &Microphone::captured, this, &Backend::transcribe);
    connect(&m_microphone, &Microphone::failed, this, &Backend::report);
    connect(&m_listener, &Listener::ready, this, &Backend::nextPhrase);
    connect(&m_listener, &Listener::paused, this, &Backend::preparePhrase);
    connect(&m_listener, &Listener::pauseEnded, this, &Backend::stopPreparing);
    connect(&m_assistant, &Assistant::changed, &m_listener, [this] { m_listener.stayAwake(m_assistant.busy()); });
    connect(&m_listener, &Listener::speechChanged, this, [this] {
        if (m_listener.heardSpeech())
            m_call.refresh();
    });
    connect(&m_call, &CallWatch::changed, this, &Backend::changed);
    connect(&m_call, &CallWatch::refreshed, this, &Backend::followSound);
    connect(&m_call, &CallWatch::refreshed, this, [this] {
        m_headsetMusic.follow(m_call.objects(), m_settings.microphone(), continuous() || m_microphone.active(),
                              m_settings.data()["lowerOtherSound"].toBool(true), m_call.active() || m_meeting.recording());
    });
    connect(&m_listener, &Listener::speechChanged, this, &Backend::followSound);
    m_soundCheck.setInterval(1500);
    connect(&m_soundCheck, &QTimer::timeout, this, [this] {
        if (continuous() || m_microphone.active() || m_otherSound.lowered() || m_headsetMusic.holding())
            m_call.refresh();
        else
            m_soundCheck.stop();
    });
    // A beat longer than the speech, so music doesn't jump up between two sentences.
    m_quietAgain.setSingleShot(true);
    connect(&m_quietAgain, &QTimer::timeout, this, [this] {
        if (m_otherSound.raise())
            m_quietAgain.start(150);
    });
    connect(&m_listener, &Listener::speechChanged, this, &Backend::changed);
    connect(&m_listener, &Listener::speechChanged, this, [this] {
        if (m_listener.speaking())
            m_spoke.start();
        if (m_listener.speaking() && !m_dictation && !m_actions.pending())
            m_screen.prepare();
    });
    connect(&m_listener, &Listener::failed, this, &Backend::report);
    connect(&m_target, &TextTarget::edited, this, &Backend::editedPhrase);
    m_dictationIdle.setInterval(30000);
    connect(&m_dictationIdle, &QTimer::timeout, this, [this] {
        if (m_dictation && continuous() && !m_listener.speaking() && !m_transcriber.busy() && m_state == Idle)
            finishDraft();
    });
    connect(&m_meeting, &Meeting::changed, this, [this] {
        if ((m_meeting.active() && continuous()) || (editingMeeting() && !m_meeting.sharing()))
            cancel();
        if (m_meeting.recording())
            stopAnnotation();
        updateStandby();
    });
    connect(&m_control, &Control::showRequest, this, [this] {
        if (m_state != Idle || continuous())
            m_control.respond(false);
    });
    connect(&m_calendar, &Calendar::reminderReady, this, [this] { emit overlayRequested(false); });
    connect(&m_calendar, &Calendar::recordingFailed, this, &Backend::meetingRequested);
    connect(&m_meeting, &Meeting::changed, this, [this, shown = QString{}]() mutable {
        if (shown == m_meeting.problem())
            return;
        shown = m_meeting.problem();
        if (shown.isEmpty() || m_quitting)
            return;
        emit overlayRequested(false);
        if (m_state == Idle) {
            update(Idle, shown);
            m_timer.start(12000);
        }
    });
    connect(&m_meeting, &Meeting::ended, this, [this] {
        if (m_quitting)
            QCoreApplication::quit();
    });
    connect(&m_desktop, &Desktop::activated, this, [this](const QString &action, bool release) {
        if (action == "escape" && m_annotator.recording()) {
            stopAnnotation();
        } else if (action == "escape") {
            stopRequests();
            m_assistant.stopAndClear();
            m_meeting.assistant()->stopAndClear();
        } else if (action == "annotationKey") {
            toggleAnnotation();
        } else if (action == "annotationClick") {
            m_annotator.click();
        } else if (action == "annotationDraw") {
            m_annotator.draw(!release);
        } else if (action == "overlayKey") {
            cancel();
            emit overlayRequested(true);
        } else if (action == "recordKey") {
            toggleMeeting();
        } else if (action == "suggestKey") {
            if (!m_meeting.ask("suggest"))
                emit meetingRequested();
        } else if (action == "talkKey" || action == "dictationKey") {
            const bool dictation = action == "dictationKey";
            if (release) {
                if (m_held && m_state == Listening && dictating() == dictation)
                    toggle();
                return;
            }
            if (listening() && (dictating() != dictation || m_settings.data().value("talkMode") == "hold"))
                return;
            if (editing() || transcribing() || (routing() && !continuous()) || m_state == Inserting)
                return;
            emit overlayRequested(false);
            if (m_settings.data().value("talkMode") == "hold")
                beginCapture(dictation, true);
            else if (dictation)
                dictate();
            else
                toggle();
        }
    });
    connect(&m_target, &TextTarget::finished, this, [this](bool inserted) {
        if (m_state != Inserting)
            return;
        if (inserted)
            cancel();
        else
            copyDictation(tr("Copied to clipboard"));
    });
    connect(&m_settings, &Settings::changed, this, &Backend::keepsListeningChanged);
    connect(&m_router, &Router::changed, this, &Backend::keepsListeningChanged);
    connect(&m_settings, &Settings::changed, this, [this, words = m_settings.data()["vocabulary"].toArray()]() mutable {
        if (const auto next = m_settings.data()["vocabulary"].toArray(); next != words) {
            words = next;
            syncVocabulary();
        }
    });
    connect(&m_settings, &Settings::changed, this, [this, wasPrivate = m_settings.privateMode(),
            wasLocal = m_settings.data()["localRouting"].toBool(true)]() mutable {
        const auto &prefs = m_settings.data();
        if (!prefs["annotations"].toBool() || m_settings.privateMode())
            stopAnnotation();
        const bool local = prefs["localRouting"].toBool(true);
        const bool policyChanged = wasLocal != local;
        wasLocal = local;
        if (wasPrivate != m_settings.privateMode()) {
            wasPrivate = m_settings.privateMode();
            m_lastDictation.clear();
            cancel();
        } else if ((policyChanged && (continuous() || routing() || m_state == Choosing
                                  || (!m_dictation && (listening() || transcribing()))))
                   || (continuous() && !keepsListening()))
            cancel();
        if (!listening() && !transcribing() && !m_annotator.active() && m_speechModel != m_settings.modelInUse())
            m_transcriber.stop();
        updateStandby();
    });
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        if (m_waitForFocus)
            report(tr("Could not switch to that app. Dictation didn’t start."));
        else if (m_state == Result || m_state == Choosing)
            cancel();
        else if (m_state == Idle)
            update(Idle);
        else
            report(tr("Request timed out."));
    });
    updateStandby();
    m_actions.monitors()->resume();
}

bool Backend::quiet() const {
    return m_state == Idle && !m_annotator.active() && !dictating() && !m_listener.speaking() && !m_transcriber.busy() && m_unfinished.isEmpty()
        && !m_assistant.busy() && !m_actions.pending() && !m_control.pending() && !m_meeting.active() && !m_sleeping && !m_quitting;
}

void Backend::deliverNews() {
    if (!quiet())
        return;
    if (const auto done = std::exchange(m_finished, {})) {
        m_assistant.present(done->task, done->answer, done->error, done->provider, done->seconds);
        m_chimes.play(Chimes::Sound::Question);
        emit answerArrived();
        return;
    }
    if (!m_outdated.isEmpty()) {
        tell(tr("Outdated monitors"), tr("Hexpert was closed for more than a day, so it stopped monitoring: %1.")
            .arg(std::exchange(m_outdated, {}).join("; ")));
        return;
    }
    if (!m_wake || m_wake->asked)
        return;
    if (m_wake->news.kind != Monitoring::News::Kind::GaveUp && !m_actions.monitors()->has(m_wake->monitor.id))
        return m_wake.reset();
    const auto monitor = m_wake->monitor;
    const auto news = m_wake->news;
    const bool happened = news.kind == Monitoring::News::Kind::Happened;
    m_wake->asked = true;
    if (m_assistant.available()) {
        if (!monitor.task.isEmpty() && (happened || news.kind == Monitoring::News::Kind::Due)) {
            if (m_assistant.wake(monitor.title, Monitors::planned(monitor, news), monitor.task))
                return;
        } else if ((happened || news.kind == Monitoring::News::Kind::Finished) && !m_settings.privateMode() && m_assistant.wake(monitor.title, Monitors::report(monitor, news), {}))
            return;
    }
    m_wake.reset();
    tell(monitor.title, Monitoring::Engine::message(monitor, news));
    m_actions.monitors()->settle(monitor, news, Monitoring::Outcome::Told);
}

void Backend::tell(const QString &title, const QString &message) {
    m_assistant.tell(title, message);
    m_chimes.play(Chimes::Sound::Question);
    emit answerArrived();
}

void Backend::finishWake(Monitoring::Outcome outcome) {
    using Monitoring::Outcome;
    const auto [monitor, news, asked] = *std::exchange(m_wake, {});
    if (outcome == Outcome::Failed)
        tell(monitor.title, Monitoring::Engine::message(monitor, news));
    else if ((outcome == Outcome::Done || outcome == Outcome::Told) && !m_assistant.busy() && !m_assistant.stopped()) {
        m_chimes.play(Chimes::Sound::Question);
        emit answerArrived();
    }
    m_actions.monitors()->settle(monitor, news, outcome);
}

Backend::~Backend() {
    m_assistant.stop();
    m_meeting.assistant()->stop();
    m_actions.disconnect(this);
    clearDraftTarget();
    m_draftPool.waitForDone();
}

void Backend::stopRequests(bool background) {
    if (background)
        m_background.stop();
    m_control.respond(false);
    cancel();
    m_assistant.stop();
    m_meeting.assistant()->stop();
}

void Backend::prepareForSleep(bool sleeping) {
    m_sleeping = sleeping;
    if (!sleeping) {
        updateStandby();
        m_actions.monitors()->resume();
        return;
    }
    m_wake.reset();
    m_actions.monitors()->pause();
    stopRequests();
    m_chimes.stop();
    m_history.stopPlayback();
    m_meeting.stop();
    stopAnnotation();
}

void Backend::toggleAnnotation() {
    if (m_annotator.recording())
        stopAnnotation();
    else if (const auto problem = startAnnotation(); !problem.isEmpty())
        say(problem);
}

QString Backend::startAnnotation() {
    if (m_annotator.active())
        return {};
    if (!m_settings.data()["annotations"].toBool())
        return tr("Turn on Annotations in Settings › Labs first.");
    if (m_settings.privateMode())
        return tr("Turn off Private Mode to start an annotation.");
    if (m_meeting.recording())
        return tr("Stop recording the meeting to start an annotation.");
    if (const auto problem = Speech::problem(); !problem.isEmpty())
        return problem;
    if (m_sleeping || m_quitting)
        return tr("This action is unavailable.");
    m_listensAfterAnnotation = continuous() && !onStandby() && !m_dictation;
    cancel();
    m_microphone.standby(m_settings.microphone(), false);
    m_annotator.start();
    m_chimes.play(Chimes::Sound::Listening);
    emit overlayRequested(false);
    return {};
}

void Backend::stopAnnotation() {
    if (!m_annotator.recording())
        return;
    if (!m_sleeping && !m_quitting)
        m_chimes.play(Chimes::Sound::Stopped);
    m_annotator.stop();
}

// What to type into another tool, or tell the assistant, to hand over the annotation a request is about.
QString Backend::annotationNote(const QString &text) const {
    const bool about = m_annotator.ready() || text.contains("annotat", Qt::CaseInsensitive) || text.contains("anota", Qt::CaseInsensitive);
    return about && m_settings.data()["annotations"].toBool() && !m_settings.privateMode() ? m_annotator.handOff() : QString{};
}

void Backend::say(const QString &message) {
    emit overlayRequested(false);
    update(Idle, message);
    m_timer.start(4500);
}

void Backend::toggleMeeting() {
    if (m_annotator.active())
        return say(tr("Stop the annotation to record a meeting."));
    if (m_meeting.recording())
        m_meeting.stop();
    else if (!m_meeting.active() && !m_meeting.start({}))
        emit meetingRequested();
}

void Backend::requestQuit() {
    m_quitting = true;
    m_wake.reset();
    m_actions.monitors()->pause();
    cancel();
    m_chimes.stop();
    stopAnnotation();
    if (m_meeting.active() && !m_meeting.following()) {
        m_meeting.stop();
    } else if (!m_annotator.active())
        QCoreApplication::quit();
}

void Backend::updateStandby() {
    if (m_state == Listening)
        return;
    const auto &prefs = m_settings.data();
    const bool enabled = !prefs["turnOffMicWhenIdle"].toBool(true) && prefs["setupComplete"].toBool()
        && !m_settings.privateMode() && !m_settings.saveFailed() && !m_sleeping && !m_quitting
        && !continuous() && !m_meeting.active() && !m_annotator.active() && !Speech::executable().isEmpty();
    m_microphone.standby(m_settings.microphone(), enabled);
}

void Backend::update(State state, const QString &message) {
    m_timer.stop();
    disconnect(m_waitForFocus);
    if (state != Listening && state != Transcribing)
        m_heldSpeech.clear();
    if (state != Choosing && state != Editing && state != Listening && state != Transcribing) {
        m_appChoice = AppChoice::None;
    }
    if (state != Choosing && m_appChoice == AppChoice::None) {
        m_choices.clear();
        m_select = {};
    }
    m_router.cancel();
    m_checkingReturn = false;
    if (state != Listening && !continuous())
        endListeningCue();
    if (state != Listening && m_microphone.active())
        m_microphone.cancel();
    if ((m_state == Listening && state != Transcribing) || (transcribing() && m_transcriber.busy()))
        m_transcriber.stop();
    if ((state == Idle && !(continuous() && m_dictation)) || state == Editing || state == Result)
        m_target.cancel();
    if (!(continuous() && m_dictation) || state == Editing || state == Result || state == Choosing)
        clearDraftTarget();
    m_state = state;
    m_message = message;
    updateStandby();
    if (!continuous() && (state == Idle || state == Result || state == Editing || state == Choosing))
        m_routingLog.clear();
    if (m_settings.privateMode() && state != Inserting)
        m_lastDictation.clear();
    emit changed();
    if (state == Idle && continuous())
        QTimer::singleShot(0, this, &Backend::nextPhrase);
    if (state == Idle && m_assistant.queuedCount())
        QTimer::singleShot(0, this, &Backend::resumeQueue);
}

void Backend::report(const QString &message) {
    m_assistant.discardQueue();
    stopListening();
    update(Result, message);
    m_timer.start(4500);
}

void Backend::cancel() {
    stopListening();
    update(Idle);
}

void Backend::beginListeningCue() {
    m_listeningCue = true;
    m_chimes.play(Chimes::Sound::Listening);
}

void Backend::endListeningCue() {
    if (!std::exchange(m_listeningCue, false))
        return;
    if (!m_sleeping && !m_quitting)
        m_chimes.play(Chimes::Sound::Stopped);
}

void Backend::stopListening() {
    stopPreparing();
    m_screen.clear();
    m_settle.stop();
    m_unfinished.clear();
    m_standbyAudio.clear();
    m_checkingReturn = false;
    m_keepingSpeech = false;
    m_thenDelegate = false;
    m_dictationIdle.stop();
    m_afterDictation.clear();
    clearDraftTarget();
    if (!continuous())
        return;
    endListeningCue();
    m_listener.cancel();
    if (m_transcriber.busy())
        m_transcriber.stop();
    m_draft.clear();
}

void Backend::copyText(const QString &text) {
    if (!text.isEmpty())
        QGuiApplication::clipboard()->setText(text);
}

void Backend::copyDictation(const QString &message) {
    copyText(m_lastDictation);
    update(Result, message);
    m_timer.start(4500);
}

void Backend::edit(bool personal) {
    if (m_annotator.active() || m_control.pending() || (m_actions.pending() && !m_actions.needsAnswer()))
        return;
    stopListening();
    m_editingMeeting = !personal && m_meeting.active() && m_meeting.sharing();
    if (!m_editingMeeting && !m_actions.pending())
        m_screen.prepare();
    update(Editing);
}

void Backend::submit(const QString &text) {
    if (m_state == Editing && !text.trimmed().isEmpty()) {
        if (answerAppChoice(text))
            return;
        if (!m_editingMeeting && (m_actions.needsAnswer() || m_background.needsAnswer())) {
            update(Idle);
            if (m_actions.needsAnswer())
                m_actions.answer(text);
            else
                m_background.answer(text);
            return;
        }
        if (m_editingMeeting) {
            if (m_meeting.ask("question", text))
                update(Idle);
            return;
        }
        m_routingLog.begin("typed");
        decide(text.trimmed());
    }
}

void Backend::choose(const QString &question, const QStringList &choices, std::function<void(int)> select, AppChoice app) {
    if (app == AppChoice::None)
        stopListening();
    m_choices = choices;
    m_appChoice = app;
    m_select = std::move(select);
    update(Choosing, question);
    m_timer.start(30000);
    if (continuous())
        QTimer::singleShot(0, this, &Backend::nextPhrase);
}

bool Backend::answersPrompt(const QString &text) {
    if (!m_actions.pending() || m_actions.needsAnswer() || m_actions.verb().isEmpty())
        return false;
    const auto approved = SpokenAnswer::approval(text);
    // Words that started before the prompt appeared were about something else.
    if (!approved || !m_prompted.isValid() || !m_spoke.isValid() || m_prompted.msecsTo(m_spoke) <= 0)
        return false;
    update(Idle);
    if (!*approved)
        m_actions.decline();
    else if (!m_actions.deferred() && !m_settings.privateMode())
        m_actions.approve();
    return true;
}

bool Backend::answerAppChoice(const QString &text) {
    if (m_appChoice == AppChoice::None || m_actions.pending() || m_control.pending())
        return false;
    auto normalize = [](const QString &s) {
        static const QRegularExpression punctuation(R"([^\p{L}\p{N}]+)");
        static const QRegularExpression marks(R"(\p{M}+)");
        return s.normalized(QString::NormalizationForm_D).remove(marks).toCaseFolded()
            .replace(punctuation, " ").simplified();
    };
    const auto reply = normalize(text);
    static const QStringList decline{"no", "nope", "nah", "cancel", "skip", "never mind", "nevermind", "forget it",
                                      "no thanks", "nao", "cancela", "cancelar", "pula", "pular", "deixa", "deixa pra la",
                                      "esquece", "nej", "annuller", "لا", "الغاء"};
    if (decline.contains(reply)) {
        update(Idle);
        return true;
    }
    static const QRegularExpression negative(
        R"((?:^| )(?:no|not|nope|nah|don|dont|never|cancel|skip|nao|cancela|cancelar|nunca|nej|ikke|لا)(?: |$))");
    static const QRegularExpression prefix(R"(^(?:yes|yeah|yep|yup|sure|ok|okay|sim|the|ja|نعم) )");
    const bool negated = reply.contains(negative);
    const auto requested = QString(reply).remove(prefix);
    const bool open = m_appChoice == AppChoice::Open;
    int match = -1;
    for (int i = 0; i < m_choices.size(); ++i) {
        const auto name = normalize(m_choices.at(i).section(" · ", 0, 0));
        if (name.isEmpty())
            continue;
        if (negated) {
            if ((" " + reply + " ").contains(" " + name + " ")) {
                update(Idle);
                return true;
            }
            continue;
        }
        const bool withIntent = open ? requested == "open " + name || requested == "abre " + name
            : requested == "close " + name || requested == "quit " + name || requested == "stop " + name
                || requested == "fecha " + name;
        if (reply == name || requested == name || withIntent) {
            if (match != -1)
                return false;
            match = i;
        }
    }
    if (match < 0 && m_choices.size() == 1) {
        static const QStringList yes{"yes", "yep", "yeah", "yup", "ok", "okay", "sure", "correct", "exactly", "right",
                                     "yes please", "yeah please", "do it", "go ahead", "that one", "sim", "isso",
                                     "pode", "esse", "essa", "exato", "correto", "ja", "نعم"};
        static const QStringList openApp{"open it", "abre", "abre sim"};
        static const QStringList closeApp{"stop it", "close it", "quit it", "fecha", "para"};
        if (yes.contains(reply) || (open ? openApp : closeApp).contains(requested))
            match = 0;
    }
    if (match < 0 && !negated)
        match = SpokenAnswer::choice(m_choices, text);
    if (match < 0)
        return false;
    auto select = std::move(m_select);
    update(Idle);
    select(match);
    return true;
}

void Backend::selectAction(int index) {
    if (m_state != Choosing || index < 0 || index >= m_choices.size())
        return;
    if (continuous() && m_appChoice != AppChoice::None) {
        if (m_transcriber.busy())
            m_transcriber.stop();
        stopPreparing();
        m_listener.discardPending();
    }
    auto select = std::move(m_select);
    update(Idle);
    select(index);
}

void Backend::toggle() {
    if (m_annotator.recording())
        return stopAnnotation();
    if (onStandby())
        return endStandby(false);
    if (continuous()) {
        endListeningCue();
        if (!m_dictation && !m_keepingSpeech) {
            if (m_actions.pending() || m_control.pending() || m_appChoice != AppChoice::None) {
                stopListening();
                emit changed();
                return;
            }
            m_keepingSpeech = true;
            m_settle.stop();
            if (routing()) {
                m_unfinished = m_router.pendingText();
                update(Idle);
            }
        }
        m_listener.finish();
        return;
    }
    if (m_state == Listening) {
        endListeningCue();
        m_microphone.finish();
        return;
    }
    if (m_state != Idle && m_state != Result && !(m_state == Choosing && (m_appChoice != AppChoice::None || !m_heldSpeech.isEmpty()))) {
        cancel();
        return;
    }
    beginCapture(false);
}

void Backend::dictate() {
    if (editing())
        cancel();
    if (dictating()) {
        toggle();
        return;
    }
    if (m_state == Idle || m_state == Result)
        beginCapture(true);
}

// Private Mode leaves out app names. They come back with the next capture after it ends.
void Backend::syncVocabulary() {
    const bool complete = !m_settings.privateMode();
    const auto own = m_settings.values()["vocabulary"].toJsonArray();
    m_vocabularyReady = Vocabulary::sync(complete ? Apps().choices() : QJsonArray{}, {}, own) && complete;
}

void Backend::beginCapture(bool dictation, bool held) {
    if (m_control.pending() || m_annotator.active() || m_sleeping || m_quitting)
        return;
    if (const auto problem = Speech::problem(); !problem.isEmpty()) {
        report(problem);
        return;
    }
    m_held = held;
    m_spoke.start();
    m_soundCheck.start();
    m_dictation = dictation;
    clearDraftTarget();
    if (!dictation && !m_actions.pending())
        m_screen.prepare();
    const int limit = dictation ? Speech::dictationSeconds : Speech::seconds;
    m_speechModel = m_settings.modelInUse();
    m_language = m_settings.languageInUse();
    if (!m_vocabularyReady && !m_settings.privateMode())
        QTimer::singleShot(0, this, [this] {
            if (!m_quitting && !m_settings.privateMode())
                syncVocabulary();
        });
    const auto &preferences = m_settings.data();
    if (!dictation && m_appChoice == AppChoice::None && m_heldSpeech.isEmpty() && !m_settings.privateMode() && !m_meeting.active()
        && preferences["localRouting"].toBool(true)
        && keepsListening() && !held) {
        const auto seconds = std::clamp(preferences["autoSleepSeconds"].toInt(60), 10, 3600);
        m_routingLog.begin("continuous");
        m_listener.start(m_settings.microphone(), preferences["autoSleepListening"].toBool(true) ? seconds : 0,
                         &m_microphone);
        if (continuous()) {
            m_call.refresh();
            update(Idle);
            beginListeningCue();
        }
        return;
    }
    if (!dictation)
        m_routingLog.begin("held");
    m_previewed = 0;
    m_sendAfter = 0;
    update(Listening);
    m_microphone.start(m_settings.microphone(), limit);
    if (m_microphone.active()) {
        m_call.refresh();
        beginListeningCue();
    }
}

void Backend::preview(const QByteArray &audio) {
    if (m_state != Listening || m_meeting.active() || m_transcriber.busy())
        return;
    m_previewed = audio.size();
    m_sendAfter = 0;
    m_transcriber.preview(audio, m_speechModel, m_language);
}

// A click records one request. It ends when the words stop, since a noise alone is not a request.
void Backend::sendWhenDone() {
    if (m_state != Listening || m_held || m_dictation || m_meeting.active() || m_transcriber.busy() || !m_microphone.speechEnd())
        return;
    if (m_previewed < m_microphone.speechEnd())
        preview(m_microphone.recorded());
    else if (m_sendAfter > 0 && m_microphone.silence() >= m_sendAfter) {
        endListeningCue();
        m_microphone.finish();
    }
}

void Backend::transcribe(const QByteArray &audio) {
    if (!m_dictation)
        m_routingLog.heard(audio);
    update(Transcribing);
    m_transcriber.recognize(audio, m_speechModel, m_language);
}

void Backend::transcribed(const QString &text, const QString &problem) {
    if (!transcribing() && !continuous())
        return;
    if (onStandby())
        awaitReturn(text);
    else if (!problem.isEmpty())
        report(problem);
    else if (continuous() && m_keepingSpeech) {
        if (!text.isEmpty())
            m_unfinished += (m_unfinished.isEmpty() ? QString{} : QStringLiteral(" ")) + text;
        nextPhrase();
    } else if (continuous() && text.isEmpty()) {
        nextPhrase();
        emit changed();
    } else if (text.isEmpty() && !m_dictation && !m_heldSpeech.isEmpty())
        offerHeld(std::exchange(m_heldSpeech, {}));
    else if (text.isEmpty())
        report(tr("No speech detected."));
    else if (m_dictation && continuous())
        dictatePhrase(text);
    else if (m_dictation)
        insert(text);
    else if (continuous())
        hear(text);
    else
        understand(text);
}

void Backend::ignoreSpeech() {
    m_unfinished.clear();
    m_calledAt.invalidate();
    m_returnedAt.invalidate();
    stopPreparing();
    m_listener.beginStandby();
    endListeningCue();
}

void Backend::beginStandby(const QString &first) {
    ignoreSpeech();
    if (!first.isEmpty())
        return decide(first, false, true);
    update(Idle, tr("Okay, I’ll be quiet until you’re back."));
    m_timer.start(4000);
}

void Backend::endStandby(bool byVoice) {
    m_listener.endStandby(byVoice);
    m_returnedAt.start();
    if (!byVoice && m_transcriber.busy())
        m_transcriber.stop();
    beginListeningCue();
    emit changed();
}

// Drops what was said unless it's the user coming back. Nothing else gets to see, save or act on it.
void Backend::awaitReturn(const QString &text) {
    const auto audio = std::exchange(m_standbyAudio, {});
    if (text.isEmpty())
        return nextPhrase();
    m_checkingReturn = true;
    m_router.returned(text, m_call.active() || m_meeting.recording(), [this, audio](const QJsonObject &result) {
        m_checkingReturn = false;
        if (!onStandby() || !result["text"].isString())
            return nextPhrase();
        endStandby(true);
        const auto request = result["text"].toString();
        if (request.isEmpty())
            return nextPhrase();
        m_routingLog.heard(audio);
        hear(request);
    });
}

// On a call the microphone also hears people talking to each other. Nothing they say may answer a prompt, start a
// request or be saved, so this runs before anything else sees the words.
void Backend::hear(const QString &text) {
    const bool choosing = m_state == Choosing;
    if (!choosing) {
        update(Routing);
        m_timer.start(5000);
    }
    m_call.check([this, text, choosing] {
        if (!continuous() || m_state != (choosing ? Choosing : Routing))
            return;
        const auto pass = [this, choosing](const QString &speech) {
            if (!choosing)
                update(Idle);
            if (!speech.isEmpty())
                return understand(speech);
            nextPhrase();
            emit changed();
        };
        if (!onCall())
            return pass(text);
        const bool continues = m_calledAt.isValid() && !m_calledAt.hasExpired(6000);
        m_calledAt.invalidate();
        const bool answering = choosing || m_actions.pending() || m_control.pending() || m_background.needsAnswer() || !m_heldSpeech.isEmpty();
        m_router.addressed(text, continues, answering, [this, pass](const QJsonObject &result) {
            if (result["open"].toBool())
                m_calledAt.start();
            pass(result["text"].toString());
        });
    });
}

// Keeps what another app plays out of what Hexpert hears, and turns it down while the user talks.
void Backend::followSound() {
    const bool inCall = m_call.active() || m_meeting.recording();
    const int speakers = inCall ? 0 : m_call.speakersPlaying();
    if (speakers)
        m_played.start();
    if (!inCall && m_played.isValid() && !m_played.hasExpired(10000))
        m_listener.setOwnVoiceOnly(true);
    else if (!m_listener.speaking())
        m_listener.setOwnVoiceOnly(false);
    const bool talking = m_listener.speaking() || m_microphone.active();
    if (talking && speakers && m_settings.data()["lowerOtherSound"].toBool(true)) {
        m_quietAgain.stop();
        m_otherSound.lower(speakers);
    } else if (!talking && m_otherSound.lowered() && !m_quietAgain.isActive())
        m_quietAgain.start(1000);
}

void Backend::understand(const QString &text) {
    if (answersPrompt(text) || answerAppChoice(text))
        return;
    if (m_background.needsAnswer() && !m_actions.pending() && SpokenAnswer::choice(m_background.choices(), text) >= 0) {
        update(Idle);
        m_background.answer(text);
        return;
    }
    if (const auto held = std::exchange(m_heldSpeech, {}); !held.isEmpty()) {
        const auto answer = SpokenAnswer::plain(text);
        if (answer == false)
            cancel();
        else
            decide(answer ? held : held + "\n\n" + text, true);
    }
    else if (m_actions.needsAnswer() && !m_settings.data().value("localRouting").toBool(true)) {
        update(Idle);
        m_actions.answer(text);
    }
    else
        decide(text);
}

// Reads and decides on what was said while the speaker pauses, so it's ready if they are done.
void Backend::preparePhrase(const QByteArray &audio) {
    if (m_dictation || onStandby() || m_keepingSpeech || (m_state != Idle && m_state != Choosing) || m_transcriber.busy()
        || m_checkingReturn)
        return;
    m_preparing = true;
    m_listener.endAfter(longestPauseSeconds);
    m_transcriber.preview(audio, m_speechModel, m_language);
}

void Backend::stopPreparing() {
    m_preparing = false;
    m_router.cancelPrepare();
}

void Backend::prepareDecision(const QString &phrase) {
    if (!m_preparing)
        return nextPhrase();
    if (phrase.isEmpty())
        return m_listener.endAfter(VoiceSegmenter::endingSeconds);
    auto params = decisionParams(phrase, false, false, Apps());
    params.insert("onCall", onCall());
    m_router.prepare(params, [this](const QJsonObject &result) {
        m_listener.endAfter(result["pauseSeconds"].toDouble(VoiceSegmenter::endingSeconds));
    });
}

void Backend::nextPhrase() {
    const bool answering = m_state == Choosing && m_appChoice != AppChoice::None;
    if (!continuous() || (m_state != Idle && !answering) || m_transcriber.busy() || m_checkingReturn)
        return;
    if (m_listener.drained()) {
        if (m_keepingSpeech)
            keepSpeech();
        else if (m_dictation)
            finishDraft();
        else if (!m_unfinished.isEmpty())
            settlePhrase();
        else
            cancel();
        return;
    }
    const auto pcm = m_listener.takeAudio();
    if (!pcm.isEmpty()) {
        if (onStandby())
            m_standbyAudio = pcm;
        else if (!m_dictation)
            m_routingLog.heard(pcm);
        m_transcriber.recognize(pcm, m_speechModel, m_language);
    }
}

void Backend::keepSpeech() {
    const auto text = std::exchange(m_unfinished, {});
    if (text.simplified().count(' ') < 19 || m_actions.pending() || m_control.pending())
        return cancel();
    offerHeld(text);
}

void Backend::offerHeld(const QString &text) {
    const auto normalized = text.simplified();
    const auto shown = normalized.size() > 160 ? normalized.left(160) + "…" : normalized;
    choose(tr("Should I do this? “%1”").arg(shown), {tr("Do it"), tr("Copy it")}, [this, text](int choice) {
        if (choice == 0)
            decide(text, true);
        else
            copyText(text);
    });
    m_heldSpeech = text;
    m_timer.stop();
}

void Backend::insert(const QString &text) {
    update(Inserting, tr("Inserting…"));
    m_router.style(text, dictationStyle(), m_language, [this, text](const QJsonObject &result) {
        m_lastDictation = result["text"].toString(text);
        m_target.insert(m_lastDictation);
    });
}

void Backend::clearDraftTarget(bool notify) {
    ++m_draftGeneration;
    if (m_draftGuard) {
        m_draftGuard->store(true);
        m_draftGuard.reset();
    }
    const auto lookups = std::exchange(m_draftLookups, {});
    for (auto *lookup : lookups) {
        lookup->disconnect(this);
        lookup->deleteLater();
    }
    if (m_dictatingInto.isEmpty())
        return;
    m_dictatingInto.clear();
    if (notify)
        emit changed();
}

void Backend::resolveDraftTarget(const Apps &apps) {
    if (m_settings.privateMode() || qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))
        return;
    const quint64 generation = m_draftGeneration;
    auto guard = std::make_shared<std::atomic<bool>>(false);
    m_draftGuard = guard;
    auto future = QtConcurrent::run(&m_draftPool, [apps, guard] {
        return activeDraftApp(apps, *guard);
    });
    auto *watcher = new QFutureWatcher<QString>(this);
    m_draftLookups.append(watcher);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, guard, generation] {
        m_draftLookups.removeOne(watcher);
        const auto name = watcher->result();
        watcher->deleteLater();
        if (guard->load() || generation != m_draftGeneration || !m_dictation || !continuous()
            || m_buffered || m_settings.privateMode())
            return;
        if (m_dictatingInto != name) {
            m_dictatingInto = name;
            emit changed();
        }
    });
    watcher->setFuture(std::move(future));
}

void Backend::beginDraft(const QString &rest, const QJsonObject &window, const QString &appName, const Apps *catalog) {
    clearDraftTarget();
    m_dictation = true;
    m_insertedPhrase = false;
    m_buffered = false;
    m_draft.clear();
    m_dictationIdle.start();
    m_target.capture(window);
    if (!m_settings.privateMode()) {
        if (!appName.isEmpty())
            m_dictatingInto = appName;
        else if (window.isEmpty() && catalog)
            resolveDraftTarget(*catalog);
    }
    if (rest.isEmpty())
        update(Idle);
    else
        dictatePhrase(rest);
}

void Backend::finishDraft() {
    m_dictationIdle.stop();
    const auto command = std::exchange(m_afterDictation, {});
    m_lastDictation = takeDraft(true).trimmed();
    m_target.cancel();
    m_dictation = false;
    clearDraftTarget();
    if (m_buffered && !m_lastDictation.isEmpty()) {
        stopListening();
        copyDictation(m_insertedPhrase ? tr("Copied. Check the draft before pasting") : tr("Copied to clipboard"));
    } else if (!command.isEmpty()) {
        m_routingLog.begin("continuous");
        decide(command);
    } else if (m_listener.drained())
        cancel();
    else {
        m_routingLog.begin("continuous");
        update(Idle);
    }
}

void Backend::editedPhrase(bool applied) {
    if (!m_dictation || !continuous() || m_state != Inserting)
        return;
    m_buffered = !applied;
    if (m_buffered)
        clearDraftTarget();
    if (m_endAfterEdit || (m_insertedPhrase && !applied)) {
        finishDraft();
        return;
    }
    m_insertedPhrase |= applied;
    m_dictationIdle.start();
    update(Idle);
}

QString Backend::takeDraft(bool all) {
    QString typed;
    const auto kept = all ? 0 : std::max<qsizetype>(m_draft.size() - 1, 0);
    while (m_draft.size() > kept)
        typed.prepend(m_draft.takeLast().typed);
    return typed;
}

void Backend::dictatePhrase(const QString &text, const QString &takenBack) {
    update(Routing);
    m_timer.start(5000);
    const auto previous = m_draft.isEmpty() ? QString{} : m_draft.last().spoken;
    m_router.dictate(text, previous, dictationStyle(), m_language, [this, takenBack](const QJsonObject &result) {
        if (result.isEmpty()) {
            report(tr("The local router failed."));
            return;
        }
        m_endAfterEdit = result["finish"].toBool();
        m_afterDictation = result["command"].toString();
        const auto next = result["text"].toString();
        auto remove = takenBack;
        if (result["scratch"].isString()) {
            remove.prepend(takeDraft(result["scratch"] == "all"));
            if (!next.isEmpty())
                return dictatePhrase(next, remove);
        }
        if (!next.isEmpty())
            m_draft.append({next, result["spoken"].toString()});
        if (!m_buffered && (!next.isEmpty() || !remove.isEmpty())) {
            update(Inserting);
            m_target.edit(remove, next);
        } else if (m_endAfterEdit)
            finishDraft();
        else {
            m_dictationIdle.start();
            update(Idle);
        }
    });
}

void Backend::ask(const QString &text, const QJsonObject &details) {
    auto context = details;
    if (const auto line = annotationNote(text); !line.isEmpty())
        context.insert("annotation", line);
    if (m_assistant.ask(text, "task", {}, context))
        update(Idle);
    else if (!m_settings.data()["assistant"].toString().isEmpty())
        report(tr("Choose an available provider in Settings."));
    else
        report(tr("Enable a provider in Settings to ask a question."));
}

void Backend::resumeQueue() {
    if (m_state != Idle || m_transcriber.busy() || m_control.pending() || !m_unfinished.isEmpty() || dictating())
        return;
    if (const auto text = m_assistant.dequeue(); !text.isEmpty())
        decide(text, true);
}

void Backend::settlePhrase() {
    const auto text = std::exchange(m_unfinished, {});
    if (const auto carry = std::exchange(m_afterWait, {}))
        return carry();
    if (!std::exchange(m_thenDelegate, false) || m_actions.needsAnswer())
        decide(text, true);
    else if (m_assistant.busy())
        choose(tr("Was that for Hexpert?"), {tr("Ask Hexpert")}, [this, text](int) { ask(text); });
    else
        ask(text);
}

void Backend::decide(const QString &phrase, bool settled, bool addressed) {
    m_settle.stop();
    m_thenDelegate = false;
    if (!m_settings.data().value("localRouting").toBool(true)) {
        const auto earlier = std::exchange(m_unfinished, {});
        ask(earlier.isEmpty() ? phrase : earlier + ' ' + phrase);
        return;
    }
    const Apps apps;
    const auto params = decisionParams(phrase, settled, addressed, apps);
    m_unfinished.clear();
    m_screen.clear();
    update(Routing);
    m_timer.start(params["text"].toString().size() > 2000 ? 9000 : 6000);
    route(apps, phrase, params);
}

QJsonObject Backend::decisionParams(const QString &phrase, bool settled, bool addressed, const Apps &apps) {
    const auto text = m_unfinished.isEmpty() ? phrase : m_unfinished + ' ' + phrase;
    QJsonObject params{{"text", text}, {"apps", apps.choices()}, {"continuousMode", continuous()},
                      {"settled", settled}, {"computerUseAllowed", m_actions.canDrive()}, {"meetingsEnabled", m_settings.meetingsEnabled()},
                      {"awaitingAnswer", m_actions.needsAnswer()},
                      {"addressed", addressed || (continuous() && m_returnedAt.isValid() && !m_returnedAt.hasExpired(20000))},
                      {"backgroundAllowed", Background::available()},
                      {"recordingActive", m_meeting.recording()}, {"workspaces", true},
                      {"annotations", true}, {"annotationReady", m_annotator.ready()}, {"terminals", false}};
    if (m_actions.canDrive() && ComputerUse::autonomous(m_actions.policy()) && !m_settings.privateMode())
        params.insert("batchApps", LocalTask::batchApps(params["apps"].toArray()));
    const auto enabled = m_settings.section("macIntegrations");
    QJsonArray integrations;
    for (auto it = enabled.begin(); it != enabled.end(); ++it)
        if (it.value().toBool())
            integrations.append(it.key());
    params.insert("macIntegrations", integrations);
    if (!m_unfinished.isEmpty())
        params.insert("latest", phrase);
    m_assistant.addConversation(params);
    if (!m_actions.pending())
        m_screen.addTo(params, apps);
    return params;
}

void Backend::route(const Apps &apps, const QString &phrase, const QJsonObject &params) {
    m_router.decide(params, [this, apps, phrase, params](const QJsonObject &result) { carryOut(apps, phrase, params, result); });
}

void Backend::carryOut(const Apps &apps, const QString &phrase, const QJsonObject &params, const QJsonObject &result, bool waited) {
    const auto name = result["windowTarget"].toString(result["contextWindow"].toString());
    auto target = m_screen.matchingWindow(name, apps);
    if (target.isEmpty() && name.isEmpty() && result["expectsInput"].toBool())
        target = m_screen.mentionedWindow(params["text"].toString(), apps);
    if (params["checkWindow"].toBool() && result["source"] == "window" && target.isEmpty()) {
        auto retry = params;
        retry.remove("checkWindow");
        return route(apps, phrase, retry);
    }
    const auto text = result["latestOnly"].toBool() ? phrase : params["text"].toString();
    if (!waited)
        m_routingLog.record(params, result, m_speechModel, m_language);
    const auto action = result.value("action").toString();
    if (!waited && continuous() && !onStandby() && !params["settled"].toBool() && result["waitSeconds"].toDouble() > 0 && text.size() < 16000) {
        m_unfinished = text;
        m_thenDelegate = result["thenDelegate"].toBool();
        m_afterWait = action == "delegate" ? [this, apps, phrase, params, result] { carryOut(apps, phrase, params, result, true); } : std::function<void()>{};
        m_settle.start(qRound(std::clamp(result["waitSeconds"].toDouble(), 0.05, 30.) * 1000));
        update(Idle);
        return;
    }
    if (action == "reply") {
        update(Idle, result["text"].toString());
        m_timer.start(3000);
        return;
    }
    if (action == "start_annotation")
        return toggleAnnotation();
    if (action == "copy_annotation" || action == "send_annotation") {
        const auto line = annotationNote("annotation");
        if (line.isEmpty())
            return say(tr("There’s no annotation yet."));
        if (action == "copy_annotation") {
            copyText(line);
            return say(tr("Copied. Paste it in your terminal."));
        }
        m_assistant.beginLocal(text);
        update(Idle);
        return m_localTask.start(text, {{"action", "type_in_app"}, {"appId", result["appId"]}, {"appName", result["appName"]},
                                        {"text", line}, {"submit", result["submit"]}});
    }
    if (action == "standby" && continuous())
        return beginStandby(result["first"].toString());
    if (params["awaitingAnswer"].toBool() && action != "stop_action" && action != "scratch" && action != "stop_listening") {
        update(Idle);
        if (m_actions.needsAnswer() && action != "ignore")
            m_actions.answer(text);
        return;
    }
    if (result["ask"].toBool()) {
        choose(tr("Was that for Hexpert?"), {tr("Ask Hexpert")}, [this, text](int) { ask(text); });
        return;
    }
    if (result["stopsBackground"].toBool() && m_background.busy()) {
        m_background.stop();
        update(Idle);
        return;
    }
    if (const auto task = result["backgroundTask"].toString(); !task.isEmpty()) {
        update(Idle);
        if (const auto problem = m_background.start(task); !problem.isEmpty())
            report(problem);
        return;
    }
    if (result["afterCurrent"].toBool() && m_assistant.busy()) {
        if (m_assistant.enqueue(text))
            update(Idle);
        else
            report(tr("Too many queued requests."));
        return;
    }
    if (result["repeats"].toBool()) {
        const auto last = m_assistant.question();
        if (!params["inConversation"].toBool() || last.isEmpty())
            report(tr("No recent request to repeat."));
        else
            choose(tr("Repeat the last request?"), {tr("Repeat")}, [this, last](int) { decide(last, true); });
        return;
    }
    if (result["interrupts"].toBool() && action != "delegate" && action != "ignore" && action != "scratch")
        m_assistant.stop();
    if (action.isEmpty())
        report(tr("The local router failed."));
    else if (action == "delegate") {
        auto context = result;
        const auto opens = result["opensApp"].toObject()["id"].toString();
        if (!opens.isEmpty() && !apps.launch(opens))
            context.remove("opensApp");
        if ((opens.isEmpty() || target["desktopId"] == opens) && target["active"].toBool() && !m_meeting.active() && !m_assistant.busy() && !result["connector"].toBool())
            context.insert("initialWindow", target);
        ask(text, context);
    }
    else if (action == "integration" || action == "click_control" || action == "open_in_app"
             || action == "scroll_window" || action == "type_in_app" || action == "plan" || action == "desktop_batch") {
        m_assistant.beginLocal(text);
        update(Idle);
        m_localTask.start(text, result);
    } else if (action == "media") {
        if (result["opens"].toBool())
            apps.launch(result["appId"].toString());
        const auto [outcome, message] = Media::run(result, m_otherSound, m_headsetMusic.players());
        if (outcome == Media::Outcome::NeedsAssistant)
            return ask(text);
        if (outcome == Media::Outcome::Failed)
            return report(message);
        update(Idle, message);
        m_timer.start(3000);
    } else if (action == "workspace") {
        if (const auto problem = Workspaces::change(result, m_placement.screenName()); !problem.isEmpty())
            return report(problem);
        update(Idle);
        if (const auto rest = result["rest"].toString(); !rest.isEmpty())
            decide(rest);
    } else if (action == "open_url") {
        const QUrl url(result["url"].toString(), QUrl::StrictMode);
        const auto site = result["site"].toString();
        const auto query = result["query"].toString();
        if (!url.isValid() || url.scheme() != "https" || url.host().isEmpty() || !url.userInfo().isEmpty()
            || site.isEmpty() || query.isEmpty()) {
            report(tr("The local router failed."));
            return;
        }
        choose(m_settings.privateMode() ? tr("Search %1?").arg(site) : tr("Search %1 for “%2”?").arg(site, query.left(120)),
               {tr("Open in Browser")}, [this, url](int) {
            if (!QDesktopServices::openUrl(url))
                report(tr("Could not open the browser."));
        });
    } else if (action == "start_recording" && m_settings.meetingsEnabled()) {
        cancel();
        if (!m_meeting.active())
            toggleMeeting();
    } else if (action == "stop_recording") {
        cancel();
        m_meeting.stop();
    } else if (action == "stop_action" || action == "scratch") {
        if (action == "scratch")
            m_assistant.withdraw();
        else if (m_assistant.busy())
            m_assistant.stop();
        else
            m_background.stop();
        update(Idle);
        if (const auto rest = result.value("rest").toString(); !rest.isEmpty() && rest != text)
            decide(rest);
    } else if (action == "ignore")
        update(Idle);
    else if (action == "stop_listening")
        stopRequests(false);
    else if (action == "dictate" && continuous()) {
        const auto rest = result.value("rest").toString();
        const auto id = result["appId"].toString();
        if (id.isEmpty())
            return beginDraft(rest, {}, {}, &apps);
        if (auto window = apps.activeWindow(id); !window.isEmpty())
            return beginDraft(rest, window, verifiedDraftApp(apps, id, window));
        m_waitForFocus = connect(&m_desktop, &Desktop::activeWindowChanged, this, [this, apps, id, rest] {
            if (auto window = apps.activeWindow(id); !window.isEmpty())
                beginDraft(rest, window, verifiedDraftApp(apps, id, window));
        });
        m_timer.start(2500);
        if (!apps.launch(id))
            report(tr("Could not open that app."));
    } else if (action == "quit_hexpert") {
        choose(tr("Quit Hexpert?"), {tr("Quit Hexpert")}, [this](int) { requestQuit(); });
    } else if (action == "quit_app" || action == "confirm_app") {
        const bool close = action == "quit_app" || result["intent"] == "quit";
        const auto candidates = action == "quit_app" ? QJsonArray{QJsonObject{{"id", result["appId"]}}} : result["candidates"].toArray();
        QStringList labels, ids;
        for (const QJsonValue item : candidates) {
            const auto id = item["id"].toString();
            auto label = apps.name(id);
            if (label.isEmpty() || (close && apps.window(id).isEmpty()))
                continue;
            const auto title = apps.window(id).value("title").toString().simplified();
            if (close && !m_settings.privateMode() && !title.isEmpty() && title != label)
                label += " · " + title.left(60);
            labels.append(label);
            ids.append(id);
        }
        if (ids.isEmpty() || result["force"].toBool()) {
            report(tr("Choose an open window to close normally."));
            return;
        }
        const auto spoken = result["spoken"].toString();
        choose(close ? tr("Close this window?") : tr("Open this app?"), labels, [this, apps, ids, close, spoken](int index) {
            const auto id = ids.at(index);
            if (close && !Desktop::activate(apps.window(id), true))
                report(tr("The window changed. Try again."));
            else if (!close && !apps.launch(id))
                report(tr("Could not open that app."));
            else if (!spoken.isEmpty() && !m_settings.privateMode() && Vocabulary::learn(spoken, id, apps.name(id)))
                syncVocabulary();
        }, close ? AppChoice::Close : AppChoice::Open);
    } else if (action != "open_app")
        report(tr("Try “open” followed by an installed app’s name."));
    else if (!apps.launch(result.value("appId").toString()))
        report(tr("Could not open that app."));
    else
        update(Idle);
}
