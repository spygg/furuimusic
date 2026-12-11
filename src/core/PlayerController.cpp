#include "PlayerController.h"

#include "core/QtCompat.h"
#include <QRegularExpression>

#include <limits>
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#include <QMediaContent>
#else
#include <QAudioDevice>
#include <QMediaDevices>
#endif
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QNetworkRequest>
#include <QThread>
#include <QTimer>

#include "HttpClient.h"
#include <QDebug>
#include "Settings.h"

namespace Furui {

// ---- 续播状态的 Song <-> JSON（只存续播需要的字段，extra 透传自定义音源）----
static QJsonObject songToJson(const Song &s)
{
    QJsonObject o;
    o[QStringLiteral("uid")] = s.uid;
    o[QStringLiteral("source")] = s.source;
    o[QStringLiteral("sourceId")] = s.sourceId;
    o[QStringLiteral("title")] = s.title;
    o[QStringLiteral("artist")] = s.artist;
    o[QStringLiteral("album")] = s.album;
    o[QStringLiteral("cover")] = s.cover;
    o[QStringLiteral("albumId")] = s.albumId;
    o[QStringLiteral("duration")] = static_cast<double>(s.duration);
    o[QStringLiteral("vip")] = s.vip;
    o[QStringLiteral("playable")] = s.playable;
    o[QStringLiteral("quality")] = s.quality;
    if (!s.extra.isEmpty())
        o[QStringLiteral("extra")] = QJsonObject::fromVariantMap(s.extra);
    return o;
}

static Song songFromJson(const QJsonObject &o)
{
    Song s;
    s.uid = o.value(QStringLiteral("uid")).toString();
    s.source = o.value(QStringLiteral("source")).toString();
    s.sourceId = o.value(QStringLiteral("sourceId")).toString();
    s.title = o.value(QStringLiteral("title")).toString();
    s.artist = o.value(QStringLiteral("artist")).toString();
    s.album = o.value(QStringLiteral("album")).toString();
    s.cover = o.value(QStringLiteral("cover")).toString();
    s.albumId = o.value(QStringLiteral("albumId")).toString();
    s.duration = static_cast<qint64>(o.value(QStringLiteral("duration")).toDouble());
    s.vip = o.value(QStringLiteral("vip")).toBool();
    s.playable = o.value(QStringLiteral("playable")).toBool(true);
    s.quality = o.value(QStringLiteral("quality")).toString();
    s.extra = o.value(QStringLiteral("extra")).toObject().toVariantMap();
    return s;
}

// 缓存文件后缀与内容校验统一收在 Types.cpp（audioSuffixFor / looksLikeAudioFile）：
// 收藏歌单离线缓存也要判断同一批文件，两套实现会漂成「这边认、那边不认」。

PlayerController *PlayerController::instance()
{
    static PlayerController *p = new PlayerController();
    return p;
}

PlayerController::PlayerController(QObject *parent)
    : QObject(parent)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    m_player = new QMediaPlayer(this);
    m_audio = new QAudioOutput(this);
    m_player->setAudioOutput(m_audio);
    // 系统输出设备变化（蓝牙接入/断开、有线/USB 切换）：Qt 不会自动跟随
    // 默认设备，已建立的 sink 仍绑在旧设备上，必须显式重设 device 才能让
    // 后端释放旧 sink 并按新设备重建（实测 ColorOS 蓝牙接入后仍外放）。
    // QMediaDevices 的信号不是静态的，需要一个实例来接。
    m_mediaDevices = new QMediaDevices(this);
    connect(m_mediaDevices, &QMediaDevices::audioOutputsChanged,
            this, &PlayerController::applyAudioOutputDevice);
#else
    m_player = new QMediaPlayer(this, QMediaPlayer::StreamPlayback);
#endif
    m_volume = Settings::integer(QStringLiteral("volume"), 80);
    m_mode = Settings::integer(QStringLiteral("playMode"), 1);
    setVolume(m_volume);

    connect(m_player, &QMediaPlayer::positionChanged, this, [this](qint64 pos) {
        updateLyric(pos);
        // 看门狗读数：位置往前走即说明真的在播，清停滞记录
        m_lastPosition = pos;
        if (pos > 500) m_everPlayed = true;
        // 记住最近一次有效位置：error 到达瞬间部分后端把 position 清 0，
        // 上层记 failedPos 时用这个值兜底，避免续播又从头来。
        if (pos > 1000) m_lastGoodPosition = pos;
        if (pos > 0) m_stallSince = 0;
        emit positionChanged();
        // 兜底自动连播：部分后端（尤其在线流）在末尾不派发 EndOfMedia，
        // 距结束 150ms 内且确实在播放时排队切下一首；m_advancing 保证只触发一次。
        if (m_mode == 2 || m_advancing || m_suppressEnd) return;
        // 结束判定只信播放器真实上报的总长。队列元数据（song.duration）来自
        // 平台接口，替代音源/跨平台匹配的真实音频长度与它常有几十秒偏差：
        // 元数据偏短时 pos 先到 meta-150，整首歌被掐掉一大截（「没播完就跳走」）。
        // 播放器报 0 时（Android 在线流常见）不在这里猜——交给看门狗的停滞
        // 末尾兜底：真实播完时 pos 必然停住，停滞几秒再切，证据更硬。
        const qint64 realTotal = m_player->duration();
        if (realTotal <= 0 || pos < realTotal - 150 || !playing()) return;
        m_advancing = true;
        qInfo("进度兜底触发下一首：%s（%lld/%lld）",
              qUtf8Printable(current().title), pos, realTotal);
        QTimer::singleShot(0, this, [this] {
            if (m_advancing) next();
        });
    });
    connect(m_player, &QMediaPlayer::durationChanged, this, [this](qint64) { emit stateChanged(); });
    connect(m_player, &QMediaPlayer::mediaStatusChanged, this,
            [this](QMediaPlayer::MediaStatus status) {
        // 续播恢复：媒体加载就绪后开始跳到上次位置。在线流刚 Loaded/Buffered 时
        // setPosition 常静默失败，不能一次 set 完就清标记——交给 applyPendingSeek
        // 反复校验重试，直到 position 真正到位才清 m_pendingSeek。
        if (m_pendingSeek > 0
            && (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia)) {
            // 加载就绪才开始 200ms 重试计时；在线流加载慢也不会提前放弃
            m_resumeSeekReady = true;
            if (!m_resumeSeekTimer->isActive())
                m_resumeSeekTimer->start();
            applyPendingSeek();          // 并立即尝试一次
        }
        // 新歌加载完成前忽略旧曲残留的结束信号。在线流常停留在 BufferingMedia
        // （而非 BufferedMedia），只认 Loaded/Buffered 会让 suppressEnd 一直挂着，
        // 末尾的 EndOfMedia 与进度兜底都被挡掉，表现为播完停住。这里只要进入有效
        // 媒体状态就放开；Invalid/NoMedia 保留旧标记由 playUrl 重置。
        if (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia
            || status == QMediaPlayer::BufferingMedia || status == QMediaPlayer::StalledMedia)
            m_suppressEnd = false;
        if (status != QMediaPlayer::EndOfMedia) return;
        // 到达结尾先放开 suppressEnd，避免它仍挂着把这次结束信号挡掉
        m_suppressEnd = false;
        m_ended = true;
        if (m_mode == 2) {
            // 单曲循环：原地重播，不重新联网解析地址
            seek(0);
            m_player->play();
            m_ended = false;
            return;
        }
        if (m_advancing) return;
        m_advancing = true;
        qInfo("播放结束，排队下一首：%s（模式 %d，队列 %d，index %d）",
              qUtf8Printable(current().title), m_mode, int(m_queue.size()), m_currentIndex);
        // 不要在 FFmpeg/Android 正在分发 EndOfMedia 的调用栈里同步 stop + setSource：
        // 旧实现这样做时新歌经常起不来，表现为「播完一首就停住」。
        QTimer::singleShot(0, this, [this] {
            if (m_advancing) next();
        });
    });
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    connect(m_player, &QMediaPlayer::playbackStateChanged, this,
            [this](QMediaPlayer::PlaybackState) { emit stateChanged(); });
    connect(m_player, &QMediaPlayer::errorOccurred, this,
            [this](QMediaPlayer::Error error, const QString &msg) {
                if (error == QMediaPlayer::NoError) return;
                // 坏链上 FFmpeg 会把同一条错误连发上百次：同一次播放里的同文本错误只处理一次，
                // 否则上层会跟着刷「播放失败」并反复跑一遍恢复判定（日志实测 1s 内 141 条）。
                const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                if (msg == m_lastErrorMsg && m_loadStarted == m_lastErrorLoadStarted
                    && nowMs - m_lastErrorAt < 800)
                    return;
                m_lastErrorMsg = msg;
                m_lastErrorAt = nowMs;
                m_lastErrorLoadStarted = m_loadStarted;
                qWarning("[播放器] 错误：%s（pos %lld / dur %lld，状态 %d）",
                         qUtf8Printable(msg), position(), duration(),
                         int(m_player->mediaStatus()));
                // 换源后旧流迟到的 error：不属于当前源，吞掉，别让刚换上的好源被扣分拉黑
                if (isStaleSwitchError()) {
                    qWarning("[播放器] 忽略旧流迟到错误（换源过渡期）：%s", qUtf8Printable(msg));
                    return;
                }
                // 位置已经在结尾：这是正常播完，不是故障。在线流在 EOF 处常报
                // "Internal error" / "Failed to read"，若交给上层换源，就会把刚播完的
                // 这首重新取链再放一遍（听感上「播完又播当前这首」，再报播放错误）。
                if (atTrackEnd()) { finishAsEnded(); return; }
                // 带防盗链头的直链：先直连试播，被拒后再带 headers 下载缓存重试一次。
                // 大多数直链其实不校验 Referer，这样可以避免每次播放都先下载整首。
                if (!m_headerRetry && !m_headers.isEmpty()
                    && m_currentUrl.scheme().startsWith(QStringLiteral("http"))) {
                    m_headerRetry = true;
                    fetchWithHeaders();
                    return;
                }
                emit errorOccurred(msg.isEmpty() ? QStringLiteral("播放失败") : msg);
            });
#else
    connect(m_player, &QMediaPlayer::stateChanged, this,
            [this](QMediaPlayer::State) { emit stateChanged(); });
    connect(m_player, static_cast<void (QMediaPlayer::*)(QMediaPlayer::Error)>(&QMediaPlayer::error),
            this, [this](QMediaPlayer::Error error) {
                if (error == QMediaPlayer::NoError) return;
                // Qt5 DirectShow 失败时 errorString 可能是空串，直接透传会弹一个空 toast
                const QString msg = m_player->errorString();
                // 与 Qt6 相同的去抖：同一次播放内的同文本错误只处理一次
                const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                if (msg == m_lastErrorMsg && m_loadStarted == m_lastErrorLoadStarted
                    && nowMs - m_lastErrorAt < 800)
                    return;
                m_lastErrorMsg = msg;
                m_lastErrorAt = nowMs;
                m_lastErrorLoadStarted = m_loadStarted;
                qWarning("[播放器] 错误：%s（pos %lld / dur %lld）",
                         qUtf8Printable(msg), position(), duration());
                // 换源后旧流迟到的 error：不属于当前源，吞掉
                if (isStaleSwitchError()) {
                    qWarning("[播放器] 忽略旧流迟到错误（换源过渡期）：%s", qUtf8Printable(msg));
                    return;
                }
                // 同 Qt6：位置已在结尾的报错算正常播完，别把这首重新取链再放一遍
                if (atTrackEnd()) { finishAsEnded(); return; }
                // Qt5 的 Windows 后端是 DirectShow，它根本不读 QNetworkRequest 的自定义头，
                // 所以带防盗链的直链一定失败；这里必须和 Qt6 一样退回「带头下载再本地播放」，
                // 否则酷狗/QQ 这类校验 Referer 的源在 Windows 上永远播不了。
                if (!m_headerRetry && !m_headers.isEmpty()
                    && m_currentUrl.scheme().startsWith(QStringLiteral("http"))) {
                    m_headerRetry = true;
                    fetchWithHeaders();
                    return;
                }
                emit errorOccurred(msg.isEmpty() ? QStringLiteral("播放失败") : msg);
            });
#endif

