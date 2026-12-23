#pragma once

#include <QProcess>
#include <QString>

// Lends text to one paste, then gives the user's clipboard back. The helper process outlives the paste
// because a Wayland clipboard exists only while its owner runs.
class ClipboardLoan {
public:
    ~ClipboardLoan();
    bool take(const QString &text, QString *error);
    static int serve();

private:
    QProcess m_helper;
};
