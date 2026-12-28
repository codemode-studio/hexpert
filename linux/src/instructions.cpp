#include "instructions.h"

#include <QRegularExpression>
#include <QStringList>
#include <algorithm>

#include "instructions.generated.h"

QString Instructions::render(File file, const QHash<QString, QString> &values, QSet<QString> conditions) {
    for (auto it = values.begin(); it != values.end(); ++it)
        if (!it->isEmpty())
            conditions.insert(it.key());
    const auto text = QString::fromUtf8(file == File::Assistant ? assistantInstructions
        : file == File::Meeting ? meetingInstructions : privateInstructions);
    static const QRegularExpression needs(R"(^\[([a-z_! ]+)\] )");
    static const QRegularExpression name(R"(\{([a-z_]+)\})");
    QStringList lines;
    for (auto line : text.split('\n')) {
        if (const auto match = needs.match(line); match.hasMatch()) {
            const auto conditionsNeeded = match.captured(1).split(' ', Qt::SkipEmptyParts);
            if (!std::all_of(conditionsNeeded.begin(), conditionsNeeded.end(), [&](const QString &need) {
                    return need.startsWith('!') ? !conditions.contains(need.mid(1)) : conditions.contains(need); }))
                continue;
            line.remove(0, match.capturedLength());
        }
        if (!line.isEmpty() || (!lines.isEmpty() && !lines.last().isEmpty()))
            lines.append(line);
    }
    const auto kept = lines.join('\n').trimmed();
    QString result;
    qsizetype end = 0;
    for (auto matches = name.globalMatch(kept); matches.hasNext();) {
        const auto match = matches.next();
        result += kept.mid(end, match.capturedStart() - end) + values.value(match.captured(1), match.captured());
        end = match.capturedEnd();
    }
    return result + kept.mid(end);
}
