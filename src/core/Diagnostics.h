#pragma once
// 福瑞音乐 - 现场诊断
//
// 车机 / 一体机没有 adb，出了布局、安全区、播放之类的毛病，只能靠用户把「现场」
// 带回来。这里做两件事：
//   1) QML 把容易被设备差异坑到的运行时数值（窗口、insets、外壳、页面几何）
//      主动推上来，统一写进 Logger（内存环形缓冲 + 日志文件），带时间戳可回溯；
//   2) 提供「一键复制 / 分享」整份报告（设备信息 + 最近一次快照 + 日志尾部），
//      用户复制粘贴到微信发过来，就相当于远程拿到了一次 adb 现场。
#include <QObject>
#include <QString>
#include <QVariantMap>

namespace Furui {

class Diagnostics : public QObject {
    Q_OBJECT
    // 当天日志文件路径（设置页展示用）
    Q_PROPERTY(QString logPath READ logPath NOTIFY reportChanged)
    // 最近一次布局快照（设置页「诊断」面板实时展示用）
    Q_PROPERTY(QString lastReport READ lastReport NOTIFY reportChanged)

public:
    explicit Diagnostics(QObject *parent = nullptr);

    QString logPath() const;
    QString lastReport() const { return m_last; }

    // QML 侧把真实布局数值推上来。tag 区分触发点（启动 / 转屏 / 切壳 / 切页 /
    // 键盘 / 设置页手动），metrics 是「名字 → 数值」的扁平表，按名字排序后打印。
    Q_INVOKABLE void capture(const QString &tag, const QVariantMap &metrics);
    // 完整报告：设备信息 + 最近一次快照 + 日志尾部（给设置页展示 / 复制 / 分享）
    Q_INVOKABLE QString report(int logLines = 200) const;
    Q_INVOKABLE bool copy();
    // Android 走系统分享（FileProvider 转 content://），其它平台落到下载目录
    Q_INVOKABLE QString share();
    // 给 QML 补记一条应用级事件（不是 qDebug 发出的那些）
    Q_INVOKABLE void note(const QString &message);

signals:
    void reportChanged();

private:
    QString deviceHeader() const;

    QString m_last;
};

} // namespace Furui
