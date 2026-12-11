#include "mainwindow.h"
#include "sourcemanager.h"
#include "sourceformat.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QTimer>
#include <QApplication>
#include <QFont>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QInputDialog>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QStyle>

#ifndef FDEBM_VERSION
#define FDEBM_VERSION "unknown"
#endif

namespace {

// 复选框在单元格内水平居中；QTableWidget 默认始终把指示器画在左侧
class CenteredCheckBoxDelegate : public QStyledItemDelegate
{
public:
    explicit CenteredCheckBoxDelegate(QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
    {
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        // 背景/选中态交给样式绘制，复选框单独居中画
        opt.features &= ~QStyleOptionViewItem::HasCheckIndicator;
        QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        if (!index.data(Qt::CheckStateRole).isValid()) {
            return;
        }

        QStyleOptionViewItem checkOption = option;
        checkOption.state &= ~(QStyle::State_On | QStyle::State_Off | QStyle::State_NoChange);
        checkOption.state |= index.data(Qt::CheckStateRole).toInt() == Qt::Checked
                ? QStyle::State_On : QStyle::State_Off;
        checkOption.rect = checkRect(option);
        style->drawPrimitive(QStyle::PE_IndicatorItemViewItemCheck, &checkOption,
                             painter, opt.widget);
    }

    bool editorEvent(QEvent *event, QAbstractItemModel *model,
                     const QStyleOptionViewItem &option, const QModelIndex &index) override
    {
        // 指示器已居中，默认的左侧命中区域不再适用
        if (event->type() == QEvent::MouseButtonPress
                || event->type() == QEvent::MouseButtonRelease
                || event->type() == QEvent::MouseButtonDblClick) {
            if (!index.flags().testFlag(Qt::ItemIsUserCheckable)) {
                return false;
            }
            const QMouseEvent *mouseEvent = static_cast<QMouseEvent *>(event);
            if (mouseEvent->button() != Qt::LeftButton
                    || !checkRect(option).contains(mouseEvent->pos())) {
                return false;
            }

            // 按下/双击时吞掉事件，避免 QAbstractItemView 把整行选择重置为当前行，
            // 否则连续勾选多个复选框时，之前已勾选的行会被取消勾选。
            // 状态只在释放时切换一次，双击与普通 QCheckBox 一样相当于切换两次。
            if (event->type() != QEvent::MouseButtonRelease) {
                return true;
            }

            const Qt::CheckState state =
                    static_cast<Qt::CheckState>(index.data(Qt::CheckStateRole).toInt());
            model->setData(index, state == Qt::Checked ? Qt::Unchecked : Qt::Checked,
                           Qt::CheckStateRole);
            return true;
        }
        return QStyledItemDelegate::editorEvent(event, model, option, index);
    }

private:
    static QRect checkRect(const QStyleOptionViewItem &option)
    {
        QStyle *style = option.widget ? option.widget->style() : QApplication::style();
        const int width = style->pixelMetric(QStyle::PM_IndicatorWidth, &option, option.widget);
        const int height = style->pixelMetric(QStyle::PM_IndicatorHeight, &option, option.widget);
        return QRect(option.rect.x() + (option.rect.width() - width) / 2,
                     option.rect.y() + (option.rect.height() - height) / 2,
                     width, height);
    }
};

bool isMainSourcePath(const QString &file)
{
    return file == QLatin1String("sources.list")
            || file == QLatin1String("sources.list.disabled");
}

bool isMutatingOperation(PackageManager::OperationType type)
{
    switch (type) {
    case PackageManager::OperationType::InstallLocal:
    case PackageManager::OperationType::InstallOnline:
    case PackageManager::OperationType::Remove:
    case PackageManager::OperationType::Upgrade:
    case PackageManager::OperationType::AutoRemove:
        return true;
    default:
        return false;
    }
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , sourceManager(new SourceManager(this))
    , progressDialog(nullptr)
    , packageManager(new PackageManager(this))
{
    setupUI();
    setupConnections();
    
    setWindowTitle("DEB包管理器");
    setMinimumSize(1100, 640);
    resize(1200, 720);
    
    // 延迟检查系统命令，确保窗口完全显示
    QTimer::singleShot(100, this, [this]() {
        QString error = packageManager->getLastError();
        if (!error.isEmpty()) {
            QMessageBox::critical(this, "系统错误", error);
        } else {
            refreshPackageList();
        }
    });
}

MainWindow::~MainWindow()
{
}

void MainWindow::setupUI()
{
    QWidget *centralWidget = new QWidget(this);
    setCentralWidget(centralWidget);
    
    QVBoxLayout *mainLayout = new QVBoxLayout(centralWidget);
    
    // 创建标签页控件
    tabWidget = new QTabWidget(this);
    
    // 第一页：已安装包管理
    QWidget *installedPage = new QWidget();
    QVBoxLayout *installedLayout = new QVBoxLayout(installedPage);
    
    // 搜索和刷新区域
    QHBoxLayout *searchLayout = new QHBoxLayout();
    QLabel *searchLabel = new QLabel("搜索本地包:");
    searchLabel->setStyleSheet("font-weight: bold;");
    searchLayout->addWidget(searchLabel);
    
    searchEdit = new QLineEdit();
    searchEdit->setPlaceholderText("输入包名搜索已安装的包...");
    // 按钮全部集中到顶部，搜索框不再抢占宽度
    searchEdit->setMaximumWidth(260);
    searchLayout->addWidget(searchEdit);
    
    searchButton = new QPushButton("搜索");
    searchLayout->addWidget(searchButton);
    
    refreshButton = new QPushButton("刷新列表");
    searchLayout->addWidget(refreshButton);
    
    batchInstallButton = new QPushButton("安装本地包");
    searchLayout->addWidget(batchInstallButton);
    
    removeButton = new QPushButton("卸载选中包");
    searchLayout->addWidget(removeButton);
    
    purgeConfigCheckbox = new QCheckBox("删除配置文件");
    searchLayout->addWidget(purgeConfigCheckbox);
    
    autoRemoveButton = new QPushButton("自动清理");
    searchLayout->addWidget(autoRemoveButton);
    
    searchLayout->addStretch();
    installedLayout->addLayout(searchLayout);
    
    // 包列表表格
    packageTable = new QTableWidget();
    packageTable->setObjectName("packageTable");
    packageTable->setColumnCount(4);
    packageTable->setHorizontalHeaderLabels(QStringList() << "选择" << "包名" << "版本" << "描述");
    packageTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    packageTable->setSelectionMode(QAbstractItemView::ExtendedSelection);
    packageTable->setContextMenuPolicy(Qt::CustomContextMenu);
    packageTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    packageTable->verticalHeader()->setDefaultAlignment(Qt::AlignCenter);
    packageTable->setItemDelegateForColumn(0, new CenteredCheckBoxDelegate(packageTable));
    packageTable->setSortingEnabled(true);
    installedLayout->addWidget(packageTable);
    
    // 状态区域
    progressBar = new QProgressBar();
    progressBar->setVisible(false);
    installedLayout->addWidget(progressBar);
    
    statusLabel = new QLabel("就绪");
    statusLabel->setObjectName("statusLabel");
    installedLayout->addWidget(statusLabel);
    
    // 添加标签页
    tabWidget->addTab(installedPage, "本地包管理");
    
    // 第二页：在线安装
    QWidget *onlinePage = new QWidget();
    QVBoxLayout *onlineLayout = new QVBoxLayout(onlinePage);
    
    // 搜索和刷新区域
    QHBoxLayout *onlineSearchLayout = new QHBoxLayout();
    QLabel *onlineSearchLabel = new QLabel("搜索在线包:");
    onlineSearchLabel->setStyleSheet("font-weight: bold;");
    onlineSearchLayout->addWidget(onlineSearchLabel);
    
    onlineSearchEdit = new QLineEdit();
    onlineSearchEdit->setPlaceholderText("输入包名搜索在线包...");
    onlineSearchEdit->setMaximumWidth(260);
    onlineSearchLayout->addWidget(onlineSearchEdit);
    
    onlineSearchButton = new QPushButton("搜索");
    onlineSearchLayout->addWidget(onlineSearchButton);
    
    installOnlineButton = new QPushButton("安装选中包");
    onlineSearchLayout->addWidget(installOnlineButton);
    
    refreshAptCacheButton = new QPushButton("更新缓存");
    onlineSearchLayout->addWidget(refreshAptCacheButton);
    
    // 将全部更新按钮和完全更新复选框移到顶部
    upgradeSystemButton = new QPushButton("全部更新");
    onlineSearchLayout->addWidget(upgradeSystemButton);
    
    distUpgradeCheckbox = new QCheckBox("依赖冲突时移除已安装包");
    onlineSearchLayout->addWidget(distUpgradeCheckbox);
    
    onlineSearchLayout->addStretch();
    onlineLayout->addLayout(onlineSearchLayout);
    
    // 包列表表格
    onlinePackageTable = new QTableWidget();
    onlinePackageTable->setObjectName("onlinePackageTable");
    onlinePackageTable->setColumnCount(5);
    onlinePackageTable->setHorizontalHeaderLabels(QStringList()
                                                  << "选择" << "包名" << "在线版本"
                                                  << "已安装版本" << "描述");
    onlinePackageTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    onlinePackageTable->setSelectionMode(QAbstractItemView::ExtendedSelection);
    onlinePackageTable->setContextMenuPolicy(Qt::CustomContextMenu);
    onlinePackageTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    // 两个版本列按文本长度自适应，避免长版本号被截断
    onlinePackageTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    onlinePackageTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    onlinePackageTable->verticalHeader()->setDefaultAlignment(Qt::AlignCenter);
    onlinePackageTable->setItemDelegateForColumn(0, new CenteredCheckBoxDelegate(onlinePackageTable));
    onlinePackageTable->setSortingEnabled(true);
    onlineLayout->addWidget(onlinePackageTable);
    
    // 添加系统更新提示信息
    QLabel *updateHintLabel = new QLabel("提示：「全部更新」升级所有已安装的包；勾选「依赖冲突时移除已安装包」后使用 dist-upgrade，"
                                         "会安装新的依赖并移除过时的包，可能会改变系统版本。");
    updateHintLabel->setWordWrap(true);
    // 不写死像素字号：让提示文字跟随系统 DPI 与字体设置缩放
    updateHintLabel->setStyleSheet("color: #666;");
    onlineLayout->addWidget(updateHintLabel);
    
    tabWidget->addTab(onlinePage, "在线安装");

    // 第三页：APT 源配置
    QWidget *sourcesPage = new QWidget();
    QVBoxLayout *sourcesLayout = new QVBoxLayout(sourcesPage);
    sourcesLayout->setSpacing(8);

    QHBoxLayout *sourceToolbar = new QHBoxLayout();
    sourceToolbar->setSpacing(6);
    QLabel *sourceTitle = new QLabel("APT 源配置");
    sourceTitle->setStyleSheet("font-weight: bold;");
    sourceToolbar->addWidget(sourceTitle);

    sourceRefreshButton = new QPushButton("刷新");
    sourceRefreshButton->setObjectName("sourceRefreshButton");
    sourceRefreshButton->setToolTip("重新读取 /etc/apt 下的源文件列表");
    sourceToolbar->addWidget(sourceRefreshButton);

    sourceNewButton = new QPushButton("新建");
    sourceNewButton->setObjectName("sourceNewButton");
    sourceNewButton->setToolTip("在 sources.list.d 下新建 .list 或 .sources 文件");
    sourceToolbar->addWidget(sourceNewButton);

    sourceSaveButton = new QPushButton("保存");
    sourceSaveButton->setObjectName("sourceSaveButton");
    sourceSaveButton->setToolTip("按源文件格式校验后保存，并保留备份");
    sourceToolbar->addWidget(sourceSaveButton);

    sourceToggleButton = new QPushButton("禁用");
    sourceToggleButton->setObjectName("sourceToggleButton");
    sourceToggleButton->setToolTip("通过重命名为 *.disabled 启用或禁用整个文件");
    sourceToolbar->addWidget(sourceToggleButton);

    sourceDeleteButton = new QPushButton("删除");
    sourceDeleteButton->setObjectName("sourceDeleteButton");
    sourceDeleteButton->setToolTip("删除 sources.list.d 下的源文件并保留备份");
    sourceToolbar->addWidget(sourceDeleteButton);
    sourceToolbar->addStretch();

    sourceFileCountLabel = new QLabel("共 0 个文件");
    sourceFileCountLabel->setObjectName("sourceFileCountLabel");
    sourceFileCountLabel->setStyleSheet("color: #666;");
    sourceToolbar->addWidget(sourceFileCountLabel);
    sourcesLayout->addLayout(sourceToolbar);

    QSplitter *sourceSplitter = new QSplitter(Qt::Horizontal);
    sourceSplitter->setObjectName("sourceSplitter");
    sourceSplitter->setChildrenCollapsible(false);

    sourceTable = new QTableWidget();
    sourceTable->setObjectName("sourceTable");
    sourceTable->setColumnCount(4);
    sourceTable->setHorizontalHeaderLabels(QStringList()
                                           << "文件" << "格式" << "状态" << "位置");
    sourceTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    sourceTable->setSelectionMode(QAbstractItemView::SingleSelection);
    sourceTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    sourceTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    sourceTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    sourceTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    sourceTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    sourceTable->verticalHeader()->setVisible(false);
    sourceTable->setAlternatingRowColors(true);
    sourceTable->setShowGrid(false);
    sourceTable->setMinimumWidth(300);
    sourceSplitter->addWidget(sourceTable);

    QWidget *sourceEditorPanel = new QWidget();
    QVBoxLayout *sourceEditorLayout = new QVBoxLayout(sourceEditorPanel);
    sourceEditorLayout->setContentsMargins(0, 0, 0, 0);
    sourceEditorLayout->setSpacing(6);

    sourceFormatLabel = new QLabel("未选择源文件");
    sourceFormatLabel->setObjectName("sourceFormatLabel");
    sourceFormatLabel->setWordWrap(true);
    sourceFormatLabel->setStyleSheet("color: #555;");
    sourceFormatLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    sourceEditorLayout->addWidget(sourceFormatLabel);

    sourceEdit = new QPlainTextEdit();
    sourceEdit->setObjectName("sourceEdit");
    // 源配置按行书写，关闭自动换行，避免长 URI 折行后误读空格
    sourceEdit->setLineWrapMode(QPlainTextEdit::NoWrap);
    sourceEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sourceEdit->setPlaceholderText(
                "选择左侧源文件查看或编辑内容；修改后点击“保存”。\n"
                "一行式文件使用 deb / deb-src 行，deb822 文件使用 Types / URIs / Suites 字段。\n"
                "禁用文件会将其重命名为 *.disabled，APT 将不再读取该文件。");
    sourceEditorLayout->addWidget(sourceEdit);
    sourceSplitter->addWidget(sourceEditorPanel);
    sourceSplitter->setStretchFactor(0, 1);
    sourceSplitter->setStretchFactor(1, 2);
    sourceSplitter->setSizes(QList<int>() << 360 << 720);
    sourcesLayout->addWidget(sourceSplitter, 1);

    sourceHintLabel = new QLabel(
                "提示：保存前会按文件格式校验语法。源文件修改只影响 APT 配置，不会自动更新缓存；"
                "请到「在线安装」页点击「更新缓存」。所有写入操作均由特权助手完成并需要系统授权。");
    sourceHintLabel->setObjectName("sourceHintLabel");
    sourceHintLabel->setWordWrap(true);
    sourceHintLabel->setStyleSheet("color: #666;");
    sourceHintLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    sourcesLayout->addWidget(sourceHintLabel);

    tabWidget->addTab(sourcesPage, "源配置");

    // 第四页：关于
    QWidget *aboutPage = new QWidget();
    QVBoxLayout *aboutLayout = new QVBoxLayout(aboutPage);
    aboutLayout->setContentsMargins(18, 18, 18, 18);
    aboutLayout->setSpacing(12);

    QLabel *aboutTitle = new QLabel("FDEBM DEB 包管理器");
    QFont titleFont = aboutTitle->font();
    titleFont.setPointSize(titleFont.pointSize() + 6);
    titleFont.setBold(true);
    aboutTitle->setFont(titleFont);
    aboutLayout->addWidget(aboutTitle);

    QLabel *aboutDescription = new QLabel(
                "基于 Qt5 的 DEB 包管理器。图形界面以普通用户身份运行，"
                "安装、卸载、更新与软件源修改通过系统总线交给特权助手，并由 polkit 授权。");
    aboutDescription->setObjectName("aboutDescriptionLabel");
    aboutDescription->setWordWrap(true);
    aboutDescription->setStyleSheet("color: #555;");
    aboutLayout->addWidget(aboutDescription);

    QGroupBox *versionGroup = new QGroupBox("版本信息");
    versionGroup->setObjectName("aboutVersionGroup");
    QFormLayout *versionForm = new QFormLayout(versionGroup);
    versionForm->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    versionForm->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    versionForm->setHorizontalSpacing(16);
    versionForm->setVerticalSpacing(8);

    QLabel *programVersionLabel = new QLabel(QStringLiteral(FDEBM_VERSION));
    programVersionLabel->setObjectName("programVersionLabel");
    programVersionLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    versionForm->addRow("程序版本：", programVersionLabel);

    aptVersionLabel = new QLabel("读取中...");
    aptVersionLabel->setObjectName("aptVersionLabel");
    aptVersionLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    versionForm->addRow("apt 版本：", aptVersionLabel);

    QLabel *qtVersionLabel = new QLabel(QString::fromLatin1(qVersion()));
    qtVersionLabel->setObjectName("qtVersionLabel");
    qtVersionLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    versionForm->addRow("Qt 版本：", qtVersionLabel);
    aboutLayout->addWidget(versionGroup);

    QGroupBox *projectGroup = new QGroupBox("项目信息");
    projectGroup->setObjectName("aboutProjectGroup");
    QFormLayout *projectForm = new QFormLayout(projectGroup);
    projectForm->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    projectForm->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    projectForm->setHorizontalSpacing(16);
    projectForm->setVerticalSpacing(8);

    QLabel *authorLabel = new QLabel("惊蛰 <boss@oi-io.cc>");
    authorLabel->setTextFormat(Qt::PlainText);
    authorLabel->setObjectName("authorLabel");
    authorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    projectForm->addRow("作者：", authorLabel);

    QLabel *linkLabel = new QLabel(
                "<a href=\"https://github.com/o-i-i-o/fdebm\">"
                "https://github.com/o-i-i-o/fdebm</a>");
    linkLabel->setTextFormat(Qt::RichText);
    linkLabel->setTextInteractionFlags(Qt::TextBrowserInteraction);
    linkLabel->setOpenExternalLinks(true);
    linkLabel->setObjectName("projectLinkLabel");
    projectForm->addRow("项目主页：", linkLabel);

    QLabel *licenseLabel = new QLabel("Apache License 2.0");
    licenseLabel->setObjectName("licenseLabel");
    licenseLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    projectForm->addRow("许可：", licenseLabel);
    aboutLayout->addWidget(projectGroup);

    aboutLayout->addStretch();

    tabWidget->addTab(aboutPage, "关于");

    mainLayout->addWidget(tabWidget);
}

void MainWindow::setupConnections()
{
    connect(refreshButton, &QPushButton::clicked, this, &MainWindow::refreshPackageList);
    connect(searchButton, &QPushButton::clicked, this, &MainWindow::searchLocalPackages);
    connect(searchEdit, &QLineEdit::returnPressed, this, &MainWindow::searchLocalPackages);
    connect(removeButton, &QPushButton::clicked, this, &MainWindow::removeSelectedPackages);
    connect(batchInstallButton, &QPushButton::clicked, this, &MainWindow::installLocalPackages);
    connect(autoRemoveButton, &QPushButton::clicked, this, &MainWindow::autoRemovePackages);
    connect(packageTable, &QTableWidget::itemSelectionChanged, this, &MainWindow::onPackageSelectionChanged);
    connect(packageTable, &QTableWidget::itemChanged, this, &MainWindow::onItemChanged);
    
    // 在线包管理连接
    connect(tabWidget, &QTabWidget::currentChanged, this, &MainWindow::onTabChanged);
    connect(onlineSearchButton, &QPushButton::clicked, this, &MainWindow::searchOnlinePackages);
    connect(onlineSearchEdit, &QLineEdit::returnPressed, this, &MainWindow::searchOnlinePackages);
    connect(refreshAptCacheButton, &QPushButton::clicked, this, &MainWindow::updateAptCache);
    connect(installOnlineButton, &QPushButton::clicked, this, &MainWindow::installSelectedOnlinePackages);
    connect(upgradeSystemButton, &QPushButton::clicked, this, &MainWindow::upgradeSystem);
    connect(onlinePackageTable, &QTableWidget::itemSelectionChanged, this, &MainWindow::onOnlinePackageSelectionChanged);
    connect(onlinePackageTable, &QTableWidget::itemChanged, this, &MainWindow::onOnlineItemChanged);

    // APT 源配置页
    connect(sourceRefreshButton, &QPushButton::clicked, this, &MainWindow::refreshSourceFiles);
    connect(sourceNewButton, &QPushButton::clicked, this, &MainWindow::newSourceFile);
    connect(sourceSaveButton, &QPushButton::clicked, this, &MainWindow::saveSourceFile);
    connect(sourceToggleButton, &QPushButton::clicked, this, &MainWindow::toggleSourceFile);
    connect(sourceDeleteButton, &QPushButton::clicked, this, &MainWindow::deleteSourceFile);
    connect(sourceTable, &QTableWidget::itemSelectionChanged,
            this, &MainWindow::onSourceSelectionChanged);
    connect(sourceEdit, &QPlainTextEdit::textChanged,
            this, &MainWindow::onSourceContentChanged);
    connect(sourceManager, &SourceManager::filesListed,
            this, &MainWindow::onSourceFilesListed);
    connect(sourceManager, &SourceManager::fileRead,
            this, &MainWindow::onSourceFileRead);
    connect(sourceManager, &SourceManager::fileWritten,
            this, &MainWindow::onSourceFileWritten);
    connect(sourceManager, &SourceManager::fileDeleted,
            this, &MainWindow::onSourceFileDeleted);
    connect(sourceManager, &SourceManager::fileEnabledChanged,
            this, &MainWindow::onSourceFileEnabledChanged);

    connect(packageManager, &PackageManager::operationStarted, this, &MainWindow::onOperationStarted);
    connect(packageManager, &PackageManager::operationProgress, this, &MainWindow::onOperationProgress);
    connect(packageManager, &PackageManager::operationOutput, this, [this](const QString &output) {
        if (progressDialog && progressDialog->isVisible()) {
            progressDialog->appendOutput(output);
        }
    });
    connect(packageManager, &PackageManager::operationFinished, this, &MainWindow::onOperationFinished);
    connect(packageManager, &PackageManager::operationCanceled, this, &MainWindow::onOperationCanceled);
    connect(packageManager, &PackageManager::operationStalled, this, &MainWindow::onOperationStalled);
    connect(packageManager, &PackageManager::cancelRejected, this, &MainWindow::onCancelRejected);
    connect(packageManager, &PackageManager::authorizationFinished, this,
            [this](bool authorized, const QString &message) {
        if (authorized) {
            showStatusMessage(QStringLiteral("已获得系统授权，后续操作将直接执行"));
        } else {
            showStatusMessage(QStringLiteral("%1；执行特权操作时将再次请求授权")
                              .arg(message));
        }
    });

    // 状态栏只保留一个定时器：任何新消息都会取消上一条消息的“就绪”复位
    m_statusTimer.setSingleShot(true);
    connect(&m_statusTimer, &QTimer::timeout, this, [this]() {
        statusLabel->setText("就绪");
    });

    updateSourceButtons();
}

void MainWindow::requestStartupAuthorization()
{
    showStatusMessage(QStringLiteral("正在请求系统授权..."));
    packageManager->requestAuthorization();
}

void MainWindow::refreshPackageList()
{
    showStatusMessage("正在加载已安装包列表...");
    packageManager->loadInstalledPackages();
}

void MainWindow::searchLocalPackages()
{
    QString searchText = searchEdit->text().trimmed();
    if (searchText.isEmpty()) {
        refreshPackageList();
        return;
    }
    
    showStatusMessage(QString("正在搜索包: %1").arg(searchText));
    
    QList<DebPackage> filteredPackages;
    for (const DebPackage &pkg : allPackages) {
        // 界面承诺的是按包名搜索，匹配描述会把大量无关包带进结果
        if (pkg.name.contains(searchText, Qt::CaseInsensitive)) {
            filteredPackages.append(pkg);
        }
    }
    
    populatePackageTable(filteredPackages);
    showStatusMessage(QString("找到 %1 个匹配的包").arg(filteredPackages.size()));
}

void MainWindow::removeSelectedPackages()
{
    QStringList packageNames = getSelectedPackages();
    if (packageNames.isEmpty()) {
        QMessageBox::warning(this, "警告", "请选择要卸载的包");
        return;
    }
    
    bool purge = purgeConfigCheckbox->isChecked();
    QString confirmMsg = purge ? "确定要完全卸载以下包并删除配置文件吗？\n%1" : "确定要卸载以下包吗？\n%1";
    
    int result = QMessageBox::question(this, "确认卸载", 
                                     QString(confirmMsg).arg(packageNames.join("\n")),
                                     QMessageBox::Yes | QMessageBox::No);
    
    if (result == QMessageBox::Yes) {
        // 使用批量卸载方法，只请求一次权限
        packageManager->removeMultiplePackages(packageNames, purge);
    }
}

void MainWindow::installLocalPackages()
{
    QStringList filePaths = QFileDialog::getOpenFileNames(this, 
                                                        "选择要安装的DEB包", 
                                                        QDir::homePath(), 
                                                        "DEB包文件 (*.deb)");
    
    if (filePaths.isEmpty()) {
        return;
    }
    
    int result = QMessageBox::question(this, "确认安装", 
                                     QString("确定要安装以下DEB包吗？\n%1").arg(filePaths.join("\n")),
                                     QMessageBox::Yes | QMessageBox::No);
    
    if (result == QMessageBox::Yes) {
        // 使用批量安装方法，只请求一次权限
        packageManager->installMultiplePackages(filePaths);
    }
}

void MainWindow::autoRemovePackages()
{
    int result = QMessageBox::question(this, "确认自动清理", 
                                     "确定要执行自动清理吗？这将移除不再需要的依赖包。",
                                     QMessageBox::Yes | QMessageBox::No);
    
    if (result == QMessageBox::Yes) {
        packageManager->autoRemove();
    }
}

void MainWindow::populatePackageTable(const QList<DebPackage> &packages)
{
    // 逐行写入时若排序生效，行会在 setItem 之间被重排，导致各列错位
    const bool sorting = packageTable->isSortingEnabled();
    packageTable->setSortingEnabled(false);

    packageTable->setRowCount(0);
    
    for (int i = 0; i < packages.size(); ++i) {
        const DebPackage &pkg = packages[i];
        
        packageTable->insertRow(i);
        
        // 第一列：复选框
        QTableWidgetItem *checkItem = new QTableWidgetItem();
        checkItem->setCheckState(Qt::Unchecked);
        checkItem->setTextAlignment(Qt::AlignCenter);
        packageTable->setItem(i, 0, checkItem);
        
        // 第二列：包名
        QTableWidgetItem *nameItem = new QTableWidgetItem(pkg.name);
        nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
        packageTable->setItem(i, 1, nameItem);
        
        // 第三列：版本
        QTableWidgetItem *versionItem = new QTableWidgetItem(pkg.version);
        versionItem->setFlags(versionItem->flags() & ~Qt::ItemIsEditable);
        packageTable->setItem(i, 2, versionItem);
        
        // 第四列：描述
        QTableWidgetItem *descItem = new QTableWidgetItem(pkg.description);
        descItem->setFlags(descItem->flags() & ~Qt::ItemIsEditable);
        packageTable->setItem(i, 3, descItem);
    }
    
    // 调整列宽
    packageTable->resizeColumnsToContents();
    packageTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);

    packageTable->setSortingEnabled(sorting);
}

void MainWindow::onOperationStarted(PackageManager::OperationType type, const QString &message)
{
    // 加载已安装列表属于后台刷新，不占用用户操作的进度对话框
    if (type == PackageManager::OperationType::LoadInstalled) {
        if (!m_foregroundActive) {
            showStatusMessage("加载中");
        }
        return;
    }

    // 安装后的在线列表刷新属于静默后台操作
    const bool silent = type == PackageManager::OperationType::SearchOnline
            && m_silentOnlineSearch;
    if (silent) {
        if (!m_foregroundActive) {
            showStatusMessage(message);
        }
        return;
    }

    // 记录当前占用对话框的前台操作：搜索与帮助事务可能并发，完成信号不能互相收尾
    m_foregroundActive = true;
    m_foregroundType = type;

    progressBar->setVisible(true);
    progressBar->setRange(0, 0); // 无限进度条
    setEnabled(false);
    showStatusMessage(message);

    // 释放上一次操作遗留的对话框，避免重复创建后泄漏
    delete progressDialog;
    progressDialog = new OperationProgressDialog(this);
    connect(progressDialog, &OperationProgressDialog::cancelRequested,
            this, &MainWindow::cancelCurrentOperation);
    progressDialog->setOperationName(message);
    progressDialog->show();
}

void MainWindow::onOperationProgress(PackageManager::OperationType type, const QString &message)
{
    if (type == PackageManager::OperationType::LoadInstalled) {
        return;
    }

    // 并发后台操作的进度不能覆盖当前前台对话框与状态
    if (m_foregroundActive && type != m_foregroundType) {
        return;
    }

    showStatusMessage(message);

    if (progressDialog && progressDialog->isVisible()) {
        progressDialog->setOperationName(message);
    }
}

void MainWindow::onOperationFinished(PackageManager::OperationType type, bool success,
                                     const QString &message)
{
    if (type == PackageManager::OperationType::LoadInstalled) {
        if (success) {
            allPackages = packageManager->getCurrentPackages();
            populatePackageTable(allPackages);
            if (!m_foregroundActive) {
                showStatusMessage(QString("就绪 - 共加载 %1 个已安装包").arg(allPackages.size()), 0);
            }

            // 还有排队中的加载时不要提前刷新在线列表，否则会基于旧 currentPackages
            // 生成“已安装”状态，而后续加载完成时不再触发刷新。
            if (m_refreshOnlineAfterMutation && !packageManager->isReloadQueued()) {
                m_refreshOnlineAfterMutation = false;
                refreshOnlineInstalledStatus();
            }
        } else if (!m_foregroundActive) {
            showStatusMessage(QString("加载包列表失败: %1").arg(message));
        }
        return;
    }

    // 安装后的在线列表刷新同样是静默的，不覆盖安装对话框的结果
    const bool silentSearch = type == PackageManager::OperationType::SearchOnline
            && m_silentOnlineSearch;
    if (silentSearch) {
        m_silentOnlineSearch = false;
        if (!success) {
            if (!m_foregroundActive) {
                showStatusMessage(QString("刷新在线列表失败: %1").arg(message));
            }
            return;
        }
    } else {
        // 只有当前前台操作自己的完成信号才能关闭对话框；并发搜索不得收尾安装事务
        const bool ownsForeground = m_foregroundActive && type == m_foregroundType;
        if (ownsForeground) {
            m_foregroundActive = false;
            progressBar->setVisible(false);
            setEnabled(true);

            // 操作完成后，更新进度对话框状态，启用关闭按钮
            if (progressDialog && progressDialog->isVisible()) {
                progressDialog->setFinished(success, message);
            }
        }

        if (!success) {
            if (!m_foregroundActive) {
                showStatusMessage(QString("操作失败: %1").arg(message));
            }
            return;
        }
    }

    if (type == PackageManager::OperationType::SearchOnline) {
        currentOnlinePackages = packageManager->getOnlineSearchResults();

        // 与本地列表相同：填充期间禁用排序，避免行被重排后列错位
        const bool sorting = onlinePackageTable->isSortingEnabled();
        onlinePackageTable->setSortingEnabled(false);

        // 清空表格
        onlinePackageTable->setRowCount(0);

        // 填充表格
        for (int i = 0; i < currentOnlinePackages.size(); ++i) {
            const DebPackage &pkg = currentOnlinePackages[i];

            onlinePackageTable->insertRow(i);

            // 第一列：复选框
            QTableWidgetItem *checkItem = new QTableWidgetItem();
            checkItem->setCheckState(Qt::Unchecked);
            checkItem->setTextAlignment(Qt::AlignCenter);
            onlinePackageTable->setItem(i, 0, checkItem);

            // 第二列：包名
            QTableWidgetItem *nameItem = new QTableWidgetItem(pkg.name);
            nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
            onlinePackageTable->setItem(i, 1, nameItem);

            // 第三列：在线版本
            QTableWidgetItem *onlineVersionItem = new QTableWidgetItem(pkg.version);
            onlineVersionItem->setFlags(onlineVersionItem->flags() & ~Qt::ItemIsEditable);
            onlineVersionItem->setTextAlignment(Qt::AlignCenter);
            onlinePackageTable->setItem(i, 2, onlineVersionItem);

            // 第四列：已安装版本，未安装时留空
            QString installedText;
            if (!pkg.installedVersion.isEmpty()) {
                installedText = pkg.installedVersion;
            } else if (pkg.installed) {
                installedText = "是";
            }
            QTableWidgetItem *installedItem = new QTableWidgetItem(installedText);
            installedItem->setFlags(installedItem->flags() & ~Qt::ItemIsEditable);
            installedItem->setTextAlignment(Qt::AlignCenter);
            onlinePackageTable->setItem(i, 3, installedItem);

            // 第五列：描述
            QTableWidgetItem *descItem = new QTableWidgetItem(pkg.description);
            descItem->setFlags(descItem->flags() & ~Qt::ItemIsEditable);
            onlinePackageTable->setItem(i, 4, descItem);
        }

        // 调整列宽
        onlinePackageTable->resizeColumnsToContents();
        onlinePackageTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);

        onlinePackageTable->setSortingEnabled(sorting);

        // 显示搜索结果数量（有前台操作时不要覆盖其状态）
        if (!m_foregroundActive) {
            showStatusMessage(QString("找到 %1 个匹配的包").arg(currentOnlinePackages.size()));
        }

        // 之前因搜索在跑而延迟的安装状态刷新，现在补一次
        if (m_onlineRefreshPending) {
            m_onlineRefreshPending = false;
            refreshOnlineInstalledStatus();
        }
        return;
    }

