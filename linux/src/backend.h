#pragma once

#include "settings.h"
#include "annotator.h"
#include "assistant.h"
#include "actions.h"
#include "background.h"
#include "toolbroker.h"
#include "texttarget.h"
#include "desktop.h"
#include "overlayposition.h"
#include "meeting.h"
#include "autostart.h"
#include "calendar.h"
#include "callwatch.h"
#include "router.h"
#include "localtask.h"
#include "screencontext.h"
#include "routinglog.h"
#include "portalfilepicker.h"
#include "providerregistry.h"
#include "control.h"
#include "listener.h"
#include "othersound.h"
#include "headsetmusic.h"
#include "microphone.h"
#include "setupneeds.h"
#include "chimes.h"
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QList>
#include <QThreadPool>
#include <optional>
#include <QTimer>
#include <atomic>
#include <memory>

class Apps;

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(Settings *preferences READ preferences CONSTANT)
    Q_PROPERTY(Assistant *assistant READ assistant CONSTANT)
    Q_PROPERTY(Actions *actions READ actions CONSTANT)
    Q_PROPERTY(Background *background READ background CONSTANT)
    Q_PROPERTY(Habits *habits READ habits CONSTANT)
    Q_PROPERTY(History *history READ history CONSTANT)
    Q_PROPERTY(Desktop *desktop READ desktop CONSTANT)
    Q_PROPERTY(OverlayPosition *placement READ placement CONSTANT)
    Q_PROPERTY(Meeting *meeting READ meeting CONSTANT)
    Q_PROPERTY(Annotator *annotator READ annotator CONSTANT)
    Q_PROPERTY(Calendar *calendar READ calendar CONSTANT)
    Q_PROPERTY(Router *router READ router CONSTANT)
    Q_PROPERTY(RoutingLog *routingLog READ routingLog CONSTANT)
    Q_PROPERTY(FilePicker *filePicker READ filePicker CONSTANT)
    Q_PROPERTY(ProviderRegistry *registry READ registry CONSTANT)
    Q_PROPERTY(Control *control READ control CONSTANT)
    Q_PROPERTY(SetupNeeds *setup READ setup CONSTANT)
    Q_PROPERTY(bool editing READ editing NOTIFY changed)
    Q_PROPERTY(bool editingMeeting READ editingMeeting NOTIFY changed)
    Q_PROPERTY(bool listening READ listening NOTIFY changed)
    Q_PROPERTY(bool hearingSpeech READ hearingSpeech NOTIFY changed)
    Q_PROPERTY(bool onCall READ onCall NOTIFY changed)
    Q_PROPERTY(bool continuous READ continuous NOTIFY changed)
    Q_PROPERTY(bool onStandby READ onStandby NOTIFY changed)
    Q_PROPERTY(bool keepsListening READ keepsListening NOTIFY keepsListeningChanged)
    Q_PROPERTY(QStringList choices READ choices NOTIFY changed)
    Q_PROPERTY(bool transcribing READ transcribing NOTIFY changed)
    Q_PROPERTY(bool routing READ routing NOTIFY changed)
    Q_PROPERTY(bool dictating READ dictating NOTIFY changed)
    Q_PROPERTY(QString dictatingInto READ dictatingInto NOTIFY changed)
    Q_PROPERTY(bool manualCopy READ manualCopy NOTIFY changed)
    Q_PROPERTY(QString lastDictation READ lastDictation NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)

