#include <QtTest>
#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTextEdit>
#include <QTimer>

#include "mainwindow.h"
#include "operationprogressdialog.h"
#include "packagemanager.h"

namespace
{
void answerNextMessageBox(QMessageBox::StandardButton button)
{
    QTimer::singleShot(0, [button]() {
        QMessageBox *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) {
            for (QWidget *widget : QApplication::topLevelWidgets()) {
                QMessageBox *candidate = qobject_cast<QMessageBox *>(widget);
                if (candidate && candidate->isVisible()) {
                    box = candidate;
                    break;
                }
            }
        }
        if (!box) {
            return;
        }
        // 点击真实按钮，确保 QMessageBox::question 返回标准按钮值
        QAbstractButton *target = box->button(button);
        if (target) {
            target->click();
        } else {
            box->done(button);
        }
    });
}
}

class GuiTest : public QObject
{
    Q_OBJECT

private slots:
    void loadIsBackground();
    void installShowsDialogAndTypedProgress();
    void typedFinishOnlyClosesMatchingDialog();
    void canceledClosesDialogWithoutFailure();
    void concurrentSearchFinishKeepsInstallDialog();
    void stalledAndRejectedCancel();
    void windowCancelWithoutTransaction();
    void cancelConfirmationEmitsOnce();
    void closeDuringRunRequiresConfirmation();
    void finishedButtonClosesDialog();
    void checkboxMultiSelectAccumulates();
    void startupAuthorizationStatus();
    void tableHeadersFillWidth();
    void sourceAndAboutPages();

private:
    static QString statusText(MainWindow &window)
    {
        QLabel *label = window.findChild<QLabel *>(QStringLiteral("statusLabel"));
        return label ? label->text() : QString();
    }

    static bool waitForInitialLoad(MainWindow &window)
    {
        return QTest::qWaitFor([&window]() {
            const QString text = statusText(window);
            return text.startsWith(QStringLiteral("就绪 - 共加载"))
                    || text.startsWith(QStringLiteral("加载包列表失败"));
        }, 15000);
    }

    static OperationProgressDialog *findDialog(MainWindow &window)
    {
        return window.findChild<OperationProgressDialog *>();
    }

    static QPushButton *dialogButton(OperationProgressDialog *dialog)
    {
        return dialog->findChild<QPushButton *>();
    }

    static QString dialogText(OperationProgressDialog *dialog)
    {
        QTextEdit *edit = dialog->findChild<QTextEdit *>();
        return edit ? edit->toPlainText() : QString();
    }

    static QLabel *dialogLabel(OperationProgressDialog *dialog)
    {
        return dialog->findChild<QLabel *>();
    }
};

void GuiTest::loadIsBackground()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    PackageManager *manager = window.findChild<PackageManager *>();
    QVERIFY(manager);
    QProgressBar *bar = window.findChild<QProgressBar *>();
    QVERIFY(bar);

    QVERIFY(!findDialog(window));
    QVERIFY(bar->isHidden());

    emit manager->operationStarted(PackageManager::OperationType::LoadInstalled,
                                   QStringLiteral("加载中"));
    emit manager->operationProgress(PackageManager::OperationType::LoadInstalled,
                                    QStringLiteral("解析中"));
    QVERIFY(!findDialog(window));
    QVERIFY(bar->isHidden());
    QVERIFY(window.isEnabled());

    emit manager->operationFinished(PackageManager::OperationType::LoadInstalled, false,
                                    QStringLiteral("dpkg 不可用"));
    QVERIFY(!findDialog(window));
    QVERIFY(statusText(window).contains(QStringLiteral("加载包列表失败")));
}

