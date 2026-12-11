// 福瑞音乐 - 桌面与移动共用的 QML 入口
#include "core/QtCompat.h"
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <QtGlobal>

#include "../core/AppController.h"
#include "../core/AuthManager.h"
#include "../core/BrowserController.h"
#include "../core/HttpClient.h"
#include "../core/Library.h"
#include "../core/Logger.h"
#include "../core/Diagnostics.h"
#include "../core/Feedback.h"
#include "../core/ScriptEngine.h"
#include "../core/Settings.h"
#include "../core/SourceManager.h"
#include "../core/UpdateChecker.h"
#include "../core/UserApi.h"
#include "../core/Version.h"
#include "GlyphImageProvider.h"
#include "AndroidMediaSession.h"
#include "PlatformAdapter.h"
#include "ThemeManager.h"
#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
#include "TrayController.h"
#include <QApplication>
#include <QDir>
#include <QLocalServer>
#include <QLocalSocket>
#include <QWindow>
#endif
#ifdef FURUI_HAVE_WEBVIEW
#include <QtWebView/qtwebviewfunctions.h>
#endif
#ifdef FURUI_HAVE_FFMPEG
#include "FfmpegVideoPlayer.h"
#endif
#ifdef FURUI_HAVE_BREAKPAD
#include "thirdparty/breakpad/crashhandler.h"
#include "core/Settings.h"
#include <QDir>
#endif

#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
// ---------------- 单实例 ----------------
// 再次启动时新进程只把已有窗口带到前台再退出，避免两个播放器抢同一个媒体设备、
// 同时往同一份设置/数据库里写。实现用 Qt 的本地套接字（Windows 命名管道 /
// Unix domain socket），跨平台行为一致。
// Android/iOS 由系统保证单实例（再点图标只是把任务切回前台），不参与这段逻辑。
static QString instanceSocketName()
{
    // Linux/macOS 的套接字文件落在 /tmp 这类共享目录，带上用户主目录的摘要，
    // 避免同一台机器的两个用户互相顶掉对方。
    // 注意不能用 qHash(QString)：Qt5 与 Qt6 的哈希实现不同，同一台机器上
    // 两个版本会算出不同的名字，出现「Qt5 和 Qt6 各起一个」的双实例。
    // SHA-256 截断在版本间稳定，也不会把用户名写进套接字名。
    const QByteArray digest = QCryptographicHash::hash(QDir::homePath().toUtf8(),
                                                       QCryptographicHash::Sha256).toHex();
    return QStringLiteral("FuruiMusic-%1").arg(QString::fromLatin1(digest.left(16)));
}

// 把已经运行的那个实例的窗口显示出来（最小化则还原）
static void raiseExistingWindow()
{
    const QWindowList windows = QGuiApplication::topLevelWindows();
    for (QWindow *w : windows) {
        // 托盘里可能还有 ToolTip/Popup 这类附属窗口，只认主窗口
        if (!qobject_cast<QQuickWindow *>(w))
            continue;
        // 从托盘/最小化状态恢复；正常显示时只置前
        if (!w->isVisible() || w->visibility() == QWindow::Minimized)
            w->showNormal();
        w->raise();
        w->requestActivate();
        return;
    }
}

// true = 本进程是主实例，继续启动；false = 已有实例，已请它置前，本进程应退出
static bool claimSingleInstance(QCoreApplication &app)
{
    // 自检/开发期要并行跑两个实例时用 FURUI_MULTI_INSTANCE=1 跳过
    if (!qEnvironmentVariableIsEmpty("FURUI_MULTI_INSTANCE"))
        return true;

    const QString name = instanceSocketName();
    QLocalSocket probe;
    probe.connectToServer(name);
    if (probe.waitForConnected(300)) {
        probe.write("raise");
        probe.flush();
        probe.waitForBytesWritten(300);
        return false;
    }
    // 上次异常退出可能留下套接字文件（Unix）：先清理再监听
    QLocalServer::removeServer(name);
    auto *server = new QLocalServer(&app);
    // UserAccessOption：只允许同一用户连接（Unix 下是 0600 权限）
    server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!server->listen(name)) {
        // 监听失败（权限/名字被占用）不阻断启动：单实例只是体验优化，不能因此打不开
        Furui::Logger::write(QStringLiteral("W"),
                             QStringLiteral("单实例套接字监听失败：%1").arg(server->errorString()));
        return true;
    }
    QObject::connect(server, &QLocalServer::newConnection, server, [server] {
        while (QLocalSocket *s = server->nextPendingConnection()) {
            QObject::connect(s, &QLocalSocket::disconnected, s, &QLocalSocket::deleteLater);
            raiseExistingWindow();
        }
    });
    return true;
}
#endif

