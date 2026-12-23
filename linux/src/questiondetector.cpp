#include "questiondetector.h"

#include <QRegularExpression>
#include <QStringList>
#include <algorithm>

namespace {
constexpr qint64 kDedupeWindowSeconds = 600;
constexpr double kDedupeSimilarity = 0.6;
constexpr qint64 kMinimumGapSeconds = 4;
constexpr int kWindowMinWords = 30;
constexpr int kWindowMinSentences = 4;
constexpr int kWindowMaxLines = 6;

bool isQuestionMark(QChar ch) {
    return ch == u'?' || ch == u'\u061F' || ch == u'\uFF1F';
}

bool endsWithQuestionMark(const QString &text) {
    return !text.isEmpty() && isQuestionMark(text.back());
}

bool isSentenceEnd(QChar ch) {
    return ch == u'.' || ch == u'!' || ch == u'\u3002' || ch == u'\uFF01' || isQuestionMark(ch);
}

bool isSpacelessSentenceEnd(QChar ch) {
    return ch == u'\u3002' || ch == u'\uFF01' || ch == u'\uFF1F';
}

bool isCjkCodePoint(char32_t cp) {
    return (cp >= 0x3040 && cp <= 0x30FF)
        || (cp >= 0x3400 && cp <= 0x9FFF)
        || (cp >= 0xF900 && cp <= 0xFAFF);
}

bool sameLine(const QString &a, const QString &b) {
    auto normalize = [](QString text) {
        text.replace(QChar(0x2019), u'\'');
        return text;
    };
    return normalize(a).compare(normalize(b), Qt::CaseInsensitive) == 0;
}

QStringList sentences(const QString &text) {
    QStringList result;
    QString current;
    bool previousEndsSentence = false;
    bool previousSpacelessEnd = false;
    for (const QChar ch : text) {
        const bool breakHere = (previousEndsSentence && ch.isSpace())
            || (previousSpacelessEnd && !ch.isSpace() && !isSentenceEnd(ch));
        if (breakHere) {
            const auto trimmed = current.trimmed();
            if (!trimmed.isEmpty())
                result.append(trimmed);
            current.clear();
        }
        current.append(ch);
        previousEndsSentence = isSentenceEnd(ch);
        previousSpacelessEnd = isSpacelessSentenceEnd(ch);
    }
    const auto last = current.trimmed();
    if (!last.isEmpty())
        result.append(last);
    return result;
}

QStringList words(const QString &text) {
    const auto folded = text.toCaseFolded().normalized(QString::NormalizationForm_D);
    const auto codepoints = folded.toUcs4();
    QStringList result;
    QString current;
    for (const char32_t cp : codepoints) {
        if (QChar::isMark(cp))
            continue;
        if (QChar::isLetter(cp) || QChar::isNumber(cp)) {
            if (QChar::requiresSurrogates(cp)) {
                current.append(QChar::highSurrogate(cp));
                current.append(QChar::lowSurrogate(cp));
            } else {
                current.append(QChar(static_cast<ushort>(cp)));
            }
        } else if (!current.isEmpty()) {
            result.append(current);
            current.clear();
        }
    }
    if (!current.isEmpty())
        result.append(current);
    return result;
}

QSet<QString> wordSet(const QString &text) {
    const auto list = words(text);
    return QSet<QString>(list.cbegin(), list.cend());
}

QStringList firstNameParts(const QString &userName) {
    const auto first = userName.simplified().section(u' ', 0, 0);
    return first.isEmpty() ? QStringList{} : words(first);
}

bool isShortText(const QString &clean) {
    if (clean.contains(u' '))
        return clean.count(u' ') < 2;
    int cjkCount = 0;
    for (const char32_t cp : clean.toUcs4()) {
        if (isCjkCodePoint(cp))
            ++cjkCount;
    }
    return cjkCount > 0 ? cjkCount < 6 : true;
}

double jaccard(const QSet<QString> &a, const QSet<QString> &b) {
    if (a.isEmpty() && b.isEmpty())
        return 0.0;
    int intersection = 0;
    const auto &smaller = a.size() <= b.size() ? a : b;
    const auto &larger = a.size() <= b.size() ? b : a;
    for (const auto &token : smaller) {
        if (larger.contains(token))
            ++intersection;
    }
    const int unionSize = int(a.size() + b.size()) - intersection;
    return unionSize == 0 ? 0.0 : double(intersection) / double(unionSize);
}

struct Patterns {
    QRegularExpression backchannel;
    QRegularExpression interrogativeEN;
    QRegularExpression interrogativePT;
    QRegularExpression interrogativeDA;
    QRegularExpression interrogativeAR;
    QRegularExpression directed;
    QRegularExpression request;
    QRegularExpression group;
    QRegularExpression audioCheck;
    QRegularExpression tagQuestion;

