#ifndef HELPERSERVICE_H
#define HELPERSERVICE_H

#include <QDBusContext>
#include <QDBusMessage>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <functional>

#include "polkitauthorizer.h"

class AptBackend;

class HelperService : public QObject, public QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.fdebm.Helper1")

public:
    explicit HelperService(AptBackend *backend, QObject *parent = nullptr);

public slots:
    QString InstallLocalPackages(const QStringList &paths);
    QString InstallPackages(const QStringList &names);
    QString RemovePackages(const QStringList &names, bool purge);
    QString UpdateCache();
    QString Upgrade(bool distUpgrade);
    QString AutoRemove();
    bool Cancel(const QString &transaction);

signals:
    // 仅用于接口声明；实际发送走 sendSignal() 的单播路径
    void Output(const QString &transaction, const QString &text);
    void Finished(const QString &transaction, int exitCode, const QString &message);

private:
    void handleRequest(const QString &action, const QString &validationError,
                       const std::function<QString()> &startOperation);
    void handleAuthorized(const QDBusMessage &call, const QString &sender, const QString &action,
                          const std::function<QString()> &startOperation);
    void sendError(const QDBusMessage &call, const QString &name, const QString &message);
    void onBackendOutput(const QString &transaction, const QString &text);
    void onBackendFinished(const QString &transaction, int exitCode, const QString &message);
    void sendSignal(const QString &member, const QVariantList &arguments, const QString &destination);
    void onNameOwnerChanged(const QString &name, const QString &oldOwner,
                            const QString &newOwner);

    AptBackend *m_backend;
    PolkitAuthorizer m_authorizer;
    QHash<QString, QString> m_destinations;
    // 正在等待 polkit 结果的调用方，仅用于阻止同一发送方重复发起授权
    QSet<QString> m_pendingSenders;
    // 已受理但仍在工作线程校验/打开本地包的调用方（授权前占用）
    QSet<QString> m_preparingSenders;
    // 在校验或等待授权期间断开的调用方；回调到达时据此放弃启动事务
    QSet<QString> m_disconnectedSenders;
};

#endif // HELPERSERVICE_H
