#include "PlatformAdapter.h"

#include "../core/Settings.h"
#include "core/Logger.h"
#include "core/QtCompat.h"

#include <QGuiApplication>
#include <QInputMethod>
#include <QMargins>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>
#include <cmath> // std::hypot：Qt 5.15 没有 qHypot（Qt 6 才加）
#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QCoreApplication>   // QNativeInterface::QAndroidApplication（Android 上随它引入）
#include <QJniEnvironment>
#include <QJniObject>
#include <QtCore/qcoreapplication_platform.h>
#include <android/log.h>
#endif
#if defined(Q_OS_ANDROID) && QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
// Qt5 的 JNI 入口是 QtAndroidExtras（QAndroidJniObject），不是 Qt6 的 QJniObject。
// 只用来读状态栏高度：Qt5 的窗口几何已被系统让出，不需要差额算法，但 QML 需要
// 一个「系统确实有状态栏」的证据，否则车机兜底会误伤（见文件下方说明）。
#include <QAndroidJniObject>
#include <QtAndroid>
#include <QtAndroidExtras>
#endif
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QInputDevice>
#else
#include <QTouchDevice>
#endif

#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
namespace {

// Android 安全区：直接问 DecorView 的 rootWindowInsets。
//
// 为什么不用 Qt 的 QWindow::safeAreaMargins()：Qt 6.11 在「刘海 + 状态栏」同时存在的
// 机型上会把两者相加（实测 141px 状态栏 + 141px 挖孔 = 282px），竖屏顶部因此多留了
// 整整一个状态栏的高度（80dp 而不是 40dp）；横屏旋转后又把同样的值同时塞进 left 和
// top，左侧轨道被推到屏幕中间 —— 就是「顶部/左侧空白太大」的直接原因。
// WindowInsets 是窗口坐标、随旋转实时更新，也自动处理分屏（窗口不在屏幕顶端时 top=0）。
struct AndroidInsets {
    qreal left = 0, top = 0, right = 0, bottom = 0;
    bool valid = false;
};

AndroidInsets queryAndroidInsets(qreal devicePixelRatio)
{
    AndroidInsets out;
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid())
        return out;
    // 导航模式（0=三键传统，1=二键，2=全面屏手势）：两类机型的窗口几何行为截然不同——
    // 手势机强制 edge-to-edge、Qt 不内缩内容区（safeArea.top=0，QML 差额算法补边距）；
    // 传统机 Qt 会把 contentItem 往下推 safeArea.top。排查「顶部空白/背景没盖住」时
    // 先看这行日志就知道是哪一类行为。只作日志诊断，不参与判定。
    {
        QJniObject res = activity.callObjectMethod("getResources",
                                                   "()Landroid/content/res/Resources;");
        if (res.isValid()) {
            QJniObject cfg = res.callObjectMethod("getConfiguration",
                                                  "()Landroid/content/res/Configuration;");
            if (cfg.isValid()) {
                const jint navMode = cfg.getField<jint>("navigationMode");
                // refreshInsets 会随 IME/旋转反复触发，导航模式不变，只打一次
                static qint64 s_navLogged = -1;
                if (s_navLogged != navMode) {
                    s_navLogged = navMode;
                    Furui::Logger::write(QStringLiteral("I"),
                                         QStringLiteral("[安全区] 导航模式=%1（0=三键 2=手势）")
                                             .arg(int(navMode)));
                }
            }
        }
    }
    QJniObject window = activity.callObjectMethod("getWindow", "()Landroid/view/Window;");
    if (!window.isValid())
        return out;
    QJniObject decor = window.callObjectMethod("getDecorView", "()Landroid/view/View;");
    if (!decor.isValid())
        return out;
    // 窗口刚创建、还没 attach 到窗口管理器时返回 null，调用方会稍后重试
    QJniObject insets = decor.callObjectMethod("getRootWindowInsets",
                                               "()Landroid/view/WindowInsets;");
    if (!insets.isValid())
        return out;

    jint l = 0, t = 0, r = 0, b = 0;
    const jint sdkInt = QNativeInterface::QAndroidApplication::sdkVersion();
    if (sdkInt >= 30) {
        // 只取 Type.statusBars()(1)，不含 displayCutout(128)：
        // 顶部补差额用的是「纯状态栏高度」，若并进挖孔，挖孔/刘海机会把 ai.top 抬高，
        // 差额算大、补过头 → 顶部一大块白空白。挖孔只在横屏左右有意义，而左右不参与计算。
        QJniObject gi = insets.callObjectMethod("getInsets", "(I)Landroid/graphics/Insets;",
                                                jint(1));
        if (gi.isValid()) {
            l = gi.getField<jint>("left");
            t = gi.getField<jint>("top");
            r = gi.getField<jint>("right");
            b = gi.getField<jint>("bottom");
        }
        // 导航栏（三键/手势条）单独问 Type.navigationBars()(2)：statusBars 的 bottom 在
        // edge-to-edge 下恒为 0，而 targetSdk 35 起系统强制 edge-to-edge、Qt 也不再让出
        // 导航栏高度，底部不补就会让三键导航条盖住播放页底部那排控制键（真机截图）。
        // 只取 bottom；横屏侧边导航的 left/right 涉及左右差额算法，暂不参与。
        QJniObject nav = insets.callObjectMethod("getInsets", "(I)Landroid/graphics/Insets;",
                                                 jint(2));
        if (nav.isValid())
            b = qMax(b, nav.getField<jint>("bottom"));
    }
    if (l == 0 && t == 0 && r == 0 && b == 0) {
        // Android 10 及更早只有这组（已废弃但仍在）的逐边接口
        l = insets.callMethod<jint>("getSystemWindowInsetLeft");
        t = insets.callMethod<jint>("getSystemWindowInsetTop");
        r = insets.callMethod<jint>("getSystemWindowInsetRight");
        b = insets.callMethod<jint>("getSystemWindowInsetBottom");
        // 关键：getSystemWindowInsetTop() 在挖孔/刘海机上把挖孔安全区也算进 top，
        // 与上面 API 30+ 只取 statusBars 的口径不一致。若不剥离，挖孔机 ai.top
        // 会虚高（实测白边约 80dp），补差额时补过头 → 状态栏下方一大块白空白。
        // 这里减掉挖孔 safeInsetTop，让两条路径口径一致（纯状态栏高度）。
        if (sdkInt >= 28) {
            QJniObject cutout = insets.callObjectMethod(
                "getDisplayCutout", "()Landroid/view/DisplayCutout;");
            if (cutout.isValid()) {
                const jint cutoutTop = cutout.callMethod<jint>("getSafeInsetTop");
                if (cutoutTop > 0 && cutoutTop < t)
                    t -= cutoutTop;
            }
        }
    }
    // 横屏挖孔在左/右：statusBars() 在多数 ROM 上不含挖孔这一条，Qt 的
    // safeAreaMargins 又可能只报 0，两个来源都不可靠时左侧内容就被摄像头裁掉
    // （用户反馈「挖孔全面屏横屏太靠左」）。这里直接问 DisplayCutout 的左右安全区
    // 做兜底，只补 l/r，不碰 top（top 要的是纯状态栏高度，见上）。
    if (sdkInt >= 28) {
        QJniObject cutout = insets.callObjectMethod(
            "getDisplayCutout", "()Landroid/view/DisplayCutout;");
        if (cutout.isValid()) {
            const jint cutoutLeft = cutout.callMethod<jint>("getSafeInsetLeft");
            const jint cutoutRight = cutout.callMethod<jint>("getSafeInsetRight");
            if (cutoutLeft > l)
                l = cutoutLeft;
            if (cutoutRight > r)
                r = cutoutRight;
        }
    }
    if (l == 0 && t == 0 && r == 0 && b == 0)
        return out;

