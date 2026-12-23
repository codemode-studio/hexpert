#include "spokenanswer.h"

#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace {
QString normalize(const QString &text) {
    static const QRegularExpression marks(R"(\p{M}+)");
    static const QRegularExpression separators(R"([^\p{L}\p{N}]+)");
    return text.normalized(QString::NormalizationForm_D).remove(marks).toCaseFolded().replace(separators, " ").trimmed();
}

const QSet<QString> confirms{"yes", "yeah", "yep", "yup", "sure", "ok", "okay", "right", "correct", "exactly", "yes please", "yeah please",
    "do it", "go ahead", "that one", "sim", "isso", "e", "eh", "pode", "esse", "essa", "exato", "correto", "ja", "نعم"};
const QSet<QString> approves{"yes", "yeah", "yep", "yes please", "yes do it", "yes go ahead", "allow", "allow it", "approve", "approved",
    "go ahead", "do it", "sim", "pode", "pode sim", "pode fazer", "permitir", "ja", "نعم"};
const QSet<QString> declines{"no", "nope", "nah", "cancel", "skip", "never mind", "nevermind", "forget it", "no thanks", "nao", "cancela",
    "cancelar", "pula", "pular", "deixa", "deixa pra la", "esquece", "nej", "annuller", "لا", "الغاء"};
}

std::optional<bool> SpokenAnswer::plain(const QString &reply) {
    const auto words = normalize(reply);
    return confirms.contains(words) ? std::optional(true) : declines.contains(words) ? std::optional(false) : std::nullopt;
}

std::optional<bool> SpokenAnswer::approval(const QString &reply) {
    const auto words = normalize(reply);
    return approves.contains(words) ? std::optional(true) : declines.contains(words) ? std::optional(false) : std::nullopt;
}

int SpokenAnswer::choice(const QStringList &choices, const QString &reply) {
    static const QSet<QString> options{"option", "optium", "opcao", "number", "numero", "choice"};
    static const QSet<QString> fillers{"the", "a", "o", "uh", "yes", "yeah", "ok", "okay", "please", "sim", "por", "favor", "i", "ll",
        "want", "take", "pick", "choose", "select", "go", "with", "open", "abre", "abrir", "quero", "escolho"};
    static const QList<QSet<QString>> numbers{{"1", "one", "first", "um", "uma", "primeiro", "primeira"},
        {"2", "two", "second", "dois", "duas", "segundo", "segunda"}, {"3", "three", "third", "tres", "terceiro", "terceira"},
        {"4", "four", "fourth", "quatro", "quarto", "quarta"}};
    // What the speech model writes for a number it can't place, trusted only after "option" or "number".
    static const QList<QSet<QString>> soundalikes{{"won"}, {"to", "too"}, {"tree", "free"}, {"for"}};
    const auto spoken = normalize(reply);
    int labeled = -1;
    for (int i = 0; i < choices.size(); ++i) {
        const auto label = normalize(choices[i]);
        if (label.isEmpty() || (spoken != label && spoken != "open " + label && spoken != "abre " + label && spoken != "abrir " + label))
            continue;
        if (labeled >= 0)
            return -1;
        labeled = i;
    }
    if (labeled >= 0)
        return labeled;
    auto words = spoken.split(' ', Qt::SkipEmptyParts);
    words.removeIf([](const QString &word) { return fillers.contains(word); });
    const bool named = words.removeIf([](const QString &word) { return options.contains(word); }) > 0;
    // "The second one" names one number. "One" is only a number on its own.
    if (words.size() > 1)
        words.removeIf([](const QString &word) { return word == "one" || word == "um" || word == "uma"; });
    if (words.size() != 1)
        return -1;
    const auto word = words.first();
    if (word == "last" || word == "ultimo" || word == "ultima")
        return static_cast<int>(choices.size()) - 1;
    const auto find = [&word](const QList<QSet<QString>> &sets) {
        for (int i = 0; i < sets.size(); ++i)
            if (sets[i].contains(word))
                return i;
        return -1;
    };
    int index = find(numbers);
    if (index < 0 && named)
        index = find(soundalikes);
    return index < choices.size() ? index : -1;
}
