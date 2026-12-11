#include <QApplication>
#include <QGuiApplication>
#include <QTextCodec>
#include <QtGlobal>
#include "mainwindow.h"

int main(int argc, char *argv[])
{
    // 必须在 QApplication 构造前启用，否则 Qt5 会按 96 DPI 渲染，
    // 在高分辨率/分数缩放的屏幕上窗口和字体会显得过小或模糊。
    QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    // 125%/150% 等分数缩放不再被强制舍入为 1x 或 2x。
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
            Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#endif

    QApplication a(argc, argv);
    QCoreApplication::setApplicationVersion(QStringLiteral(FDEBM_VERSION));
    QTextCodec::setCodecForLocale(QTextCodec::codecForName("UTF-8"));

    MainWindow w;
    w.show();
    // 启动时先申请一次 polkit 授权，助手会在本次连接内缓存授权结果，
    // 后续安装/卸载/更新操作无需重复输入密码。
    w.requestStartupAuthorization();

    return a.exec();
}
