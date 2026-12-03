#include "OfflineCache.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <memory>

#include "HttpClient.h"
#include "Library.h"
#include "Logger.h"
#include "PlayerController.h"
#include "Settings.h"
#include "SourceManager.h"

namespace Furui {

namespace {

const char *kIndexName = "index.json";
const int kMaxQueue = 1000;              // 一次最多排 1000 首，再多也没意义（收藏歌单极少到这个量级）
const int kStepTimeoutMs = 5 * 60 * 1000; // 单步（取链/下载/取词）超时，防止回调丢失把队列卡死
const int kMaxConsecutiveFailures = 5;   // 连续失败到阈值就停：多半是没网/被风控，继续打只会更糟

} // namespace

OfflineCache *OfflineCache::instance()
{
    static OfflineCache *c = new OfflineCache();
    return c;
}

OfflineCache::OfflineCache(QObject *parent)
    : QObject(parent)
{
    m_saveTimer = new QTimer(this);
    m_saveTimer->setSingleShot(true);
    m_saveTimer->setInterval(1500);
    connect(m_saveTimer, &QTimer::timeout, this, &OfflineCache::saveIndexNow);
    loadIndex();
}

QString OfflineCache::rootDir()
{
    static QString dir;
    if (dir.isEmpty()) {
        QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        if (base.isEmpty()) base = Settings::dataDir() + QStringLiteral("/cache");
        dir = base + QStringLiteral("/offline");
    }
    // 目录可能被系统「清除缓存」或用户手动删掉，每次取都保证存在
    QDir().mkpath(dir + QStringLiteral("/audio"));
    QDir().mkpath(dir + QStringLiteral("/lyrics"));
    return dir;
}

bool OfflineCache::enabled()
{
    // 默认开：收藏歌单通常只有几十首，缓存一次之后切歌/重播都不用等首包
    return Settings::boolean(QStringLiteral("offlineCache"), true);
}

qint64 OfflineCache::limitBytes()
{
    int mb = Settings::integer(QStringLiteral("offlineCacheLimitMB"), 2048);
    if (mb < 128) mb = 128;
    return static_cast<qint64>(mb) * 1024 * 1024;
}

QString OfflineCache::uidOf(const Song &song)
{
    if (!song.uid.isEmpty()) return song.uid;
    if (song.source.isEmpty() || song.sourceId.isEmpty()) return QString();
    return song.source + QLatin1Char(':') + song.sourceId;
}

QString OfflineCache::humanBytes(qint64 bytes)
{
    if (bytes >= 1024LL * 1024 * 1024)
        return QStringLiteral("%1 GB").arg(QString::number(double(bytes) / (1024.0 * 1024 * 1024), 'f', 2));
    if (bytes >= 1024LL * 1024)
        return QStringLiteral("%1 MB").arg(QString::number(double(bytes) / (1024.0 * 1024), 'f', 1));
    if (bytes >= 1024)
        return QStringLiteral("%1 KB").arg(bytes / 1024);
    return QStringLiteral("%1 B").arg(bytes);
}

// 缓存键：可读部分 + uid 的 SHA1 前 8 位。
// 只用可读部分不行（脚本音源的 uid 可能超长/含路径分隔符），只用哈希又不好排查；
// 两者拼起来既能一眼看出是哪首歌，也不会有碰撞与非法字符。
QString OfflineCache::keyOf(const QString &uid) const
{
    QString safe;
    safe.reserve(qMin(uid.size(), 64));
    for (int i = 0; i < uid.size() && safe.size() < 64; ++i) {
        const QChar c = uid.at(i);
        const bool ok = (c >= QLatin1Char('a') && c <= QLatin1Char('z'))
                     || (c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
                     || (c >= QLatin1Char('0') && c <= QLatin1Char('9'))
                     || c == QLatin1Char('-');
        safe.append(ok ? c : QLatin1Char('_'));
    }
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(uid.toUtf8(), QCryptographicHash::Sha1).toHex().left(8));
    return safe + QLatin1Char('_') + hash;
}

QString OfflineCache::audioFilePath(const QString &uid, const QString &ext) const
{
    return rootDir() + QStringLiteral("/audio/") + keyOf(uid) + QLatin1Char('.')
           + (ext.isEmpty() ? QStringLiteral("mp3") : ext);
}

QString OfflineCache::lyricFilePath(const QString &uid, bool translate) const
{
    return rootDir() + QStringLiteral("/lyrics/") + keyOf(uid)
           + (translate ? QStringLiteral(".t.lrc") : QStringLiteral(".lrc"));
}

void OfflineCache::loadIndex()
{
    QFile f(rootDir() + QLatin1Char('/') + QLatin1String(kIndexName));
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    const QJsonObject entries = root.value(QStringLiteral("entries")).toObject();
    for (const QJsonValue &v : root.value(QStringLiteral("evicted")).toArray())
        m_evicted.insert(v.toString());
    const QDir base(rootDir());
    qint64 bytes = 0;
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        const QJsonObject o = it.value().toObject();
        Entry e;
        const QString relFile = o.value(QStringLiteral("file")).toString();
        if (!relFile.isEmpty()) {
            const QString abs = base.absoluteFilePath(relFile);
            const QFileInfo fi(abs);
            // 文件被系统清理/用户删掉：条目直接丢弃，别让播放路径一直命中空文件
            if (!fi.exists() || fi.size() <= 0) continue;
            e.file = abs;
            e.size = fi.size();
            bytes += e.size;
        }
        e.ext = o.value(QStringLiteral("ext")).toString();
        e.at = static_cast<qint64>(o.value(QStringLiteral("at")).toDouble());
        e.title = o.value(QStringLiteral("title")).toString();
        e.artist = o.value(QStringLiteral("artist")).toString();
        e.source = o.value(QStringLiteral("source")).toString();
        e.lrc = o.value(QStringLiteral("lrc")).toBool();
        e.trans = o.value(QStringLiteral("trans")).toBool();
        e.lrcMiss = o.value(QStringLiteral("lrcMiss")).toBool();
        // 歌词文件也可能被单独删掉：标了有词但文件不在，就当没有，下次同步会补
        if (e.lrc && !QFileInfo::exists(lyricFilePath(it.key(), false))) e.lrc = false;
        if (e.trans && !QFileInfo::exists(lyricFilePath(it.key(), true))) e.trans = false;
        if (e.file.isEmpty() && !e.lrc) continue;
        m_entries.insert(it.key(), e);
    }
    m_bytes = bytes;
}

