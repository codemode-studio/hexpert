#include "tray.h"
#include "backend.h"
#include "theme.h"
#include "translator.h"

#include <QApplication>
#include <QPainter>
#include <QSvgRenderer>
#include <QWindow>

static QIcon statusIcon(bool listening, const QColor &color) {
    QSvgRenderer outline(listening ? QStringLiteral(":/status-listening.svg") : QStringLiteral(":/status-idle.svg"));
    QSvgRenderer bars(QStringLiteral(":/status-bars.svg"));
    QIcon icon;
    for (int size : {16, 22, 32, 48, 64}) {
        QPixmap image(size, size);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        outline.render(&painter);
        if (listening) {
            painter.setCompositionMode(QPainter::CompositionMode_DestinationOut);
            bars.render(&painter);
        }
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(image.rect(), color);
        painter.end();
        icon.addPixmap(image);
    }
    return icon;
}

Tray::Tray(QWindow &window, Backend &backend, Theme &theme, Translator &translator) {
    auto *overlay = m_menu.addAction(QString(), [&] {
        backend.cancel();
        window.setVisible(!window.isVisible());
    });
    auto *ask = m_menu.addAction(QString(), [&] {
        window.show();
        backend.edit();
    });
    auto *talk = m_menu.addAction(QString(), [&] {
        window.show();
        if (backend.editing())
            backend.cancel();
        backend.toggle();
    });
    auto *silence = m_menu.addAction(QString(), &backend, &Backend::cancel);
    auto *reply = m_menu.addAction(QString(), [&] {
        window.show();
        emit backend.replyRequested(backend.assistant());
    });
    auto *stop = m_menu.addAction(QString(), backend.assistant(), &Assistant::stopAndClear);
    auto *background = m_menu.addAction(QString(), backend.background(), &Background::stop);
    auto *afterMonitors = m_menu.addSeparator();
    auto *dictate = m_menu.addAction(QString(), [&] {
        window.show();
        backend.dictate();
    });
    auto *copy = m_menu.addAction(QString(), [&] { backend.copyText(backend.lastDictation()); });
    auto *annotate = m_menu.addAction(QString(), &backend, &Backend::toggleAnnotation);
    m_menu.addSeparator();
    auto *record = m_menu.addAction(QString(), &backend, &Backend::toggleMeeting);
    auto *meeting = m_menu.addAction(QString(), &backend, &Backend::meetingRequested);
    auto *suggest = m_menu.addAction(QString(), [&] {
        if (backend.meeting()->ask("suggest"))
            window.show();
    });
    auto *meetingReply = m_menu.addAction(QString(), [&] {
        window.show();
        emit backend.replyRequested(backend.meeting()->assistant());
    });
    auto *meetingStop = m_menu.addAction(QString(), backend.meeting()->assistant(), &Assistant::stopAndClear);
    auto *transcript = m_menu.addAction(QString(), [&] { backend.copyText(backend.meeting()->transcript()); });
    auto *section = m_menu.addSeparator();
    auto *privacy = m_menu.addAction(QString());
    privacy->setCheckable(true);
    connect(privacy, &QAction::triggered, this, [&backend, privacy](bool checked) {
        if (!backend.preferences()->setValue("privateMode", checked))
            privacy->setChecked(backend.preferences()->privateMode());
    });
    auto *settings = m_menu.addAction(QString(), &backend, &Backend::settingsRequested);
    m_menu.addSeparator();
    auto *quit = m_menu.addAction(QString(), &backend, &Backend::requestQuit);

    auto refresh = [=, &window, &backend] {
        const bool busy = backend.transcribing() || backend.routing() || backend.state() == Backend::Inserting;
        overlay->setText(window.isVisible() ? tr("Hide Overlay") : tr("Show Overlay"));
        ask->setText(backend.meeting()->active() && backend.meeting()->sharing() ? tr("Ask about this meeting") : tr("Ask Hexpert"));
        ask->setEnabled(!busy && !backend.listening() && !backend.control()->pending());
        talk->setText(backend.onStandby() ? tr("Resume Listening") : backend.continuous() ? tr("Stop Listening") : backend.listening() ? tr("Finish Speaking") : busy ? tr("Cancel") : tr("Talk to Hexpert"));
        talk->setVisible(!backend.dictating());
        silence->setText(tr("Stop Listening"));
        silence->setVisible(backend.onStandby());
        dictate->setEnabled(backend.dictating() || (!busy && !backend.listening() && !backend.editing()));
        dictate->setText(backend.dictating() ? (backend.listening() ? tr("Finish Dictation") : tr("Cancel Dictation"))
                                            : tr("Dictate"));
        copy->setText(tr("Copy Last Dictation"));
        copy->setEnabled(!backend.preferences()->privateMode() && !backend.lastDictation().isEmpty() && !backend.dictating());
        annotate->setText(backend.annotator()->recording() ? tr("Stop Annotation") : tr("Start Annotation"));
        annotate->setVisible(backend.preferences()->data()["annotations"].toBool() && !backend.preferences()->privateMode());
        annotate->setEnabled(!backend.annotator()->writing());
        const auto *session = backend.meeting();
        const bool enabled = session->active() || backend.preferences()->meetingsEnabled();
        record->setVisible(enabled && !session->following());
        record->setEnabled(session->recording() || (!session->finishing() && !backend.preferences()->privateMode()));
        record->setText(session->recording() ? tr("Stop Recording") : session->finishing() ? tr("Finishing…") : tr("Record Meeting"));
        meeting->setText(tr("Meetings"));
        meeting->setVisible(enabled);
        suggest->setVisible(session->active() && session->sharing() && !session->finishing());
        suggest->setEnabled(!session->transcript().isEmpty());
        suggest->setText(tr("Suggest Now"));
        meetingReply->setText(tr("Show Meeting Answer"));
        meetingReply->setVisible(enabled && !backend.meeting()->assistant()->question().isEmpty());
        meetingReply->setEnabled(!busy && !backend.listening());
        meetingStop->setText(tr("Stop Meeting Request"));
        meetingStop->setVisible(backend.meeting()->assistant()->busy());
        transcript->setVisible(enabled && !backend.preferences()->privateMode() && !session->transcript().isEmpty());
        transcript->setText(tr("Copy Meeting Transcript"));
        section->setVisible(enabled);
        reply->setText(tr("Show Last Answer"));
        reply->setVisible(!backend.assistant()->question().isEmpty());
        reply->setEnabled(!busy && !backend.listening());
        stop->setText(tr("Stop Request"));
        stop->setVisible(backend.assistant()->busy());
        background->setText(tr("Stop Background Task"));
        background->setVisible(backend.background()->busy());
        privacy->setText(session->recording() ? tr("Private Mode (Stops Recording)") : tr("Private Mode"));
        privacy->setChecked(backend.preferences()->privateMode());
        settings->setText(tr("Settings…"));
        quit->setText(tr("Quit Hexpert"));
    };
    auto listMonitors = [this, &backend, afterMonitors] {
        qDeleteAll(std::exchange(m_monitors, {}));
        auto *monitors = backend.actions()->monitors();
        for (const auto &item : monitors->items()) {
            const auto entry = item.toMap();
            auto title = entry["title"].toString();
            auto *action = new QAction(backend.preferences()->privateMode() ? tr("Stop Monitoring")
                : tr("Stop Monitoring “%1”").arg(title.replace('&', "&&")), this);
            connect(action, &QAction::triggered, monitors, [monitors, id = entry["id"].toString()] { monitors->stop(id); }, Qt::QueuedConnection);
            m_menu.insertAction(afterMonitors, action);
            m_monitors.append(action);
        }
    };
    connect(backend.actions()->monitors(), &Monitors::changed, this, listMonitors);
    connect(backend.preferences(), &Settings::changed, this, listMonitors);
    connect(&translator, &Translator::changed, this, listMonitors);
    listMonitors();
    connect(&backend, &Backend::changed, this, refresh);
    connect(backend.assistant(), &Assistant::changed, this, refresh);
    connect(backend.background(), &Background::changed, this, refresh);
    connect(backend.annotator(), &Annotator::changed, this, refresh);
    connect(backend.preferences(), &Settings::changed, this, refresh);
    connect(backend.meeting(), &Meeting::changed, this, refresh);
    connect(backend.meeting()->assistant(), &Assistant::changed, this, refresh);
    connect(backend.control(), &Control::changed, this, refresh);
    connect(backend.meeting(), &Meeting::transcriptChanged, this, refresh);
    connect(&window, &QWindow::visibleChanged, this, refresh);
    connect(&translator, &Translator::changed, this, refresh);
    refresh();

    auto updateIcon = [this, &backend, &theme] {
        setIcon(statusIcon(backend.listening() || backend.meeting()->recording() || backend.annotator()->recording(), theme.foreground()));
        setToolTip(backend.meeting()->recording() ? tr("Recording Meeting") : QStringLiteral("Hexpert"));
    };
    connect(&backend, &Backend::changed, this, updateIcon);
    connect(backend.meeting(), &Meeting::changed, this, updateIcon);
    connect(backend.annotator(), &Annotator::changed, this, updateIcon);
    connect(&theme, &Theme::changed, this, updateIcon);
    updateIcon();
    setContextMenu(&m_menu);
    connect(this, &QSystemTrayIcon::activated, this, [overlay](ActivationReason reason) {
        if (reason == Trigger)
            overlay->trigger();
    });
}
