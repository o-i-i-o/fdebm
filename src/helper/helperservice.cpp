#include "helperservice.h"
#include "aptbackend.h"
#include "localpackages.h"
#include "packageargs.h"
#include "programpaths.h"
#include "sourcefiles.h"
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QProcess>
#include <QProcessEnvironment>
#include <QtConcurrent>
#include <memory>

namespace
{
const char kErrorBusy[] = "org.fdebm.Helper1.Error.Busy";
const char kErrorNotAuthorized[] = "org.fdebm.Helper1.Error.NotAuthorized";
const char kErrorInvalidArgument[] = "org.fdebm.Helper1.Error.InvalidArgument";

// 授权前校验会打开最多 200 个 fd；限制全局并发，避免任意本地用户耗尽助手资源
const int kMaxPreparingRequests = 8;
// polkit 对话框同样可能被大量不同连接堆叠，限制全局待授权数量
const int kMaxPendingAuthorizations = 8;

// 工作线程的校验结果；packages 持有授权前打开的 fd，跨线程传递只共享所有权
struct LocalPackageRequestResult
{
    QString error;
    std::shared_ptr<LocalPackageSet> packages;
};

// /proc/<pid>/stat 的第 22 个字段，用于消除 PID 复用导致的身份歧义
bool readProcessStartTime(quint32 pid, quint64 *startTime)
{
    QFile file(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }

    const QByteArray data = file.readAll();
    const int closeParen = data.lastIndexOf(')');
    if (closeParen < 0 || closeParen + 2 >= data.size()) {
        return false;
    }

    // ')' 之后从第 3 个字段开始，starttime 是第 22 个字段，即这里的下标 19
    const QList<QByteArray> fields = data.mid(closeParen + 2).split(' ');
    if (fields.size() < 20) {
        return false;
    }

    bool ok = false;
    const quint64 value = fields.at(19).toULongLong(&ok);
    if (!ok) {
        return false;
    }

    *startTime = value;
    return true;
}
}

HelperService::HelperService(AptBackend *backend, const QString &sourcesBaseDir,
                             QObject *parent)
    : QObject(parent)
    , m_backend(backend)
    , m_sourcesBaseDir(sourcesBaseDir)
    , m_authorizer(this)
{
    connect(m_backend, &AptBackend::output, this, &HelperService::onBackendOutput);
    connect(m_backend, &AptBackend::finished, this, &HelperService::onBackendFinished);

    // 调用方断开后不会再有 Finished 接收者，继续执行既不可观察也无法取消；
    // 监听总线 owner 变化以便及时终止事务或放弃待授权请求。
    QDBusConnectionInterface *busInterface = QDBusConnection::systemBus().interface();
    if (busInterface) {
        connect(busInterface, &QDBusConnectionInterface::NameOwnerChanged,
                this, &HelperService::onNameOwnerChanged);
    }
}