public:
    enum State { Idle, Editing, Listening, Transcribing, Routing, Inserting, Choosing, Result };
    Q_ENUM(State)

    Backend();
    ~Backend() override;
    bool editing() const { return m_state == Editing; }
    bool editingMeeting() const { return editing() && m_editingMeeting; }
    bool listening() const { return m_state == Listening || continuous(); }
    bool hearingSpeech() const {
        return m_state == Listening
            || (continuous() && !onStandby() && (m_listener.heardSpeech() || m_transcriber.busy() || !m_unfinished.isEmpty()));
    }
    bool onCall() const { return continuous() && !onStandby() && !m_dictation && (m_call.active() || m_meeting.recording()); }
    bool continuous() const { return m_listener.active(); }
    // Listening goes on only for the user's return. Everything else said is dropped.
    bool onStandby() const { return m_listener.onStandby(); }
    bool keepsListening() const { return m_settings.data()["continuousListening"].toBool(m_router.hasModel()); }
    QStringList choices() const { return m_state == Choosing ? m_choices : QStringList{}; }
    bool transcribing() const { return m_state == Transcribing; }
    bool routing() const { return m_state == Routing; }
    bool dictating() const { return m_dictation && (listening() || transcribing() || m_state == Inserting); }
    QString dictatingInto() const {
        return (continuous() && dictating() && !m_buffered && !m_settings.privateMode()) ? m_dictatingInto : QString{};
    }
    bool manualCopy() const { return m_state == Result && m_manual; }
    QString lastDictation() const { return m_lastDictation; }
    State state() const { return m_state; }
    QString message() const { return m_message; }
    Q_INVOKABLE void toggle();
    Q_INVOKABLE void dictate();
    Q_INVOKABLE void edit(bool personal = false);
    Q_INVOKABLE void submit(const QString &text);
    Q_INVOKABLE void selectAction(int index);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE QVector3D voice() const { return continuous() ? m_listener.voice() : m_microphone.voice(); }
    Q_INVOKABLE void copyText(const QString &text);
    Settings *preferences() { return &m_settings; }
    Assistant *assistant() { return &m_assistant; }
    Actions *actions() { return &m_actions; }
    Background *background() { return &m_background; }
    Habits *habits() { return &m_habits; }
    History *history() { return &m_history; }
    Desktop *desktop() { return &m_desktop; }
    OverlayPosition *placement() { return &m_placement; }
    Meeting *meeting() { return &m_meeting; }
    Annotator *annotator() { return &m_annotator; }
    Calendar *calendar() { return &m_calendar; }
    Router *router() { return &m_router; }
    RoutingLog *routingLog() { return &m_routingLog; }
    FilePicker *filePicker() { return &m_picker; }
    ProviderRegistry *registry() { return &m_registry; }
    Control *control() { return &m_control; }
    SetupNeeds *setup() { return &m_setup; }
    Q_INVOKABLE void requestQuit();
    void toggleMeeting();
    Q_INVOKABLE void toggleAnnotation();

signals:
    void answerArrived();
    void changed();
    void keepsListeningChanged();
    void settingsRequested();
    void setupRequested();
    void replyRequested(Assistant *agent);
    void overlayRequested(bool toggle);
    void meetingRequested();

private slots:
    void prepareForSleep(bool sleeping);