    // ---- 续播落盘 ----
    // 每 5 秒记一次位置（Android 常被系统直接杀进程，来不及走 aboutToQuit）；
    // 切歌/播放状态变化也立刻落盘，退出时再补一次。
    m_saveTimer = new QTimer(this);
    m_saveTimer->setInterval(5000);
    connect(m_saveTimer, &QTimer::timeout, this, &PlayerController::saveState);
    m_saveTimer->start();

    // 播放看门狗：每秒巡检起播超时 / 末尾停滞 / 中途卡死，兜底后端丢失结束与错误信号
    m_watchdog = new QTimer(this);
    m_watchdog->setInterval(1000);
    connect(m_watchdog, &QTimer::timeout, this, &PlayerController::onWatchdog);

    // 断点续播校验定时器：在线流刚加载时 setPosition 常静默失败，每 200ms 重试一次，
    // 直到 position 真正接近目标（applyPendingSeek 内部清零并停表）或重试次数用尽。
    m_resumeSeekTimer = new QTimer(this);
    m_resumeSeekTimer->setInterval(200);
    connect(m_resumeSeekTimer, &QTimer::timeout, this, &PlayerController::applyPendingSeek);
    // 换源总超时：beginSwitch 之后取链链路（脚本竞速 / 自定义源 / 搜索引擎）只要
    // 有一环既不回调也不报错，「正在切换音源」就会永久生效，播放键从此无响应
    // （真机 15:35 复现：划走前点播放全部被忽略）。到点强制失败，交给上层的
    // 换源/切歌阶梯兜底。
    m_switchTimer = new QTimer(this);
    m_switchTimer->setSingleShot(true);
    m_switchTimer->setInterval(25000);
    connect(m_switchTimer, &QTimer::timeout, this, [this] {
        if (!m_switching)
            return;
        m_switching = false;
        qWarning("[换源] 取链超时（25s 无结果），放弃本次解析：%s",
                 qUtf8Printable(current().title));
        emit errorOccurred(QStringLiteral("音源解析超时，请重试或更换音源"));
    });
    // 队列/播放状态变化走防抖：千首队列每次 add/remove 都完整序列化一遍 JSON
    // 会占住 UI 线程。真正落盘由 5s 定时器与 aboutToQuit 兜底，1.2s 只是让
    // 「刚加的队列」尽快可恢复。
    m_saveDebounce = new QTimer(this);
    m_saveDebounce->setSingleShot(true);
    m_saveDebounce->setInterval(1200);
    connect(m_saveDebounce, &QTimer::timeout, this, &PlayerController::saveState);
    connect(this, &PlayerController::queueChanged, this, [this] {
        m_queueJsonDirty = true;
        if (m_saveDebounce) m_saveDebounce->start();
    });
    connect(this, &PlayerController::stateChanged, this, [this] {
        if (m_saveDebounce) m_saveDebounce->start();
    });
    if (QCoreApplication::instance())
        connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
                this, [this] {
                    saveState();
                    // Settings::Store 更早注册了 aboutToQuit -> flush()，Qt 按连接
                    // 顺序执行：它先 sync 完，我们后写的续播状态就没人落盘了
                    // （Store 故意 new 出来不析构，没有析构兜底）。这里补一次。
                    Settings::flush();
                    // 退出前停掉播放器与定时器：停音频输出、释放解码/网络资源，
                    // 也不再触发后续巡检/落盘；停完才退出，避免退出期残留动作。
                    if (m_watchdog) m_watchdog->stop();
                    if (m_saveTimer) m_saveTimer->stop();
                    if (m_saveDebounce) m_saveDebounce->stop();
                    if (m_switchTimer) m_switchTimer->stop();
                    if (m_resumeSeekTimer) m_resumeSeekTimer->stop();
                    // 停播放器可能补发 mediaStatus/positionChanged；置位防重入，避免退出期再触发切歌/落盘
                    m_advancing = true;
                    m_suppressEnd = true;
                    if (m_player) m_player->stop();
                });
}

