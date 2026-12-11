#pragma once
// 福瑞音乐 - UI 门面（单例）
// Widgets 前端与 Qt Quick 前端都只依赖本文件定义的 API。
// 所有方法都是同步返回 / 异步发信号，内部网络请求不阻塞 UI 线程。
#include <QAbstractListModel>
#include <QObject>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QVariant>
#include <QVariantList>
#include <QVector>

#include "Types.h"
#include "Version.h"

namespace Furui {

class SongListModel : public QAbstractListModel {
    Q_OBJECT
public:
    enum Roles {
        UidRole = Qt::UserRole + 1, TitleRole, ArtistRole, AlbumRole, DurationRole,
        CoverRole, SourceRole, SourceNameRole, VipRole, BadgeRole, SourceIdRole,
        FavoriteRole, InQueueRole,
        // 源模型行号：歌单详情视图挂在过滤代理上，QML 拿到的 index 是代理行；
        // playResult/toggleFavoriteResult 这些按源模型下标取歌的调用都用本角色对齐
        RowRole,
        // 预生成的检索键（原文 + 全拼 + 首字母），供歌单内拼音搜索用
        SearchKeyRole
    };
    Q_ENUM(Roles)
    explicit SongListModel(QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void setSongs(const QVector<Song> &songs);
    void appendSongs(const QVector<Song> &songs);
    // 播放队列专用增量同步：队列变化常只是尾部追加一首，避免整表 beginResetModel
    // 让 QML 列表丢滚动位置、重放入场动画；结构与旧数据无法复用时才退化为 setSongs。
    void syncSongs(const QVector<Song> &songs);
    void refreshRow(int row);
    // 播放时异步补到封面后，把同一首歌在结果/队列模型里的行一起刷新
    void setCover(const QString &uid, const QString &cover);
    const QVector<Song> &songs() const { return m_songs; }
    void clear();
    // 「已在播放队列」状态：uid 集合由门面在队列变化时统一灌入；
    // 搜索结果行据此把「＋」切成「✓」，让用户看得出哪些已加入过。
    void setQueueUids(const QSet<QString> &uids);
private:
    QVector<Song> m_songs;
    QVector<QString> m_searchKeys;   // 与 m_songs 同序，setSongs 时一次生成
    QSet<QString> m_queueUids;
};

// 歌单内搜索的过滤代理：包住 m_results，只按歌名/歌手「包含」过滤（大小写无关）。
// QML 里 detailList 挂本模型；delegate 的 index 是过滤后的行，取歌请用 row 角色。
class SongFilterModel : public QSortFilterProxyModel {
    Q_OBJECT
    // 空串 = 不过滤（原样透出全部行）
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
public:
    explicit SongFilterModel(QObject *parent = nullptr);
    QString filter() const { return m_filter; }
    void setFilter(const QString &f);
signals:
    void filterChanged();
protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;
private:
    QString m_filter;
};

class PlaylistListModel : public QAbstractListModel {
    Q_OBJECT
public:
    enum Roles { UidRole = Qt::UserRole + 1, TitleRole, CoverRole, CountRole,
                 SourceRole, SourceNameRole, TypeRole, OwnerRole };
    Q_ENUM(Roles)
    explicit PlaylistListModel(QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    // 按行取一条歌单为 QVariantMap（title/uid/cover/count/source/sourceName/type/owner）。
    // QML 对 QAbstractListModel 不能下标取值（`model[0]` 是 undefined），自检探针
    // 需要「拿第一行直接打开」时走这个接口。
    Q_INVOKABLE QVariantMap get(int row) const;
    void setPlaylists(const QVector<Playlist> &list);
    const QVector<Playlist> &playlists() const { return m_list; }
    void clear();
private:
    QVector<Playlist> m_list;
};

class AccountListModel : public QAbstractListModel {
    Q_OBJECT
public:
    enum Roles { SourceRole = Qt::UserRole + 1, NameRole, NicknameRole, AvatarRole,
                 LoggedRole, StatusRole, MethodsRole, ApiAvailableRole, ApiStatusRole,
                 PlaylistCountRole };
    Q_ENUM(Roles)
    explicit AccountListModel(QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    // 元数据由门面统一组装：平台名 / 登录方式 / 是否能同步歌单 / 歌单数量
    struct Meta {
        QString name;
        QStringList methods;
        bool apiAvailable = false;
        QString apiStatus;
        int playlistCount = 0;
    };
    void setAccounts(const QVector<Account> &list, const QHash<QString, Meta> &meta);
    const QVector<Account> &accounts() const { return m_list; }
private:
    QVector<Account> m_list;
    QHash<QString, Meta> m_meta;
};

class AppController : public QObject {
    Q_OBJECT
    // ---- 模型 ----
    Q_PROPERTY(SongListModel *results READ results CONSTANT)
    Q_PROPERTY(SongListModel *queue READ queue CONSTANT)
    Q_PROPERTY(PlaylistListModel *playlists READ playlists CONSTANT)
    // 全局搜索的「歌单」结果：与 users 自己的 playlists 分开，搜索不覆盖本地歌单
    Q_PROPERTY(PlaylistListModel *searchPlaylists READ searchPlaylists CONSTANT)
    // 歌单内搜索的过滤代理：包住 m_results，只按歌名/歌手「包含」过滤（大小写无关）。
    // QML 已移除歌单内搜索框，此代理保留仅为兼容外部脚本绑定，正常情况下 filter 恒空。
    Q_PROPERTY(SongFilterModel *playlistDetailSongs READ playlistDetailSongs CONSTANT)
    // 公开榜单/推荐歌单：不依赖任何账号登录，未登录时音乐库也有内容
    Q_PROPERTY(PlaylistListModel *discovery READ discovery CONSTANT)
    Q_PROPERTY(bool discoveryLoading READ discoveryLoading NOTIFY discoveryChanged)
    Q_PROPERTY(AccountListModel *accounts READ accounts CONSTANT)
    // ---- 播放器状态 ----
    Q_PROPERTY(QString currentTitle READ currentTitle NOTIFY playerChanged)
    Q_PROPERTY(QString currentArtist READ currentArtist NOTIFY playerChanged)
    Q_PROPERTY(QString currentCover READ currentCover NOTIFY playerChanged)
    Q_PROPERTY(QString currentSourceLabel READ currentSourceLabel NOTIFY playerChanged)
    Q_PROPERTY(QString substituteBadge READ substituteBadge NOTIFY playerChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(qint64 position READ position NOTIFY positionChanged)
    Q_PROPERTY(qint64 duration READ duration NOTIFY playerChanged)
    Q_PROPERTY(int currentQueueIndex READ currentQueueIndex NOTIFY playerChanged)
    // 当前播放歌曲的 uid（"source:sourceId"）：歌单详情里据此高亮正在播放的行
    Q_PROPERTY(QString currentSongUid READ currentSongUid NOTIFY playerChanged)
    Q_PROPERTY(bool currentFavorite READ currentFavorite NOTIFY playerChanged)
    Q_PROPERTY(QString theme READ theme NOTIFY settingsChanged)
    Q_PROPERTY(int volume READ volume NOTIFY volumeChanged)
    // Android 音频焦点 CAN_DUCK：导航播报等场景压低音量（播放器与 MV 都乘 0.3）
    Q_PROPERTY(bool ducked READ ducked NOTIFY duckedChanged)
    Q_PROPERTY(int playMode READ playMode NOTIFY settingsChanged)
    Q_PROPERTY(QString playModeName READ playModeName NOTIFY settingsChanged)
    Q_PROPERTY(QString lyricsText READ lyricsText NOTIFY lyricsChanged)
    Q_PROPERTY(QStringList lyricLines READ lyricLines NOTIFY lyricsChanged)
    Q_PROPERTY(QStringList lyricTransLines READ lyricTransLines NOTIFY lyricsChanged)
    Q_PROPERTY(QVariantList lyricTimes READ lyricTimes NOTIFY lyricsChanged)
    Q_PROPERTY(bool lyricsTimed READ lyricsTimed NOTIFY lyricsChanged)
    Q_PROPERTY(QString currentLyricLine READ currentLyricLine NOTIFY lyricsChanged)
    Q_PROPERTY(int currentLyricIndex READ currentLyricIndex NOTIFY lyricsChanged)
    // ---- 全局状态 ----
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusChanged)
    Q_PROPERTY(QString quality READ quality NOTIFY settingsChanged)
    Q_PROPERTY(bool vipSubstituteEnabled READ vipSubstituteEnabled NOTIFY settingsChanged)
    Q_PROPERTY(bool autoToggleSource READ autoToggleSource NOTIFY settingsChanged)
    Q_PROPERTY(bool sourceRaceEnabled READ sourceRaceEnabled NOTIFY settingsChanged)
    // 忽略底部安全区（车机分屏/多窗口被 ROM 误报时的手动兜底）
    Q_PROPERTY(bool ignoreBottomInset READ ignoreBottomInset
               WRITE setIgnoreBottomInset NOTIFY settingsChanged)
    // 取链顺序：vip（VIP 歌先走自定义，默认）/ custom（全部先走自定义）；旧值 platform 按 vip 处理
    Q_PROPERTY(QString sourceFirstOrder READ sourceFirstOrder NOTIFY settingsChanged)
    // 汽水漫游：开启后播到汽水果时，下一首由汽水推荐流决定（队列只作兜底）
    Q_PROPERTY(bool qishuiRoam READ qishuiRoam NOTIFY settingsChanged)
    // 漫游模式：搜索/单曲/推荐等「非歌单」队列播完后自动按汽水相似歌曲续播。
    // 歌单/榜单/收藏/历史队列不受影响，始终按歌单顺序播完。
    Q_PROPERTY(bool roamMode READ roamMode NOTIFY settingsChanged)
    // 播放时常亮（仅 Android 有效）：前台播放时锁屏不熄灭
    Q_PROPERTY(bool keepScreenOn READ keepScreenOn NOTIFY settingsChanged)
    // MV 沉浸页常亮：进 MV 会暂停音乐，但视频仍在播，屏幕不能跟着音乐状态熄掉。
    // MV 常亮不受「播放时常亮」设置影响，由 AndroidMediaSession 统一落地到窗口 flag。
    Q_PROPERTY(bool mvScreenOn READ mvScreenOn WRITE setMvScreenOn NOTIFY mvScreenOnChanged)
    // 搜索态（曲库页有关键词）：外壳据此隐藏播放栏，给搜索结果/软键盘让出空间
    Q_PROPERTY(bool searchActive READ searchActive WRITE setSearchActive NOTIFY searchActiveChanged)
    // 冷启动时若有播放历史或续播状态，外壳直接进播放页
    Q_PROPERTY(bool showPlayerOnStart READ showPlayerOnStart CONSTANT)
    Q_PROPERTY(QString searchType READ searchType NOTIFY settingsChanged)
    // 搜索历史下拉：Q_INVOKABLE 调用本身没有依赖跟踪，用 epoch 驱动 QML 重算
    Q_PROPERTY(int searchHistoryEpoch READ searchHistoryEpoch NOTIFY searchHistoryChanged)
    int searchHistoryEpoch() const { return m_searchHistoryEpoch; }
    Q_PROPERTY(bool openApiEnabled READ openApiEnabled NOTIFY settingsChanged)
    Q_PROPERTY(QString openApiAddress READ openApiAddress NOTIFY settingsChanged)
    // 运行日志：默认只进内存缓冲（开放 API 网页可看/拷贝），
    // 打开 logToFile 后才落盘到 logFilePath
    Q_PROPERTY(bool logToFile READ logToFile NOTIFY settingsChanged)
    Q_PROPERTY(QString logFilePath READ logFilePath NOTIFY settingsChanged)
    Q_PROPERTY(QStringList sourceIds READ sourceIds CONSTANT)
    Q_PROPERTY(QStringList sourceNames READ sourceNames CONSTANT)
    Q_PROPERTY(QStringList customSourceIds READ customSourceIds NOTIFY customSourcesChanged)
    Q_PROPERTY(QStringList customSourceNames READ customSourceNames NOTIFY customSourcesChanged)
    Q_PROPERTY(QString customLocalDirectory READ customLocalDirectory NOTIFY settingsChanged)
    // ---- 登录 / 二维码 ----
    Q_PROPERTY(QString qrImagePath READ qrImagePath NOTIFY qrChanged)
    Q_PROPERTY(QString qrHint READ qrHint NOTIFY qrChanged)
    Q_PROPERTY(QString qrStatus READ qrStatus NOTIFY qrChanged)
    Q_PROPERTY(QString qrSource READ qrSource NOTIFY qrChanged)
    Q_PROPERTY(bool qrActive READ qrActive NOTIFY qrChanged)
    // 图形验证码（酷我账号密码 / 短信登录共用一张，点图即换）
    Q_PROPERTY(QString captchaImagePath READ captchaImagePath NOTIFY captchaChanged)
    // 自建账号 API 服务地址（未配置时只有网易云是内置真实实现）
    Q_PROPERTY(QString accountApiBase READ accountApiBase WRITE setAccountApiBase NOTIFY settingsChanged)
    Q_PROPERTY(QVariantList scriptSources READ scriptSources NOTIFY scriptSourcesChanged)
    // 在线解析音源（pdone/lx-music-source 仓库自动发现）默认不初始化：
    // 需在设置页 scriptUrlField 输入「我自己承担后果」并连点「导入」确认后才放开
    Q_PROPERTY(bool onlineSourcesUnlocked READ onlineSourcesUnlocked NOTIFY onlineSourcesUnlockedChanged)
    // 收藏歌单离线缓存：开关 / 容量上限 / 统计 / 进度
    Q_PROPERTY(bool offlineCacheEnabled READ offlineCacheEnabled WRITE setOfflineCacheEnabled NOTIFY offlineCacheChanged)
    Q_PROPERTY(int offlineCacheLimitMB READ offlineCacheLimitMB WRITE setOfflineCacheLimitMB NOTIFY offlineCacheChanged)
    Q_PROPERTY(int offlineCachedCount READ offlineCachedCount NOTIFY offlineCacheChanged)
    Q_PROPERTY(QString offlineCacheSizeText READ offlineCacheSizeText NOTIFY offlineCacheChanged)
    Q_PROPERTY(QString offlineCacheStatus READ offlineCacheStatus NOTIFY offlineCacheChanged)
    Q_PROPERTY(bool offlineCacheBusy READ offlineCacheBusy NOTIFY offlineCacheChanged)
    // ---- MV 榜单 / 播放上下文 ----
    // 榜单是扁平的 QVariantList（id/title/artist/cover/playCount/duration/source），
    // GridView 直接拿它当 model；播放上下文只记索引，切上下曲由 C++ 重新解析地址
    Q_PROPERTY(QVariantList mvList READ mvList NOTIFY mvListChanged)
    Q_PROPERTY(bool mvLoading READ mvLoading NOTIFY mvListChanged)
    Q_PROPERTY(bool mvHasMore READ mvHasMore NOTIFY mvListChanged)
    Q_PROPERTY(bool mvHasPrev READ mvHasPrev NOTIFY mvContextChanged)
    Q_PROPERTY(bool mvHasNext READ mvHasNext NOTIFY mvContextChanged)
    // ---- 歌曲评论 ----
    Q_PROPERTY(QVariantList comments READ comments NOTIFY commentsChanged)
    Q_PROPERTY(bool commentsLoading READ commentsLoading NOTIFY commentsChanged)
    Q_PROPERTY(int commentTotal READ commentTotal NOTIFY commentsChanged)
    Q_PROPERTY(int commentPage READ commentPage NOTIFY commentsChanged)
    Q_PROPERTY(QString commentSourceName READ commentSourceName NOTIFY commentsChanged)
    // ---- 应用信息 ----
    Q_PROPERTY(QString appName READ appName CONSTANT)
    Q_PROPERTY(QString version READ version CONSTANT)
public:
    static AppController *instance();
    explicit AppController(QObject *parent = nullptr);
    ~AppController() override;