void GuiTest::installShowsDialogAndTypedProgress()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    PackageManager *manager = window.findChild<PackageManager *>();
    QVERIFY(manager);
    QProgressBar *bar = window.findChild<QProgressBar *>();
    QVERIFY(bar);

    const QString message = QStringLiteral("正在安装 1 个软件包");
    emit manager->operationStarted(PackageManager::OperationType::InstallLocal, message);

    OperationProgressDialog *dialog = findDialog(window);
    QVERIFY(dialog);
    QVERIFY(!dialog->isHidden());
    QVERIFY(!window.isEnabled());
    QVERIFY(!bar->isHidden());
    QVERIFY(dialogLabel(dialog));
    QCOMPARE(dialogLabel(dialog)->text(), message);
    QCOMPARE(dialogButton(dialog)->text(), QStringLiteral("取消操作"));

    emit manager->operationProgress(PackageManager::OperationType::InstallLocal,
                                    QStringLiteral("正在解包"));
    QCOMPARE(dialogLabel(dialog)->text(), QStringLiteral("正在解包"));

    // 后台加载进度不应改写当前安装对话框
    emit manager->operationProgress(PackageManager::OperationType::LoadInstalled,
                                    QStringLiteral("后台刷新"));
    QCOMPARE(dialogLabel(dialog)->text(), QStringLiteral("正在解包"));
}

void GuiTest::typedFinishOnlyClosesMatchingDialog()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    PackageManager *manager = window.findChild<PackageManager *>();
    QVERIFY(manager);
    QProgressBar *bar = window.findChild<QProgressBar *>();
    QVERIFY(bar);

    emit manager->operationStarted(PackageManager::OperationType::InstallLocal,
                                   QStringLiteral("正在安装"));
    OperationProgressDialog *dialog = findDialog(window);
    QVERIFY(dialog);

    // 加载操作的结束信号不能收尾安装对话框
    emit manager->operationFinished(PackageManager::OperationType::LoadInstalled, true,
                                    QStringLiteral("加载完成"));
    QCOMPARE(dialogButton(dialog)->text(), QStringLiteral("取消操作"));
    QVERIFY(!window.isEnabled());
    QVERIFY(!bar->isHidden());

    emit manager->operationFinished(PackageManager::OperationType::InstallLocal, false,
                                    QStringLiteral("安装失败原因"));
    QCOMPARE(dialogButton(dialog)->text(), QStringLiteral("关闭"));
    QVERIFY(window.isEnabled());
    QVERIFY(bar->isHidden());
    QVERIFY(dialogText(dialog).contains(QStringLiteral("安装失败原因")));
    QVERIFY(statusText(window).contains(QStringLiteral("操作失败: 安装失败原因")));
}

void GuiTest::canceledClosesDialogWithoutFailure()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    PackageManager *manager = window.findChild<PackageManager *>();
    QVERIFY(manager);

    emit manager->operationStarted(PackageManager::OperationType::InstallLocal,
                                   QStringLiteral("正在安装"));
    OperationProgressDialog *dialog = findDialog(window);
    QVERIFY(dialog);

    emit manager->operationCanceled(PackageManager::OperationType::InstallLocal,
                                    QStringLiteral("操作已取消"));
    QCOMPARE(dialogButton(dialog)->text(), QStringLiteral("关闭"));
    QVERIFY(window.isEnabled());
    QVERIFY(dialogText(dialog).contains(QStringLiteral("操作已取消")));
    QVERIFY(statusText(window).contains(QStringLiteral("操作已取消")));
    QVERIFY(!statusText(window).contains(QStringLiteral("操作失败")));
}

void GuiTest::concurrentSearchFinishKeepsInstallDialog()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    PackageManager *manager = window.findChild<PackageManager *>();
    QVERIFY(manager);

    // 先启动在线搜索，再启动安装：安装成为前台操作后，搜索完成不得关闭安装对话框
    emit manager->operationStarted(PackageManager::OperationType::SearchOnline,
                                   QStringLiteral("正在搜索"));
    emit manager->operationStarted(PackageManager::OperationType::InstallLocal,
                                   QStringLiteral("正在安装"));
    OperationProgressDialog *dialog = findDialog(window);
    QVERIFY(dialog);
    QCOMPARE(dialogButton(dialog)->text(), QStringLiteral("取消操作"));

    emit manager->operationFinished(PackageManager::OperationType::SearchOnline, true,
                                    QStringLiteral("找到 0 个匹配的包"));
    QVERIFY(window.isEnabled() == false);
    QVERIFY(dialogButton(dialog)->text() == QStringLiteral("取消操作"));

    emit manager->operationFinished(PackageManager::OperationType::InstallLocal, true,
                                    QStringLiteral("安装完成"));
    QCOMPARE(dialogButton(dialog)->text(), QStringLiteral("关闭"));
    QVERIFY(window.isEnabled());
}