// 校验式断点续播：在线直链刚 Loaded/Buffered 时，后端（尤其 Android MediaPlayer /
// 部分 FFmpeg 构建）虽上报了时长却还不可 seek，此时 setPosition 会被静默忽略。
// 旧实现 setPosition 一次就清 m_pendingSeek，结果从 0 重播——正是「没播完又从头来」
// 的老 bug（晴天/夜曲真机都出现过）。这里改成：反复 setPosition 并读回 position
// 校验，真正到位才清标记；连续多次无效则放弃，避免在线流永久不可 seek 时死循环。
void PlayerController::applyPendingSeek()
{
    if (m_pendingSeek <= 0) {
        m_resumeSeekTimer->stop();
        return;
    }
    // 媒体尚未报告 Loaded/Buffered 前不许开始计数：在线流常要 4s 以上才加载完成，
    // 过早启动 200ms×20 的定时重试会在真正可 seek 之前就放弃。
    if (!m_resumeSeekReady)
        return;
    // 目标不能超过媒体时长：换源后新源时长可能与旧源差几秒，越界的 seek 会被夹到
    // 结尾甚至归零。留 2s 余量，避免刚续播就触发末尾连播。
    qint64 target = m_pendingSeek;
    const qint64 total = m_player->duration();
    if (total > 0 && target > total - 2000)
        target = qMax<qint64>(0, total - 2000);

    const qint64 pos = position();
    // 已到位（误差 2s 内，兼容后端向上取整）：确认成功并收表。
    if (pos >= target - 2000 && (pos > 0 || target <= 2000)) {
        qInfo("[续播] 到位 pos=%lld target=%lld 尝试 %d 次", pos, target, m_resumeSeekTries);
        m_pendingSeek = 0;
        m_resumeSeekReady = false;
        m_resumeSeekTimer->stop();
        return;
    }
    // 已从头出声（pos > 0）后 20 次仍无效 → 这条流确实不可 seek，放弃，避免死循环。
    // 还没出声时（在线流首包常超过 4s，或新链直接 5XX）不能按同样节奏放弃：
    // 此时放弃等于「从头播」，而断点信息还要留给下一级换源，因此放宽到 15s。
    const int limit = pos > 0 ? 20 : 75;
    if (m_resumeSeekTries >= limit) {
        qWarning("[续播] seek 未生效，放弃；pos=%lld target=%lld 尝试 %d 次", pos, target,
                 m_resumeSeekTries);
        m_pendingSeek = 0;
        m_resumeSeekReady = false;
        m_resumeSeekTimer->stop();
        return;
    }
    ++m_resumeSeekTries;
    m_player->setPosition(target);
    if (!m_resumeSeekTimer->isActive())
        m_resumeSeekTimer->start();
}

void PlayerController::playUrl(const QUrl &url, const QVariantMap &headers, qint64 resumeMs)
{
    if (!url.isValid()) {
        m_switching = false;
        if (m_switchTimer) m_switchTimer->stop();
        emit errorOccurred(QStringLiteral("无效的播放地址"));
        return;
    }
    // 换源续播：在线直链在曲中断流（如咪咕/网易云临时链时效到期）时，AppController
    // 记下断流前的 position 传进来；这里塞进 m_pendingSeek，媒体 Loaded/Buffered 后
    // setPosition 到断点，听感上就是「卡一下接着放」，而不是从头重来一遍。
    // 只有显式传了 resumeMs（>=0）才写：默认 -1 时绝不能碰 m_pendingSeek，否则会把
    // restoreState() 设好的「启动续播位置」清成 0（否则重启后会从头播）。
    if (resumeMs >= 0) {
        m_pendingSeek = resumeMs;
        m_resumeSeekTries = 0;
        m_resumeSeekReady = false;
        // 校验式续播：先不起表，等媒体报告 LoadedMedia/BufferedMedia 再开始计数；
        // 否则在线流还在加载时 20×200ms 就耗尽了重试次数。
        // 注意默认 -1（普通切歌/启动续播）时不碰 m_pendingSeek，也不重置计数。
        m_resumeSeekTimer->stop();
    }
    // 断流前的有效位置不能跨歌沿用：新歌还没出声前 error 若到来，failedPos
    // 必须来自本歌而非上一首，否则换源续播会跳到一个毫不相关的位置。
    // 但同一首歌的换源续播（resumeMs >= 0）必须保留：新链若打不开/不可 seek，
    // 上一级换源已经清空了 position，下一级换源只能靠这个值把进度带过去，
    // 否则就是日志里「卡一下之后从头再播一遍」。
    if (resumeMs < 0)
        m_lastGoodPosition = 0;
    // 网易云等平台返回的播放直链常为 http://（如 http://m?.music.126.net/...）。
    // Android 9+ 默认禁止明文流量、桌面 Qt 部分环境也会拒绝 http 拉流，表现为
    // "Error transferring http://..."。与封面统一策略（MusicSource::mvCoverThumb）对齐，
    // 在此把 http 升 https，避免明文直链整批播放失败。
    QUrl play = url;
    if (play.scheme().compare(QLatin1String("http"), Qt::CaseInsensitive) == 0)
        play.setScheme(QStringLiteral("https"));
    ++m_playGen;
    m_headerRetry = false;
    m_advancing = false;
    m_ended = false;
    m_switching = false;
    if (m_switchTimer) m_switchTimer->stop();
    // 新源加载完成（LoadedMedia/BufferedMedia）前，忽略旧曲残留的结束信号
    m_suppressEnd = true;
    // 重置看门狗读数：本次源重新计起播超时与停滞
    m_lastPosition = -1;
    m_stallSince = 0;
    m_everPlayed = false;
    m_lastErrorMsg.clear();   // 新一次起播：上一次的错误去抖记录作废
    m_loadStarted = QDateTime::currentMSecsSinceEpoch();
    m_watchdog->start();
    m_headers = headers;
    m_currentUrl = play;
    // 平台的直链几乎都带防盗链：sources.json 里声明的 Referer/Cookie 必须随请求发出。
    // 原来只把 headers 存起来，播放器从来没用到，QQ/网易/酷狗的直链在非官方来源上会被 CDN 拒掉。
    QNetworkRequest req(play);
    for (auto it = headers.constBegin(); it != headers.constEnd(); ++it) {
        const QByteArray value = it.value().toString().toUtf8();
        if (!value.trimmed().isEmpty()) req.setRawHeader(it.key().toUtf8(), value);
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    // Qt 6 的 setSource 不接受 QNetworkRequest，也没有等价的自定义头入口。
    // 策略：先按地址直连（多数直链不需要头）；如果播放器报错，errorOccurred
    // 里会调用 fetchWithHeaders() 带 headers 下载到缓存后改播本地文件。
    Q_UNUSED(req);
    // 换源前先把旧流彻底停掉：setSource 是异步的，新源首帧就绪前部分后端仍在
    // 输出上一路音频，听感上就是「切歌了还在放老歌」。
    m_player->stop();
    m_player->setSource(play);
#else
    m_player->setMedia(QMediaContent(req));
#endif
    m_player->play();
    emit stateChanged();
}

void PlayerController::restartCurrent(qint64 resumeMs)
{
    if (m_currentUrl.isEmpty())
        return;
    // playUrl 会重置缓冲/看门狗/续播点并 stop+setSource，等价于强制重新拉流。
    // 注意必须在传参时先拷贝：playUrl 内部会给 m_currentUrl/m_headers 重新赋值。
    const QUrl url = m_currentUrl;
    const QVariantMap headers = m_headers;
    playUrl(url, headers, resumeMs);
}

void PlayerController::applyAudioOutputDevice()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    if (!m_audio)
        return;
    // 优先用系统当前默认设备；没有默认设备时退回列表第一个可用输出。
    QAudioDevice dev = QMediaDevices::defaultAudioOutput();
    if (dev.isNull()) {
        const QList<QAudioDevice> outs = QMediaDevices::audioOutputs();
        if (outs.isEmpty())
            return;
        dev = outs.first();
    }
    if (m_audio->device().id() == dev.id())
        return;
    qInfo("音频输出设备切换：%s -> %s",
          qPrintable(m_audio->device().description()), qPrintable(dev.description()));
    // 重设 device 让 FFmpeg/OpenSLES 后端释放旧 sink 并按新设备重建；
    // 播放流本身不重建，进度与缓冲都不受影响。
    m_audio->setDevice(dev);
#endif
}

