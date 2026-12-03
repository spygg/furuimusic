#pragma once
// 福瑞音乐 - 收藏歌单离线缓存（整首音频 + 歌词）
//
// 只服务「各平台收藏歌单」（Playlist::type == favorite）：
//   - 播放时命中缓存文件就直接本地起播，不再取链、不再等 CDN 首包
//   - 后台串行把收藏歌单里没缓存过的歌下到本机，同时缓存歌词
//
// 目录结构（CacheLocation/offline，跟着系统「清除缓存」一起回收，不进备份）：
//   index.json              索引：uid → 文件、大小、最近使用时间、歌词状态
//   audio/<key>.<ext>       整首音频
//   lyrics/<key>.lrc        原文歌词；<key>.t.lrc 译文歌词（该平台有翻译时）
//
// 为什么缓存键用 uid 而不是直链：平台直链是临时地址（vkey 几分钟就换），
// 用 URL 当键的话同一首歌每次都是新键，缓存永远命中不了。
#include <QHash>
#include <QObject>
#include <QQueue>
#include <QSet>
#include <QString>

#include "Types.h"

class QTimer;

namespace Furui {

class OfflineCache : public QObject {
    Q_OBJECT
public:
    static OfflineCache *instance();

    // 缓存根目录（不存在则创建）
    static QString rootDir();
    // 开关与容量上限（设置页可改；上限单位 MB，最小 128）
    static bool enabled();
    static qint64 limitBytes();

    // 播放路径：命中返回本地绝对路径；未命中返回空串。
    // 文件被外部删掉/写坏时顺手丢掉索引条目，避免一直命中坏文件。
    QString audioPath(const QString &uid);
    // 只查有没有（不刷新 LRU、不写日志）：预取判断用，避免把「预取查询」
    // 记成一次播放命中
    bool hasAudio(const QString &uid) const;
    // 歌词路径：命中返回 true 并带出原文与译文（译文可能为空）
    bool lyrics(const QString &uid, QString *lrc, QString *trans);
    // 播放时顺带存下的歌词（只对已经在缓存索引里的歌生效，避免把任意歌
    // 都写进收藏歌单的缓存目录）
    void putLyrics(const QString &uid, const QString &lrc, const QString &trans);

    // 播放时调用：这首歌在收藏里就排进队列（懒缓存——听过的才下）。
    // 第一遍仍然走在线播放，第二遍起命中本地文件直接起播。
    void queueSong(const Song &song);
    // 启动/同步后调用：只补「收藏 ∩ 播放历史」，不再一次性把整个收藏铺满。
    // 老版本升级上来的用户，之前听过的歌靠这一步补齐。
    void syncPlayedFavorites();
    // 手动全量：把指定歌单整张缓存（歌单长按菜单用）。
    // 忽略「容量淘汰名单」——用户点名要这个歌单，就允许重下一轮。
    void queuePlaylist(const QString &playlistUid);
    // 扫一遍收藏歌单，把缺失的排进后台队列。已在跑时忽略（下次同步再补）。
    // 超出容量被清掉的歌不会自动再排（见 m_evicted），否则大收藏量会无限循环下载。
    void syncFavorites();
    // 用户手动点「立即缓存」：清掉「已被容量淘汰」名单，允许重新尝试一轮
    void clearEvicted();
    // 清空全部缓存（索引 + 文件），并停掉当前队列
    void clearAll();

    int cachedCount() const;              // 已缓存音频的歌曲数
    qint64 cachedBytes() const { return m_bytes; }
    QString sizeText() const { return humanBytes(m_bytes); }
    bool busy() const { return m_running || !m_queue.isEmpty(); }
    QString statusText() const;

signals:
    void statsChanged();

private:
    struct Entry {
        QString file;        // 音频绝对路径（空 = 只有歌词，没下音频）
        QString ext;
        qint64 size = 0;
        qint64 at = 0;       // 最近使用时间（LRU 清理用）
        QString title;
        QString artist;
        QString source;
        bool lrc = false;        // 有原文歌词文件
        bool trans = false;      // 有译文歌词文件
        bool lrcMiss = false;    // 取过一次但平台没给有效歌词，别再反复打接口
    };
    struct Task {
        Song song;
    };

    explicit OfflineCache(QObject *parent = nullptr);

    static QString uidOf(const Song &song);
    static QString humanBytes(qint64 bytes);

    void loadIndex();
    void scheduleSave();
    void saveIndexNow();
    void setStatus(const QString &text);

    // 入队公共逻辑：已缓存完整（音频+歌词，或歌词确认拿不到）就跳过。
    // ignoreEvicted = true 用于手动全量缓存。
    bool enqueue(const Song &song, bool ignoreEvicted, bool front = false);
    // 队列有新任务时开一轮（已在跑就只加分母）
    void kickRound(int queued, const QString &what);

    void step();
    void startAudio(const Song &song);
    void fetchLyric(const Song &song);
    void finish();
    void failTask(const QString &reason);
    void pruneToLimit();

    QString keyOf(const QString &uid) const;
    QString audioFilePath(const QString &uid, const QString &ext) const;
    QString lyricFilePath(const QString &uid, bool translate) const;
    bool writeLyric(const QString &uid, const QString &lrc, const QString &trans);
    void dropEntry(const QString &uid, bool removeFiles);

    QHash<QString, Entry> m_entries;
    qint64 m_bytes = 0;
    // 因容量上限被 LRU 清掉的 uid：收藏歌单动辄几百首、远超默认上限，
    // 不记住这些就会「缓存→清掉→下次同步再下」无限循环，白烧流量。
    QSet<QString> m_evicted;

    QQueue<Task> m_queue;
    QSet<QString> m_queued;      // 队列里去重（同一首可能出现在多个平台收藏里）
    bool m_running = false;
    quint64 m_gen = 0;           // clearAll/cancel 递增，作废在途回调
    quint64 m_stepToken = 0;     // 单步超时守卫：迟到的超时不能打断下一首
    QString m_currentUid;        // 正在处理的这首：播放时重复入队要去掉
    int m_done = 0;
    int m_total = 0;
    int m_consecutiveFailures = 0;
    QString m_status;
    QString m_lastError;
    QTimer *m_saveTimer = nullptr;
};

} // namespace Furui
