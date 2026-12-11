#include "mainwindow.h"
#include "sourcemanager.h"
#include "sourceformat.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QTimer>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QFormLayout>
#include <QGroupBox>
#include <QMouseEvent>
#include <QPainter>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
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
    // 描述列始终拉伸，表格为空时标题行也能铺满可用宽度
    packageTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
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
    // 描述列始终拉伸；否则没有搜索结果时标题行只占默认列宽
    onlinePackageTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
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

    sourceRefreshButton = new QPushButton("刷新");
    sourceRefreshButton->setObjectName("sourceRefreshButton");
    sourceRefreshButton->setToolTip("重新读取 /etc/apt 下的源文件列表");
    sourceToolbar->addWidget(sourceRefreshButton);

    sourceNewButton = new QPushButton("新建");
    sourceNewButton->setObjectName("sourceNewButton");
    sourceNewButton->setToolTip("按 apt 版本与现有源自动选择格式，在 sources.list.d 下新建源文件");
    sourceToolbar->addWidget(sourceNewButton);

    sourceConvertButton = new QPushButton("转为 deb822");
    sourceConvertButton->setObjectName("sourceConvertButton");
    sourceConvertButton->setToolTip(
                "使用 apt modernize-sources 将 sources.list 和 sources.list.d 下的所有 .list "
                "源转换为 .sources，原文件保留为 .list.bak");
    sourceToolbar->addWidget(sourceConvertButton);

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
    sourceTable->setColumnCount(3);
    sourceTable->setHorizontalHeaderLabels(QStringList()
                                           << "文件" << "格式" << "状态");
    sourceTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    sourceTable->setSelectionMode(QAbstractItemView::SingleSelection);
    sourceTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    sourceTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    sourceTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    sourceTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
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

    QHBoxLayout *sourceEntryBar = new QHBoxLayout();
    sourceEntryBar->setSpacing(6);
    QLabel *sourceEntryLabel = new QLabel("源条目：");
    sourceEntryBar->addWidget(sourceEntryLabel);

    sourceEntryCombo = new QComboBox();
    sourceEntryCombo->setObjectName("sourceEntryCombo");
    sourceEntryCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    sourceEntryBar->addWidget(sourceEntryCombo, 1);

    sourceAddEntryButton = new QPushButton("添加条目");
    sourceAddEntryButton->setObjectName("sourceAddEntryButton");
    sourceEntryBar->addWidget(sourceAddEntryButton);

    sourceRemoveEntryButton = new QPushButton("删除条目");
    sourceRemoveEntryButton->setObjectName("sourceRemoveEntryButton");
    sourceEntryBar->addWidget(sourceRemoveEntryButton);

    sourceSaveButton = new QPushButton("保存");
    sourceSaveButton->setObjectName("sourceSaveButton");
    sourceSaveButton->setToolTip("按源文件格式校验后保存，并保留备份");
    sourceEntryBar->addWidget(sourceSaveButton);

    sourceEditorLayout->addLayout(sourceEntryBar);

    sourceFormStack = new QStackedWidget();
    sourceFormStack->setObjectName("sourceFormStack");

    // 一行式格式：deb [选项] URI 发行版 组件
    QWidget *oneLineForm = new QWidget();
    QFormLayout *oneLineLayout = new QFormLayout(oneLineForm);
    oneLineLayout->setContentsMargins(0, 6, 0, 0);
    oneLineLayout->setHorizontalSpacing(12);
    oneLineLayout->setVerticalSpacing(8);
    oneLineLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    sourceOneLineTypeCombo = new QComboBox();
    sourceOneLineTypeCombo->setObjectName("sourceOneLineTypeCombo");
    sourceOneLineTypeCombo->addItem("deb（二进制包）", QStringLiteral("deb"));
    sourceOneLineTypeCombo->addItem("deb-src（源码包）", QStringLiteral("deb-src"));
    oneLineLayout->addRow("类型：", sourceOneLineTypeCombo);

    sourceOneLineOptionsEdit = new QLineEdit();
    sourceOneLineOptionsEdit->setObjectName("sourceOneLineOptionsEdit");
    sourceOneLineOptionsEdit->setPlaceholderText(
                "如 arch=amd64 signed-by=/usr/share/keyrings/demo.gpg，可留空");
    oneLineLayout->addRow("选项：", sourceOneLineOptionsEdit);

    sourceOneLineUriEdit = new QLineEdit();
    sourceOneLineUriEdit->setObjectName("sourceOneLineUriEdit");
    sourceOneLineUriEdit->setPlaceholderText("如 https://example.org/ubuntu");
    oneLineLayout->addRow("URI：", sourceOneLineUriEdit);

    sourceOneLineSuiteEdit = new QLineEdit();
    sourceOneLineSuiteEdit->setObjectName("sourceOneLineSuiteEdit");
    sourceOneLineSuiteEdit->setPlaceholderText("如 stable、bookworm、jammy");
    oneLineLayout->addRow("发行版：", sourceOneLineSuiteEdit);

    sourceOneLineComponentsEdit = new QLineEdit();
    sourceOneLineComponentsEdit->setObjectName("sourceOneLineComponentsEdit");
    sourceOneLineComponentsEdit->setPlaceholderText("如 main contrib non-free");
    oneLineLayout->addRow("组件：", sourceOneLineComponentsEdit);
    sourceFormStack->addWidget(oneLineForm);

    // deb822 格式：Types / URIs / Suites / Components 等字段
    QWidget *deb822Form = new QWidget();
    QFormLayout *deb822Layout = new QFormLayout(deb822Form);
    deb822Layout->setContentsMargins(0, 6, 0, 0);
    deb822Layout->setHorizontalSpacing(12);
    deb822Layout->setVerticalSpacing(8);
    deb822Layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    sourceDeb822TypesCombo = new QComboBox();
    sourceDeb822TypesCombo->setObjectName("sourceDeb822TypesCombo");
    sourceDeb822TypesCombo->setEditable(true);
    sourceDeb822TypesCombo->setInsertPolicy(QComboBox::NoInsert);
    sourceDeb822TypesCombo->addItems(QStringList() << "deb" << "deb-src" << "deb deb-src");
    deb822Layout->addRow("类型：", sourceDeb822TypesCombo);

    sourceDeb822UrisEdit = new QLineEdit();
    sourceDeb822UrisEdit->setObjectName("sourceDeb822UrisEdit");
    sourceDeb822UrisEdit->setPlaceholderText("可填写多个 URI，以空格分隔");
    deb822Layout->addRow("URI：", sourceDeb822UrisEdit);

    sourceDeb822SuitesEdit = new QLineEdit();
    sourceDeb822SuitesEdit->setObjectName("sourceDeb822SuitesEdit");
    sourceDeb822SuitesEdit->setPlaceholderText("可填写多个发行版，以空格分隔");
    deb822Layout->addRow("发行版：", sourceDeb822SuitesEdit);

    sourceDeb822ComponentsEdit = new QLineEdit();
    sourceDeb822ComponentsEdit->setObjectName("sourceDeb822ComponentsEdit");
    sourceDeb822ComponentsEdit->setPlaceholderText("如 main restricted universe multiverse");
    deb822Layout->addRow("组件：", sourceDeb822ComponentsEdit);

    sourceDeb822SignedByEdit = new QLineEdit();
    sourceDeb822SignedByEdit->setObjectName("sourceDeb822SignedByEdit");
    sourceDeb822SignedByEdit->setPlaceholderText(
                "如 /usr/share/keyrings/ubuntu-archive-keyring.gpg，可留空");
    deb822Layout->addRow("签名密钥：", sourceDeb822SignedByEdit);

    sourceDeb822EnabledCombo = new QComboBox();
    sourceDeb822EnabledCombo->setObjectName("sourceDeb822EnabledCombo");
    sourceDeb822EnabledCombo->addItem("默认（不写入）", QString());
    sourceDeb822EnabledCombo->addItem("yes", QStringLiteral("yes"));
    sourceDeb822EnabledCombo->addItem("no", QStringLiteral("no"));
    deb822Layout->addRow("启用：", sourceDeb822EnabledCombo);

    QWidget *extraFieldPanel = new QWidget();
    QVBoxLayout *extraFieldLayout = new QVBoxLayout(extraFieldPanel);
    extraFieldLayout->setContentsMargins(0, 0, 0, 0);
    extraFieldLayout->setSpacing(4);

    sourceDeb822ExtraTable = new QTableWidget(0, 2);
    sourceDeb822ExtraTable->setObjectName("sourceDeb822ExtraTable");
    sourceDeb822ExtraTable->setHorizontalHeaderLabels(QStringList() << "字段" << "值");
    sourceDeb822ExtraTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    sourceDeb822ExtraTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    sourceDeb822ExtraTable->verticalHeader()->setVisible(false);
    sourceDeb822ExtraTable->setMinimumHeight(90);
    extraFieldLayout->addWidget(sourceDeb822ExtraTable);

    QHBoxLayout *extraFieldButtons = new QHBoxLayout();
    extraFieldButtons->setSpacing(6);
    sourceAddFieldButton = new QPushButton("添加字段");
    sourceAddFieldButton->setObjectName("sourceAddFieldButton");
    extraFieldButtons->addWidget(sourceAddFieldButton);
    sourceRemoveFieldButton = new QPushButton("移除字段");
    sourceRemoveFieldButton->setObjectName("sourceRemoveFieldButton");
    extraFieldButtons->addWidget(sourceRemoveFieldButton);
    extraFieldButtons->addStretch();
    extraFieldLayout->addLayout(extraFieldButtons);

    deb822Layout->addRow("其他字段：", extraFieldPanel);
    sourceFormStack->addWidget(deb822Form);

    sourceEditorLayout->addWidget(sourceFormStack, 1);

    sourceSplitter->addWidget(sourceEditorPanel);
    sourceSplitter->setStretchFactor(0, 1);
    sourceSplitter->setStretchFactor(1, 2);
    sourceSplitter->setSizes(QList<int>() << 360 << 720);
    sourcesLayout->addWidget(sourceSplitter, 1);

    sourceHintLabel = new QLabel(
                "提示：源条目使用表单编辑，文件中的注释与未知字段会原样保留；保存前会按格式校验。"
                "新建格式由 apt 版本与现有 .sources 源自动决定；"
                "「转为 deb822」调用 apt modernize-sources 转换所有一行式源。"
                "源文件修改只影响 APT 配置，不会自动更新缓存；"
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
    connect(sourceConvertButton, &QPushButton::clicked, this, &MainWindow::convertSourceFormats);
    connect(sourceSaveButton, &QPushButton::clicked, this, &MainWindow::saveSourceFile);
    connect(sourceToggleButton, &QPushButton::clicked, this, &MainWindow::toggleSourceFile);
    connect(sourceDeleteButton, &QPushButton::clicked, this, &MainWindow::deleteSourceFile);
    connect(sourceTable, &QTableWidget::itemSelectionChanged,
            this, &MainWindow::onSourceSelectionChanged);
    connect(sourceEntryCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onSourceEntryChanged);
    connect(sourceAddEntryButton, &QPushButton::clicked,
            this, &MainWindow::addSourceEntry);
    connect(sourceRemoveEntryButton, &QPushButton::clicked,
            this, &MainWindow::removeSourceEntry);

    connect(sourceOneLineTypeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onSourceFormChanged);
    connect(sourceOneLineOptionsEdit, &QLineEdit::textChanged,
            this, &MainWindow::onSourceFormChanged);
    connect(sourceOneLineUriEdit, &QLineEdit::textChanged,
            this, &MainWindow::onSourceFormChanged);
    connect(sourceOneLineSuiteEdit, &QLineEdit::textChanged,
            this, &MainWindow::onSourceFormChanged);
    connect(sourceOneLineComponentsEdit, &QLineEdit::textChanged,
            this, &MainWindow::onSourceFormChanged);
    connect(sourceDeb822TypesCombo, &QComboBox::currentTextChanged,
            this, &MainWindow::onSourceFormChanged);
    connect(sourceDeb822UrisEdit, &QLineEdit::textChanged,
            this, &MainWindow::onSourceFormChanged);
    connect(sourceDeb822SuitesEdit, &QLineEdit::textChanged,
            this, &MainWindow::onSourceFormChanged);
    connect(sourceDeb822ComponentsEdit, &QLineEdit::textChanged,
            this, &MainWindow::onSourceFormChanged);
    connect(sourceDeb822SignedByEdit, &QLineEdit::textChanged,
            this, &MainWindow::onSourceFormChanged);
    connect(sourceDeb822EnabledCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onSourceFormChanged);
    connect(sourceDeb822ExtraTable, &QTableWidget::itemChanged, this,
            [this](QTableWidgetItem *) { onSourceFormChanged(); });
    connect(sourceAddFieldButton, &QPushButton::clicked, this, [this]() {
        if (!m_sourceLoaded || m_currentSourceEntry < 0) {
            return;
        }
        const int row = sourceDeb822ExtraTable->rowCount();
        sourceDeb822ExtraTable->insertRow(row);
        sourceDeb822ExtraTable->setItem(row, 0, new QTableWidgetItem());
        sourceDeb822ExtraTable->setItem(row, 1, new QTableWidgetItem());
        sourceDeb822ExtraTable->editItem(sourceDeb822ExtraTable->item(row, 0));
        onSourceFormChanged();
    });
    connect(sourceRemoveFieldButton, &QPushButton::clicked, this, [this]() {
        if (!m_sourceLoaded || sourceDeb822ExtraTable->currentRow() < 0) {
            return;
        }
        sourceDeb822ExtraTable->removeRow(sourceDeb822ExtraTable->currentRow());
        onSourceFormChanged();
    });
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
    connect(sourceManager, &SourceManager::sourcesModernized,
            this, &MainWindow::onSourcesModernized);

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
    m_listedSourceFiles = files;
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
        }
    }

    if (files.isEmpty()) {
        m_currentSourceFile.clear();
        m_sourceDirty = false;
        m_sourceLoaded = false;
        m_sourceDocument = SourceDocument::Document();
        m_currentSourceEntry = -1;
        m_loadingSource = true;
        updateSourceEntryCombo();
        loadSourceEntry(-1);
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
    m_sourceDocument = SourceDocument::Document();
    m_currentSourceEntry = -1;
    m_loadingSource = true;
    updateSourceEntryCombo();
    loadSourceEntry(-1);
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

void MainWindow::onSourceEntryChanged(int index)
{
    if (m_loadingSource || !m_sourceLoaded || index < 0) {
        return;
    }
    syncSourceEntryFromWidgets();

    m_loadingSource = true;
    m_currentSourceEntry = index;
    loadSourceEntry(index);
    m_loadingSource = false;
    updateSourceFormatInfo();
    updateSourceButtons();
}

void MainWindow::addSourceEntry()
{
    if (!m_sourceLoaded
            || (m_sourceDocument.format != SourceFormat::Format::OneLine
                && m_sourceDocument.format != SourceFormat::Format::Deb822)) {
        return;
    }
    syncSourceEntryFromWidgets();
    m_sourceDocument.entries.append(SourceDocument::makeEntry(m_sourceDocument.format));
    m_currentSourceEntry = m_sourceDocument.entries.size() - 1;

    m_loadingSource = true;
    updateSourceEntryCombo();
    sourceEntryCombo->setCurrentIndex(m_currentSourceEntry);
    loadSourceEntry(m_currentSourceEntry);
    m_loadingSource = false;

    m_sourceDirty = true;
    updateSourceFormatInfo();
    updateSourceButtons();
    if (m_sourceDocument.format == SourceFormat::Format::Deb822) {
        sourceDeb822UrisEdit->setFocus();
    } else {
        sourceOneLineUriEdit->setFocus();
    }
}

void MainWindow::removeSourceEntry()
{
    const int index = sourceEntryCombo->currentIndex();
    if (!m_sourceLoaded || index < 0 || index >= m_sourceDocument.entries.size()) {
        return;
    }
    m_sourceDocument.entries.removeAt(index);
    const int next = qMin(index, m_sourceDocument.entries.size() - 1);
    m_currentSourceEntry = next;

    m_loadingSource = true;
    updateSourceEntryCombo();
    if (next >= 0) {
        sourceEntryCombo->setCurrentIndex(next);
    }
    loadSourceEntry(next);
    m_loadingSource = false;

    m_sourceDirty = true;
    updateSourceFormatInfo();
    updateSourceButtons();
}

void MainWindow::onSourceFormChanged()
{
    if (m_loadingSource || !m_sourceLoaded || m_currentSourceEntry < 0) {
        return;
    }
    syncSourceEntryFromWidgets();
    if (m_currentSourceEntry < sourceEntryCombo->count()) {
        const QSignalBlocker blocker(sourceEntryCombo);
        sourceEntryCombo->setItemText(
                    m_currentSourceEntry,
                    SourceDocument::entryLabel(m_sourceDocument, m_currentSourceEntry));
    }
    m_sourceDirty = true;
    updateSourceFormatInfo();
    updateSourceButtons();
}

void MainWindow::updateSourceEntryCombo()
{
    const QSignalBlocker blocker(sourceEntryCombo);
    sourceEntryCombo->clear();
    for (int i = 0; i < m_sourceDocument.entries.size(); ++i) {
        sourceEntryCombo->addItem(SourceDocument::entryLabel(m_sourceDocument, i));
    }
    sourceEntryCombo->setEnabled(!m_sourceDocument.entries.isEmpty());
}

void MainWindow::loadSourceEntry(int index)
{
    const bool valid = index >= 0 && index < m_sourceDocument.entries.size();
    const bool deb822 = m_sourceDocument.format == SourceFormat::Format::Deb822;

    QSignalBlocker blockerOneLineType(sourceOneLineTypeCombo);
    QSignalBlocker blockerOptions(sourceOneLineOptionsEdit);
    QSignalBlocker blockerOneLineUri(sourceOneLineUriEdit);
    QSignalBlocker blockerOneLineSuite(sourceOneLineSuiteEdit);
    QSignalBlocker blockerOneLineComponents(sourceOneLineComponentsEdit);
    QSignalBlocker blockerDeb822Types(sourceDeb822TypesCombo);
    QSignalBlocker blockerDeb822Uris(sourceDeb822UrisEdit);
    QSignalBlocker blockerDeb822Suites(sourceDeb822SuitesEdit);
    QSignalBlocker blockerDeb822Components(sourceDeb822ComponentsEdit);
    QSignalBlocker blockerDeb822SignedBy(sourceDeb822SignedByEdit);
    QSignalBlocker blockerDeb822Enabled(sourceDeb822EnabledCombo);
    QSignalBlocker blockerExtraTable(sourceDeb822ExtraTable);

    if (!valid) {
        sourceOneLineTypeCombo->setCurrentIndex(0);
        sourceOneLineOptionsEdit->clear();
        sourceOneLineUriEdit->clear();
        sourceOneLineSuiteEdit->clear();
        sourceOneLineComponentsEdit->clear();
        sourceDeb822TypesCombo->setEditText(QStringLiteral("deb"));
        sourceDeb822UrisEdit->clear();
        sourceDeb822SuitesEdit->clear();
        sourceDeb822ComponentsEdit->clear();
        sourceDeb822SignedByEdit->clear();
        sourceDeb822EnabledCombo->setCurrentIndex(0);
        sourceDeb822ExtraTable->setRowCount(0);
        setSourceFormEnabled(false);
        return;
    }

    const SourceDocument::Entry &entry = m_sourceDocument.entries.at(index);
    if (deb822) {
        sourceDeb822TypesCombo->setEditText(entry.types);
        sourceDeb822UrisEdit->setText(entry.uris);
        sourceDeb822SuitesEdit->setText(entry.suites);
        sourceDeb822ComponentsEdit->setText(entry.deb822Components);
        sourceDeb822SignedByEdit->setText(entry.signedBy);
        int enabledIndex = sourceDeb822EnabledCombo->findData(entry.enabled);
        if (enabledIndex < 0) {
            if (!entry.enabled.isEmpty()) {
                sourceDeb822EnabledCombo->addItem(entry.enabled, entry.enabled);
                enabledIndex = sourceDeb822EnabledCombo->count() - 1;
            } else {
                enabledIndex = 0;
            }
        }
        sourceDeb822EnabledCombo->setCurrentIndex(enabledIndex);
        sourceDeb822ExtraTable->setRowCount(entry.extraFields.size());
        for (int row = 0; row < entry.extraFields.size(); ++row) {
            sourceDeb822ExtraTable->setItem(
                        row, 0, new QTableWidgetItem(entry.extraFields.at(row).first));
            sourceDeb822ExtraTable->setItem(
                        row, 1, new QTableWidgetItem(entry.extraFields.at(row).second));
        }
        sourceFormStack->setCurrentIndex(1);
    } else {
        int typeIndex = sourceOneLineTypeCombo->findData(entry.type);
        sourceOneLineTypeCombo->setCurrentIndex(typeIndex >= 0 ? typeIndex : 0);
        sourceOneLineOptionsEdit->setText(entry.options);
        sourceOneLineUriEdit->setText(entry.uri);
        sourceOneLineSuiteEdit->setText(entry.suite);
        sourceOneLineComponentsEdit->setText(entry.components);
        sourceFormStack->setCurrentIndex(0);
    }
    setSourceFormEnabled(true);
}

void MainWindow::syncSourceEntryFromWidgets()
{
    if (m_currentSourceEntry < 0
            || m_currentSourceEntry >= m_sourceDocument.entries.size()) {
        return;
    }

    SourceDocument::Entry &entry = m_sourceDocument.entries[m_currentSourceEntry];
    if (m_sourceDocument.format == SourceFormat::Format::Deb822) {
        entry.types = sourceDeb822TypesCombo->currentText().trimmed();
        entry.uris = sourceDeb822UrisEdit->text().trimmed();
        entry.suites = sourceDeb822SuitesEdit->text().trimmed();
        entry.deb822Components = sourceDeb822ComponentsEdit->text().trimmed();
        entry.signedBy = sourceDeb822SignedByEdit->text().trimmed();
        entry.enabled = sourceDeb822EnabledCombo->currentData().toString();
        entry.extraFields.clear();
        for (int row = 0; row < sourceDeb822ExtraTable->rowCount(); ++row) {
            QTableWidgetItem *nameItem = sourceDeb822ExtraTable->item(row, 0);
            QTableWidgetItem *valueItem = sourceDeb822ExtraTable->item(row, 1);
            const QString name = nameItem ? nameItem->text().trimmed() : QString();
            const QString value = valueItem ? valueItem->text().trimmed() : QString();
            if (name.isEmpty() && value.isEmpty()) {
                continue;
            }
            entry.extraFields.append(qMakePair(name, value));
        }
    } else {
        entry.type = sourceOneLineTypeCombo->currentData().toString();
        entry.options = sourceOneLineOptionsEdit->text().trimmed();
        entry.uri = sourceOneLineUriEdit->text().trimmed();
        entry.suite = sourceOneLineSuiteEdit->text().trimmed();
        entry.components = sourceOneLineComponentsEdit->text().trimmed();
    }
}

void MainWindow::setSourceFormEnabled(bool enabled)
{
    sourceFormStack->setEnabled(enabled);
    sourceAddFieldButton->setEnabled(enabled
            && m_sourceDocument.format == SourceFormat::Format::Deb822);
    sourceRemoveFieldButton->setEnabled(enabled
            && m_sourceDocument.format == SourceFormat::Format::Deb822);
}

QString MainWindow::serializedSourceContent()
{
    syncSourceEntryFromWidgets();
    return SourceDocument::serialize(m_sourceDocument);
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
    const QString content = serializedSourceContent();
    QString validationError;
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

    // 格式不再由用户手选：apt 支持 deb822 且系统已有 .sources 源时才新建 deb822
    const QString aptVersion = aptVersionText();
    const SourceFormat::Format format =
            SourceFormat::preferredNewFileFormat(aptVersion, m_listedSourceFiles);

    QDialog dialog(this);
    dialog.setWindowTitle("新建源文件");
    QFormLayout *dialogLayout = new QFormLayout(&dialog);
    dialogLayout->setHorizontalSpacing(12);
    dialogLayout->setVerticalSpacing(8);

    QLineEdit *nameEdit = new QLineEdit(&dialog);
    nameEdit->setPlaceholderText("例如 ubuntu 或 vendor，不含扩展名");
    dialogLayout->addRow("文件名：", nameEdit);

    QString formatReason;
    if (format == SourceFormat::Format::Deb822) {
        formatReason = QStringLiteral(
                    "apt 支持 deb822，且系统中已有 .sources 源，将使用 deb822（.sources）。");
    } else if (!SourceFormat::aptSupportsDeb822(aptVersion)) {
        formatReason = QStringLiteral(
                    "当前 apt 版本不支持 deb822，将使用一行式（.list）。");
    } else {
        formatReason = QStringLiteral(
                    "系统中尚无 .sources 源，将使用一行式（.list）。");
    }
    QLabel *formatLabel = new QLabel(formatReason, &dialog);
    formatLabel->setObjectName("sourceNewFormatLabel");
    formatLabel->setWordWrap(true);
    formatLabel->setStyleSheet("color: #666;");
    dialogLayout->addRow("格式：", formatLabel);

    QDialogButtonBox *buttons = new QDialogButtonBox(
                QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    dialogLayout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    QString name = nameEdit->text().trimmed();
    if (name.isEmpty()) {
        QMessageBox::warning(this, "警告", "文件名不能为空");
        return;
    }
    if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))
            || name.startsWith(QLatin1Char('.'))) {
        QMessageBox::warning(this, "警告", "文件名不能包含路径分隔符或以点开头");
        return;
    }

    const bool deb822 = format == SourceFormat::Format::Deb822;
    bool disabled = false;
    if (name.endsWith(QLatin1String(".disabled"))) {
        disabled = true;
        name.chop(QStringLiteral(".disabled").size());
    }
    if (name.endsWith(QLatin1String(".sources"))) {
        name.chop(QStringLiteral(".sources").size());
    } else if (name.endsWith(QLatin1String(".list"))) {
        name.chop(QStringLiteral(".list").size());
    }
    if (name.isEmpty()) {
        QMessageBox::warning(this, "警告", "文件名不能为空");
        return;
    }

    name += deb822 ? QStringLiteral(".sources") : QStringLiteral(".list");
    if (disabled) {
        name += QStringLiteral(".disabled");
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
    m_sourceDocument = SourceDocument::Document();
    m_sourceDocument.format = format;
    m_sourceDocument.entries.append(SourceDocument::makeEntry(format));
    m_currentSourceEntry = 0;
    m_sourceDirty = false;

    m_loadingSource = true;
    updateSourceEntryCombo();
    sourceEntryCombo->setCurrentIndex(0);
    loadSourceEntry(0);
    m_loadingSource = false;
    {
        const QSignalBlocker blocker(sourceTable);
        sourceTable->clearSelection();
        sourceTable->setCurrentCell(-1, -1);
    }
    updateSourceFormatInfo();
    updateSourceButtons();
    if (deb822) {
        sourceDeb822UrisEdit->setFocus();
    } else {
        sourceOneLineUriEdit->setFocus();
    }
    showStatusMessage(QString("新建 %1 源文件 %2，请填写条目字段后点击“保存”")
                      .arg(SourceFormat::displayName(format), file));
}

