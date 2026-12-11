#include "sourcefiles.h"

#include "sourceformat.h"

#include <QByteArray>
#include <QFile>
#include <QStringList>
#include <algorithm>
#include <cerrno>
#include <cstring>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace
{
const int kMaxContentBytes = 1024 * 1024;
const char kDisabledSuffix[] = ".disabled";
const char kBackupSuffix[] = ".fdebm-backup";
const char kSourceDirName[] = "sources.list.d";
const char kMainFileName[] = "sources.list";

QString systemError()
{
    return QString::fromLocal8Bit(std::strerror(errno));
}

bool isAllowedSourceName(const QString &name)
{
    if (name.isEmpty() || name.size() > 200) {
        return false;
    }

    QString base = name;
    if (base.endsWith(QLatin1String(kDisabledSuffix))) {
        base.chop(int(std::strlen(kDisabledSuffix)));
    }

    if (!base.endsWith(QLatin1String(".list"))
            && !base.endsWith(QLatin1String(".sources"))) {
        return false;
    }
    if (base == QLatin1String(".list") || base == QLatin1String(".sources")
            || base.startsWith(QLatin1Char('.'))) {
        return false;
    }

    for (const QChar ch : base) {
        const ushort value = ch.unicode();
        const bool allowed = (value >= 'a' && value <= 'z')
                || (value >= 'A' && value <= 'Z')
                || (value >= '0' && value <= '9')
                || value == '.' || value == '_' || value == '-';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

bool isMainSourceName(const QString &name)
{
    return name == QLatin1String(kMainFileName)
            || name == QString::fromLatin1(kMainFileName)
                    + QString::fromLatin1(kDisabledSuffix);
}

int openCheckedDirectory(int parentFd, const QString &name, bool *missing, QString *error)
{
    if (missing) {
        *missing = false;
    }

    const QByteArray encoded = QFile::encodeName(name);
    const int fd = ::openat(parentFd, encoded.constData(),
                            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            if (missing) {
                *missing = true;
            } else {
                *error = QStringLiteral("目录 %1 不存在").arg(name);
            }
            return -1;
        }
        *error = QStringLiteral("无法打开目录 %1：%2").arg(name, systemError());
        return -1;
    }

    struct stat info;
    if (::fstat(fd, &info) != 0) {
        *error = QStringLiteral("无法检查目录 %1：%2").arg(name, systemError());
        ::close(fd);
        return -1;
    }
    if (!S_ISDIR(info.st_mode)) {
        *error = QStringLiteral("%1 不是目录").arg(name);
        ::close(fd);
        return -1;
    }
    if (info.st_uid != ::geteuid()) {
        *error = QStringLiteral("目录 %1 的所有者不正确").arg(name);
        ::close(fd);
        return -1;
    }
    if ((info.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        *error = QStringLiteral("目录 %1 允许其他用户写入，已拒绝使用").arg(name);
        ::close(fd);
        return -1;
    }
    return fd;
}

int openBaseDirectory(const QString &baseDir, QString *error)
{
    const QByteArray encoded = QFile::encodeName(baseDir);
    const int fd = ::open(encoded.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        *error = QStringLiteral("无法打开源配置目录 %1：%2").arg(baseDir, systemError());
        return -1;
    }

    struct stat info;
    if (::fstat(fd, &info) != 0) {
        *error = QStringLiteral("无法检查源配置目录 %1：%2").arg(baseDir, systemError());
        ::close(fd);
        return -1;
    }
    if (info.st_uid != ::geteuid()) {
        *error = QStringLiteral("源配置目录 %1 的所有者不正确").arg(baseDir);
        ::close(fd);
        return -1;
    }
    if ((info.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        *error = QStringLiteral("源配置目录 %1 允许其他用户写入，已拒绝使用").arg(baseDir);
        ::close(fd);
        return -1;
    }
    return fd;
}

bool splitPath(const QString &file, bool *inSourceDir, QString *name, QString *error)
{
    QString normalized;
    if (!SourceFiles::normalizePath(file, &normalized, error)) {
        return false;
    }

    if (isMainSourceName(normalized)) {
        *inSourceDir = false;
        *name = normalized;
        return true;
    }

    const QString prefix = QStringLiteral("sources.list.d/");
    *inSourceDir = true;
    *name = normalized.mid(prefix.size());
    return true;
}

int openSourceDirectory(const QString &baseDir, bool inSourceDir, QString *error)
{
    const int baseFd = openBaseDirectory(baseDir, error);
    if (baseFd < 0) {
        return -1;
    }
    if (!inSourceDir) {
        return baseFd;
    }

    const int dirFd = openCheckedDirectory(baseFd, QLatin1String(kSourceDirName), nullptr, error);
    ::close(baseFd);
    return dirFd;
}

bool readAll(int fd, QByteArray *data, QString *error)
{
    data->clear();
    char buffer[8192];
    while (true) {
        const ssize_t count = ::read(fd, buffer, sizeof(buffer));
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            *error = QStringLiteral("读取源文件失败：%1").arg(systemError());
            return false;
        }
        if (count == 0) {
            return true;
        }
        if (data->size() + count > kMaxContentBytes) {
            *error = QStringLiteral("源文件超过 %1 字节上限").arg(kMaxContentBytes);
            return false;
        }
        data->append(buffer, int(count));
    }
}

bool writeAll(int fd, const QByteArray &data, QString *error)
{
    qint64 offset = 0;
    while (offset < data.size()) {
        const ssize_t count = ::write(fd, data.constData() + offset,
                                      size_t(data.size() - offset));
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            *error = QStringLiteral("写入源文件失败：%1").arg(systemError());
            return false;
        }
        offset += count;
    }
    return true;
}

bool atomicWrite(int dirFd, const QString &name, const QByteArray &data,
                 mode_t mode, QString *error)
{
    const QByteArray encoded = QFile::encodeName(name);
    QByteArray temporary;
    int fd = -1;
    for (int attempt = 0; attempt < 20; ++attempt) {
        temporary = QStringLiteral(".fdebm-tmp-%1-%2")
                .arg(::getpid()).arg(attempt).toUtf8();
        fd = ::openat(dirFd, temporary.constData(),
                      O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0) {
            break;
        }
        if (errno != EEXIST) {
            *error = QStringLiteral("无法创建临时源文件：%1").arg(systemError());
            return false;
        }
    }
    if (fd < 0) {
        *error = QStringLiteral("无法创建临时源文件");
        return false;
    }

    bool ok = writeAll(fd, data, error);
    if (ok && ::fchmod(fd, mode) != 0) {
        *error = QStringLiteral("无法设置源文件权限：%1").arg(systemError());
        ok = false;
    }
    if (ok && ::fsync(fd) != 0) {
        *error = QStringLiteral("无法同步源文件：%1").arg(systemError());
        ok = false;
    }
    if (::close(fd) != 0 && ok) {
        *error = QStringLiteral("无法关闭临时源文件：%1").arg(systemError());
        ok = false;
    }

    if (ok && ::renameat(dirFd, temporary.constData(), dirFd, encoded.constData()) != 0) {
        *error = QStringLiteral("无法替换源文件 %1：%2").arg(name, systemError());
        ok = false;
    }
    if (!ok) {
        ::unlinkat(dirFd, temporary.constData(), 0);
        return false;
    }

    // 目录项同步失败不影响已经完成的原子替换，只记录日志由上层决定是否提示
    ::fsync(dirFd);
    return true;
}

bool makeBackup(int dirFd, const QString &name, const QString &backupName,
                QString *error)
{
    const QByteArray encoded = QFile::encodeName(name);
    const int fd = ::openat(dirFd, encoded.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            return true;
        }
        *error = QStringLiteral("无法读取原源文件 %1：%2").arg(name, systemError());
        return false;
    }

    struct stat info;
    if (::fstat(fd, &info) != 0) {
        *error = QStringLiteral("无法检查原源文件 %1：%2").arg(name, systemError());
        ::close(fd);
        return false;
    }
    if (!S_ISREG(info.st_mode)) {
        *error = QStringLiteral("源文件 %1 不是普通文件").arg(name);
        ::close(fd);
        return false;
    }

    QByteArray data;
    const bool ok = readAll(fd, &data, error);
    ::close(fd);
    if (!ok) {
        return false;
    }
    return atomicWrite(dirFd, backupName, data, 0600, error);
}

bool fileExists(int dirFd, const QString &name, bool *exists, QString *error)
{
    const QByteArray encoded = QFile::encodeName(name);
    struct stat info;
    if (::fstatat(dirFd, encoded.constData(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
        *exists = true;
        return true;
    }
    if (errno == ENOENT) {
        *exists = false;
        return true;
    }
    *error = QStringLiteral("无法检查源文件 %1：%2").arg(name, systemError());
    return false;
}
}

QStringList SourceFiles::list(const QString &baseDir, QString *error)
{
    if (error) {
        error->clear();
    }

    QStringList files;
    const int baseFd = openBaseDirectory(baseDir, error);
    if (baseFd < 0) {
        return files;
    }

    const QStringList mainCandidates{
        QString::fromLatin1(kMainFileName),
        QString::fromLatin1(kMainFileName) + QString::fromLatin1(kDisabledSuffix)
    };
    for (const QString &name : mainCandidates) {
        const QByteArray encoded = QFile::encodeName(name);
        struct stat info;
        if (::fstatat(baseFd, encoded.constData(), &info, AT_SYMLINK_NOFOLLOW) == 0
                && S_ISREG(info.st_mode)) {
            files.append(name);
        }
    }

    bool missing = false;
    const int dirFd = openCheckedDirectory(baseFd, QLatin1String(kSourceDirName),
                                           &missing, error);
    ::close(baseFd);
    if (dirFd < 0) {
        // 没有 sources.list.d 是正常情况，其他错误才上报
        if (missing) {
            error->clear();
            files.sort();
            return files;
        }
        return QStringList();
    }

    DIR *dir = ::fdopendir(dirFd);
    if (!dir) {
        *error = QStringLiteral("无法读取软件源目录：%1").arg(systemError());
        ::close(dirFd);
        return QStringList();
    }

    while (struct dirent *entry = ::readdir(dir)) {
        const QString name = QString::fromLocal8Bit(entry->d_name);
        if (!isAllowedSourceName(name)) {
            continue;
        }
        struct stat info;
        if (::fstatat(dirFd, entry->d_name, &info, AT_SYMLINK_NOFOLLOW) == 0
                && S_ISREG(info.st_mode)) {
            files.append(QStringLiteral("sources.list.d/") + name);
        }
    }
    ::closedir(dir);

    files.sort();
    return files;
}

bool SourceFiles::normalizePath(const QString &file, QString *normalized, QString *error)
{
    if (error) {
        error->clear();
    }
    if (normalized) {
        normalized->clear();
    }

    const QString value = file.trimmed();
    if (value.isEmpty()) {
        *error = QStringLiteral("源文件路径为空");
        return false;
    }
    if (isMainSourceName(value)) {
        *normalized = value;
        return true;
    }

    const QString prefix = QStringLiteral("sources.list.d/");
    if (!value.startsWith(prefix)) {
        *error = QStringLiteral("源文件路径不合法");
        return false;
    }
    const QString name = value.mid(prefix.size());
    if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))
            || name == QLatin1String(".") || name == QLatin1String("..")
            || !isAllowedSourceName(name)) {
        *error = QStringLiteral("源文件名不合法");
        return false;
    }

    *normalized = prefix + name;
    return true;
}

