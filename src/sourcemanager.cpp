#include "sourcemanager.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDebug>
#include <QVariant>

namespace
{
const char kService[] = "org.fdebm.Helper";
const char kPath[] = "/org/fdebm/Helper";
const char kInterface[] = "org.fdebm.Helper1";

// 列表请求不触发 polkit；读取内容与写入类请求最多等待一次身份验证
const int kReadTimeoutMs = 150000;
const int kWriteTimeoutMs = 150000;

QString friendlyError(const QString &name, const QString &message)
{
    QString detail = message.trimmed();
    if (detail.isEmpty()) {
        detail = QStringLiteral("未知错误");
    }

    if (name == QLatin1String("org.fdebm.Helper1.Error.NotAuthorized")) {
        if (detail.startsWith(QStringLiteral("未获得授权"))) {
            return detail;
        }
        return QStringLiteral("未获得授权：%1").arg(detail);
    }
    if (name == QLatin1String("org.fdebm.Helper1.Error.Busy")) {
        return QStringLiteral("已有操作正在进行，请稍后再试");
    }
    if (name == QLatin1String("org.fdebm.Helper1.Error.InvalidArgument")) {
        return QStringLiteral("参数无效：%1").arg(detail);
    }
    if (name == QLatin1String("org.freedesktop.DBus.Error.ServiceUnknown")
        || name == QLatin1String("org.freedesktop.DBus.Error.NameHasNoOwner")) {
        return QStringLiteral("包管理助手服务未运行，请检查 fdebm-helperd 是否已启动");
    }
    if (name == QLatin1String("org.freedesktop.DBus.Error.UnknownMethod")
        || name == QLatin1String("org.freedesktop.DBus.Error.UnknownInterface")
        || name == QLatin1String("org.freedesktop.DBus.Error.UnknownObject")) {
        return QStringLiteral("包管理助手版本过旧或未重新加载，请执行 "
                              "`sudo systemctl restart org.fdebm.Helper.service` 后重试");
    }
    if (name == QLatin1String("org.freedesktop.DBus.Error.NoReply")) {
        return QStringLiteral("等待助手响应超时：%1").arg(detail);
    }
    if (name == QLatin1String("org.freedesktop.DBus.Error.Disconnected")) {
        return QStringLiteral("与系统总线的连接已断开");
    }
    return detail;
}

QDBusMessage createRequest(const QString &method, const QVariantList &arguments)
{
    QDBusMessage request = QDBusMessage::createMethodCall(QLatin1String(kService),
                                                          QLatin1String(kPath),
                                                          QLatin1String(kInterface),
                                                          method);
    request.setArguments(arguments);
    return request;
}
}

SourceManager::SourceManager(QObject *parent)
    : QObject(parent)
{
}

void SourceManager::listFiles()
{
    auto *watcher = new QDBusPendingCallWatcher(
                QDBusConnection::systemBus().asyncCall(
                    createRequest(QStringLiteral("ListSourceFiles"), QVariantList()),
                    kReadTimeoutMs),
                this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher]() {
        watcher->deleteLater();
        const QDBusMessage reply = watcher->reply();
        if (reply.type() == QDBusMessage::ErrorMessage) {
            qWarning() << "读取源文件列表失败:" << reply.errorName() << reply.errorMessage();
            emit filesListed(QStringList(),
                             friendlyError(reply.errorName(), reply.errorMessage()));
            return;
        }
        emit filesListed(reply.arguments().value(0).toStringList(), QString());
    });
}

void SourceManager::readFile(const QString &file)
{
    if (file.trimmed().isEmpty()) {
        emit fileRead(file, QString(), QStringLiteral("未选择源文件"));
        return;
    }

    auto *watcher = new QDBusPendingCallWatcher(
                QDBusConnection::systemBus().asyncCall(
                    createRequest(QStringLiteral("ReadSourceFile"),
                                  QVariantList{file}),
                    kReadTimeoutMs),
                this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, file]() {
        watcher->deleteLater();
        const QDBusMessage reply = watcher->reply();
        if (reply.type() == QDBusMessage::ErrorMessage) {
            qWarning() << "读取源文件失败:" << reply.errorName() << reply.errorMessage();
            emit fileRead(file, QString(),
                          friendlyError(reply.errorName(), reply.errorMessage()));
            return;
        }
        emit fileRead(file, reply.arguments().value(0).toString(), QString());
    });
}

