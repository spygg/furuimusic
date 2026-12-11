#include "Feedback.h"
#include "Logger.h"
#include "Version.h"

#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSysInfo>
#include <QUrl>
#include <QUrlQuery>

#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
// QNativeInterface::QAndroidApplication 的真实头文件（Qt 6.8 没有前一版路径）
#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#endif

namespace Furui {
namespace {

constexpr const char *kRecipient = "justrock@outlook.com";

// 邮件主题与正文骨架：设备信息永远自动带上（桌面 mailto 塞不了日志，
// 这几行往往就是定位问题的全部线索），用户正文追加在后面。
QString mailSubject()
{
    return QStringLiteral("福瑞音乐 v%1 用户反馈")
        .arg(QStringLiteral(FURUI_APP_VERSION));
}

QString mailBody(const QString &body)
{
    QStringList lines;
    lines << QStringLiteral("── 设备信息（自动附加） ──");
    lines << QStringLiteral("应用: 福瑞音乐 v%1").arg(QStringLiteral(FURUI_APP_VERSION));
    lines << QStringLiteral("系统: %1 (%2)")
                 .arg(QSysInfo::prettyProductName(),
                      QSysInfo::currentCpuArchitecture());
    lines << QStringLiteral("Qt: %1 (%2)")
                 .arg(QString::fromLatin1(qVersion()),
                      QGuiApplication::platformName());
    lines << QStringLiteral("时间: %1")
                 .arg(QDateTime::currentDateTime()
                          .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    lines << QString();
    lines << QStringLiteral("── 反馈内容 ──");
    lines << (body.isEmpty() ? QStringLiteral("(用户未填写正文)") : body);
    return lines.join(QLatin1Char('\n'));
}

QStringList attachmentPaths(const QStringList &photos, bool includeLogs)
{
    QStringList paths(photos);
    if (includeLogs) {
        const QString log = Logger::instance()->filePath();
        if (QFileInfo::exists(log))
            paths << log;
    }
    // 去重 + 剔除不存在的：空路径 / 已被用户删掉的截图不进附件列表。
    // QML 选择器给的是 file:// URL（Android SAF 场景 Qt 会先把内容拷进缓存再
    // 回本地路径），统一在这里转本地路径。
    QStringList out;
    for (const QString &entry : paths) {
        const QString p = entry.startsWith(QLatin1String("file:"),
                                           Qt::CaseInsensitive)
                              ? QUrl(entry).toLocalFile()
                              : entry;
        if (p.isEmpty() || out.contains(p) || !QFileInfo::exists(p))
            continue;
        out << p;
    }
    return out;
}

#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
// 私有目录/缓存里的文件转 content://，邮件 App 才有读权限。
// 单文件失败（路径无效等）返回空 Uri，由调用方跳过。
QJniObject androidContentUri(const QString &path, const QString &authority)
{
    QJniEnvironment env;
    const QJniObject jpath = QJniObject::fromString(path);
    QJniObject file("java/io/File", jpath.object<jstring>());
    if (!file.isValid() || env->ExceptionCheck()) {
        env->ExceptionClear();
        return QJniObject();
    }
    const QJniObject jAuth = QJniObject::fromString(authority);
    QJniObject uri = QJniObject::callStaticObjectMethod(
        "androidx/core/content/FileProvider", "getUriForFile",
        "(Landroid/content/Context;Ljava/lang/String;Ljava/io/File;)Landroid/net/Uri;",
        QNativeInterface::QAndroidApplication::context().object(),
        jAuth.object<jstring>(), file.object());
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return QJniObject();
    }
    return uri;
}
#endif

} // namespace

Feedback::Feedback(QObject *parent)
    : QObject(parent)
{
}

QString Feedback::logPath() const
{
    return Logger::instance()->filePath();
}

QString Feedback::send(const QString &body, const QStringList &photos,
                       bool includeLogs)
{
    if (body.trimmed().isEmpty() && photos.isEmpty() && !includeLogs)
        return QStringLiteral("先写点内容，或选张截图再发");

    const QStringList attachments = attachmentPaths(photos, includeLogs);
    const QString subject = mailSubject();
    const QString text = mailBody(body.trimmed());

#if defined(Q_OS_ANDROID) && QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QJniEnvironment env;
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid())
        return QStringLiteral("无法获取应用上下文，请改用截图 + 微信反馈");

