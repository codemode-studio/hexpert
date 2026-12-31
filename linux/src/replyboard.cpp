#include "replyboard.h"

#include <QJsonArray>
#include <QSet>

QStringList ReplyBoard::ids() const {
    QStringList ids;
    for (const auto &entry : m_entries)
        ids.append(entry.id);
    return ids;
}

QStringList ReplyBoard::kept() const {
    QStringList ids;
    for (const auto &entry : m_entries)
        if (entry.kept)
            ids.append(entry.id);
    return ids;
}

void ReplyBoard::show(const QString &id, bool asked) {
    if (ids().contains(id))
        return;
    if (asked)
        moveOn();
    m_entries.append({id, m_keepsAll});
    if (m_entries.size() > limit)
        m_entries.removeFirst();
}

void ReplyBoard::moveOn() {
    m_entries.removeIf([](const Entry &entry) { return !entry.kept; });
}

void ReplyBoard::close(const QString &id) {
    m_entries.removeIf([&](const Entry &entry) { return entry.id == id; });
}

void ReplyBoard::clear() {
    m_entries.clear();
}

QString ReplyBoard::apply(const QJsonObject &arguments) {
    const auto keep = arguments["keep"].toString();
    const auto numbers = arguments["erase"].toArray();
    if (keep.isEmpty() && numbers.isEmpty())
        return "Pass keep, erase or both.";
    if (!keep.isEmpty() && keep != "previous" && keep != "all" && keep != "none")
        return "keep is previous, all or none.";
    QSet<QString> erased;
    for (const auto number : numbers) {
        const int index = number.toInt() - 1;
        if (index < 0 || index >= m_entries.size())
            return QString("There are %1 replies on screen, numbered from 1.").arg(m_entries.size());
        erased.insert(m_entries[index].id);
    }
    m_entries.removeIf([&](const Entry &entry) { return erased.contains(entry.id); });
    if (keep == "none") {
        m_entries.clear();
        m_keepsAll = false;
    } else if (!keep.isEmpty()) {
        for (auto &entry : m_entries)
            entry.kept = true;
        m_keepsAll = m_keepsAll || keep == "all";
    }
    return {};
}
