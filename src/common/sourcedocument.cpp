#include "sourcedocument.h"

#include <QChar>
#include <QStringList>

namespace
{
QStringList contentLines(const QString &content)
{
    QString text = content;
    if (text.startsWith(QChar(0xfeff))) {
        text.remove(0, 1);
    }
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &line : lines) {
        if (line.endsWith(QLatin1Char('\r'))) {
            line.chop(1);
        }
    }
    return lines;
}

bool splitOneLineTokens(const QString &line, QStringList *tokens, QString *error)
{
    QString current;
    bool inBrackets = false;

    for (const QChar ch : line) {
        if (ch == QLatin1Char('[')) {
            if (inBrackets) {
                *error = QStringLiteral("方括号嵌套不合法");
                return false;
            }
            // 方括号可能出现在 token 中间（如 cdrom:[label]/），不能据此拆分 token
            inBrackets = true;
            current += ch;
            continue;
        }
        if (ch == QLatin1Char(']')) {
            if (!inBrackets) {
                *error = QStringLiteral("存在未匹配的右方括号");
                return false;
            }
            inBrackets = false;
            current += ch;
            continue;
        }
        if (ch.isSpace() && !inBrackets) {
            if (!current.isEmpty()) {
                tokens->append(current);
                current.clear();
            }
            continue;
        }
        current += ch;
    }

    if (inBrackets) {
        *error = QStringLiteral("方括号未闭合");
        return false;
    }
    if (!current.isEmpty()) {
        tokens->append(current);
    }
    return true;
}

void appendBlankIfNeeded(QStringList *comments)
{
    if (!comments->isEmpty() && !comments->last().isEmpty()) {
        comments->append(QString());
    }
}

void appendValue(QString *target, const QString &value)
{
    if (value.isEmpty()) {
        return;
    }
    if (!target->isEmpty()) {
        *target += QLatin1Char(' ');
    }
    *target += value;
}

bool setKnownField(SourceDocument::Entry *entry, const QString &field, const QString &value)
{
    if (field == QLatin1String("types")) {
        appendValue(&entry->types, value);
    } else if (field == QLatin1String("uris")) {
        appendValue(&entry->uris, value);
    } else if (field == QLatin1String("suites")) {
        appendValue(&entry->suites, value);
    } else if (field == QLatin1String("components")) {
        appendValue(&entry->deb822Components, value);
    } else if (field == QLatin1String("signed-by")) {
        appendValue(&entry->signedBy, value);
    } else if (field == QLatin1String("enabled")) {
        appendValue(&entry->enabled, value);
    } else {
        return false;
    }
    return true;
}

void appendCommentLines(QStringList *lines, const QStringList &comments)
{
    for (const QString &line : comments) {
        lines->append(line);
    }
}

QString finishText(const QStringList &lines)
{
    QString text = lines.join(QLatin1Char('\n'));
    if (!text.isEmpty() && !text.endsWith(QLatin1Char('\n'))) {
        text += QLatin1Char('\n');
    }
    return text;
}

QString shortUri(const QString &uri)
{
    if (uri.size() <= 52) {
        return uri;
    }
    return uri.left(49) + QStringLiteral("...");
}
}

SourceDocument::Entry SourceDocument::makeEntry(SourceFormat::Format format)
{
    Entry entry;
    if (format == SourceFormat::Format::Deb822) {
        entry.types = QStringLiteral("deb");
    } else {
        entry.type = QStringLiteral("deb");
    }
    return entry;
}

