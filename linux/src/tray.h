#pragma once

#include <QList>
#include <QMenu>
#include <QSystemTrayIcon>

class Backend;
class Theme;
class Translator;
class QWindow;

class Tray : public QSystemTrayIcon {
    Q_OBJECT

public:
    Tray(QWindow &window, Backend &backend, Theme &theme, Translator &translator);

private:
    QMenu m_menu;
    QList<QAction *> m_monitors;
};