void GuiTest::stalledAndRejectedCancel()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    PackageManager *manager = window.findChild<PackageManager *>();
    QVERIFY(manager);

    emit manager->operationStarted(PackageManager::OperationType::InstallLocal,
                                   QStringLiteral("正在安装"));
    OperationProgressDialog *dialog = findDialog(window);
    QVERIFY(dialog);

    emit manager->operationStalled(PackageManager::OperationType::InstallLocal);
    QVERIFY(dialogText(dialog).contains(QStringLiteral("长时间没有输出")));

    emit manager->cancelRejected(QStringLiteral("没有正在进行的操作"));
    QVERIFY(dialogText(dialog).contains(QStringLiteral("取消失败: 没有正在进行的操作")));
    QCOMPARE(dialogButton(dialog)->text(), QStringLiteral("取消操作"));
    QVERIFY(dialogButton(dialog)->isEnabled());
    QVERIFY(statusText(window).contains(QStringLiteral("取消失败")));
}

void GuiTest::windowCancelWithoutTransaction()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    PackageManager *manager = window.findChild<PackageManager *>();
    QVERIFY(manager);

    emit manager->operationStarted(PackageManager::OperationType::InstallLocal,
                                   QStringLiteral("正在安装"));
    OperationProgressDialog *dialog = findDialog(window);
    QVERIFY(dialog);

    answerNextMessageBox(QMessageBox::Yes);
    dialogButton(dialog)->click();

    // 没有活动事务时助手会立即拒绝取消，对话框应恢复可再次取消
    QTRY_VERIFY(statusText(window).contains(QStringLiteral("取消失败")));
    QVERIFY(dialogText(dialog).contains(QStringLiteral("取消失败")));
    QCOMPARE(dialogButton(dialog)->text(), QStringLiteral("取消操作"));
    QVERIFY(dialogButton(dialog)->isEnabled());
}

void GuiTest::cancelConfirmationEmitsOnce()
{
    OperationProgressDialog dialog;
    dialog.show();
    QSignalSpy spy(&dialog, &OperationProgressDialog::cancelRequested);

    answerNextMessageBox(QMessageBox::Yes);
    dialog.requestCancel();
    QTRY_COMPARE(spy.count(), 1);
    QCOMPARE(dialogButton(&dialog)->text(), QStringLiteral("正在取消..."));
    QVERIFY(!dialogButton(&dialog)->isEnabled());

    // 取消进行中再次请求不应重复发信号
    dialog.requestCancel();
    QCOMPARE(spy.count(), 1);

    dialog.cancelFailed(QStringLiteral("被拒绝"));
    QCOMPARE(dialogButton(&dialog)->text(), QStringLiteral("取消操作"));
    QVERIFY(dialogButton(&dialog)->isEnabled());
    QVERIFY(dialogText(&dialog).contains(QStringLiteral("取消失败: 被拒绝")));
}

void GuiTest::closeDuringRunRequiresConfirmation()
{
    OperationProgressDialog dialog;
    dialog.show();
    QSignalSpy spy(&dialog, &OperationProgressDialog::cancelRequested);

    answerNextMessageBox(QMessageBox::No);
    dialog.close();
    QCOMPARE(spy.count(), 0);
    QVERIFY(!dialog.isHidden());

    answerNextMessageBox(QMessageBox::Yes);
    dialog.close();
    QTRY_COMPARE(spy.count(), 1);
    QVERIFY(!dialog.isHidden());

    dialog.setFinished(true, QStringLiteral("操作完成"));
    dialog.close();
    QVERIFY(dialog.isHidden());
}

void GuiTest::finishedButtonClosesDialog()
{
    OperationProgressDialog dialog;
    dialog.show();
    dialog.setFinished(true, QStringLiteral("操作完成"));

    QPushButton *button = dialogButton(&dialog);
    QCOMPARE(button->text(), QStringLiteral("关闭"));
    button->click();
    QVERIFY(dialog.isHidden());
}