    SongListModel *results() const { return m_results; }
    SongListModel *queue() const { return m_queue; }
    PlaylistListModel *playlists() const { return m_playlists; }
    PlaylistListModel *searchPlaylists() const { return m_searchPlaylists; }
    SongFilterModel *playlistDetailSongs() const { return m_detailFilter; }
    PlaylistListModel *discovery() const { return m_discovery; }
    bool discoveryLoading() const;
    AccountListModel *accounts() const { return m_accounts; }

    QString currentTitle() const;
    QString currentArtist() const;
    QString currentCover() const;
    QString currentSourceLabel() const;
    QString substituteBadge() const;
    bool playing() const;
    qint64 position() const;
    qint64 duration() const;
    int currentQueueIndex() const;
    QString currentSongUid() const;
    bool currentFavorite() const;
    int volume() const;
    bool ducked() const;
    int playMode() const;
    QString playModeName() const;
    QString lyricsText() const;
    QStringList lyricLines() const;
    QStringList lyricTransLines() const;
    QVariantList lyricTimes() const;
    bool lyricsTimed() const;
    QString currentLyricLine() const;
    int currentLyricIndex() const;
    QString statusMessage() const;
    QString quality() const;
    bool vipSubstituteEnabled() const;
    bool autoToggleSource() const;
    bool sourceRaceEnabled() const;
    bool ignoreBottomInset() const;
    void setIgnoreBottomInset(bool on);
    QString sourceFirstOrder() const;
    bool qishuiRoam() const;
    bool roamMode() const;
    bool keepScreenOn() const;
    bool mvScreenOn() const { return m_mvScreenOn; }
    void setMvScreenOn(bool on);
    bool searchActive() const;
    Q_INVOKABLE void setSearchActive(bool value);
    bool showPlayerOnStart() const;
    QString searchType() const;
    bool openApiEnabled() const;
    QString openApiAddress() const;
    bool logToFile() const;
    QString logFilePath() const;
    // 设置页「复制日志」用：返回最近 lines 行
    Q_INVOKABLE QString recentLog(int lines = 300);
    QStringList sourceIds() const;
    QStringList sourceNames() const;
    QStringList customSourceIds() const;
    QStringList customSourceNames() const;
    QVariantList scriptSources() const;
    bool onlineSourcesUnlocked() const;
    // ---- 收藏歌单离线缓存 ----
    // 只缓存各平台「我喜欢的音乐」（Playlist::type == favorite）的音频与歌词：
    // 命中本地文件时直接起播，不再走取链与 CDN 首包。
    bool offlineCacheEnabled() const;
    void setOfflineCacheEnabled(bool on);
    int offlineCacheLimitMB() const;
    void setOfflineCacheLimitMB(int mb);
    int offlineCachedCount() const;
    QString offlineCacheSizeText() const;
    QString offlineCacheStatus() const;
    bool offlineCacheBusy() const;
    Q_INVOKABLE void cacheFavoritesNow();
    // 歌单长按菜单：把这一个歌单整张缓存（任意歌单，不限收藏）
    Q_INVOKABLE void cachePlaylistNow(const QString &playlistUid);
    Q_INVOKABLE void clearOfflineCache();
    QString customLocalDirectory() const;
    QString qrImagePath() const;
    QString qrHint() const;
    QString qrStatus() const;
    QString qrSource() const;
    // 扫码会话是否仍在轮询（终态后为 false），界面用它判断二维码是否已失效
    bool qrActive() const;
    QString captchaImagePath() const;
    QString accountApiBase() const;
    void setAccountApiBase(const QString &value);
    QVariantList mvList() const { return m_mvList; }
    bool mvLoading() const { return m_mvLoading; }
    bool mvHasMore() const { return m_mvHasMore; }
    bool mvHasPrev() const { return m_mvIndex > 0; }
    bool mvHasNext() const { return m_mvIndex >= 0 && m_mvIndex + 1 < m_mvList.size(); }
    QVariantList comments() const { return m_comments; }
    bool commentsLoading() const { return m_commentsLoading; }
    int commentTotal() const { return m_commentTotal; }
    int commentPage() const { return m_commentPage; }
    QString commentSourceName() const { return m_commentSourceName; }
    QString appName() const { return QStringLiteral("福瑞音乐"); }
    QString version() const { return QStringLiteral(FURUI_APP_VERSION); }