void OfflineCache::scheduleSave()
{
    if (!m_saveTimer->isActive()) m_saveTimer->start();
}

void OfflineCache::saveIndexNow()
{
    QJsonObject entries;
    const QDir base(rootDir());
    for (auto it = m_entries.constBegin(); it != m_entries.constEnd(); ++it) {
        const Entry &e = it.value();
        QJsonObject o;
        if (!e.file.isEmpty()) {
            // 存相对路径：Android 重装/数据目录整体迁移后索引仍然有效
            o.insert(QStringLiteral("file"), base.relativeFilePath(e.file));
            o.insert(QStringLiteral("ext"), e.ext);
        }
        o.insert(QStringLiteral("size"), static_cast<double>(e.size));
        o.insert(QStringLiteral("at"), static_cast<double>(e.at));
        o.insert(QStringLiteral("title"), e.title);
        o.insert(QStringLiteral("artist"), e.artist);
        o.insert(QStringLiteral("source"), e.source);
        o.insert(QStringLiteral("lrc"), e.lrc);
        o.insert(QStringLiteral("trans"), e.trans);
        if (e.lrcMiss) o.insert(QStringLiteral("lrcMiss"), true);
        entries.insert(it.key(), o);
    }
    QJsonArray evicted;
    for (const QString &uid : m_evicted) evicted.append(uid);
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("entries"), entries);
    root.insert(QStringLiteral("evicted"), evicted);
    QSaveFile f(rootDir() + QLatin1Char('/') + QLatin1String(kIndexName));
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    f.commit();
}

bool OfflineCache::writeLyric(const QString &uid, const QString &lrc, const QString &trans)
{
    if (uid.isEmpty() || !isLyricsUsable(lrc)) return false;
    QFile f(lyricFilePath(uid, false));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(lrc.toUtf8());
    f.close();
    bool hasTrans = false;
    if (!trans.trimmed().isEmpty()) {
        QFile tf(lyricFilePath(uid, true));
        if (tf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            tf.write(trans.toUtf8());
            tf.close();
            hasTrans = true;
        }
    }
    Entry e = m_entries.value(uid);
    e.lrc = true;
    e.trans = hasTrans;
    e.lrcMiss = false;
    m_entries.insert(uid, e);
    scheduleSave();
    return true;
}

