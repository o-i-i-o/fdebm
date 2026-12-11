#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include "sourcefiles.h"
#include "sourceformat.h"

namespace
{
void makeSourceDirectory(const QString &path)
{
    QDir().mkpath(path);
    // mkpath 受 umask 影响，显式设为 0755，避免组/其他用户可写被安全检查拒绝
    QFile::setPermissions(path,
                          QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                          | QFile::ReadGroup | QFile::ExeGroup
                          | QFile::ReadOther | QFile::ExeOther);
}
}

class SourceFilesTest : public QObject
{
    Q_OBJECT

private slots:
    void pathValidation();
    void readWriteAndList();
    void toggleAndDelete();
    void rejectsSymlinkAndTraversal();
    void validateContent();
    void sourceFormats();
};

void SourceFilesTest::pathValidation()
{
    QString normalized;
    QString error;

    QVERIFY(SourceFiles::normalizePath(QStringLiteral("sources.list"), &normalized, &error));
    QCOMPARE(normalized, QStringLiteral("sources.list"));
    QVERIFY(SourceFiles::normalizePath(QStringLiteral("sources.list.disabled"),
                                       &normalized, &error));
    QCOMPARE(normalized, QStringLiteral("sources.list.disabled"));
    QVERIFY(SourceFiles::normalizePath(QStringLiteral("sources.list.d/ubuntu.list"),
                                       &normalized, &error));
    QCOMPARE(normalized, QStringLiteral("sources.list.d/ubuntu.list"));
    QVERIFY(SourceFiles::normalizePath(QStringLiteral("sources.list.d/vendor.sources.disabled"),
                                       &normalized, &error));

    QVERIFY(!SourceFiles::normalizePath(QStringLiteral("../sources.list"),
                                        &normalized, &error));
    QVERIFY(!SourceFiles::normalizePath(QStringLiteral("sources.list.d/../evil.list"),
                                        &normalized, &error));
    QVERIFY(!SourceFiles::normalizePath(QStringLiteral("sources.list.d//evil.list"),
                                        &normalized, &error));
    QVERIFY(!SourceFiles::normalizePath(QStringLiteral("sources.list.d/evil.txt"),
                                        &normalized, &error));
    QVERIFY(!SourceFiles::normalizePath(QStringLiteral("sources.list.d/.hidden.list"),
                                        &normalized, &error));
    QVERIFY(!SourceFiles::normalizePath(QStringLiteral("/etc/apt/sources.list"),
                                        &normalized, &error));

    QVERIFY(SourceFiles::isMainFile(QStringLiteral("sources.list")));
    QVERIFY(SourceFiles::isMainFile(QStringLiteral("sources.list.disabled")));
    QVERIFY(!SourceFiles::isMainFile(QStringLiteral("sources.list.d/ubuntu.list")));
}

void SourceFilesTest::readWriteAndList()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    makeSourceDirectory(dir.path() + QStringLiteral("/sources.list.d"));

    QString error;
    const QString mainContent = QStringLiteral("deb http://example.invalid/ubuntu stable main\n");
    QVERIFY2(SourceFiles::write(dir.path(), QStringLiteral("sources.list"),
                                mainContent, false, &error),
             qPrintable(error));

    QString content;
    QVERIFY2(SourceFiles::read(dir.path(), QStringLiteral("sources.list"),
                               &content, &error), qPrintable(error));
    QCOMPARE(content, mainContent);

    const QString partContent = QStringLiteral("deb http://example.invalid/vendor stable main\n");
    QVERIFY2(SourceFiles::write(dir.path(), QStringLiteral("sources.list.d/vendor.list"),
                                partContent, false, &error),
             qPrintable(error));

    const QStringList files = SourceFiles::list(dir.path(), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(files.contains(QStringLiteral("sources.list")));
    QVERIFY(files.contains(QStringLiteral("sources.list.d/vendor.list")));

    // 覆盖已有文件时生成备份；备份文件不能被当作可管理的源文件列出
    QVERIFY2(SourceFiles::write(dir.path(), QStringLiteral("sources.list.d/vendor.list"),
                                partContent + QStringLiteral("# updated\n"), false, &error),
             qPrintable(error));
    QVERIFY(QFile::exists(dir.path() + QStringLiteral("/sources.list.d/vendor.list.fdebm-backup")));
    QVERIFY(!files.contains(QStringLiteral("sources.list.d/vendor.list.fdebm-backup")));

    // 读取不存在的文件返回空内容，便于新建
    QVERIFY(SourceFiles::read(dir.path(), QStringLiteral("sources.list.d/new.list"),
                              &content, &error));
    QVERIFY(content.isEmpty());
}