    Q_INVOKABLE QString sourceName(const QString &id) const;   // 平台 id -> 显示名

    Q_INVOKABLE void setSearchType(const QString &type);   // song / songlist / album / singer
    Q_INVOKABLE void search(const QString &keyword, const QString &sourceId = QString());
    Q_INVOKABLE void loadRank(const QString &sourceId);
    // 并发拉取平台公开榜单（无需登录）写入 discovery 模型；sourceId 为空=全部平台，
    // 指定平台则只拉该平台的默认榜单（配合平台筛选：未登录也按平台给默认歌单）。
    Q_INVOKABLE void loadDiscovery(const QString &sourceId = QString());
    // 汽水推荐：默认/熟悉/新鲜模式 + 场景子领域（儿歌/乡村/雨天…）
    Q_INVOKABLE QStringList qishuiModes() const;
    Q_INVOKABLE QStringList qishuiCategories() const;
    Q_INVOKABLE void loadQishuiRecommend(const QString &mode,
                                         const QString &category = QString());
    // 打开 discovery 里的公开歌单：走公共 playlistDetail 端点，不触碰本地账号歌单
    Q_INVOKABLE void openDiscoveryPlaylist(const QString &playlistUid);
    Q_INVOKABLE int playlistCount() const;
    Q_INVOKABLE void loadPlaylist(const QString &playlistUid);
    // 当前播放歌曲在歌单详情视图（过滤代理）里的行号；不在视图内返回 -1。
    // 歌单页用它在打开歌单后自动滚动定位并高亮。
    Q_INVOKABLE int playingDetailRow() const;
    Q_INVOKABLE void loadFavorites();
    Q_INVOKABLE void loadHistory();
    // 聚合视图：按平台筛选歌单 / 收藏 / 历史，空串表示全部平台
    Q_INVOKABLE void filterPlaylists(const QString &sourceId);
    Q_INVOKABLE void loadFavoritesBySource(const QString &sourceId);
    Q_INVOKABLE void loadHistoryBySource(const QString &sourceId);
    Q_INVOKABLE QString sourceColor(const QString &sourceId) const;
    Q_INVOKABLE QStringList searchHistory() const;
    Q_INVOKABLE void clearSearchHistory();
    Q_INVOKABLE void refreshPlaylists();
    Q_INVOKABLE void refreshAccounts();
    // Android 全面屏手势/返回键在首页时把任务置于后台（而不是 finish 退出）
    Q_INVOKABLE void backgroundApp();