int main(int argc, char *argv[])
{
#if defined(Q_OS_ANDROID)
    // x86/x86_64 模拟器（逍遥/MuMu 等）用 Intel houdini / nativebridge 转译执行
    // arm64 二进制。QV4 的 JavaScript JIT 把函数编译成 arm64 机器码写进匿名可执行页，
    // 再交给 houdini 转译执行 —— 这条路径会在转译层上 SIGSEGV：实测 tombstone 的
    // fault addr 0xdead0000（QV4 JIT 陷阱），崩溃栈里 352 处 (deleted) 匿名 JIT 页 +
    // 186 处 libhoudini.so；真机 arm64 原生执行没有这个问题。
    // Qt 官方提供 QV4_FORCE_INTERPRETER 让所有 JS 走解释器（功能一致，仅 JS 执行变慢），
    // 只在检测到转译层时启用，真机保持 JIT 性能。必须在 QQmlEngine 创建前设置，
    // 故放在 main 最开头。检测 libhoudini.so 是否在自身进程映射中，最可靠。
    {
        QFile procMaps(QStringLiteral("/proc/self/maps"));
        if (procMaps.open(QIODevice::ReadOnly)) {
            const QByteArray maps = procMaps.readAll();
            if (maps.contains("houdini") || maps.contains("/arm64/nb/")) {
                qputenv("QV4_FORCE_INTERPRETER", "1");
                // Qt5 的 JIT 开关名不同，一并设置以兼容旧的 Android 构建
                qputenv("QT_QML_JIT", "0");
                qWarning("[furui] native bridge (houdini) detected: QML JIT disabled, interpreter forced");
            }
        }
    }
#endif
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QGuiApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    // Qt 5.15 默认把缩放因子四舍五入到整数档：125% 会被算成 1.0，界面因此
    // 比 Qt6 版小一圈。改成 PassThrough，保留 1.25 这类非整数比例。
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#endif

#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    QGuiApplication app(argc, argv);
#else
    // 桌面端用 QApplication：系统托盘（QSystemTrayIcon / QMenu）依赖 Widgets
    QApplication app(argc, argv);
#endif
    QGuiApplication::setApplicationName(QStringLiteral("福瑞音乐"));
    QGuiApplication::setOrganizationName(QStringLiteral("Furui"));

#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
    // 单实例必须在任何初始化（日志、数据库、托盘、QML）之前判定：
    // 第二个进程只负责通知主实例置前，然后立刻退出，不再碰共享的媒体设备与数据文件
    if (!claimSingleInstance(app))
        return 0;
#endif

#ifdef FURUI_HAVE_BREAKPAD
    // 崩溃转储 handler 越早装越好：拦截未捕获异常 / 信号，写出 minidump 到
    // <数据目录>/crashes。reportCrashesToSystem 保持默认 false，即不弹系统错误
    // 报告框，由我们的转储接管。Android/macOS 不编译此段（FURUI_HAVE_BREAKPAD 未定义）。
    const QString crashDir = []() -> QString {
        const QString dir = Furui::Settings::dataDir() + QStringLiteral("/crashes");
        QDir().mkpath(dir);
        Breakpad::CrashHandler::instance()->Init(dir);
        return dir;
    }();
#endif

#ifdef FURUI_HAVE_WEBVIEW
    // 自编译 / 随包部署的 QtWebView 后端放在 <exe>/plugins/webview/，
    // 开发期 Qt 的默认插件路径还指向 Qt 安装目录，必须显式补一条。
    QCoreApplication::addLibraryPath(QCoreApplication::applicationDirPath()
                                     + QStringLiteral("/plugins"));
    // 必须在 QGuiApplication 之后、QML WebView 创建之前；Android 上会初始化系统 WebView。
    QtWebView::initialize();
#endif

    // 代理策略必须在 QML 引擎创建前确定：QML 的 Image / 音频走 Qt 默认的
    // QNetworkAccessManager，只认应用级代理。这里与 HttpClient 保持完全一致，
    // 设置为空时强制 NoProxy，避免 Android 上系统代理探测返回无效结果时
    // 封面全部报 “Proxy connection refused”。
    Furui::HttpClient::instance();

    // 运行日志：处理器要在门面单例创建前装好，启动期的告警才收得进来。
    // 是否落盘由设置决定；Android 默认开启 —— 车机 / 一体机没有 adb，用户遇到
    // 布局或播放异常时只能靠「设置页 → 诊断日志」把现场发回来，日志必须已经在那儿。
    Furui::Logger::install();
#ifdef Q_OS_ANDROID
    const bool logToFileDefault = true;
#else
    const bool logToFileDefault = false;
#endif
    Furui::Logger::instance()->setFileEnabled(
        Furui::Settings::boolean(QStringLiteral("logToFile"), logToFileDefault));
    Furui::Logger::write(QStringLiteral("I"),
                         QStringLiteral("启动 %1 v%2（Qt %3）")
                             .arg(QGuiApplication::applicationName(),
                                  QString::fromLatin1(FURUI_APP_VERSION),
                                  QString::fromLatin1(qVersion())));

    // Qt 6 在 Windows 默认使用原生样式，会忽略 QML 里自定义的 background/contentItem/handle；
    // 统一固定 Basic 样式，保证 Qt 5 / Qt 6 及各平台外观一致，也让控件完全可定制。
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    // 自绘无边框窗口不会自动继承 exe 图标：显式设置窗口图标，任务栏与 Alt+Tab 才能显示
    QIcon appIcon;
    static const int kIconSizes[] = {16, 24, 32, 48, 64, 128, 256, 512};
    for (int size : kIconSizes)
        appIcon.addFile(QStringLiteral(":/icons/app-%1.png").arg(size));
    QGuiApplication::setWindowIcon(appIcon);
    // Linux Wayland 用 desktop file 名匹配应用图标（与 CI AppImage 的 FuruiMusic.desktop 一致）
    QGuiApplication::setDesktopFileName(QStringLiteral("FuruiMusic"));

    // 应用名与数据目录确定后再创建门面单例
    Furui::PlatformAdapter platform;
    Furui::ThemeManager theme;
    // 截图/自检用：FURUI_THEME=light|dark 只影响本次运行，不写回设置
    if (!qEnvironmentVariableIsEmpty("FURUI_THEME"))
        theme.previewMode(qEnvironmentVariable("FURUI_THEME"));
    // 现场诊断对象必须声明在 engine 之前：局部对象按声明逆序析构，
    // 声明在 engine 后面会先于引擎销毁，而 QML 在析构过程中仍可能重新求值绑定，
    // 那时 diag 已是空指针，退出时刷出一堆 "Cannot read property ... of null"。
    Furui::Diagnostics diag;
    QQmlApplicationEngine engine;
    // Qt5 + 自编译 FFmpeg 后端才注册；Qt6 用官方 QtMultimedia 插件，不链接 FFmpeg。
    // MvMedia5Ffmpeg.qml 只会在 platform.ffmpegBackend 为 true 时被 Loader 加载。
#ifdef FURUI_HAVE_FFMPEG
    qmlRegisterType<Furui::FfmpegVideoPlayer>("FuruiMusic", 1, 0, "FfmpegVideoPlayer");
#endif
    // 图标统一由 C++ 侧栅格化，QML 里用 image://glyph/... 引用（见 GlyphIcon.qml）
    engine.addImageProvider(QStringLiteral("glyph"), new Furui::GlyphImageProvider);
    engine.rootContext()->setContextProperty(QStringLiteral("app"),
                                             Furui::AppController::instance());
    // app.exec() 返回前排空 Library FIFO，并由 DB worker 做最终 checkpoint/close/remove。
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [] {
        // 先取消并 join 脚本 worker，保持后续 Settings/Player/Library flush 顺序。
        Furui::ScriptEngine::shutdownWorkers();
        Furui::Library::instance()->shutdown();
    });
    // Android：把播放状态交给系统 MediaSession（通知栏/锁屏/耳机/车机控制），
    // 播放时以媒体前台服务常驻，避免后台被回收；其他平台为空实现
    Furui::AndroidMediaSession::install();
    engine.rootContext()->setContextProperty(QStringLiteral("platform"), &platform);
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    // 内置浏览器：QML 侧统一的 WebView 外壳 + 平台原生 Cookie 读取
    engine.rootContext()->setContextProperty(QStringLiteral("browser"),
                                             Furui::BrowserController::instance());
#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
    // 桌面端系统托盘：点 ✕ 可选择最小化到托盘 / 退出（可记住），托盘菜单可恢复窗口
    engine.rootContext()->setContextProperty(QStringLiteral("tray"),
                                             Furui::TrayController::instance());
#endif
    // 在线检测更新：设置页检查/下载/安装，QML 经 updater 属性访问
    engine.rootContext()->setContextProperty(QStringLiteral("updater"),
                                             Furui::UpdateChecker::instance());
    // 现场诊断：车机/一体机没有 adb，QML 把窗口、安全区、外壳、页面几何推给 diag，
    // 统一进日志；设置页可一键复制/分享整份报告（相当于远程取一次 adb 现场）。
    engine.rootContext()->setContextProperty(QStringLiteral("diag"), &diag);
    // 用户反馈：组内容（正文 + 截图 + 日志）并调起系统邮件客户端发到指定邮箱
    Furui::Feedback feedback;
    engine.rootContext()->setContextProperty(QStringLiteral("feedback"), &feedback);
    // QML 组件加载失败时 Qt 只在部分路径打印警告；排障时打开 FURUI_QML_WARN=1 可确保全量输出，
    // 否则 Loader 静默变成空壳（status=Error）很难定位。
    if (!qEnvironmentVariableIsEmpty("FURUI_QML_WARN")) {
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [](const QList<QQmlError> &ws) {
            for (const QQmlError &w : ws)
                fprintf(stderr, "[qml] %s\n", w.toString().toUtf8().constData());
        });
    }
    engine.load(QUrl(QStringLiteral("qrc:/qml/Main.qml")));

#ifdef FURUI_HAVE_WEBVIEW
    // FURUI_BROWSER_URL=<url> [FURUI_BROWSER_MODE=browse|login:netease]：
    // 无人值守验证内置浏览器（配 FURUI_CAPTURE_MS 等网页加载完再抓图）。
    const QString browserUrl = qEnvironmentVariable("FURUI_BROWSER_URL");
    if (!browserUrl.isEmpty()) {
        const QString browserMode = qEnvironmentVariable("FURUI_BROWSER_MODE");
        QTimer::singleShot(500, &app, [browserUrl, browserMode] {
            Furui::BrowserController::instance()->open(
                    browserUrl, browserMode.isEmpty() ? QStringLiteral("browse") : browserMode);
        });
    }