void SourceFilesTest::toggleAndDelete()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    makeSourceDirectory(dir.path() + QStringLiteral("/sources.list.d"));

    QString error;
    QVERIFY2(SourceFiles::write(dir.path(), QStringLiteral("sources.list.d/test.list"),
                                QStringLiteral("deb http://example.invalid stable main\n"),
                                false, &error),
             qPrintable(error));

    QString newFile;
    QVERIFY2(SourceFiles::setEnabled(dir.path(), QStringLiteral("sources.list.d/test.list"),
                                     false, &newFile, &error), qPrintable(error));
    QCOMPARE(newFile, QStringLiteral("sources.list.d/test.list.disabled"));
    QVERIFY(!QFile::exists(dir.path() + QStringLiteral("/sources.list.d/test.list")));
    QVERIFY(QFile::exists(dir.path() + QStringLiteral("/sources.list.d/test.list.disabled")));

    QVERIFY2(SourceFiles::setEnabled(dir.path(), newFile, true, &newFile, &error),
             qPrintable(error));
    QCOMPARE(newFile, QStringLiteral("sources.list.d/test.list"));

    // 主源文件只能禁用，不能删除
    QVERIFY2(SourceFiles::write(dir.path(), QStringLiteral("sources.list"),
                                QStringLiteral("deb http://example.invalid stable main\n"),
                                false, &error), qPrintable(error));
    QString ignored;
    QVERIFY(!SourceFiles::remove(dir.path(), QStringLiteral("sources.list"), false, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY2(SourceFiles::setEnabled(dir.path(), QStringLiteral("sources.list"),
                                     false, &ignored, &error), qPrintable(error));
    QCOMPARE(ignored, QStringLiteral("sources.list.disabled"));

    QVERIFY2(SourceFiles::remove(dir.path(), QStringLiteral("sources.list.d/test.list"),
                                 false, &error), qPrintable(error));
    QVERIFY(!QFile::exists(dir.path() + QStringLiteral("/sources.list.d/test.list")));
    QVERIFY(QFile::exists(dir.path()
                          + QStringLiteral("/sources.list.d/test.list.fdebm-backup")));
}

void SourceFilesTest::rejectsSymlinkAndTraversal()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    makeSourceDirectory(dir.path() + QStringLiteral("/sources.list.d"));

    const QString outside = dir.path() + QStringLiteral("/outside.list");
    {
        QFile file(outside);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("deb http://example.invalid stable main\n");
    }
    QVERIFY(QFile::link(outside,
                        dir.path() + QStringLiteral("/sources.list.d/link.list")));
    QVERIFY(QFileInfo(dir.path() + QStringLiteral("/sources.list.d/link.list")).isSymLink());

    QString error;
    QString content;
    QVERIFY(!SourceFiles::read(dir.path(), QStringLiteral("sources.list.d/link.list"),
                               &content, &error));
    QVERIFY(!error.isEmpty());

    QVERIFY(!SourceFiles::write(dir.path(), QStringLiteral("sources.list.d/link.list"),
                                QStringLiteral("deb http://evil.invalid stable main\n"),
                                false, &error));

    QVERIFY(!SourceFiles::write(dir.path(), QStringLiteral("sources.list.d/../evil.list"),
                                QStringLiteral("deb http://evil.invalid stable main\n"),
                                false, &error));
}

void SourceFilesTest::validateContent()
{
    QString error;
    QVERIFY(SourceFiles::validateContent(
                QStringLiteral("deb http://example.invalid stable main\n"), &error));
    QVERIFY(SourceFiles::validateContent(QString(), &error));

    QString withNul;
    withNul.append(QLatin1Char('a'));
    withNul.append(QChar(0));
    withNul.append(QLatin1Char('b'));
    QVERIFY(!SourceFiles::validateContent(withNul, &error));
    QVERIFY(!error.isEmpty());

    const QString tooLarge(1024 * 1024 + 1, QLatin1Char('a'));
    QVERIFY(!SourceFiles::validateContent(tooLarge, &error));

    QVERIFY(!SourceFiles::validateContent(QStringLiteral("bad\x01" "control"), &error));
}