    // 任何改变已安装集合的操作完成后，都等最终列表加载完成再刷新在线状态
    if (isMutatingOperation(type)) {
        m_refreshOnlineAfterMutation = true;
    }

    // 安装或卸载操作完成后需要刷新列表
    refreshPackageList();
}

void MainWindow::onOperationCanceled(PackageManager::OperationType type, const QString &message)
{
    if (type == PackageManager::OperationType::LoadInstalled) {
        return;
    }

    if (type == PackageManager::OperationType::SearchOnline && m_silentOnlineSearch) {
        m_silentOnlineSearch = false;
        if (!m_foregroundActive) {
            showStatusMessage(message);
        }
        // 本次静默搜索已结束，之前延迟的安装状态刷新需要补做
        if (m_onlineRefreshPending) {
            m_onlineRefreshPending = false;
            refreshOnlineInstalledStatus();
        }
        return;
    }

    // 并发操作被取消时不要关闭属于其他操作的对话框
    const bool ownsForeground = m_foregroundActive && type == m_foregroundType;
    if (ownsForeground) {
        m_foregroundActive = false;
        progressBar->setVisible(false);
        setEnabled(true);
        if (progressDialog && progressDialog->isVisible()) {
            progressDialog->setFinished(false, message);
        }
    }

    if (type == PackageManager::OperationType::SearchOnline) {
        if (!m_foregroundActive) {
            showStatusMessage(message);
        }
        if (m_onlineRefreshPending) {
            m_onlineRefreshPending = false;
            refreshOnlineInstalledStatus();
        }
        return;
    }

    // 取消可能留下部分完成的系统状态：刷新本地列表，并在最终加载后刷新在线状态
    if (isMutatingOperation(type)) {
        m_refreshOnlineAfterMutation = true;
        refreshPackageList();
    }

    if (!m_foregroundActive) {
        showStatusMessage(message);
    }
}

void MainWindow::refreshOnlineInstalledStatus()
{
    if (m_lastOnlineSearchText.isEmpty()) {
        return;
    }

    if (packageManager->isOnlineSearchRunning()) {
        // 正在跑的搜索结束后会带着最新 currentPackages 解析；再补一次确保一致
        m_onlineRefreshPending = true;
        return;
    }

    m_silentOnlineSearch = true;
    packageManager->searchOnlinePackages(m_lastOnlineSearchText);
}

void MainWindow::onOperationStalled(PackageManager::OperationType type)
{
    if (m_foregroundActive && type != m_foregroundType) {
        return;
    }

    if (progressDialog && progressDialog->isVisible()) {
        progressDialog->appendOutput(
                    QStringLiteral("\n[提示] 操作已长时间没有输出，如需终止请点击“取消操作”。"));
    }
    showStatusMessage("操作长时间没有输出，可点击“取消操作”终止");
}

void MainWindow::cancelCurrentOperation()
{
    if (progressDialog && progressDialog->isVisible()) {
        progressDialog->setOperationName("正在取消操作...");
    }
    showStatusMessage("正在取消操作...");
    packageManager->cancelOperation();
}

void MainWindow::onCancelRejected(const QString &message)
{
    showStatusMessage(QString("取消失败: %1").arg(message));
    if (progressDialog && progressDialog->isVisible()) {
        progressDialog->cancelFailed(message);
    }
}

void MainWindow::onItemChanged(QTableWidgetItem *item)
{
    if (!item) return;
    
    // 只有当修改的是第一列的复选框时才处理
    if (item->column() == 0) {
        // 禁用信号避免无限循环
        packageTable->blockSignals(true);
        
        int row = item->row();
        if (item->checkState() == Qt::Checked) {
            // 选中复选框时，将当前行添加到选择中
            for (int col = 1; col < packageTable->columnCount(); ++col) {
                QTableWidgetItem *tableItem = packageTable->item(row, col);
                if (tableItem) {
                    tableItem->setSelected(true);
                }
            }
        } else {
            // 取消复选框时，从选择中移除当前行
            for (int col = 1; col < packageTable->columnCount(); ++col) {
                QTableWidgetItem *tableItem = packageTable->item(row, col);
                if (tableItem) {
                    tableItem->setSelected(false);
                }
            }
        }
        
        // 恢复信号
        packageTable->blockSignals(false);
        
        // 更新状态信息
        onPackageSelectionChanged();
    }
}

void MainWindow::onPackageSelectionChanged()
{
    // 禁用信号避免无限循环
    packageTable->blockSignals(true);
    
    // 同步行选择和复选框状态
    for (int i = 0; i < packageTable->rowCount(); ++i) {
        QTableWidgetItem *checkItem = packageTable->item(i, 0);
        QTableWidgetItem *nameItem = packageTable->item(i, 1);
        
        if (checkItem && nameItem) {
            // 检查行是否被选中
            bool isSelected = nameItem->isSelected();
            checkItem->setCheckState(isSelected ? Qt::Checked : Qt::Unchecked);
        }
    }
    
    // 恢复信号
    packageTable->blockSignals(false);
    
    // 更新状态信息
    int selectedCount = 0;
    for (int i = 0; i < packageTable->rowCount(); ++i) {
        QTableWidgetItem *nameItem = packageTable->item(i, 1);
        if (nameItem && nameItem->isSelected()) {
            selectedCount++;
        }
    }
    showStatusMessage(QString("已选择 %1 个包").arg(selectedCount));
}

QStringList MainWindow::getSelectedPackages()
{
    QStringList selectedPackages;
    
    for (int i = 0; i < packageTable->rowCount(); ++i) {
        QTableWidgetItem *checkItem = packageTable->item(i, 0);
        if (checkItem && checkItem->checkState() == Qt::Checked) {
            QTableWidgetItem *nameItem = packageTable->item(i, 1);
            if (nameItem) {
                selectedPackages.append(nameItem->text());
            }
        }
    }
    
    return selectedPackages;
}



void MainWindow::onTabChanged(int index)
{
    // 当切换到在线安装页时，检查apt缓存
    if (index == 1) {
        if (!packageManager->checkAptCache()) {
            int result = QMessageBox::question(this, "apt缓存过期", 
                                            "apt缓存已过期或不存在，是否更新？",
                                            QMessageBox::Yes | QMessageBox::No);
            if (result == QMessageBox::Yes) {
                updateAptCache();
            }
        }
    } 
    // 当切换到本地包管理页时，延迟执行刷新，确保窗口渲染完成
    else if (index == 0) {
        QTimer::singleShot(100, this, [this]() {
            refreshPackageList();
        });
    }
    else if (index == 2) {
        refreshSourceFiles();
    }
    else if (index == 3) {
        updateAboutInfo();
    }
}

void MainWindow::searchOnlinePackages()
{
    QString searchText = onlineSearchEdit->text().trimmed();
    if (searchText.isEmpty()) {
        QMessageBox::warning(this, "警告", "请输入搜索关键词");
        return;
    }

    // 记录关键词，安装完成后用它静默刷新一次列表
    m_lastOnlineSearchText = searchText;
    packageManager->searchOnlinePackages(searchText);
}

void MainWindow::installSelectedOnlinePackages()
{
    QStringList packageNames = getSelectedOnlinePackages();
    if (packageNames.isEmpty()) {
        QMessageBox::warning(this, "警告", "请选择要安装的包");
        return;
    }
    
    int result = QMessageBox::question(this, "确认安装", 
                                     QString("确定要安装以下包吗？\n%1").arg(packageNames.join("\n")),
                                     QMessageBox::Yes | QMessageBox::No);
    
    if (result == QMessageBox::Yes) {
        packageManager->installOnlinePackages(packageNames);
    }
}

void MainWindow::updateAptCache()
{
    if (!packageManager->updateAptCache()) {
        showStatusMessage(QString("更新失败: %1").arg(packageManager->getLastError()));
    }
}

void MainWindow::upgradeSystem()
{
    bool distUpgrade = distUpgradeCheckbox->isChecked();
    QString confirmMsg = distUpgrade
            ? "确定要执行全部更新（dist-upgrade）吗？依赖冲突时将移除已安装的包，可能会改变系统版本。"
            : "确定要执行全部更新（upgrade）吗？将升级所有已安装的包。";
    
    int result = QMessageBox::question(this, "确认更新", 
                                     confirmMsg,
                                     QMessageBox::Yes | QMessageBox::No);
    
    if (result == QMessageBox::Yes) {
        packageManager->upgradeSystem(distUpgrade);
    }
}

void MainWindow::onOnlinePackageSelectionChanged()
{
    // 同步行选择和复选框状态
    onlinePackageTable->blockSignals(true);
    
    for (int i = 0; i < onlinePackageTable->rowCount(); ++i) {
        QTableWidgetItem *checkItem = onlinePackageTable->item(i, 0);
        QTableWidgetItem *nameItem = onlinePackageTable->item(i, 1);
        
        if (checkItem && nameItem) {
            bool isSelected = nameItem->isSelected();
            checkItem->setCheckState(isSelected ? Qt::Checked : Qt::Unchecked);
        }
    }
    
    onlinePackageTable->blockSignals(false);
    
    // 更新状态信息
    int selectedCount = 0;
    for (int i = 0; i < onlinePackageTable->rowCount(); ++i) {
        QTableWidgetItem *nameItem = onlinePackageTable->item(i, 1);
        if (nameItem && nameItem->isSelected()) {
            selectedCount++;
        }
    }
    showStatusMessage(QString("已选择 %1 个在线包").arg(selectedCount));
}

void MainWindow::onOnlineItemChanged(QTableWidgetItem *item)
{
    if (!item) return;
    
    // 只有当修改的是第一列的复选框时才处理
    if (item->column() == 0) {
        // 禁用信号避免无限循环
        onlinePackageTable->blockSignals(true);
        
        int row = item->row();
        if (item->checkState() == Qt::Checked) {
            // 选中复选框时，将当前行添加到选择中
            for (int col = 1; col < onlinePackageTable->columnCount(); ++col) {
                QTableWidgetItem *tableItem = onlinePackageTable->item(row, col);
                if (tableItem) {
                    tableItem->setSelected(true);
                }
            }
        } else {
            // 取消复选框时，从选择中移除当前行
            for (int col = 1; col < onlinePackageTable->columnCount(); ++col) {
                QTableWidgetItem *tableItem = onlinePackageTable->item(row, col);
                if (tableItem) {
                    tableItem->setSelected(false);
                }
            }
        }
        
        // 恢复信号
        onlinePackageTable->blockSignals(false);
        
        // 更新状态信息
        onOnlinePackageSelectionChanged();
    }
}

QStringList MainWindow::getSelectedOnlinePackages()
{
    QStringList selectedPackages;
    
    for (int i = 0; i < onlinePackageTable->rowCount(); ++i) {
        QTableWidgetItem *checkItem = onlinePackageTable->item(i, 0);
        if (checkItem && checkItem->checkState() == Qt::Checked) {
            QTableWidgetItem *nameItem = onlinePackageTable->item(i, 1);
            if (nameItem) {
                selectedPackages.append(nameItem->text());
            }
        }
    }
    
    return selectedPackages;
}

QString MainWindow::selectedSourceFile() const
{
    const int row = sourceTable->currentRow();
    if (row < 0) {
        return QString();
    }
    QTableWidgetItem *item = sourceTable->item(row, 0);
    return item ? item->data(Qt::UserRole).toString() : QString();
}

bool MainWindow::isMainSourceFile(const QString &file) const
{
    return isMainSourcePath(file);
}

void MainWindow::refreshSourceFiles()
{
    if (m_sourceDirty) {
        const int result = QMessageBox::question(
                    this, "未保存的修改",
                    "刷新源文件列表将放弃当前未保存的修改，是否继续？",
                    QMessageBox::Yes | QMessageBox::No);
        if (result != QMessageBox::Yes) {
            return;
        }
        m_sourceDirty = false;
    }

    showStatusMessage("正在读取软件源配置...");
    updateSourceButtons();
    sourceManager->listFiles();
}

void MainWindow::onSourceFilesListed(const QStringList &files, const QString &error)
{
    if (!error.isEmpty()) {
        showStatusMessage(QString("读取源配置失败: %1").arg(error));
        updateSourceButtons();
        return;
    }

    const QString previous = m_currentSourceFile;
    if (sourceFileCountLabel) {
        sourceFileCountLabel->setText(QStringLiteral("共 %1 个文件").arg(files.size()));
    }
    {
        const QSignalBlocker blocker(sourceTable);
        sourceTable->setRowCount(0);

        for (int row = 0; row < files.size(); ++row) {
            const QString &file = files.at(row);
            const bool enabled = !file.endsWith(QLatin1String(".disabled"));

            sourceTable->insertRow(row);

            QTableWidgetItem *nameItem = new QTableWidgetItem(file);
            nameItem->setData(Qt::UserRole, file);
            nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
            sourceTable->setItem(row, 0, nameItem);

            QTableWidgetItem *formatItem = new QTableWidgetItem(
                        SourceFormat::displayName(file));
            formatItem->setTextAlignment(Qt::AlignCenter);
            formatItem->setFlags(formatItem->flags() & ~Qt::ItemIsEditable);
            sourceTable->setItem(row, 1, formatItem);

            QTableWidgetItem *statusItem = new QTableWidgetItem(
                        enabled ? QStringLiteral("已启用") : QStringLiteral("已禁用"));
            statusItem->setTextAlignment(Qt::AlignCenter);
            statusItem->setFlags(statusItem->flags() & ~Qt::ItemIsEditable);
            sourceTable->setItem(row, 2, statusItem);

            QTableWidgetItem *locationItem = new QTableWidgetItem(
                        isMainSourcePath(file) ? QStringLiteral("主文件")
                                               : QStringLiteral("sources.list.d"));
            locationItem->setFlags(locationItem->flags() & ~Qt::ItemIsEditable);
            sourceTable->setItem(row, 3, locationItem);
        }
    }

    if (files.isEmpty()) {
        m_currentSourceFile.clear();
        m_sourceDirty = false;
        m_sourceLoaded = false;
        m_loadingSource = true;
        sourceEdit->clear();
        m_loadingSource = false;
        updateSourceFormatInfo();
        updateSourceButtons();
        showStatusMessage("未找到可管理的软件源文件");
        return;
    }

    const QString target = files.contains(previous) ? previous : files.first();
    selectSourceFile(target);
    showStatusMessage(QString("共找到 %1 个源文件").arg(files.size()));
}

void MainWindow::selectSourceFile(const QString &file)
{
    for (int row = 0; row < sourceTable->rowCount(); ++row) {
        QTableWidgetItem *item = sourceTable->item(row, 0);
        if (!item || item->data(Qt::UserRole).toString() != file) {
            continue;
        }

        {
            const QSignalBlocker blocker(sourceTable);
            sourceTable->setCurrentCell(row, 0);
            sourceTable->selectRow(row);
        }
        loadSourceFile(file);
        return;
    }
}

void MainWindow::loadSourceFile(const QString &file)
{
    m_currentSourceFile = file;
    m_sourceDirty = false;
    m_sourceLoaded = false;
    m_loadingSource = true;
    sourceEdit->clear();
    m_loadingSource = false;
    updateSourceFormatInfo();
    updateSourceButtons();
    showStatusMessage(QString("正在读取 %1...").arg(file));
    sourceManager->readFile(file);
}

void MainWindow::onSourceSelectionChanged()
{
    const QString file = selectedSourceFile();
    if (file.isEmpty() || file == m_currentSourceFile) {
        return;
    }

    if (m_sourceDirty) {
        const int result = QMessageBox::question(
                    this, "未保存的修改",
                    "当前源文件有未保存的修改，切换文件将放弃这些修改，是否继续？",
                    QMessageBox::Yes | QMessageBox::No);
        if (result != QMessageBox::Yes) {
            selectSourceFile(m_currentSourceFile);
            return;
        }
    }

    loadSourceFile(file);
}

void MainWindow::onSourceContentChanged()
{
    if (m_loadingSource) {
        return;
    }
    m_sourceDirty = true;
    updateSourceFormatInfo();
    updateSourceButtons();
}

void MainWindow::saveSourceFile()
{
    if (m_currentSourceFile.isEmpty()) {
        QMessageBox::warning(this, "警告", "请先选择或新建一个源文件");
        return;
    }
    if (!m_sourceLoaded) {
        QMessageBox::warning(this, "警告", "源文件尚未成功加载，无法保存");
        return;
    }
    if (!m_sourceDirty) {
        showStatusMessage("没有需要保存的修改");
        return;
    }

    // 保存前在客户端先按格式校验，避免为了一个语法错误触发授权弹窗
    QString validationError;
    const QString content = sourceEdit->toPlainText();
    if (!SourceFormat::validate(m_currentSourceFile, content, &validationError)) {
        showStatusMessage(QString("源文件格式错误: %1").arg(validationError));
        QMessageBox::warning(this, "源文件格式错误", validationError);
        return;
    }

    showStatusMessage(QString("正在保存 %1...").arg(m_currentSourceFile));
    sourceManager->writeFile(m_currentSourceFile, content);
    updateSourceButtons();
}

void MainWindow::newSourceFile()
{
    if (m_sourceDirty) {
        QMessageBox::information(this, "提示", "请先保存当前源文件的修改，再新建文件");
        return;
    }

    bool ok = false;
    QString name = QInputDialog::getText(
                this, "新建源文件",
                "文件名（例如 ubuntu.list 或 vendor.sources）：",
                QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty()) {
        return;
    }
    if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))
            || name.startsWith(QLatin1Char('.'))) {
        QMessageBox::warning(this, "警告", "文件名不能包含路径分隔符或以点开头");
        return;
    }

    const bool disabled = name.endsWith(QLatin1String(".list.disabled"))
            || name.endsWith(QLatin1String(".sources.disabled"));
    if (!disabled && !name.endsWith(QLatin1String(".list"))
            && !name.endsWith(QLatin1String(".sources"))) {
        name += QStringLiteral(".list");
    }
    if (isMainSourcePath(name) || isMainSourcePath(
                disabled ? name.left(name.size() - QStringLiteral(".disabled").size())
                         : name)) {
        QMessageBox::warning(this, "警告", "sources.list 是系统预置文件，请直接选择后编辑");
        return;
    }

    const QString file = QStringLiteral("sources.list.d/") + name;
    for (int row = 0; row < sourceTable->rowCount(); ++row) {
        QTableWidgetItem *item = sourceTable->item(row, 0);
        if (item && item->data(Qt::UserRole).toString() == file) {
            selectSourceFile(file);
            QMessageBox::information(this, "提示", "该源文件已存在，已切换到该文件");
            return;
        }
    }

    m_currentSourceFile = file;
    m_sourceLoaded = true;
    const SourceFormat::Format format = SourceFormat::detect(file);
    const QString templateContent = SourceFormat::newFileTemplate(format);
    m_sourceDirty = !templateContent.isEmpty();
    m_loadingSource = true;
    sourceEdit->setPlainText(templateContent);
    m_loadingSource = false;
    {
        const QSignalBlocker blocker(sourceTable);
        sourceTable->clearSelection();
        sourceTable->setCurrentCell(-1, -1);
    }
    updateSourceFormatInfo();
    updateSourceButtons();
    sourceEdit->setFocus();
    if (templateContent.isEmpty()) {
        showStatusMessage(QString("新建源文件 %1，请输入内容后点击“保存”").arg(file));
    } else {
        showStatusMessage(QString("新建 %1 源文件 %2，请修改模板后点击“保存”")
                          .arg(SourceFormat::displayName(format), file));
    }
}