void MainWindow::convertSourceFormats()
{
    if (!SourceFormat::aptSupportsModernizeSources(aptVersionText())) {
        QMessageBox::information(
                    this, "无法转换",
                    "当前 apt 版本不支持 modernize-sources，"
                    "请升级 apt（至少 2.9.26）后再使用一键转换。");
        return;
    }
    if (m_currentSourceFile.isEmpty() || !m_sourceLoaded) {
        QMessageBox::information(this, "请选择源文件",
                                 "请先选择一个包含一行式源条目的文件，再执行转换。");
        return;
    }
    if (m_currentSourceFile.endsWith(QLatin1String(".disabled"))) {
        QMessageBox::information(this, "无需转换",
                                 "当前源文件已禁用，请先启用后再转换。");
        return;
    }
    if (m_sourceDocument.format != SourceFormat::Format::OneLine) {
        QMessageBox::information(this, "无需转换",
                                 "当前文件不是一行式源文件，无需转换。");
        return;
    }
    if (m_sourceDocument.entries.isEmpty()) {
        QMessageBox::information(this, "无需转换",
                                 "当前文件没有一行式源条目（空文件或仅含注释），无需转换。");
        return;
    }

    if (m_sourceDirty) {
        const int result = QMessageBox::question(
                    this, "未保存的修改",
                    "转换会重新读取源文件，当前未保存的修改将丢失，是否继续？",
                    QMessageBox::Yes | QMessageBox::No);
        if (result != QMessageBox::Yes) {
            return;
        }
        m_sourceDirty = false;
    }

    const int result = QMessageBox::question(
                this, "转换源格式",
                "将调用 apt modernize-sources，把 sources.list 和 sources.list.d 下的"
                "所有一行式源转换为 deb822（.sources）。\n\n"
                "原文件会保存为 .list.bak；除 signed-by/trusted 之外的方括号选项"
                "可能需要手动迁移。\n\n是否继续？",
                QMessageBox::Yes | QMessageBox::No);
    if (result != QMessageBox::Yes) {
        return;
    }

    showStatusMessage("正在调用 apt modernize-sources 转换源格式...");
    updateSourceButtons();
    sourceManager->modernizeSources();
}