void SourceFilesTest::sourceFormats()
{
    using SourceFormat::Format;

    // 扩展名优先：主 sources.list 固定一行式，.sources 为 deb822
    QVERIFY(SourceFormat::detect(QStringLiteral("sources.list")) == Format::OneLine);
    QVERIFY(SourceFormat::detect(QStringLiteral("sources.list.disabled")) == Format::OneLine);
    QVERIFY(SourceFormat::detect(QStringLiteral("sources.list.d/vendor.list"))
            == Format::OneLine);
    QVERIFY(SourceFormat::detect(QStringLiteral("sources.list.d/vendor.sources.disabled"))
            == Format::Deb822);

    // 扩展名未知时按内容判断
    QVERIFY(SourceFormat::detect(QStringLiteral("unknown"),
                                 QStringLiteral("Types: deb\nURIs: http://example.invalid\n"))
            == Format::Deb822);
    QVERIFY(SourceFormat::detect(QStringLiteral("unknown"),
                                 QStringLiteral("deb http://example.invalid stable main\n"))
            == Format::OneLine);

    QString error;
    const QString oneLine =
            QStringLiteral("# 注释\n"
                           "deb [arch=amd64 signed-by=/usr/share/keyrings/demo.gpg] "
                           "https://example.invalid/ubuntu stable main contrib\n"
                           "deb-src https://example.invalid/ubuntu stable main\n");
    QVERIFY2(SourceFormat::validate(QStringLiteral("sources.list.d/demo.list"),
                                    oneLine, &error), qPrintable(error));
    QVERIFY2(SourceFiles::validateContent(QStringLiteral("sources.list.d/demo.list"),
                                          oneLine, &error), qPrintable(error));

    QVERIFY(!SourceFormat::validate(QStringLiteral("sources.list.d/demo.list"),
                                    QStringLiteral("deb http://example.invalid\n"), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!SourceFormat::validate(QStringLiteral("sources.list.d/demo.list"),
                                    QStringLiteral("rpm http://example.invalid stable main\n"),
                                    &error));
    QVERIFY(!SourceFormat::validate(QStringLiteral("sources.list.d/demo.list"),
                                    QStringLiteral("deb [arch=amd64 http://example.invalid "
                                                   "stable main\n"), &error));

    const QString deb822 =
            QStringLiteral("# 示例源\n"
                           "Types: deb\n"
                           "URIs: https://example.invalid/ubuntu\n"
                           "Suites: stable\n"
                           "Components: main contrib\n"
                           "Signed-By:\n"
                           " /usr/share/keyrings/demo.gpg\n"
                           "\n"
                           "Types: deb-src\n"
                           "URIs: https://example.invalid/ubuntu\n"
                           "Suites: stable\n");
    QVERIFY2(SourceFormat::validate(QStringLiteral("sources.list.d/demo.sources"),
                                    deb822, &error), qPrintable(error));
    QVERIFY2(SourceFiles::validateContent(QStringLiteral("sources.list.d/demo.sources"),
                                          deb822, &error), qPrintable(error));
    QCOMPARE(SourceFormat::entryCount(QStringLiteral("sources.list.d/demo.sources"), deb822), 2);

    QVERIFY(!SourceFormat::validate(QStringLiteral("sources.list.d/demo.sources"),
                                    QStringLiteral("Types: deb\nURIs: https://example.invalid\n"),
                                    &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!SourceFormat::validate(QStringLiteral("sources.list.d/demo.sources"),
                                    QStringLiteral("Types deb\n"), &error));
    QVERIFY(!SourceFormat::validate(QStringLiteral("sources.list.d/demo.sources"),
                                    QStringLiteral("  continuation\n"), &error));

    // 空内容与纯注释内容允许作为新建文件模板
    QVERIFY(SourceFormat::validate(QStringLiteral("sources.list.d/demo.list"),
                                   QString(), &error));
    QVERIFY(SourceFormat::validate(QStringLiteral("sources.list.d/demo.sources"),
                                   QStringLiteral("# 待填写\n"), &error));

    QVERIFY(!SourceFormat::newFileTemplate(Format::OneLine).isEmpty());
    QVERIFY(!SourceFormat::newFileTemplate(Format::Deb822).isEmpty());
    QVERIFY(SourceFormat::editHint(Format::OneLine).contains(QStringLiteral("deb")));
    QVERIFY(SourceFormat::editHint(Format::Deb822).contains(QStringLiteral("deb822")));

    // 助手写入路径同样执行格式校验，非法内容不会落盘
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    makeSourceDirectory(dir.path() + QStringLiteral("/sources.list.d"));
    QVERIFY(!SourceFiles::write(dir.path(), QStringLiteral("sources.list.d/bad.list"),
                                QStringLiteral("not a source line\n"), false, &error));
    QVERIFY(!QFile::exists(dir.path() + QStringLiteral("/sources.list.d/bad.list")));
    QVERIFY2(SourceFiles::write(dir.path(), QStringLiteral("sources.list.d/demo.sources"),
                                deb822, false, &error), qPrintable(error));
    QString saved;
    QVERIFY2(SourceFiles::read(dir.path(), QStringLiteral("sources.list.d/demo.sources"),
                               &saved, &error), qPrintable(error));
    QCOMPARE(saved, deb822);
}

QTEST_GUILESS_MAIN(SourceFilesTest)

#include "test_sourcefiles.moc"