bool SourceFiles::validateContent(const QString &content, QString *error)
{
    if (error) {
        error->clear();
    }

    const QByteArray data = content.toUtf8();
    if (data.size() > kMaxContentBytes) {
        *error = QStringLiteral("源文件内容超过 %1 字节上限").arg(kMaxContentBytes);
        return false;
    }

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

bool SourceFiles::validateContent(const QString &file, const QString &content,
                                  QString *error)
{
    if (error) {
        error->clear();
    }
    // 先执行大小/字符校验，再按格式检查结构
    if (!validateContent(content, error)) {
        return false;
    }
    return SourceFormat::validate(file, content, error);
}

bool SourceFiles::read(const QString &baseDir, const QString &file,
                       QString *content, QString *error)
{
    if (error) {
        error->clear();
    }
    content->clear();

    bool inSourceDir = false;
    QString name;
    if (!splitPath(file, &inSourceDir, &name, error)) {
        return false;
    }

    const int dirFd = openSourceDirectory(baseDir, inSourceDir, error);
    if (dirFd < 0) {
        return false;
    }

    const QByteArray encoded = QFile::encodeName(name);
    const int fd = ::openat(dirFd, encoded.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        const int savedErrno = errno;
        ::close(dirFd);
        // 不存在的文件按空内容处理，便于新建时直接编辑
        if (savedErrno == ENOENT) {
            return true;
        }
        *error = QStringLiteral("无法打开源文件 %1：%2")
                .arg(name, QString::fromLocal8Bit(std::strerror(savedErrno)));
        return false;
    }

    struct stat info;
    if (::fstat(fd, &info) != 0) {
        *error = QStringLiteral("无法检查源文件 %1：%2").arg(name, systemError());
        ::close(fd);
        ::close(dirFd);
        return false;
    }
    if (!S_ISREG(info.st_mode)) {
        *error = QStringLiteral("源文件 %1 不是普通文件").arg(name);
        ::close(fd);
        ::close(dirFd);
        return false;
    }

    QByteArray data;
    const bool ok = readAll(fd, &data, error);
    ::close(fd);
    ::close(dirFd);
    if (!ok) {
        return false;
    }

    *content = QString::fromUtf8(data);
    return true;
}

bool SourceFiles::write(const QString &baseDir, const QString &file,
                        const QString &content, bool dryRun, QString *error)
{
    if (error) {
        error->clear();
    }

    QString normalized;
    if (!normalizePath(file, &normalized, error)) {
        return false;
    }
    if (!validateContent(normalized, content, error)) {
        return false;
    }
    if (dryRun) {
        return true;
    }

    bool inSourceDir = false;
    QString name;
    if (!splitPath(normalized, &inSourceDir, &name, error)) {
        return false;
    }

    const int dirFd = openSourceDirectory(baseDir, inSourceDir, error);
    if (dirFd < 0) {
        return false;
    }

    const QString backupName = name + QLatin1String(kBackupSuffix);
    bool ok = makeBackup(dirFd, name, backupName, error);
    if (ok) {
        ok = atomicWrite(dirFd, name, content.toUtf8(), 0644, error);
    }
    ::close(dirFd);
    return ok;
}

bool SourceFiles::remove(const QString &baseDir, const QString &file,
                         bool dryRun, QString *error)
{
    if (error) {
        error->clear();
    }

    QString normalized;
    if (!normalizePath(file, &normalized, error)) {
        return false;
    }
    if (isMainSourceName(normalized)) {
        *error = QStringLiteral("主源文件 sources.list 不能删除，请改用禁用");
        return false;
    }
    if (dryRun) {
        return true;
    }

    bool inSourceDir = false;
    QString name;
    if (!splitPath(normalized, &inSourceDir, &name, error)) {
        return false;
    }

    const int dirFd = openSourceDirectory(baseDir, inSourceDir, error);
    if (dirFd < 0) {
        return false;
    }

    bool exists = false;
    bool ok = fileExists(dirFd, name, &exists, error);
    if (ok && !exists) {
        *error = QStringLiteral("源文件不存在");
        ok = false;
    }
    if (ok) {
        const QByteArray encoded = QFile::encodeName(name);
        struct stat info;
        if (::fstatat(dirFd, encoded.constData(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
            *error = QStringLiteral("无法检查源文件 %1：%2").arg(name, systemError());
            ok = false;
        } else if (!S_ISREG(info.st_mode)) {
            *error = QStringLiteral("源文件 %1 不是普通文件").arg(name);
            ok = false;
        }
    }

    if (ok) {
        // 删除前把文件改名为备份，保留可恢复副本
        const QString backupName = name + QLatin1String(kBackupSuffix);
        const QByteArray backup = QFile::encodeName(backupName);
        ::unlinkat(dirFd, backup.constData(), 0);
        if (::renameat(dirFd, QFile::encodeName(name).constData(),
                       dirFd, backup.constData()) != 0) {
            *error = QStringLiteral("无法删除源文件 %1：%2").arg(name, systemError());
            ok = false;
        }
    }

    ::close(dirFd);
    return ok;
}

bool SourceFiles::setEnabled(const QString &baseDir, const QString &file, bool enabled,
                             QString *newFile, QString *error)
{
    // newFile 可能与 file 指向同一对象，先复制输入再清空输出
    const QString sourceFile = file;
    if (error) {
        error->clear();
    }
    if (newFile) {
        newFile->clear();
    }

    QString normalized;
    if (!normalizePath(sourceFile, &normalized, error)) {
        return false;
    }

    const bool currentlyEnabled = !normalized.endsWith(QLatin1String(kDisabledSuffix));
    if (currentlyEnabled == enabled) {
        if (newFile) {
            *newFile = normalized;
        }
        return true;
    }

    const QString target = enabled
            ? normalized.left(normalized.size() - int(std::strlen(kDisabledSuffix)))
            : normalized + QLatin1String(kDisabledSuffix);

    QString targetNormalized;
    if (!normalizePath(target, &targetNormalized, error)) {
        return false;
    }

    bool inSourceDir = false;
    QString name;
    QString targetName;
    if (!splitPath(normalized, &inSourceDir, &name, error)
            || !splitPath(targetNormalized, &inSourceDir, &targetName, error)) {
        return false;
    }

    const int dirFd = openSourceDirectory(baseDir, inSourceDir, error);
    if (dirFd < 0) {
        return false;
    }

    bool ok = true;
    bool targetExists = false;
    if (ok) {
        ok = fileExists(dirFd, targetName, &targetExists, error);
    }
    if (ok && targetExists) {
        *error = QStringLiteral("目标源文件已存在，无法重命名");
        ok = false;
    }

    if (ok) {
        const QByteArray encoded = QFile::encodeName(name);
        struct stat info;
        if (::fstatat(dirFd, encoded.constData(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
            *error = QStringLiteral("无法检查源文件 %1：%2").arg(name, systemError());
            ok = false;
        } else if (!S_ISREG(info.st_mode)) {
            *error = QStringLiteral("源文件 %1 不是普通文件").arg(name);
            ok = false;
        }
    }

    if (ok && ::renameat(dirFd, QFile::encodeName(name).constData(),
                         dirFd, QFile::encodeName(targetName).constData()) != 0) {
        *error = QStringLiteral("无法重命名源文件 %1：%2").arg(name, systemError());
        ok = false;
    }

    ::close(dirFd);
    if (ok && newFile) {
        *newFile = targetNormalized;
    }
    return ok;
}

bool SourceFiles::isMainFile(const QString &file)
{
    QString normalized;
    QString error;
    if (!normalizePath(file, &normalized, &error)) {
        return false;
    }
    return isMainSourceName(normalized);
}