void GuiTest::checkboxMultiSelectAccumulates()
{
    MainWindow window;
    window.show();
    QVERIFY(waitForInitialLoad(window));

    QTableWidget *localTable = window.findChild<QTableWidget *>(QStringLiteral("packageTable"));
    QVERIFY(localTable);

    // 不依赖机器上实际安装的包数量，构造两行固定数据验证多选行为
    localTable->setSortingEnabled(false);
    localTable->setRowCount(0);
    for (int row = 0; row < 2; ++row) {
        localTable->insertRow(row);
        QTableWidgetItem *checkItem = new QTableWidgetItem();
        checkItem->setFlags(checkItem->flags() | Qt::ItemIsUserCheckable);
        checkItem->setCheckState(Qt::Unchecked);
        localTable->setItem(row, 0, checkItem);
        localTable->setItem(row, 1,
                            new QTableWidgetItem(QStringLiteral("pkg%1").arg(row)));
        for (int column = 2; column < localTable->columnCount(); ++column) {
            localTable->setItem(row, column,
                                new QTableWidgetItem(QStringLiteral("value%1").arg(row)));
        }
    }
    localTable->resizeColumnsToContents();

    const auto clickCheckbox = [localTable](int row) {
        const QRect rect = localTable->visualItemRect(localTable->item(row, 0));
        QTest::mouseClick(localTable->viewport(), Qt::LeftButton, Qt::NoModifier,
                          rect.center());
        QTest::qWait(10);
    };
    const auto isChecked = [localTable](int row) {
        return localTable->item(row, 0)->checkState() == Qt::Checked;
    };

    clickCheckbox(0);
    QVERIFY(isChecked(0));

    // 勾选第二行不能把第一行的勾选状态清掉
    clickCheckbox(1);
    QVERIFY(isChecked(0));
    QVERIFY(isChecked(1));

    // 再点第一行只取消第一行
    clickCheckbox(0);
    QVERIFY(!isChecked(0));
    QVERIFY(isChecked(1));
}

void GuiTest::startupAuthorizationStatus()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    PackageManager *manager = window.findChild<PackageManager *>();
    QVERIFY(manager);

    emit manager->authorizationFinished(true, QStringLiteral("已获得系统授权"));
    QVERIFY(statusText(window).contains(QStringLiteral("后续操作将直接执行")));

    emit manager->authorizationFinished(
                false, QStringLiteral("未获得授权：用户取消或未通过身份验证"));
    QVERIFY(statusText(window).contains(QStringLiteral("执行特权操作时将再次请求授权")));
}

void GuiTest::tableHeadersFillWidth()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    // 表格为空时，末列仍为拉伸模式，标题行才能铺满可用宽度
    QTableWidget *localTable =
            window.findChild<QTableWidget *>(QStringLiteral("packageTable"));
    QVERIFY(localTable);
    QCOMPARE(localTable->horizontalHeader()->sectionResizeMode(3), QHeaderView::Stretch);

    QTableWidget *onlineTable =
            window.findChild<QTableWidget *>(QStringLiteral("onlinePackageTable"));
    QVERIFY(onlineTable);
    QCOMPARE(onlineTable->horizontalHeader()->sectionResizeMode(4), QHeaderView::Stretch);
}

