#include "core/QtCompat.h"
#include "OpenApiServer.h"

#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QVector>
#include <algorithm>
#include <memory>

#include "AppController.h"
#include "HttpClient.h"
#include "Library.h"
#include "Logger.h"
#include "OpenApiWeb.h"
#include "PlayerController.h"
#include "Settings.h"
#include "SourceManager.h"
#include "Types.h"

namespace Furui {

namespace {

QByteArray headerValue(const QByteArray &request, const QByteArray &name)
{
    const QList<QByteArray> lines = request.split('\n');
    for (const QByteArray &raw : lines) {
        const QByteArray line = raw.trimmed();
        const int colon = line.indexOf(':');
        if (colon <= 0) continue;
        if (furuiByteArrayEqualsIC(line.left(colon).trimmed(), name))
            return line.mid(colon + 1).trimmed();
    }
    return QByteArray();
}

// 只有本机页面（或 file:// 的 null origin）才允许被回显 CORS 头
bool isLoopbackOrigin(const QByteArray &value)
{
    if (value.isEmpty() || value == "null") return true;
    const QString host = QUrl(QString::fromUtf8(value)).host();
    if (host.isEmpty()) return false;
    if (host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0) return true;
    const QHostAddress addr(host);
    return !addr.isNull() && (addr == QHostAddress(QHostAddress::LocalHost) ||
                              addr == QHostAddress(QHostAddress::LocalHostIPv6));
}

// 浏览器发出的跨站请求会带外部 Origin / Referer；纯本地工具（curl、洛雪兼容脚本）
// 通常两者皆无，保持放行以免破坏既有客户端。
//
// 本机服务自己托管的网页（可能是局域网 IP 打开，如 http://192.168.1.7:23330）
// 属于同源请求，必须放行，否则网页控制台里的播放控制会一律 403。
QString hostHeaderOf(const QByteArray &request)
{
    return QString::fromUtf8(headerValue(request, "Host")).trimmed();
}

bool sameHostAsRequest(const QByteArray &urlLike, const QByteArray &request)
{
    if (urlLike.isEmpty()) return false;
    const QUrl u(QString::fromUtf8(urlLike));
    if (!u.isValid() || u.host().isEmpty()) return false;
    QString want = u.host();
    const int port = u.port(-1);
    if (port > 0) want += QLatin1Char(':') + QString::number(port);
    const QString host = hostHeaderOf(request);
    return !host.isEmpty() && want.compare(host, Qt::CaseInsensitive) == 0;
}

bool trustedOrigin(const QByteArray &value, const QByteArray &request)
{
    if (value.isEmpty()) return true;
    if (value == "null") return true;             // file:// 页面
    if (isLoopbackOrigin(value)) return true;
    return sameHostAsRequest(value, request);     // 本服务自己托管的网页
}

// 控制端点的 Host 校验：只挡「公网域名/公网 IP 却连到了本机」这种 DNS rebinding 形态。
// 服务本来就只跑在可信内网，手机/平板/车机/电脑用内网 IP（或 .local 主机名）打开控制台，
// 一律放行 —— 不要再用 socket->localAddress 死磕，多网卡/多出口时它跟 Host 对不上，
// 表现就是「局域网打开网页能看，点播放却 403」。
bool isPrivateOrLocalV4(const QHostAddress &addr)
{
    if (addr.protocol() != QAbstractSocket::IPv4Protocol) return false;
    if (addr.isLoopback() || addr.isLinkLocal()) return true;
    const QString ip = addr.toString();
    if (ip.startsWith(QLatin1String("10.")) || ip.startsWith(QLatin1String("192.168.")))
        return true;
    if (ip.startsWith(QLatin1String("172."))) {
        const int second = ip.section(QLatin1Char('.'), 1, 1).toInt();
        return second >= 16 && second <= 31;
    }
    return false;
}

bool trustedControlHost(const QByteArray &request, QTcpSocket *socket)
{
    const QString hostPort = hostHeaderOf(request);
    if (hostPort.isEmpty()) return true;      // 无 Host 的原始 HTTP 工具直接放行
    const QString host = QUrl(QStringLiteral("http://") + hostPort).host();
    if (host.isEmpty()) return false;
    if (host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0) return true;
    const QHostAddress addr(host);
    if (!addr.isNull()) {
        if (addr.isLoopback() || isPrivateOrLocalV4(addr)) return true;
        // IPv6 ULA（fc00::/7）与链路本地也算内网
        const QString ip6 = addr.toString().toLower();
        if (ip6.startsWith(QLatin1String("fc")) || ip6.startsWith(QLatin1String("fd"))
            || ip6.startsWith(QLatin1String("fe80")))
            return true;
        // 其余（公网 IP）：必须与本连接实际到达的本机地址一致
        const QHostAddress local = socket->localAddress();
        if (local == QHostAddress(QHostAddress::AnyIPv4) || local == QHostAddress(QHostAddress::AnyIPv6))
            return true;
        return addr == local;
    }
    // 主机名（xxx.local / 机器名）打开控制台也要能用
    const QString localName = QHostInfo::localHostName();
    const QString bare = localName.section(QLatin1Char('.'), 0, 0);
    if (!localName.isEmpty() && host.compare(localName, Qt::CaseInsensitive) == 0) return true;
    if (!bare.isEmpty() && host.compare(bare, Qt::CaseInsensitive) == 0) return true;
    return host.endsWith(QLatin1String(".local"), Qt::CaseInsensitive);
}

bool untrustedBrowserRequest(const QByteArray &request)
{
    const QByteArray origin = headerValue(request, "Origin");
    const QByteArray referer = headerValue(request, "Referer");
    // 现代浏览器（Chrome 80+/FF 90+）对包括 no-cors fetch、<img>、顶级导航在内的
    // 所有请求都会带 Sec-Fetch-Site；本地工具（curl/脚本）不带。取值不是
    // same-origin/same-site/none 的一律是跨站发起 —— 修复「no-referrer 简单 GET
    // 两个头都缺失被判可信」的绕过（审查 B-01）。
    const QByteArray fetchSite = headerValue(request, "Sec-Fetch-Site");
    if (!fetchSite.isEmpty()
        && fetchSite != "same-origin" && fetchSite != "same-site" && fetchSite != "none")
        return true;
    if (origin.isEmpty() && referer.isEmpty())
        return false;                         // 无浏览器来源头的本地工具，维持放行
    if (!origin.isEmpty() && !trustedOrigin(origin, request)) return true;
    if (!referer.isEmpty() && !trustedOrigin(referer, request)) return true;
    return false;
}

bool isControlPath(const QString &path)
{
    static const QSet<QString> controls {
        QStringLiteral("/play"), QStringLiteral("/pause"), QStringLiteral("/toggle"),
        QStringLiteral("/skip-next"), QStringLiteral("/skip-prev"), QStringLiteral("/play-index"),
        QStringLiteral("/seek"), QStringLiteral("/volume"), QStringLiteral("/search"),
        // 网页控制台的曲库操作：点歌、打开歌单/榜单、刷新歌单
        QStringLiteral("/play-result"), QStringLiteral("/open-playlist"),
        QStringLiteral("/open-discovery"), QStringLiteral("/refresh"),
        QStringLiteral("/refresh-discovery"), QStringLiteral("/download")
    };
    return controls.contains(path);
}

// ---- 网页控制台的数据组装 ----
QJsonObject songObject(AppController *app, const Song &s, int index = -1)
{
    QJsonObject o;
    if (index >= 0) o.insert(QStringLiteral("index"), index);
    o.insert(QStringLiteral("name"), s.title);
    o.insert(QStringLiteral("singer"), s.artist);
    o.insert(QStringLiteral("albumName"), s.album);
    o.insert(QStringLiteral("cover"), s.cover);
    o.insert(QStringLiteral("source"), s.source);
    o.insert(QStringLiteral("sourceName"), app->sourceName(s.source));
    o.insert(QStringLiteral("duration"), double(s.duration));
    o.insert(QStringLiteral("vip"), s.vip);
    return o;
}

QJsonArray playlistArray(AppController *app, const QVector<Playlist> &list)
{
    QJsonArray arr;
    for (const Playlist &p : list) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), p.uid);
        o.insert(QStringLiteral("name"), p.title);
        o.insert(QStringLiteral("count"), p.count);
        o.insert(QStringLiteral("source"), p.source);
        o.insert(QStringLiteral("sourceName"), app->sourceName(p.source));
        o.insert(QStringLiteral("cover"), p.cover);
        o.insert(QStringLiteral("owner"), p.owner);
        arr.append(o);
    }
    return arr;
}