    Q_INVOKABLE void playResult(int index);
    Q_INVOKABLE void playQueue(int index);
    Q_INVOKABLE void addResultToQueue(int index);
    // 搜索结果加入「我的歌单」：歌曲行尾的加入歌单入口（弹出歌单选择后调用）。
    // 参见 lx-music-mobile：搜索到的歌单也可以整体收藏成本地歌单。
    Q_INVOKABLE void addResultToPlaylist(int index, const QString &playlistUid);
    Q_INVOKABLE void collectSearchPlaylist(int index);
    // 按 uid 收藏歌单（封面长按菜单用，来源可以是搜索结果/榜单/我的歌单）
    Q_INVOKABLE void collectPlaylistByUid(const QString &playlistUid);
    // 取消收藏歌单：从「我的歌单」移除（本地自建歌单不受影响）
    Q_INVOKABLE void uncollectPlaylist(const QString &playlistUid);
    Q_INVOKABLE QString createMyPlaylist(const QString &title);
    Q_INVOKABLE bool isPlaylistCollected(const QString &playlistUid) const;
    // 搜索结果第 index 首的歌名（「加入歌单」弹层标题用；越界返回空串）
    Q_INVOKABLE QString resultTitle(int index) const;
    // 收藏动作后自增，驱动 QML 里 isPlaylistCollected 的绑定重新求值
    // （Q_INVOKABLE 调用没有内建依赖跟踪，需要显式的可观察信号）
    Q_PROPERTY(int playlistsEpoch READ playlistsEpoch NOTIFY playlistsLoaded)
    int playlistsEpoch() const { return m_playlistsEpoch; }
    Q_INVOKABLE void addPlaylistToQueue(const QString &playlistUid);
    Q_INVOKABLE void toggleFavoriteResult(int index);
    Q_INVOKABLE void toggleFavoriteQueue(int index);
    Q_INVOKABLE bool isFavoriteCurrent() const;
    Q_INVOKABLE void toggleFavoriteCurrent();
    Q_INVOKABLE void removeQueue(int index);
    Q_INVOKABLE void clearQueue();
    Q_INVOKABLE void downloadResult(int index);
    // MV：搜索/榜单/收藏等结果列表按下标打开；播放页用当前歌
    Q_INVOKABLE void playMv(int index);
    Q_INVOKABLE void playMvCurrent();
    // MV 榜单：按地区分页拉取；append=true 用于滚到底自动续页
    Q_INVOKABLE void loadMvList(const QString &area, bool append = false);
    // 评论：loadComments(page) 拉当前播放歌曲的评论（page 从 1 起），append=true 加载更多
    Q_INVOKABLE void loadComments(int page = 1);
    // 从榜单封面进入沉浸式播放器，并记住上下曲上下文
    Q_INVOKABLE void playMvItem(int index);
    Q_INVOKABLE void playMvNext();
    Q_INVOKABLE void playMvPrev();
    // 关闭 MV 沉浸页时由外壳调用：若进入 MV 前音乐在播，则恢复续播
    Q_INVOKABLE void mvClosed();
    // MV 全屏：Android 上锁定横屏 + 沉浸式隐藏系统栏；退出恢复自动方向
    Q_INVOKABLE void setMvFullscreen(bool on);

