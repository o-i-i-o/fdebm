#ifndef SOURCEFILES_H
#define SOURCEFILES_H

#include <QString>
#include <QStringList>

namespace SourceFiles
{
// APT 源配置固定位于 <baseDir>/sources.list 与
// <baseDir>/sources.list.d/*.list|*.sources。baseDir 默认 /etc/apt，
// 测试时可通过助手参数指向临时目录。
QStringList list(const QString &baseDir, QString *error);

// 将客户端传入的相对路径规范化为上述允许的形式
bool normalizePath(const QString &file, QString *normalized, QString *error);

// 通用内容校验：大小上限、NUL 与控制字符。
bool validateContent(const QString &content, QString *error);

// 在通用校验基础上，按文件扩展名/内容识别一行式或 deb822 格式并做结构校验。
bool validateContent(const QString &file, const QString &content, QString *error);

// 读取文件；不存在的文件返回空内容。只接受普通文件，拒绝符号链接。
bool read(const QString &baseDir, const QString &file, QString *content, QString *error);

// 原子写入并保留一份 <文件名>.fdebm-backup 备份；dryRun 时只做校验。
bool write(const QString &baseDir, const QString &file, const QString &content,
           bool dryRun, QString *error);

// 删除 sources.list.d 下的源文件并保留备份；主 sources.list 不允许删除。
bool remove(const QString &baseDir, const QString &file, bool dryRun, QString *error);

// 通过重命名为 *.disabled 启用/禁用整个文件；成功时 newFile 返回新的相对路径。
bool setEnabled(const QString &baseDir, const QString &file, bool enabled,
                QString *newFile, QString *error);

bool isMainFile(const QString &file);
}

#endif // SOURCEFILES_H