QByteArray jsonArrayBody(const QJsonArray &arr)
{
    return QJsonDocument(arr).toJson(QJsonDocument::Compact);
}

// 与 AppController::downloadResult 一致：文件名必须是「歌手 - 歌名.ext」，
// 去掉路径/非法字符，扩展名跟真实编码（flac/m4a 不能存成 mp3）。
QString downloadFileName(const Song &song, const QUrl &url)
{
    static const QStringList known = {QStringLiteral("mp3"), QStringLiteral("flac"),
                                      QStringLiteral("m4a"), QStringLiteral("aac"),
                                      QStringLiteral("ogg"), QStringLiteral("opus"),
                                      QStringLiteral("wav"), QStringLiteral("wma")};
    const QString suffix = QFileInfo(url.path()).suffix().toLower();
    const QString ext = known.contains(suffix) ? suffix : QStringLiteral("mp3");

    QString name = song.artist.isEmpty() ? song.title
                                         : song.artist + QStringLiteral(" - ") + song.title;
    name.remove(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\r\\n]")));
    name = name.trimmed();
    if (name.isEmpty()) name = QStringLiteral("furui-music");
    // 浏览器下载文件名长度做上限，避免超长 name 触发部分系统/浏览器的保存失败
    if (name.size() > 120) name = name.left(120);
    return name + QLatin1Char('.') + ext;
}

// 网页控制台下载按钮传来的 list 名 + 下标 → 取出对应 Song 拷贝。
// 与 /queue /results /favorites /history 四个读接口的数据源一一对应，
// 保证网页上看到的第 N 行与这里取到的第 N 首是同一首。
// 返回拷贝而非引用：resolve 是异步回调，不能让数据引用跨越异步边界。
bool songFromList(const QString &list, int index, AppController *app, Song *out)
{
    if (index < 0) return false;
    if (list == QLatin1String("queue")) {
        const QVector<Song> &v = app->queue()->songs();
        if (index >= v.size()) return false;
        *out = v.at(index);
        return true;
    }
    if (list == QLatin1String("results")) {
        const QVector<Song> &v = app->results()->songs();
        if (index >= v.size()) return false;
        *out = v.at(index);
        return true;
    }
    if (list == QLatin1String("favorites")) {
        const QVector<Song> v = Library::instance()->favorites();
        if (index >= v.size()) return false;
        *out = v.at(index);
        return true;
    }
    if (list == QLatin1String("history")) {
        const QVector<Song> v = Library::instance()->history(200);
        if (index >= v.size()) return false;
        *out = v.at(index);
        return true;
    }
    return false;
}

} // namespace

OpenApiServer *OpenApiServer::instance()
{
    static OpenApiServer *s = new OpenApiServer();
    return s;
}

OpenApiServer::OpenApiServer(QObject *parent)
    : QObject(parent)
{
    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection, this, &OpenApiServer::onNewConnection);
    m_pushTimer = new QTimer(this);
    m_pushTimer->setInterval(1000);
    connect(m_pushTimer, &QTimer::timeout, this, &OpenApiServer::pushSubscribe);
    // Wi-Fi 晚连 / 切换网段后局域网 IP 会变：定时重算，变了就通知界面刷新显示的地址
    m_addrTimer = new QTimer(this);
    m_addrTimer->setInterval(5000);
    connect(m_addrTimer, &QTimer::timeout, this, [this] {
        const QString now = address();
        if (now == m_lastAddr) return;
        m_lastAddr = now;
        emit stateChanged();
    });
}

bool OpenApiServer::running() const { return m_server && m_server->isListening(); }

QString OpenApiServer::localAddress() const
{
    if (!running()) return QString();
    return QStringLiteral("http://127.0.0.1:%1").arg(m_port);
}