void GuiTest::sourceAndAboutPages()
{
    MainWindow window;
    QVERIFY(waitForInitialLoad(window));

    QTabWidget *tabs = window.findChild<QTabWidget *>();
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 4);
    QCOMPARE(tabs->tabText(2), QStringLiteral("源配置"));
    QCOMPARE(tabs->tabText(3), QStringLiteral("关于"));

    QTableWidget *sourceTable = window.findChild<QTableWidget *>(QStringLiteral("sourceTable"));
    QVERIFY(sourceTable);
    QCOMPARE(sourceTable->columnCount(), 3);
    QCOMPARE(sourceTable->horizontalHeaderItem(1)->text(), QStringLiteral("格式"));
    QCOMPARE(sourceTable->horizontalHeaderItem(2)->text(), QStringLiteral("状态"));

    // 展示区使用结构化表单，不再直接编辑源文本
    QVERIFY(!window.findChild<QPlainTextEdit *>(QStringLiteral("sourceEdit")));
    QComboBox *entryCombo = window.findChild<QComboBox *>(QStringLiteral("sourceEntryCombo"));
    QVERIFY(entryCombo);
    QStackedWidget *formStack = window.findChild<QStackedWidget *>(QStringLiteral("sourceFormStack"));
    QVERIFY(formStack);
    QCOMPARE(formStack->count(), 2);
    QLineEdit *oneLineUri = window.findChild<QLineEdit *>(QStringLiteral("sourceOneLineUriEdit"));
    QVERIFY(oneLineUri);
    QLineEdit *deb822Uris = window.findChild<QLineEdit *>(QStringLiteral("sourceDeb822UrisEdit"));
    QVERIFY(deb822Uris);
    QComboBox *oneLineType = window.findChild<QComboBox *>(QStringLiteral("sourceOneLineTypeCombo"));
    QVERIFY(oneLineType);
    QComboBox *deb822Types = window.findChild<QComboBox *>(QStringLiteral("sourceDeb822TypesCombo"));
    QVERIFY(deb822Types);
    QTableWidget *extraFields = window.findChild<QTableWidget *>(QStringLiteral("sourceDeb822ExtraTable"));
    QVERIFY(extraFields);
    QVERIFY(window.findChild<QPushButton *>(QStringLiteral("sourceAddEntryButton")));
    QVERIFY(window.findChild<QPushButton *>(QStringLiteral("sourceRemoveEntryButton")));
    QPushButton *convertButton =
            window.findChild<QPushButton *>(QStringLiteral("sourceConvertButton"));
    QVERIFY(convertButton);
    QCOMPARE(convertButton->text(), QStringLiteral("转为 deb822"));

    QLabel *formatLabel = window.findChild<QLabel *>(QStringLiteral("sourceFormatLabel"));
    QVERIFY(formatLabel);
    QLabel *fileCountLabel = window.findChild<QLabel *>(QStringLiteral("sourceFileCountLabel"));
    QVERIFY(fileCountLabel);
    QGroupBox *versionGroup = window.findChild<QGroupBox *>(QStringLiteral("aboutVersionGroup"));
    QVERIFY(versionGroup);

    QPushButton *newButton = window.findChild<QPushButton *>(QStringLiteral("sourceNewButton"));
    QPushButton *saveButton = window.findChild<QPushButton *>(QStringLiteral("sourceSaveButton"));
    QPushButton *toggleButton = window.findChild<QPushButton *>(QStringLiteral("sourceToggleButton"));
    QPushButton *deleteButton = window.findChild<QPushButton *>(QStringLiteral("sourceDeleteButton"));
    QVERIFY(newButton);
    QVERIFY(saveButton);
    QVERIFY(toggleButton);
    QVERIFY(deleteButton);
    QVERIFY(!saveButton->isEnabled());
    QVERIFY(!toggleButton->isEnabled());
    QVERIFY(!deleteButton->isEnabled());

    tabs->setCurrentIndex(3);
    QLabel *programVersion = window.findChild<QLabel *>(QStringLiteral("programVersionLabel"));
    QVERIFY(programVersion);
    QVERIFY(programVersion->text().contains(QStringLiteral(FDEBM_VERSION)));

    QLabel *aptVersion = window.findChild<QLabel *>(QStringLiteral("aptVersionLabel"));
    QVERIFY(aptVersion);
    QVERIFY(!aptVersion->text().contains(QStringLiteral("读取中")));

    QLabel *author = window.findChild<QLabel *>(QStringLiteral("authorLabel"));
    QVERIFY(author);
    QVERIFY(author->text().contains(QStringLiteral("惊蛰")));

    QLabel *link = window.findChild<QLabel *>(QStringLiteral("projectLinkLabel"));
    QVERIFY(link);
    QVERIFY(link->text().contains(QStringLiteral("github.com/o-i-i-o/fdebm")));
}

int main(int argc, char *argv[])
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    }
    QApplication app(argc, argv);
    GuiTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_gui.moc"
