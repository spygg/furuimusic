#pragma once
// 福瑞音乐 - 用户反馈
//
// 反馈走系统邮件客户端：正文、截图、日志都由用户在设备上现选现发，
// 程序只负责「组内容 + 调起邮件应用」，不内置任何 SMTP 凭据。
//   - Android：ACTION_SENDTO(mailto) / ACTION_SEND_MULTIPLE(带附件)，
//     附件经 FileProvider 转 content://，邮件 App 直接可读；
//   - 桌面：QDesktopServices 打开 mailto: 链接（主题/正文预填），
//     邮件协议本身不支持程序侧塞附件，把附件路径写进剪贴板，
//     用户在邮件客户端里手动添加即可。
#include <QObject>
#include <QString>
#include <QStringList>

namespace Furui {

class Feedback : public QObject {
    Q_OBJECT
    // 当天日志文件路径（弹层里展示「附带日志」的大小说明用）
    Q_PROPERTY(QString logPath READ logPath CONSTANT)

public:
    explicit Feedback(QObject *parent = nullptr);

    QString logPath() const;

    // body 用户正文；photos 本地图片路径列表；includeLogs 附带最近日志文件。
    // 返回给 QML 的结果文案（成功时是「已调起…」的提示，失败时是原因）。
    Q_INVOKABLE QString send(const QString &body, const QStringList &photos,
                             bool includeLogs);
};

} // namespace Furui