QString OpenApiServer::lanAddress() const
{
    if (!running()) return QString();

    // 只按枚举顺序取第一个可用地址会挑到虚拟网卡（VMware / Hyper-V / WSL / Docker
    // 的 192.168.x.1），那个地址局域网里别的设备根本连不上。这里按「像不像真实
    // 局域网」打分：常见私网段优先，虚拟网卡降权，无线/有线物理网卡加权。
    struct Candidate { QString ip; int score; };
    QVector<Candidate> candidates;
    const QList<QNetworkInterface> ifaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface &ni : ifaces) {
        const QNetworkInterface::InterfaceFlags flags = ni.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning)) continue;
        if (flags & QNetworkInterface::IsLoopBack) continue;
        const QString name = ni.name().toLower();
        const QString human = ni.humanReadableName().toLower();
        static const char *kVirtualHints[] = {
            "vethernet", "vmware", "virtualbox", "hyper-v", "docker", "wsl",
            "br-", "veth", "virbr", "tap", "tun", "tailscale", "zerotier", "npcap"
        };
        bool virtualIf = false;
        for (const char *hint : kVirtualHints) {
            const QString h = QLatin1String(hint);
            if (name.contains(h) || human.contains(h)) { virtualIf = true; break; }
        }
        for (const QNetworkAddressEntry &entry : ni.addressEntries()) {
            const QHostAddress addr = entry.ip();
            if (addr.protocol() != QAbstractSocket::IPv4Protocol || addr.isLoopback()) continue;
            const QString ip = addr.toString();
            if (ip.startsWith(QLatin1String("169.254."))) continue;   // 链路本地，连不到
            int score = 10;
            if (ip.startsWith(QLatin1String("192.168."))) score = 40;
            else if (ip.startsWith(QLatin1String("10."))) score = 30;
            else if (ip.startsWith(QLatin1String("172."))) score = 20;
            if (virtualIf) score -= 25;
            if (name.startsWith(QLatin1String("wlan")) || name.startsWith(QLatin1String("wlp"))
                || name.startsWith(QLatin1String("wl")) || name.startsWith(QLatin1String("ap"))
                || name.startsWith(QLatin1String("eth")) || name.startsWith(QLatin1String("en")))
                score += 15;
            candidates.append({ ip, score });
        }
    }
    if (candidates.isEmpty()) {
        // 枚举不到网卡（Android 上 QNetworkInterface 受权限/ROM 限制时常见）：
        // 用一次「不发包的 UDP connect」问内核出口地址 —— 纯本地路由查询，零流量。
        QUdpSocket probe;
        probe.connectToHost(QHostAddress(QStringLiteral("223.5.5.5")), 53);
        if (probe.waitForConnected(200)) {
            const QHostAddress a = probe.localAddress();
            if (!a.isNull() && !a.isLoopback() && a.protocol() == QAbstractSocket::IPv4Protocol)
                return QStringLiteral("http://%1:%2").arg(a.toString()).arg(m_port);
        }
        return QString();
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate &a, const Candidate &b) { return a.score > b.score; });
    return QStringLiteral("http://%1:%2").arg(candidates.first().ip).arg(m_port);
}

QString OpenApiServer::address() const
{
    const QString lan = lanAddress();
    return lan.isEmpty() ? localAddress() : lan;
}

void OpenApiServer::start(int port)
{
    if (port <= 0) port = 23330;
    if (running() && m_port == port) return;
    stop();
    m_port = port;
    // 固定 Any（0.0.0.0 / ::）：本机 127.0.0.1 与局域网 IP 同时可访问。
    // 以前有「仅本机 / 局域网需令牌」两档，实际用起来就是手机、平板、车机互访全被卡住，
    // 直接取消：这里是可信内网，令牌没有意义。
    if (!m_server->listen(QHostAddress::Any, quint16(port))) {
        emit toast(QStringLiteral("开放 API 启动失败：") + m_server->errorString());
        return;
    }
    m_pushTimer->start();
    m_lastAddr = address();
    m_addrTimer->start();
    emit stateChanged();
    // 不再弹「已启动 + 无鉴权警告」：地址在设置页常驻显示，网页里也能看到，
    // 每次开关都弹一遍纯属噪音
    Logger::write(QStringLiteral("I"),
                  QStringLiteral("开放 API 已启动：%1（局域网可访问）").arg(address()));
}

void OpenApiServer::stop()
{
    if (m_pushTimer) m_pushTimer->stop();
    if (m_addrTimer) m_addrTimer->stop();
    for (QTcpSocket *s : m_subscribers) { s->disconnectFromHost(); s->deleteLater(); }
    m_subscribers.clear();
    for (QTcpSocket *s : m_streams.keys()) abortStreamsForSocket(s);
    m_streams.clear();
    m_buffers.clear();
    if (m_server && m_server->isListening()) m_server->close();
    emit stateChanged();
}

void OpenApiServer::onNewConnection()
{
    while (m_server->hasPendingConnections()) {
        QTcpSocket *socket = m_server->nextPendingConnection();
        m_buffers.insert(socket, QByteArray());
        connect(socket, &QTcpSocket::readyRead, this, &OpenApiServer::onReadyRead);
        connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
            m_subscribers.remove(socket);
            abortStreamsForSocket(socket);
            m_buffers.remove(socket);
            m_origins.remove(socket);
            socket->deleteLater();
        });
    }
}

void OpenApiServer::onReadyRead()
{
    QTcpSocket *socket = qobject_cast<QTcpSocket *>(sender());
    if (!socket) return;
    m_buffers[socket].append(socket->readAll());
    const QByteArray &buf = m_buffers[socket];
    const int end = buf.indexOf("\r\n\r\n");
    if (end < 0) {
        if (buf.size() > 65536) socket->disconnectFromHost();
        return;
    }
    const QByteArray request = buf.left(end + 4);
    // OpenAPI 端点全部是 GET（无 body 消费者）：header 之后的字节直接丢弃，
    // 否则残留 body 会和下一条请求头拼在一起被误解析。
    m_buffers[socket].clear();
    m_origins.insert(socket, headerValue(request, "Origin"));
    handleRequest(socket, request);
}