    static const Patterns &get() {
        static const Patterns instance = [] {
            constexpr auto opts = QRegularExpression::CaseInsensitiveOption
                | QRegularExpression::UseUnicodePropertiesOption;
            return Patterns{
                QRegularExpression(
                    QStringLiteral(
                        R"(^(?:ok(?:ay)?|yeah|yes|yep|yup|no|nope|right|cool|sure|got it|sounds good|makes sense|nice|great|perfect|awesome|absolutely|exactly|thanks?(?: you)?|thank you|uh+|um+|hmm+|mhm+|mm+(?:[- ]?hmm+)?|uh[- ]?huh|ah+|oh+|bye|see you|beleza|certo|isso|t[aá]|legal|show|valeu|obrigad[oa]|total|perfeito|exato|ja|nej|fint|super|præcis|tak|i orden|helt sikkert|نعم|لا|حسناً?|تمام|ممتاز|شكراً?|طيب|ماشي)(?:[\s,.!،]+(?:ok(?:ay)?|yeah|right|cool|sure|thanks|bye|everyone|guys|absolutely|exactly|beleza|certo|isso|ja|nej|fint|tak|نعم|تمام|طيب))*[.!?؟？]*$)"),
                    opts),
                QRegularExpression(
                    QStringLiteral(
                        R"(^(?:(?:so|and|but|okay|ok|also|then|um|uh|hey|quick one,?) )*(?:what|what's|whats|how|how's|why|when|where|who|which|can|could|would|will|do|does|did|is|are|was|were|should|shall|have|has|any|anything|isn't|aren't|don't|didn't|won't|wouldn't)\b)"),
                    opts),
                QRegularExpression(
                    QStringLiteral(
                        R"(^(?:(?:e|então|entao|tipo|olha) )*(?:o que|que|qual|quais|como|por que|porque|pq|quando|onde|quem|quanto|pode|podes|poderia|consegue|vai|voc[eê]|vc|tu|tem|t[aá]|já|ja)\b)"),
                    opts),
                QRegularExpression(
                    QStringLiteral(
                        R"(^(?:(?:så|og|men|okay|ok|også|altså|øh|hej) )*(?:hvad|hvordan|hvorfor|hvornår|hvor|hvem|hvilken|hvilket|hvilke|kan|kunne|vil|ville|skal|burde)\b)"),
                    opts),
                QRegularExpression(
                    QStringLiteral(
                        R"(^(?:(?:و ?|طيب |حسناً? |إذن |اذن ))*(?:هل|ما|ماذا|كيف|لماذا|متى|أين|اين|من|كم|أي|اي|ممكن|تقدر|يمكنك)\b)"),
                    opts),
                QRegularExpression(
                    QStringLiteral(
                        R"(\byou\b|\byour\b|\byourself\b|\bvoc[eê]\b|\bvc\b|\bteu\b|\btua\b|\bseu\b|\bsua\b|\bdu\b|\bjer\b|\bjeres\b|\b(?:أنت|أنتم|رأيكم?)\b)"),
                    opts),
                QRegularExpression(
                    QStringLiteral(
                        R"(\b(?:can|could|would|will) you\b|\bwhat do you think\b|\bwalk (?:me|us) through\b|\btell (?:me|us)\b|\bany (?:thoughts|ideas|concerns|questions|updates?|objections)\b|\bhow about you\b|\blet (?:me|us) know\b|\bwhat(?:'s| is) your (?:take|view|opinion|plan|estimate)\b|\byour (?:take|thoughts|opinion)\b|\bwhat would you\b|\bhow would you\b|\bdo you (?:have|want|mind|know)\b|\b(?:i'?d like|i would like|i want|i need|we need|we'd like|i'?d love) you to\b|\byou(?:'ll| will) (?:need to|have to)\b|\bo que (?:voc[eê]|vc) acha\b|\bvoc[eê] (?:pode|poderia)\b|\b(?:pode|poderia|consegue) (?:me |nos )?(?:falar|explicar|contar|pegar|ver)\b|\bme (?:conta|fala|explica)\b|\b(?:kan|kunne|vil|ville) du\b|\bhvad (?:synes|tænker|mener) du\b|\bhar du (?:nogle )?(?:tanker|spørgsmål|forslag|ideer)\b|\b(?:هل )?(?:يمكنك|تستطيع|ممكن) (?:أن )?(?:تشرح|توضح|تخبرنا|تساعدنا|تقول)\b|\bما (?:هو )?رأيكم?\b)"),
                    opts),
                QRegularExpression(
                    QStringLiteral(
                        R"(\b(?:anyone|anybody|everyone|everybody|guys|folks|team|alguém|alguem|pessoal|galera|nogen|alle|folkens|أحد|الجميع)\b)"),
                    opts),
                QRegularExpression(
                    QStringLiteral(
                        R"(\b(?:can|could) (?:you|everyone|everybody|you all|y'all|you guys) (?:all )?(?:hear|see) (?:me|my screen)\b|\bam i (?:on )?muted?\b|\bis my (?:audio|mic|screen) (?:ok|okay|working)\b|\b(?:voc[eê]s?|t[aá]|est[aá]o?) (?:me )?(?:ouvindo|vendo)\b|\bme ouvindo\b|\b(?:pode|podem|consegue|conseguem) me (?:ouvir|ver)\b|\b(?:estou|t[oô]) (?:no )?mudo\b|\b(?:kan|kunne) (?:du|i|alle) (?:høre|se) (?:mig|min skærm)\b|\ber jeg (?:på )?mute\b|\bهل (?:تسمعني|تسمعونني|يمكنك سماعي|الجميع يسمعني|ترى شاشتي|الصوت واضح|أنا صامت)\b)"),
                    opts),
                QRegularExpression(
                    QStringLiteral(
                        R"([,?؟،]\s*(?:right|huh|no|eh|ok|okay|n[eé]|certo|ikke|vel|rigtigt|صح|أليس كذلك)\s*[?.!؟？]*\s*$)"),
                    opts),
            };
        }();
        return instance;
    }
};

struct Analysis {
    QString question;
    QString trailing;
};

std::optional<Analysis> analyze(const QString &text, const QString &userName) {
    const auto &patterns = Patterns::get();
    QString clean = text;
    clean.replace(QChar(0x2019), u'\'');
    clean = clean.simplified();
    if (clean.isEmpty() || patterns.backchannel.match(clean).hasMatch())
        return std::nullopt;

    const auto all = sentences(clean);
    if (all.isEmpty())
        return std::nullopt;

    int questionIndex = -1;
    const int minIndex = std::max(0, int(all.size()) - 3);
    for (int i = int(all.size()) - 1; i >= minIndex; --i) {
        if (endsWithQuestionMark(all.at(i))) {
            questionIndex = i;
            break;
        }
    }

    QStringList focus;
    if (questionIndex >= 0) {
        if (questionIndex > 0 && !endsWithQuestionMark(all.at(questionIndex - 1)))
            focus = {all.at(questionIndex - 1), all.at(questionIndex)};
        else
            focus = {all.at(questionIndex)};
    } else {
        const int start = std::max(0, int(all.size()) - 2);
        focus = all.mid(start);
    }
    const QString focusText = focus.join(u' ');

    const int end = questionIndex >= 0 ? questionIndex : int(all.size()) - 1;
    const int nearStart = std::max(0, end - 3);
    const QString nearText = all.mid(nearStart, end - nearStart + 1).join(u' ');
    const QSet<QString> nearWords = wordSet(nearText);
    const QStringList nameParts = firstNameParts(userName);
    const bool named = !nameParts.isEmpty()
        && std::all_of(nameParts.cbegin(), nameParts.cend(),
            [&nearWords](const QString &part) { return nearWords.contains(part); });

    const bool hasQuestionMark = questionIndex >= 0;
    const bool interrogative = std::any_of(focus.cbegin(), focus.cend(), [&patterns](const QString &sentence) {
        return patterns.interrogativeEN.match(sentence).hasMatch()
            || patterns.interrogativePT.match(sentence).hasMatch()
            || patterns.interrogativeDA.match(sentence).hasMatch()
            || patterns.interrogativeAR.match(sentence).hasMatch();
    });
    const bool request = patterns.request.match(focusText).hasMatch();
    const bool focusDirected = patterns.directed.match(focusText).hasMatch();
    const bool directed = named || focusDirected;
    const bool group = patterns.group.match(focusText).hasMatch();

    int score = 0;
    if (hasQuestionMark)
        score += 2;
    if (interrogative)
        score += 1;
    if (request)
        score += 2;
    if (named)
        score += 3;
    else if (directed)
        score += 1;
    if (group)
        score += 1;
    if (!named && isShortText(clean))
        score -= 2;

    const bool audioCheck = !named && patterns.audioCheck.match(focusText).hasMatch();
    const bool tagQuestion = !named && !focusDirected
        && (patterns.tagQuestion.match(clean).hasMatch()
            || std::any_of(focus.cbegin(), focus.cend(),
                [&patterns](const QString &sentence) { return patterns.tagQuestion.match(sentence).hasMatch(); }));

    const QString trailing = questionIndex >= 0 && questionIndex + 1 < all.size()
        ? all.mid(questionIndex + 1).join(u' ')
        : QString{};
    const bool asks = hasQuestionMark || interrogative || request;
    if (!asks || audioCheck || tagQuestion || !(named || directed || hasQuestionMark || group) || score < 2) {
        // An earlier rejected '?' (e.g. an audio check or tag question) must not mask a newer non-'?' request.
        if (!trailing.isEmpty())
            return analyze(trailing, userName);
        return std::nullopt;
    }
    return Analysis{focusText.size() > 8 ? focusText : clean, trailing};
}
}