void SourceManager::writeFile(const QString &file, const QString &content)
{
    if (file.trimmed().isEmpty()) {
        emit fileWritten(file, false, QStringLiteral("未选择源文件"));
        return;
    }
    if (!beginMutation()) {
        emit fileWritten(file, false, QStringLiteral("已有源配置操作正在进行"));
        return;
    }

    auto *watcher = new QDBusPendingCallWatcher(
                QDBusConnection::systemBus().asyncCall(
                    createRequest(QStringLiteral("WriteSourceFile"),
                                  QVariantList{file, content}),
                    kWriteTimeoutMs),
                this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, file]() {
        watcher->deleteLater();
        endMutation();

        const QDBusMessage reply = watcher->reply();
        if (reply.type() == QDBusMessage::ErrorMessage) {
            qWarning() << "保存源文件失败:" << reply.errorName() << reply.errorMessage();
            emit fileWritten(file, false,
                             friendlyError(reply.errorName(), reply.errorMessage()));
            return;
        }

        const bool written = reply.arguments().value(0).toBool();
        emit fileWritten(file, written,
                         written ? QStringLiteral("源文件已保存")
                                 : QStringLiteral("助手未确认源文件写入"));
    });
}

void SourceManager::deleteFile(const QString &file)
{
    if (file.trimmed().isEmpty()) {
        emit fileDeleted(file, false, QStringLiteral("未选择源文件"));
        return;
    }
    if (!beginMutation()) {
        emit fileDeleted(file, false, QStringLiteral("已有源配置操作正在进行"));
        return;
    }

    auto *watcher = new QDBusPendingCallWatcher(
                QDBusConnection::systemBus().asyncCall(
                    createRequest(QStringLiteral("DeleteSourceFile"),
                                  QVariantList{file}),
                    kWriteTimeoutMs),
                this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, file]() {
        watcher->deleteLater();
        endMutation();

        const QDBusMessage reply = watcher->reply();
        if (reply.type() == QDBusMessage::ErrorMessage) {
            qWarning() << "删除源文件失败:" << reply.errorName() << reply.errorMessage();
            emit fileDeleted(file, false,
                             friendlyError(reply.errorName(), reply.errorMessage()));
            return;
        }

        const bool deleted = reply.arguments().value(0).toBool();
        emit fileDeleted(file, deleted,
                         deleted ? QStringLiteral("源文件已删除")
                                 : QStringLiteral("助手未确认源文件删除"));
    });
}

void SourceManager::setFileEnabled(const QString &file, bool enabled)
{
    if (file.trimmed().isEmpty()) {
        emit fileEnabledChanged(file, file, false, QStringLiteral("未选择源文件"));
        return;
    }
    if (!beginMutation()) {
        emit fileEnabledChanged(file, file, false,
                                QStringLiteral("已有源配置操作正在进行"));
        return;
    }

    auto *watcher = new QDBusPendingCallWatcher(
                QDBusConnection::systemBus().asyncCall(
                    createRequest(QStringLiteral("SetSourceFileEnabled"),
                                  QVariantList{file, enabled}),
                    kWriteTimeoutMs),
                this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, file, enabled]() {
        watcher->deleteLater();
        endMutation();

        const QDBusMessage reply = watcher->reply();
        if (reply.type() == QDBusMessage::ErrorMessage) {
            qWarning() << "切换源文件状态失败:" << reply.errorName() << reply.errorMessage();
            emit fileEnabledChanged(file, file, false,
                                    friendlyError(reply.errorName(), reply.errorMessage()));
            return;
        }

        const QString newFile = reply.arguments().value(0).toString();
        if (newFile.isEmpty()) {
            emit fileEnabledChanged(file, file, false,
                                    QStringLiteral("助手返回了空的源文件路径"));
            return;
        }
        emit fileEnabledChanged(file, newFile, true,
                                enabled ? QStringLiteral("源文件已启用")
                                        : QStringLiteral("源文件已禁用"));
    });
}

void SourceManager::modernizeSources()
{
    if (!beginMutation()) {
        emit sourcesModernized(QStringList(),
                               QStringLiteral("已有源配置操作正在进行"));
        return;
    }

    auto *watcher = new QDBusPendingCallWatcher(
                QDBusConnection::systemBus().asyncCall(
                    createRequest(QStringLiteral("ModernizeSources"), QVariantList()),
                    kWriteTimeoutMs),
                this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher]() {
        watcher->deleteLater();
        endMutation();

        const QDBusMessage reply = watcher->reply();
        if (reply.type() == QDBusMessage::ErrorMessage) {
            qWarning() << "转换源格式失败:" << reply.errorName() << reply.errorMessage();
            emit sourcesModernized(QStringList(),
                                   friendlyError(reply.errorName(), reply.errorMessage()));
            return;
        }
        emit sourcesModernized(reply.arguments().value(0).toStringList(), QString());
    });
}

bool SourceManager::beginMutation()
{
    if (m_mutating) {
        return false;
    }
    m_mutating = true;
    return true;
}

void SourceManager::endMutation()
{
    m_mutating = false;
}