    // authority 必须按运行时包名拼（车机特供版不是 cn.furui.music），
    // 与 Diagnostics::androidShareFile 同一套规则
    const QJniObject pkgObj = context.callObjectMethod(
        "getPackageName", "()Ljava/lang/String;");
    const QString pkg = pkgObj.isValid() ? pkgObj.toString() : QString();
    const QString authority = (pkg.isEmpty() ? QStringLiteral("cn.furui.music")
                                             : pkg)
                              + QStringLiteral(".qtprovider");

    QJniObject intent("android/content/Intent");
    if (attachments.isEmpty()) {
        // 纯文字：mailto: 是邮件目标识别最稳的协议，Gmail / 系统邮件都认
        intent.callObjectMethod("setAction", "(Ljava/lang/String;)Landroid/content/Intent;",
                                QJniObject::fromString(QStringLiteral(
                                    "android.intent.action.SENDTO"))
                                    .object<jstring>());
        const QString uri = QStringLiteral("mailto:%1?subject=%2&body=%3")
                                .arg(QString::fromLatin1(kRecipient),
                                     QUrl::toPercentEncoding(subject),
                                     QUrl::toPercentEncoding(text));
        intent.callObjectMethod("setData", "(Landroid/net/Uri;)Landroid/content/Intent;",
                                QJniObject::fromString(uri).object<jstring>());
    } else {
        // 带附件：SEND_MULTIPLE + message/rfc822 只让邮件应用出现在分享面板
        intent.callObjectMethod("setAction", "(Ljava/lang/String;)Landroid/content/Intent;",
                                QJniObject::fromString(QStringLiteral(
                                    "android.intent.action.SEND_MULTIPLE"))
                                    .object<jstring>());
        intent.callObjectMethod("setType", "(Ljava/lang/String;)Landroid/content/Intent;",
                                QJniObject::fromString(QStringLiteral("message/rfc822"))
                                    .object<jstring>());
        intent.callObjectMethod("putExtra",
                                "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;",
                                QJniObject::fromString(QStringLiteral(
                                    "android.intent.extra.SUBJECT"))
                                    .object<jstring>(),
                                QJniObject::fromString(subject).object<jstring>());
        intent.callObjectMethod("putExtra",
                                "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;",
                                QJniObject::fromString(QStringLiteral(
                                    "android.intent.extra.TEXT"))
                                    .object<jstring>(),
                                QJniObject::fromString(text).object<jstring>());

        // EXTRA_EMAIL 需要 String[]：JNI 手搓对象数组
        jclass strClass = env->FindClass("java/lang/String");
        jstring jMail = env->NewStringUTF(kRecipient);
        jobjectArray emails = env->NewObjectArray(1, strClass, jMail);
        intent.callObjectMethod(
            "putExtra", "(Ljava/lang/String;[Ljava/lang/String;)Landroid/content/Intent;",
            QJniObject::fromString(QStringLiteral("android.intent.extra.EMAIL"))
                .object<jstring>(),
            emails);
        env->DeleteLocalRef(jMail);
        env->DeleteLocalRef(emails);

        // 附件 URI 列表（ArrayList<Uri> 同时实现 Serializable，走 putExtra 的
        // Serializable 重载）
        QJniObject uris("java/util/ArrayList", "()V");
        int attached = 0;
        for (const QString &p : attachments) {
            const QJniObject uri = androidContentUri(p, authority);
            if (!uri.isValid())
                continue;
            uris.callObjectMethod("add", "(Ljava/lang/Object;)Z", uri.object());
            ++attached;
        }
        if (attached > 0) {
            intent.callObjectMethod(
                "putExtra",
                "(Ljava/lang/String;Ljava/io/Serializable;)Landroid/content/Intent;",
                QJniObject::fromString(QStringLiteral("android.intent.extra.STREAM"))
                    .object<jstring>(),
                uris.object());
        }
        // 全部附件都转 URI 失败（理论不该发生）：退回纯文字 mailto
        if (attached == 0) {
            const QString uri = QStringLiteral("mailto:%1?subject=%2&body=%3")
                                    .arg(QString::fromLatin1(kRecipient),
                                         QUrl::toPercentEncoding(subject),
                                         QUrl::toPercentEncoding(text));
            intent.callObjectMethod("setAction", "(Ljava/lang/String;)Landroid/content/Intent;",
                                    QJniObject::fromString(QStringLiteral(
                                        "android.intent.action.SENDTO"))
                                        .object<jstring>());
            intent.callObjectMethod("setData", "(Landroid/net/Uri;)Landroid/content/Intent;",
                                    QJniObject::fromString(uri).object<jstring>());
        }
    }
    intent.callObjectMethod("addFlags", "(I)Landroid/content/Intent;", jint(1)); // GRANT_READ

