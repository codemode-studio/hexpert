#include "webfield.h"
#include "clipboard.h"

#include <QDeadlineTimer>
#include <QRegularExpression>
#include <QThread>
#include <algorithm>
#include <memory>

namespace {
template <typename T>
auto ref(T *ptr) {
    return std::unique_ptr<T, decltype(&g_object_unref)>(ptr, g_object_unref);
}

QString plain(const gchar *raw) {
    return QString::fromUtf8(raw).replace(QChar::Nbsp, QLatin1Char(' '));
}

QString collect(AtspiAccessible *node, int depth, int &budget) {
    if (!node || depth > 12 || --budget < 0)
        return {};
    atspi_accessible_clear_cache_single(node);
    QString result;
    if (const auto readable = ref(atspi_accessible_get_text_iface(node))) {
        const int length = atspi_text_get_character_count(readable.get(), nullptr);
        if (length > 0) {
            g_autofree gchar *raw = atspi_text_get_text(readable.get(), 0, length, nullptr);
            result = plain(raw);
        }
    }
    // Blocks in a rich editor appear as object replacement characters in their parent.
    const bool blocks = result.contains(QChar::ObjectReplacementCharacter);
    result.remove(QChar::ObjectReplacementCharacter);
    if (!blocks || !result.trimmed().isEmpty())
        return result;
    const int children = atspi_accessible_get_child_count(node, nullptr);
    for (int i = 0; i < children && budget > 0; ++i) {
        const auto child = ref(atspi_accessible_get_child_at_index(node, i, nullptr));
        const auto part = collect(child.get(), depth + 1, budget);
        if (!part.isEmpty())
            result += (result.isEmpty() ? QString{} : QStringLiteral("\n")) + part;
    }
    return result;
}

bool inlined(AtspiRole role) {
    return role == ATSPI_ROLE_LINK || role == ATSPI_ROLE_STATIC || role == ATSPI_ROLE_LABEL || role == ATSPI_ROLE_IMAGE;
}

// Each object replacement character stands for the next object embedded in the text.
void gather(AtspiAccessible *node, int depth, const QDeadlineTimer &deadline, int longest, QString &result) {
    const auto readable = depth < 60 && !deadline.hasExpired() ? ref(atspi_accessible_get_text_iface(node)) : ref<AtspiText>(nullptr);
    const int length = readable ? atspi_text_get_character_count(readable.get(), nullptr) : 0;
    if (length <= 0)
        return;
    g_autofree gchar *raw = atspi_text_get_text(readable.get(), 0, length, nullptr);
    const auto embedded = ref(atspi_accessible_get_hypertext_iface(node));
    int next = 0;
    for (const QChar character : plain(raw)) {
        if (result.size() >= longest)
            return;
        if (character != QChar::ObjectReplacementCharacter) {
            result += character;
            continue;
        }
        const auto link = embedded ? ref(atspi_hypertext_get_link(embedded.get(), next++, nullptr)) : ref<AtspiHyperlink>(nullptr);
        const auto child = link ? ref(atspi_hyperlink_get_object(link.get(), 0, nullptr)) : ref<AtspiAccessible>(nullptr);
        const auto role = child ? atspi_accessible_get_role(child.get(), nullptr) : ATSPI_ROLE_INVALID;
        if (role == ATSPI_ROLE_INVALID || role == ATSPI_ROLE_ENTRY || role == ATSPI_ROLE_PASSWORD_TEXT)
            continue;
        const auto edge = inlined(role) ? QString{} : QStringLiteral("\n");
        result += edge;
        gather(child.get(), depth + 1, deadline, longest, result);
        result += edge;
    }
}

QString compact(const QString &text) {
    QString result;
    for (const QChar c : text)
        if (!c.isSpace() && c != QChar(0x200B) && c != QChar(0xFEFF))
            result.append(c);
    return result;
}
}