    const qreal dpr = devicePixelRatio > 0 ? devicePixelRatio : 1.0;
    out.left = l / dpr;
    out.top = t / dpr;
    out.right = r / dpr;
    out.bottom = b / dpr;
    out.valid = true;
    return out;
}

} // namespace
#endif

#if defined(Q_OS_ANDROID) && QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
namespace {

// Qt 5 Android 的状态栏高度（dp），只用于「系统确实有顶部系统栏」这一判定。
//
// Qt5 的 QtActivity 是把窗口摆到状态栏下沿（日志 geom：窗口 853x505 / 屏幕 853x533，
// 差的正是 28dp 状态栏），所以 QML 不需要任何 insetTop 差额补丁——真要补就是双份。
// 但 QML 的 carNoTopInset 兜底判定是「Android + 三类顶部 inset 全 0 = 车机自绘状态栏」，
// Qt5 上 insetTop/osSafeTop/statusBarTop 恒为 0，手机/模拟器被误判成车机，
// 凭空补 48dp —— 就是「Qt5 版上边距明显偏大」的根因。
//
// 这里不求 WindowInsets（Qt5 没有 QNativeInterface 封装，且几何让出已由系统完成），
// 只读 android.R.dimen.status_bar_height 把 statusBarTop 填上真实值即可。
qreal queryStatusBarHeightDp(qreal devicePixelRatio)
{
    const QAndroidJniObject activity = QtAndroid::androidActivity();
    if (!activity.isValid())
        return 0;
    const QAndroidJniObject res = activity.callObjectMethod(
        "getResources", "()Landroid/content/res/Resources;");
    if (!res.isValid())
        return 0;
    const QAndroidJniObject name = QAndroidJniObject::fromString(QStringLiteral("status_bar_height"));
    const QAndroidJniObject type = QAndroidJniObject::fromString(QStringLiteral("dimen"));
    const QAndroidJniObject pkg = QAndroidJniObject::fromString(QStringLiteral("android"));
    const jint id = res.callMethod<jint>(
        "getIdentifier", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)I",
        name.object<jstring>(), type.object<jstring>(), pkg.object<jstring>());
    if (id <= 0)
        return 0;
    const jint px = res.callMethod<jint>("getDimensionPixelSize", "(I)I", id);
    if (px <= 0)
        return 0;
    const qreal dpr = devicePixelRatio > 0 ? devicePixelRatio : 1.0;
    return px / dpr;
}

} // namespace
#endif

namespace Furui {

PlatformAdapter::PlatformAdapter(QObject *parent) : QObject(parent)
{
    // 输入设备列表要等平台插件初始化完才可靠（车机触摸屏常晚于窗口创建被枚举），
    // 启动后补一次广播，让 QML 里对 touchPrimary 的绑定重新求值。
    // isTablet 依赖屏幕物理尺寸，同样要等平台就绪，一并补发。
    QTimer::singleShot(1200, this, [this] {
        emit touchPrimaryChanged();
        emit formFactorChanged();
    });

    // 软键盘显隐会改变安全区：两台机型上键盘收起后 Qt 不还原 safeArea.top，
    // 且 visibleChanged 收起沿可能丢失。这里在 IME 信号到达时重算一次边距；
    // 真正的内容偏移补偿交给 QML 侧（见 Main.qml 的 statusBarTop 反向补偿），
    // 因为被误推的是 ApplicationWindow.contentItem，C++ 的 QQuickWindow::contentItem
    // 不是同一个对象，在 C++ 侧读它的 y 恒为 0。
    if (QInputMethod *ime = QGuiApplication::inputMethod()) {
        connect(ime, &QInputMethod::visibleChanged, this, [this] {
            if (m_safeAreaWindow)
                refreshInsets(m_safeAreaWindow);
        });
        connect(ime, &QInputMethod::keyboardRectangleChanged, this, [this] {
            if (m_safeAreaWindow)
                refreshInsets(m_safeAreaWindow);
        });
    }
}

bool PlatformAdapter::isMobile() const
{
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    return true;
#else
    return false;
#endif
}

bool PlatformAdapter::isTablet() const
{
    // 仅移动平台区分平板/手机；桌面一律视为非平板（走窗口宽度判定）。
    if (!isMobile())
        return false;
    // 外接屏/部分机型可能拿不到有效物理尺寸，此时按手机处理——强制移动壳，
    // 避免手机横屏宽度越过 760 阈值窜到桌面壳，在窄高屏上布局极不合理。
    QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen)
        return false;
    const QSizeF phys = screen->physicalSize(); // 单位毫米
    if (phys.width() <= 0 || phys.height() <= 0)
        return false;
    // 手机普遍 < 7 英寸，平板 >= 7 英寸（含车机矮宽屏 1920x720 这类 > 7 英寸的仍走桌面壳）。
    const qreal diagIn = std::hypot(phys.width(), phys.height()) / 25.4;
    return diagIn >= 7.0;
}

QString PlatformAdapter::platformName() const
{
    // Android 也会定义 Q_OS_LINUX，所以这两个分支必须 Android 在前，
    // 否则手机上报的是「Linux」，所有按 Android 判断的分支都是死代码
#if defined(Q_OS_WIN)
    return QStringLiteral("Windows");
#elif defined(Q_OS_MACOS) || defined(Q_OS_MAC)
    return QStringLiteral("macOS");
#elif defined(Q_OS_ANDROID)
    return QStringLiteral("Android");
#elif defined(Q_OS_IOS)
    return QStringLiteral("iOS");
#elif defined(Q_OS_LINUX)
    return QStringLiteral("Linux");
#else
    return QStringLiteral("Unknown");
#endif
}

QString PlatformAdapter::dataDir() const { return Settings::dataDir(); }

QString PlatformAdapter::downloadsDir() const
{
    const QString configured = Settings::string(QStringLiteral("downloadDir"));
    return configured.isEmpty() ? Settings::defaultDownloadsDir() : configured;
}

QUrl PlatformAdapter::toFileUrl(const QString &path) const
{
    if (path.isEmpty()) return QUrl();
    if (path.startsWith(QStringLiteral("file:")) || path.startsWith(QStringLiteral("http")))
        return QUrl(path);
    return QUrl::fromLocalFile(path);
}

