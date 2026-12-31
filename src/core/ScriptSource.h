#pragma once
// 福瑞音乐 - 在线 JS 音源管理（导入 / 更新 / 删除 / 启用禁用 / 状态 / 聚合）
//
// 只做三件事：管理脚本生命周期、持久化其能力声明、把脚本提供的
// search / musicUrl / lyric 接到聚合搜索与播放；不随安装包内置任何脚本，
// 首次启动仅从公开仓库页面按需发现并导入。
#include <QHash>
#include <QJsonArray>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>
#include <functional>

#include "ScriptEngine.h"
#include "Types.h"

namespace Furui {

class ScriptSourceManager : public QObject {
    Q_OBJECT
public:
    using DoneCallback = std::function<void(bool ok, const QString &message)>;
    using SongsCallback = std::function<void(const QVector<Song> &)>;
    using PlayableCallback = std::function<void(const Playable &)>;
    using StringCallback = std::function<void(const QString &)>;
    using LyricCallback = Furui::LyricCallback;   // (lrc, 翻译轨)

    static ScriptSourceManager *instance();

    QVariantList items() const;          // 供 QML 直接展示（含状态/能力/版本）
    bool hasEnabled() const;
    bool hasSearch() const;
    bool hasMusicUrl() const;

    // url 导入：下载 → 解析元信息 → 落库 → 立即初始化并记录真实状态。
    // silent = 内置音源自动预置用：不弹任何提示，失败也不打扰（用户可在设置页手动重试）
    void importUrl(const QString &url, DoneCallback cb = {}, bool silent = false);
    // 重新下载并初始化（脚本更新）
    void update(const QString &id, DoneCallback cb = {});
    // 用本地已存的脚本重新初始化（不改 URL）
    void check(const QString &id, DoneCallback cb = {});
    void checkAll();
    // 启动后空闲预热已启用音源的 JS 引擎，把首次 eval 的开销挪到非播放时段
    void warmUp();
    void remove(const QString &id);
    void setEnabled(const QString &id, bool enabled);
    // 手动重新解析仓库页面（忽略每日节流），用于发现仓库新增的音源
    void rescanRepository();
    // 动态权重：成功取链的源置顶，失败的源后移一位（顺序持久化到 scriptSourceOrder）。
    void promoteSource(const QString &id);
    void demoteSource(const QString &id);
    // 每个「脚本 × 平台」的取链成绩。全局顺序只能回答「哪个脚本整体更好」，
    // 而实际失效往往是「某脚本的 wy 接口挂了、kg 还正常」——所以候选排序先看
    // 该平台上的历史成功率，全局顺序只当同分时的次序。跨重启持久化（scriptSourceScore）。
    int scoreOf(const QString &id, const QString &lxKey) const;
    void reportResult(const QString &id, const QString &lxKey, bool ok, int weight = 0);
    // 播放器判定「这个候选给的直链播不出来」（不是取链失败，是取到了却打不开）。
    // 同一首歌下次取链时直接跳过它：否则每轮都从成绩最高的那个重来，用户点一首
    // VIP 歌要等它把同一个坏源撞三遍才开始试第二个。
    void notePlaybackFailure(const QString &id, const QString &lxKey, const QString &songKey);

    // 聚合入口
    void search(const QString &keyword, int limit, SongsCallback cb);
    void resolve(const Song &song, const QString &quality, PlayableCallback cb);
    void lyric(const Song &song, LyricCallback cb);
    // 脚本评论：调用声明了 comment 能力的脚本（info = {musicInfo, page}），
    // 约定返回 {comments:[{text,userName,avatar,likedCount,replyCount,replyText,time|timeText,...}], total}
    void comments(const Song &song, int page, CommentCallback cb);

    static QString platformToLx(const QString &platform);
    static QString qualityToLx(const QString &quality);

signals:
    void changed();
    void message(const QString &id, bool ok, const QString &text);

private:
    explicit ScriptSourceManager(QObject *parent = nullptr);

