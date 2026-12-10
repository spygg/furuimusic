#include "Logger.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>
#include <QtGlobal>
#include <cstdio>

#ifdef Q_OS_ANDROID
#include <android/log.h>
#endif

#include "Settings.h"

namespace Furui {

namespace {
// 环形缓冲容量。界面切换排查是「事后看时间轴」，400 行在布局日志 + 播放日志混排
// 下往往只够一两分钟：车机上复现一次分屏 → 切横屏 → 再进设置页翻诊断，早就冲掉了。
// 1500 行（约 300 KB 内存）够覆盖一次完整复现，且不落盘也能取到。
constexpr int kMaxRingLines = 1500;
// 只有一个日志文件 furui.log，上限 80 MB：超过就只保留最近的一段，
// 不做 .1 / .2 多代滚存（用户要的是「最多占 80M」，不是「每代 80M」）
constexpr qint64 kMaxFileBytes = 80LL * 1024 * 1024;
// 超限后保留的尾部长度：够覆盖一次复现即可，重写代价也小
constexpr qint64 kKeepFileBytes = 16LL * 1024 * 1024;

const char *levelOf(QtMsgType type)
{
    switch (type) {
    case QtDebugMsg:    return "D";
    case QtInfoMsg:     return "I";
    case QtWarningMsg:  return "W";
    case QtCriticalMsg: return "E";
    case QtFatalMsg:    return "F";
    }
    return "I";
}

QString logPath()
{
    return Settings::dataDir() + QStringLiteral("/logs/furui.log");
}
} // namespace

Logger *Logger::instance()
{
    static Logger *s = new Logger();
    return s;
}

Logger::Logger(QObject *parent)
    : QObject(parent)
{
}

Logger::~Logger()
{
    QMutexLocker lock(&m_mutex);
    closeFile();
}

void Logger::closeFile()
{
    if (!m_file) return;
    m_file->flush();
    m_file->close();
    delete m_file;
    m_file = nullptr;
}

void Logger::install()
{
    // 无捕获 lambda 可以隐式转成函数指针，避免为处理器再单独定义一个静态函数
    qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &, const QString &msg) {
        Logger::instance()->append(QString::fromLatin1(levelOf(type)), msg);
        // 装了自己的处理器就顶掉了 Qt 默认的：Windows 的 GUI 子系统没有控制台，
        // 写 stderr 只是给开发者留个口子；Android 上默认处理器是转 logcat 的，
        // 这里必须显式补一条，否则 adb logcat 里再也看不到应用日志。
#ifdef Q_OS_ANDROID
        int prio = ANDROID_LOG_INFO;
        if (type == QtDebugMsg) prio = ANDROID_LOG_DEBUG;
        else if (type == QtWarningMsg) prio = ANDROID_LOG_WARN;
        else if (type == QtCriticalMsg) prio = ANDROID_LOG_ERROR;
        else if (type == QtFatalMsg) prio = ANDROID_LOG_FATAL;
        __android_log_write(prio, "FuruiMusic", msg.toUtf8().constData());
#else
        fprintf(stderr, "%s\n", msg.toUtf8().constData());
#endif
    });
}

void Logger::write(const QString &level, const QString &message)
{
    instance()->append(level, message);
}

void Logger::setFileEnabled(bool on)
{
    bool changed = false;
    {
        QMutexLocker lock(&m_mutex);
        changed = (on != m_fileEnabled);
        m_fileEnabled = on;
        m_path = logPath();
        if (!on) closeFile();   // 关闭开关时立刻释放句柄，之后不再占用文件
    }
    // append() 也要拿同一把锁，这里必须先放开再补记开日志这条记录
    if (!on) return;
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    if (changed) {
        append(QStringLiteral("I"),
               QStringLiteral("日志写入已开启：%1").arg(QDir::toNativeSeparators(m_path)));
    }
}

