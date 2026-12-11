#ifndef SOURCEMANAGER_H
#define SOURCEMANAGER_H

#include <QObject>
#include <QString>
#include <QStringList>

// 通过系统总线访问助手提供的 APT 源配置接口。
// 读取类请求可以并发；写入/删除/启禁用同一时间只允许一个，避免重复授权弹窗。
class SourceManager : public QObject
{
    Q_OBJECT

public:
    explicit SourceManager(QObject *parent = nullptr);

    void listFiles();
    void readFile(const QString &file);
    void writeFile(const QString &file, const QString &content);
    void deleteFile(const QString &file);
    void setFileEnabled(const QString &file, bool enabled);
    // 调用助手执行 apt modernize-sources，把所有 .list 源转换为 deb822。
    void modernizeSources();

    bool isMutating() const { return m_mutating; }

signals:
    void filesListed(const QStringList &files, const QString &error);
    void fileRead(const QString &file, const QString &content, const QString &error);
    void fileWritten(const QString &file, bool success, const QString &message);
    void fileDeleted(const QString &file, bool success, const QString &message);
    void fileEnabledChanged(const QString &file, const QString &newFile,
                            bool success, const QString &message);
    void sourcesModernized(const QStringList &newFiles, const QString &error);

private:
    bool beginMutation();
    void endMutation();

    bool m_mutating = false;
};

#endif // SOURCEMANAGER_H
