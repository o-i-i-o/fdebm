#include "sourceformat.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringList>
#include <QChar>

namespace
{
const char kDisabledSuffix[] = ".disabled";

QString stripDisabledSuffix(QString file)
{
    if (file.endsWith(QLatin1String(kDisabledSuffix))) {
        file.chop(int(sizeof(kDisabledSuffix) - 1));
    }
    return file;
}

// 从 “apt 3.3.3ubuntu0.2 (amd64)” 之类的输出中提取数字版本并补足三段。
// 无法识别时返回空列表，调用方按不支持处理。
QList<int> parseAptVersion(const QString &aptVersionOutput)
{
    static const QRegularExpression expression(
                QStringLiteral("\\bapt\\s+(\\d+(?:\\.\\d+)*)"),
                QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = expression.match(aptVersionOutput);
    if (!match.hasMatch()) {
        return QList<int>();
    }

    QList<int> version;
    const QStringList parts = match.captured(1).split(QLatin1Char('.'));
    for (const QString &part : parts) {
        bool ok = false;
        const int value = part.toInt(&ok);
        if (!ok) {
            return QList<int>();
        }
        version.append(value);
    }
    while (version.size() < 3) {
        version.append(0);
    }
    return version;
}

bool versionAtLeast(const QList<int> &version, int major, int minor, int patch)
{
    if (version.size() < 3) {
        return false;
    }
    if (version.at(0) != major) {
        return version.at(0) > major;
    }
    if (version.at(1) != minor) {
        return version.at(1) > minor;
    }
    return version.at(2) >= patch;
}

SourceFormat::Format formatForFile(const QString &file)
{
    const QString value = stripDisabledSuffix(file.trimmed());
    // /etc/apt/sources.list 按传统一行式处理；空内容由 detect(file, content) 另行判为 Empty
    if (value == QLatin1String("sources.list")) {
        return SourceFormat::Format::OneLine;
    }
    if (value.endsWith(QLatin1String(".sources"))) {
        return SourceFormat::Format::Deb822;
    }
    if (value.endsWith(QLatin1String(".list"))) {
        return SourceFormat::Format::OneLine;
    }
    return SourceFormat::Format::Unknown;
}

QStringList contentLines(const QString &content)
{
    QString text = content;
    // 忽略 UTF-8 BOM，避免首行被误判为未知指令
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

// 空文件、纯空白或仅含注释的文件没有任何源条目，不应被当作一行式/deb822 源。
bool hasMeaningfulLines(const QString &content)
{
    for (const QString &line : contentLines(content)) {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))) {
            continue;
        }
        return true;
    }
    return false;
}

bool validateCharacters(const QString &content, QString *error)
{
    const QByteArray data = content.toUtf8();
    for (int i = 0; i < data.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(data.at(i));
        if (ch == 0) {
            *error = QStringLiteral("源文件内容包含空字符");
            return false;
        }
        if ((ch < 0x20 && ch != '\n' && ch != '\r' && ch != '\t') || ch == 0x7f) {
            *error = QStringLiteral("源文件内容包含不支持的控制字符");
            return false;
        }
    }
    return true;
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

bool validateOneLine(const QString &content, QString *error)
{
    const QStringList lines = contentLines(content);
    for (int i = 0; i < lines.size(); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }

        QStringList tokens;
        QString tokenError;
        if (!splitOneLineTokens(line, &tokens, &tokenError)) {
            *error = QStringLiteral("第 %1 行：%2").arg(i + 1).arg(tokenError);
            return false;
        }

        if (tokens.size() < 3) {
            *error = QStringLiteral("第 %1 行：一行式源至少需要源类型、URI 和发行版").arg(i + 1);
            return false;
        }
        if (tokens.first() != QLatin1String("deb")
                && tokens.first() != QLatin1String("deb-src")) {
            *error = QStringLiteral("第 %1 行：一行式源必须以 deb 或 deb-src 开头").arg(i + 1);
            return false;
        }

        const bool hasOptions = tokens.size() > 1
                && tokens.at(1).startsWith(QLatin1Char('['))
                && tokens.at(1).endsWith(QLatin1Char(']'));
        const int uriIndex = hasOptions ? 2 : 1;
        const int suiteIndex = uriIndex + 1;
        if (uriIndex >= tokens.size() || tokens.at(uriIndex).isEmpty()) {
            *error = QStringLiteral("第 %1 行：缺少 URI").arg(i + 1);
            return false;
        }
        if (suiteIndex >= tokens.size() || tokens.at(suiteIndex).isEmpty()) {
            *error = QStringLiteral("第 %1 行：缺少发行版信息").arg(i + 1);
            return false;
        }
    }
    return true;
}