QByteArray OpenApiServer::statusJson() const
{
    AppController *app = AppController::instance();
    QJsonObject o;
    o.insert(QStringLiteral("status"), app->playing() ? QStringLiteral("playing") : QStringLiteral("paused"));
    // 网页 <audio> 靠 uid 判断是否需要重新加载 /stream（切歌时换流）；无 uid 时前端退回用歌名
    o.insert(QStringLiteral("uid"), app->currentSongUid());
    o.insert(QStringLiteral("name"), app->currentTitle());
    // 网页播放页的下载按钮靠它定位当前歌在队列里的位置（/download?list=queue&index=N）
    o.insert(QStringLiteral("currentIndex"), app->currentQueueIndex());
    o.insert(QStringLiteral("singer"), app->currentArtist());
    o.insert(QStringLiteral("albumName"), QString());
    o.insert(QStringLiteral("source"), app->currentSourceLabel());
    o.insert(QStringLiteral("substitute"), app->substituteBadge());
    o.insert(QStringLiteral("lyricLineText"), app->currentLyricLine());
    // 网页端逐行高亮/滚动需要行号：只有行文本时，时间轴歌词无法定位当前行
    o.insert(QStringLiteral("lyricIndex"), app->currentLyricIndex());
    o.insert(QStringLiteral("cover"), app->currentCover());
    o.insert(QStringLiteral("duration"), app->duration());
    o.insert(QStringLiteral("progress"), app->position());
    o.insert(QStringLiteral("volume"), app->volume());
    o.insert(QStringLiteral("playbackRate"), 1.0);
    o.insert(QStringLiteral("playMode"), app->playModeName());
    o.insert(QStringLiteral("appName"), app->appName());
    o.insert(QStringLiteral("version"), app->version());
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

void OpenApiServer::respond(QTcpSocket *socket, int code, const QString &contentType,
                            const QByteArray &body, const QByteArray &extraHeaders)
{
    if (!socket || socket->state() != QAbstractSocket::ConnectedState) return;
    // 状态行的 reason 必须跟着状态码走：写成 "404 OK" 时，按状态行解析的客户端会误判
    QByteArray reason;
    switch (code) {
    case 200: reason = "OK"; break;
    case 204: reason = "No Content"; break;
    case 400: reason = "Bad Request"; break;
    case 403: reason = "Forbidden"; break;
    case 404: reason = "Not Found"; break;
    case 405: reason = "Method Not Allowed"; break;
    case 401: reason = "Unauthorized"; break;
    default:  reason = "Error"; break;
    }
    QByteArray header;
    header += "HTTP/1.1 " + QByteArray::number(code) + " " + reason + "\r\n";
    header += "Content-Type: " + contentType.toUtf8() + "\r\n";
    header += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    if (!extraHeaders.isEmpty()) {
        header += extraHeaders;
        if (!extraHeaders.endsWith("\r\n")) header += "\r\n";
    }
    // 不再放通任意站点：只回显本机来源，外部网页读不到响应
    const QByteArray origin = m_origins.value(socket);
    if (!origin.isEmpty() && isLoopbackOrigin(origin))
        header += "Access-Control-Allow-Origin: " + origin + "\r\n";
    header += "Access-Control-Allow-Methods: GET, OPTIONS\r\n";
    header += "Cache-Control: no-cache\r\n";
    header += "Connection: close\r\n\r\n";
    socket->write(header);
    socket->write(body);
    socket->flush();
    socket->disconnectFromHost();
}

void OpenApiServer::handleRequest(QTcpSocket *socket, const QByteArray &request)
{
    const QString firstLine = QString::fromUtf8(request.left(request.indexOf('\r')));
    const QStringList parts = firstLine.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() < 2) { respond(socket, 400, QStringLiteral("text/plain"), "Bad Request"); return; }
    const QString method = parts.at(0);
    const QUrl url(parts.at(1));
    const QString path = QStringLiteral("/") + url.path().section(QLatin1Char('/'), -1);
    const QUrlQuery query(url);
    AppController *app = AppController::instance();

    if (method == QLatin1String("OPTIONS")) {
        respond(socket, 200, QStringLiteral("text/plain"), "OK");
        return;
    }
    // 访问令牌：只有用户自己显式设过 openApiToken 才校验（设置页已无此入口，
    // 正常情况就是空 → 全部放行）。局域网互访不再有任何令牌门槛。
    const QString token = Settings::string(QStringLiteral("openApiToken"));
    if (!token.isEmpty()) {
        // isLoopback() 同时覆盖 127.0.0.1 / ::1 / IPv4-mapped ::ffff:127.0.0.1，
        // 直接和 LocalHost 比较会在服务监听 :: 时漏判映射地址，误伤本机工具。
        const bool local = socket->peerAddress().isLoopback();
        if (!local) {
            const QByteArray supplied = headerValue(request, "X-Furui-Token");
            const QString suppliedStr = supplied.isEmpty()
                ? query.queryItemValue(QStringLiteral("token"))
                : QString::fromUtf8(supplied);
            if (token.isEmpty() || suppliedStr != token) {
                respond(socket, 401, QStringLiteral("application/json; charset=utf-8"),
                        "{\"error\":\"unauthorized\"}");
                return;
            }
        }
    }
    // 浏览器跨站保护：控制类端点不接受外部 Origin/Referer；
    // 不带这两个头的本地工具（curl / 洛雪兼容脚本）行为完全不变。
    // 另要求 Host 指向本机回环，挡住 DNS rebinding（Host 会被浏览器换成攻击者域名）。
    if (isControlPath(path)
        && (untrustedBrowserRequest(request) || !trustedControlHost(request, socket))) {
        respond(socket, 403, QStringLiteral("application/json; charset=utf-8"),
                "{\"error\":\"cross-origin control rejected\"}");
        return;
    }
    // 网页控制台：局域网设备（手机 / 平板 / 电脑）直接打开 http://<IP>:23330 即可
    if (path == QLatin1String("/") || path == QLatin1String("/index.html")) {
        respond(socket, 200, QStringLiteral("text/html; charset=utf-8"), openApiIndexHtml());
        return;
    }
    if (path == QLatin1String("/favicon.ico")) {
        respond(socket, 204, QStringLiteral("text/plain"), QByteArray());
        return;
    }
    // 音频流代理：浏览器 <audio src="/stream"> 无法自带防盗链头，由 APP 用当前直链
    // + playbackHeaders 重新拉流转发。长连接不走 respond() 的一次性写回路径。
    if (path == QLatin1String("/stream")) {
        handleStream(socket, request);
        return;
    }
    // 歌曲下载：网页控制台点行尾下载按钮，按 list+index 取 Song 取链后流式另存
    if (path == QLatin1String("/download")) {
        handleDownload(socket, request);
        return;
    }
    if (path == QLatin1String("/logs")) {
        int lines = query.queryItemValue(QStringLiteral("lines")).toInt();
        if (lines <= 0) lines = 400;
        lines = qBound(20, lines, 2000);
        // filter=UI 只留界面切换相关的那批行（几何/安全区/外壳/切页），
        // 车机上复现完「切分屏后整页上移」，一条 URL 就能取走关键时间轴。
        QString filter = query.queryItemValue(QStringLiteral("filter")).trimmed();
        if (filter.size() > 40) filter = filter.left(40);
        QByteArray body = Logger::instance()->recentText(lines, filter).toUtf8();
        if (body.isEmpty()) {
            body = filter.isEmpty()
                ? QStringLiteral("（暂无日志：在设置页打开「写入日志文件」可长期保留日志）").toUtf8()
                : QStringLiteral("（没有匹配 \"%1\" 的日志：换个 filter，或先复现一次）")
                      .arg(filter).toUtf8();
        }
        // download=1 走附件下载：手机上直接把日志存成文件发出去更方便
        const bool download = query.queryItemValue(QStringLiteral("download")) == QLatin1String("1");
        respond(socket, 200, QStringLiteral("text/plain; charset=utf-8"), body,
                download ? QByteArray("Content-Disposition: attachment; filename=\"furui-logs.txt\"\r\n")
                         : QByteArray());
        return;
    }
    if (path == QLatin1String("/status")) {
        respond(socket, 200, QStringLiteral("application/json; charset=utf-8"), statusJson());
        return;
    }
    // ---- 网页控制台用的读接口 ----
    if (path == QLatin1String("/playlists") || path == QLatin1String("/discovery")) {
        const QVector<Playlist> &list = (path == QLatin1String("/discovery"))
                                            ? app->discovery()->playlists()
                                            : app->playlists()->playlists();
        respond(socket, 200, QStringLiteral("application/json; charset=utf-8"),
                jsonArrayBody(playlistArray(app, list)));
        return;
    }
    if (path == QLatin1String("/results")) {
        QJsonObject o;
        o.insert(QStringLiteral("count"), app->results()->songs().size());
        QJsonArray songs;
        const QVector<Song> &list = app->results()->songs();
        for (int i = 0; i < list.size(); ++i) songs.append(songObject(app, list.at(i), i));
        o.insert(QStringLiteral("songs"), songs);
        respond(socket, 200, QStringLiteral("application/json; charset=utf-8"),
                QJsonDocument(o).toJson(QJsonDocument::Compact));
        return;
    }
    if (path == QLatin1String("/accounts")) {
        QJsonArray arr;
        for (const Account &a : app->accounts()->accounts()) {
            QJsonObject o;
            o.insert(QStringLiteral("source"), a.source);
            o.insert(QStringLiteral("sourceName"), app->sourceName(a.source));
            o.insert(QStringLiteral("nickname"), a.nickname);
            o.insert(QStringLiteral("avatar"), a.avatar);
            o.insert(QStringLiteral("logged"), a.logged);
            o.insert(QStringLiteral("status"), a.status);
            arr.append(o);
        }
        respond(socket, 200, QStringLiteral("application/json; charset=utf-8"), jsonArrayBody(arr));
        return;
    }
    if (path == QLatin1String("/settings")) {
        QJsonObject o;
        o.insert(QStringLiteral("theme"), app->theme());
        o.insert(QStringLiteral("quality"), qualityName(qualityFromKey(app->quality())));
        o.insert(QStringLiteral("playMode"), app->playModeName());
        o.insert(QStringLiteral("vipSubstitute"), app->vipSubstituteEnabled());
        o.insert(QStringLiteral("sourceFirst"), app->sourceFirstOrder());
        o.insert(QStringLiteral("autoToggle"), app->autoToggleSource());
        o.insert(QStringLiteral("openApi"), running());
        o.insert(QStringLiteral("address"), address());
        o.insert(QStringLiteral("logToFile"), app->logToFile());
        o.insert(QStringLiteral("logPath"), app->logFilePath());
        o.insert(QStringLiteral("appName"), app->appName());
        o.insert(QStringLiteral("version"), app->version());
        o.insert(QStringLiteral("sources"), app->sourceNames().join(QStringLiteral(" / ")));
        respond(socket, 200, QStringLiteral("application/json; charset=utf-8"),
                QJsonDocument(o).toJson(QJsonDocument::Compact));
        return;
    }
    if (path == QLatin1String("/lyrics")) {
        // 带时间轴的歌词给网页播放页做逐行高亮；没有时间轴时前端只显示静态文本
        QJsonObject o;
        const QStringList texts = app->lyricLines();
        const QStringList trans = app->lyricTransLines();
        const QVariantList times = app->lyricTimes();
        o.insert(QStringLiteral("timed"), app->lyricsTimed());
        o.insert(QStringLiteral("index"), app->currentLyricIndex());
        o.insert(QStringLiteral("current"), app->currentLyricLine());
        QJsonArray lines;
        for (int i = 0; i < texts.size(); ++i) {
            QJsonObject l;
            l.insert(QStringLiteral("t"), i < times.size() ? double(times.at(i).toLongLong()) : 0.0);
            l.insert(QStringLiteral("text"), texts.at(i));
            if (i < trans.size() && !trans.at(i).isEmpty())
                l.insert(QStringLiteral("trans"), trans.at(i));
            lines.append(l);
        }
        o.insert(QStringLiteral("lines"), lines);
        respond(socket, 200, QStringLiteral("application/json; charset=utf-8"),
                QJsonDocument(o).toJson(QJsonDocument::Compact));
        return;
    }
    if (path == QLatin1String("/lyric")) {
        respond(socket, 200, QStringLiteral("text/plain; charset=utf-8"), app->lyricsText().toUtf8());
        return;
    }
    if (path == QLatin1String("/subscribe-player-status")) {
        QByteArray header;
        header += "HTTP/1.1 200 OK\r\n";
        header += "Content-Type: text/event-stream; charset=utf-8\r\n";
        header += "Cache-Control: no-cache\r\n";
        header += "Connection: keep-alive\r\n";
        const QByteArray sseOrigin = m_origins.value(socket);
        if (!sseOrigin.isEmpty() && isLoopbackOrigin(sseOrigin))
            header += "Access-Control-Allow-Origin: " + sseOrigin + "\r\n";
        header += "\r\n";
        socket->write(header);
        socket->write("event: status\ndata: " + statusJson() + "\n\n");
        socket->flush();
        m_subscribers.insert(socket);
        return;
    }
    if (path == QLatin1String("/help")) {
        QJsonObject h;
        h.insert(QStringLiteral("endpoints"), QJsonArray::fromStringList({
            QStringLiteral("/status"), QStringLiteral("/lyric"), QStringLiteral("/subscribe-player-status"),
            QStringLiteral("/stream"),   // 音频流（浏览器 <audio src="/stream"> 直接播放）
            QStringLiteral("/download?list=<queue|results|favorites|history>&index=<n>"),
            QStringLiteral("/play"), QStringLiteral("/pause"), QStringLiteral("/toggle"),
            QStringLiteral("/skip-next"), QStringLiteral("/skip-prev"),
            QStringLiteral("/seek?time=<ms>"), QStringLiteral("/volume?value=<0-100>"),
            QStringLiteral("/search?keyword=<text>&source=<id>"),
            QStringLiteral("/queue"), QStringLiteral("/playlist"), QStringLiteral("/favorites"),
            QStringLiteral("/play-index?index=<n>"),
            QStringLiteral("/logs?lines=<n>&filter=<关键字>&download=1"),
            QStringLiteral("/playlists"), QStringLiteral("/discovery"), QStringLiteral("/results"),
            QStringLiteral("/accounts"), QStringLiteral("/settings"), QStringLiteral("/lyrics"),
            QStringLiteral("/history"), QStringLiteral("/play-result?index=<n>"),
            QStringLiteral("/open-playlist?id=<uid>"), QStringLiteral("/open-discovery?id=<uid>"),
            QStringLiteral("/refresh"), QStringLiteral("/refresh-discovery"),
            QStringLiteral("/")
        }));
        respond(socket, 200, QStringLiteral("application/json; charset=utf-8"),
                QJsonDocument(h).toJson(QJsonDocument::Compact));
        return;
    }
    if (path == QLatin1String("/queue") || path == QLatin1String("/playlist") ||
        path == QLatin1String("/favorites") || path == QLatin1String("/history")) {
        if (path == QLatin1String("/playlist")) {
            respond(socket, 200, QStringLiteral("application/json; charset=utf-8"),
                    jsonArrayBody(playlistArray(app, app->playlists()->playlists())));
            return;
        }
        QVector<Song> songs;
        if (path == QLatin1String("/queue")) songs = app->queue()->songs();
        else if (path == QLatin1String("/favorites")) songs = Library::instance()->favorites();
        else songs = Library::instance()->history(200);
        QJsonArray arr;
        const int current = path == QLatin1String("/queue") ? app->currentQueueIndex() : -1;
        for (int i = 0; i < songs.size(); ++i) {
            QJsonObject o = songObject(app, songs.at(i), i);
            if (path == QLatin1String("/queue")) o.insert(QStringLiteral("current"), i == current);
            arr.append(o);
        }
        respond(socket, 200, QStringLiteral("application/json; charset=utf-8"), jsonArrayBody(arr));
        return;
    }

    QString msg = QStringLiteral("OK");
    if (path == QLatin1String("/play")) {
        if (!app->playing()) app->togglePause();
    } else if (path == QLatin1String("/pause")) {
        if (app->playing()) app->togglePause();
    } else if (path == QLatin1String("/toggle")) {
        app->togglePause();
    } else if (path == QLatin1String("/skip-next")) {
        app->next();
    } else if (path == QLatin1String("/skip-prev")) {
        app->previous();
    } else if (path == QLatin1String("/play-index")) {
        // 网页队列里点某一行：按队列下标播放，越界直接拒绝（不要静默播第 0 首）
        const int index = query.queryItemValue(QStringLiteral("index")).toInt();
        if (index < 0 || index >= app->queue()->songs().size()) {
            respond(socket, 400, QStringLiteral("application/json; charset=utf-8"),
                    "{\"error\":\"index out of range\"}");
            return;
        }
        app->playQueue(index);
        msg = QStringLiteral("playing index ") + QString::number(index);
    } else if (path == QLatin1String("/play-result")) {
        // 网页搜索结果 / 歌单详情里点某一行：按当前结果集下标播放
        const int index = query.queryItemValue(QStringLiteral("index")).toInt();
        if (index < 0 || index >= app->results()->songs().size()) {
            respond(socket, 400, QStringLiteral("application/json; charset=utf-8"),
                    "{\"error\":\"index out of range\"}");
            return;
        }
        app->playResult(index);
        msg = QStringLiteral("playing result ") + QString::number(index);
    } else if (path == QLatin1String("/open-playlist") ||
               path == QLatin1String("/open-discovery")) {
        // 必须 FullyDecoded：歌单 uid 形如 "qq:4"，网页用 encodeURIComponent 发过来是
        // "qq%3A4"，默认的 PrettyDecoded 不会解开 %3A，查不到歌单 → 详情永远是 0 首
        const QString uid = query.queryItemValue(QStringLiteral("id"), QUrl::FullyDecoded);
        if (uid.isEmpty()) {
            respond(socket, 400, QStringLiteral("application/json; charset=utf-8"),
                    "{\"error\":\"missing id\"}");
            return;
        }
        if (path == QLatin1String("/open-playlist")) app->loadPlaylist(uid);
        else app->openDiscoveryPlaylist(uid);
        msg = QStringLiteral("loading playlist");
    } else if (path == QLatin1String("/refresh") ||
               path == QLatin1String("/refresh-discovery")) {
        if (path == QLatin1String("/refresh")) app->refreshPlaylists();
        else app->loadDiscovery(QString());
        msg = QStringLiteral("refreshing");
    } else if (path == QLatin1String("/seek")) {
        app->seek(query.queryItemValue(QStringLiteral("time")).toLongLong());
    } else if (path == QLatin1String("/volume")) {
        app->setVolume(query.queryItemValue(QStringLiteral("value")).toInt());
    } else if (path == QLatin1String("/search")) {
        app->search(query.queryItemValue(QStringLiteral("keyword"), QUrl::FullyDecoded),
                    query.queryItemValue(QStringLiteral("source"), QUrl::FullyDecoded));
        msg = QStringLiteral("search started");
    } else {
        respond(socket, 404, QStringLiteral("application/json; charset=utf-8"),
                "{\"error\":\"unknown endpoint, see /help\"}");
        return;
    }
    QJsonObject result;
    result.insert(QStringLiteral("result"), msg);
    respond(socket, 200, QStringLiteral("application/json; charset=utf-8"),
            QJsonDocument(result).toJson(QJsonDocument::Compact));
}

