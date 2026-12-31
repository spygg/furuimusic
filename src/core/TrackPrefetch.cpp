#include "TrackPrefetch.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QVector>
#include <algorithm>

#include "HttpClient.h"
#include "Logger.h"

namespace Furui {

namespace {
// 只留很少几首：预缓存的意义是「下一首开箱即用」，不是长期曲库。
// 8 首 × 10MB 量级足够覆盖来回切歌，超出的按时间清掉。
constexpr int kMaxTracks = 8;
constexpr qint64 kMaxBytes = 300LL * 1024 * 1024;
// 整首下载比接口请求慢得多（无损一首几十 MB），给足 10 分钟；
// 超时就当这次预缓存失败，绝不影响正在播的歌。
constexpr int kTimeoutMs = 10 * 60 * 1000;
} // namespace

TrackPrefetch *TrackPrefetch::instance()
{
    static TrackPrefetch *p = new TrackPrefetch();
    return p;
}

TrackPrefetch::TrackPrefetch(QObject *parent) : QObject(parent) {}

QString TrackPrefetch::rootDir()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                        + QStringLiteral("/prefetch");
    QDir().mkpath(dir);
    return dir;
}

// 键必须带音质：同一首的高品/无损是两份不同内容，缓存串用会播错文件
QString TrackPrefetch::keyOf(const Song &song, const QString &quality)
{
    const QString id = song.uid.isEmpty()
            ? song.source + QLatin1Char('|') + song.sourceId + QLatin1Char('|') + song.title
            : song.uid;
    return id + QLatin1Char('|') + quality;
}

QString TrackPrefetch::dirFor(const QString &key)
{
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex().left(24));
    return rootDir() + QLatin1Char('/') + hash;
}

QString TrackPrefetch::audioFileIn(const QString &dir)
{
    static const QRegularExpression nameRe(
        QStringLiteral("^audio\\.(mp3|flac|m4a|aac|ogg|opus|wav|wma)$"),
        QRegularExpression::CaseInsensitiveOption);
    const QFileInfoList files = QDir(dir).entryInfoList(
        QStringList() << QStringLiteral("audio.*"), QDir::Files);
    for (const QFileInfo &fi : files) {
        // 只认成品名。QSaveFile 下载中的临时文件是 audio.mp3.XXXXXX 这种多段名，
        // 大小 >0 也可能有内容，不能当完整文件用。
        if (!nameRe.match(fi.fileName()).hasMatch())
            continue;
        if (fi.size() > 0)
            return fi.absoluteFilePath();
    }
    return QString();
}

QString TrackPrefetch::pathFor(const Song &song, const QString &quality) const
{
    if (song.title.isEmpty())
        return QString();
    return audioFileIn(dirFor(keyOf(song, quality)));
}