bool SourceDocument::parse(const QString &file, const QString &content,
                           Document *document, QString *error)
{
    if (error) {
        error->clear();
    }
    document->format = SourceFormat::detect(file, content);
    if (document->format == SourceFormat::Format::Empty) {
        // 空文件/纯注释仍按扩展名对应的格式进入编辑，方便直接添加条目；
        // 界面根据条目数为 0 显示为“空”。
        document->format = SourceFormat::detect(file);
    }
    document->entries.clear();
    document->trailingComments.clear();

    const QStringList lines = contentLines(content);
    QStringList pendingComments;

    if (document->format == SourceFormat::Format::OneLine) {
        for (int i = 0; i < lines.size(); ++i) {
            const QString line = lines.at(i);
            const QString trimmed = line.trimmed();
            if (trimmed.isEmpty()) {
                appendBlankIfNeeded(&pendingComments);
                continue;
            }
            if (trimmed.startsWith(QLatin1Char('#'))) {
                pendingComments.append(line);
                continue;
            }

            QStringList tokens;
            QString tokenError;
            if (!splitOneLineTokens(line, &tokens, &tokenError)) {
                *error = QStringLiteral("第 %1 行：%2").arg(i + 1).arg(tokenError);
                return false;
            }
            if (tokens.size() < 3 || (tokens.first() != QLatin1String("deb")
                                      && tokens.first() != QLatin1String("deb-src"))) {
                *error = QStringLiteral("第 %1 行：无法解析的一行式源条目").arg(i + 1);
                return false;
            }

            Entry entry;
            entry.type = tokens.first();
            int uriIndex = 1;
            if (tokens.size() > 1 && tokens.at(1).startsWith(QLatin1Char('['))
                    && tokens.at(1).endsWith(QLatin1Char(']'))) {
                entry.options = tokens.at(1).mid(1, tokens.at(1).size() - 2).trimmed();
                uriIndex = 2;
            }
            if (uriIndex + 1 >= tokens.size()) {
                *error = QStringLiteral("第 %1 行：缺少 URI 或发行版").arg(i + 1);
                return false;
            }
            entry.uri = tokens.at(uriIndex);
            entry.suite = tokens.at(uriIndex + 1);
            QStringList components;
            for (int token = uriIndex + 2; token < tokens.size(); ++token) {
                components.append(tokens.at(token));
            }
            entry.components = components.join(QLatin1Char(' '));
            entry.leadingComments = pendingComments;
            pendingComments.clear();
            document->entries.append(entry);
        }
        document->trailingComments = pendingComments;
        return true;
    }

    if (document->format == SourceFormat::Format::Deb822) {
        Entry current;
        bool inStanza = false;
        QStringList inlineComments;
        enum LastField { None, Known, Extra } lastField = None;
        QString lastKnownField;

        const auto finishStanza = [&]() {
            if (!inStanza) {
                return;
            }
            current.inlineComments = inlineComments;
            current.leadingComments = pendingComments;
            pendingComments.clear();
            inlineComments.clear();
            document->entries.append(current);
            current = Entry();
            inStanza = false;
            lastField = None;
            lastKnownField.clear();
        };

        for (int i = 0; i < lines.size(); ++i) {
            const QString line = lines.at(i);
            const QString trimmed = line.trimmed();
            if (trimmed.isEmpty()) {
                finishStanza();
                if (!pendingComments.isEmpty()) {
                    appendBlankIfNeeded(&pendingComments);
                } else if (!document->entries.isEmpty()) {
                    // 保留条目（尤其是末尾注释块）前的空行
                    pendingComments.append(QString());
                }
                continue;
            }
            if (trimmed.startsWith(QLatin1Char('#'))) {
                if (inStanza) {
                    inlineComments.append(line);
                } else {
                    pendingComments.append(line);
                }
                lastField = None;
                continue;
            }
            if (line.startsWith(QLatin1Char(' ')) || line.startsWith(QLatin1Char('\t'))) {
                if (!inStanza || lastField == None) {
                    *error = QStringLiteral("第 %1 行：续行前缺少字段").arg(i + 1);
                    return false;
                }
                if (lastField == Extra) {
                    Entry &entry = current;
                    if (!entry.extraFields.isEmpty()) {
                        appendValue(&entry.extraFields.last().second, trimmed);
                    }
                } else {
                    setKnownField(&current, lastKnownField, trimmed);
                }
                continue;
            }

            const int colon = line.indexOf(QLatin1Char(':'));
            if (colon <= 0) {
                *error = QStringLiteral("第 %1 行：deb822 字段必须使用“字段名: 值”格式")
                        .arg(i + 1);
                return false;
            }
            if (!inStanza) {
                inStanza = true;
                current = Entry();
                inlineComments.clear();
            }

            const QString name = line.left(colon).trimmed();
            const QString value = line.mid(colon + 1).trimmed();
            const QString lower = name.toLower();
            if (setKnownField(&current, lower, value)) {
                lastField = Known;
                lastKnownField = lower;
            } else {
                current.extraFields.append(qMakePair(name, value));
                lastField = Extra;
                lastKnownField.clear();
            }
        }

        finishStanza();
        document->trailingComments = pendingComments;
        return true;
    }

    // 无法识别格式时按纯注释处理，保留全部内容
    document->trailingComments = lines;
    return true;
}