void OpenApiServer::abortStreamsForSocket(QTcpSocket *socket)
{
    auto it = m_streams.find(socket);
    if (it == m_streams.end()) return;
    QNetworkReply *reply = it.value();
    m_streams.erase(it);
    if (reply) {
        // 断开 readyRead/finished，abort 触发的 finished 不再回写已断开的 socket
        reply->disconnect();
        reply->abort();
        reply->deleteLater();
    }
}

void OpenApiServer::handleStream(QTcpSocket *socket, const QByteArray &request)
{
    const QString firstLine = QString::fromUtf8(request.left(request.indexOf('\r')));
    const QStringList parts = firstLine.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() < 2) {
        respond(socket, 400, QStringLiteral("text/plain; charset=utf-8"), "bad request");
        return;
    }
    // 网页 <audio> 的 src 带 uid=歌的 uid（如 netease:123），用于定位歌曲。
    const QUrlQuery query(QUrl(parts.at(1)));
    const QString uid = query.queryItemValue(QStringLiteral("uid"), QUrl::FullyDecoded);

    // 找歌：优先按 uid 在播放队列里找；找不到（如从搜索结果/歌单详情直接播放、
    // 不在队列）回退 App 当前曲。都不行才报 503。
    AppController *app = AppController::instance();
    Song song;
    bool found = false;
    if (!uid.isEmpty()) {
        const QVector<Song> &v = app->queue()->songs();
        for (const Song &s : v) {
            if (s.uid == uid) { song = s; found = true; break; }
        }
    }
    if (!found) {
        song = PlayerController::instance()->current();
        found = !song.uid.isEmpty();
    }
    if (!found) {
        respond(socket, 503, QStringLiteral("text/plain; charset=utf-8"),
                "当前没有正在播放的音源");
        return;
    }

    // 命中未过期缓存直接用；浏览器拖进度条会对同一 src 反复发 Range 请求，
    // 不缓存的话每次 seek 都要调一次取链 API。
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto cit = m_streamCache.constFind(song.uid);
    if (cit != m_streamCache.constEnd() && cit->expiresAt > now && cit->p.ok) {
        startStreamFromPlayable(socket, request, song, cit->p, true);
        return;
    }
    resolveStream(socket, request, song);
}