void MainWindow::toggleSourceFile()
{
    if (m_currentSourceFile.isEmpty()) {
        QMessageBox::warning(this, "警告", "请先选择要启用或禁用的源文件");
        return;
    }
    if (m_sourceDirty) {
        QMessageBox::information(this, "提示", "请先保存当前修改，再切换源文件状态");
        return;
    }

    const bool enabled = !m_currentSourceFile.endsWith(QLatin1String(".disabled"));
    const QString action = enabled ? QStringLiteral("禁用") : QStringLiteral("启用");
    const int result = QMessageBox::question(
                this, QStringLiteral("确认%1").arg(action),
                QStringLiteral("确定要%1源文件 %2 吗？")
                .arg(action, m_currentSourceFile),
                QMessageBox::Yes | QMessageBox::No);
    if (result != QMessageBox::Yes) {
        return;
    }

    showStatusMessage(QString("%1源文件 %2...").arg(action, m_currentSourceFile));
    sourceManager->setFileEnabled(m_currentSourceFile, !enabled);
    updateSourceButtons();
}

void MainWindow::deleteSourceFile()
{
    if (m_currentSourceFile.isEmpty()) {
        QMessageBox::warning(this, "警告", "请先选择要删除的源文件");
        return;
    }
    if (isMainSourceFile(m_currentSourceFile)) {
        QMessageBox::warning(this, "警告", "主源文件 sources.list 不能删除，请改用禁用");
        return;
    }
    if (m_sourceDirty) {
        QMessageBox::information(this, "提示", "请先保存当前修改，再删除源文件");
        return;
    }

    const int result = QMessageBox::question(
                this, "确认删除",
                QStringLiteral("确定要删除源文件 %1 吗？助手会保留一份备份。")
                .arg(m_currentSourceFile),
                QMessageBox::Yes | QMessageBox::No);
    if (result != QMessageBox::Yes) {
        return;
    }

    showStatusMessage(QString("正在删除 %1...").arg(m_currentSourceFile));
    sourceManager->deleteFile(m_currentSourceFile);
    updateSourceButtons();
}

