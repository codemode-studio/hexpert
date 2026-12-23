#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QHash>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QTimer>

class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QColor accent READ accent NOTIFY changed)
    Q_PROPERTY(QColor accentForeground READ accentForeground NOTIFY changed)
    Q_PROPERTY(QColor background READ background NOTIFY changed)
    Q_PROPERTY(QColor panelBackground READ panelBackground NOTIFY changed)
    Q_PROPERTY(QColor foreground READ foreground NOTIFY changed)
    Q_PROPERTY(QColor border READ border NOTIFY changed)
    Q_PROPERTY(QColor field READ field NOTIFY changed)
    Q_PROPERTY(QColor warning READ warning NOTIFY changed)
    Q_PROPERTY(QColor focus READ focus NOTIFY changed)
    Q_PROPERTY(QColor focusBorder READ focusBorder NOTIFY changed)
    Q_PROPERTY(int borderWidth READ borderWidth NOTIFY changed)
    Q_PROPERTY(int textSize READ textSize NOTIFY changed)
    Q_PROPERTY(bool light READ light NOTIFY changed)
    Q_PROPERTY(int radius READ radius NOTIFY changed)

public:
    Theme();
    ~Theme() override;

    QColor accent() const { return color("accent"); }
    QColor accentForeground() const;
    QColor background() const { return color("background"); }
    QColor panelBackground() const;
    QColor foreground() const { return color("foreground"); }
    QColor border() const { return color("border"); }
    QColor field() const { return color("field"); }
    QColor warning() const { return color("warning"); }
    QColor focus() const { return color("focus"); }
    QColor focusBorder() const { return color("focusBorder"); }
    int borderWidth() const { return m_borderWidth; }
    int textSize() const { return m_textSize; }
    bool light() const { return m_light; }
    int radius() const { return m_radius; }

    struct Palette {
        QHash<QString, QColor> colors;
        bool light = false;
    };
    static Palette readThemeColors(const QString &path);

signals:
    void changed();
    void compositorReloaded();
    void activeWindowChanged();
    void workspaceChanged();
    void workAreaChanged();
    void customEvent(const QByteArray &payload);

private:
    QColor color(const QString &key) const;
    void reload();
    void refreshCompositor();

    QString m_directory;
    QHash<QString, QColor> m_colors;
    int m_borderWidth = 1;
    int m_textSize = 14;
    bool m_light = false;
    bool m_hasPopupAlpha = false;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QString m_hyprctl;
    int m_radius = 0;
    bool m_blur = false;
    bool m_compositorAgain = false;
    QProcess m_compositorProcess;
    QTimer m_compositorTimeout;
    QLocalSocket m_events;
    QTimer m_reconnect;
};
