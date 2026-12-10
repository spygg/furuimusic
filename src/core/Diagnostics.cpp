#include "Diagnostics.h"

#include <QClipboard>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QScreen>
#include <QStandardPaths>
#include <QSysInfo>
#include <QStringList>

#include "Logger.h"
#include "Settings.h"
#include "Version.h"

#if defined(Q_OS_ANDROID)
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QJniEnvironment>
#include <QJniObject>
// QNativeInterface::QAndroidApplication 的真实头文件（Qt 6.8 没有前一版路径）
#include <QtCore/qcoreapplication_platform.h>
#else
#include <QAndroidJniEnvironment>
#include <QAndroidJniObject>
#include <QtAndroidExtras>
#endif
#endif

namespace Furui {

namespace {

// 车机/平板常见分辨率标签，方便一眼看出是不是超宽车机屏（1920x720 这类）
QString screenSummary()
{
    const QScreen *scr = QGuiApplication::primaryScreen();
    if (!scr) return QStringLiteral("屏幕: 未知");

    const QSize px = scr->size();
    const qreal dpr = scr->devicePixelRatio();
    const qreal dpW = dpr > 0 ? px.width() / dpr : px.width();
    const qreal dpH = dpr > 0 ? px.height() / dpr : px.height();
    return QStringLiteral("屏幕: %1x%2px  %3x%4dp  dpr=%5  dpi=%6  刷新=%7Hz")
        .arg(px.width())
        .arg(px.height())
        .arg(qRound(dpW))
        .arg(qRound(dpH))
        .arg(dpr, 0, 'g', 3)
        .arg(qRound(scr->physicalDotsPerInch()))
        .arg(scr->refreshRate(), 0, 'g', 3);
}

#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
// 用系统分享把日志文件送出去：FileProvider 把私有目录文件转成 content://，
// 目标应用（微信 / 邮件 / 文件管理器）都能收到，用户不必知道文件在哪。
bool androidShareFile(const QString &path, const QString &text)
{
    QJniEnvironment env;
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return false;

    const QJniObject jpath = QJniObject::fromString(path);
    // QJniObject 的变参构造：按形参类型自动推导 Java 构造函数签名。
    // 类名必须是 const char*（不能传 QString），所以这里用纯 ASCII 字面量。
    QJniObject file("java/io/File", jpath.object<jstring>());
    if (!file.isValid() || env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }

    // authority 必须按运行时包名拼：车机特供版 applicationId 不是 cn.furui.music
    const QJniObject pkgObj = context.callObjectMethod("getPackageName",
                                                       "()Ljava/lang/String;");
    const QString pkg = pkgObj.isValid() ? pkgObj.toString() : QString();
    const QString authority = (pkg.isEmpty() ? QStringLiteral("cn.furui.music") : pkg)
                              + QStringLiteral(".qtprovider");
    const QJniObject jAuth = QJniObject::fromString(authority);

    QJniObject uri = QJniObject::callStaticObjectMethod(
        "androidx/core/content/FileProvider", "getUriForFile",
        "(Landroid/content/Context;Ljava/lang/String;Ljava/io/File;)Landroid/net/Uri;",
        context.object(), jAuth.object<jstring>(), file.object());
    if (!uri.isValid() || env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }

    QJniObject intent("android/content/Intent");
    intent.callObjectMethod("setAction", "(Ljava/lang/String;)Landroid/content/Intent;",
                            QJniObject::fromString(QStringLiteral("android.intent.action.SEND"))
                                .object<jstring>());
    intent.callObjectMethod("setType", "(Ljava/lang/String;)Landroid/content/Intent;",
                            QJniObject::fromString(QStringLiteral("text/plain"))
                                .object<jstring>());
    // 正文也塞一份：只认文本的分享目标（短信、便签）同样能拿到内容
    intent.callObjectMethod("putExtra",
                            "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;",
                            QJniObject::fromString(QStringLiteral("android.intent.extra.TEXT"))
                                .object<jstring>(),
                            QJniObject::fromString(text).object<jstring>());
    intent.callObjectMethod("putExtra",
                            "(Ljava/lang/String;Landroid/os/Parcelable;)Landroid/content/Intent;",
                            QJniObject::fromString(QStringLiteral("android.intent.extra.STREAM"))
                                .object<jstring>(),
                            uri.object());
    // FLAG_GRANT_READ_URI_PERMISSION
    intent.callObjectMethod("addFlags", "(I)Landroid/content/Intent;", jint(1));

    QJniObject chooser = QJniObject::callStaticObjectMethod(
        "android/content/Intent", "createChooser",
        "(Landroid/content/Intent;Ljava/lang/CharSequence;)Landroid/content/Intent;",
        intent.object(),
        QJniObject::fromString(QStringLiteral("分享诊断日志")).object<jstring>());
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }
    const QJniObject target = chooser.isValid() ? chooser : intent;
    // NEW_TASK | CLEAR_TOP，避免从非 Activity 上下文启动时抛异常
    target.callObjectMethod("addFlags", "(I)Landroid/content/Intent;", jint(0x14000000));
    context.callObjectMethod("startActivity", "(Landroid/content/Intent;)V", target.object());
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }
    return true;
}
#endif

} // namespace

Diagnostics::Diagnostics(QObject *parent)
    : QObject(parent)
{
}

QString Diagnostics::logPath() const
{
    return Logger::instance()->filePath();
}