QString HelperService::InstallLocalPackages(const QStringList &paths)
{
    if (!calledFromDBus()) {
        return QString();
    }

    const QDBusMessage call = message();
    const QString sender = call.service();

    m_disconnectedSenders.remove(sender);

    // 校验/打开 fd 发生在新请求检查与 handleAuthorized() 插入 m_pendingSenders 之间；
    // 必须在启动工作线程前预留 sender，否则同一连接可并发放大授权前资源消耗。
    if (m_backend->isBusy() || m_pendingSenders.contains(sender)
            || m_preparingSenders.contains(sender)) {
        sendErrorReply(QLatin1String(kErrorBusy), QStringLiteral("已有操作正在进行"));
        return QString();
    }
    if (m_preparingSenders.size() >= kMaxPreparingRequests) {
        sendErrorReply(QLatin1String(kErrorBusy), QStringLiteral("系统繁忙，请稍后重试"));
        return QString();
    }

    m_preparingSenders.insert(sender);

    // 校验与打开 fd 需要读磁盘，放到工作线程执行，避免未授权请求阻塞 D-Bus 主线程
    setDelayedReply(true);

    QFutureWatcher<LocalPackageRequestResult> *watcher =
            new QFutureWatcher<LocalPackageRequestResult>(this);
    connect(watcher, &QFutureWatcher<LocalPackageRequestResult>::finished, this,
            [this, watcher, call, sender]() {
        watcher->deleteLater();
        const LocalPackageRequestResult result = watcher->result();
        m_preparingSenders.remove(sender);

        // 校验期间调用方已断开：不再申请授权，result 析构时会关闭已打开的 fd
        if (m_disconnectedSenders.remove(sender)) {
            return;
        }

        // 授权前仍持有已校验的 fd（防 TOCTOU），但差异原因会暴露 root 可见的
        // 文件存在性/权限，因此只写日志，对外统一返回同一条错误
        if (!result.error.isEmpty()) {
            qWarning() << "拒绝本地安装请求:" << result.error;
            sendError(call, QLatin1String(kErrorInvalidArgument),
                      QStringLiteral("本地安装包校验失败（详情见系统日志）"));
            return;
        }

        // C++11 不支持 init-capture，先取出再按值捕获
        const std::shared_ptr<LocalPackageSet> packages = result.packages;
        handleAuthorized(call, sender, QStringLiteral("org.fdebm.helper.install"),
                         [this, packages]() {
            return m_backend->installLocalPackages(packages);
        });
    });
    watcher->setFuture(QtConcurrent::run([paths]() {
        LocalPackageRequestResult result;

        QStringList canonicalPaths;
        result.error = PackageArgs::validateLocalDebPaths(paths, &canonicalPaths);
        if (!result.error.isEmpty()) {
            return result;
        }

        // 授权前打开并持有描述符，授权结束后只从这些 fd 暂存，
        // 期间路径被替换为其他普通文件也不会改变实际内容来源
        std::shared_ptr<LocalPackageSet> packages = std::make_shared<LocalPackageSet>();
        packages->open(canonicalPaths, &result.error);
        result.packages = packages;
        return result;
    }));

    return QString();
}

QString HelperService::InstallPackages(const QStringList &names)
{
    const QString error = PackageArgs::validatePackageNames(names);
    handleRequest(QStringLiteral("org.fdebm.helper.install"), error,
                  [this, names]() {
        return m_backend->installPackages(names);
    });
    return QString();
}

QString HelperService::RemovePackages(const QStringList &names, bool purge)
{
    const QString error = PackageArgs::validatePackageNames(names);
    handleRequest(QStringLiteral("org.fdebm.helper.remove"), error,
                  [this, names, purge]() {
        return m_backend->removePackages(names, purge);
    });
    return QString();
}

QString HelperService::UpdateCache()
{
    handleRequest(QStringLiteral("org.fdebm.helper.update-cache"), QString(),
                  [this]() {
        return m_backend->updateCache();
    });
    return QString();
}

QString HelperService::Upgrade(bool distUpgrade)
{
    handleRequest(QStringLiteral("org.fdebm.helper.upgrade"), QString(),
                  [this, distUpgrade]() {
        return m_backend->upgrade(distUpgrade);
    });
    return QString();
}

QString HelperService::AutoRemove()
{
    handleRequest(QStringLiteral("org.fdebm.helper.remove"), QString(),
                  [this]() {
        return m_backend->autoRemove();
    });
    return QString();
}