void PlayerController::fetchWithHeaders()
{
    if (!m_currentUrl.isValid() || m_headers.isEmpty()) return;
    const quint64 gen = m_playGen;
    const QUrl url = m_currentUrl;
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                        + QStringLiteral("/playback");
    QDir().mkpath(dir);
    // 缓存目录只服务于「带防盗链头的直链」这一条兜底路径：只保留最近 20 首。
    // 原来用 static bool 只剪一次，但 Android 进程可以活好几天，持续使用会把它
    // 慢慢吃满（系统清理缓存前不一定会通知到我们）；改成最多每 10 分钟剪一次。
    static qint64 lastPruneAt = 0;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (nowMs - lastPruneAt > 10 * 60 * 1000) {
        lastPruneAt = nowMs;
        const QFileInfoList cached = QDir(dir).entryInfoList(
            QDir::Files | QDir::NoDotAndDotDot, QDir::Time);
        for (int i = 20; i < cached.size(); ++i)
            QFile::remove(cached.at(i).absoluteFilePath());
    }
    // 缓存键必须覆盖完整 URL（scheme+host+path+query）。防盗链直链普遍形如
    // https://host/stream?id=xxx&vkey=yyy —— 只取 path 的话所有歌曲同键，
    // 会命中同一个缓存文件，表现为「点 A 播放 B」。
    const QString key = QString::fromLatin1(
        QCryptographicHash::hash(url.toString(QUrl::FullyEncoded).toUtf8(),
                                 QCryptographicHash::Sha1).toHex());
    const QString path = dir + QLatin1Char('/') + key + QLatin1Char('.') + audioSuffixFor(url);

    auto startLocal = [this](const QString &p) {
        // 本地缓存就绪：重新起看门狗，按本地文件的起播/停滞重新计时
        m_lastPosition = -1;
        m_stallSince = 0;
        m_everPlayed = false;
        m_lastErrorMsg.clear();
        m_loadStarted = QDateTime::currentMSecsSinceEpoch();
        m_watchdog->start();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        m_player->setSource(QUrl::fromLocalFile(p));
#else
        m_player->setMedia(QMediaContent(QUrl::fromLocalFile(p)));
#endif
        m_player->play();
        emit stateChanged();
    };

    if (QFileInfo(path).size() > 0) {
        if (looksLikeAudioFile(path)) {
            startLocal(path);
            return;
        }
        // 历史遗留的坏缓存（如防盗链过期时的 200+HTML 错误页）删掉重下
        QFile::remove(path);
    }

    // 下载整首到缓存期间播放器处于 StoppedState：暂停看门狗，避免把「下载中」误判成
    // 起播超时；本地文件就绪后由 startLocal 重新起表。
    m_watchdog->stop();

    HttpClient::instance()->download(url, m_headers, path,
        [this, gen, startLocal, path](bool ok, const QString &error) {
            if (gen != m_playGen) return;          // 期间已经切歌
            if (!ok) {
                emit errorOccurred(QStringLiteral("播放失败：%1").arg(error));
                return;
            }
            // 防盗链过期时 CDN 常回 200 + HTML/JSON 错误页，size>0 但不是音频。
            // 不校验就会把错误页永久缓存，这首歌在清理缓存前永远播不出来。
            if (!looksLikeAudioFile(path)) {
                QFile::remove(path);
                emit errorOccurred(QStringLiteral("播放失败：取流被拒绝（链接已失效）"));
                return;
            }
            startLocal(path);
        }, 600000);
}

void PlayerController::togglePause()
{
    // 媒体键从 JNI 线程同步调入（AndroidMediaSession CmdPlay/CmdPause）：普通分支
    // 会直接 m_player->pause()/play()。函数入口统一排队回属主线程，消除跨线程
    // 操作 QMediaPlayer / QTimer 的数据竞争（原来只有 m_ended 分支做了转移）。
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, &PlayerController::togglePause, Qt::QueuedConnection);
        return;
    }
    if (!m_currentUrl.isValid()) {
        // 启动时恢复了「暂停」态（还没加载音频）：按下播放即开始解析，从上次位置继续
        if (m_currentIndex >= 0 && m_currentIndex < m_queue.size())
            emitRequest(m_currentIndex);
        return;
    }
    if (playing()) {
        m_player->pause();
        emit stateChanged();
        return;
    }
    // 切歌取链的空窗期：新地址马上就到。此时 m_currentUrl 还指着上一首，
    // 直接 play() 会把刚播完（或刚要切走）的那首从头再放一遍，随后新地址到达又打断它，
    // 听感/界面就是「播完一首又去播当前这首，然后报播放错误」。
    if (m_switching) {
        qInfo("忽略播放请求：正在切换音源（%s）", qUtf8Printable(current().title));
        return;
    }
    // 已经播到结尾：这里的「播放」应该是下一首。Android 后端 play() 会从 0 重放当前曲，
    // 单曲循环除外（那是用户明确要的原地重播）。
    if (m_ended && m_mode != 2) {
        // 媒体键是从 JNI 线程同步进来的（见 AndroidMediaSession 的说明），
        // 切歌要改队列、发一堆信号，必须回主线程做
        if (QThread::currentThread() != thread()) {
            qInfo("播完后收到播放请求（媒体键线程），排队切下一首");
            QMetaObject::invokeMethod(this, [this] { next(); }, Qt::QueuedConnection);
            return;
        }
        qInfo("播完后收到播放请求，按下一首处理：%s", qUtf8Printable(current().title));
        next();
        return;
    }
    m_player->play();
    m_ended = false;
    emit stateChanged();
}

void PlayerController::stop()
{
    // stop/beginSwitch 可能从 JNI 线程进来（媒体键 CmdStop、通知栏），也可能因
    // beginSwitch 在主线程被调；统一先排回属主线程，避免跨线程操作 m_player/QTimer。
    // 顺带作废 m_playGen：正在「带 headers 下载整首」的旧歌回调（gen == m_playGen）
    // 会因此被丢弃——否则切歌/停止后整首下载完成仍会 startLocal 把旧歌播出来
    //（审查 B-03：界面已切新歌却突然播出上一首的缓存文件）。
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, &PlayerController::stop, Qt::QueuedConnection);
        return;
    }
    ++m_playGen;
    m_watchdog->stop();
    m_lastPosition = -1;
    m_stallSince = 0;
    m_everPlayed = false;
    m_ended = false;
    m_switching = false;
    if (m_switchTimer) m_switchTimer->stop();
    m_player->stop();
    emit stateChanged();
}

void PlayerController::beginSwitch()
{
    stop();              // stop() 会清掉 m_switching，所以在它之后再置位
    m_switching = true;
    if (m_switchTimer) m_switchTimer->start();
}

void PlayerController::pauseWatchdog()
{
    // 换源解析期间没有新流在加载，看门狗的起播计时应当暂停：
    // 否则脚本逐源取链（每个可达 15s）会把「解析慢」误判成「加载超时」，
    // 在换源还没结束时先报一次播放失败（真机日志里出现过 16s 假超时）。
    // playUrl() 会重新拉起看门狗并按新源重置计时基准。
    m_watchdog->stop();
    m_lastPosition = -1;
    m_stallSince = 0;
}

// 这次「错误」是否其实已经播到结尾。在线流的 FFmpeg/Android 后端在 EOF 处
// 经常派发 errorOccurred（"Internal error" / "Failed to read"），若位置已到结尾附近
// 就不能当故障处理 —— 否则上层会把同一首歌重新取链再放一遍。
bool PlayerController::atTrackEnd() const
{
    if (m_ended) return true;
    // 只认播放器真实上报的总长。队列元数据时长来自平台接口，替代音源/跨平台匹配的
    // 真实音频长度与它常有几秒偏差；拿它判断「已播到结尾」会把还没播完的歌当成播完，
    // 直接跳下一首（「没播放完整就结束了」）。total==0 时保守返回 false，交给
    // EndOfMedia / 看门狗停滞判定，绝不跳过仍可能存在的音频。
    const qint64 total = m_player->duration();
    const qint64 pos = position();
    if (!m_everPlayed || total <= 0) return false;
    if (m_player->mediaStatus() == QMediaPlayer::EndOfMedia) return true;
    // 尾部余量收紧到 2s：只有真正落到结尾的 EOF 型错误才算播完；
    // 在线流在末尾报 "Internal error"/"Failed to read" 通常伴随 EndOfMedia 或 pos 已到 total。
    // 中间（包括最后几秒）的任何瞬时错误都交给上层「同链重连→重新取链→换源」自愈，
    // 而不是把还没播完的这首直接结束。原先 total/10 封顶 90s 会跳过大段尚未播放内容。
    // Qt5 的 qMin 模板要求两个实参类型完全一致：显式写成 qint64。
    const qint64 tail = qMin<qint64>(total, qint64(2000));
    return pos >= total - tail;
}

bool PlayerController::isStaleSwitchError() const
{
    // 换源后旧 error 迟到：setSource 是异步的，上一路流的 demuxer 在 stop() 后
    // 仍可能把 "Demuxing failed" 投递到新源名下。实测特征：
    //   - 距本次 playUrl 极短（<1000ms）
    //   - 位置还在 0、从未出过声（m_everPlayed=false）
    //   - 媒体状态不是 NoMedia/Invalid（后者是打不开的硬失败）
    //   - 错误文本是 demux 中断类，而非「打不开/5XX」类
    // 这种 error 若上报，上层会把刚换上的好源扣分+拉黑（日志里 fish_music 被误伤）。
    if (m_everPlayed || m_loadStarted <= 0) return false;
    if (QDateTime::currentMSecsSinceEpoch() - m_loadStarted >= 1000) return false;
    if (position() > 0) return false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    // 排除「明确打不开」的状态：真 5XX / 坏地址的 error 常伴 NoMedia(0) 或 InvalidMedia(8)。
    // 旧流 demux 迟到则处于缓冲类状态（实测 error 时状态 4 = BufferingMedia）。
    // 状态只是粗筛，最终以文本判据为准（见下）。
    const QMediaPlayer::MediaStatus st = m_player->mediaStatus();
    if (st == QMediaPlayer::NoMedia || st == QMediaPlayer::InvalidMedia) return false;
#else
    // Qt5 DirectShow 没有可靠的 mediaStatus 区分，退回纯文本判据（见下）。
#endif
    const QString msg = m_player->errorString();
    // 只保留「Demux」这一条有实测证据的旧流特征（换源后 3ms 到达的 "Demuxing failed"）。
    // 【刻意移除 "Failed to read" / "I/O error"】：这两条恰恰是坏链、过期直链、连接被重置
    // 等【真实首播失败】最常见的错误文本，且与旧流迟到在「<1s / pos=0 / 未出声」上特征完全
    // 重合。若继续吞掉，真实首播失败就收不到 errorOccurred → 不换源、不提示，只能等 15s
    // 看门狗兜底（若后端不进 StoppedState 甚至静默卡住）。宁可旧流迟到多报一次，
    // 也绝不能吞掉真实首播失败。
    return msg.contains(QStringLiteral("Demux"), Qt::CaseInsensitive);
}