QString Diagnostics::deviceHeader() const
{
    QStringList lines;
    lines << QStringLiteral("应用: 福瑞音乐 v%1").arg(QStringLiteral(FURUI_APP_VERSION));
    lines << QStringLiteral("系统: %1 %2 (%3)  内核 %4")
                 .arg(QSysInfo::prettyProductName(),
                      QSysInfo::productVersion(),
                      QSysInfo::currentCpuArchitecture(),
                      QSysInfo::kernelVersion());
    lines << QStringLiteral("Qt: %1  (%2)")
                 .arg(QString::fromLatin1(qVersion()), QGuiApplication::platformName());
    lines << screenSummary();
    lines << QStringLiteral("日志文件: %1").arg(QDir::toNativeSeparators(logPath()));
    return lines.join(QLatin1Char('\n'));
}

void Diagnostics::capture(const QString &tag, const QVariantMap &metrics)
{
    QStringList lines;
    lines << QStringLiteral("── 布局快照 [%1] %2 ──")
                 .arg(tag,
                      QDateTime::currentDateTime().toString(QStringLiteral("MM-dd HH:mm:ss.zzz")));
    // 扁平表按名字排序：不同触发点的快照能逐行对上，肉眼看差异最快
    QStringList keys = metrics.keys();
    keys.sort();
    for (const QString &k : keys) {
        const QVariant v = metrics.value(k);
        QString text;
        // Qt5 没有 QVariant::typeId()，用 type() 走同一套 QMetaType 判定
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const int type = v.typeId();
#else
        const int type = int(v.type());
#endif
        if (type == QMetaType::Double || type == QMetaType::Float)
            text = QString::number(v.toDouble(), 'g', 6);
        else
            text = v.toString();
        lines << QStringLiteral("  %1 = %2").arg(k, -22).arg(text);
    }

    const QString block = lines.join(QLatin1Char('\n'));
    m_last = block;
    // 走 qInfo 而不是 Logger::write：Qt 消息处理器会同时写 logcat 与日志文件。
    // 平板/模拟器接着 adb 时能直接看，车机则靠设置页「复制/分享」带走。
    qInfo().noquote() << block;
    emit reportChanged();
}

QString Diagnostics::report(int logLines) const
{
    QString text = QStringLiteral("===== 福瑞音乐 诊断报告 =====\n");
    text += deviceHeader();
    text += QLatin1Char('\n');
    if (!m_last.isEmpty()) {
        text += QLatin1Char('\n');
        text += m_last;
        text += QLatin1Char('\n');
    }
    const int n = logLines > 0 ? logLines : 200;
    // 界面切换/安全区专段排在全量日志之前：这一段是所有带 [UI] 前缀的行
    // （窗口几何、安全区、分屏迁移、切页、播放页版式），车机「整页上移」类问题
    // 只需要这十几行，用户复制/分享时也不必在海量播放日志里找。
    const QString uiTrace = Logger::instance()->recentText(200, QStringLiteral("UI"));
    if (!uiTrace.isEmpty()) {
        text += QStringLiteral("\n===== 界面切换 / 安全区（[UI]）=====\n");
        text += uiTrace;
        text += QLatin1Char('\n');
    }
    const QString tail = Logger::instance()->recentText(n);
    if (!tail.isEmpty()) {
        text += QStringLiteral("\n===== 最近 %1 行日志 =====\n").arg(n);
        text += tail;
        text += QLatin1Char('\n');
    }
    if (!Logger::instance()->fileEnabled())
        text += QStringLiteral("\n（日志文件未开启，以上仅为本次运行的内存缓冲）\n");
    return text;
}

bool Diagnostics::copy()
{
    if (!QGuiApplication::clipboard()) return false;
    QGuiApplication::clipboard()->setText(report(300));
    Logger::write(QStringLiteral("I"), QStringLiteral("[诊断] 报告已复制到剪贴板"));
    return true;
}

QString Diagnostics::share()
{
    const QString text = report(400);

    // 落一份文件：分享用文件、用户也能自己翻到
    const QString dir = Settings::dataDir() + QStringLiteral("/diag");
    QDir().mkpath(dir);
    const QString name = QStringLiteral("furui-diag-%1.txt")
                             .arg(QDateTime::currentDateTime()
                                      .toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const QString path = dir + QLatin1Char('/') + name;
    bool written = false;
    {
        QFile f(path);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(text.toUtf8());
            f.close();
            written = true;
        }
    }

#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    if (written && androidShareFile(path, text)) {
        Logger::write(QStringLiteral("I"),
                      QStringLiteral("[诊断] 已调起系统分享：%1").arg(path));
        return QStringLiteral("已调起系统分享，选择微信/邮件发出去即可");
    }
#endif

    // 没有分享目标（车机常见）或分享失败：退回剪贴板 + 落盘提示
    copy();
    if (written) {
        Logger::write(QStringLiteral("I"), QStringLiteral("[诊断] 报告已落盘：%1").arg(path));
        return QStringLiteral("已复制到剪贴板，并保存到 %1").arg(QDir::toNativeSeparators(path));
    }
    return QStringLiteral("已复制到剪贴板");
}

void Diagnostics::note(const QString &message)
{
    Logger::write(QStringLiteral("I"), QStringLiteral("[诊断] ") + message);
}

} // namespace Furui