QString PlatformAdapter::titleBarStyle() const
{
#if defined(Q_OS_MACOS) || defined(Q_OS_MAC)
    return QStringLiteral("mac");
#else
    return QStringLiteral("win");
#endif
}

bool PlatformAdapter::windowControlsOnLeft() const
{
    return titleBarStyle() == QLatin1String("mac");
}

bool PlatformAdapter::startSystemMove(QQuickWindow *window)
{
    if (!window || isMobile())
        return false;
    // 交给窗口管理器 / 系统做原生拖动，双击最大化等行为也随之保留
    // Qt < 5.15 没有该 API，furuiStartSystemMove 返回 false，QML 侧回退手算拖动
    return furuiStartSystemMove(window);
}

bool PlatformAdapter::startSystemResize(QQuickWindow *window, int edges)
{
    if (!window || isMobile() || edges == 0)
        return false;
    // Qt 5.15 起支持原生边缘拉伸；不支持的窗口管理器返回 false，由 QML 侧回退手算
    return furuiStartSystemResize(window, Qt::Edges(edges));
}

bool PlatformAdapter::isMaximized(QQuickWindow *window) const
{
    if (!window)
        return false;
    const Qt::WindowStates states = furuiWindowStates(window);
    return states.testFlag(Qt::WindowMaximized) || states.testFlag(Qt::WindowFullScreen);
}

void PlatformAdapter::toggleMaximize(QQuickWindow *window)
{
    if (!window || isMobile())
        return;
    if (isMaximized(window))
        window->showNormal();
    else
        window->showMaximized();
}

void PlatformAdapter::minimizeWindow(QQuickWindow *window)
{
    if (!window || isMobile())
        return;
    window->showMinimized();
}

void PlatformAdapter::closeWindow(QQuickWindow *window)
{
    if (!window)
        return;
    window->close();
}

// Qt 表面在屏幕上的真实原点（dp）：部分 ROM 让出系统栏的方式是「把整个表面
// 下移/右移」，此时 mFrame 仍报全屏、Qt 的 x/y 恒 0,0，差额算法无从得知已让出。
// 用 content view（android.R.id.content）的 getLocationOnScreen 实测原点，供
// refreshInsets 折抵。全程原生 JNI——QJniObject::callMethod 模板对数组参数在
// houdini 转译层（x86_64 模拟器跑 arm64 包）下会 SIGSEGV（strlen + libtcb.so），
// 实测崩溃后改为 GetMethodID/CallVoidMethod 直调。
void PlatformAdapter::querySurfaceOffset(QQuickWindow *window)
{
#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    m_surfaceOffsetTop = 0;
    m_surfaceOffsetLeft = 0;
    if (!window)
        return;
    const QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid())
        return;
    QJniEnvironment env;
    if (!env.isValid())
        return;
    jclass actClass = env->FindClass("android/app/Activity");
    jclass winClass = actClass ? env->FindClass("android/view/Window") : nullptr;
    jclass viewClass = winClass ? env->FindClass("android/view/View") : nullptr;
    jmethodID getWindowM = actClass
            ? env->GetMethodID(actClass, "getWindow", "()Landroid/view/Window;")
            : nullptr;
    jmethodID getDecorM = winClass
            ? env->GetMethodID(winClass, "getDecorView", "()Landroid/view/View;")
            : nullptr;
    jmethodID findViewByIdM = viewClass
            ? env->GetMethodID(viewClass, "findViewById", "(I)Landroid/view/View;")
            : nullptr;
    jmethodID locM = viewClass
            ? env->GetMethodID(viewClass, "getLocationOnScreen", "([I)V")
            : nullptr;
    if (!getWindowM || !getDecorM || !findViewByIdM || !locM) {
        env->ExceptionClear();
        return;
    }
    jobject windowObj = env->CallObjectMethod(activity.object<jobject>(), getWindowM);
    jobject decorObj = windowObj ? env->CallObjectMethod(windowObj, getDecorM) : nullptr;
    // DecorView 本身恒在全屏原点（frame 报全屏），真正被 ROM 下移的是内容层
    // （android.R.id.content，Qt 的表面挂在其里）——必须量它。
    jobject contentObj = decorObj
            ? env->CallObjectMethod(decorObj, findViewByIdM, 0x01020002)
            : nullptr;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        env->DeleteLocalRef(windowObj);
        env->DeleteLocalRef(decorObj);
        env->DeleteLocalRef(contentObj);
        return;
    }
    jintArray loc = env->NewIntArray(2);
    if (loc) {
        const jint init[2] = { 0, 0 };
        env->SetIntArrayRegion(loc, 0, 2, init);
        env->CallVoidMethod(contentObj ? contentObj : decorObj, locM, loc);
        if (!env->ExceptionCheck()) {
            jint out[2] = { 0, 0 };
            env->GetIntArrayRegion(loc, 0, 2, out);
            const qreal dpr = window->devicePixelRatio() > 0
                                  ? window->devicePixelRatio() : 1.0;
            m_surfaceOffsetTop = out[1] / dpr;
            m_surfaceOffsetLeft = out[0] / dpr;
        } else {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(loc);
    }
    if (windowObj) env->DeleteLocalRef(windowObj);
    if (decorObj) env->DeleteLocalRef(decorObj);
    if (contentObj) env->DeleteLocalRef(contentObj);
#else
    Q_UNUSED(window);
#endif
}

bool PlatformAdapter::isMultiWindow(QQuickWindow *window) const
{
    bool multi = false;
#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    // API 24+：Activity.isInMultiWindowMode() 是判断分屏/自由窗口最准的接口；
    // 车机 OEM 有时不按标准上报，所以再叠加一个「窗口明显窄于屏幕」的兜底。
    const QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (activity.isValid() && QNativeInterface::QAndroidApplication::sdkVersion() >= 24)
        multi = activity.callMethod<jboolean>("isInMultiWindowMode", "()Z");
#endif
    if (!multi && isMobile() && window && window->screen()) {
        const int screenWidth = window->screen()->geometry().width();
        if (screenWidth > 0 && window->width() > 0 && screenWidth >= window->width() * 1.2)
            multi = true;
    }
    return multi;
}