bool HelperService::Authorize()
{
    if (!calledFromDBus()) {
        return false;
    }

    // Authorize 的所有路径都手动回复（含同步返回已缓存结果），
    // 必须先关闭 Qt 的自动返回值回复，避免重复回包。
    setDelayedReply(true);

    const QDBusMessage call = message();
    const QString sender = call.service();
    if (sender.isEmpty()) {
        sendError(call, QLatin1String(kErrorNotAuthorized), QStringLiteral("无法确定调用方身份"));
        return false;
    }

    m_disconnectedSenders.remove(sender);

    if (m_sessionAuthorized.contains(sender)) {
        QDBusConnection::systemBus().send(call.createReply(QVariantList{true}));
        return true;
    }

    if (m_authorizingSenders.contains(sender) || m_pendingSenders.contains(sender)
            || m_preparingSenders.contains(sender)) {
        sendError(call, QLatin1String(kErrorBusy), QStringLiteral("已有请求正在等待授权"));
        return false;
    }
    if (m_authorizingSenders.size() >= kMaxPendingAuthorizations) {
        sendError(call, QLatin1String(kErrorBusy), QStringLiteral("等待授权的请求过多，请稍后重试"));
        return false;
    }

    QDBusConnectionInterface *busInterface = QDBusConnection::systemBus().interface();
    const uint pid = busInterface ? busInterface->servicePid(sender) : 0u;
    quint64 startTime = 0;
    if (pid == 0 || !readProcessStartTime(pid, &startTime)) {
        sendError(call, QLatin1String(kErrorNotAuthorized), QStringLiteral("无法确定调用方进程身份"));
        return false;
    }

    m_authorizingSenders.insert(sender);

    m_authorizer.check(QStringLiteral("org.fdebm.helper.authorize"), pid, startTime,
                       [this, call, sender](bool authorized, const QString &error) {
        m_authorizingSenders.remove(sender);

        // 等待授权期间调用方已断开：缓存不生效
        if (m_disconnectedSenders.remove(sender)) {
            return;
        }

        if (!authorized) {
            sendError(call, QLatin1String(kErrorNotAuthorized),
                      error.isEmpty() ? QStringLiteral("未获得授权") : error);
            return;
        }

        m_sessionAuthorized.insert(sender);
        QDBusConnection::systemBus().send(call.createReply(QVariantList{true}));
    });
    return true;
}

QStringList HelperService::ListSourceFiles()
{
    if (!calledFromDBus()) {
        return QStringList();
    }

    setDelayedReply(true);
    const QDBusMessage call = message();

    QString error;
    const QStringList files = SourceFiles::list(m_sourcesBaseDir, &error);
    if (!error.isEmpty()) {
        sendError(call, QLatin1String(kErrorInvalidArgument), error);
        return QStringList();
    }

    sendReply(call, QVariantList{QVariant(files)});
    return QStringList();
}

QString HelperService::ReadSourceFile(const QString &file)
{
    if (!calledFromDBus()) {
        return QString();
    }

    setDelayedReply(true);
    const QDBusMessage call = message();
    const QString sender = call.service();

    QString normalized;
    QString error;
    if (!SourceFiles::normalizePath(file, &normalized, &error)) {
        sendError(call, QLatin1String(kErrorInvalidArgument), error);
        return QString();
    }

    // 源文件可能包含私有仓库凭据，读取内容也要求授权；文件列表仍可公开读取
    handleSourceOperation(call, sender,
                          [this, normalized](QString *operationError,
                                             QVariantList *reply) {
        QString content;
        if (!SourceFiles::read(m_sourcesBaseDir, normalized, &content, operationError)) {
            return false;
        }
        *reply = QVariantList{content};
        return true;
    });
    return QString();
}

bool HelperService::WriteSourceFile(const QString &file, const QString &content)
{
    if (!calledFromDBus()) {
        return false;
    }

    setDelayedReply(true);
    const QDBusMessage call = message();
    const QString sender = call.service();

    QString normalized;
    QString error;
    if (!SourceFiles::normalizePath(file, &normalized, &error)
            || !SourceFiles::validateContent(normalized, content, &error)) {
        sendError(call, QLatin1String(kErrorInvalidArgument), error);
        return false;
    }

    handleSourceOperation(call, sender,
                          [this, normalized, content](QString *operationError,
                                                      QVariantList *reply) {
        if (!SourceFiles::write(m_sourcesBaseDir, normalized, content, false,
                                operationError)) {
            return false;
        }
        *reply = QVariantList{true};
        return true;
    });
    return true;
}