void OfflineCache::putLyrics(const QString &uid, const QString &lrc, const QString &trans)
{
    if (uid.isEmpty() || !isLyricsUsable(lrc)) return;
    // 只给已经在缓存索引里的歌补词：没在索引里说明它不属于收藏歌单，
    // 不该把任意播放过的歌都塞进收藏歌单的缓存目录
    const auto it = m_entries.constFind(uid);
    if (it == m_entries.constEnd()) return;
    if (it->lrc && (!it->trans || trans.trimmed().isEmpty())) return;   // 已有，不重复写盘
    writeLyric(uid, lrc, trans);
    emit statsChanged();
}

bool OfflineCache::lyrics(const QString &uid, QString *lrc, QString *trans)
{
    if (uid.isEmpty()) return false;
    const auto it = m_entries.constFind(uid);
    if (it == m_entries.constEnd() || !it->lrc) return false;
    QFile f(lyricFilePath(uid, false));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QString text = QString::fromUtf8(f.readAll());
    f.close();
    if (!isLyricsUsable(text)) return false;
    if (lrc) *lrc = text;
    if (trans) {
        trans->clear();
        if (it->trans) {
            QFile tf(lyricFilePath(uid, true));
            if (tf.open(QIODevice::ReadOnly)) {
                (*trans) = QString::fromUtf8(tf.readAll());
                tf.close();
            }
        }
    }
    return true;
}

QString OfflineCache::audioPath(const QString &uid)
{
    if (uid.isEmpty()) return QString();
    const auto it = m_entries.find(uid);
    if (it == m_entries.end() || it->file.isEmpty()) return QString();
    const QFileInfo fi(it->file);
    if (!fi.exists() || fi.size() <= 0) {
        dropEntry(uid, false);
        return QString();
    }
    // 写入时校验过一次，这里再校验一次：外置存储上的文件可能被别的工具
    // 截断/覆盖成文本，播放器只会报一个含糊的解码错误。16 字节 IO 很便宜。
    if (!looksLikeAudioFile(it->file)) {
        Logger::write(QStringLiteral("W"),
                      QStringLiteral("[离线缓存] 文件内容不是音频，丢弃：%1").arg(it->file));
        dropEntry(uid, true);
        return QString();
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - it->at > 60 * 1000) {   // 每分钟最多刷一次 LRU 时间，避免每首歌都写索引
        it->at = now;
        scheduleSave();
    }
    // 排障用：日志里出现这行就说明这首歌完全没走网络（取链/缓冲都没发生），
    // 「明明缓存过却还要转圈」时一眼能看出是缓存没命中还是别的问题。
    Logger::write(QStringLiteral("I"),
                  QStringLiteral("[离线缓存] 播放命中：%1").arg(it->title));
    return it->file;
}

bool OfflineCache::hasAudio(const QString &uid) const
{
    if (uid.isEmpty()) return false;
    const auto it = m_entries.constFind(uid);
    if (it == m_entries.constEnd() || it->file.isEmpty()) return false;
    return QFileInfo::exists(it->file);
}

void OfflineCache::dropEntry(const QString &uid, bool removeFiles){
    const auto it = m_entries.find(uid);
    if (it == m_entries.end()) return;
    if (removeFiles) {
        if (!it->file.isEmpty()) QFile::remove(it->file);
        QFile::remove(lyricFilePath(uid, false));
        QFile::remove(lyricFilePath(uid, true));
    }
    m_bytes -= it->size;
    if (m_bytes < 0) m_bytes = 0;
    m_entries.erase(it);
    scheduleSave();
}

int OfflineCache::cachedCount() const
{
    int n = 0;
    for (auto it = m_entries.constBegin(); it != m_entries.constEnd(); ++it)
        if (!it->file.isEmpty()) ++n;
    return n;
}

QString OfflineCache::statusText() const
{
    if (busy() && !m_status.isEmpty()) return m_status;
    if (cachedCount() == 0) return QStringLiteral("还没有缓存（只缓存各平台收藏歌单）");
    QString text = QStringLiteral("已缓存 %1 首 · %2").arg(cachedCount()).arg(humanBytes(m_bytes));
    if (!m_evicted.isEmpty())
        text += QStringLiteral("（收藏过多，超出上限的已按最近使用清理）");
    return text;
}

