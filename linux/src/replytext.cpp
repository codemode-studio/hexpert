#include "replytext.h"

#include <QRegularExpression>
#include <QTextBlock>
#include <QTextBoundaryFinder>
#include <QTextDocument>
#include <QTextList>

namespace {
class ReplyDocument : public QTextDocument {
    QVariant loadResource(int, const QUrl &) override { return {}; }
};

QString cut(const QString &text, int limit) {
    if (text.size() <= limit)
        return text;
    int end = limit;
    if (text.at(end - 1).isHighSurrogate())
        --end;
    const auto space = text.lastIndexOf(' ', end);
    if (space >= end / 2)
        end = space;
    return text.left(end).trimmed() + "…";
}

QString summary(const QString &text) {
    const auto lines = text.left(481).split('\n');
    if (text.size() <= 480 && lines.size() <= 12)
        return text;
    const auto lead = lines.first() + (lines.size() > 1 ? "\n" + lines[1] : QString{});
    static const QRegularExpression intro(R"([:：][ \t*_]*(?:\n|$))");
    if (lead.contains(intro))
        return cut(lines.mid(0, 12).join('\n').trimmed(), 480);
    QTextBoundaryFinder sentences(QTextBoundaryFinder::Sentence, lead);
    int end = 0;
    for (int i = 0; i < 2; ++i) {
        const int next = sentences.toNextBoundary();
        if (next <= 0 || next > 180)
            break;
        end = next;
    }
    return end ? lead.left(end).trimmed() : cut(lead, 180);
}

QString render(const QString &text) {
    if (text.isEmpty())
        return {};
    ReplyDocument document;
    document.setMarkdown(text, QTextDocument::MarkdownNoHTML);
    QString result;
    for (auto block = document.begin(); block.isValid(); block = block.next()) {
        const auto style = block.blockFormat();
        const auto *list = block.textList();
        const bool code = style.hasProperty(QTextFormat::BlockCodeFence)
            || style.hasProperty(QTextFormat::BlockCodeLanguage);
        if (!result.isEmpty())
            result += code || list ? "<br>" : "<br><br>";
        if (list) {
            const auto kind = list->format().style();
            result += (kind == QTextListFormat::ListDecimal ? list->itemText(block).toHtmlEscaped() : "•") + " ";
        }
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto fragment = it.fragment();
            const auto format = fragment.charFormat();
            auto part = (format.isImageFormat() ? format.stringProperty(QTextFormat::ImageAltText) : fragment.text())
                            .toHtmlEscaped().replace(QChar::LineSeparator, "<br>");
            if (code || format.fontFixedPitch())
                part = "<code>" + part.replace(" ", "&nbsp;") + "</code>";
            if (style.headingLevel() || format.fontWeight() >= QFont::DemiBold)
                part = "<b>" + part + "</b>";
            if (format.fontItalic())
                part = "<i>" + part + "</i>";
            result += part;
        }
    }
    return result.isEmpty() ? text.toHtmlEscaped() : result;
}
}

QVariantMap ReplyText::format(const QString &text) const {
    static const QRegularExpression controls(R"([\x00-\x08\x0b\x0c\x0e-\x1f\x7f\x{202a}-\x{202e}\x{2066}-\x{2069}])");
    auto clean = cut(text, 32768).replace("\r\n", "\n").replace('\r', '\n').remove(controls).trimmed();
    QString note;
    if (clean.contains("note:", Qt::CaseInsensitive)) {
        auto lines = clean.split('\n');
        QString fence;
        for (auto it = lines.begin(); it != lines.end(); ++it) {
            const auto line = it->trimmed();
            if (!fence.isEmpty()) {
                if (line.startsWith(fence))
                    fence.clear();
            } else if (line.startsWith("~~~") || line.startsWith("```")) {
                fence = line.left(3);
            } else if (line.startsWith("note:", Qt::CaseInsensitive) && !line.mid(5).trimmed().isEmpty()) {
                note = cut(line.mid(5).trimmed(), 1000);
                lines.erase(it);
                break;
            }
        }
        clean = lines.join('\n').trimmed();
    }
    const auto preview = summary(clean);
    const auto html = render(clean);
    return {{"html", html}, {"note", note}, {"folded", preview != clean},
            {"preview", preview == clean ? html : render(preview)}};
}

int ReplyText::autoDismissDelayMs(const QString &text, bool needsAttention) const {
    int words = 0;
    bool space = true;
    for (const auto c : text) {
        if (!c.isSpace() && space && ++words == 40)
            break;
        space = c.isSpace();
    }
    return qBound(needsAttention ? 12 : 8, 6 + words / 4, 16) * 1000;
}
