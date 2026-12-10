#pragma once
// 福瑞音乐 - 轻量运行日志
//
// 默认只进内存环形缓冲（设置页 / 开放 API 网页可查看、拷贝）；
// 只有设置里打开「写入日志文件」后才落盘到 <数据目录>/logs/furui.log，
// 单文件上限 80 MB，超限只保留最近的一段（不按天分文件、不生成 .1 副本）。
// 之所以默认不写文件：手机 / 车机的存储写入代价高，绝大多数用户不需要。
#include <QMutex>
#include <QObject>
#include <QString>
#include <QStringList>

class QFile;

namespace Furui {

class Logger : public QObject {
public:
    static Logger *instance();

    // 安装 Qt 消息处理器：qDebug/qInfo/qWarning/qCritical 统一收进日志。
    // 启动时调用一次即可；重复调用无害（Qt 只保留最后一个处理器）。
    static void install();

    // 应用级事件（不是 qDebug 发出的）用这个补记
    static void write(const QString &level, const QString &message);

    void setFileEnabled(bool on);
    bool fileEnabled() const;
    // 当天日志文件的完整路径（未开启文件日志时仅用于展示）
    QString filePath() const;

    // 最近 maxLines 行，给开放 API / 设置页「复制日志」用。
    // filter 非空时只返回匹配的行：filter=UI 精确取带 "[UI]" 标记的行（窗口几何、
    // 安全区、分屏迁移、切页、播放页版式），其余关键字按不区分大小写的子串匹配。
    // 这样车机上复现完 http://<车机IP>:23330/logs?filter=UI 就能一次拿走时间轴，
    // 不必在几千行里翻。
    QString recentText(int maxLines = 400, const QString &filter = QString());

private:
    explicit Logger(QObject *parent = nullptr);
    ~Logger() override;
    void append(const QString &level, const QString &message);
    // 超过上限时把 furui.log 重写成「最近 kKeepFileBytes」并重新打开句柄；
    // 调用者必须已持有 m_mutex
    void rollOver();
    // 关闭并释放写入句柄；调用者必须已持有 m_mutex
    void closeFile();

    mutable QMutex m_mutex;
    QStringList m_ring;
    bool m_fileEnabled = false;
    QString m_path;
    // 常驻打开的文件句柄：日志量大的会话里逐条 open/close 是纯 IO 浪费
    QFile *m_file = nullptr;
};

} // namespace Furui