void MainWindow::onSourceFileRead(const QString &file, const QString &content,
                                  const QString &error)
{
    if (file != m_currentSourceFile) {
        return;
    }
    if (!error.isEmpty()) {
        m_sourceLoaded = false;
        showStatusMessage(QString("读取 %1 失败: %2").arg(file, error));
        updateSourceButtons();
        return;
    }

    m_loadingSource = true;
    sourceEdit->setPlainText(content);
    m_loadingSource = false;
    m_sourceDirty = false;
    m_sourceLoaded = true;
    updateSourceFormatInfo();
    updateSourceButtons();
    showStatusMessage(QString("已加载 %1").arg(file));
}

void MainWindow::onSourceFileWritten(const QString &file, bool success,
                                     const QString &message)
{
    if (success) {
        if (file == m_currentSourceFile) {
            m_sourceDirty = false;
        }
        showStatusMessage(message);
        refreshSourceFiles();
        return;
    }

    updateSourceButtons();
    showStatusMessage(QString("保存失败: %1").arg(message));
    QMessageBox::warning(this, "保存失败", message);
}

void MainWindow::onSourceFileDeleted(const QString &file, bool success,
                                     const QString &message)
{
    if (success) {
        if (file == m_currentSourceFile) {
            m_currentSourceFile.clear();
            m_sourceDirty = false;
            m_sourceLoaded = false;
            m_loadingSource = true;
            sourceEdit->clear();
            m_loadingSource = false;
            updateSourceFormatInfo();
        }
        showStatusMessage(message);
        refreshSourceFiles();
        return;
    }

    updateSourceButtons();
    showStatusMessage(QString("删除失败: %1").arg(message));
    QMessageBox::warning(this, "删除失败", message);
}