bool HelperService::DeleteSourceFile(const QString &file)
{
    if (!calledFromDBus()) {
        return false;
    }

    setDelayedReply(true);
    const QDBusMessage call = message();
    const QString sender = call.service();

    QString normalized;
    QString error;
    if (!SourceFiles::normalizePath(file, &normalized, &error)) {
        sendError(call, QLatin1String(kErrorInvalidArgument), error);
        return false;
    }
    if (SourceFiles::isMainFile(normalized)) {
        sendError(call, QLatin1String(kErrorInvalidArgument),
                  QStringLiteral("主源文件 sources.list 不能删除，请改用禁用"));
        return false;
    }

    handleSourceOperation(call, sender,
                          [this, normalized](QString *operationError,
                                             QVariantList *reply) {
        if (!SourceFiles::remove(m_sourcesBaseDir, normalized, false, operationError)) {
            return false;
        }
        *reply = QVariantList{true};
        return true;
    });
    return true;
}

QString HelperService::SetSourceFileEnabled(const QString &file, bool enabled)
{
    if (!calledFromDBus()) {
        return QString();
    }

    setDelayedReply(true);
    const QDBusMessage call = message();
    const QString sender = call.service();

    QString normalized;
    QString error;
    if (!SourceFiles::normalizePath(file, &normalized, &error)) {
        sendError(call, QLatin1String(kErrorInvalidArgument), error);
        return QString();
    }

    handleSourceOperation(call, sender,
                          [this, normalized, enabled](QString *operationError,
                                                      QVariantList *reply) {
        QString newFile;
        if (!SourceFiles::setEnabled(m_sourcesBaseDir, normalized, enabled,
                                     &newFile, operationError)) {
            return false;
        }
        *reply = QVariantList{newFile};
        return true;
    });
    return QString();
}

QStringList HelperService::ModernizeSources()
{
    if (!calledFromDBus()) {
        return QStringList();
    }

    setDelayedReply(true);
    const QDBusMessage call = message();
    const QString sender = call.service();

    handleSourceOperation(call, sender,
                          [this](QString *operationError, QVariantList *reply) {
        const QString aptPath = ProgramPaths::findSystemExecutable(QStringLiteral("apt"));
        if (aptPath.isEmpty()) {
            *operationError = QStringLiteral("找不到系统命令 apt");
            return false;
        }

        QProcess process;
        QProcessEnvironment environment;
        environment.insert(QStringLiteral("PATH"),
                           QStringLiteral("/usr/sbin:/usr/bin:/sbin:/bin"));
        environment.insert(QStringLiteral("HOME"), QStringLiteral("/root"));
        environment.insert(QStringLiteral("LANG"), QStringLiteral("C"));
        environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        environment.insert(QStringLiteral("TERM"), QStringLiteral("dumb"));
        environment.insert(QStringLiteral("DEBIAN_FRONTEND"), QStringLiteral("noninteractive"));
        environment.insert(QStringLiteral("APT_LISTCHANGES_FRONTEND"), QStringLiteral("none"));
        process.setProcessEnvironment(environment);
        process.setWorkingDirectory(QStringLiteral("/"));
        process.setStandardInputFile(QProcess::nullDevice());

        // 与 SourceFiles 使用同一个源目录，测试环境的临时源目录也不会去改动真实 /etc/apt
        const QStringList arguments{
            QStringLiteral("-y"),
            QStringLiteral("-o"),
            QStringLiteral("Dir::Etc=%1").arg(m_sourcesBaseDir),
            QStringLiteral("modernize-sources")
        };
        process.start(aptPath, arguments);
        if (!process.waitForStarted(5000)) {
            *operationError = QStringLiteral("无法启动 apt modernize-sources：%1")
                    .arg(process.errorString());
            return false;
        }
        if (!process.waitForFinished(120000)) {
            process.kill();
            process.waitForFinished(5000);
            *operationError = QStringLiteral("apt modernize-sources 执行超时");
            return false;
        }

        const QString output = QString::fromLocal8Bit(process.readAllStandardOutput())
                + QString::fromLocal8Bit(process.readAllStandardError());
        if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
            QString detail = output.trimmed();
            if (detail.isEmpty()) {
                detail = QStringLiteral("退出码 %1").arg(process.exitCode());
            }
            *operationError = QStringLiteral("apt modernize-sources 失败：%1").arg(detail);
            return false;
        }

        // apt 输出 “- Writing <绝对路径>”，转换成相对源目录的路径返回给前端
        QStringList converted;
        const QString basePrefix = QFileInfo(m_sourcesBaseDir).absoluteFilePath()
                + QLatin1Char('/');
        for (const QString &line : output.split(QLatin1Char('\n'))) {
            const QString trimmed = line.trimmed();
            const QString marker = QStringLiteral("- Writing ");
            if (!trimmed.startsWith(marker)) {
                continue;
            }
            const QString path = trimmed.mid(marker.size()).trimmed();
            if (path.isEmpty()) {
                continue;
            }
            if (path.startsWith(basePrefix)) {
                converted.append(path.mid(basePrefix.size()));
            } else if (!path.startsWith(QLatin1Char('/'))) {
                converted.append(path);
            }
        }
        *reply = QVariantList{converted};
        return true;
    });
    return QStringList();
}