    Q_INVOKABLE void togglePause();
    Q_INVOKABLE void next();
    Q_INVOKABLE void previous();
    Q_INVOKABLE void seek(qint64 positionMs);
    Q_INVOKABLE void setVolume(int value);       // 0..100
    Q_INVOKABLE void toggleMute();               // 静音/取消静音，回到静音前档位
    Q_INVOKABLE void setPlayMode(int mode);      // 0 顺序 1 列表循环 2 单曲循环 3 随机
    Q_INVOKABLE void cyclePlayMode();

    // ---- 登录 ----
    Q_INVOKABLE QStringList loginMethods(const QString &sourceId) const; // qrcode / cookie / password / phone
    // 扫码时提示用哪个 App（QQ 音乐要用手机 QQ 扫，不能写平台全名）
    Q_INVOKABLE QString loginAppName(const QString &sourceId) const;
    // accounts 是 QAbstractListModel，QML 侧拿不到 length，这里补一个总数
    Q_INVOKABLE int accountTotal() const;
    Q_INVOKABLE int loggedAccountCount() const;
    Q_INVOKABLE bool accountLogged(const QString &sourceId) const;
    Q_INVOKABLE QString accountApiStatus(const QString &sourceId) const; // 该平台账号接口的如实状态
    // 逐平台账号 API 服务地址：未内置直连的平台配好后即可同步歌单与收藏
    Q_INVOKABLE QString accountApiBaseFor(const QString &sourceId) const;
    Q_INVOKABLE void setAccountApiBaseFor(const QString &sourceId, const QString &value);
    Q_INVOKABLE bool userApiAvailable(const QString &sourceId) const;    // 登录后能否直接同步歌单
    Q_INVOKABLE QString qrUnavailableReason(const QString &sourceId) const; // 没有扫码方式时的说明
    Q_INVOKABLE QString loginUnavailableReason(const QString &sourceId) const; // 完全无法应用内登录时的说明
    Q_INVOKABLE void startQrLogin(const QString &sourceId);
    Q_INVOKABLE void cancelQrLogin();
    Q_INVOKABLE void loginByPassword(const QString &sourceId, const QString &account,
                                     const QString &password, const QString &captcha = QString());
    Q_INVOKABLE void loginByCookie(const QString &sourceId, const QString &cookie);
    Q_INVOKABLE void sendPhoneCode(const QString &sourceId, const QString &phone,
                                   const QString &captcha = QString());
    Q_INVOKABLE void refreshCaptcha(const QString &sourceId);
    Q_INVOKABLE void loginByPhone(const QString &sourceId, const QString &phone, const QString &code);
    Q_INVOKABLE void logout(const QString &sourceId);
    Q_INVOKABLE void syncUserLibrary(const QString &sourceId);
    Q_INVOKABLE void syncAllUserLibraries();