bool validateDeb822(const QString &content, QString *error)
{
    const QStringList lines = contentLines(content);
    static const QStringList requiredFields{
        QStringLiteral("types"), QStringLiteral("uris"), QStringLiteral("suites")
    };
    static const QStringList requiredNames{
        QStringLiteral("Types"), QStringLiteral("URIs"), QStringLiteral("Suites")
    };

    QHash<QString, bool> hasValue;
    QString lastField;
    bool inStanza = false;
    int stanzaStart = 0;
    int stanzaNumber = 0;

    const auto finishStanza = [&]() -> bool {
        if (!inStanza) {
            return true;
        }
        for (int i = 0; i < requiredFields.size(); ++i) {
            if (!hasValue.value(requiredFields.at(i), false)) {
                *error = QStringLiteral("第 %1 段（起始第 %2 行）缺少 %3 字段")
                        .arg(stanzaNumber).arg(stanzaStart + 1)
                        .arg(requiredNames.at(i));
                return false;
            }
        }
        inStanza = false;
        hasValue.clear();
        lastField.clear();
        return true;
    };

    for (int i = 0; i < lines.size(); ++i) {
        const QString line = lines.at(i);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            if (!finishStanza()) {
                return false;
            }
            continue;
        }
        if (trimmed.startsWith(QLatin1Char('#'))) {
            continue;
        }

        // deb822 的续行以空格或制表符开头，属于上一个字段的值
        if (line.startsWith(QLatin1Char(' ')) || line.startsWith(QLatin1Char('\t'))) {
            if (!inStanza || lastField.isEmpty()) {
                *error = QStringLiteral("第 %1 行：续行前缺少字段").arg(i + 1);
                return false;
            }
            if (!trimmed.isEmpty()) {
                hasValue[lastField] = true;
            }
            continue;
        }

        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon <= 0) {
            *error = QStringLiteral("第 %1 行：deb822 字段必须使用“字段名: 值”格式")
                    .arg(i + 1);
            return false;
        }

        const QString field = line.left(colon).trimmed().toLower();
        if (field.isEmpty()) {
            *error = QStringLiteral("第 %1 行：字段名为空").arg(i + 1);
            return false;
        }
        for (const QChar ch : field) {
            const ushort value = ch.unicode();
            const bool allowed = (value >= 'a' && value <= 'z')
                    || (value >= '0' && value <= '9') || value == '-';
            if (!allowed) {
                *error = QStringLiteral("第 %1 行：字段名包含非法字符").arg(i + 1);
                return false;
            }
        }

        if (!inStanza) {
            inStanza = true;
            stanzaStart = i;
            ++stanzaNumber;
            hasValue.clear();
        }
        lastField = field;
        const QString value = line.mid(colon + 1).trimmed();
        hasValue[field] = hasValue.value(field, false) || !value.isEmpty();
    }

    return finishStanza();
}

int countOneLineEntries(const QString &content)
{
    int count = 0;
    for (const QString &line : contentLines(content)) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty() && !trimmed.startsWith(QLatin1Char('#'))) {
            ++count;
        }
    }
    return count;
}