void PlayerController::finishAsEnded()
{
    m_ended = true;
    if (m_mode == 2) {
        qInfo("结尾报错，按单曲循环原地重播：%s", qUtf8Printable(current().title));
        seek(0);
        m_player->play();
        m_ended = false;
        return;
    }
    if (m_advancing) return;
    m_advancing = true;
    qInfo("结尾报错，按播完处理，切下一首：%s（%lld/%lld）",
          qUtf8Printable(current().title), position(), duration());
    QTimer::singleShot(0, this, [this] {
        if (m_advancing) next();
    });
}

// 看门狗巡检：兜底 Android MediaPlayer 等后端丢失 EndOfMedia / errorOccurred 的情况。
// 不直接换源（换源策略在上层 AppController），只把「起播超时 / 末尾停住 / 中途卡死」
// 翻译成 errorOccurred 或一次下一首推进，与现有 EndOfMedia、进度兜底链路汇合。
void PlayerController::onWatchdog()
{
    if (m_currentUrl.isEmpty() || m_advancing) return;

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const auto state = m_player->playbackState();
#else
    const auto state = m_player->state();
#endif
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 pos = position();
    const qint64 total = duration();

    if (state == QMediaPlayer::StoppedState) {
        const bool explicitEnd = m_player->mediaStatus() == QMediaPlayer::EndOfMedia;
        // total<=3000 时 total-3000<=0，pos>=0 恒真会把停止当播完；只在总长确实 >3s 时按尾部判定
        const bool nearEnd = m_everPlayed && total > 3000 && pos >= total - 3000;
        if (m_everPlayed && (explicitEnd || nearEnd)) {
            // 只有明确 EOF 或确实位于尾部时，才把停止当作播完。
            // 曲中 StoppedState 是异常停止，直接 next 会无提示跳过剩余内容。
            if (m_mode == 2) {
                // 单曲循环：兜底路径与 EndOfMedia 分支语义一致——原地重播，
                // 否则 Android 在线流丢 EndOfMedia 时循环模式会被看门狗切走
                m_ended = false;
                seek(0);
                m_player->play();
                return;
            }
            m_advancing = true;
            m_ended = true;
            qInfo("看门狗：结束信号丢失，兜底下一首：%s（pos %lld / %lld，status %d）",
                  qUtf8Printable(current().title), pos, total, int(m_player->mediaStatus()));
            QTimer::singleShot(0, this, [this] { if (m_advancing) next(); });
        } else {
            // 未起播或曲中意外停止：交给既有加载/播放恢复链路，不把整首判成结束。
            const qint64 elapsed = m_loadStarted > 0 ? now - m_loadStarted : 0;
            if (elapsed >= 15000) {
                m_watchdog->stop();
                qWarning("看门狗：停止后未恢复（%lldms，pos %lld）：%s", elapsed, pos,
                         qUtf8Printable(current().title));
                emit errorOccurred(pos > 0 ? QStringLiteral("播放意外停止，正在尝试恢复")
                                           : QStringLiteral("加载超时，无法播放"));
            }
        }
        return;
    }

    // 暂停 / 缓冲中：不干预，等回到播放态再看位置
    if (state != QMediaPlayer::PlayingState) return;

    // 停滞阈值按媒体状态区分（Qt6）：
    //   BufferingMedia —— 网络慢、正在缓冲，位置本来就不前进，放宽到 20s 再判失败，
    //                     否则网速一抖就被当成断流去换源（日志里大量 10s 停滞由此而来）；
    //   StalledMedia   —— 后端已确认卡住，不会自己恢复，5s 即可进入自愈；
    //   其它           —— 维持原有 10s。
    int statusForLog = -1;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QMediaPlayer::MediaStatus status = m_player->mediaStatus();
    statusForLog = int(status);
    const qint64 stallLimit = status == QMediaPlayer::BufferingMedia ? 20000
                           : status == QMediaPlayer::StalledMedia   ? 5000
                                                                    : 10000;
#else
    const qint64 stallLimit = 10000;
#endif

    // 位置往前走：播放正常，清停滞记录
    if (pos > m_lastPosition) {
        m_lastPosition = pos;
        m_stallSince = 0;
        m_everPlayed = true;
        return;
    }

    if (m_stallSince == 0) {
        m_stallSince = now;
        // 刚记下停滞时刻，本 ticks 不做结束判定，下一步再看是否真的不动了
        return;
    }

    // 位置停滞：距结尾 3s 内视为播完，兜底切歌。
    // total<=3000 时 total-3000<=0，pos>=0 恒真会把还没播完的短歌切掉；只在总长 >3s 时判。
    //
    // 注意别停住就立刻切：桌面 FFmpeg 后端在最后一段音频还没放完时就把 position
    // 停在「总长 − 2~3 秒」不动，而且始终不派发 EndOfMedia（实测 41 次结束全靠这里
    // 兜底）。原来一停滞就 next()，等于每首歌都提前约 2 秒被掐掉尾巴，听感就是
    // 「没播完就跳了」。这里给 3 秒缓冲：真播完的话 EndOfMedia/停止态会先到，
    // 后端确实没有更多音频时也只是多等 3 秒，不会再少听尾音。
    if (total > 3000 && pos >= total - 3000) {
        if (m_mode == 2) {
            // 单曲循环：末尾停滞时原地重播，不推进队列
            m_ended = false;
            m_stallSince = 0;
            seek(0);
            m_player->play();
            return;
        }
        if (now - m_stallSince < 3000)
            return;
        m_advancing = true;
        m_ended = true;
        qInfo("看门狗：末尾停滞 %lldms，兜底下一首：%s（%lld/%lld）",
              now - m_stallSince, qUtf8Printable(current().title), pos, total);
        QTimer::singleShot(0, this, [this] { if (m_advancing) next(); });
        return;
    }
    // 替代音源的实际长度常短于平台元数据（VIP 替代/跨平台匹配到的音源时长不同），
    // 于是「已经放完」时 pos 可能永远到不了 total-3000，只会停在那里不动。
    // 停滞 4 秒且已在末尾 2%（至少 8 秒）以内，同样按播完处理 —— 否则要等 15 秒
    // 才判「播放中断」，再把这件已经播完的歌重新取链放一遍（听感上就是「播完又播当前这首」）。
    // 尾部阈值最多取总时长的一半：短音频（total<16s）时 qMax(8000,...) 会超过
    // total，-阈值成负数导致 pos>=负数 恒真，停顿 4s 就把还没播完的短歌切掉。
    const qint64 tailThreshold = qMin(total / 2, qMax<qint64>(8000, total / 50));
    if (total > 0 && pos >= total - tailThreshold) {
        if (now - m_stallSince >= 4000) {
            if (m_mode == 2) {
                // 单曲循环：与上面两处兜底同语义——已到末尾停滞即原地重播
                m_ended = false;
                m_stallSince = 0;
                seek(0);
                m_player->play();
                return;
            }
            m_advancing = true;
            m_ended = true;
            qInfo("看门狗：已到末尾停滞 %lldms，按播完切下一首：%s（%lld/%lld）",
                  now - m_stallSince, qUtf8Printable(current().title), pos, total);
            QTimer::singleShot(0, this, [this] { if (m_advancing) next(); });
        }
        return;
    }
    // 中途停滞超过 10s 仍不动：先交给上层做「原链接重连/同音源重新取链」自愈，
    // 前两级失败才会换源。原来直接 15s 就判失败并扣分，一次网络抖动就会把好源打下去。
    if (now - m_stallSince >= stallLimit) {
        m_watchdog->stop();
        qWarning("播放停滞 %lldms（状态 %d）：%s", now - m_stallSince, statusForLog,
                 qUtf8Printable(current().title));
        emit errorOccurred(QStringLiteral("播放中断，正在尝试恢复"));
    }
}

