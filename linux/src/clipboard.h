#pragma once

#include <QProcess>
#include <QString>
#include <functional>

// Lends text to one paste, then gives the user's clipboard back. The helper process outlives the paste
// because a Wayland clipboard exists only while its owner runs.
class ClipboardLoan {
public:
    ~ClipboardLoan();
    bool take(const QString &text, QString *error);
    // For apps that can't be read back: true once the app has taken the text.
    bool paste(const std::function<bool()> &press);
    static int serve();

private:
    QProcess m_helper;
};