void OfflineCache::setStatus(const QString &text)
{
    if (m_status == text) return;
    m_status = text;
    emit statsChanged();
}

void OfflineCache::clearEvicted()
{
    if (m_evicted.isEmpty()) return;
    m_evicted.clear();
    scheduleSave();
}

bool OfflineCache::enqueue(const Song &song, bool ignoreEvicted, bool front)
{
    if (!enabled()) return false;
    // 本地文件本来就在盘上，再「缓存」一份纯属浪费空间
    if (song.source == QLatin1String("local")) return false;
    const QString uid = uidOf(song);
    if (uid.isEmpty()) return false;
    const auto it = m_entries.constFind(uid);
    const bool haveAudio = it != m_entries.constEnd() && !it->file.isEmpty();
    const bool haveLyric = it != m_entries.constEnd() && it->lrc;
    const bool lyricTried = it != m_entries.constEnd() && it->lrcMiss;
    // 音频和歌词都齐了才跳过；只有音频没词（或只有词没音频）都要补
    if (haveAudio && (haveLyric || lyricTried)) return false;
    if (!ignoreEvicted && m_evicted.contains(uid)) return false;
    if (m_queued.contains(uid)) return false;
    if (m_running && uid == m_currentUid) return false;   // 正在下的这首，别重复排
    Task t;
    t.song = song;
    // front：刚播的这首歌插到队首。冷启动补历史会一次排几十首，
    // 追加到队尾的话，用户正在听的这首要等半小时才轮到——毫无意义。
    if (front) m_queue.prepend(t); else m_queue.enqueue(t);
    m_queued.insert(uid);
    // 手动点名要这个歌单：之前的淘汰记录作废，否则同一首永远排不进来
    if (ignoreEvicted) m_evicted.remove(uid);
    return true;
}

void OfflineCache::kickRound(int queued, const QString &label)
{
    if (queued <= 0) return;
    if (m_running) {
        // 已经在跑：按「已完成 + 正在下的这首 + 队列剩余」重算分母，
        // 不要覆盖「正在缓存 x/y」这行实时状态。
        // 用重算而不是累加：同一首可能被多轮重复排队（已在队列里的会被
        // 去重掉），累加会让分母越滚越大，进度条永远到不了头。
        m_total = m_done + 1 + m_queue.size();
        return;
    }
    m_done = 0;
    m_total = m_queue.size();
    m_consecutiveFailures = 0;
    m_lastError.clear();
    Logger::write(QStringLiteral("I"),
                  QStringLiteral("[离线缓存] %1 排队 %2 首（已缓存 %3 首）")
                      .arg(label).arg(queued).arg(cachedCount()));
    setStatus(QStringLiteral("准备缓存 %1 首%2…").arg(queued).arg(label));
    step();
}

void OfflineCache::queueSong(const Song &song)
{
    // 懒缓存：只在「收藏里的歌真正播过一次」之后才下。第一遍本来就要走在线，
    // 缓存帮不上忙；第二遍起才需要本地秒开。这样缓存集合天然等于「我会重播的歌」，
    // 也不会为了几百首一年不听的歌白烧几个 GB 流量。
    if (!enabled()) return;
    if (!enqueue(song, false, true)) return;
    Logger::write(QStringLiteral("I"),
                  QStringLiteral("[离线缓存] 听过即缓存：%1 - %2").arg(song.title, song.artist));
    kickRound(1, QStringLiteral("收藏歌曲"));
}

void OfflineCache::syncPlayedFavorites()
{
    if (!enabled()) {
        setStatus(QStringLiteral("离线缓存已关闭"));
        return;
    }
    if (busy()) return;   // 正在跑：等这一轮结束，下次再来补
    Library *lib = Library::instance();
    if (!lib) return;

    // 历史表每首只留最近一次播放，取一个大上限就能覆盖长期用户
    QSet<QString> played;
    const QVector<Song> hist = lib->history(3000);
    played.reserve(hist.size());
    for (const Song &s : hist) {
        const QString uid = uidOf(s);
        if (!uid.isEmpty()) played.insert(uid);
    }
    if (played.isEmpty()) return;

    QVector<Song> songs;
    QSet<QString> seen;
    for (const Playlist &p : lib->playlists(QStringLiteral("favorite"))) {
        for (const Song &s : lib->playlistSongs(p.uid)) {
            const QString uid = uidOf(s);
            if (uid.isEmpty() || seen.contains(uid) || !played.contains(uid)) continue;
            seen.insert(uid);
            songs.append(s);
            if (songs.size() >= kMaxQueue) break;
        }
        if (songs.size() >= kMaxQueue) break;
    }

    int queued = 0;
    for (const Song &s : songs)
        if (enqueue(s, false)) ++queued;
    kickRound(queued, QStringLiteral("听过的收藏歌曲"));
}