bool PlayerController::playing() const
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return m_player->playbackState() == QMediaPlayer::PlayingState;
#else
    return m_player->state() == QMediaPlayer::PlayingState;
#endif
}

qint64 PlayerController::position() const { return m_player->position(); }

qint64 PlayerController::duration() const
{
    const qint64 real = m_player->duration();
    if (real > 0)
        return real;
    // Windows 的 DirectShow 后端放 HTTP 流时经常报不出总长（实测界面显示
    // 01:05 / 00:00）：进度条、剩余时间、末行歌词的时长一起失效。队列里这首歌
    // 的元数据长度来自平台接口，够兜住界面。
    if (m_currentIndex >= 0 && m_currentIndex < m_queue.size()) {
        const qint64 meta = m_queue.at(m_currentIndex).duration;
        if (meta > 0)
            return meta;
    }
    return real;
}

void PlayerController::saveState()
{
    if (m_queue.isEmpty()) {
        // 空队列只需在「从非空变空」时清一次，避免每 5s 空写 4 项触发整份 ini 重写
        if (m_emptyStateSaved) return;
        Settings::set(QStringLiteral("resumeQueue"), QString());
        Settings::set(QStringLiteral("resumeIndex"), -1);
        Settings::set(QStringLiteral("resumePosition"), 0);
        Settings::set(QStringLiteral("resumePlaying"), false);
        m_emptyStateSaved = true;
        m_queueJsonDirty = true;   // 下次加入歌曲时必须重建队列 JSON
        return;
    }
    m_emptyStateSaved = false;
    // 队列内容未变时只更新位置/索引/播放态，不再每 5s 全量序列化上千首歌曲
    if (m_queueJsonDirty) {
        QJsonArray arr;
        for (const Song &s : m_queue)
            arr.append(songToJson(s));
        Settings::set(QStringLiteral("resumeQueue"),
                      QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
        m_queueJsonDirty = false;
    }
    // 恢复位置还没真正应用（媒体未加载完成）前，保留待跳转点，别被 0 覆盖掉
    const qint64 pos = m_pendingSeek > 0 ? m_pendingSeek : position();
    // 暂停/停止时位置不动：5s 快照与上次完全一致就跳过，别让 settings.ini
    // （含整份队列 JSON）在后台被无意义地整文件重写。播放中位置每 tick 都变，照常写。
    static int sLastIndex = -2;
    static qint64 sLastPos = -2;
    static bool sLastPlaying = false;
    const bool isPlaying = playing();
    if (!m_queueJsonDirty && m_currentIndex == sLastIndex && pos == sLastPos
        && isPlaying == sLastPlaying)
        return;
    sLastIndex = m_currentIndex;
    sLastPos = pos;
    sLastPlaying = isPlaying;
    Settings::set(QStringLiteral("resumeIndex"), m_currentIndex);
    Settings::set(QStringLiteral("resumePosition"), pos);
    Settings::set(QStringLiteral("resumePlaying"), isPlaying);
}

// 修复历史坏数据：Qt5 构建曾把 Qt6 写的裸 UTF-8 ini 按 Latin-1 读花再存回，
// resumeQueue 里的标题/歌手已变成 Latin-1 化的乱码（层数 = 经过的 Qt5 会话数）。
// 修复 = 把这种「Latin-1 字符串」重新按 UTF-8 解码，最多 4 轮（乱码每多经过
// 一次旧 Qt5 会话加深一层，4 轮足够兜住历史会话）。仅当整段内容每个字符
// ≤ 0xFF、字节序列是合法 UTF-8（往返无损）时才修——正常中文（> 0xFF）和
// 真实拉丁文（如 é 的 Latin-1 字节不是合法 UTF-8）都会在此止步，零误伤。
static bool unmojibake(QString &text)
{
    bool changed = false;
    for (int round = 0; round < 4; ++round) {
        QByteArray bytes(int(text.size()), Qt::Uninitialized);
        bool latin1 = true;
        for (int i = 0; i < text.size(); ++i) {
            const ushort u = text.at(i).unicode();
            if (u > 0xFF) { latin1 = false; break; }
            bytes[i] = char(u);
        }
        if (!latin1) break;
        const QString decoded = QString::fromUtf8(bytes);
        if (decoded == text) break;            // 纯 ASCII 或已修干净
        if (decoded.toUtf8() != bytes) break;  // 不是合法 UTF-8，不能修
        text = decoded;
        changed = true;
    }
    return changed;
}

void PlayerController::restoreState()
{
    const QString raw = Settings::string(QStringLiteral("resumeQueue"));
    QString json = raw;
    if (!json.isEmpty() && unmojibake(json)) {
        // 损坏历史数据自愈：立即写回修好的文本（不动 index/position/playing）
        const QJsonDocument probe = QJsonDocument::fromJson(json.toUtf8());
        if (probe.isArray())
            Settings::set(QStringLiteral("resumeQueue"), json);
        else
            json = raw;   // 转码后反而不成 JSON：放弃修复，按原文解析
    }
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isArray())
        return;
    QVector<Song> restored;
    for (const QJsonValue &v : doc.array())
        if (v.isObject())
            restored.append(songFromJson(v.toObject()));
    if (restored.isEmpty())
        return;

    m_queue = restored;
    const int idx = Settings::integer(QStringLiteral("resumeIndex"), 0);
    m_currentIndex = qBound(-1, idx, m_queue.size() - 1);
    m_pendingSeek = static_cast<qint64>(Settings::integer(QStringLiteral("resumePosition"), 0));
    m_resumeSeekTries = 0;   // 启动续播也要走校验式 seek，计数从头
    m_resumeSeekReady = false;   // 等媒体 Loaded/Buffered 后才开始计时
    m_lastGoodPosition = 0;
    const bool wasPlaying = Settings::boolean(QStringLiteral("resumePlaying"), false);

    // 先让队列/播放条立即显示上次的播放列表与曲目（此时 pendingSeek 已就位，
    // 上面 saveState 不会被 0 覆盖）
    emit queueChanged();
    emit mediaChanged();
    if (wasPlaying && m_currentIndex >= 0) {
        // 上次正在播 → 自动续播；具体位置在媒体加载完成后由 m_pendingSeek 应用
        emitRequest(m_currentIndex);
    }
}

void PlayerController::seek(qint64 ms)
{
    // JNI 线程（车机 CmdSeek / 通知栏进度条）也会直调：与主线程竞态 m_pendingSeek、
    // m_resumeSeekTimer 与 m_player，统一排队回属主线程执行。
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this, ms] { seek(ms); }, Qt::QueuedConnection);
        return;
    }
    if (ms < 0) ms = 0;
    // 用户主动拖动进度/歌词跳转：取消尚未完成的断点续播，避免两条 setPosition
    // 互相打架（定时器下一拍又把位置拽回续播目标）。
    if (m_pendingSeek > 0) {
        m_pendingSeek = 0;
        m_resumeSeekReady = false;
        m_resumeSeekTimer->stop();
    }
    // 往回拖过结尾：这首重新算「没播完」，之后再按播放是继续播而不是跳下一首
    const qint64 total = duration();
    if (total <= 0 || ms < total - 2000) {
        m_ended = false;
        m_stallSince = 0;
        m_lastPosition = ms;
    }
    m_player->setPosition(ms);
    m_lastGoodPosition = ms;
    updateLyric(ms);
}

void PlayerController::setVolume(int value)
{
    m_volume = qBound(0, value, 100);
    applyVolume();
    Settings::set(QStringLiteral("volume"), m_volume);
    emit volumeChanged();
}

// 实际输出音量 = 用户档位 × duck 系数。压低音量（导航播报等场景）独立于用户
// 档位：duck 期间用户拖滑条仍正常改 m_volume，焦点恢复后无缝回到原音量。
void PlayerController::applyVolume()
{
    const qreal eff = qreal(m_volume) / 100.0 * (m_ducked ? 0.3 : 1.0);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    if (m_audio) m_audio->setVolume(eff);
#else
    m_player->setVolume(int(eff * 100.0 + 0.5));
#endif
}

void PlayerController::setDucked(bool on)
{
    if (m_ducked == on)
        return;
    m_ducked = on;
    applyVolume();
    emit duckedChanged();
}

// 静音必须回到「静音前的档位」。以前界面各写一个常数（常驻栏 62、播放页 60），
// 既会覆盖用户调好的音量，两个入口还会跳出不同的结果。
void PlayerController::toggleMute()
{
    if (m_volume > 0) {
        m_volumeBeforeMute = m_volume;
        setVolume(0);
        return;
    }
    setVolume(m_volumeBeforeMute > 0 ? m_volumeBeforeMute : 80);
}