#endif

    // FURUI_PLAYLIST_PROBE=<source>:<id>[#count]：
    //   <source>:user:<id> 走「账号 API 读用户歌单」那条链路（linuxapi 转发），其余走公共歌单端点。
    // 启动后拉一次曲目，打印总数与首尾几首后退出。用来无人值守核对
    // trackIds + 批量 song/detail 的补全结果（正常启动不生效）。
    const QString probe = qEnvironmentVariable("FURUI_PLAYLIST_PROBE");
    if (!probe.isEmpty()) {
        QTimer::singleShot(400, &engine, [probe] {
            const QString spec = probe.section(QLatin1Char('#'), 0, 0);
            const int count = probe.section(QLatin1Char('#'), 1).toInt();
            QString sourceId = spec.section(QLatin1Char(':'), 0, 0);
            QString id = spec.section(QLatin1Char(':'), 1, 1);
            const bool viaUserApi = (id == QLatin1String("user"));
            if (viaUserApi) id = spec.section(QLatin1Char(':'), 2, 2);

            auto started = std::make_shared<QElapsedTimer>();
            started->start();
            auto report = [started](const QVector<Furui::Song> &songs) {
                fprintf(stdout, "[probe] %d songs in %lld ms\n", songs.size(),
                        static_cast<long long>(started->elapsed()));
                for (int i = 0; i < songs.size(); ++i) {
                    if (i >= 3 && i < songs.size() - 2) { i = songs.size() - 3; continue; }
                    const Furui::Song &s = songs.at(i);
                    fprintf(stdout, "[probe] #%d %s - %s (%s, %lldms)\n", i + 1,
                            s.title.toUtf8().constData(), s.artist.toUtf8().constData(),
                            s.sourceId.toUtf8().constData(),
                            static_cast<long long>(s.duration));
                }
                fflush(stdout);
                QCoreApplication::quit();
            };
            if (viaUserApi) {
                QString cookie;
                for (const Furui::Account &a : Furui::Library::instance()->accounts())
                    if (a.source == sourceId) { cookie = a.cookie; break; }
                Furui::UserApi::instance()->fetchPlaylistSongs(sourceId, cookie, id, report);
                return;
            }
            Furui::Playlist pl;
            pl.source = sourceId;
            pl.sourceId = id;
            pl.type = QStringLiteral("playlist");
            pl.uid = sourceId + QLatin1Char(':') + id;
            pl.count = count;
            Furui::SourceManager::instance()->playlistDetail(pl, report);
        });
    }

    if (engine.rootObjects().isEmpty())
        return -1;

    // FURUI_LOGIN_WEB=<sourceId>：启动后直接进「账号 → 密码/帐号登录」，也就是该平台官网
    // 的真实登录页（内置 WebView），用于无人值守核对官网登录页能不能正常渲染。
    // 和 FURUI_BROWSER_URL 一样只是自检钩子，正常启动不生效。
    const QString loginWeb = qEnvironmentVariable("FURUI_LOGIN_WEB");
    if (!loginWeb.isEmpty()) {
        QTimer::singleShot(700, &engine, [&engine, loginWeb] {
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
            if (!window || !window->contentItem())
                return;
            std::function<void(QQuickItem *)> walk = [&walk, loginWeb](QQuickItem *it) {
                // 2 = 账号页；平台与登录方式在 LoginPage 上，两者不在同一层，所以整棵树都扫
                if (it->property("pageIndex").isValid())
                    it->setProperty("pageIndex", 2);
                if (it->property("selectedSource").isValid())
                    it->setProperty("selectedSource", loginWeb);
                if (it->property("method").isValid() && it->property("methods").isValid()) {
                    const QStringList ms = it->property("methods").toStringList();
                    it->setProperty("method", ms.contains(QStringLiteral("password"))
                                               ? QStringLiteral("password") : ms.value(0));
                    // 密码 Tab 会自动弹官网登录页；这里再显式确认一次，
                    // 免得平台默认方式是扫码时钩子截到的是二维码区
                    if (it->property("webLoginActive").isValid())
                        it->setProperty("webLoginActive", true);
                }
                for (QQuickItem *c : it->childItems())
                    walk(c);
            };
            for (QQuickItem *child : window->contentItem()->childItems())
                walk(child);
        });
    }

    // FURUI_START_PAGE=<n>：启动后 900ms 直接切到指定页（0 曲库 / 1 播放 / 2 账号 /
    // 3 设置 / 4 MV）。与 FURUI_CAPTURE_PAGE 的区别是「先切、后等」，用来验证
    // 切页之后才会发生的布局与日志（[UI] 播放页 / 移动壳切页）；
    // 抓图钩子是在抓图同一帧才切页，等不到任何延时逻辑。
    const QString startPage = qEnvironmentVariable("FURUI_START_PAGE");
    if (!startPage.isEmpty()) {
        const int wantIndex = startPage.toInt();
        QTimer::singleShot(900, &engine, [&engine, wantIndex] {
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
            if (!window || !window->contentItem())
                return;
            std::function<void(QQuickItem *)> walk = [&walk, wantIndex](QQuickItem *it) {
                // 窗口层（win）与外壳层各有一份 pageIndex，两层都要写才不会互相盖回
                if (it->property("pageIndex").isValid())
                    it->setProperty("pageIndex", wantIndex);
                for (QQuickItem *c : it->childItems())
                    walk(c);
            };
            for (QQuickItem *child : window->contentItem()->childItems())
                walk(child);
        });
    }

    // 启动后延迟检查更新（多镜像拉 src/version.json），结果走全局 Toast；
    // 截图自检模式跳过，避免弹窗与网络等待干扰无人值守抓图
    if (qEnvironmentVariableIsEmpty("FURUI_CAPTURE")) {
        QTimer::singleShot(5000, &engine, [] {
            Furui::UpdateChecker::instance()->checkForUpdates();
        });
    }

    // 无人值守截图校验：设置 FURUI_CAPTURE=<png 路径> 时抓取窗口内容后退出
    if (!qEnvironmentVariableIsEmpty("FURUI_CAPTURE")) {
        const QString path = qEnvironmentVariable("FURUI_CAPTURE");
        const QString size = qEnvironmentVariable("FURUI_WINDOW_SIZE");
        QTimer::singleShot(1200, &engine, [&engine, size] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0))) {
                if (!size.isEmpty()) {
                    const QStringList wh = size.split(QLatin1Char('x'));
                    if (wh.size() == 2)
                        window->resize(wh.at(0).toInt(), wh.at(1).toInt());
                }
                // FURUI_CAPTURE_SOURCE=kuwo：截图前把账号页切到指定平台。
                // 账号页默认选 sourceIds[0]（网易云），没有这个钩子就截不到别的平台。
                const QString wantSource = qEnvironmentVariable("FURUI_CAPTURE_SOURCE");
                if (!wantSource.isEmpty() && window->contentItem()) {
                    std::function<bool(QQuickItem *)> pick = [&pick, wantSource](QQuickItem *it) {
                        if (it->property("selectedSource").isValid()) {
                            it->setProperty("selectedSource", wantSource);
                            return true;
                        }
                        for (QQuickItem *c : it->childItems())
                            if (pick(c)) return true;
                        return false;
                    };
                    for (QQuickItem *child : window->contentItem()->childItems())
                        if (pick(child)) break;
                }
                // FURUI_CAPTURE_METHOD=phone / qrcode / password：再切一下登录方式 Tab
                const QString wantMethod = qEnvironmentVariable("FURUI_CAPTURE_METHOD");
                if (!wantMethod.isEmpty() && window->contentItem()) {
                    std::function<bool(QQuickItem *)> pick = [&pick, wantMethod](QQuickItem *it) {
                        if (it->property("method").isValid()
                            && it->property("methods").isValid()) {
                            it->setProperty("method", wantMethod);
                            return true;
                        }
                        for (QQuickItem *c : it->childItems())
                            if (pick(c)) return true;
                        return false;
                    };
                    for (QQuickItem *child : window->contentItem()->childItems())
                        if (pick(child)) break;
                }
                // FURUI_CAPTURE_QR=kuwo：截图前直接开一次扫码会话（验证出码链路，省去点击按钮）
                const QString qrSource = qEnvironmentVariable("FURUI_CAPTURE_QR");
                if (!qrSource.isEmpty()) {
                    if (QObject *app = engine.rootContext()->contextProperty("app")
                                           .value<QObject *>())
                        QMetaObject::invokeMethod(app, "startQrLogin", Q_ARG(QString, qrSource));
                }
                // FURUI_CAPTURE_QUEUE=1：打开外壳的播放队列（窄屏是底部面板），
                // 用来证明「队列按钮不是空信号」。放在这一步而不是紧贴截图前，
                // 是因为面板 y 有 220ms 动画，卡在动画中间帧只会拍到还没升起来的位置。
                if (qEnvironmentVariableIntValue("FURUI_CAPTURE_QUEUE") > 0
                    && window->contentItem()) {
                    std::function<bool(QQuickItem *)> seekQueue = [&seekQueue](QQuickItem *it) {
                        if (it->property("queueOpen").isValid()) {
                            it->setProperty("queueOpen", true);
                            return true;
                        }
                        for (QQuickItem *c : it->childItems())
                            if (seekQueue(c)) return true;
                        return false;
                    };
                    for (QQuickItem *child : window->contentItem()->childItems())
                        if (seekQueue(child)) break;
                }
                // FURUI_CAPTURE_SEARCH=<kw>：截图前发起一次搜索，专门用来截「结果还没回来」
                // 那一段的骨架屏。搜索是异步的，所以抓图延时要和这一拍配合。
                const QString wantSearch = qEnvironmentVariable("FURUI_CAPTURE_SEARCH");
                if (!wantSearch.isEmpty()) {
                    QObject *a = engine.rootContext()
                            ->contextProperty(QStringLiteral("app")).value<QObject *>();
                    // FURUI_CAPTURE_SEARCH_TYPE=song|songlist：先切结果类型再搜
                    // （searchType 持久化在设置里，默认 songlist = 歌单）
                    const QString wantType = qEnvironmentVariable("FURUI_CAPTURE_SEARCH_TYPE");
                    if (a && !wantType.isEmpty())
                        QMetaObject::invokeMethod(a, "setSearchType",
                                                  Q_ARG(QString, wantType));
                    if (a)
                        QMetaObject::invokeMethod(a, "search",
                                                  Q_ARG(QString, wantSearch), Q_ARG(QString, QString()));
                    // 只调 app.search() 曲库页不会进搜索视图（searchMode 由根级
                    // searchKeyword 驱动），要截搜索结果必须把关键词写回页面根项
                    if (window->contentItem()) {
                        std::function<bool(QQuickItem *)> seekSearch = [&seekSearch, &wantSearch](QQuickItem *it) -> bool {
                            if (it->property("searchKeyword").isValid()
                                && it->property("tabTitles").isValid()) {
                                it->setProperty("searchKeyword", wantSearch);
                                return true;
                            }
                            for (QQuickItem *c : it->childItems())
                                if (seekSearch(c)) return true;
                            return false;
                        };
                        for (QQuickItem *child : window->contentItem()->childItems())
                            if (seekSearch(child)) break;
                    }
                }
                // FURUI_CAPTURE_DISCOVERY=1：切到「发现榜单」并打开第一个榜单的
                // 曲目详情，无人值守核对详情页头部（← 返回榜单 / 标题 / N 首 /
                // 播放全部）的排版与按钮高度。榜单是网络异步拉的，探针连打三次：
                // 第一次切 Tab 触发请求，后两次等数据回来再打开详情。
                if (qEnvironmentVariableIntValue("FURUI_CAPTURE_DISCOVERY") > 0) {
                    auto tryOpenDiscovery = [&engine]() {
                        auto *w = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
                        if (!w || !w->contentItem()) return;
                        std::function<bool(QQuickItem *)> seekLib = [&seekLib](QQuickItem *it) -> bool {
                            if (it->property("searchKeyword").isValid()
                                && it->property("tabTitles").isValid()) {
                                QMetaObject::invokeMethod(it, "probeOpenDiscovery");
                                return true;
                            }
                            for (QQuickItem *c : it->childItems())
                                if (seekLib(c)) return true;
                            return false;
                        };
                        for (QQuickItem *child : w->contentItem()->childItems())
                            if (seekLib(child)) break;
                    };
                    tryOpenDiscovery();
                    QTimer::singleShot(1200, &engine, tryOpenDiscovery);
                    QTimer::singleShot(2600, &engine, tryOpenDiscovery);
                }
                // FURUI_CAPTURE_SUPPORT=1：打开设置页「支持开发者」收款码弹层，
                // 配合 FURUI_CAPTURE_PAGE=3 使用（弹层挂在设置页里，页面没切过去
                // 就算 show=true 也截不到）。opacity 有 150ms 动画，抓图钩子统一
                // 在 1200ms 一拍里完成切换与打开，动画早已结束。
                if (qEnvironmentVariableIntValue("FURUI_CAPTURE_SUPPORT") > 0
                    && window->contentItem()) {
                    std::function<bool(QQuickItem *)> seekSupport = [&seekSupport](QQuickItem *it) -> bool {
                        if (it->objectName() == QLatin1String("supportOverlay")) {
                            it->setProperty("show", true);
                            return true;
                        }
                        for (QQuickItem *c : it->childItems())
                            if (seekSupport(c)) return true;
                        return false;
                    };
                    for (QQuickItem *child : window->contentItem()->childItems())
                        if (seekSupport(child)) break;
                }
                // FURUI_CAPTURE_FEEDBACK=1：打开设置页「意见反馈」弹层（配 PAGE=3），
                // 与 SUPPORT 同拍同套路
                if (qEnvironmentVariableIntValue("FURUI_CAPTURE_FEEDBACK") > 0
                    && window->contentItem()) {
                    std::function<bool(QQuickItem *)> seekFb = [&seekFb](QQuickItem *it) -> bool {
                        if (it->objectName() == QLatin1String("feedbackOverlay")) {
                            it->setProperty("show", true);
                            return true;
                        }
                        for (QQuickItem *c : it->childItems())
                            if (seekFb(c)) return true;
                        return false;
                    };
                    for (QQuickItem *child : window->contentItem()->childItems())
                        if (seekFb(child)) break;
                }
                // FURUI_CAPTURE_HISTORY=1：截「历史搜索」下拉。
                // 窗口激活会抢走焦点，直接调 QML 探针展开面板，不依赖 TextField 焦点
                if (qEnvironmentVariableIntValue("FURUI_CAPTURE_HISTORY") > 0
                    && window->contentItem()) {
                    // 页面可能还在 Loader 里没实例化，等其它钩子/首次布局都落定再找
                    QTimer::singleShot(350, &engine, [&engine]() {
                        auto *w = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
                        if (!w || !w->contentItem()) return;
                        std::function<bool(QQuickItem *)> seekHistory = [&seekHistory](QQuickItem *it) -> bool {
                            if (it->property("searchKeyword").isValid()
                                && it->property("tabTitles").isValid()) {
                                QMetaObject::invokeMethod(it, "probeShowHistory");
                                return true;
                            }
                            for (QQuickItem *c : it->childItems())
                                if (seekHistory(c)) return true;
                            return false;
                        };
                        for (QQuickItem *child : w->contentItem()->childItems())
                            if (seekHistory(child)) break;
                    });
                }
                // FURUI_CAPTURE_PLAYLIST_MENU=1：调 QML 探针弹出第一张歌单卡片的
                // 长按菜单，验证收藏/取消收藏入口（合成鼠标事件到 QML MouseArea 不可靠）
                if (qEnvironmentVariableIntValue("FURUI_CAPTURE_PLAYLIST_MENU") > 0
                    && window->contentItem()) {
                    QTimer::singleShot(350, &engine, [&engine]() {
                        auto *w = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
                        if (!w || !w->contentItem()) return;
                        // 曲库页在后台时 Popup 会被关掉，先把外壳切到曲库页
                        std::function<bool(QQuickItem *)> seekShell = [&seekShell](QQuickItem *it) -> bool {
                            if (it->property("pageIndex").isValid()) {
                                it->setProperty("pageIndex", 0);
                                return true;
                            }
                            for (QQuickItem *c : it->childItems())
                                if (seekShell(c)) return true;
                            return false;
                        };
                        for (QQuickItem *child : w->contentItem()->childItems())
                            if (seekShell(child)) break;
                        std::function<bool(QQuickItem *)> seekMenu = [&seekMenu](QQuickItem *it) -> bool {
                            if (it->property("searchKeyword").isValid()
                                && it->property("tabTitles").isValid()) {
                                QMetaObject::invokeMethod(it, "probePlaylistMenu");
                                return true;
                            }
                            for (QQuickItem *c : it->childItems())
                                if (seekMenu(c)) return true;
                            return false;
                        };
                        for (QQuickItem *child : w->contentItem()->childItems())
                            if (seekMenu(child)) break;
                    });
                }
                // FURUI_CAPTURE_TAB_EARLY=<n>：在拉数据之前就把音乐库切到目标 Tab。
                // 抓图那一刻才切 Tab 会让隐藏页面里的 Image 来不及完成异步加载，
                // 用它来区分「网络取不到」和「页面隐藏时没加载」两种情况。
                const QString earlyTab = qEnvironmentVariable("FURUI_CAPTURE_TAB_EARLY");
                if (!earlyTab.isEmpty() && window->contentItem()) {
                    std::function<bool(QQuickItem *)> seekEarly = [&seekEarly, earlyTab](QQuickItem *it) {
                        if (it->property("tabIndex").isValid()
                            && it->property("tabTitles").isValid()) {
                            it->setProperty("tabIndex", earlyTab.toInt());
                            return true;
                        }
                        for (QQuickItem *c : it->childItems())
                            if (seekEarly(c)) return true;
                        return false;
                    };
                    for (QQuickItem *child : window->contentItem()->childItems())
                        if (seekEarly(child)) break;
                }
                // FURUI_CAPTURE_MV=1：提前拉一次 MV 榜单，配合 FURUI_CAPTURE_TAB=5
                // 与较长的 FURUI_CAPTURE_MS 截到真实封面网格，而不是空态
                if (qEnvironmentVariableIntValue("FURUI_CAPTURE_MV") > 0) {
                    if (QObject *a = engine.rootContext()
                            ->contextProperty(QStringLiteral("app")).value<QObject *>())
                        QMetaObject::invokeMethod(a, "loadMvList",
                                                  Q_ARG(QString, QStringLiteral("全部")),
                                                  Q_ARG(bool, false));
                }
                // FURUI_MV_PLAY_URL=<url>：无人值守验证 MV 播放后端（Qt5 自编译
                // FFmpeg / Qt6 官方插件）。直接发 mvOpened，外壳会切到沉浸式
                // MV 页并调用 open(url)；配 FURUI_CAPTURE_MS 等到解出画面再抓图。
                const QString mvPlayUrl = qEnvironmentVariable("FURUI_MV_PLAY_URL");
                if (!mvPlayUrl.isEmpty()) {
                    if (QObject *a = engine.rootContext()
                            ->contextProperty(QStringLiteral("app")).value<QObject *>()) {
                        QVariantMap mv;
                        mv.insert(QStringLiteral("url"), mvPlayUrl);
                        mv.insert(QStringLiteral("title"), QStringLiteral("FFmpeg 后端验证"));
                        mv.insert(QStringLiteral("artist"), QStringLiteral("FuruiMusic"));
                        mv.insert(QStringLiteral("cover"), QString());
                        mv.insert(QStringLiteral("hasPrev"), false);
                        mv.insert(QStringLiteral("hasNext"), false);
                        QMetaObject::invokeMethod(a, "mvOpened", Q_ARG(QVariantMap, mv));
                    }
                }
                // FURUI_MV_CLOSE_MS=<ms>：到点关闭 MV 页，用来验证「退出 MV 后
                // 媒体项被回收、内存回落」（配 FURUI_CAPTURE_MS 观察回落曲线）
                const int mvCloseMs = qEnvironmentVariableIntValue("FURUI_MV_CLOSE_MS");
                if (mvCloseMs > 0) {
                    QTimer::singleShot(mvCloseMs, &engine, [&engine] {
                        QQuickWindow *w = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
                        if (!w) return;
                        std::function<QQuickItem *(QQuickItem *)> find =
                                [&find](QQuickItem *it) -> QQuickItem * {
                            if (it->property("mvTitle").isValid()) return it;
                            for (QQuickItem *c : it->childItems())
                                if (QQuickItem *r = find(c)) return r;
                            return nullptr;
                        };
                        if (QQuickItem *mv = find(w->contentItem()))
                            QMetaObject::invokeMethod(mv, "close");
                    });
                }
                // FURUI_CAPTURE_TOAST=<text>：发一条带语义色的通知，用来截统一 Toast
                const QString toastText = qEnvironmentVariable("FURUI_CAPTURE_TOAST");
                if (!toastText.isEmpty()) {
                    if (QObject *a = engine.rootContext()
                            ->contextProperty(QStringLiteral("app")).value<QObject *>())
                        QMetaObject::invokeMethod(a, "notify",
                                                  Q_ARG(QString, toastText),
                                                  Q_ARG(QString, QStringLiteral("success")));
                }
                // FURUI_CAPTURE_PLAY=<kw>：搜索并把第一条结果播起来，用来截「有歌词的播放页」。
                // 播放页的歌词渐隐、扫光都得有歌才看得见，光切 pageIndex 只能截到空态。
                const QString wantPlay = qEnvironmentVariable("FURUI_CAPTURE_PLAY");
                if (!wantPlay.isEmpty()) {
                    QObject *a = engine.rootContext()
                            ->contextProperty(QStringLiteral("app")).value<QObject *>();
                    if (a) {
                        QMetaObject::invokeMethod(a, "search",
                                                  Q_ARG(QString, wantPlay), Q_ARG(QString, QString()));
                        // 搜索结果要等网络回来才有，第二轮再点第一首（playResult 自己会取流）
                        QTimer::singleShot(3200, a, [a] {
                            QMetaObject::invokeMethod(a, "playResult", Q_ARG(int, 0));
                        });
                    }
                }
            }
        });
        // 抓图延时可用 FURUI_CAPTURE_MS 覆盖（二维码这类异步内容需要等网络回来）
        const int captureMs = qEnvironmentVariableIntValue("FURUI_CAPTURE_MS") > 0
                              ? qEnvironmentVariableIntValue("FURUI_CAPTURE_MS") : 1900;
        QTimer::singleShot(captureMs, &engine, [&engine, path] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0))) {
                // FURUI_CAPTURE_PAGE 可在截图前直接切到指定页面（0 曲库 / 1 播放 /
                // 2 账号 / 3 设置，4 是 MV 覆盖页），免得为了截播放页去模拟点击侧栏
                // FURUI_CAPTURE_SOURCES=1：同时展开设置页「在线音源」分组（配合 PAGE=3）
                // FURUI_CAPTURE_DIAG_EXPAND=1：同时展开设置页「最近一次布局快照与日志尾部」
                // （要先把 logToFile 打开，否则那块本来就不可见）
                const bool wantSources = qEnvironmentVariableIntValue("FURUI_CAPTURE_SOURCES") > 0;
                const bool wantDiagOpen = qEnvironmentVariableIntValue("FURUI_CAPTURE_DIAG_EXPAND") > 0;
                const QString page = qEnvironmentVariable("FURUI_CAPTURE_PAGE");
                if ((!page.isEmpty() || wantSources || wantDiagOpen) && window->contentItem()) {
                    // 页面索引在 MainDesktop / MainMobile 里，外壳是经 Loader 载入的，
                    // 所以要递归找带 pageIndex 属性的节点，只扫第一层是找不到的。
                    // 两个目标属性挂在不同的节点上（pageIndex 在外壳、sourcesExpanded
                    // 在 SettingsPage 根部），各自独立递归查找、找到即停。
                    std::function<bool(QQuickItem *, const char *, const QVariant &)>
                            seekProp = [&seekProp](QQuickItem *it, const char *name,
                                                   const QVariant &value) -> bool {
                        if (it->property(name).isValid()) {
                            it->setProperty(name, value);
                            return true;
                        }
                        for (QQuickItem *c : it->childItems())
                            if (seekProp(c, name, value)) return true;
                        return false;
                    };
                    if (!page.isEmpty())
                        seekProp(window->contentItem(), "pageIndex", page.toInt());
                    if (wantSources)
                        seekProp(window->contentItem(), "sourcesExpanded", true);
                    if (wantDiagOpen)
                        seekProp(window->contentItem(), "diagLogExpanded", true);
                }
                // FURUI_CAPTURE_TAB 可在截图前把音乐库切到指定 Tab（4 = 发现榜单）
                const QString tab = qEnvironmentVariable("FURUI_CAPTURE_TAB");
                if (!tab.isEmpty() && window->contentItem()) {
                    std::function<bool(QQuickItem *)> seekTab = [&seekTab, tab](QQuickItem *it) {
                        if (it->property("tabIndex").isValid()
                            && it->property("tabTitles").isValid()) {
                            it->setProperty("tabIndex", tab.toInt());
                            return true;
                        }
                        for (QQuickItem *c : it->childItems())
                            if (seekTab(c)) return true;
                        return false;
                    };
                    for (QQuickItem *child : window->contentItem()->childItems())
                        if (seekTab(child)) break;
                }
                window->grabWindow().save(path);
                // 同时把场景树尺寸打到 stderr：截图空白时能立刻分清是「没加载」还是「尺寸为 0」
                if (!qEnvironmentVariableIsEmpty("FURUI_CAPTURE_TREE")) {
                    // absBottom 用于直接定位「溢出到窗口外」的项：矮视口下
                    // 页面列布局撑破底边，靠肉眼看截图半行很难判断是谁挤的
                    const qreal winH = window->height();
                    std::function<void(QQuickItem *, int, qreal, qreal)> dump =
                        [&dump, winH](QQuickItem *it, int depth, qreal offX, qreal offY) {
                        QString line(depth * 2, QLatin1Char(' '));
                        const qreal absTop = offY + it->y();
                        const qreal absBottom = absTop + it->height();
                        line += QStringLiteral("%1 %2x%3 @%4,%5 absY=%6..%7%8")
                                    .arg(QString::fromUtf8(it->metaObject()->className()))
                                    .arg(int(it->width())).arg(int(it->height()))
                                    .arg(int(it->x())).arg(int(it->y()))
                                    .arg(int(absTop)).arg(int(absBottom))
                                    .arg(absBottom > winH + 1 ? QStringLiteral("  <<OVERFLOW") : QString());
                        const QVariant txt = it->property("text");
                        if (txt.isValid() && txt.userType() == QMetaType::QString) {
                            const QString s = txt.toString().trimmed();
                            if (!s.isEmpty())
                                line += QStringLiteral("  \"%1\"").arg(s.left(18));
                        }
                        fprintf(stderr, "%s\n", line.toUtf8().constData());
                        if (it->property("status").isValid())
                            fprintf(stderr, "  ^ loader status=%d item=%p source=%s\n",
                                    it->property("status").toInt(),
                                    it->property("item").value<QObject *>(),
                                    qPrintable(it->property("source").toString()));
                        if (depth > 14) return;
                        for (QQuickItem *c : it->childItems())
                            dump(c, depth + 1, offX + it->x(), absTop);
                    };
                    dump(window->contentItem(), 0, 0, 0);
                }
            }
            QCoreApplication::quit();
        });
    }

    // 逐行扫光探针：FURUI_PROBE_LYRIC=<source>:<keyword>，配 FURUI_PROBE_OUT=<png 前缀>。
    // 搜索 → 播第一首 → 等歌词回来 → 切到播放页，间隔两次采样 karaoke 与 position。
    // 单看一张静态图分不清「扫光在推进」和「一直是 0」，所以必须比对两次采样。
    if (!qEnvironmentVariableIsEmpty("FURUI_PROBE_LYRIC")) {
        const QString probe = qEnvironmentVariable("FURUI_PROBE_LYRIC");
        const int sep = probe.indexOf(QLatin1Char(':'));
        const QString probeSrc = sep > 0 ? probe.left(sep) : QStringLiteral("netease");
        const QString probeKw = sep > 0 ? probe.mid(sep + 1) : probe;
        const QString probeOut = qEnvironmentVariable("FURUI_PROBE_OUT");
        QObject *appObj = engine.rootContext()->contextProperty(QStringLiteral("app")).value<QObject *>();
        auto *probeWindow = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));

        auto showPlayer = [probeWindow] {
            std::function<bool(QQuickItem *)> toPlayer = [&toPlayer](QQuickItem *it) {
                if (it->property("pageIndex").isValid()) {
                    it->setProperty("pageIndex", 1);
                    return true;
                }
                for (QQuickItem *c : it->childItems()) if (toPlayer(c)) return true;
                return false;
            };
            if (!probeWindow || !probeWindow->contentItem())
                return;
            for (QQuickItem *child : probeWindow->contentItem()->childItems())
                if (toPlayer(child)) break;
            // 竖屏的歌词在 SwipeView 第 2 页，不翻过去截到的永远是封面。只认类名，
            // 免得把别的 currentIndex（Repeater 等）一起改了。
            std::function<bool(QQuickItem *)> toLyric = [&toLyric](QQuickItem *it) {
                if (QString::fromLatin1(it->metaObject()->className()).contains(QLatin1String("SwipeView"))) {
                    it->setProperty("currentIndex", 1);
                    return true;
                }
                for (QQuickItem *c : it->childItems()) if (toLyric(c)) return true;
                return false;
            };
            toLyric(probeWindow->contentItem());
        };

        auto sample = [appObj, probeWindow, probeOut, showPlayer](int shot) {
            QStringList karaoke;
            int rowIdx = 0;
            int tickMs = -1;
            if (probeWindow && probeWindow->contentItem()) {
                showPlayer();
                std::function<void(QQuickItem *)> walk = [&walk, &karaoke, &rowIdx, &tickMs](QQuickItem *it) {
                    if (it->property("tickMs").isValid()) {
                        tickMs = it->property("tickMs").toInt();
                        karaoke << QStringLiteral("view[h=%1 contentY=%2 ch=%3]")
                                       .arg(int(it->height()))
                                       .arg(it->property("contentY").toDouble(), 0, 'f', 1)
                                       .arg(it->property("contentHeight").toDouble(), 0, 'f', 1);
                    }
                    if (it->property("karaoke").isValid()) {
                        // 委托按 model 顺序遍历，累加的序号就是行号；只打非 0 的那些，
                        // 否则一屏几十个 0.000 会把有效信息完全埋掉
                        const double v = it->property("karaoke").toDouble();
                        const bool act = it->property("active").toBool();
                        ++rowIdx;
                        if (act || (v > 0.0005 && karaoke.size() < 4)) {
                            QString sweep = QStringLiteral("(no sweep item)");
                            std::function<bool(QQuickItem *)> find =
                                    [&find, &sweep](QQuickItem *c) {
                                if (c->property("inset").isValid()) {
                                    // scale/opacity 要问 lineBox（父层），委托本身永远是 1.0：
                                    // 早先读错了一层，据此得出的「Behavior 冻结」结论是假的
                                    QQuickItem *box = c->parentItem();
                                    sweep = QStringLiteral("sweep[%1x%2 inset=%3] textW=%4 boxSc=%5 boxOp=%6")
                                                    .arg(int(c->width())).arg(int(c->height()))
                                                    .arg(c->property("inset").toDouble(), 0, 'f', 1)
                                                    .arg(box->property("textW").toDouble(), 0, 'f', 1)
                                                    .arg(box->scale(), 0, 'f', 3)
                                                    .arg(box->opacity(), 0, 'f', 2);
                                    return true;
                                }
                                for (QQuickItem *g : c->childItems()) if (find(g)) return true;
                                return false;
                            };
                            find(it);
                            karaoke << QStringLiteral("%1%2:%3 %4 row[y=%5 h=%6 vis=%7]")
                                           .arg(act ? QStringLiteral("ACT r") : QStringLiteral("r"))
                                           .arg(rowIdx - 1).arg(v, 0, 'f', 3).arg(sweep)
                                           .arg(int(it->y())).arg(int(it->height()))
                                           .arg(it->isVisible() ? 1 : 0);
                        }
                    }
                    for (QQuickItem *c : it->childItems()) walk(c);
                };
                walk(probeWindow->contentItem());
                if (!probeOut.isEmpty())
                    probeWindow->grabWindow().save(probeOut + QStringLiteral("-%1.png").arg(shot));
            }
            const QStringList lines = appObj
                ? appObj->property("lyricLines").toStringList() : QStringList();
            const QVariantList times = appObj
                ? appObj->property("lyricTimes").toList() : QVariantList();
            // Qt6 的 size() 是 qsizetype（long long），用 %d 打出来是垃圾值
            fprintf(stderr, "[lyric] shot=%d lines=%d timed=%d idx=%d pos=%lld dur=%lld tick=%d karaoke=%s status=%s\n",
                    shot, static_cast<int>(lines.size()), static_cast<int>(times.size()),
                    appObj ? appObj->property("currentLyricIndex").toInt() : -1,
                    appObj ? static_cast<long long>(appObj->property("position").toLongLong()) : -1,
                    appObj ? static_cast<long long>(appObj->property("duration").toLongLong()) : -1,
                    tickMs,
                    qPrintable(karaoke.join(QLatin1Char(','))),
                    qPrintable(appObj ? appObj->property("statusMessage").toString() : QString()));
        };

        QTimer::singleShot(1400, &engine, [appObj, probeSrc, probeKw, probeWindow] {
            // 探针自己负责尺寸：FURUI_WINDOW_SIZE 只有截图回归那段会读，这里不 resize
            // 就只能拿到默认窗口，验证不了宽/窄屏两种歌词排版。
            const QStringList wh = qEnvironmentVariable("FURUI_WINDOW_SIZE")
                                       .split(QLatin1Char('x'), Qt::SkipEmptyParts);
            if (probeWindow && wh.size() == 2)
                probeWindow->resize(wh.at(0).toInt(), wh.at(1).toInt());
            if (appObj) QMetaObject::invokeMethod(appObj, "search",
                                                  Q_ARG(QString, probeKw), Q_ARG(QString, probeSrc));
        });
        QTimer::singleShot(6000, &engine, [appObj] {
            if (appObj) QMetaObject::invokeMethod(appObj, "playResult", Q_ARG(int, 0));
        });
        // 播放页要提前切好：和采样同一轮事件循环才切的话，重新居中的 80ms 定时器还没跑，
        // 量到的 contentY 还是旧布局的，看起来就像「当前行贴在顶边」。
        QTimer::singleShot(9000, &engine, [showPlayer] { showPlayer(); });
        // 取链被 VIP 拒掉时播放器一直是 0，扫光永远看不到；直接 seek 一个中间位置，
        // 让「数据链路（times/position）」和「渲染链路（clip 对齐）」分开验证。
        QTimer::singleShot(10000, &engine, [appObj] {
            if (appObj) QMetaObject::invokeMethod(appObj, "seek", Q_ARG(qint64, 65000));
        });
        QTimer::singleShot(13000, &engine, [sample] { sample(0); });
        QTimer::singleShot(15000, &engine, [appObj] {
            if (appObj) QMetaObject::invokeMethod(appObj, "seek", Q_ARG(qint64, 78000));
        });
        QTimer::singleShot(17000, &engine, [sample] { sample(1); });
        QTimer::singleShot(18000, &engine, [] { QCoreApplication::quit(); });
    }

    // 形态切换回归：FURUI_SEQ=<png 前缀> 配 FURUI_SEQ_SIZES=1280x720,640x720,...
    // 每步先 resize、等外壳稳定后截图，并把「当前外壳 + 页面序号」打到 stderr。
    // 车机的横竖屏/分屏来回切必须既不丢页面也不反复重建，只看单张静态图发现不了抖动。
    if (!qEnvironmentVariableIsEmpty("FURUI_SEQ")) {
        const QString prefix = qEnvironmentVariable("FURUI_SEQ");
        const QStringList sizes = qEnvironmentVariable("FURUI_SEQ_SIZES")
                .split(QLatin1Char(','), Qt::SkipEmptyParts);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        if (window && !sizes.isEmpty()) {
            // 外壳在 Loader 里，pageIndex 在其子节点上，逐层找到才拿得到真实状态
            auto probe = [window, &platform]() -> QString {
                QString source = QStringLiteral("(none)");
                QString page = QStringLiteral("-");
                QString swaps = QStringLiteral("-");
                std::function<void(QQuickItem *)> walk = [&walk, &source, &page, &swaps](QQuickItem *it) {
                    // 只认第一个匹配的 Loader：页面里还有别的 Loader，后写会盖掉外壳的信息
                    if (source == QLatin1String("(none)")
                        && it->property("status").isValid() && it->property("source").isValid()) {
                        source = it->property("source").toString().section(QLatin1Char('/'), -1);
                        if (it->property("swaps").isValid())
                            swaps = QString::number(it->property("swaps").toInt());
                    }
                    if (page == QLatin1String("-") && it->property("pageIndex").isValid())
                        page = QString::number(it->property("pageIndex").toInt());
                    for (QQuickItem *c : it->childItems())
                        walk(c);
                };
                if (window->contentItem())
                    for (QQuickItem *child : window->contentItem()->childItems())
                        walk(child);
                return QStringLiteral("%1x%2 shell=%3 page=%4 swaps=%5 insets=%6,%7,%8,%9")
                        .arg(int(window->width())).arg(int(window->height())).arg(source, page, swaps)
                        .arg(platform.insetLeft()).arg(platform.insetTop())
                        .arg(platform.insetRight()).arg(platform.insetBottom());
            };

            for (int i = 0; i < sizes.size(); ++i) {
                const QString size = sizes.at(i);
                const int at = 700 + i * 1200;
                QTimer::singleShot(at, window, [window, size] {
                    const QStringList wh = size.split(QLatin1Char('x'));
                    if (wh.size() == 2)
                        window->resize(wh.at(0).toInt(), wh.at(1).toInt());
                });
                // FURUI_SEQ_PAGE：第一步就把页面切到指定序号，之后靠截图确认换外壳没被重置回首页
                if (i == 0 && !qEnvironmentVariableIsEmpty("FURUI_SEQ_PAGE")) {
                    const int page = qEnvironmentVariableIntValue("FURUI_SEQ_PAGE");
                    QTimer::singleShot(at + 300, window, [window, page] {
                        std::function<bool(QQuickItem *)> seek = [&seek, page](QQuickItem *it) {
                            if (it->property("pageIndex").isValid()) {
                                it->setProperty("pageIndex", page);
                                return true;
                            }
                            for (QQuickItem *c : it->childItems())
                                if (seek(c)) return true;
                            return false;
                        };
                        if (window->contentItem())
                            for (QQuickItem *child : window->contentItem()->childItems())
                                if (seek(child)) break;
                    });
                }
                // 600ms 远大于 QML 侧 170ms 的去抖窗口，截到的是稳定态而不是过渡帧
                QTimer::singleShot(at + 600, window, [window, prefix, size, i, probe] {
                    fprintf(stderr, "[seq] step=%d want=%s %s\n", i, qPrintable(size),
                            qPrintable(probe()));
                    window->grabWindow().save(prefix + QStringLiteral("_%1_").arg(i) + size + QStringLiteral(".png"));
                });
            }
            QTimer::singleShot(700 + sizes.size() * 1200 + 800, window, [] { QCoreApplication::quit(); });
        }
    }

    // 无边框与主题自检：设置 FURUI_SELFTEST=<日志路径> 时切换窗口状态并记录几何，结束后退出
    if (!qEnvironmentVariableIsEmpty("FURUI_SELFTEST")) {
        const QString logPath = qEnvironmentVariable("FURUI_SELFTEST");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        const auto report = [window, logPath, &platform](const char *tag) {
            // QML 载入失败或 offscreen 平台下 rootObjects 可能为空，screen 也可能为 null；
            // 这里不判空就会让自检直接崩溃，反而看不到它本来要报的那一行
            if (!window) return;
            const QRect g = window->geometry();
            const QRect a = window->screen() ? window->screen()->availableGeometry() : QRect();
            QFile f(logPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
                // insets 是 QML 在 visibility 变化时回灌的：最大化时必须为 0（Windows 最大化
                // 本来就避开任务栏），非 0 说明安全区公式错了、界面会平白多出一圈留白
                f.write(QStringLiteral("%1 geometry=%2,%3 %4x%5 available=%6,%7 %8x%9 state=%10 insets=%11,%12,%13,%14\n")
                            .arg(QString::fromLatin1(tag))
                            .arg(g.x()).arg(g.y()).arg(g.width()).arg(g.height())
                            .arg(a.x()).arg(a.y()).arg(a.width()).arg(a.height())
                            .arg(int(furuiWindowStates(window)))
                            .arg(platform.insetLeft()).arg(platform.insetTop())
                            .arg(platform.insetRight()).arg(platform.insetBottom())
                            .toUtf8());
                f.close();
            }
        };
        QTimer::singleShot(900, window, [report] { report("normal"); });
        QTimer::singleShot(1100, window, [window, &platform] { platform.toggleMaximize(window); });
        QTimer::singleShot(1700, window, [report] { report("maximized"); });
        QTimer::singleShot(1900, window, [window, &platform] { platform.toggleMaximize(window); });
        QTimer::singleShot(2400, window, [report] { report("restored"); });
        // 自检只改本次运行的外观：setMode 会写回 settings.ini，把用户的主题改掉
        QTimer::singleShot(2600, window, [&theme] { theme.previewMode(QStringLiteral("dark")); });
        QTimer::singleShot(3000, window, [&theme, logPath] {
            QFile f(logPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
                f.write(QStringLiteral("theme mode=%1 dark=%2\n")
                            .arg(theme.mode()).arg(int(theme.isDark())).toUtf8());
                f.close();
            }
        });
        QTimer::singleShot(3200, &engine, [] { QCoreApplication::quit(); });
    }

    // 扫码链路自检：FURUI_QR_DIAG=<日志路径> 时自动发起网易云扫码，逐次记录状态后退出
    if (!qEnvironmentVariableIsEmpty("FURUI_QR_DIAG")) {
        const QString logPath = qEnvironmentVariable("FURUI_QR_DIAG");
        auto *auth = Furui::AuthManager::instance();
        auto *ctl = Furui::AppController::instance();
        QObject::connect(auth, &Furui::AuthManager::qrChanged, &engine, [auth, logPath] {
            QFile f(logPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
                f.write(QStringLiteral("status=%1 active=%2 image=%3 hint=%4\n")
                            .arg(auth->qrStatus()).arg(int(auth->qrActive()))
                            .arg(auth->qrImagePath()).arg(auth->qrHint()).toUtf8());
                f.close();
            }
        });
        QObject::connect(auth, &Furui::AuthManager::loginStateChanged, &engine,
                         [logPath](const QString &id, bool ok, const QString &msg) {
            QFile f(logPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
                f.write(QStringLiteral("loginState %1 ok=%2 msg=%3\n").arg(id).arg(int(ok)).arg(msg).toUtf8());
                f.close();
            }
        });
        QObject::connect(auth, &Furui::AuthManager::librarySynced, &engine,
                         [logPath](const QString &id, bool ok, const QString &msg) {
            QFile f(logPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
                f.write(QStringLiteral("librarySynced %1 ok=%2 msg=%3\n").arg(id).arg(int(ok)).arg(msg).toUtf8());
                f.close();
            }
        });
        // 默认自检网易云，FURUI_QR_SOURCE 可改成 migu / qq / kugou
        const QString qrSource = qEnvironmentVariableIsEmpty("FURUI_QR_SOURCE")
                                 ? QStringLiteral("netease")
                                 : qEnvironmentVariable("FURUI_QR_SOURCE");
        QTimer::singleShot(600, ctl, [ctl, qrSource] { ctl->startQrLogin(qrSource); });
        QTimer::singleShot(qEnvironmentVariableIntValue("FURUI_QR_DIAG_MS") > 0
                               ? qEnvironmentVariableIntValue("FURUI_QR_DIAG_MS") : 45000,
                           &engine, [] { QCoreApplication::quit(); });
    }

    // 密码登录自检：FURUI_PWD_DIAG=<日志路径> + FURUI_PWD_ACCOUNT / FURUI_PWD_PASSWORD，
    // 用假账号也能验证「协议是否被服务端接受」——真账号回 502 之前会先回 501/502，
    // 而协议/加密写错时网易云一律回 400 或 8821。
    if (!qEnvironmentVariableIsEmpty("FURUI_PWD_DIAG")) {
        const QString logPath = qEnvironmentVariable("FURUI_PWD_DIAG");
        auto *auth = Furui::AuthManager::instance();
        auto *ctl = Furui::AppController::instance();
        QObject::connect(auth, &Furui::AuthManager::loginStateChanged, &engine,
            [logPath](const QString &src, bool ok, const QString &msg) {
                QFile f(logPath);
                if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
                    f.write(QStringLiteral("login source=%1 ok=%2 msg=%3\n")
                                .arg(src).arg(ok).arg(msg).toUtf8());
                    f.close();
                }
            });
        const QString pwdSource = qEnvironmentVariableIsEmpty("FURUI_PWD_SOURCE")
                                  ? QStringLiteral("netease")
                                  : qEnvironmentVariable("FURUI_PWD_SOURCE");
        // 不传账号时用一组假号码：只验证「服务端是否接受这套协议」（预期回 502 账号或密码错误，
        // 而不是 400 参数错误 / 8821），不需要真实凭据
        const QString acc = qEnvironmentVariableIsEmpty("FURUI_PWD_ACCOUNT")
                                ? QStringLiteral("13800000000")
                                : qEnvironmentVariable("FURUI_PWD_ACCOUNT");
        const QString pwd = qEnvironmentVariableIsEmpty("FURUI_PWD_PASSWORD")
                                ? QStringLiteral("protocol-probe")
                                : qEnvironmentVariable("FURUI_PWD_PASSWORD");
        QTimer::singleShot(600, ctl, [ctl, pwdSource, acc, pwd] {
            ctl->loginByPassword(pwdSource, acc, pwd, qEnvironmentVariable("FURUI_PWD_CAPTCHA"));
        });
        QTimer::singleShot(qEnvironmentVariableIntValue("FURUI_PWD_DIAG_MS") > 0
                               ? qEnvironmentVariableIntValue("FURUI_PWD_DIAG_MS") : 20000,
                           &engine, [] { QCoreApplication::quit(); });
    }