bool HelperService::Cancel(const QString &transaction)
{
    if (!calledFromDBus()) {
        return false;
    }

    if (transaction.isEmpty()) {
        sendErrorReply(QLatin1String(kErrorInvalidArgument), QStringLiteral("事务标识为空"));
        return false;
    }

    const QString owner = m_destinations.value(transaction);
    if (owner.isEmpty()) {
        sendErrorReply(QLatin1String(kErrorInvalidArgument), QStringLiteral("事务不存在或已结束"));
        return false;
    }
    // 取消只是终止自己的能力，不涉及提权，但必须限制为事务发起方
    if (owner != message().service()) {
        sendErrorReply(QLatin1String(kErrorNotAuthorized), QStringLiteral("无权取消该事务"));
        return false;
    }

    if (!m_backend->cancel(transaction)) {
        sendErrorReply(QLatin1String(kErrorInvalidArgument), QStringLiteral("事务不存在或已结束"));
        return false;
    }
    return true;
}

void HelperService::handleRequest(const QString &action, const QString &validationError,
                                  const std::function<QString()> &startOperation)
{
    if (!calledFromDBus()) {
        return;
    }

    if (!validationError.isEmpty()) {
        sendErrorReply(QLatin1String(kErrorInvalidArgument), validationError);
        return;
    }

    const QDBusMessage call = message();
    const QString sender = call.service();
    m_disconnectedSenders.remove(sender);
    setDelayedReply(true);
    handleAuthorized(call, sender, action, startOperation);
}