void PlatformAdapter::refreshInsets(QQuickWindow *window)
{
    qreal l = 0, t = 0, r = 0, b = 0;
    bool fromPlatform = false;
    // IME 可见性提前取：部分 GSI 机型把软键盘高度算进 safeArea.top（实测 40dp 状态栏
    // 被污染到 96dp），Qt 6.9+ 的 ApplicationWindow 会自动把这个值绑到 contentItem 的
    // topPadding，键盘一弹整页就下移 56dp。IME 可见期间必须冻结安全区快照（见下面
    // m_lastSafeTop 的更新），并让 QML 用 osSafeTop 显式覆盖自动绑定。
    const QInputMethod *ime = QGuiApplication::inputMethod();
    const bool imeVisible = ime && ime->isVisible();
    // 分屏/多窗口判定只算一次：refreshInsets 被 IME/旋转/几何变化反复触发，
    // 每处 JNI 往返都要单独付一次代价；而且这份值要同时喂给「底部差额」判定与日志，
    // 两处各查一次还可能拿到不一致的瞬时结果。
    const bool multiWin = window ? isMultiWindow(window) : false;
#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    // ---- Android：顶部边距用「JNI 系统状态栏 − Qt 已让出高度」补差额，绝不恒为 0 ----
    // 之前 f34967e 把边距全设 0，只适合 Qt 已把窗口摆到状态栏下沿的机型；在强制
    // edge-to-edge / targetSdk 35 的机型上 Qt 没让出顶部，窗口铺满整屏，边距恒 0 会让
    // 搜索框贴住状态栏、点击无效——即用户反馈的「上边距又为 0」。
    // 差额算法：Qt 已让出（窗口比屏幕矮）→ 差额≤0 不补（不产生空白）；铺满整屏 → 补满
    // 状态栏高度；只让出一部分 → 补足缺口。不能用 safeAreaMargins().top()：实测机型上
    // 它返回 0、但 JNI 读到状态栏 24dp，会导致该类机型上边距仍为 0。只补 top，横屏左右不碰。
    if (window) {
        querySurfaceOffset(window);
        // Android 平台行为分界：API 35 起系统对 targetSdk 35 的应用强制
        // edge-to-edge——窗口表面从屏幕 (0,0) 起铺，状态栏透明覆盖在内容上，
        // 必须按差额补 padding。而 API < 35 的平台（逍遥模拟器 API 28、比亚迪
        // 车机旧 Android 实测）让出系统栏的方式是「把整个 Qt 表面下移到状态栏
        // 下沿」：窗口 mFrame 仍报全屏、DecorView/contentView 的
        // getLocationOnScreen 也报 0,0，但渲染原点实际在 +statusBarTop 处
        // （Main.qml 顶部色标实测：QML y=0 渲染在屏幕 63px = 28dp 处）。
        // 此时 ai.top 只是告诉我们系统已让了多少——再按差额补就是双重让出，
        // 首启播放页控件被推出屏幕底缘；「分屏或旋转后恢复」只是 ROM 后来
        // 停报 insets、topMargin 归 0 掩盖了双重让出。按平台能力区分，
        // 不是按 Qt 版本号。
        const bool surfacePreOffset =
                QNativeInterface::QAndroidApplication::sdkVersion() < 35;
        const AndroidInsets ai = queryAndroidInsets(window->devicePixelRatio());
        if (ai.valid) {
            m_lastOsLeft = ai.left;
            m_lastOsTop = ai.top;
            m_lastOsRight = ai.right;
            m_lastOsBottom = ai.bottom;
            m_insetRetries = 0;
        } else if (m_insetRetries < 6) {
            ++m_insetRetries;
            QPointer<QQuickWindow> guard(window);
            QTimer::singleShot(220, this, [this, guard] {
                if (guard)
                    refreshInsets(guard);
            });
        }
        // 顶部补「差额」= 系统状态栏高度 − Qt 已让出的高度。
        // 不能依赖 safeAreaMargins().top()：实测机型上它返回 0、但 JNI 读到系统状态栏 24dp，
        // 若直接用它当边距就会让 edge-to-edge 机型的搜索框贴住状态栏（上边距=0）。
        //   - Qt 已让出（窗口比屏幕矮一整个状态栏）→ 差额≤0 → 不补（不产生空白）
        //   - 窗口铺满整屏（edge-to-edge）→ 差额=状态栏高度 → 补齐
        //   - 只让出一部分 → 补足缺口
        // ai.top 带 displayCutout 并集（每边取最大），已是该边的合理高度，直接钳制上限即可。
        const int screenH = window->screen() ? window->screen()->geometry().height() : 0;
        if (screenH > 0) {
            // Qt 已让出的顶部高度取「窗口让出」与「safeArea 内缩」两者较大值：
            //  1) 窗口比屏幕矮：Qt 把窗口摆到状态栏下沿（win.y>0 / win.h<screenH），
            //     这类机 QML 原点本就在状态栏下方，差额≤0 不补；
            //  2) Qt 6.9+ 的 ApplicationWindow 会把 contentItem 按 safeAreaMargins 内缩，
            //     此时窗口仍铺满整屏（win.h==screenH），单看高度差算出 0 就补满 ai.top，
            //     与 Qt 的内缩叠加 → 状态栏下方多出一条与状态栏等高的纯白。
            //     挖孔机实测白边 80dp = 40dp 状态栏 + 40dp 重复补，正是这条。
            // 只取较大值屏蔽重复：两台机分别是「窗口让出 72dp / safeTop=0」与
            // 「窗口让出 0 / safeTop=40」，都只补真正的缺口；真正 edge-to-edge 且
            // 两个来源都是 0 的机型仍会补满 ai.top，不会出现贴住状态栏的回归。
            qreal qtInsetTop = qMax(0.0, static_cast<qreal>(screenH - window->height()));
            // 横屏挖孔的左/右安全区：Qt 的 safeAreaMargins 与 JNI DisplayCutout 在不同
            // ROM 上常常只有一个会报，取较大值；两者都为 0 时保持 0（竖屏/桌面/无挖孔）。
            m_lastSafeLeft = ai.left;
            m_lastSafeRight = ai.right;
            // 横向「已让出」= 窗口本身没铺满屏宽（系统把窗口摆在挖孔右侧，win.x > 0）
            // 或 Qt 的 contentItem 已按 safeArea 内缩。
            // 注意这里**不能**把 safeArea.left/right 无条件当成已让出又无条件折抵掉：
            // 实测 PLU110（挖孔 40dp、包围盒 x0..141 只覆盖屏幕竖直中部 78px 高的小圆孔），
            // 整块外壳一起让 40dp 会在左边留一条死白带，播放页封面也不贴边，用户明确否掉。
            // 用户要的是「贴边且完整」：小圆孔不挡内容，外壳从窗口左缘起排即可。
            const int screenW = window->screen() ? window->screen()->geometry().width() : 0;
            qreal qtInsetSide = screenW > 0
                ? qMax(0.0, static_cast<qreal>(screenW - window->x() - window->width())) : 0.0;
            // 版本闸门策略（全文件统一）：QT_VERSION_CHECK 只允许用于「API 存在性」
            // 判断——safeAreaMargins/safeAreaMarginsChanged 是 Qt 6.9 新增接口，
            // 6.5/6.8 等旧 Qt6 编不过去，必须用版本闸住，这属于用户规则里
            // 「新增或接口变了」的合法例外。**行为**分支一律不依赖版本号：
            // 是否自动内缩等运行时特征由 QML 按实际渲染结果探测（见 Main.qml
            // qtAutoSafeArea），保证 6.2/6.5/6.8/6.11 任何 Qt6 版本行为一致。
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
            const QMargins safeArea = window->safeAreaMargins();
            const qreal safeTop = static_cast<qreal>(safeArea.top());
            // 冻结被 IME 污染的 safeArea.top：键盘弹出时它从 40 跳到 96，
            // 若照常更新会让差额算法与 QML 的自动 padding 同时把它当成真实状态栏，
            // 页面在输入全程下移 56dp。IME 可见期间沿用上一次的干净快照。
            // ime->isVisible() 在 adjustResize 机型（GSI/模拟器实测）上常常报 false——
            // 键盘已经把窗口压小、Qt 并不认为 IME 「覆盖」了内容，所以再用「超过系统
            // 状态栏高度」兜底：ai.top 已含挖孔并集，safeArea.top 不该比它更大。
            const bool topPolluted = ai.top > 0 && safeTop > ai.top + 1.0;
            if (!imeVisible && !topPolluted)
                m_lastSafeTop = safeTop;
            qtInsetTop = qMax(qtInsetTop, m_lastSafeTop);
            m_lastSafeLeft = qMax(m_lastSafeLeft, static_cast<qreal>(safeArea.left()));
            m_lastSafeRight = qMax(m_lastSafeRight, static_cast<qreal>(safeArea.right()));
            // safeArea 的横向内缩同样算作「已让出」（见下面统一折抵）
#endif
            // 横向统一「贴边」语义（Qt 6.8.3 / 6.11.1 行为必须一致）：
            // JNI DisplayCutout 的 safe inset 就是 Qt 6.9+ safeAreaMargins.left/right 的
            // 等价物，同样算「已让出」折抵掉。Qt 6.11.1 上 safeArea 折抵后 missingLeft
            // 恒 0（外壳贴边、挖孔条由 Backdrop 反向延伸盖住），用户在真机认可的就是
            // 这个状态；6.8.3 没有 safeArea API，不折抵就会整块退让 40dp —— PLU110
            // 在线升级包实测导航胶囊从 6dp 挪到 46dp（挖孔实际只有 78px 深的小圆孔，
            // 40dp 是保守值），用户否掉的正是这个。
            qtInsetSide = qMax(qtInsetSide, m_lastSafeLeft);
            qtInsetSide = qMax(qtInsetSide, m_lastSafeRight);
            // 表面偏移（DecorView 实测原点）同样算「已让出」：逍遥模拟器/比亚迪车机
            // 一类 ROM 把整个 Qt 表面下移一个状态栏高度，Qt 自己不知道（frame 报全屏、
            // x/y 恒 0,0），差额算法若再补满 ai.top 就是双重让出——首启播放按钮被推出
            // 屏幕底缘（逍遥模拟器色标实测：Qt 渲染原点在屏幕 63px 处）。
            qtInsetTop = qMax(qtInsetTop, m_surfaceOffsetTop);
            qtInsetSide = qMax(qtInsetSide, m_surfaceOffsetLeft);
            // 旧平台（API < 35）：表面已被系统下移 ai.top，全额折抵——
            // missingTop 归 0，QML 不再补状态栏（内容起点 = 表面原点 = 状态栏下沿）。
            if (surfacePreOffset)
                qtInsetTop = qMax(qtInsetTop, ai.top);
            const qreal missingTop = ai.top - qtInsetTop;
            if (missingTop > 1.0)
                t = qMin(missingTop, ai.top);   // 钳制，防挖孔并集偏高补过头

            // 横向同理：横屏挖孔在左/右时，只有「系统没让出」的机型才由 QML 补边距。
            // 旧版把 osSafeLeft 当负 margin 用（insetLeft - osSafeLeft），Qt 6.9+ 关掉
            // 自动 padding 后等于把整块外壳推出窗口左侧，导航栏被裁掉一半。
            const qreal missingLeft = m_lastSafeLeft - qtInsetSide;
            if (missingLeft > 1.0)
                l = qMin(missingLeft, m_lastSafeLeft);
            const qreal missingRight = m_lastSafeRight - qtInsetSide;
            if (missingRight > 1.0)
                r = qMin(missingRight, m_lastSafeRight);
            // 底部同理（原来 Android 路径从不给 b 赋值）：targetSdk 35 强制
            // edge-to-edge 时 Qt 不让出导航栏、availableGeometry 也等于整屏，
            // 底部边距恒 0 —— 三键导航条直接盖住播放页底部那排控制键（真机截图）。
            // 差额 = 导航栏高度 − Qt 已让出/已内缩的高度；IME 弹出时后面会清零。
            //
            // 「窗口在屏幕上的真实底边」必须带上表面原点（m_surfaceOffsetTop）：
            // 车机/部分 ROM 让出系统栏的方式就是把整个表面下移，Qt 的 y() 恒 0、
            // height() 照旧报全屏，只减 window->y() 永远算出 0，底部那截就被裁掉。
            const qreal surfaceBottom = static_cast<qreal>(window->y())
                                        + m_surfaceOffsetTop + window->height();
            qreal qtInsetBottom = qMax(0.0, static_cast<qreal>(screenH) - surfaceBottom);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
            qtInsetBottom = qMax(qtInsetBottom,
                                 static_cast<qreal>(window->safeAreaMargins().bottom()));
#endif
            qreal missingBottom = ai.bottom - qtInsetBottom;
            // 真正溢出「屏幕可用底部」的那一截：表面被下移、窗口高度却没变，内容探出去。
            // 基准必须是「屏幕高 − 底部系统栏」而不是屏幕高本身：
            //   车机「启动即处于分屏」时 ROM 给的窗口是 635x660（=可用区高），同时表面
            //   又被下移了一个状态栏（srf y=32），表面底边 = 32+660 = 692；屏幕高 720，
            //   旧算法 692-720<0 算出溢出 0，实际底部 32dp 埋在 dock(60dp) 里，
            //   播放控件就贴着 dock 顶边（2026-12-11 车机实拍 + 日志）。
            //   改用 720-60=660 作基准：692-660=32，正好是要收回的那一截；
            //   而横屏/正常分屏的窗口高 628、表面底边 660，与可用底边相等 → 仍是 0。
            // osBottom 未知（桌面/首次 JNI 未就绪）时退回只收「真出屏幕」的那部分。
            const qreal osBottomSafe = qMax(0.0, static_cast<qreal>(m_lastOsBottom));
            const qreal usableBottom = qMax(0.0, static_cast<qreal>(screenH) - osBottomSafe);
            const qreal rawOverflow = qMax(0.0, surfaceBottom - usableBottom);
            // 上限钳到一条系统栏：启动瞬间 ROM 常先给一个比屏幕还高的窗口
            // （420x780），此时 rawOverflow 会到 60~120，钳住才不会让整页猛跳。
            // osBottom 未知（桌面 / JNI 未就绪）时只收「真出屏幕」的那部分。
            const qreal overflowBottom =
                    osBottomSafe > 0.5
                        ? qMin(rawOverflow, osBottomSafe)
                        : qMax(0.0, surfaceBottom - static_cast<qreal>(screenH));
            // ---- 分屏 / 多窗口：只按溢出补，绝不按 ai.bottom 补 ----
            // Android 多窗口下窗口由系统摆放，系统保证应用内容不被自己的系统栏盖住；
            // 但车机 ROM（比亚迪 HC-7924190AC 实测 Android 10）分屏后仍把底部 dock
            // 当 systemBars 上报，差额算法就凭空补 45dp —— 整页（不只播放页）往上跳
            // 一截；退出分屏后 ROM 还报旧值，界面就再也回不去横屏的正常位置。
            if (multiWin)
                missingBottom = overflowBottom;
            // ---- 系统已通过「可用区」让出底部：不补 ----
            // availableGeometry 比整屏矮，说明系统把窗口摆在了可用区内（车机把底部
            // dock 从可用区里扣掉了），窗口底边根本没伸进系统栏，再补就是双重让出。
            // 手机 edge-to-edge（targetSdk 35）的 avail 等于整屏，不会命中这条。
            if (missingBottom > 1.0 && window->screen()) {
                const QRect avail = window->screen()->availableGeometry();
                const qreal availBottom = static_cast<qreal>(avail.y() + avail.height());
                if (avail.height() < screenH && surfaceBottom <= availBottom + 1.0)
                    missingBottom = 0;
            }
            b = qMax(missingBottom > 1.0 ? qMin(missingBottom, ai.bottom) : 0.0,
                     overflowBottom);
        }
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        // 安全区异步上报（旋转、系统栏显隐），每个窗口只接一次监听触发重算。
        if (window != m_safeAreaWindow) {
            m_safeAreaWindow = window;
            QPointer<QQuickWindow> guard(window);
            QObject::connect(window, &QWindow::safeAreaMarginsChanged, this,
                             [this, guard] {
                                 if (guard)
                                     refreshInsets(guard);
                             });
        }
#endif
        // 取到有效 insets 或补了 top 即屏蔽 availableGeometry 兜底，避免它改动横屏左右/底部
        if (ai.valid || t > 0)
            fromPlatform = true;
    }
    // 表面被 ROM 下移的设备：输入派发由系统按表面原点换算（实测逍遥模拟器
    // tap 屏幕 y=472dp、Qt 收到 444dp，与渲染位移 +28dp 自洽），无需折抵输入；
    // 渲染侧的溢出已由上面的底部 inset 补齐。
#endif
#if defined(Q_OS_ANDROID) && QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // Qt 5 Android：QtActivity 把窗口摆在状态栏下沿（实测窗口比屏幕矮 28dp），
    // 顶部已经让出，这里绝不能补差额。只需把 statusBarTop 填上真实值，让 QML 的
    // anyTopInset 变真 —— 否则 insetTop/osSafeTop/statusBarTop 三者全 0 会被
    // carNoTopInset 判成「车机自绘状态栏」，再补 48dp，顶部凭空多一大块空白。
    if (window && m_lastOsTop <= 0) {
        const qreal sb = queryStatusBarHeightDp(window->devicePixelRatio());
        if (sb > 0.5)
            m_lastOsTop = sb;
    }
#endif
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0) && !defined(Q_OS_ANDROID)
    // 非 Android 平台：safeAreaMargins 四边都可用（桌面全屏/刘海屏），照常应用。
    if (!fromPlatform && window) {
        const QMargins safe = window->safeAreaMargins();
        if (!safe.isNull()) {
            l = qMax(0, safe.left());
            t = qMax(0, safe.top());
            r = qMax(0, safe.right());
            b = qMax(0, safe.bottom());
            fromPlatform = !safe.isNull();
        }
    }