QString SourceDocument::serialize(const Document &document)
{
    QStringList lines;

    if (document.format == SourceFormat::Format::Deb822) {
        for (int i = 0; i < document.entries.size(); ++i) {
            const Entry &entry = document.entries.at(i);
            // 条目之间必须有空行；若空行已保存在 leadingComments 中则不重复添加
            if (i > 0 && (entry.leadingComments.isEmpty()
                          || !entry.leadingComments.first().isEmpty())) {
                lines.append(QString());
            }
            appendCommentLines(&lines, entry.leadingComments);
            lines.append(QStringLiteral("Types: %1").arg(entry.types));
            lines.append(QStringLiteral("URIs: %1").arg(entry.uris));
            lines.append(QStringLiteral("Suites: %1").arg(entry.suites));
            if (!entry.deb822Components.isEmpty()) {
                lines.append(QStringLiteral("Components: %1").arg(entry.deb822Components));
            }
            if (!entry.signedBy.isEmpty()) {
                lines.append(QStringLiteral("Signed-By: %1").arg(entry.signedBy));
            }
            if (!entry.enabled.isEmpty()) {
                lines.append(QStringLiteral("Enabled: %1").arg(entry.enabled));
            }
            for (const QPair<QString, QString> &field : entry.extraFields) {
                lines.append(QStringLiteral("%1: %2").arg(field.first, field.second));
            }
            appendCommentLines(&lines, entry.inlineComments);
        }
        appendCommentLines(&lines, document.trailingComments);
        return finishText(lines);
    }

    for (const Entry &entry : document.entries) {
        appendCommentLines(&lines, entry.leadingComments);
        QString line = entry.type;
        if (!entry.options.trimmed().isEmpty()) {
            line += QStringLiteral(" [%1]").arg(entry.options.trimmed());
        }
        line += QLatin1Char(' ') + entry.uri + QLatin1Char(' ') + entry.suite;
        if (!entry.components.trimmed().isEmpty()) {
            line += QLatin1Char(' ') + entry.components.trimmed();
        }
        lines.append(line);
        appendCommentLines(&lines, entry.inlineComments);
    }
    appendCommentLines(&lines, document.trailingComments);
    return finishText(lines);
}

QString SourceDocument::entryLabel(const Document &document, int index)
{
    if (index < 0 || index >= document.entries.size()) {
        return QString();
    }
    const Entry &entry = document.entries.at(index);
    const bool deb822 = document.format == SourceFormat::Format::Deb822;
    const QString type = deb822 ? entry.types : entry.type;
    const QString uri = deb822 ? entry.uris : entry.uri;

    QString label = QStringLiteral("第 %1 条").arg(index + 1);
    if (!type.isEmpty()) {
        label += QStringLiteral(" · %1").arg(type);
    }
    if (uri.isEmpty()) {
        label += QStringLiteral(" · 未填写 URI");
    } else {
        label += QStringLiteral(" · %1").arg(shortUri(uri));
    }
    return label;
}