void OfflineCache::queuePlaylist(const QString &playlistUid)
{
    if (!enabled()) {
        setStatus(QStringLiteral("离线缓存已关闭"));
        return;
    }
    Library *lib = Library::instance();
    if (!lib || playlistUid.isEmpty()) return;

    const QVector<Song> songs = lib->playlistSongs(playlistUid);
    int queued = 0;
    // 倒序插队：用户点名要这个歌单，就别让它排在「冷启动补历史」后面。
    // 倒着 prepend 才能保持歌单原有顺序。
    for (int i = songs.size() - 1; i >= 0; --i)
        if (enqueue(songs.at(i), true, true)) ++queued;
    if (queued == 0) {
        setStatus(QStringLiteral("这个歌单已经全部在缓存里了"));
        return;
    }
    kickRound(queued, QStringLiteral("歌单歌曲"));
}

void OfflineCache::syncFavorites()
{
    if (!enabled()) {
        setStatus(QStringLiteral("离线缓存已关闭"));
        return;
    }
    if (busy()) return;   // 正在跑：等这一轮结束，下次同步再补新歌
    if (!Library::instance()) return;

    QVector<Song> songs;
    QSet<QString> seen;
    const QVector<Playlist> favorites = Library::instance()->playlists(QStringLiteral("favorite"));
    for (const Playlist &p : favorites) {
        for (const Song &s : Library::instance()->playlistSongs(p.uid)) {
            const QString uid = uidOf(s);
            if (uid.isEmpty() || seen.contains(uid)) continue;
            seen.insert(uid);
            songs.append(s);
            if (songs.size() >= kMaxQueue) break;
        }
        if (songs.size() >= kMaxQueue) break;
    }

    int queued = 0;
    for (const Song &s : songs)
        if (enqueue(s, false)) ++queued;

    if (queued == 0) {
        if (cachedCount() > 0)
            setStatus(QStringLiteral("收藏歌单已全部缓存 · %1 首 · %2")
                          .arg(cachedCount()).arg(humanBytes(m_bytes)));
        return;
    }
    kickRound(queued, QStringLiteral("收藏歌曲"));
}

void OfflineCache::step()
{
    if (m_running) return;
    if (!enabled()) {
        m_queue.clear();
        m_queued.clear();
        setStatus(QStringLiteral("离线缓存已关闭"));
        return;
    }
    // 刚切歌的前 15 秒是流媒体最吃带宽的时候（首包 + 预读），这时候并发下载
    // 会把起播拖成卡顿。让一下，等播放稳定再继续——用户感知是「切歌顺畅」，
    // 而不是「缓存跑得快」。
    PlayerController *player = PlayerController::instance();
    if (player->playing() && player->position() >= 0 && player->position() < 15000) {
        QTimer::singleShot(5000, this, &OfflineCache::step);
        return;
    }
    while (!m_queue.isEmpty()) {
        const Task t = m_queue.dequeue();
        const QString uid = uidOf(t.song);
        m_queued.remove(uid);
        if (uid.isEmpty()) { ++m_done; continue; }

        const auto it = m_entries.constFind(uid);
        const bool haveAudio = it != m_entries.constEnd() && !it->file.isEmpty();
        const bool haveLyric = it != m_entries.constEnd() && it->lrc;
        const bool lyricTried = it != m_entries.constEnd() && it->lrcMiss;
        if (!haveAudio) {
            startAudio(t.song);   // 取链 → 下载 → 再补歌词 → finish
            return;
        }
        if (!haveLyric && !lyricTried) {
            fetchLyric(t.song);
            return;
        }
        ++m_done;   // 音频和歌词都在了（队列入队后又被别处补齐）
    }

    // 队列清空
    if (m_total > 0) {
        const int cached = cachedCount();
        if (m_consecutiveFailures >= kMaxConsecutiveFailures)
            setStatus(QStringLiteral("缓存中断：%1（可在设置页重试）").arg(m_lastError));
        else
            setStatus(QStringLiteral("已缓存 %1 首 · %2").arg(cached).arg(humanBytes(m_bytes)));
        m_total = 0;
        m_done = 0;
        emit statsChanged();
    }
}

