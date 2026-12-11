#ifndef SOURCEFORMAT_H
#define SOURCEFORMAT_H

#include <QString>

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
QString summary(const QString &file, const QString &content);
int entryCount(const QString &file, const QString &content);

// 新建文件时使用的注释模板；Unknown 返回空字符串。
QString newFileTemplate(Format format);
// 编辑器上方的格式说明。
QString editHint(Format format);

// 校验一行式（deb / deb-src）与 deb822（Types/URIs/Suites）源内容。
// 只做结构性检查，不访问网络；空行与注释允许存在。
bool validate(const QString &file, const QString &content, QString *error);
bool validate(Format format, const QString &content, QString *error);
}

#endif // SOURCEFORMAT_H
