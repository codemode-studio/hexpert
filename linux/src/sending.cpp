#include "sending.h"

#include <QDateTime>
#include <QRegularExpression>
#include <algorithm>

namespace {
QString plain(const QString &text) {
    static const QRegularExpression marks(R"(\p{M}+)");
    static const QRegularExpression apostrophes("['’]");
    static const QRegularExpression separators(R"([^\p{L}]+)");
    return ' ' + text.normalized(QString::NormalizationForm_D).remove(marks).toCaseFolded().remove(apostrophes)
        .replace(separators, " ").trimmed() + ' ';
}

bool mentions(const QStringList &phrases, const QString &text) {
    return std::any_of(phrases.begin(), phrases.end(), [&text](const QString &phrase) { return text.contains(' ' + phrase + ' '); });
}

const QStringList sending{"send", "sent", "post", "submit", "tell", "envia", "envie", "enviar", "manda", "mande", "mandar"};
const QStringList messages{"reply", "message", "response", "answer", "email", "comment", "resposta", "mensagem"};
const QStringList refusals{"unsent", "show me first", "dont send", "do not send", "without sending", "nao envie", "nao envia", "nao manda",
    "nao mande", "sem enviar", "sem mandar"};
const QStringList reviews{"draft", "rascunho", "hold", "show me", "let me see", "me mostra", "me mostre"};
const QStringList changes{"show me", "stop", "dont", "always", "never", "from now on", "next time", "anymore", "instead", "me mostra",
    "me mostre", "para de", "sempre", "nunca", "a partir de agora", "proxima vez"};

bool asksToHold(const QString &text) {
    return mentions(refusals, text) || (mentions(reviews, text) && mentions(messages, text) && !mentions(sending, text));
}
}

bool Sending::saysToSend(const QString &request) {
    const auto text = plain(request);
    return text.trimmed().count(' ') < 6 && mentions({"send", "envia", "envie", "enviar", "manda", "mande", "mandar"}, text)
        && !mentions({"dont", "not", "never", "nao", "wait", "before", "if", "when", "espera", "antes"}, text)
        && !mentions(refusals + reviews, text);
}

QString Sending::note(const QString &request, const QString &habits, int reminders) {
    const auto text = plain(request);
    const bool asksFirst = mentions({"show", "first", "before", "review", "mostre", "mostra", "mostrar", "antes", "primeiro"}, plain(habits));
    if (reminders > 1 && !asksFirst)
        return QString("\n\n(They have now told you %1 times lately to send something you wrote and left unsent. Send it, then call learn_habit "
            "so that next time you send that kind of message as soon as you've written it. Keep it to the person or place this one was for.)")
            .arg(reminders);
    if (!habits.isEmpty() && asksToHold(text))
        return "\n\n(Write it where it belongs, but don't send it, whatever their habits say.)";
    if (!habits.isEmpty() && mentions(changes, text))
        return "\n\n(If this changes how they want things done from now on, update the habit it changes before you answer, "
            "with learn_habit and replaces, or forget_habit.)";
    if (!mentions({"write", "compose", "escreve", "escreva", "escrever", "redige"}, text) || !mentions(messages, text)
        || mentions(sending, text) || asksToHold(text))
        return {};
    return habits.isEmpty() ? "\n\n(They didn't say to send it. If it's for a person and you choose the words, leave it unsent.)"
        : "\n\n(They didn't say whether to send it, so go by their habits. If none covers this, leave it unsent when it's for a person "
          "and you choose the words.)";
}

int Sending::reminders(const QString &request, const QVariantList &earlier, const QDateTime &habitsChanged, const QDateTime &now) {
    const auto oldest = habitsChanged.isValid() ? std::max(habitsChanged, now.addDays(-14)) : now.addDays(-14);
    const auto at = [&earlier](qsizetype i) { return earlier[i].toMap()["at"].toDateTime(); };
    const auto question = [&earlier](qsizetype i) { return earlier[i].toMap()["question"].toString(); };
    const auto leftUnsent = [&](qsizetype i) {
        return at(i) > oldest && !mentions(refusals + reviews, plain(question(i)))
            && mentions({"unsent", "drafted", "havent sent", "have not sent", "not sent", "sem enviar", "nao enviei", "nao foi enviada", "rascunho"},
                        plain(earlier[i].toMap()["answer"].toString()));
    };
    const auto last = earlier.size() - 1;
    if (!saysToSend(request) || last < 0 || !leftUnsent(last) || at(last).secsTo(now) >= 600)
        return 0;
    int count = 1;
    for (qsizetype i = 0; i < last; ++i)
        count += saysToSend(question(i + 1)) && leftUnsent(i) && at(i).secsTo(at(i + 1)) < 600;
    return count;
}