Song PlayerController::current() const
{
    if (m_currentIndex >= 0 && m_currentIndex < m_queue.size()) return m_queue.at(m_currentIndex);
    return Song();
}

void PlayerController::setCurrentCover(const QString &cover)
{
    if (cover.isEmpty() || m_currentIndex < 0 || m_currentIndex >= m_queue.size()) return;
    if (m_queue[m_currentIndex].cover == cover) return;
    m_queue[m_currentIndex].cover = cover;
    m_queueJsonDirty = true;   // 队列元素原地改了 cover，落盘缓存需重建（不发 queueChanged 以免模型重置）
    // 只刷新当前歌曲的展示数据。原来这里还发 queueChanged，会让整个队列模型
    // beginResetModel：队列滚动位置回到顶部、所有行重放入场动画。
    // 队列模型里的封面由 AppController 用 setCover() 做行级 dataChanged。
    emit mediaChanged();
}

void PlayerController::setQueue(const QVector<Song> &songs, int index,
                                const QString &context)
{
    m_queue = songs;
    // 漫游上下文打在每首歌上：后续 addQueue 混入的歌（默认无标记 → 单曲）也各带各的来源。
    if (!context.isEmpty()) {
        for (Song &s : m_queue) s.extra.insert(QStringLiteral("__roamContext"), context);
    }
    m_currentIndex = qBound(-1, index, m_queue.size() - 1);
    // 换了整个上下文（新歌单/新搜索），旧播放路径对新队列没有意义
    m_backHistory.clear();
    m_pendingSeek = 0;   // 用户显式换歌/开新列表，不再套用续播位置
    m_resumeSeekReady = false;
    m_resumeSeekTimer->stop();
    m_advancing = false;
    m_suppressEnd = false;
    emit queueChanged();
    emit mediaChanged();
}

void PlayerController::addQueue(const QVector<Song> &songs)
{
    m_queue.append(songs);
    emit queueChanged();
}

void PlayerController::removeQueue(int index)
{
    if (index < 0 || index >= m_queue.size()) return;
    const bool wasCurrent = (index == m_currentIndex);
    m_queue.removeAt(index);

    if (m_queue.isEmpty()) {
        // 清空后必须同时停掉音频，否则会出现「队列空了/播放栏空白但还在响」
        m_currentIndex = -1;
        m_currentUrl = QUrl();
        m_headers.clear();
        m_player->stop();
        emit queueChanged();
        emit mediaChanged();
        emit stateChanged();
        return;
    }

    if (wasCurrent) {
        // 删掉正在播的歌：顺位接上下一首（删的是最后一首则停下并播剩的最后一首），
        // 避免 currentIndex 指向新歌、音频还停在已被删除的那首上。
        m_currentIndex = qMin(index, m_queue.size() - 1);
        emit queueChanged();
        emit mediaChanged();
        emitRequest(m_currentIndex);
        return;
    }

    if (m_currentIndex > index) --m_currentIndex;
    // 回退路径里的位置随队列前移；被删的那首直接从路径里剔除
    for (int i = m_backHistory.size() - 1; i >= 0; --i) {
        if (m_backHistory.at(i) == index) m_backHistory.remove(i);
        else if (m_backHistory.at(i) > index) --m_backHistory[i];
    }
    emit queueChanged();
}

void PlayerController::clearQueue()
{
    // 清队列必须同时作废播放代次：初始取链/整首下载在途时清空队列，
    // 迟到的回调（gen 仍匹配）会 startLocal 让「空队列」重新出声（审查 B-03/B-04）。
    ++m_playGen;
    m_queue.clear();
    m_currentIndex = -1;
    m_backHistory.clear();
    m_currentUrl = QUrl();
    m_headers.clear();
    m_player->stop();
    emit queueChanged();
    emit mediaChanged();
    emit stateChanged();
}

void PlayerController::setCurrentIndex(int index)
{
    if (index < 0 || index >= m_queue.size()) return;
    pushBackHistory(m_currentIndex);
    m_currentIndex = index;
    m_pendingSeek = 0;
    m_resumeSeekReady = false;
    m_resumeSeekTimer->stop();
    m_advancing = false;
    m_suppressEnd = false;
    m_ended = false;
    m_switching = false;
    emit mediaChanged();
    emitRequest(index);
}

void PlayerController::emitRequest(int index)
{
    if (index < 0 || index >= m_queue.size()) return;
    emit requestPlay(m_queue.at(index));
}

void PlayerController::next()
{
    // 媒体键（JNI 线程）也会走到这里：切歌要改队列并发一串信号，必须回主线程
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this] { next(); }, Qt::QueuedConnection);
        return;
    }
    advance(true);
}

void PlayerController::playNextInQueue()
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this] { playNextInQueue(); }, Qt::QueuedConnection);
        return;
    }
    advance(false);
}

// allowRecommend=true（用户点下一首 / 播完自动切歌）时：
//   1) 汽水漫游开启且当前是汽水果 → 交给 AppController 按当前歌取推荐（不限队列位置）；
//   2) 顺序播放走到队列末尾 → 也交给 AppController 取推荐续上。
// allowRecommend=false 只用于「推荐已经插好，继续推进」和「推荐失败后的兜底」，
// 避免同一次切歌反复请求推荐。
void PlayerController::advance(bool allowRecommend)
{
    if (m_queue.isEmpty()) return;
    m_advancing = false;   // 本次推进开始；排队回调看到 false 就不会重复切歌
    m_ended = false;       // 换歌后这首的「已播完」状态作废

    const Song cur = current();
    // 漫游模式：非歌单上下文（搜索/单曲/推荐）且队列已播到最后一首时，
    // 交给 AppController 按当前歌取推荐续播；歌单上下文始终按队列播完。
    // 「队列尾部才触发」避免每首插 10 首导致队列无限膨胀，也保证手动点
    // 下一首时队列里还有歌就正常切歌。单曲循环由 EndOfMedia 原地重播，不走这里。
    if (allowRecommend && Settings::boolean(QStringLiteral("roamMode"), false)
        && cur.extra.value(QStringLiteral("__roamContext")).toString()
               != QLatin1String("playlist")
        && m_currentIndex + 1 >= m_queue.size()) {
        emit recommendationNeeded();
        return;
    }
    // 汽水官方 App 的行为：播完一首就按这首一直推荐下去（歌单/电台都不停）。
    // 只要当前是汽水果就交给 AppController 取推荐，不再要求走到队列尾，
    // 也不看播放模式：官方歌单往往只有几首，随机/列表循环按队列取歌会永远
    // 在原地打转、一辈子触发不了队尾的漫游。非 allowRecommend 的推进
    // （推荐插好后的续推、失败兜底）不触发，避免同一次切歌反复请求。
    if (allowRecommend && cur.source == QLatin1String("qishui") && !cur.sourceId.isEmpty()
        && Settings::boolean(QStringLiteral("qishuiRoam"), true)) {
        emit recommendationNeeded();
        return;
    }
    if (allowRecommend && cur.source == QLatin1String("qishui"))
        qInfo("汽水果未漫游：sourceId=%s qishuiRoam=%d",
              qUtf8Printable(cur.sourceId),
              int(Settings::boolean(QStringLiteral("qishuiRoam"), true)));

    int nextIndex = m_currentIndex;
    switch (m_mode) {
    case 2:  // 单曲循环：用户主动点下一首仍然切歌，循环由 EndOfMedia 处理
        nextIndex = (m_currentIndex + 1) % m_queue.size();
        break;
    case 3:  // 随机
        nextIndex = QRandomGenerator::global()->bounded(m_queue.size());
        // 随机不应抽到自己：否则等于把当前歌重新解析一遍
        if (m_queue.size() > 1) {
            for (int guard = 0; nextIndex == m_currentIndex && guard < 8; ++guard)
                nextIndex = QRandomGenerator::global()->bounded(m_queue.size());
            if (nextIndex == m_currentIndex)
                nextIndex = (m_currentIndex + 1) % m_queue.size();
        }
        break;
    case 0:  // 顺序播放
        if (m_currentIndex + 1 >= m_queue.size()) {
            // 队列播完：先问上层要一首推荐续上，取不到再停
            if (allowRecommend) {
                emit recommendationNeeded();
                return;
            }
            stop();
            return;
        }
        nextIndex = m_currentIndex + 1;
        break;
    default: // 列表循环
        nextIndex = (m_currentIndex + 1) % m_queue.size();
        break;
    }
    pushBackHistory(m_currentIndex);
    m_currentIndex = nextIndex;
    m_pendingSeek = 0;
    m_resumeSeekReady = false;
    m_resumeSeekTimer->stop();
    qInfo("切到下一首：index %d / %d「%s」", nextIndex, int(m_queue.size()),
          qUtf8Printable(m_queue.at(nextIndex).title));
    emit mediaChanged();
    emitRequest(nextIndex);
}