void MainWindow::onSourcesModernized(const QStringList &newFiles, const QString &error)
{
    if (!error.isEmpty()) {
        showStatusMessage(QString("转换源格式失败: %1").arg(error));
        QMessageBox::warning(this, "转换失败", error);
        updateSourceButtons();
        return;
    }
    if (newFiles.isEmpty()) {
        // 纯注释的 .list 会被 apt 移除并仅留下 .bak，不会生成 .sources
        m_sourceDirty = false;
        refreshSourceFiles();
        showStatusMessage("apt 没有生成新的 .sources 文件，原文件已保留为 .bak（如有）");
        return;
    }

    // 当前文件若被转换，刷新后优先选中对应的新文件；否则保留当前选择
    QString target;
    if (m_currentSourceFile == QLatin1String("sources.list")) {
        target = QStringLiteral("sources.list.d/moved-from-main.sources");
    } else if (m_currentSourceFile.endsWith(QLatin1String(".list"))) {
        target = m_currentSourceFile.left(m_currentSourceFile.size()
                                          - QStringLiteral(".list").size())
                + QStringLiteral(".sources");
    }
    if (!target.isEmpty()) {
        m_currentSourceFile = newFiles.contains(target) ? target : newFiles.first();
    }

    m_sourceDirty = false;
    m_sourceLoaded = false;
    m_sourceDocument = SourceDocument::Document();
    m_currentSourceEntry = -1;
    refreshSourceFiles();
    showStatusMessage(QString("已转换 %1 个源文件为 deb822").arg(newFiles.size()));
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
        m_sourceDocument = SourceDocument::Document();
        m_currentSourceEntry = -1;
        m_loadingSource = true;
        updateSourceEntryCombo();
        loadSourceEntry(-1);
        m_loadingSource = false;
        updateSourceFormatInfo();
        updateSourceButtons();
        showStatusMessage(QString("读取 %1 失败: %2").arg(file, error));
        return;
    }

    SourceDocument::Document document;
    QString parseError;
    if (!SourceDocument::parse(file, content, &document, &parseError)) {
        m_sourceLoaded = false;
        m_sourceDocument = SourceDocument::Document();
        m_sourceDocument.format = SourceFormat::detect(file, content);
        m_currentSourceEntry = -1;
        m_loadingSource = true;
        updateSourceEntryCombo();
        loadSourceEntry(-1);
        m_loadingSource = false;
        updateSourceFormatInfo();
        updateSourceButtons();
        showStatusMessage(QString("解析 %1 失败: %2").arg(file, parseError));
        QMessageBox::warning(this, "无法解析源文件", parseError);
        return;
    }

    m_sourceDocument = document;
    m_sourceDirty = false;
    m_sourceLoaded = true;
    m_currentSourceEntry = m_sourceDocument.entries.isEmpty() ? -1 : 0;
    m_loadingSource = true;
    updateSourceEntryCombo();
    if (m_currentSourceEntry >= 0) {
        sourceEntryCombo->setCurrentIndex(m_currentSourceEntry);
    }
    loadSourceEntry(m_currentSourceEntry);
    m_loadingSource = false;
    updateSourceFormatInfo();
    updateSourceButtons();
    if (m_sourceDocument.entries.isEmpty()) {
        showStatusMessage(QString("已加载 %1，暂无源条目，可点击“添加条目”").arg(file));
    } else {
        showStatusMessage(QString("已加载 %1").arg(file));
    }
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
            m_sourceDocument = SourceDocument::Document();
            m_currentSourceEntry = -1;
            m_loadingSource = true;
            updateSourceEntryCombo();
            loadSourceEntry(-1);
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

    const QString path = m_currentSourceFile;
    SourceFormat::Format format = m_sourceDocument.format;
    if (format == SourceFormat::Format::Unknown) {
        format = SourceFormat::detect(path);
    }
    const int count = m_sourceDocument.entries.size();

    // 空文件或仅含注释的 sources.list 在新版系统中很常见，不应显示为“一行式”
    QString formatName = SourceFormat::displayName(format);
    if (m_sourceLoaded && count == 0
            && (format == SourceFormat::Format::OneLine
                || format == SourceFormat::Format::Deb822)) {
        formatName = SourceFormat::displayName(SourceFormat::Format::Empty);
    }

    // 选中文件的实际格式已知时，同步更新列表中的格式列
    if (m_sourceLoaded) {
        for (int row = 0; row < sourceTable->rowCount(); ++row) {
            QTableWidgetItem *nameItem = sourceTable->item(row, 0);
            QTableWidgetItem *formatItem = sourceTable->item(row, 1);
            if (nameItem && formatItem
                    && nameItem->data(Qt::UserRole).toString() == path) {
                formatItem->setText(formatName);
                break;
            }
        }
    }

    const bool enabled = !path.endsWith(QLatin1String(".disabled"));
    sourceFormatLabel->setText(
                QStringLiteral("%1  ·  %2  ·  %3 个条目  ·  %4")
                .arg(path, formatName)
                .arg(count)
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
    const bool hasEntry = m_currentSourceEntry >= 0
            && m_currentSourceEntry < m_sourceDocument.entries.size();
    const bool structuredFormat = m_sourceDocument.format == SourceFormat::Format::OneLine
            || m_sourceDocument.format == SourceFormat::Format::Deb822;

    const bool canModernize = SourceFormat::aptSupportsModernizeSources(aptVersionText());
    const bool convertible = canConvertCurrentSource();

    sourceTable->setEnabled(!mutating);
    sourceRefreshButton->setEnabled(!mutating);
    sourceNewButton->setEnabled(!mutating);
    sourceConvertButton->setEnabled(!mutating && canModernize && convertible);
    if (!canModernize) {
        sourceConvertButton->setToolTip(
                    "当前 apt 版本不支持 modernize-sources（需要 2.9.26 及以上）");
    } else if (!hasFile || !m_sourceLoaded) {
        sourceConvertButton->setToolTip("请先选择一个包含一行式源条目的文件");
    } else if (m_currentSourceFile.endsWith(QLatin1String(".disabled"))) {
        sourceConvertButton->setToolTip("当前源文件已禁用，启用后才能转换");
    } else if (m_sourceDocument.format != SourceFormat::Format::OneLine) {
        sourceConvertButton->setToolTip("当前文件不是一行式源，无需转换");
    } else if (m_sourceDocument.entries.isEmpty()) {
        sourceConvertButton->setToolTip("当前文件没有一行式源条目，无需转换");
    } else {
        sourceConvertButton->setToolTip(
                    "使用 apt modernize-sources 将所有 .list 源转换为 .sources，"
                    "原文件保留为 .list.bak");
    }
    sourceSaveButton->setEnabled(hasFile && m_sourceLoaded && m_sourceDirty && !mutating);
    sourceToggleButton->setEnabled(hasFile && listed && !mutating);
    sourceDeleteButton->setEnabled(hasFile && listed && !mutating
                                   && !isMainSourceFile(m_currentSourceFile));
    sourceEntryCombo->setEnabled(!mutating && !m_sourceDocument.entries.isEmpty());
    sourceAddEntryButton->setEnabled(!mutating && m_sourceLoaded && structuredFormat);
    sourceRemoveEntryButton->setEnabled(!mutating && m_sourceLoaded && hasEntry);
    sourceFormStack->setEnabled(!mutating && m_sourceLoaded && hasEntry);
    sourceAddFieldButton->setEnabled(!mutating && m_sourceLoaded && hasEntry
            && m_sourceDocument.format == SourceFormat::Format::Deb822);
    sourceRemoveFieldButton->setEnabled(!mutating && m_sourceLoaded && hasEntry
            && m_sourceDocument.format == SourceFormat::Format::Deb822);
    sourceToggleButton->setText(
                hasFile && m_currentSourceFile.endsWith(QLatin1String(".disabled"))
                ? QStringLiteral("启用") : QStringLiteral("禁用"));
}

QString MainWindow::aptVersionText()
{
    if (m_aptVersionText.isEmpty()) {
        m_aptVersionText = packageManager->aptVersion();
    }
    return m_aptVersionText;
}

bool MainWindow::canConvertCurrentSource() const
{
    // 只有当前选中、已加载且确实包含一行式条目的启用文件才允许转换。
    // 空 sources.list 或纯注释文件不算“包含一行式写法”。
    if (m_currentSourceFile.isEmpty() || !m_sourceLoaded) {
        return false;
    }
    if (m_currentSourceFile.endsWith(QLatin1String(".disabled"))) {
        return false;
    }
    if (m_sourceDocument.format != SourceFormat::Format::OneLine) {
        return false;
    }
    return !m_sourceDocument.entries.isEmpty();
}

void MainWindow::updateAboutInfo()
{
    if (m_aptVersionLoaded || !aptVersionLabel) {
        return;
    }
    aptVersionLabel->setText(aptVersionText());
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