#endif
    // QWindow::geometry() 和 QScreen 的几何都是设备无关像素，直接同单位相减。
    // 早先在这里把窗口乘了 dpr（以为 QScreen 是物理像素），dpr=2 的手机上右/下安全区
    // 被算成屏幕的一半，Loader 内缩后整个界面只剩左上 1/4。
    if (!fromPlatform && l == 0 && t == 0 && r == 0 && b == 0 && window && window->screen()) {
        // 只在「窗口铺屏」时计算：桌面浮窗被拖到任务栏上时也确实压到了可用区外，
        // 但那种情况该让用户移动窗口，而不是界面凭空缩进去一条
        const bool fillsScreen = isMobile() || window->visibility() == QWindow::Maximized
                                 || window->visibility() == QWindow::FullScreen;
        if (fillsScreen) {
            const QRect avail = window->screen()->availableGeometry();
            const QRect win(window->x(), window->y(), window->width(), window->height());
            // 只补「窗口确实压到系统栏上」的那部分：Qt 在多数平台上已经把窗口放在可用区内，
            // 此时四项都是 0，不会二次留白；车机/手机全屏时才会真的算出边距
            l = qMax(0.0, static_cast<qreal>(avail.left() - win.left()));
            t = qMax(0.0, static_cast<qreal>(avail.top() - win.top()));
            r = qMax(0.0, static_cast<qreal>(win.right() - avail.right()));
            b = qMax(0.0, static_cast<qreal>(win.bottom() - avail.bottom()));
        }
    }

    // ---- 软键盘与安全区去重（仅 Android）----
    // adjustResize 已经把键盘占掉的高度从窗口里扣掉了，此时窗口只剩键盘上方的可见区。
    // 但 Qt 6.9+ 的 safeAreaMargins() 在部分机型上还会把 IME 一并算进 bottom，
    // 两边叠加等于「扣两次」：窗口 527dp 再减掉 265dp 键盘，内容区只剩一百多 dp，
    // 表现就是曲库页一点搜索框，页头和底部标签栏被挤成顶部薄薄一条、下面一片空白。
    // 键盘可见时底部安全区没有意义（那块空间已被键盘盖住），直接清零；收起后按系统栏重算。