void PlayerController::pushBackHistory(int index)
{
    if (index < 0) return;
    if (!m_backHistory.isEmpty() && m_backHistory.last() == index) return;
    if (m_backHistory.size() >= 100) m_backHistory.removeFirst();
    m_backHistory.append(index);
}

void PlayerController::insertAfterCurrent(const QVector<Song> &songs)
{
    if (songs.isEmpty()) return;
    const int at = m_currentIndex < 0
            ? m_queue.size() : qMin(m_currentIndex + 1, m_queue.size());
    for (int i = 0; i < songs.size(); ++i) m_queue.insert(at + i, songs.at(i));
    emit queueChanged();
}

void PlayerController::previous()
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this] { previous(); }, Qt::QueuedConnection);
        return;
    }
    if (m_queue.isEmpty()) return;
    m_advancing = false;
    m_ended = false;
    // 「上一首」优先按真实播放路径回退：随机/漫游切歌后，相邻 index 不是
    // 播放过的上一首。栈在每次切歌（advance/手动点播）时压入旧 index，
    // 这里弹栈回退；弹出的歌不再压回去——连按上一首就是一路往回走。
    while (!m_backHistory.isEmpty()) {
        const int prev = m_backHistory.takeLast();
        if (prev < 0 || prev >= m_queue.size()) {
            // 队列被增删过、栈里的位置已失真：整条路径作废，走相邻回退
            m_backHistory.clear();
            break;
        }
        if (prev == m_currentIndex) continue;   // 去重后仍可能碰到当前歌，继续往前弹
        m_currentIndex = prev;
        m_pendingSeek = 0;
        m_resumeSeekReady = false;
        m_resumeSeekTimer->stop();
        qInfo("上一首（按播放路径）：index %d / %d「%s」", prev, int(m_queue.size()),
              qUtf8Printable(m_queue.at(prev).title));
        emit mediaChanged();
        emitRequest(prev);
        return;
    }
    // 上一首就是上一首：不再走「已播 5 秒就先重头播本曲」的行业惯例。
    // 那样第一次点击只是 restart、第二次才真换歌，真机上会被当成按钮失灵。
    int prev = m_currentIndex - 1;
    if (prev < 0) {
        if (m_mode == 0) {
            // 顺序播放已在队首：没有上一首，保持现状（也不重头播当前这首）
            qInfo("上一首：已在队首，忽略");
            return;
        }
        prev = m_queue.size() - 1;
    }
    if (prev == m_currentIndex) return;
    m_currentIndex = prev;
    m_pendingSeek = 0;
    m_resumeSeekReady = false;
    m_resumeSeekTimer->stop();
    qInfo("切到上一首：index %d / %d「%s」", prev, int(m_queue.size()),
          qUtf8Printable(m_queue.at(prev).title));
    emit mediaChanged();
    emitRequest(prev);
}

void PlayerController::setMode(int mode)
{
    m_mode = qBound(0, mode, 3);
    Settings::set(QStringLiteral("playMode"), m_mode);
    emit stateChanged();
}

void PlayerController::cycleMode() { setMode((m_mode + 1) % 4); }

QString PlayerController::modeName() const
{
    switch (m_mode) {
    case 0: return QStringLiteral("顺序播放");
    case 1: return QStringLiteral("列表循环");
    case 2: return QStringLiteral("单曲循环");
    case 3: return QStringLiteral("随机播放");
    }
    return QStringLiteral("列表循环");
}

void PlayerController::setLyrics(const QString &lrc, const QString &trans)
{
    m_lyrics = parseLrc(lrc);
    // 翻译轨按时间戳对齐到原文行：两边都升序，双指针就近合并（差 ≤1.2s 才认），
    // 平台翻译轨偶尔会多/少几行（纯音乐段落），对不上的行直接丢弃。
    if (!trans.trimmed().isEmpty() && !m_lyrics.isEmpty()) {
        const QVector<LyricLine> tl = parseLrc(trans);
        int j = 0;
        int merged = 0;
        for (int i = 0; i < m_lyrics.size() && j < tl.size(); ++i) {
            // 丢弃远早于当前原文行的翻译行（原文开头的 Credit 行没有翻译，
            // 不能因为「这行没对上」就消耗掉后面的翻译行，否则整体错位）。
            while (j < tl.size() && tl.at(j).time + 1200 < m_lyrics.at(i).time) ++j;
            if (j >= tl.size()) break;
            const qint64 diff = qAbs(tl.at(j).time - m_lyrics.at(i).time);
            if (diff <= 1200) { m_lyrics[i].trans = tl.at(j).text; ++merged; ++j; }
            // diff 过大时不消耗 j：tl[j] 可能对应后面的原文行
        }
        qWarning().noquote() << "[lyrics] setLyrics: lrc=" << lrc.size()
                             << "trans=" << trans.size()
                             << "tl=" << tl.size() << "merged=" << merged;
    }
    m_lyricsText.clear();
    m_lyricLines.clear();
    m_lyricTransLines.clear();
    if (m_lyrics.isEmpty()) {
        // 有些音源返回的是无时间轴的纯文本歌词，parseLrc 会返回空，
        // 原来会把整段文本丢掉，界面就一直显示「暂无歌词」。
        static const QRegularExpression metaTag(QStringLiteral("\\[[^\\]]*\\]"));
        const QStringList rawLines = lrc.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (QString line : rawLines) {
            line.remove(QLatin1Char('\r'));
            line.remove(metaTag);
            line = line.trimmed();
            if (line.isEmpty()) continue;
            // 第二道防线：脚本/自定义音源可能绕过上游校验把 HTML 错误页塞进来，
            // 这里逐行过滤标签行，避免「乱码」出现在歌词列表里。
            if (line.startsWith(QLatin1Char('<')) || line.contains(QLatin1String("<!doctype"))
                || line.contains(QLatin1String("<html")) || line.contains(QLatin1String("<script")))
                continue;
            if (line == QLatin1String("暂无歌词") || line == QLatin1String("null")) continue;
            m_lyricLines << line;
            m_lyricTransLines << QString();
            m_lyricsText += line + QLatin1Char('\n');
        }
    } else {
        for (const LyricLine &l : m_lyrics) {
            m_lyricLines << l.text;
            m_lyricTransLines << l.trans;
            m_lyricsText += l.text + QLatin1Char('\n');
        }
    }
    m_lyricIndex = -1;
    // 预生成时间轴：QML 的 `app.lyricTimes` 绑定会在每次 lyricsChanged 时读取，
    // 这里一次建好，避免每次换行都重新遍历整份歌词。
    m_lyricTimes.clear();
    m_lyricTimes.reserve(m_lyrics.size());
    for (const LyricLine &l : m_lyrics)
        m_lyricTimes.append(static_cast<long long>(l.time));
    emit lyricsChanged();
}

QString PlayerController::currentLyricLine() const
{
    if (m_lyricIndex >= 0 && m_lyricIndex < m_lyrics.size()) return m_lyrics.at(m_lyricIndex).text;
    if (m_lyrics.isEmpty()) return QStringLiteral("暂无歌词");
    return QString();
}

QVariantList PlayerController::lyricTimes() const
{
    // 无时间轴歌词时为空表，界面据此决定要不要做逐行扫光。
    return m_lyricTimes;
}

void PlayerController::updateLyric(qint64 pos)
{
    if (m_lyrics.isEmpty()) return;
    // 绝大多数 positionChanged 落在当前行内部：命中就免掉一次整表线性扫描
    if (m_lyricIndex >= 0 && m_lyricIndex < m_lyrics.size()) {
        const qint64 start = m_lyrics.at(m_lyricIndex).time;
        const qint64 end = (m_lyricIndex + 1 < m_lyrics.size())
                               ? m_lyrics.at(m_lyricIndex + 1).time
                               : std::numeric_limits<qint64>::max();
        if (pos >= start && pos < end) return;
    }
    // m_lyrics 按时间升序：二分找最后一个 time <= pos 的行。
    // 原来是每次换行都从头线性扫描，长歌词（200+ 行）在拖动进度时会有可感开销。
    int idx = -1;
    int lo = 0;
    int hi = m_lyrics.size() - 1;
    while (lo <= hi) {
        const int mid = lo + (hi - lo) / 2;
        if (m_lyrics.at(mid).time <= pos) {
            idx = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if (idx != m_lyricIndex) {
        m_lyricIndex = idx;
        emit lyricsChanged();
    }
}

} // namespace Furui