void MainWindow::onSourceFileEnabledChanged(const QString &file, const QString &newFile,
                                            bool success, const QString &message)
{
    if (success) {
        if (file == m_currentSourceFile) {
            m_currentSourceFile = newFile;
        }
        showStatusMessage(message);
        refreshSourceFiles();
        return;
    }

    updateSourceButtons();
    showStatusMessage(QString("切换状态失败: %1").arg(message));
    QMessageBox::warning(this, "切换状态失败", message);
}

void MainWindow::updateSourceFormatInfo()
{
    if (!sourceFormatLabel) {
        return;
    }
    if (m_currentSourceFile.isEmpty()) {
        sourceFormatLabel->setText("未选择源文件");
        return;
    }

    const QString content = sourceEdit->toPlainText();
    const SourceFormat::Format format =
            SourceFormat::detect(m_currentSourceFile, content);
    const bool enabled = !m_currentSourceFile.endsWith(QLatin1String(".disabled"));
    sourceFormatLabel->setText(
                QStringLiteral("%1  ·  %2  ·  %3 个条目  ·  %4")
                .arg(m_currentSourceFile,
                     SourceFormat::displayName(format))
                .arg(SourceFormat::entryCount(m_currentSourceFile, content))
                .arg(enabled ? QStringLiteral("已启用") : QStringLiteral("已禁用")));
}