#ifdef FURUI_HAVE_BREAKPAD
    // 启动后检查上次遗留的崩溃转储：有就提示文件位置，方便用户提交给开发者符号化分析。
    // 自检 / 截图模式跳过，避免弹窗干扰无人值守流程。
    if (qEnvironmentVariableIsEmpty("FURUI_CAPTURE")) {
        QTimer::singleShot(1500, &engine, [crashDir, &engine] {
            QDir d(crashDir);
            const QStringList dumps = d.entryList(QStringList() << QStringLiteral("*.dmp"),
                                                 QDir::Files, QDir::Time);
            if (dumps.isEmpty())
                return;
            const QString latest = crashDir + QLatin1Char('/') + dumps.first();
            if (auto *a = engine.rootContext()->contextProperty(QStringLiteral("app")).value<QObject *>())
                QMetaObject::invokeMethod(a, "notify",
                    Q_ARG(QString, QStringLiteral("检测到 %1 个崩溃转储文件，存放于：%2\n（minidump 需配合 dump_syms 符号化后分析，可提交给开发者）")
                        .arg(dumps.size()).arg(latest)),
                    Q_ARG(QString, QStringLiteral("warning")));
        });
    }
#endif

#ifdef Q_OS_ANDROID
    // Android 后台连播的关键前提：QT_BLOCK_EVENT_LOOPS_WHEN_SUSPENDED 必须为 0，
    // 它由 AndroidManifest 里 activity 上的 android.app.background_running=true 导出。
    // 为 1（默认）时 Activity 一进后台 Qt 事件循环就被冻结：音频线程照旧出声，但
    // QTimer / 跨线程信号 / 网络回调全停，表现就是「切到后台播完一首不自动下一首」。
    // 这行只在启动时打一次，排障时一眼能确认清单有没有生效。
    qInfo("android: block_event_loops_when_suspended=%s",
          qgetenv("QT_BLOCK_EVENT_LOOPS_WHEN_SUSPENDED").constData());
#endif

    const int rc = app.exec();
    // 退出前所有持久化与清理都已在 aboutToQuit 里完成（脚本 worker、DB worker、
    // 续播状态、设置 flush、播放器停止）。Qt/QML 的析构链在大型应用上可能再花数秒，
    // 而退出此刻不需要它们；直接 _Exit 终止进程，让「点击托盘退出」立即返回。
    // （std::exit 仍会跑 atexit/静态析构；用 _Exit 一并跳过。）
    std::fflush(nullptr);
    std::_Exit(rc);   // atexit will NOT run past here
    // unreachable
    return rc;
}