int countDeb822Entries(const QString &content)
{
    int count = 0;
    bool inStanza = false;
    for (const QString &line : contentLines(content)) {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            inStanza = false;
            continue;
        }
        if (trimmed.startsWith(QLatin1Char('#'))) {
            continue;
        }
        if (line.startsWith(QLatin1Char(' ')) || line.startsWith(QLatin1Char('\t'))) {
            continue;
        }
        if (line.contains(QLatin1Char(':'))) {
            if (!inStanza) {
                ++count;
                inStanza = true;
            }
        }
    }
    return count;
}
}

SourceFormat::Format SourceFormat::detect(const QString &file)
{
    return formatForFile(file);
}

SourceFormat::Format SourceFormat::detect(const QString &file, const QString &content)
{
    // 新版系统的 sources.list 往往只是空文件或一段说明性注释，
    // 没有任何源条目时应显示为“空”，而不是根据扩展名误判为一行式。
    if (!hasMeaningfulLines(content)) {
        return Format::Empty;
    }

    const Format fromFile = formatForFile(file);
    if (fromFile != Format::Unknown) {
        return fromFile;
    }

    const QString lower = content.toLower();
    if (lower.contains(QStringLiteral("types:")) && lower.contains(QStringLiteral("uris:"))) {
        return Format::Deb822;
    }
    if (lower.contains(QStringLiteral("deb "))
            || lower.contains(QStringLiteral("deb-src "))) {
        return Format::OneLine;
    }
    return Format::Unknown;
}

QString SourceFormat::displayName(Format format)
{
    switch (format) {
    case Format::Empty:
        return QStringLiteral("空");
    case Format::OneLine:
        return QStringLiteral("一行式");
    case Format::Deb822:
        return QStringLiteral("deb822");
    default:
        return QStringLiteral("未知");
    }
}

QString SourceFormat::displayName(const QString &file)
{
    return displayName(detect(file));
}

int SourceFormat::entryCount(const QString &file, const QString &content)
{
    switch (detect(file, content)) {
    case Format::OneLine:
        return countOneLineEntries(content);
    case Format::Deb822:
        return countDeb822Entries(content);
    default:
        return 0;
    }
}

bool SourceFormat::aptSupportsDeb822(const QString &aptVersionOutput)
{
    // deb822 自 apt 1.1 起可用
    return versionAtLeast(parseAptVersion(aptVersionOutput), 1, 1, 0);
}

bool SourceFormat::aptSupportsModernizeSources(const QString &aptVersionOutput)
{
    // apt modernize-sources 自 2.9.26 起提供
    return versionAtLeast(parseAptVersion(aptVersionOutput), 2, 9, 26);
}

bool SourceFormat::hasDeb822Source(const QStringList &files)
{
    for (const QString &file : files) {
        if (stripDisabledSuffix(file.trimmed()).endsWith(QLatin1String(".sources"))) {
            return true;
        }
    }
    return false;
}

SourceFormat::Format SourceFormat::preferredNewFileFormat(const QString &aptVersionOutput,
                                                          const QStringList &files)
{
    // 只有 apt 确实支持 deb822，且系统已经在使用 .sources 时才跟进；
    // 避免在仍以一行式为主的系统上生成 apt 无法识别的文件。
    if (aptSupportsDeb822(aptVersionOutput) && hasDeb822Source(files)) {
        return Format::Deb822;
    }
    return Format::OneLine;
}

bool SourceFormat::validate(const QString &file, const QString &content, QString *error)
{
    if (error) {
        error->clear();
    }
    if (!validateCharacters(content, error)) {
        return false;
    }

    const Format format = detect(file, content);
    if (format == Format::Unknown || format == Format::Empty) {
        return true;
    }
    return format == Format::OneLine ? validateOneLine(content, error)
                                     : validateDeb822(content, error);
}

bool SourceFormat::validate(Format format, const QString &content, QString *error)
{
    if (error) {
        error->clear();
    }
    if (!validateCharacters(content, error)) {
        return false;
    }
    if (format == Format::OneLine) {
        return validateOneLine(content, error);
    }
    if (format == Format::Deb822) {
        return validateDeb822(content, error);
    }
    return true;
}