    struct Item {
        QString id;
        QString name;
        QString url;
        QString version;
        QString script;
        QString hash;
        bool enabled = true;
        QString status = QStringLiteral("pending");  // ok / error / pending / disabled
        QString errorType;
        QString errorMsg;
        QStringList actions;
        QStringList qualities;
        QJsonArray sources;   // [{key,name,actions,qualities}]
        qint64 updated = 0;
        qint64 checked = 0;
        bool ready = false;
    };

    void load();
    void seedBuiltinSources();           // 首次启动预置内置在线音源（用户删除过的不再补回）
    void importWithFallback(const QStringList &mirrorUrls, int index,
                            std::function<void()> done = {});
    struct DiscoveredSource {
        QString key;     // 仓库目录名，健康状态用它标记
        QString name;    // README 小节名
        QString url;     // raw 脚本地址
        QStringList mirrors;  // 小节里给出的全部地址（原始 + 加速，按页面顺序）
    };
    // 解析仓库页面（README 原文）：按「### 名称」小节收集该节的全部 latest.js 地址
    static QVector<DiscoveredSource> parseRepoPage(const QString &text);
    // 原始 raw 地址 -> 多条加速镜像（含原始地址本身）
    static QStringList mirrorUrlsFor(const QString &rawUrl);
    void seedDiscovered(const QVector<DiscoveredSource> &list, std::function<void()> done = {});
    bool m_seeding = false;
    static QString scriptIdForUrl(const QString &url);
    static bool isBuiltinUrl(const QString &url);
    static bool isBlockedScriptUrl(const QString &url);
    int rankOf(const QString &id) const;
    QStringList orderedIds() const;      // 按权重排好序的音源 id
    void saveOrder();
    // 「脚本 × 平台」成绩表：key = "<scriptId>|<lxKey>"，值域 -6..+12
    void loadScores();
    void saveScores();
    // 持久化的失败学习：候选失败计数与「某首歌某候选播不出来」记录
    void loadFeedback();
    void saveCandidateFails();
    void saveBadPlayback();
    int candidateFailCount(const QString &key) const;
    void persist(const Item &item);
    Item *find(const QString &id);
    void ensureEngine(const QString &id, std::function<void(bool)> cb);
    void startEngine(Item &item, DoneCallback cb, bool persistResult, bool silent = false);
    void updateFromInit(Item &item, const ScriptInitResult &r);
    void fillMeta(Item &item, const QString &script);
    QVariantMap itemToVariant(const Item &item) const;
    QVector<ScriptEngine *> enginesFor(const QString &lxKey, const QString &action);
    QVariantMap musicInfoFor(const Song &song, const QString &lxKey) const;
    static QString classifyNetworkError(const QString &error, int status);
    static QString metaLine(const QString &script, const QString &key);

    QHash<QString, Item> m_items;
    // 音源使用顺序（权重从高到低）：取链成功置顶、失败后移一位
    QStringList m_order;
    // 成绩表：key "<scriptId>|<lxKey>"（脚本级汇总用 "<scriptId>|*"）
    QHash<QString, int> m_score;
    // 播放器已经证明「给的直链打不开/是试听或提示片段」的候选：
    // key "<songKey>|<scriptId>|<lxKey>"，value = 最近失败时间戳（ms）。
    // 持久化保存并带 TTL，下次再听同一首歌直接跳过坏候选，过期后重新给机会。
    QHash<QString, qint64> m_badPlayback;
    QHash<QString, QPointer<ScriptEngine>> m_engines;
    QHash<QString, QVector<std::function<void(bool)>>> m_waiters;
    QSet<QString> m_starting;
    // ensureEngine 失败冷却：启动 warmUp/首次取链检查过一次后，运行期失败
    // 不再反复拉起引擎（每次初始化都要跑脚本自检，失败源反复重试只会刷错误提示）。
    // value = 上次失败的 epoch ms；成功即移除。用户手动「检查」走 check()，不受冷却限制。
    QHash<QString, qint64> m_engineFailAt;
    // 「脚本×平台」累计取链/播放失败次数（key 同 m_score，持久化保存）。
    // ≥2 的候选在换源时跳过；成功一次即清零，失败记录超过 TTL 自动失效，
    // 避免一次网络抖动让后面的音源永久没机会。
    QHash<QString, int> m_candidateFails;
    QHash<QString, qint64> m_candidateFailAt;
};

} // namespace Furui