private:
    void stopRequests(bool background = true);
    QString startAnnotation();
    void stopAnnotation();
    QString annotationNote(const QString &text) const;
    void say(const QString &message);
    bool quiet() const;
    bool answersPrompt(const QString &text);
    void deliverNews();
    void tell(const QString &title, const QString &message);
    void offerHeld(const QString &text);
    void finishWake(Monitoring::Outcome outcome);
    void updateStandby();
    void update(State state, const QString &message = {});
    void report(const QString &message);
    void transcribe(const QByteArray &audio);
    void preview(const QByteArray &audio);
    void sendWhenDone();
    void transcribed(const QString &text, const QString &problem);
    void hear(const QString &text);
    void ignoreSpeech();
    void beginStandby(const QString &first);
    void endStandby(bool byVoice);
    void awaitReturn(const QString &text);
    void followSound();
    void understand(const QString &text);
    void beginCapture(bool dictation, bool held = false);
    void nextPhrase();
    void keepSpeech();
    void beginDraft(const QString &rest, const QJsonObject &window = {}, const QString &appName = {},
                    const Apps *catalog = nullptr);
    void clearDraftTarget(bool notify = false);
    void resolveDraftTarget(const Apps &apps);
    void dictatePhrase(const QString &text, const QString &takenBack = {});
    QString dictationStyle() const { return m_settings.values()["dictationStyle"].toString(); }
    void editedPhrase(bool applied);
    void finishDraft();
    void insert(const QString &text);
    void beginListeningCue();
    void endListeningCue();
    void stopListening();
    void preparePhrase(const QByteArray &audio);
    void prepareDecision(const QString &phrase);
    void stopPreparing();
    void decide(const QString &text, bool settled = false, bool addressed = false);
    QJsonObject decisionParams(const QString &text, bool settled, bool addressed, const Apps &apps);
    void route(const Apps &apps, const QString &phrase, const QJsonObject &params);
    void carryOut(const Apps &apps, const QString &phrase, const QJsonObject &params, const QJsonObject &result, bool waited = false);
    void settlePhrase();
    void resumeQueue();
    void ask(const QString &text, const QJsonObject &context = {});
    enum class AppChoice { None, Open, Close };
    void choose(const QString &question, const QStringList &choices, std::function<void(int)> select,
                AppChoice app = AppChoice::None);
    bool answerAppChoice(const QString &text);

    State m_state = Idle;
    QString m_message;
    QTimer m_timer;
    QTimer m_settle;
    QString m_unfinished;
    bool m_keepingSpeech = false;
    bool m_thenDelegate = false;
    // What to do once nothing follows words that were already understood as a request.
    std::function<void()> m_afterWait;
    Settings m_settings;
    Router m_router{m_settings};
    RoutingLog m_routingLog{m_settings};
    PortalFilePicker m_picker;
    ProviderRegistry m_registry{m_settings};
    Desktop m_desktop{m_settings};
    OverlayPosition m_placement;
    History m_history{m_settings};
    Habits m_habits{m_settings};
    Actions m_actions{m_settings, m_desktop, m_habits};
    Background m_background{m_settings};
    ScreenContext m_screen{m_settings, m_actions};
    ToolBroker m_broker{m_actions};
    LocalTask m_localTask{m_actions, m_router};
    Assistant m_assistant{m_settings, m_history, Assistant::Personal, &m_broker};
    Meeting m_meeting{m_settings, m_history};
    Calendar m_calendar{m_settings, m_meeting};
    Autostart m_autostart{m_settings};
    SetupNeeds m_setup{m_settings, m_assistant, m_router, m_desktop};
    Control m_control{m_settings, m_meeting};
    bool m_quitting = false;
    bool m_sleeping = false;
    bool m_vocabularyReady = false;
    void syncVocabulary();
    TextTarget m_target;
    Transcriber m_transcriber;
    Annotator m_annotator{m_settings, m_transcriber};
    bool m_listensAfterAnnotation = false;
    Microphone m_microphone;
    Listener m_listener;
    bool m_preparing = false;
    struct Phrase {
        QString typed;
        QString spoken;
    };
    QList<Phrase> m_draft;
    QString takeDraft(bool all);
    QString m_dictatingInto;
    struct Wake {
        Monitoring::Monitor monitor;
        Monitoring::News news;
        bool asked = false;
    };
    std::optional<Wake> m_wake;
    struct Finished {
        QString task;
        QString answer;
        QString error;
        QString provider;
        double seconds;
    };
    std::optional<Finished> m_finished;
    QString m_heldSpeech;
    QStringList m_outdated;
    CallWatch m_call;
    OtherSound m_otherSound;
    HeadsetMusic m_headsetMusic;
    QTimer m_soundCheck;
    QTimer m_quietAgain;
    QElapsedTimer m_played;
    QElapsedTimer m_calledAt;
    QElapsedTimer m_returnedAt;
    QByteArray m_standbyAudio;
    bool m_checkingReturn = false;
    QElapsedTimer m_prompted;
    QElapsedTimer m_spoke;
    quint64 m_draftGeneration = 0;
    QThreadPool m_draftPool;
    std::shared_ptr<std::atomic<bool>> m_draftGuard;
    QList<QFutureWatcher<QString> *> m_draftLookups;
    QTimer m_dictationIdle;
    QMetaObject::Connection m_waitForFocus;
    QString m_afterDictation;
    bool m_endAfterEdit = false;
    bool m_buffered = false;
    bool m_insertedPhrase = false;
    QString m_speechModel;
    QString m_language;
    QStringList m_choices;
    AppChoice m_appChoice = AppChoice::None;
    std::function<void(int)> m_select;
    QString m_lastDictation;
    bool m_dictation = false;
    bool m_held = false;
    qsizetype m_previewed = 0;
    double m_sendAfter = 0;
    bool m_editingMeeting = false;
    bool m_manual = false;
    Chimes m_chimes;
    QElapsedTimer m_lastRequestAt;
    bool m_listeningCue = false;
};