void MainWindow::updateSourceButtons()
{
    const bool mutating = sourceManager->isMutating();
    const bool hasFile = !m_currentSourceFile.isEmpty();

    bool listed = false;
    for (int row = 0; row < sourceTable->rowCount(); ++row) {
        QTableWidgetItem *item = sourceTable->item(row, 0);
        if (item && item->data(Qt::UserRole).toString() == m_currentSourceFile) {
            listed = true;
            break;
        }
    }

    // 写入类操作期间锁定编辑器与列表，避免保存结果回来前切换文件造成状态错位
    sourceTable->setEnabled(!mutating);
    sourceEdit->setEnabled(!mutating);
    sourceEdit->setReadOnly(!m_sourceLoaded);
    sourceRefreshButton->setEnabled(!mutating);
    sourceNewButton->setEnabled(!mutating);
    sourceSaveButton->setEnabled(hasFile && m_sourceLoaded && m_sourceDirty && !mutating);
    sourceToggleButton->setEnabled(hasFile && listed && !mutating);
    sourceDeleteButton->setEnabled(hasFile && listed && !mutating
                                   && !isMainSourceFile(m_currentSourceFile));
    sourceToggleButton->setText(
                hasFile && m_currentSourceFile.endsWith(QLatin1String(".disabled"))
                ? QStringLiteral("启用") : QStringLiteral("禁用"));
}

void MainWindow::updateAboutInfo()
{
    if (m_aptVersionLoaded || !aptVersionLabel) {
        return;
    }
    aptVersionLabel->setText(packageManager->aptVersion());
    m_aptVersionLoaded = true;
}

void MainWindow::showStatusMessage(const QString &message, int timeout)
{
    statusLabel->setText(message);
    m_statusTimer.stop();
    if (timeout > 0) {
        // 单一定时器：旧消息的复位不会覆盖新消息
        m_statusTimer.start(timeout);
    }
}