    // ---- 设置 / 自定义音源 ----
    QString theme() const;
    Q_INVOKABLE QVariant setting(const QString &key, const QVariant &fallback = QVariant()) const;
    Q_INVOKABLE void setSetting(const QString &key, const QVariant &value);
    Q_INVOKABLE void addCustomHttpSource(const QString &name, const QString &baseUrl);
    Q_INVOKABLE void setCustomLocalDirectory(const QString &path);
    Q_INVOKABLE void removeCustomSource(const QString &id);
    Q_INVOKABLE void refreshCustomSources();
    // ---- 在线 JS 音源（LX 脚本）----
    Q_INVOKABLE void importScriptSource(const QString &url);
    Q_INVOKABLE void updateScriptSource(const QString &id);
    Q_INVOKABLE void removeScriptSource(const QString &id);
    Q_INVOKABLE void setScriptSourceEnabled(const QString &id, bool enabled);
    Q_INVOKABLE void checkScriptSource(const QString &id);
    Q_INVOKABLE void checkAllScriptSources();
    // 忽略每日节流，立即重新解析 pdone/lx-music-source 仓库页面发现音源
    Q_INVOKABLE void rescanScriptSources();
    // 风险确认闸门：scriptUrlField 输入「我自己承担后果」并连点「导入」满 7 次后
    // 由 QML 调用，置解锁标记（持久化）并立即解析仓库初始化在线解析音源
    Q_INVOKABLE void seedOnlineSources();
    Q_INVOKABLE void openExternal(const QString &url);
    Q_INVOKABLE void quitApp();   // Android：从设置页「退出应用」直接退出

signals:
    void toast(const QString &message);
    // 带语义色的通知（kind: info / success / error / warning），给统一 Toast 组件用
    void notify(const QString &message, const QString &kind);
    void statusChanged();
    void playerChanged();
    void playingChanged();
    void volumeChanged();
    // Android 音频焦点 duck 状态变化（MvPage 音量绑定 app.ducked 乘系数）
    void duckedChanged();
    void positionChanged();
    void lyricsChanged();
    void settingsChanged();
    void searchActiveChanged();
    void mvScreenOnChanged();
    void customSourcesChanged();
    void scriptSourcesChanged();
    void onlineSourcesUnlockedChanged();
    void offlineCacheChanged();
    void scriptSourceMessage(const QString &id, bool ok, const QString &message);
    void searchStarted();
    // kind: "song"（歌曲结果）/ "playlist"（歌单结果）/ ""（打开歌单、榜单等）；
    // count < 0 表示这次搜索已被新操作作废，界面只需收起 loading，不要弹完成提示。
    void searchFinished(int count, const QString &kind);
    void playlistsLoaded();
    void searchHistoryChanged();
    void discoveryChanged();
    // 某个平台的登录后同步结果（歌单/收藏），供登录页显示逐平台状态
    void syncFinished(const QString &sourceId, bool ok, const QString &message);
    void loginStateChanged(const QString &sourceId, bool ok, const QString &message);
    void qrChanged();
    void captchaChanged();
    void substituteInfo(const QString &text);
    void downloadFinished(const QString &path);
    // MV 解析成功后外壳切到 MV 页（url/title/artist/cover/source/hasPrev/hasNext）
    void mvOpened(const QVariantMap &mv);
    void mvListChanged();
    void commentsChanged();
    void mvContextChanged();
    // Android 音频焦点被其它应用抢走（LOSS/LOSS_TRANSIENT）：音乐播放器暂停的同时，
    // MV 沉浸页也一起暂停（MvPage 里 Connections 监听；普通暂停走它自己的按钮）
    void mvPauseRequested();
    // Android 蓝牙音频输出接入/断开：MV 页重建视频流，让声音跟随新设备
    void mvAudioRouteChanged();

private:
    void setStatus(const QString &text);
    void resolveAndPlay(const Song &song);
    // 取到可用直链后的统一落地：状态、歌词/封面之外的播放元数据、playUrl、历史记录。
    // 提取出来供「正常取链」与「预取缓存命中」两条路径共用。
    void applyResolveResult(const Song &song, const Playable &p);
    // 当前歌真正播起来后，按播放模式预解析下一首的直链与歌词，缓存到 Impl::preloaded
    void preloadNext();
    void preloadSong(const Song &song);
    void clearPreloadCache();
    // PlayerController 需要一首「推荐续播」：按当前汽水果取相似歌曲插到当前歌后面；
    // 取不到 / 非汽水果则走原队列（顺序播放末尾则停止）。
    void onRecommendationNeeded();
    // related 请求本体：attempt 用于「回空后延迟重试一次」——夜间网络抖动时
    // 接口失败也回空列表，不重试的话漫游会在队列末尾静默停表（实测 06:05 停播）。
    void relatedRecommend(const Song &seed, const Song &qishuiSeed, bool roaming, int attempt);
    // 播放（已取到直链但播不出来）失败：逐源换源重试，成功源置顶。d->inFallback 防重入。
    void onPlayerError(const QString &msg);
    // 曲中断流的最后一级恢复：换源（带音源扣分），从断点续播
    // penalize=false 用于「源可用但只给了试听片段」这类非故障场景，不扣分
    void startAlternateFallback(const Song &song, qint64 failedPos, const QString &msg,
                                bool penalize = true);
    // 平台对 VIP 曲目常只下发 60s 试听：比对播放器真实时长与元数据，
    // 明显短一截就换源（优先自定义音源），避免听一分钟就被切走
    void checkTrialClip();
    // 腾讯免费直链兜底（api.vkeys.cn）：平台只给 60s 试听或直接拒绝时，
    // 用 songmid 换 M800/M500/C600 的整首地址（实测 VIP 曲目也能拿到）。
    // 按 qualityStep 逐个音质降级，全部拿不到回调 ok=false。
    void fetchTencentFullUrl(const Song &song, int qualityStep,
                             const std::function<void(const Playable &)> &cb);
    // 所有音源都失败后的统一处理：自动跳到下一首（连续失败数达到队列长度则停下并提示），
    // 供「取链全失败」和「换源播放全失败」两条路径共用。
    void autoAdvanceAfterFailure(const QString &songLabel, const QString &msg,
                                 const QString &brief);
    void openMv(const Song &song);
    void syncQueueModel();
    void syncAccountModel();
    // 按 Impl::playlistFilter 把本地全部歌单过滤后写入模型
    void applyPlaylistFilter();
    // 平台筛选视图：在用户本地歌单后面追加该平台公开默认榜单（与未登录回退同一数据源），
    // 让登录用户同时看到「我的歌单」与「不登录时显示的默认歌单」。榜单不落库。
    void appendDefaultBoards(const QString &sourceId, const QVector<Playlist> &local);
    // 收藏歌单的统一落地（搜索结果下标 / uid 两条入口共用）
    void collectPlaylist(const Playlist &playlist);
    void syncCustomModel();
    // 有新操作接管列表时调用：作废挂起的搜索，并补发终止信号，避免界面卡在「正在搜索…」
    void cancelPendingSearch();
    struct Impl;
    Impl *d;
    SongListModel *m_results;
    SongFilterModel *m_detailFilter;
    SongListModel *m_queue;
    PlaylistListModel *m_playlists;
    PlaylistListModel *m_searchPlaylists;
    PlaylistListModel *m_discovery;
    AccountListModel *m_accounts;
    // MV 榜单分页状态；m_mvIndex < 0 表示从歌曲行/播放页单点进入，无上下曲
    QVariantList m_mvList;
    QString m_mvArea;
    int m_mvOffset = 0;
    int m_mvIndex = -1;
    bool m_mvLoading = false;
    bool m_mvHasMore = true;
    // MV 列表请求代次：切地区/刷新/连点时作废旧回包，避免旧地区数据 append 到新列表
    quint64 m_mvListGen = 0;
    // MV 打开请求代次：openMv 并发时只认最后一次，防止先发后到的旧回调打开错 MV
    quint64 m_mvOpenGen = 0;
    // 进入 MV 前音乐在播 → 暂停，关闭 MV 后恢复续播；解析失败则不会置位
    bool m_mvResumeOnClose = false;
    // MV 沉浸页是否打开（用于把屏幕常亮与音乐播放状态解耦）
    bool m_mvScreenOn = false;
    // 评论分页状态
    QVariantList m_comments;
    int m_commentPage = 1;
    int m_commentTotal = -1;
    bool m_commentsLoading = false;
    QString m_commentSourceName;
    // 我的歌单版本号：收藏/新建/加入歌单后自增（见 playlistsEpoch 属性）
    int m_playlistsEpoch = 0;
    int m_searchHistoryEpoch = 0;
    // 评论请求代次：切歌/重开评论时作废旧回包，避免上一首歌的评论写进当前歌
    quint64 m_commentsGen = 0;
    static AppController *s_instance;
};

} // namespace Furui