void OpenApiServer::resolveStream(QTcpSocket *socket, const QByteArray &request, const Song &song)
{
    QPointer<QTcpSocket> sockGuard(socket);
    const QString quality = AppController::instance()->quality();
    SourceManager::instance()->resolve(song, quality, [this, sockGuard, song, request](const Playable &p) {
        if (!sockGuard) return;  // 取链期间浏览器已断开
        if (!p.ok || p.url.isEmpty() || !p.url.isValid()) {
            respond(sockGuard, 503, QStringLiteral("text/plain; charset=utf-8"),
                    QStringLiteral("音源解析失败：%1").arg(p.message).toUtf8());
            return;
        }
        // 清理过期项；缓存上限 8 首（正常只有当前在听的几首会留在这）
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (auto it = m_streamCache.begin(); it != m_streamCache.end();) {
            if (it->expiresAt <= now) it = m_streamCache.erase(it); else ++it;
        }
        if (m_streamCache.size() >= 8) m_streamCache.clear();
        m_streamCache.insert(song.uid, {p, now + 10 * 60 * 1000});
        startStreamFromPlayable(sockGuard.data(), request, song, p, false);
    });
}

void OpenApiServer::startStreamFromPlayable(QTcpSocket *socket, const QByteArray &request,
                                            const Song &song, const Playable &p, bool fromCache)
{
    // 用与业务请求一致的策略构造上游请求：跟随重定向、手动管理 Cookie（防盗链头
    // 由 sources.json 声明、存进 Playable.headers，必须原样带上，否则 CDN 直接 403）。
    QNetworkRequest req(p.url);
#if QT_VERSION >= QT_VERSION_CHECK(5, 9, 0)
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
#else
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
#endif
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    for (auto it = p.headers.constBegin(); it != p.headers.constEnd(); ++it) {
        const QByteArray value = it.value().toString().toUtf8();
        if (!value.trimmed().isEmpty()) req.setRawHeader(it.key().toUtf8(), value);
    }
    // 浏览器 <audio> 拖动进度会发 Range: bytes=N-，透传给上游才能保证 Seek 真正生效
    const QByteArray range = headerValue(request, "Range");
    if (!range.isEmpty()) req.setRawHeader("Range", range);

    QNetworkReply *reply = HttpClient::instance()->openStream(req);
    QPointer<QNetworkReply> guard(reply);
    QPointer<QTcpSocket> sockGuard(socket);
    // 同一 socket 重复请求（拖动进度/切歌）必须先中止旧流，否则两条 reply 同时往
    // 一个 socket 写，音频会交错且旧流永远不释放。
    abortStreamsForSocket(socket);
    m_streams.insert(socket, reply);
    auto headersSent = std::make_shared<bool>(false);
    auto retried = std::make_shared<bool>(false);

    // 背压：socket 待写缓冲超过 1MB 就暂停搬运，等 bytesWritten 再继续，
    // 避免上游一直 readyRead 把整个内存吃满（歌词/元数据的 QNAM 缓冲有限，但音频是长流）。
    auto drain = [guard, sockGuard]() {
        if (!guard || !sockGuard) return;
        while (sockGuard->bytesToWrite() < (1 << 20) && guard->bytesAvailable() > 0) {
            const QByteArray chunk = guard->read(64 * 1024);
            if (chunk.isEmpty()) break;
            sockGuard->write(chunk);
        }
        sockGuard->flush();
    };

    connect(reply, &QNetworkReply::readyRead, this, [=]() {
        if (!guard || !sockGuard) return;
        if (!*headersSent) {
            *headersSent = true;
            int status = guard->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status <= 0) status = 200;
            // 401/403/404/410 = 直链被 CDN 拒绝（防盗链过期等）。缓存的直链提前失效
            // 是常态 → 清缓存重取一次新鲜链；只重试一次，新鲜链仍被拒说明是音源
            // 本身的问题，重试无意义。其他状态码（如 416 Range 越界）原样转发。
            const bool linkRejected = status == 401 || status == 403
                                   || status == 404 || status == 410;
            if (linkRejected) {
                if (fromCache && !*retried && sockGuard) {
                    *retried = true;
                    m_streamCache.remove(song.uid);
                    abortStreamsForSocket(socket);
                    resolveStream(socket, request, song);
                } else {
                    abortStreamsForSocket(socket);
                    respond(sockGuard, 502, QStringLiteral("text/plain; charset=utf-8"),
                            QStringLiteral("音源拒绝访问（HTTP %1）").arg(status).toUtf8());
                }
                return;
            }
            // 状态码文本只需放行浏览器 recognizes 的 200/206；其余按 200 处理也能播
            const QByteArray ctype = guard->header(QNetworkRequest::ContentTypeHeader).toByteArray();
            const QByteArray clen = guard->header(QNetworkRequest::ContentLengthHeader).toByteArray();
            const QByteArray crange = guard->rawHeader("Content-Range");
            const char *reason = status == 206 ? "Partial Content" : "OK";
            QByteArray h = "HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\n";
            h += "Content-Type: " + (ctype.isEmpty() ? QByteArray("audio/mpeg") : ctype) + "\r\n";
            if (!clen.isEmpty()) h += "Content-Length: " + clen + "\r\n";
            if (!crange.isEmpty()) h += "Content-Range: " + crange + "\r\n";
            h += "Accept-Ranges: bytes\r\n";
            h += "Cache-Control: no-store\r\n";
            h += "Connection: close\r\n";
            // 同源页面直接 <audio src="/stream">，无需 CORS 头；但回显一下便于调试工具读取
            const QByteArray origin = m_origins.value(sockGuard.data());
            if (!origin.isEmpty() && isLoopbackOrigin(origin))
                h += "Access-Control-Allow-Origin: " + origin + "\r\n";
            h += "\r\n";
            sockGuard->write(h);
        }
        drain();
    });
    connect(socket, &QTcpSocket::bytesWritten, this, [=]() { drain(); });
    connect(reply, &QNetworkReply::finished, this, [=]() {
        if (!guard) return;
        if (*headersSent && sockGuard) {
            sockGuard->flush();
            sockGuard->disconnectFromHost();
        }
        if (guard) guard->deleteLater();
        m_streams.remove(socket);
    });
}