void OfflineCache::startAudio(const Song &song)
{
    const QString uid = uidOf(song);
    m_currentUid = uid;
    m_running = true;
    m_stepToken++;
    const quint64 token = m_stepToken;
    const quint64 gen = m_gen;
    setStatus(QStringLiteral("正在缓存 %1/%2 · %3")
                  .arg(m_done + 1).arg(m_total > 0 ? m_total : m_done + 1).arg(song.title));

    QTimer::singleShot(kStepTimeoutMs, this, [this, token] {
        if (token != m_stepToken || !m_running) return;
        failTask(QStringLiteral("网络超时"));
    });

    // 竞速取链可能多个源都回调；只认第一次结果
    auto handled = std::make_shared<bool>(false);
    // 缓存音质不跟无损/Hi-Res 走：一首无损 20~40 MB，几个 GB 的缓存只能装几十首，
    // 与「整张收藏歌单都能秒开」的目标相悖。高品对听感与体积的平衡最好。
    const QString wantQuality = Settings::string(QStringLiteral("quality"),
                                                 QStringLiteral("standard"));
    const QString cacheQuality = (wantQuality == QLatin1String("lossless")
                                  || wantQuality == QLatin1String("hires"))
                                     ? QStringLiteral("high") : wantQuality;
    SourceManager::instance()->resolve(song, cacheQuality,
        [this, song, uid, token, gen, handled](const Playable &p) {
            if (*handled) return;
            *handled = true;
            if (token != m_stepToken || gen != m_gen) return;
            if (!p.ok || !p.url.isValid()) {
                failTask(p.message.isEmpty() ? QStringLiteral("取不到播放地址") : p.message);
                return;
            }
            const QString ext = audioSuffixFor(p.url);
            const QString path = audioFilePath(uid, ext);
            QDir().mkpath(QFileInfo(path).absolutePath());
            HttpClient::instance()->download(p.url, p.headers, path,
                [this, song, uid, path, ext, token, gen](bool ok, const QString &error) {
                    if (token != m_stepToken || gen != m_gen) return;
                    if (!ok) {
                        QFile::remove(path);
                        failTask(error.isEmpty() ? QStringLiteral("下载失败") : error);
                        return;
                    }
                    if (!looksLikeAudioFile(path)) {
                        // 防盗链过期时 CDN 常回 200 + HTML 错误页，别把它当歌存下来
                        QFile::remove(path);
                        failTask(QStringLiteral("取流被拒绝（链接已失效）"));
                        return;
                    }
                    Entry old = m_entries.value(uid);
                    if (!old.file.isEmpty() && old.file != path) {
                        QFile::remove(old.file);
                        m_bytes -= old.size;
                    }
                    Entry e = old;
                    e.file = path;
                    e.ext = ext;
                    e.size = QFileInfo(path).size();
                    e.at = QDateTime::currentMSecsSinceEpoch();
                    e.title = song.title;
                    e.artist = song.artist;
                    e.source = song.source;
                    m_entries.insert(uid, e);
                    m_bytes += e.size;
                    m_consecutiveFailures = 0;
                    pruneToLimit();
                    scheduleSave();
                    emit statsChanged();
                    Logger::write(QStringLiteral("I"),
                                  QStringLiteral("[离线缓存] 已缓存 %1 - %2（%3）")
                                      .arg(song.title, song.artist, humanBytes(e.size)));
                    // 紧接着补歌词（同一首），再进下一首
                    fetchLyric(song);
                }, 600000);
        }, /*quiet=*/true);
}