AtspiAccessible *WebField::focused(AtspiAccessible *window, bool *known) {
    if (known)
        *known = false;
    const auto collection = ref(atspi_accessible_get_collection_iface(window));
    if (!collection)
        return nullptr;
    GArray *wanted = g_array_new(FALSE, FALSE, sizeof(AtspiStateType));
    const AtspiStateType state = ATSPI_STATE_FOCUSED;
    g_array_append_val(wanted, state);
    const auto states = ref(atspi_state_set_new(wanted));
    g_array_unref(wanted);
    GHashTable *attributes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    GArray *roles = g_array_new(FALSE, FALSE, sizeof(AtspiRole));
    GArray *interfaces = g_array_new(TRUE, TRUE, sizeof(gchar *));
    // Chromium matches nothing when an empty condition uses ANY.
    const auto rule = ref(atspi_match_rule_new(states.get(), ATSPI_Collection_MATCH_ALL, attributes, ATSPI_Collection_MATCH_ALL,
        roles, ATSPI_Collection_MATCH_ALL, interfaces, ATSPI_Collection_MATCH_ALL, FALSE));
    g_hash_table_unref(attributes);
    g_array_unref(roles);
    g_array_unref(interfaces);
    GError *error = nullptr;
    GArray *matches = atspi_collection_get_matches(collection.get(), rule.get(), ATSPI_Collection_SORT_ORDER_CANONICAL,
                                                   8, TRUE, &error);
    const bool answered = !error && matches;
    g_clear_error(&error);
    if (known)
        *known = answered;
    AtspiAccessible *result = nullptr;
    for (guint i = 0; answered && i < matches->len; ++i) {
        auto *node = g_array_index(matches, AtspiAccessible *, i);
        // The page itself also reports focus, so the innermost match wins.
        g_clear_object(&result);
        result = node;
    }
    if (matches)
        g_array_unref(matches);
    return result;
}

QString WebField::text(AtspiAccessible *field) {
    int budget = 400;
    return collect(field, 0, budget);
}

QString WebField::page(AtspiAccessible *document, int longest) {
    QString result;
    gather(document, 0, QDeadlineTimer(1500), longest, result);
    static const QRegularExpression blank("[ \\t]*\\n\\s*");
    return result.replace(blank, "\n").trimmed();
}

QString WebField::beforeCaret(AtspiAccessible *field) {
    atspi_accessible_clear_cache_single(field);
    const auto readable = ref(atspi_accessible_get_text_iface(field));
    const int caret = readable ? atspi_text_get_caret_offset(readable.get(), nullptr) : -1;
    const int length = caret >= 0 ? atspi_text_get_character_count(readable.get(), nullptr) : 0;
    if (caret < 0 || length < caret)
        return {};
    g_autofree gchar *raw = atspi_text_get_text(readable.get(), 0, length, nullptr);
    const auto content = plain(raw);
    if (!content.contains(QChar::ObjectReplacementCharacter)) {
        const auto points = content.toUcs4();
        return QString::fromUcs4(reinterpret_cast<const char32_t *>(points.constData()), std::min<qsizetype>(caret, points.size()));
    }
    const int children = std::min(atspi_accessible_get_child_count(field, nullptr), 400);
    for (int i = 0; i < children; ++i) {
        const auto child = ref(atspi_accessible_get_child_at_index(field, i, nullptr));
        const auto inner = child ? ref(atspi_accessible_get_text_iface(child.get())) : ref<AtspiText>(nullptr);
        if (inner && atspi_text_get_caret_offset(inner.get(), nullptr) >= 0)
            return beforeCaret(child.get());
    }
    return {};
}

bool WebField::changed(const QString &before, const QString &after, const QString &inserted, bool replaced) {
    const auto wanted = compact(inserted);
    const auto now = compact(after);
    if (replaced)
        return now == wanted;
    return wanted.isEmpty() ? after.size() > before.size() : now.count(wanted) > compact(before).count(wanted);
}

bool WebField::insert(AtspiAccessible *field, const QString &text, bool replace,
                      const std::function<bool(const QString &, const QString &)> &press, QString *error) {
    const auto before = WebField::text(field);
    ClipboardLoan loan;
    if (!loan.take(text, error))
        return false;
    if ((replace && !press("CTRL", "a")) || !press("CTRL", "v")) {
        if (error)
            *error = QStringLiteral("The window changed. Nothing was inserted.");
        return false;
    }
    // A busy page reads the clipboard late, and would paste the user's own text if it came back too soon.
    for (int attempt = 0; attempt < 60; ++attempt) {
        QThread::msleep(50);
        if (WebField::changed(before, WebField::text(field), text, replace))
            return true;
    }
    if (error)
        *error = QStringLiteral("Text insertion could not be verified. Check the field before trying again.");
    return false;
}