#if defined(Q_OS_ANDROID)
    if (imeVisible)
        b = 0;
#endif

    // ---- 兜底：安全区不可能占掉那么多 ----
    // Android 上「adjustResize 已压缩窗口」与「平台上报 IME/系统栏安全区」叠加时，实测会
    // 算出把窗口大半都算成边距的离谱值（曲库页一点搜索框，页头与底部标签栏被压成顶部
    // 扁扁一条，下面一片空白）。真实系统栏最厚也就 60dp 上下，上下加起来超过窗口高度
    // 40% 一定是有误 —— 此时整组丢弃，让内容直接铺满窗口（键盘本身已经把窗口压小了）。
    if (window && window->height() > 0 && t + b > window->height() * 0.4) {
        qWarning("insets: 上下边距异常（%.0f+%.0f / 窗口高 %d dp），丢弃安全区",
                 t, b, window->height());
        l = t = r = b = 0;
    }
    if (window && window->width() > 0 && l + r > window->width() * 0.4) {
        qWarning("insets: 左右边距异常（%.0f+%.0f / 窗口宽 %d dp），丢弃安全区",
                 l, r, window->width());
        l = t = r = b = 0;
    }

    // ---- 分屏 / 多窗口状态迁移：单独留一行 ----
    // 车机上「切分屏后整页上移、切回横屏也不恢复」时，系统可能只改了
    // isInMultiWindowMode() 与系统栏上报值，窗口矩形一模一样 —— 纯几何日志抓不到。
    // 这一行把状态迁移与当时的现场拼在一起（[UI] 前缀，/logs?filter=UI 可直接筛）。
    if (window && int(multiWin) != m_lastMulti) {
        m_lastMulti = int(multiWin);
        const QRect mScr = window->screen() ? window->screen()->geometry() : QRect();
        const QRect mAv = window->screen() ? window->screen()->availableGeometry() : QRect();
        // 「表面真实底边」相对「屏幕可用底边（屏高 − 底部系统栏）」溢出多少：
        // 分屏后整页上移/被遮挡如果这个数在变，说明是 ROM 把表面挪了，
        // 而不是差额算法多补了边距。基准与 refreshInsets 里 b 的算法保持一致，
        // 否则日志会自相矛盾（value=0 但 b=32）。
        const qreal mSurfaceBottom = static_cast<qreal>(window->y()) + m_surfaceOffsetTop
                                     + window->height();
        const qreal mUsableBottom = static_cast<qreal>(mScr.height())
                                    - qMax(0.0, static_cast<qreal>(m_lastOsBottom));
        const qreal mOverflow = qMax(0.0, mSurfaceBottom - mUsableBottom);
        qInfo("[UI] 分屏切换 multi=%d win=%dx%d@%d,%d scr=%dx%d avail=%dx%d@%d,%d "
              "srf=%.0f/%.0f ovf=%.0f/srfB=%.0f/ub=%.0f os=%d/%d/%d/%d safe=%.0f/%.0f/%.0f -> %d,%d,%d,%d",
              int(multiWin), window->width(), window->height(),
              window->x(), window->y(), mScr.width(), mScr.height(),
              mAv.width(), mAv.height(), mAv.x(), mAv.y(),
              m_surfaceOffsetTop, m_surfaceOffsetLeft, mOverflow, mSurfaceBottom, mUsableBottom,
              int(m_lastOsLeft), int(m_lastOsTop), int(m_lastOsRight), int(m_lastOsBottom),
              m_lastSafeTop, m_lastSafeLeft, m_lastSafeRight,
              int(l), int(t), int(r), int(b));
#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        __android_log_print(ANDROID_LOG_INFO, "FuruiInsets",
                            "[UI] 分屏切换 multi=%d win=%dx%d@%d,%d scr=%dx%d avail=%dx%d "
                            "os=%d/%d/%d/%d safe=%.0f/%.0f/%.0f -> %d,%d,%d,%d",
                            int(multiWin), window->width(), window->height(),
                            window->x(), window->y(), mScr.width(), mScr.height(),
                            mAv.width(), mAv.height(),
                            int(m_lastOsLeft), int(m_lastOsTop),
                            int(m_lastOsRight), int(m_lastOsBottom),
                            m_lastSafeTop, m_lastSafeLeft, m_lastSafeRight,
                            int(l), int(t), int(r), int(b));