void OpenApiServer::handleDownload(QTcpSocket *socket, const QByteArray &request)
{
    const QString firstLine = QString::fromUtf8(request.left(request.indexOf('\r')));
    const QStringList parts = firstLine.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() < 2) {
        respond(socket, 400, QStringLiteral("application/json; charset=utf-8"),
                "{\"error\":\"bad request\"}");
        return;
    }
    const QUrl reqUrl(parts.at(1));
    const QUrlQuery query(reqUrl);
    const QString list = query.queryItemValue(QStringLiteral("list"), QUrl::FullyDecoded);
    bool ok = false;
    const int index = query.queryItemValue(QStringLiteral("index")).toInt(&ok);

    Song song;
    if (!ok || !songFromList(list, index, AppController::instance(), &song)) {
        respond(socket, 400, QStringLiteral("application/json; charset=utf-8"),
                "{\"error\":\"invalid list or index\"}");
        return;
    }

    const QString quality = AppController::instance()->quality();
    QPointer<QTcpSocket> sockGuard(socket);
    SourceManager::instance()->resolve(song, quality, [this, sockGuard, song](const Playable &p) {
        if (!sockGuard) return;  // 取链期间浏览器已断开
        if (!p.ok || p.url.isEmpty() || !p.url.isValid()) {
            respond(sockGuard, 503, QStringLiteral("text/plain; charset=utf-8"),
                    QStringLiteral("无可下载音源：%1").arg(p.message).toUtf8());
            return;
        }
        // 扩展名按解析出的真实直链定（flac/m4a 不能存成 mp3），与 App 内下载一致
        const QString fileName = downloadFileName(song, p.url);
        QNetworkRequest req(p.url);
#if QT_VERSION >= QT_VERSION_CHECK(5, 9, 0)
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
#else
        req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
#endif
        req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
        for (auto it = p.headers.constBegin(); it != p.headers.constEnd(); ++it) {
            const QByteArray value = it.value().toString().toUtf8();
            if (!value.trimmed().isEmpty()) req.setRawHeader(it.key().toUtf8(), value);
        }
        streamWithAttachment(sockGuard.data(), req, fileName);
    });
}