void HelperService::handleAuthorized(const QDBusMessage &call, const QString &sender,
                                     const QString &action,
                                     const std::function<QString()> &startOperation)
{
    if (sender.isEmpty()) {
        sendError(call, QLatin1String(kErrorNotAuthorized), QStringLiteral("无法确定调用方身份"));
        return;
    }

    const auto startAuthorizedOperation = [this, call, sender, startOperation]() {
        // 授权完成前可能已有另一个请求启动了事务
        if (m_backend->isBusy()) {
            sendError(call, QLatin1String(kErrorBusy), QStringLiteral("已有操作正在进行"));
            return;
        }

        m_backend->clearLastError();
        const QString transaction = startOperation();
        if (transaction.isEmpty()) {
            const QString backendError = m_backend->lastError();
            if (!backendError.isEmpty()) {
                sendError(call, QLatin1String(kErrorInvalidArgument), backendError);
            } else {
                sendError(call, QLatin1String(kErrorBusy), QStringLiteral("已有操作正在进行"));
            }
            return;
        }

        m_destinations.insert(transaction, sender);
        QDBusConnection::systemBus().send(call.createReply(QVariantList{transaction}));
    };

    // 启动时已完成授权：本次连接后续操作直接复用，不再触发 polkit 弹窗
    if (m_sessionAuthorized.contains(sender)) {
        startAuthorizedOperation();
        return;
    }

    // 同一调用方只保留一个待授权请求，避免重复弹窗；不同用户可并行授权，
    // 任何一个 polkit 回调丢失都不会永久阻塞其他调用方
    if (m_pendingSenders.contains(sender) || m_preparingSenders.contains(sender)
            || m_authorizingSenders.contains(sender)) {
        sendError(call, QLatin1String(kErrorBusy), QStringLiteral("已有请求正在等待授权"));
        return;
    }
    if (m_backend->isBusy()) {
        sendError(call, QLatin1String(kErrorBusy), QStringLiteral("已有操作正在进行"));
        return;
    }
    if (m_pendingSenders.size() >= kMaxPendingAuthorizations) {
        sendError(call, QLatin1String(kErrorBusy), QStringLiteral("等待授权的请求过多，请稍后重试"));
        return;
    }

    QDBusConnectionInterface *busInterface = QDBusConnection::systemBus().interface();
    const uint pid = busInterface ? busInterface->servicePid(sender) : 0u;
    quint64 startTime = 0;
    if (pid == 0 || !readProcessStartTime(pid, &startTime)) {
        sendError(call, QLatin1String(kErrorNotAuthorized), QStringLiteral("无法确定调用方进程身份"));
        return;
    }

    m_pendingSenders.insert(sender);

    m_authorizer.check(action, pid, startTime,
                       [this, call, sender, startAuthorizedOperation](bool authorized,
                                                                      const QString &error) {
        m_pendingSenders.remove(sender);

        // 等待授权期间调用方已断开：不再启动事务，startOperation 析构时关闭 fd
        if (m_disconnectedSenders.remove(sender)) {
            return;
        }

        if (!authorized) {
            sendError(call, QLatin1String(kErrorNotAuthorized),
                      error.isEmpty() ? QStringLiteral("未获得授权") : error);
            return;
        }

        startAuthorizedOperation();
    });
}

void HelperService::onNameOwnerChanged(const QString &name, const QString &oldOwner,
                                       const QString &newOwner)
{
    // 首次注册时 oldOwner 为空，无需处理
    if (oldOwner.isEmpty()) {
        return;
    }

    if (!newOwner.isEmpty()) {
        // 唯一名被新连接复用：清除之前的断连标记与旧连接的授权缓存
        m_disconnectedSenders.remove(name);
        m_sessionAuthorized.remove(name);
        return;
    }

    // 启动授权缓存只在连接存活期间有效
    m_sessionAuthorized.remove(name);

    // 调用方正在校验/等待授权：记录断连，回调到达时不再启动事务
    if (m_preparingSenders.contains(name) || m_pendingSenders.contains(name)
            || m_authorizingSenders.contains(name)) {
        m_disconnectedSenders.insert(name);
        m_preparingSenders.remove(name);
        m_pendingSenders.remove(name);
        m_authorizingSenders.remove(name);
    }

    // 已开始的事务没有接收者，继续执行既无法观察也无法取消，直接终止。
    // 无论取消是否成功都移除目标：该唯一名已失效，后续 Finished 无需再单播。
    const QStringList transactions = m_destinations.keys(name);
    for (const QString &transaction : transactions) {
        m_backend->cancel(transaction);
        m_destinations.remove(transaction);
    }
}

