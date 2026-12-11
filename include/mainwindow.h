#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QTableWidget>
#include <QPushButton>
#include <QLineEdit>
#include <QLabel>
#include <QProgressBar>
#include <QFileDialog>
#include <QMessageBox>
#include <QTabWidget>
#include <QCheckBox>
#include <QPointer>
#include <QTimer>
#include "packagemanager.h"
#include "operationprogressdialog.h"
#include "sourcedocument.h"

class SourceManager;
class QComboBox;
class QStackedWidget;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow();

    // 启动后请求一次系统授权，由助手在本次 D-Bus 连接内缓存
    void requestStartupAuthorization();

private slots:
    void refreshPackageList();
    void searchLocalPackages();
    void removeSelectedPackages();
    void installLocalPackages();
    void autoRemovePackages();
    void onOperationStarted(PackageManager::OperationType type, const QString &message);
    void onOperationProgress(PackageManager::OperationType type, const QString &message);
    void onOperationFinished(PackageManager::OperationType type, bool success, const QString &message);
    void onOperationCanceled(PackageManager::OperationType type, const QString &message);
    void onOperationStalled(PackageManager::OperationType type);
    void cancelCurrentOperation();
    void onCancelRejected(const QString &message);
    void onPackageSelectionChanged();
    void onItemChanged(QTableWidgetItem *item);
    QStringList getSelectedPackages();
    
    // 在线包管理槽函数
    void searchOnlinePackages();
    void installSelectedOnlinePackages();
    void updateAptCache();
    void upgradeSystem();
    void onOnlinePackageSelectionChanged();
    void onOnlineItemChanged(QTableWidgetItem *item);
    QStringList getSelectedOnlinePackages();
    void onTabChanged(int index);

    // APT 源配置页
    void refreshSourceFiles();
    void onSourceSelectionChanged();
    void saveSourceFile();
    void newSourceFile();
    void convertSourceFormats();
    void toggleSourceFile();
    void deleteSourceFile();
    void onSourcesModernized(const QStringList &newFiles, const QString &error);
    void onSourceFilesListed(const QStringList &files, const QString &error);
    void onSourceFileRead(const QString &file, const QString &content, const QString &error);
    void onSourceFileWritten(const QString &file, bool success, const QString &message);
    void onSourceFileDeleted(const QString &file, bool success, const QString &message);
    void onSourceFileEnabledChanged(const QString &file, const QString &newFile,
                                    bool success, const QString &message);
    void onSourceEntryChanged(int index);
    void addSourceEntry();
    void removeSourceEntry();
    void onSourceFormChanged();

private:
    void setupUI();
    void setupConnections();
    void populatePackageTable(const QList<DebPackage> &packages);
    void showStatusMessage(const QString &message, int timeout = 5000);
    // 已安装列表最终刷新完成后，用最新 currentPackages 重跑一次在线搜索
    void refreshOnlineInstalledStatus();
    void updateSourceButtons();
    void updateSourceFormatInfo();
    void updateSourceEntryCombo();
    void loadSourceEntry(int index);
    void syncSourceEntryFromWidgets();
    void setSourceFormEnabled(bool enabled);
    QString serializedSourceContent();
    QString aptVersionText();
    bool hasConvertibleSourceFile() const;
    void selectSourceFile(const QString &file);
    void loadSourceFile(const QString &file);
    void updateAboutInfo();
    QString selectedSourceFile() const;
    bool isMainSourceFile(const QString &file) const;
    
    QTabWidget *tabWidget;
    QTableWidget *packageTable;
    QLineEdit *searchEdit;
    QPushButton *searchButton;
    QPushButton *refreshButton;
    QPushButton *removeButton;
    QPushButton *batchInstallButton;
    QPushButton *autoRemoveButton;
    QCheckBox *purgeConfigCheckbox;
    QLabel *statusLabel;
    QProgressBar *progressBar;
    
    // 在线包管理组件
    QLineEdit *onlineSearchEdit;
    QPushButton *onlineSearchButton;
    QPushButton *refreshAptCacheButton;
    QPushButton *installOnlineButton;
    QPushButton *upgradeSystemButton;
    QCheckBox *distUpgradeCheckbox;
    QTableWidget *onlinePackageTable;
    QList<DebPackage> currentOnlinePackages;

    // APT 源配置页
    SourceManager *sourceManager;
    QTableWidget *sourceTable;
    QComboBox *sourceEntryCombo;
    QPushButton *sourceAddEntryButton;
    QPushButton *sourceRemoveEntryButton;
    QStackedWidget *sourceFormStack;
    QComboBox *sourceOneLineTypeCombo;
    QLineEdit *sourceOneLineOptionsEdit;
    QLineEdit *sourceOneLineUriEdit;
    QLineEdit *sourceOneLineSuiteEdit;
    QLineEdit *sourceOneLineComponentsEdit;
    QComboBox *sourceDeb822TypesCombo;
    QLineEdit *sourceDeb822UrisEdit;
    QLineEdit *sourceDeb822SuitesEdit;
    QLineEdit *sourceDeb822ComponentsEdit;
    QLineEdit *sourceDeb822SignedByEdit;
    QComboBox *sourceDeb822EnabledCombo;
    QTableWidget *sourceDeb822ExtraTable;
    QPushButton *sourceAddFieldButton;
    QPushButton *sourceRemoveFieldButton;
    QPushButton *sourceRefreshButton;
    QPushButton *sourceNewButton;
    QPushButton *sourceConvertButton;
    QPushButton *sourceSaveButton;
    QPushButton *sourceToggleButton;
    QPushButton *sourceDeleteButton;
    QLabel *sourceHintLabel;
    QLabel *sourceFormatLabel;
    QLabel *sourceFileCountLabel;
    SourceDocument::Document m_sourceDocument;
    QStringList m_listedSourceFiles;
    int m_currentSourceEntry = -1;
    QString m_currentSourceFile;
    bool m_sourceDirty = false;
    bool m_loadingSource = false;
    // 读取成功前禁止编辑/保存，避免把空编辑器内容覆盖到读取失败的源文件
    bool m_sourceLoaded = false;

    // 关于页与源格式策略共用的 apt 版本缓存
    QLabel *aptVersionLabel;
    QString m_aptVersionText;
    bool m_aptVersionLoaded = false;

    // 操作进度对话框
    QPointer<OperationProgressDialog> progressDialog;
    
    PackageManager *packageManager;
    QList<DebPackage> allPackages;

    // 状态栏单一定时器：新消息必须取消旧消息的定时器，避免旧定时器提前重置
    QTimer m_statusTimer;

    // 当前占用进度对话框的前台操作；用于过滤并发的搜索/加载完成信号
    bool m_foregroundActive = false;
    PackageManager::OperationType m_foregroundType = PackageManager::OperationType::LoadInstalled;

    // 静默重跑上次在线搜索，刷新“已安装”状态，不占用前台进度对话框
    bool m_silentOnlineSearch = false;
    // 任一会改变已安装集合的操作完成后，等最终列表加载完成再刷新在线状态
    bool m_refreshOnlineAfterMutation = false;
    // 期望刷新时已有在线搜索在跑；等它结束后再补一次
    bool m_onlineRefreshPending = false;
    QString m_lastOnlineSearchText;
};

#endif