void OfflineCache::fetchLyric(const Song &song)
{
    const QString uid = uidOf(song);
    const auto it = m_entries.constFind(uid);
    if (it != m_entries.constEnd() && (it->lrc || it->lrcMiss)) { finish(); return; }

    m_currentUid = uid;
    m_stepToken++;
    const quint64 token = m_stepToken;
    const quint64 gen = m_gen;
    QTimer::singleShot(kStepTimeoutMs, this, [this, token] {
        if (token != m_stepToken || !m_running) return;
        failTask(QStringLiteral("歌词取回超时"));
    });

    auto handled = std::make_shared<bool>(false);
    SourceManager::instance()->lyric(song, [this, uid, token, gen, handled](const QString &lrc,
                                                                           const QString &trans) {
        if (*handled) return;
        *handled = true;
        if (token != m_stepToken || gen != m_gen) return;
        if (isLyricsUsable(lrc)) {
            writeLyric(uid, lrc, trans);
        } else {
            // 没歌词的平台/纯音乐：记下来别再反复打接口，等下次清缓存重来
            Entry e = m_entries.value(uid);
            e.lrcMiss = true;
            m_entries.insert(uid, e);
            scheduleSave();
        }
        finish();
    });
}

void OfflineCache::finish()
{
    ++m_done;
    m_running = false;
    m_currentUid.clear();
    m_stepToken++;   // 作废本步的超时守卫
    emit statsChanged();
    QTimer::singleShot(150, this, [this] { step(); });
}

void OfflineCache::failTask(const QString &reason)
{
    ++m_done;
    m_running = false;
    m_currentUid.clear();
    m_stepToken++;
    m_lastError = reason;
    ++m_consecutiveFailures;
    Logger::write(QStringLiteral("W"), QStringLiteral("[离线缓存] 跳过一首：%1").arg(reason));
    if (m_consecutiveFailures >= kMaxConsecutiveFailures) {
        m_queue.clear();
        m_queued.clear();
        setStatus(QStringLiteral("缓存中断：%1").arg(reason));
    } else {
        emit statsChanged();
    }
    QTimer::singleShot(400, this, [this] { step(); });
}

void OfflineCache::pruneToLimit()
{
    const qint64 limit = limitBytes();
    if (m_bytes <= limit) return;
    // 按最近使用时间从旧到新删，删到 90% 以下，留点余量避免边下边删
    QVector<QPair<qint64, QString>> order;
    order.reserve(m_entries.size());
    for (auto it = m_entries.constBegin(); it != m_entries.constEnd(); ++it) {
        if (it->file.isEmpty()) continue;
        order.append(qMakePair(it->at, it.key()));
    }
    std::sort(order.begin(), order.end(),
              [](const QPair<qint64, QString> &a, const QPair<qint64, QString> &b) {
                  return a.first < b.first;
              });
    const qint64 target = limit * 9 / 10;
    for (const auto &item : order) {
        if (m_bytes <= target) break;
        m_evicted.insert(item.second);
        dropEntry(item.second, true);
    }
    // 淘汰名单本身也要有上限：清缓存很频繁时它会长到几万条，索引文件跟着涨
    if (m_evicted.size() > 5000) m_evicted.clear();
    Logger::write(QStringLiteral("I"),
                  QStringLiteral("[离线缓存] 超过上限 %1，已清理到 %2")
                      .arg(humanBytes(limit), humanBytes(m_bytes)));
    emit statsChanged();
}

void OfflineCache::clearAll()
{
    m_gen++;
    m_stepToken++;
    m_running = false;
    m_queue.clear();
    m_queued.clear();
    m_total = 0;
    m_done = 0;

    const QStringList filters = {QStringLiteral("*.mp3"), QStringLiteral("*.flac"),
                                 QStringLiteral("*.m4a"), QStringLiteral("*.aac"),
                                 QStringLiteral("*.ogg"), QStringLiteral("*.opus"),
                                 QStringLiteral("*.wav"), QStringLiteral("*.wma"),
                                 QStringLiteral("*.lrc")};
    const QStringList subDirs = {QStringLiteral("audio"), QStringLiteral("lyrics")};
    for (const QString &sub : subDirs) {
        const QString path = rootDir() + QLatin1Char('/') + sub;
        const QStringList files = QDir(path).entryList(filters, QDir::Files | QDir::NoDotAndDotDot);
        for (const QString &name : files)
            QFile::remove(path + QLatin1Char('/') + name);
    }
    m_entries.clear();
    m_evicted.clear();
    m_bytes = 0;
    m_status.clear();
    saveIndexNow();
    Logger::write(QStringLiteral("I"), QStringLiteral("[离线缓存] 已清空"));
    emit statsChanged();
}

} // namespace Furui