// 与 handleStream 同构的字节转发，但响应头带 Content-Disposition: attachment，
// 浏览器收到后另存为文件而不是用 <audio> 播放。同样带 1MB 背压，避免整首 FLAC 驻留内存。
void OpenApiServer::streamWithAttachment(QTcpSocket *socket, const QNetworkRequest &req,
                                          const QString &fileName)
{
    QNetworkReply *reply = HttpClient::instance()->openStream(req);
    QPointer<QNetworkReply> guard(reply);
    QPointer<QTcpSocket> sockGuard(socket);
    // 同一 socket 重复请求（拖动进度/切歌）必须先中止旧流，否则两条 reply 同时往
    // 一个 socket 写，音频会交错且旧流永远不释放。
    abortStreamsForSocket(socket);
    m_streams.insert(socket, reply);
    auto headersSent = std::make_shared<bool>(false);

    auto drain = [guard, sockGuard]() {
        if (!guard || !sockGuard) return;
        while (sockGuard->bytesToWrite() < (1 << 20) && guard->bytesAvailable() > 0) {
            const QByteArray chunk = guard->read(64 * 1024);
            if (chunk.isEmpty()) break;
            sockGuard->write(chunk);
        }
        sockGuard->flush();
    };

    connect(reply, &QNetworkReply::readyRead, this, [=]() {
        if (!guard || !sockGuard) return;
        if (!*headersSent) {
            *headersSent = true;
            int status = guard->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status <= 0) status = 200;
            const QByteArray ctype = guard->header(QNetworkRequest::ContentTypeHeader).toByteArray();
            const QByteArray clen = guard->header(QNetworkRequest::ContentLengthHeader).toByteArray();
            const char *reason = status == 200 ? "OK" : status == 206 ? "Partial Content" : "OK";
            QByteArray h = "HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\n";
            h += "Content-Type: " + (ctype.isEmpty() ? QByteArray("application/octet-stream") : ctype) + "\r\n";
            if (!clen.isEmpty()) h += "Content-Length: " + clen + "\r\n";
            // RFC 5987：filename*=UTF-8''<percent-encoded> 支持中文名；同时给 ASCII 兜底
            const QByteArray asciiName = QFileInfo(fileName).fileName().toUtf8();
            const QByteArray encoded = QUrl::toPercentEncoding(fileName);
            h += "Content-Disposition: attachment; filename=\"" + asciiName
                 + "\"; filename*=UTF-8''" + encoded + "\r\n";
            h += "Accept-Ranges: bytes\r\n";
            h += "Cache-Control: no-store\r\n";
            h += "Connection: close\r\n\r\n";
            sockGuard->write(h);
        }
        drain();
    });
    connect(socket, &QTcpSocket::bytesWritten, this, [=]() { drain(); });
    connect(reply, &QNetworkReply::finished, this, [=]() {
        if (!guard) return;
        if (sockGuard) {
            if (!*headersSent) {
                // 上游在首块数据前就失败（直链过期/防盗链 403 等）：回一个明确错误，
                // 否则隐藏 iframe 的 onload 一直不触发，下载按钮转圈到 15s 超时。
                respond(sockGuard, 502, QStringLiteral("text/plain; charset=utf-8"),
                        QStringLiteral("下载失败：上游未返回数据").toUtf8());
            } else {
                sockGuard->flush();
                sockGuard->disconnectFromHost();
            }
        }
        if (guard) guard->deleteLater();
        m_streams.remove(socket);
    });
}

void OpenApiServer::pushSubscribe()
{
    if (m_subscribers.isEmpty()) return;
    const QByteArray data = "event: status\ndata: " + statusJson() + "\n\n";
    for (auto it = m_subscribers.begin(); it != m_subscribers.end();) {
        QTcpSocket *s = *it;
        if (!s || s->state() != QAbstractSocket::ConnectedState) {
            it = m_subscribers.erase(it);
            continue;
        }
        s->write(data);
        s->flush();
        ++it;
    }
}

} // namespace Furui