void TrackPrefetch::prefetch(const Song &song, const Playable &p, const QString &quality)
{
    if (!p.ok || !p.url.isValid() || song.title.isEmpty())
        return;
    // 已经是本地文件（离线缓存命中）就不用再下一份
    if (p.url.isLocalFile())
        return;
    const QString key = keyOf(song, quality);
    if (!audioFileIn(dirFor(key)).isEmpty())
        return;            // 已经有完整文件
    if (m_activeKey == key && m_reply)
        return;            // 同一首正在下

    // 队列变了（下一首换人）：旧的在途下载已经没有意义，直接放弃
    ++m_gen;
    if (m_reply) {
        QNetworkReply *old = m_reply;
        m_reply = nullptr;
        old->abort();      // abort 会同步触发 finished，代次已变，回调直接丢弃
    }
    m_activeKey = key;

    const QString dir = dirFor(key);
    if (!QDir().mkpath(dir))
        return;
    const QString ext = audioSuffixFor(p.url);
    const QString dest = dir + QStringLiteral("/audio.") + ext;
    const quint64 gen = m_gen;
    Logger::write(QStringLiteral("I"),
                  QStringLiteral("[预缓存] 开始落盘下一首：%1 - %2")
                      .arg(song.title, song.artist));

    // HttpClient::download 内部用 QSaveFile：成功才原子替换出 dest，
    // 失败/中断不会留下半截文件，所以这里不需要 .part 管理。
    m_reply = HttpClient::instance()->download(p.url, p.headers, dest,
        [gen, dest, song](bool ok, const QString &error) {
            TrackPrefetch *self = TrackPrefetch::instance();
            if (gen != self->m_gen)
                return;    // 已被新的预缓存取代或已 clear()
            self->m_reply = nullptr;
            self->m_activeKey.clear();
            if (!ok) {
                Logger::write(QStringLiteral("W"),
                              QStringLiteral("[预缓存] 下一首落盘失败：%1 - %2（%3）")
                                  .arg(song.title, song.artist, error));
                return;
            }
            // 防盗链过期时 CDN 常回 200 + HTML 错误页，落到本地就是「一播就结束」
            if (!looksLikeAudioFile(dest)) {
                QFile::remove(dest);
                Logger::write(QStringLiteral("W"),
                              QStringLiteral("[预缓存] 下一首内容不是音频，丢弃：%1 - %2")
                                  .arg(song.title, song.artist));
                return;
            }
            // 试听片段防护：QQ 等平台对部分曲目只回 60s 试听（实测 0.9MB），
            // 落盘后切歌就会「只播一分钟」。用「时长 × 80kbps 等效体积」当下限，
            // 完整文件（含无损）都远高于它，只有试听/截断才会低于。
            const qint64 size = QFileInfo(dest).size();
            const qint64 expectMin = song.duration > 0 ? song.duration * 10 : 0;
            if (expectMin > 0 && size < expectMin) {
                QFile::remove(dest);
                Logger::write(QStringLiteral("W"),
                              QStringLiteral("[预缓存] 下一首疑似试听片段，丢弃：%1 - %2（%3KB / 应为 ≥%4KB）")
                                  .arg(song.title, song.artist)
                                  .arg(size / 1024)
                                  .arg(expectMin / 1024));
                return;
            }
            Logger::write(QStringLiteral("I"),
                          QStringLiteral("[预缓存] 下一首已落盘：%1 - %2（%3MB）")
                              .arg(song.title, song.artist)
                              .arg(size / (1024.0 * 1024.0), 0, 'f', 1));
            prune(QFileInfo(dest).absolutePath());
        }, kTimeoutMs);
}

void TrackPrefetch::prune(const QString &keepDir)
{
    QDir root(rootDir());
    struct Item {
        QString dir;
        QString file;
        qint64 size = 0;
        qint64 mtime = 0;
    };
    QVector<Item> items;
    const QFileInfoList dirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &di : dirs) {
        Item it;
        it.dir = di.absoluteFilePath();
        it.file = audioFileIn(it.dir);
        if (it.file.isEmpty()) {
            // 空目录/只剩临时文件的目录：不占空间但会积累，顺手删掉
            if (di.lastModified().toMSecsSinceEpoch()
                < QDateTime::currentMSecsSinceEpoch() - 10 * 60 * 1000)
                QDir(it.dir).removeRecursively();
            continue;
        }
        it.size = QFileInfo(it.file).size();
        it.mtime = QFileInfo(it.file).lastModified().toMSecsSinceEpoch();
        items.append(it);
    }
    std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) {
        return a.mtime > b.mtime;
    });
    qint64 total = 0;
    int kept = 0;
    const QString keepPath = QFileInfo(keepDir).absoluteFilePath();
    for (const Item &it : items) {
        const bool isKeep = QFileInfo(it.dir).absoluteFilePath() == keepPath;
        // 刚下好的这首一定要留；其余的按「最近使用」保留到上限，多出来的整目录删掉
        if (!isKeep && (kept >= kMaxTracks || total + it.size > kMaxBytes)) {
            QDir(it.dir).removeRecursively();
            continue;
        }
        ++kept;
        total += it.size;
    }
}

void TrackPrefetch::discard(const Song &song, const QString &quality)
{
    const QString key = keyOf(song, quality);
    if (m_activeKey == key && m_reply) {
        QNetworkReply *old = m_reply;
        m_reply = nullptr;
        m_activeKey.clear();
        ++m_gen;          // 作废在途回调，避免它继续校验/保留已丢弃的文件
        old->abort();
    }
    QDir(dirFor(key)).removeRecursively();
}

void TrackPrefetch::clear()
{
    ++m_gen;
    if (m_reply) {
        QNetworkReply *old = m_reply;
        m_reply = nullptr;
        old->abort();
    }
    m_activeKey.clear();
    QDir(rootDir()).removeRecursively();
}

} // namespace Furui
