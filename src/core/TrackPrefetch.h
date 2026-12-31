#pragma once
// 福瑞音乐 - 下一首整曲预落盘
//
// 队列里的「下一首」在上一首播稳之后，用已经取到的直链把整首音频下到本地；
// 真正切到这首时直接本地起播，既不等待网络，也不会碰上直链过期/跨平台搜索失败
// 这类最常见的切歌故障。
//
// 与 OfflineCache 的分工：
//   OfflineCache —— 用户收藏/点名缓存的歌，长期保留，设置页可见
//   TrackPrefetch —— 只服务「即将播的下一首」，最多保留几首、自动 LRU，
//                     不计入设置页的缓存统计
//
// 目录：CacheLocation/prefetch/<sha1(uid|quality)>/audio.<ext>
// 键里带音质：同一首歌不同音质的文件内容不同，混用会播到错误码率。
// 下载走 HttpClient::download（QSaveFile 原子落盘），失败不会留下半截文件。
#include <QObject>
#include <QString>

#include "Types.h"

class QNetworkReply;

namespace Furui {

class TrackPrefetch : public QObject {
    Q_OBJECT
public:
    static TrackPrefetch *instance();
    static QString rootDir();

    // 命中完整文件返回本地绝对路径，否则空串（纯查文件，不发网络请求）
    QString pathFor(const Song &song, const QString &quality) const;
    // 用已取到的直链把这首整首下到本地；已有完整文件、正在下同一首时直接跳过
    void prefetch(const Song &song, const Playable &p, const QString &quality);
    // 丢弃某一首的预缓存（落盘后发现是试听/无授权提示片段，或换源拿到好直链后）
    void discard(const Song &song, const QString &quality);
    // 停止在途下载并删除全部预缓存文件
    void clear();

private:
    explicit TrackPrefetch(QObject *parent = nullptr);

    static QString keyOf(const Song &song, const QString &quality);
    static QString dirFor(const QString &key);
    // 目录里的成品文件：只认 audio.<已知扩展名>，下载中的 QSaveFile 临时文件不算
    static QString audioFileIn(const QString &dir);
    // 按最近写入时间清理，只保留最近 kMaxTracks 首 / kMaxBytes 字节
    static void prune(const QString &keepDir);

    QNetworkReply *m_reply = nullptr;
    quint64 m_gen = 0;
    QString m_activeKey;
};

} // namespace Furui