    QJniObject chooser = QJniObject::callStaticObjectMethod(
        "android/content/Intent", "createChooser",
        "(Landroid/content/Intent;Ljava/lang/CharSequence;)Landroid/content/Intent;",
        intent.object(),
        QJniObject::fromString(QStringLiteral("选择邮件应用发送反馈")).object<jstring>());
    const QJniObject target = chooser.isValid() ? chooser : intent;
    // NEW_TASK | CLEAR_TOP（与 Diagnostics 同款），避免从非 Activity 上下文启动抛异常
    target.callObjectMethod("addFlags", "(I)Landroid/content/Intent;", jint(0x14000000));
    context.callObjectMethod("startActivity", "(Landroid/content/Intent;)V", target.object());
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return QStringLiteral("没有找到可用的邮件应用，请安装后重试");
    }
    Logger::write(QStringLiteral("I"),
                  QStringLiteral("[反馈] 已调起邮件应用，附件 %1 个").arg(attachments.size()));
    return attachments.isEmpty()
               ? QStringLiteral("已调起邮件应用，请在里面点发送")
               : QStringLiteral("已调起邮件应用（%1 个附件），请在里面点发送")
                     .arg(attachments.size());
#else
    // 桌面：mailto: 打开系统默认邮件客户端（Outlook / Thunderbird 会预填
    // 收件人、主题、正文）。SMTP 协议里没有「替用户带附件」，选了截图或
    // 日志就把路径复制进剪贴板，用户拖进邮件即可。
    QUrl mail;
    mail.setScheme(QStringLiteral("mailto"));
    mail.setPath(QString::fromLatin1(kRecipient));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("subject"), subject);
    query.addQueryItem(QStringLiteral("body"), text);
    mail.setQuery(query);
    if (!QDesktopServices::openUrl(mail))
        return QStringLiteral("本机没有可用的邮件客户端，请直接写邮件到 %1")
            .arg(QString::fromLatin1(kRecipient));
    Logger::write(QStringLiteral("I"),
                  QStringLiteral("[反馈] 已打开邮件客户端，附件 %1 个")
                      .arg(attachments.size()));
    if (!attachments.isEmpty()) {
        if (QGuiApplication::clipboard())
            QGuiApplication::clipboard()->setText(
                attachments.join(QLatin1Char('\n')));
        return QStringLiteral("邮件已打开；截图/日志的路径已复制到剪贴板，"
                              "请在邮件里手动添加附件后发送");
    }
    return QStringLiteral("邮件已打开，请在里面点发送");
#endif
}

} // namespace Furui