#endif
    }
    // 窗口几何变化（旋转、分屏、键盘）单独留一行，和安全区值分开看，
    // 便于判断「留白是系统栏占的」还是「Qt 自己把窗口挪下去了」
    if (window && window->geometry() != m_lastGeom) {
        m_lastGeom = window->geometry();
        const QRect scr = window->screen() ? window->screen()->geometry() : QRect();
        const QRect av = window->screen() ? window->screen()->availableGeometry() : QRect();
        QQuickItem *c = window->contentItem();
        // 旋转/分屏/键盘三种变化都走这里：avail 与 multi 必须一起打，否则
        // 「窗口没变、可用区变了」这类只有 ROM 知道的变化会完全不留痕。
        qInfo("[UI] geom: win=%d,%d %dx%d screen=%dx%d avail=%dx%d@%d,%d multi=%d dpr=%.2f "
              "content=%d,%d %dx%d",
              window->x(), window->y(), window->width(), window->height(),
              scr.width(), scr.height(), av.width(), av.height(), av.x(), av.y(),
              int(multiWin), window->devicePixelRatio(),
              c ? int(c->x()) : -1, c ? int(c->y()) : -1,
              c ? int(c->width()) : -1, c ? int(c->height()) : -1);
        // 旋转后系统栏状态有过渡期：刚转过去的一瞬间 statusBars 可能报 0（bar 还在
        // 收起/展开动画里），随后才稳定。Qt 6.9+ 有 safeAreaMarginsChanged 异步回调
        // 兜底，6.8.3 没有 —— 错误快照会一直卡住（PLU110 实测：横屏后顶部边距丢失、
        // 搜索框钻进状态栏，用户手动再切一次横竖屏才恢复）。这里几何变化后延迟
        // 重查三次，让两种 Qt 版本都能拿到稳定值；第三档 2.5s 给车机一类系统栏
        // 动画/服务启动特别慢的设备（比亚迪车机首启底部导航条 inset 迟到，播放
        // 控制键被遮，分屏或旋转触发重查才恢复——用户反馈）。
        QPointer<QQuickWindow> guard(window);
        QTimer::singleShot(350, this, [this, guard] {
            if (guard)
                refreshInsets(guard);
        });
        QTimer::singleShot(1000, this, [this, guard] {
            if (guard)
                refreshInsets(guard);
        });
        QTimer::singleShot(2500, this, [this, guard] {
            if (guard)
                refreshInsets(guard);
        });
    }
    // 首次或值变化都打一行；原来值恒为 0 时会因 qFuzzyCompare 早退、永远看不到诊断日志。
    // 横竖屏切换时 l/t/r/b 可能都是 0（Qt 自己内缩了内容区、边距差额为 0），
    // 但 safeAreaMargins 的原始值变了（顶部↔左侧挖孔），必须继续往下 emit，
    // QML 的 osSafeTop/osSafeLeft 才能刷新、窗口背景才能反向延伸覆盖新的挖孔边。
    static bool s_firstInsetsLog = true;
    if (!s_firstInsetsLog && qFuzzyCompare(l, m_insetLeft) && qFuzzyCompare(t, m_insetTop)
        && qFuzzyCompare(r, m_insetRight) && qFuzzyCompare(b, m_insetBottom)
        && m_insetBottomOverflow == m_emittedBottomOverflow
        && qFuzzyCompare(m_lastSafeTop, m_emittedSafeTop)
        && qFuzzyCompare(m_lastSafeLeft, m_emittedSafeLeft)
        && qFuzzyCompare(m_lastSafeRight, m_emittedSafeRight)
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        // 仅 Qt5：l/t/r/b 恒为 0，只有 statusBarTop 会从 0 变成真实值（首帧 JNI
        // 可能还没就绪），把值变了必须 emit，否则 QML 的 anyTopInset 永远为假、
        // 车机兜底一直误伤。Qt6 的早退逻辑保持原样，不因这次改动多抛信号。
        && qFuzzyCompare(m_lastOsTop, m_emittedOsTop)
#endif
        )
        return;
    s_firstInsetsLog = false;
    // 每次安全区变化都留一行：现场排查「界面被挤到顶部 / 留白太大」时，
    // 一眼能看出是窗口被压扁、系统栏占位，还是两套算法给出了不同答案。
    // multi / ignoreB / avail 必须一起打：
    //   multi=1  → 分屏，底部差额已按「溢出」重算（车机 ROM 仍上报 dock 高度）
    //   ignoreB=1 → 用户开了「忽略底部安全区」，最终底部边距被 QML 强制 0
    //   avail    → 系统可用区，比整屏矮说明系统自己让出了系统栏，不该再补
    {
        const QRect iScr = window && window->screen() ? window->screen()->geometry() : QRect();
        const QRect iAv = window && window->screen() ? window->screen()->availableGeometry()
                                                     : QRect();
        const int ignoreB = Settings::boolean(QStringLiteral("ignoreBottomInset"), false) ? 1 : 0;
        // ub = 屏幕可用底边（屏高 − 底部系统栏）：b 的溢出判据就是拿表面底边和它比，
        // 排查「底部被 dock 遮挡」时先看这一对（srfB 在分屏切换行里）。
        const qreal iUb = static_cast<qreal>(iScr.height())
                          - qMax(0.0, static_cast<qreal>(m_lastOsBottom));
        qInfo("[UI] insets: win=%dx%d at %d,%d scr=%dx%d avail=%dx%d@%d,%d "
              "os=%d,%d,%d,%d ub=%.0f safeT/L/R=%.0f/%.0f/%.0f ime=%d src=%s srf=%.0f/%.0f "
              "multi=%d ignoreB=%d -> %d,%d,%d,%d",
              window ? int(window->width()) : -1, window ? int(window->height()) : -1,
              window ? window->x() : -1, window ? int(window->y()) : -1,
              iScr.width(), iScr.height(), iAv.width(), iAv.height(), iAv.x(), iAv.y(),
              int(m_lastOsLeft), int(m_lastOsTop), int(m_lastOsRight), int(m_lastOsBottom),
              iUb,
              m_lastSafeTop, m_lastSafeLeft, m_lastSafeRight,
              int(imeVisible),
              fromPlatform ? "os" : "fallback",
              m_surfaceOffsetTop, m_surfaceOffsetLeft,
              int(multiWin), ignoreB,
              int(l), int(t), int(r), int(b));
    }