void HelperService::handleSourceOperation(
        const QDBusMessage &call, const QString &sender,
        const std::function<bool(QString *, QVariantList *)> &operation)
{
    if (sender.isEmpty()) {
        sendError(call, QLatin1String(kErrorNotAuthorized),
                  QStringLiteral("无法确定调用方身份"));
        return;
    }

    const auto runOperation = [this, call, operation]() {
        if (m_backend->isBusy()) {
            sendError(call, QLatin1String(kErrorBusy),
                      QStringLiteral("已有操作正在进行"));
            return;
        }

        QString error;
        QVariantList reply;
        if (!operation(&error, &reply)) {
            sendError(call, QLatin1String(kErrorInvalidArgument),
                      error.isEmpty() ? QStringLiteral("源文件操作失败") : error);
            return;
        }
        sendReply(call, reply);
    };

    if (m_sessionAuthorized.contains(sender)) {
        runOperation();
        return;
    }

    if (m_pendingSenders.contains(sender) || m_preparingSenders.contains(sender)
            || m_authorizingSenders.contains(sender)) {
        sendError(call, QLatin1String(kErrorBusy),
                  QStringLiteral("已有请求正在等待授权"));
        return;
    }
    if (m_backend->isBusy()) {
        sendError(call, QLatin1String(kErrorBusy), QStringLiteral("已有操作正在进行"));
        return;
    }
    if (m_pendingSenders.size() >= kMaxPendingAuthorizations) {
        sendError(call, QLatin1String(kErrorBusy),
                  QStringLiteral("等待授权的请求过多，请稍后重试"));
        return;
    }

    QDBusConnectionInterface *busInterface = QDBusConnection::systemBus().interface();
    const uint pid = busInterface ? busInterface->servicePid(sender) : 0u;
    quint64 startTime = 0;
    if (pid == 0 || !readProcessStartTime(pid, &startTime)) {
        sendError(call, QLatin1String(kErrorNotAuthorized),
                  QStringLiteral("无法确定调用方进程身份"));
        return;
    }

    m_pendingSenders.insert(sender);

    m_authorizer.check(QStringLiteral("org.fdebm.helper.sources"), pid, startTime,
                       [this, call, sender, runOperation](bool authorized,
                                                          const QString &error) {
        m_pendingSenders.remove(sender);

        if (m_disconnectedSenders.remove(sender)) {
            return;
        }

        if (!authorized) {
            sendError(call, QLatin1String(kErrorNotAuthorized),
                      error.isEmpty() ? QStringLiteral("未获得授权") : error);
            return;
        }

        runOperation();
    });
}

void HelperService::sendReply(const QDBusMessage &call, const QVariantList &arguments)
{
    if (!QDBusConnection::systemBus().send(call.createReply(arguments))) {
        qWarning() << "发送 D-Bus 回复失败:" << QDBusConnection::systemBus().lastError().message();
    }
}

void HelperService::sendError(const QDBusMessage &call, const QString &name, const QString &message)
{
    QDBusConnection::systemBus().send(call.createErrorReply(name, message));
}

void HelperService::onBackendOutput(const QString &transaction, const QString &text)
{
    sendSignal(QStringLiteral("Output"),
               QVariantList{transaction, text},
               m_destinations.value(transaction));
}

void HelperService::onBackendFinished(const QString &transaction, int exitCode, const QString &message)
{
    sendSignal(QStringLiteral("Finished"),
               QVariantList{transaction, exitCode, message},
               m_destinations.value(transaction));
    m_destinations.remove(transaction);
}

void HelperService::sendSignal(const QString &member, const QVariantList &arguments,
                               const QString &destination)
{
    if (destination.isEmpty()) {
        qWarning() << "跳过无接收方的信号:" << member;
        return;
    }

    QDBusMessage signal = QDBusMessage::createTargetedSignal(destination,
                                                             QStringLiteral("/org/fdebm/Helper"),
                                                             QStringLiteral("org.fdebm.Helper1"),
                                                             member);
    signal.setArguments(arguments);

    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.send(signal)) {
        qWarning() << "发送信号失败:" << member << bus.lastError().message();
    }
}
