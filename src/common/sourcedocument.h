#ifndef SOURCEDOCUMENT_H
#define SOURCEDOCUMENT_H

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

#include "sourceformat.h"

// 将源文件解析为结构化条目，供图形界面使用表单编辑。
// 注释、未知字段与禁用状态会原样保留，保存时再序列化回源文件文本。
namespace SourceDocument
{
struct Entry
{
    // 一行式格式
    QString type = QStringLiteral("deb");
    QString options;
    QString uri;
    QString suite;
    QString components;

    // deb822 格式
    QString types;
    QString uris;
    QString suites;
    QString deb822Components;
    QString signedBy;
    QString enabled;

    // 注释与未知字段（保持原顺序输出）
    QStringList leadingComments;
    QStringList inlineComments;
    QList<QPair<QString, QString>> extraFields;
};

struct Document
{
    SourceFormat::Format format = SourceFormat::Format::Unknown;
    QList<Entry> entries;
    QStringList trailingComments;
};

Entry makeEntry(SourceFormat::Format format);

// 解析失败时返回 false，error 描述具体行号。空文件与纯注释文件是合法的。
bool parse(const QString &file, const QString &content, Document *document, QString *error);

// 按文档格式生成源文件文本；不执行语法校验，调用方应另行校验。
QString serialize(const Document &document);

// 供条目下拉框显示的简短描述。
QString entryLabel(const Document &document, int index);
}

#endif // SOURCEDOCUMENT_H