#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    // Logger 会把 qInfo 劫持到 furui.log（release 包拿不到），真机排查时直接
    // 同时打一份到 logcat：adb logcat -s FuruiInsets
    __android_log_print(ANDROID_LOG_INFO, "FuruiInsets",
                        "[UI] insets: win=%dx%d at %d,%d os=%d,%d,%d safeT/L/R=%.0f/%.0f/%.0f "
                        "ime=%d src=%s srf=%.0f/%.0f multi=%d -> %d,%d,%d,%d",
                        window ? int(window->width()) : -1, window ? int(window->height()) : -1,
                        window ? window->x() : -1, window ? int(window->y()) : -1,
                        int(m_lastOsLeft), int(m_lastOsTop), int(m_lastOsRight),
                        m_lastSafeTop, m_lastSafeLeft, m_lastSafeRight,
                        int(imeVisible),
                        fromPlatform ? "os" : "fallback",
                        m_surfaceOffsetTop, m_surfaceOffsetLeft,
                        int(multiWin),
                        int(l), int(t), int(r), int(b));
#endif
    m_insetLeft = l;
    m_insetTop = t;
    m_insetRight = r;
    m_insetBottom = b;
    // 这次的底部边距里有没有「内容真的越界」成分：
    // 表面真实底边 > 屏幕可用底边（屏高 − 底部系统栏）即为越界。QML 用它把
    // 「忽略底部安全区」开关限制在「系统栏让位」范围内 —— 越界是不可争的事实，
    // 开关不该把它一起抹掉，否则 ROM 把窗口顶进 dock 时内容就永远收不回来。
    if (b > 0.5 && window && window->screen()) {
        const qreal scrH = static_cast<qreal>(window->screen()->geometry().height());
        const qreal usable = scrH - qMax(0.0, static_cast<qreal>(m_lastOsBottom));
        const qreal srfBottom = static_cast<qreal>(window->y()) + m_surfaceOffsetTop
                                + window->height();
        m_insetBottomOverflow = srfBottom > usable + 1.0;
    } else {
        m_insetBottomOverflow = false;
    }
    m_emittedSafeTop = m_lastSafeTop;
    m_emittedSafeLeft = m_lastSafeLeft;
    m_emittedSafeRight = m_lastSafeRight;
    m_emittedOsTop = m_lastOsTop;
    m_emittedBottomOverflow = m_insetBottomOverflow;
    {
        // 诊断快照：分屏/旋转后「整页上移」到底是边距多补还是窗口没恢复，
        // 靠这一行数字直接判定（设置页「诊断报告」会带上）。
        const QRect winRect = window ? window->geometry() : QRect();
        const QRect scr = (window && window->screen())
                              ? window->screen()->geometry() : QRect();
        const QRect av = (window && window->screen())
                              ? window->screen()->availableGeometry() : QRect();
        m_diag = QStringLiteral("win=%1x%2@%3,%4 scr=%5x%6@%7,%8 avail=%9x%10@%11,%12 "
                                "srf=%13/%14 os=%15/%16/%17/%18 safe=%19/%20/%21 "
                                "-> %22/%23/%24/%25 multi=%26 ignoreB=%27")
                     .arg(winRect.width()).arg(winRect.height())
                     .arg(winRect.x()).arg(winRect.y())
                     .arg(scr.width()).arg(scr.height())
                     .arg(scr.x()).arg(scr.y())
                     .arg(av.width()).arg(av.height())
                     .arg(av.x()).arg(av.y())
                     .arg(int(m_surfaceOffsetTop)).arg(int(m_surfaceOffsetLeft))
                     .arg(int(m_lastOsLeft)).arg(int(m_lastOsTop))
                     .arg(int(m_lastOsRight)).arg(int(m_lastOsBottom))
                     .arg(int(m_lastSafeTop)).arg(int(m_lastSafeLeft))
                     .arg(int(m_lastSafeRight))
                     .arg(int(l)).arg(int(t)).arg(int(r)).arg(int(b))
                     .arg(multiWin ? 1 : 0)
                     .arg(Settings::boolean(QStringLiteral("ignoreBottomInset"), false) ? 1 : 0);
    }
    emit insetsChanged();
}

bool PlatformAdapter::touchPrimary() const
{
    if (isMobile())
        return true;
    // 桌面/车机桌面外壳：直接问系统有没有触摸屏。以前是设置页里的手开关，容易忘了开；
    // 现在跟随系统自动判断——Windows 触屏一体机、车机主机自动为真，纯鼠标桌面为假。
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QList<const QInputDevice *> devices = QInputDevice::devices();
    for (const QInputDevice *dev : devices) {
        if (dev && dev->type() == QInputDevice::DeviceType::TouchScreen)
            return true;
    }
#else
    const QList<const QTouchDevice *> devices = QTouchDevice::devices();
    for (const QTouchDevice *dev : devices) {
        if (dev && dev->type() == QTouchDevice::TouchScreen)
            return true;
    }
#endif
    return false;
}

} // namespace Furui
