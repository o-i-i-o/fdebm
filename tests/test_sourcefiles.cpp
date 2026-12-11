#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include "sourcefiles.h"
#include "sourceformat.h"
#include "sourcedocument.h"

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
    void sourceFormatPolicy();
    void sourceDocumentRoundTrip();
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

    // 空文件或仅含注释/空白的内容没有源条目，应显示为“空”而不是一行式
    QVERIFY(SourceFormat::detect(QStringLiteral("sources.list"), QString())
            == Format::Empty);
    QVERIFY(SourceFormat::detect(QStringLiteral("sources.list"),
                                 QStringLiteral("# 源已移动到 sources.list.d\n"))
            == Format::Empty);
    QVERIFY(SourceFormat::detect(QStringLiteral("sources.list.d/demo.list"),
                                 QStringLiteral("  \n\t\n")) == Format::Empty);
    QVERIFY(SourceFormat::detect(QStringLiteral("sources.list.d/demo.sources"),
                                 QStringLiteral("# 待填写\n")) == Format::Empty);
    QCOMPARE(SourceFormat::entryCount(QStringLiteral("sources.list"),
                                      QStringLiteral("# 仅注释\n")), 0);
    QCOMPARE(SourceFormat::displayName(Format::Empty), QStringLiteral("空"));

    // 有实际条目时仍按扩展名判断
    QVERIFY(SourceFormat::detect(QStringLiteral("sources.list"),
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

    // 旧式光盘源在 URI 内部使用方括号，不能按选项方括号拆分
    const QString cdrom = QStringLiteral(
                "deb cdrom:[Ubuntu 24.04 LTS _Noble Numbat_ - Release amd64]/ noble main\n");
    QVERIFY2(SourceFormat::validate(QStringLiteral("sources.list"), cdrom, &error),
             qPrintable(error));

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

void SourceFilesTest::sourceFormatPolicy()
{
    const QString modern = QStringLiteral("apt 3.3.3ubuntu0.2 (amd64)");
    const QString old = QStringLiteral("apt 1.0.9 (amd64)");
    const QString modernizeCutoff = QStringLiteral("apt 2.9.26");

    QVERIFY(SourceFormat::aptSupportsDeb822(modern));
    QVERIFY(SourceFormat::aptSupportsDeb822(QStringLiteral("apt 1.1 (amd64)")));
    QVERIFY(!SourceFormat::aptSupportsDeb822(old));
    QVERIFY(!SourceFormat::aptSupportsDeb822(QStringLiteral("apt 0.9.14.3~exp1")));
    QVERIFY(!SourceFormat::aptSupportsDeb822(QString()));
    QVERIFY(!SourceFormat::aptSupportsDeb822(QStringLiteral("无法读取 apt 版本")));

    QVERIFY(SourceFormat::aptSupportsModernizeSources(modern));
    QVERIFY(SourceFormat::aptSupportsModernizeSources(modernizeCutoff));
    QVERIFY(!SourceFormat::aptSupportsModernizeSources(QStringLiteral("apt 2.9.25")));
    QVERIFY(!SourceFormat::aptSupportsModernizeSources(old));

    const QStringList mixedFiles{
        QStringLiteral("sources.list"),
        QStringLiteral("sources.list.d/ubuntu.sources")
    };
    const QStringList oneLineFiles{
        QStringLiteral("sources.list"),
        QStringLiteral("sources.list.d/vendor.list")
    };

    QVERIFY(SourceFormat::hasDeb822Source(mixedFiles));
    QVERIFY(SourceFormat::hasDeb822Source(
                QStringList{QStringLiteral("sources.list.d/demo.sources.disabled")}));
    QVERIFY(!SourceFormat::hasDeb822Source(oneLineFiles));

    // 只有 apt 支持 deb822 且已有 .sources 时才默认使用 deb822
    QVERIFY(SourceFormat::preferredNewFileFormat(modern, mixedFiles)
            == SourceFormat::Format::Deb822);
    QVERIFY(SourceFormat::preferredNewFileFormat(modern, oneLineFiles)
            == SourceFormat::Format::OneLine);
    QVERIFY(SourceFormat::preferredNewFileFormat(old, mixedFiles)
            == SourceFormat::Format::OneLine);
    QVERIFY(SourceFormat::preferredNewFileFormat(QString(), mixedFiles)
            == SourceFormat::Format::OneLine);
}

void SourceFilesTest::sourceDocumentRoundTrip()
{
    using SourceDocument::Document;
    using SourceDocument::Entry;

    QString error;
    const QString oneLine =
            QStringLiteral("# 一行式注释\n"
                           "deb [arch=amd64 signed-by=/usr/share/keyrings/demo.gpg] "
                           "https://example.invalid/ubuntu stable main contrib\n"
                           "deb-src https://example.invalid/ubuntu stable main\n");
    Document oneLineDoc;
    QVERIFY2(SourceDocument::parse(QStringLiteral("sources.list.d/demo.list"),
                                   oneLine, &oneLineDoc, &error), qPrintable(error));
    QVERIFY(oneLineDoc.format == SourceFormat::Format::OneLine);
    QCOMPARE(oneLineDoc.entries.size(), 2);
    const Entry &first = oneLineDoc.entries.first();
    QCOMPARE(first.type, QStringLiteral("deb"));
    QCOMPARE(first.options, QStringLiteral("arch=amd64 signed-by=/usr/share/keyrings/demo.gpg"));
    QCOMPARE(first.uri, QStringLiteral("https://example.invalid/ubuntu"));
    QCOMPARE(first.suite, QStringLiteral("stable"));
    QCOMPARE(first.components, QStringLiteral("main contrib"));
    QCOMPARE(first.leadingComments, QStringList{QStringLiteral("# 一行式注释")});
    QCOMPARE(SourceDocument::serialize(oneLineDoc), oneLine);
    QVERIFY(SourceDocument::entryLabel(oneLineDoc, 0).contains(QStringLiteral("example.invalid")));

    // 光盘源的方括号属于 URI 的一部分
    const QString cdrom =
            QStringLiteral("deb cdrom:[Ubuntu 24.04 LTS _Noble Numbat_ - Release amd64]/ "
                           "noble main\n");
    Document cdromDoc;
    QVERIFY2(SourceDocument::parse(QStringLiteral("sources.list"),
                                   cdrom, &cdromDoc, &error), qPrintable(error));
    QCOMPARE(cdromDoc.entries.size(), 1);
    QCOMPARE(cdromDoc.entries.first().uri,
             QStringLiteral("cdrom:[Ubuntu 24.04 LTS _Noble Numbat_ - Release amd64]/"));
    QCOMPARE(cdromDoc.entries.first().suite, QStringLiteral("noble"));
    QCOMPARE(cdromDoc.entries.first().components, QStringLiteral("main"));
    QCOMPARE(SourceDocument::serialize(cdromDoc), cdrom);

    const QString deb822 =
            QStringLiteral("# Ubuntu 源\n"
                           "Types: deb\n"
                           "URIs: https://mirror.invalid/ubuntu\n"
                           "Suites: stable updates\n"
                           "Components: main restricted\n"
                           "Signed-By: /usr/share/keyrings/ubuntu.gpg\n"
                           "Architectures: amd64\n"
                           "\n"
                           "Types: deb-src\n"
                           "URIs: https://mirror.invalid/ubuntu\n"
                           "Suites: stable\n");
    Document deb822Doc;
    QVERIFY2(SourceDocument::parse(QStringLiteral("sources.list.d/demo.sources"),
                                   deb822, &deb822Doc, &error), qPrintable(error));
    QVERIFY(deb822Doc.format == SourceFormat::Format::Deb822);
    QCOMPARE(deb822Doc.entries.size(), 2);
    const Entry &ubuntu = deb822Doc.entries.first();
    QCOMPARE(ubuntu.types, QStringLiteral("deb"));
    QCOMPARE(ubuntu.uris, QStringLiteral("https://mirror.invalid/ubuntu"));
    QCOMPARE(ubuntu.suites, QStringLiteral("stable updates"));
    QCOMPARE(ubuntu.deb822Components, QStringLiteral("main restricted"));
    QCOMPARE(ubuntu.signedBy, QStringLiteral("/usr/share/keyrings/ubuntu.gpg"));
    QCOMPARE(ubuntu.extraFields.size(), 1);
    QCOMPARE(ubuntu.extraFields.first().first, QStringLiteral("Architectures"));
    QCOMPARE(ubuntu.extraFields.first().second, QStringLiteral("amd64"));
    QCOMPARE(SourceDocument::serialize(deb822Doc), deb822);

    // 续行合并为空格分隔的值，未知字段与注释仍然保留
    const QString continued =
            QStringLiteral("Types: deb\n"
                           "URIs: https://mirror.invalid/ubuntu\n"
                           "Suites: stable\n"
                           "Components: main\n"
                           " restricted\n");
    Document continuedDoc;
    QVERIFY2(SourceDocument::parse(QStringLiteral("sources.list.d/demo.sources"),
                                   continued, &continuedDoc, &error), qPrintable(error));
    QCOMPARE(continuedDoc.entries.first().deb822Components,
             QStringLiteral("main restricted"));
    QVERIFY(SourceDocument::serialize(continuedDoc).contains(
                QStringLiteral("Components: main restricted")));

    // 空文件与纯注释文件应解析为零条目并可原样序列化；
    // 仍按扩展名保留可编辑格式，便于直接添加条目。
    Document emptyDoc;
    QVERIFY(SourceDocument::parse(QStringLiteral("sources.list"), QString(),
                                  &emptyDoc, &error));
    QCOMPARE(emptyDoc.entries.size(), 0);
    QVERIFY(emptyDoc.format == SourceFormat::Format::OneLine);
    QCOMPARE(SourceDocument::serialize(emptyDoc), QString());

    Document commentOnlyDoc;
    const QString commentOnly = QStringLiteral("# 源已移动到 sources.list.d\n");
    QVERIFY(SourceDocument::parse(QStringLiteral("sources.list"), commentOnly,
                                  &commentOnlyDoc, &error));
    QCOMPARE(commentOnlyDoc.entries.size(), 0);
    QVERIFY(commentOnlyDoc.format == SourceFormat::Format::OneLine);
    QCOMPARE(SourceDocument::serialize(commentOnlyDoc), commentOnly);

    // 无法解析的内容给出错误，而不是静默丢弃
    Document badDoc;
    QVERIFY(!SourceDocument::parse(QStringLiteral("sources.list.d/bad.list"),
                                   QStringLiteral("deb only-uri\n"), &badDoc, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!SourceDocument::parse(QStringLiteral("sources.list.d/bad.sources"),
                                   QStringLiteral("broken line\n"), &badDoc, &error));
    QVERIFY(!error.isEmpty());

    const Entry entry = SourceDocument::makeEntry(SourceFormat::Format::Deb822);
    QCOMPARE(entry.types, QStringLiteral("deb"));
    QVERIFY(entry.uris.isEmpty());
}

QTEST_GUILESS_MAIN(SourceFilesTest)

#include "test_sourcefiles.moc"
