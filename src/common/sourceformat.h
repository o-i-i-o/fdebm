#ifndef SOURCEFORMAT_H
#define SOURCEFORMAT_H

#include <QString>
#include <QStringList>

namespace SourceFormat
{
enum class Format {
    Unknown,
    OneLine,
    Deb822
};

// 根据扩展名判断格式；扩展名无法判断时可参考文件内容。
// sources.list[.disabled] 固定按一行式处理，sources.list.d 下按 .list / .sources 判断。
Format detect(const QString &file, const QString &content = QString());
QString displayName(Format format);
QString displayName(const QString &file);
int entryCount(const QString &file, const QString &content);

// apt 自 1.1 起支持 deb822（.sources）；modernize-sources 自 2.9.26 起提供。
// 传入 apt --version 的完整首行，无法识别时按“不支持”处理。
bool aptSupportsDeb822(const QString &aptVersionOutput);
bool aptSupportsModernizeSources(const QString &aptVersionOutput);
bool hasDeb822Source(const QStringList &files);

// 新建源文件的默认格式：apt 支持 deb822 且系统中已有 .sources 源时使用 deb822，
// 否则沿用一行式。两个条件都不满足时绝不擅自改用 deb822。
Format preferredNewFileFormat(const QString &aptVersionOutput,
                              const QStringList &files);

// 校验一行式（deb / deb-src）与 deb822（Types/URIs/Suites）源内容。
// 只做结构性检查，不访问网络；空行与注释允许存在。
bool validate(const QString &file, const QString &content, QString *error);
bool validate(Format format, const QString &content, QString *error);
}

#endif // SOURCEFORMAT_H
