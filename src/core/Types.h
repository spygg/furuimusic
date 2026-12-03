#pragma once
// 福瑞音乐 - 公共数据类型
// 纯数据层，不依赖任何 UI 框架（Widgets / Qt Quick 共用）
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>
#include <QVector>
#include <QMetaType>
#include <functional>

namespace Furui {

enum class Quality { Standard = 0, High = 1, Lossless = 2, HiRes = 3 };

QString qualityKey(Quality q);
QString qualityName(Quality q);
Quality qualityFromKey(const QString &key);

// 一首歌在所有来源间的统一表示
struct Song {
    QString uid;        // "source:sourceId"，全局唯一
    QString source;     // 平台 id，如 netease / qq / kugou / kuwo / migu / custom
    QString sourceId;   // 平台内部歌曲 id
    QString title;
    QString artist;
    QString album;
    QString cover;      // 封面 URL 或本地路径
    QString albumId;
    qint64 duration = 0;   // 毫秒
    bool vip = false;      // 是否需要会员/付费
    bool playable = true;
    QString quality;       // 可播放音质标记
    QVariantMap extra;     // 平台原始字段，供自定义音源透传

    QString normalizedKey() const;  // 歌名+歌手归一化，用于跨源去重/替代音源匹配
};

// 歌单 / 榜单 / 我的收藏
struct Playlist {
    QString uid;
    QString source;
    QString sourceId;
    QString title;
    QString cover;
    QString owner;
    int count = 0;
    QString type;       // rank / user / favorite / local / custom
    QVariantMap extra;
};

// 某平台的一个登录会话
struct Account {
    QString source;
    QString uid;
    QString nickname;
    QString avatar;
    QString cookie;     // 本地持久化（混淆存储）
    QString token;
    bool logged = false;
    qint64 updated = 0;
    QString status;     // 状态描述，给 UI 直接显示
};

// 音源解析结果（原平台或替代音源）
struct Playable {
    QUrl url;
    bool ok = false;
    QString source;             // 实际提供该直链的音源 id（原平台或替代音源），用于"成功源置顶"
    bool substituted = false;   // 是否使用了替代音源
    bool needSubstitute = false; // 原平台判定为 VIP / 不可播放，需要替代音源
    QString substituteSource;   // 替代音源名称
    QString message;            // 给 UI 的提示（如"VIP 歌曲，已由本地音源替代"）
    QString reason;             // 内部原因标记：vip / unavailable / empty
    QVariantMap headers;        // 播放时附带的请求头
    // 该直链由哪个「脚本音源 + 平台」提供（内置平台的为空）。AppController 用它把
    // 「真的播出来了」回写到成绩表 —— 只靠「取到地址」记分会让坏源长期霸榜。
    QString engineId;
    QString platformKey;
};

struct LyricLine {
    qint64 time = 0;    // 毫秒
    QString text;
    QString trans;      // 该行的翻译（平台歌词接口的翻译轨；空 = 无翻译）
};

// 歌词回调：lrc = 原文 LRC（可含时间轴），trans = 平台翻译轨 LRC（无翻译为空串）
using LyricCallback = std::function<void(const QString &lrc, const QString &trans)>;

// 歌曲评论（洛雪式多平台评论）
struct Comment {
    QString id;
    QString text;         // 评论正文
    QString userName;
    QString avatar;
    QString timeText;     // 展示用时间字符串（已格式化）
    qint64 time = 0;      // 毫秒时间戳（排序用）
    int likedCount = 0;   // 点赞数
    int replyCount = 0;   // 回复数
    QString replyText;    // 被回复内容（若有）
    QString source;       // 来源平台
    QVariantMap toVariant() const;
};

// 评论回调：comments = 本页评论列表；total = 总数（-1 未知）；hot = 是否热门评论
using CommentCallback = std::function<void(const QVector<Comment> &comments, int total)>;

// 归一化字符串：去空白/标点/大小写/常见括号后缀
QString normalize(const QString &s);
// 编辑距离相似度 0..1
qreal similarity(const QString &a, const QString &b);
// 同上，但参数必须已经 normalize（批量匹配时预计算归一化结果，避免重复归一化）
qreal similarityNormalized(const QString &normalizedA, const QString &normalizedB);
// 解析 LRC
QVector<LyricLine> parseLrc(const QString &lrc);
// 歌词有效性校验（洛雪 existTimeExp 思路）：
// hasLrcTimeTag —— 文本里是否出现 [mm:ss.xx] 时间轴标签，有才是「可滚动的高质量歌词」。
// isLyricsUsable —— 文本是否可当歌词展示：排除 HTML 反爬/错误页、JSON 错误体、
//   「暂无歌词」占位等脏数据；无时间轴的纯文本歌词允许通过（由 UI 逐行兜底展示）。
bool hasLrcTimeTag(const QString &text);
bool isLyricsUsable(const QString &text);
// 从 "a=1; b=2" 形式的 Cookie 串里按候选名（忽略大小写）取第一个非空值
QString cookieValue(const QString &cookie, const QStringList &names);

// 音频缓存的两件共用小事（播放兜底下载与收藏歌单离线缓存都要用同一套判断，
// 分开实现过一次就会出现「缓存文件能被这条路径认、不能被那条认」）：
// audioSuffixFor —— 从直链路径推断音频扩展名，未知一律按 mp3（FFmpeg 靠嗅探，
//   后缀只是给本地播放器和文件管理器看的）。
// looksLikeAudioFile —— 防盗链过期时 CDN 常回 200 + HTML/JSON 错误页，size>0
//   不代表是音频；读文件头识别常见音频魔数，命中已知坏内容直接拒绝，其余
//   exotic 格式按疑似音频放行，避免误杀。
QString audioSuffixFor(const QUrl &url);
bool looksLikeAudioFile(const QString &path);

} // namespace Furui

Q_DECLARE_METATYPE(Furui::Song)
Q_DECLARE_METATYPE(Furui::Playlist)
Q_DECLARE_METATYPE(Furui::Account)
Q_DECLARE_METATYPE(QVector<Furui::Song>)