bool Logger::fileEnabled() const
{
    QMutexLocker lock(&m_mutex);
    return m_fileEnabled;
}

QString Logger::filePath() const
{
    QMutexLocker lock(&m_mutex);
    return m_path.isEmpty() ? logPath() : m_path;
}

QString Logger::recentText(int maxLines, const QString &filter)
{
    QMutexLocker lock(&m_mutex);
    if (m_ring.isEmpty()) return QString();
    if (maxLines <= 0) maxLines = 400;
    if (filter.isEmpty()) {
        const int n = qBound(1, maxLines, int(m_ring.size()));
        return m_ring.mid(m_ring.size() - n).join(QLatin1Char('\n'));
    }
    // 过滤时倒着扫、正向拼：得到的是「最近 maxLines 行匹配」，顺序仍是从旧到新。
    // 「UI」这种两字母短词不能走子串匹配：诊断快照块里就有 ui.compact / ui.forceMobileShell
    // 这一类键名，会把整块十几行一起带进来。所以 UI 只认精确标记 [UI]，其余按子串。
    const bool uiMarker = filter.compare(QLatin1String("ui"), Qt::CaseInsensitive) == 0;
    const QString needle = uiMarker ? QStringLiteral("[UI]") : filter;
    const Qt::CaseSensitivity cs = uiMarker ? Qt::CaseSensitive : Qt::CaseInsensitive;
    QStringList picked;
    for (int i = m_ring.size() - 1; i >= 0 && picked.size() < maxLines; --i) {
        if (m_ring.at(i).contains(needle, cs))
            picked.prepend(m_ring.at(i));
    }
    return picked.join(QLatin1Char('\n'));
}

void Logger::rollOver()
{
    closeFile();
    QFile in(m_path);
    if (!in.open(QIODevice::ReadOnly))
        return;
    if (in.size() > kKeepFileBytes) {
        // 只留尾部：从下一行的换行符开始，避免留下半条记录
        in.seek(in.size() - kKeepFileBytes);
        QByteArray tail = in.readAll();
        const int nl = tail.indexOf('\n');
        if (nl >= 0 && nl + 1 < tail.size())
            tail = tail.mid(nl + 1);
        in.close();
        QFile out(m_path);
        if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            out.write(tail);
            out.flush();
            out.close();
        }
    } else {
        in.close();
    }
    m_file = new QFile(m_path);
    if (!m_file->open(QIODevice::WriteOnly | QIODevice::Append)) {
        delete m_file;
        m_file = nullptr;
    }
}

void Logger::append(const QString &level, const QString &message)
{
    QString body = message;
    if (body.size() > 6000) body = body.left(6000) + QStringLiteral("…");
    const QString stamp = QDateTime::currentDateTime()
                              .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    const QString line = QStringLiteral("%1 [%2] %3").arg(stamp, level, body);

    QMutexLocker lock(&m_mutex);
    m_ring.append(line);
    while (m_ring.size() > kMaxRingLines) m_ring.removeFirst();
    if (!m_fileEnabled) return;

    // 只有一个 furui.log，不再按天分文件：跨天无需换名，长跑也不会攒出一堆日志
    if (m_path.isEmpty())
        m_path = logPath();
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    // 句柄常驻：只有首次写入、超限重写后才重新打开
    if (!m_file || !m_file->isOpen()) {
        closeFile();
        m_file = new QFile(m_path);
        if (!m_file->open(QIODevice::WriteOnly | QIODevice::Append)) {
            delete m_file;
            m_file = nullptr;
            return;
        }
    }
    // 超过 80 MB 就只保留尾部一段，先保住上限再写新行
    if (m_file->size() > kMaxFileBytes) {
        rollOver();
        if (!m_file) return;
    }
    m_file->write(line.toUtf8());
    m_file->write("\n");
    // 每条立即 flush：崩溃时最后几行不能丢（与之前 open/close 的落盘时机一致）
    m_file->flush();
}

} // namespace Furui