bool QuestionDetector::accept(const QString &text, qint64 seconds, const QString &userName) {
    static const QRegularExpression lineBreak(QStringLiteral(R"(\r\n|\n|\r)"));
    QStringList incoming;
    for (const auto &rawLine : text.split(lineBreak)) {
        const auto cleaned = rawLine.simplified();
        if (cleaned.isEmpty())
            continue;
        if (!incoming.isEmpty() && sameLine(incoming.back(), cleaned))
            continue;
        incoming.append(cleaned);
    }
    if (incoming.isEmpty())
        return false;

    while (!m_lines.isEmpty() && seconds > m_lines.first().seconds
           && seconds - m_lines.first().seconds > kDedupeWindowSeconds) {
        m_lines.removeFirst();
    }

    if (incoming.size() == 1 && !m_lines.isEmpty() && sameLine(m_lines.back().text, incoming.first())) {
        if (seconds <= m_lines.back().seconds)
            return false;
    } else {
        for (const auto &line : incoming) {
            if (!m_lines.isEmpty() && sameLine(m_lines.back().text, line))
                continue;
            m_lines.append({line, seconds});
        }
    }
    while (m_lines.size() > kWindowMaxLines)
        m_lines.removeFirst();

    if (m_lastFired && (seconds < *m_lastFired || seconds - *m_lastFired < kMinimumGapSeconds))
        return false;

    auto detected = analyze(recentWindow(), userName);
    if (!detected)
        return false;

    m_recent.erase(
        std::remove_if(m_recent.begin(), m_recent.end(),
            [seconds](const Recent &entry) {
                return seconds > entry.seconds && seconds - entry.seconds > kDedupeWindowSeconds;
            }),
        m_recent.end());

    auto isDuplicate = [this](const QSet<QString> &tokens) {
        return std::any_of(m_recent.cbegin(), m_recent.cend(),
            [&tokens](const Recent &entry) { return jaccard(entry.tokens, tokens) >= kDedupeSimilarity; });
    };

    auto tokens = wordSet(detected->question);
    if (isDuplicate(tokens)) {
        // An earlier answered question with '?' can shadow a newer non-'?' request in the same window.
        if (detected->trailing.isEmpty())
            return false;
        detected = analyze(detected->trailing, userName);
        if (!detected)
            return false;
        tokens = wordSet(detected->question);
        if (isDuplicate(tokens))
            return false;
    }

    m_recent.append({tokens, seconds});
    m_lastFired = seconds;
    return true;
}

void QuestionDetector::clear() {
    m_lines.clear();
    m_recent.clear();
    m_lastFired.reset();
}

QString QuestionDetector::recentWindow() const {
    QStringList window;
    for (int i = int(m_lines.size()) - 1; i >= 0; --i) {
        window.prepend(m_lines.at(i).text);
        const QString text = window.join(u' ');
        const int wordCount = text.split(u' ', Qt::SkipEmptyParts).size();
        const bool enough = wordCount >= kWindowMinWords && sentences(text).size() >= kWindowMinSentences;
        if (enough || window.size() >= kWindowMaxLines)
            break;
    }
    return window.join(u' ');
}
