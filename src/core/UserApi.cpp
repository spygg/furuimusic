#include "core/QtCompat.h"
#include "UserApi.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRandomGenerator>
#include <QSet>
#include <QTimer>
#include <QUrlQuery>
#include <QVariantMap>
#include <memory>

#include "Aes128.h"
#include "JsonMapper.h"
#include "KugouLoginCrypto.h"
#include "KugouProtocol.h"
#include "Library.h"
#include "Logger.h"
#include "MusicSource.h"
#include "NeteaseCrypto.h"
#include "QqProtocol.h"
#include "RsaPkcs1.h"
#include "Settings.h"
#include "SourceConfig.h"
#include "SourceManager.h"

namespace Furui {

namespace {

QStringList listOf(const QVariant &v)
{
    QStringList out;
    for (const QVariant &x : v.toList()) out << x.toString();
    return out;
}

// Cookie 串里取某个键的值：weapi 的 csrf_token 要与 Cookie 里的 __csrf 双提交一致
QString cookieParam(const QString &cookie, const QString &key)
{
    const QStringList parts = cookie.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QString &p : parts) {
        const QString kv = p.trimmed();
        const int eq = kv.indexOf(QLatin1Char('='));
        if (eq <= 0) continue;
        if (kv.left(eq).compare(key, Qt::CaseInsensitive) == 0)
            return kv.mid(eq + 1).trimmed();
    }
    return QString();
}

// 浏览器 Cookie 里通常自带 __csrf；从 document.cookie 复制时可能缺失（或账号是
// 应用内直连产生）。缺失时生成/复用随机 32 位 hex（与 AuthManager 的
// neteaseCsrfToken 共用同一个 Settings 键，保证两条链路一致）。
QString neteaseCookieWithCsrf(const QString &cookie)
{
    if (!cookieParam(cookie, QStringLiteral("__csrf")).isEmpty())
        return cookie;
    QString csrf = Settings::string(QStringLiteral("neteaseCsrf"));
    if (csrf.isEmpty()) {
        static const char hex[] = "0123456789abcdef";
        for (int i = 0; i < 32; ++i)
            csrf.append(QChar(hex[QRandomGenerator::global()->bounded(16)]));
        Settings::set(QStringLiteral("neteaseCsrf"), csrf);
    }
    return cookie.isEmpty() ? QStringLiteral("__csrf=") + csrf
                            : cookie + QStringLiteral("; __csrf=") + csrf;
}

// http 驱动的默认账号 API 契约（与 src/tools/account_api_server.py 一致）
Endpoint contract(const QString &name)
{
    Endpoint e;
    e.method = QStringLiteral("GET");
    if (name == QLatin1String("verify")) {
        e.path = QStringLiteral("/user/verify");
        e.params = QVariantMap{{QStringLiteral("source"), QStringLiteral("{source}")},
                               {QStringLiteral("cookie"), QStringLiteral("{cookie}")}};
        e.root = QStringLiteral("profile");
        e.fields = QVariantMap{{QStringLiteral("uid"), QStringLiteral("uid")},
                               {QStringLiteral("nickname"), QStringLiteral("nickname")},
                               {QStringLiteral("avatar"), QStringLiteral("avatar")}};
    } else if (name == QLatin1String("profile")) {
        e.path = QStringLiteral("/user/profile");
        e.params = QVariantMap{{QStringLiteral("source"), QStringLiteral("{source}")},
                               {QStringLiteral("cookie"), QStringLiteral("{cookie}")}};
        e.root = QStringLiteral("profile");
        e.fields = QVariantMap{{QStringLiteral("uid"), QStringLiteral("uid")},
                               {QStringLiteral("nickname"), QStringLiteral("nickname")},
                               {QStringLiteral("avatar"), QStringLiteral("avatar")}};
    } else if (name == QLatin1String("playlists")) {
        e.path = QStringLiteral("/user/playlists");
        e.params = QVariantMap{{QStringLiteral("source"), QStringLiteral("{source}")},
                               {QStringLiteral("cookie"), QStringLiteral("{cookie}")},
                               {QStringLiteral("uid"), QStringLiteral("{uid}")},
                               {QStringLiteral("limit"), QStringLiteral("{limit}")},
                               {QStringLiteral("offset"), QStringLiteral("{offset}")}};
        e.root = QStringLiteral("playlists");
        e.fields = QVariantMap{{QStringLiteral("id"), QStringLiteral("id")},
                               {QStringLiteral("title"), QStringLiteral("title")},
                               {QStringLiteral("cover"), QStringLiteral("cover")},
                               {QStringLiteral("count"), QStringLiteral("count")},
                               {QStringLiteral("owner"), QStringLiteral("owner")}};
    } else if (name == QLatin1String("favorites")) {
        e.path = QStringLiteral("/user/favorites");
        e.params = QVariantMap{{QStringLiteral("source"), QStringLiteral("{source}")},
                               {QStringLiteral("cookie"), QStringLiteral("{cookie}")},
                               {QStringLiteral("uid"), QStringLiteral("{uid}")},
                               {QStringLiteral("limit"), QStringLiteral("{limit}")}};
        e.root = QStringLiteral("songs");
        e.fields = QVariantMap{{QStringLiteral("id"), QStringLiteral("id")},
                               {QStringLiteral("title"), QStringLiteral("title")},
                               {QStringLiteral("artist"), QStringLiteral("artist")},
                               {QStringLiteral("album"), QStringLiteral("album")},
                               {QStringLiteral("cover"), QStringLiteral("cover")},
                               {QStringLiteral("duration"), QStringLiteral("duration")},
                               {QStringLiteral("durationScale"), 1}};
    } else if (name == QLatin1String("playlistSongs")) {
        e.path = QStringLiteral("/user/playlistSongs");
        e.params = QVariantMap{{QStringLiteral("source"), QStringLiteral("{source}")},
                               {QStringLiteral("cookie"), QStringLiteral("{cookie}")},
                               {QStringLiteral("uid"), QStringLiteral("{uid}")},
                               {QStringLiteral("id"), QStringLiteral("{id}")},
                               {QStringLiteral("limit"), QStringLiteral("{limit}")}};
        e.root = QStringLiteral("songs");
        e.fields = QVariantMap{{QStringLiteral("id"), QStringLiteral("id")},
                               {QStringLiteral("title"), QStringLiteral("title")},
                               {QStringLiteral("artist"), QStringLiteral("artist")},
                               {QStringLiteral("album"), QStringLiteral("album")},
                               {QStringLiteral("cover"), QStringLiteral("cover")},
                               {QStringLiteral("duration"), QStringLiteral("duration")},
                               {QStringLiteral("durationScale"), 1}};
    }
    return e;
}

// 网易云内置端点（代码内置，配置文件只用于覆盖；避免 qrc/配置缺失时功能失效）
Endpoint neteaseContract(const QString &name)
{
    Endpoint e;
    e.method = QStringLiteral("POST");
    if (name == QLatin1String("profile")) {
        e.path = QStringLiteral("/api/nuser/account/get");
        e.root = QStringLiteral("profile");
        e.extra = QVariantMap{{QStringLiteral("forwardMethod"), QStringLiteral("GET")}};
        e.fields = QVariantMap{{QStringLiteral("uid"), QStringLiteral("userId")},
                               {QStringLiteral("nickname"), QStringLiteral("nickname")},
                               {QStringLiteral("avatar"), QStringLiteral("avatarUrl")}};
    } else if (name == QLatin1String("playlists")) {
        e.path = QStringLiteral("/api/user/playlist");
        e.params = QVariantMap{{QStringLiteral("uid"), QStringLiteral("{uid}")},
                               {QStringLiteral("limit"), QStringLiteral("{limit}")},
                               {QStringLiteral("offset"), QStringLiteral("{offset}")}};
        e.root = QStringLiteral("playlist");
        e.extra = QVariantMap{{QStringLiteral("forwardMethod"), QStringLiteral("POST")}};
        e.fields = QVariantMap{{QStringLiteral("id"), QStringLiteral("id")},
                               {QStringLiteral("title"), QStringLiteral("name")},
                               {QStringLiteral("cover"), QStringLiteral("coverImgUrl")},
                               {QStringLiteral("count"), QStringLiteral("trackCount")},
                               {QStringLiteral("owner"), QStringLiteral("creator.nickname")}};
    } else if (name == QLatin1String("playlistSongs") || name == QLatin1String("favorites")) {
        e.path = QStringLiteral("/api/v3/playlist/detail");
        e.params = QVariantMap{{QStringLiteral("id"), QStringLiteral("{id}")},
                               {QStringLiteral("n"), QStringLiteral("{limit}")},
                               {QStringLiteral("s"), QStringLiteral("8")}};
        e.root = QStringLiteral("playlist.tracks");
        e.extra = QVariantMap{{QStringLiteral("forwardMethod"), QStringLiteral("POST")},
                              {QStringLiteral("fullIdsPath"), QStringLiteral("playlist.trackIds")},
                              {QStringLiteral("fillEndpoint"), QStringLiteral("songDetail")},
                              // 网易云 /api/song/detail 实测一次最多回 201 首（>=202 个 id 会被截断），
                              // 批量必须留在 200 以内，否则每批静默丢歌
                              {QStringLiteral("fillBatch"), 200}};
        e.fields = QVariantMap{{QStringLiteral("id"), QStringLiteral("id")},
                               {QStringLiteral("title"), QStringLiteral("name")},
                               {QStringLiteral("artist"), QStringLiteral("ar[].name")},
                               {QStringLiteral("album"), QStringLiteral("al.name")},
                               {QStringLiteral("cover"), QStringLiteral("al.picUrl")},
                               {QStringLiteral("duration"), QStringLiteral("dt")},
                               {QStringLiteral("vip"), QStringLiteral("fee")},
                               {QStringLiteral("vipValues"), QVariantList{1, 4, 8}},
                               {QStringLiteral("durationScale"), 1}};
    } else if (name == QLatin1String("songDetail")) {
        // 批量歌曲详情：playlist.tracks 只有预览，完整曲目靠 trackIds + 这个端点补齐。
        // 注意 /api/song/detail 用的是老字段（artists/album/duration），不是 v3 的 ar/al/dt。
        e.method = QStringLiteral("GET");
        e.path = QStringLiteral("/api/song/detail");
        e.params = QVariantMap{{QStringLiteral("ids"), QStringLiteral("[{ids}]")}};
        e.root = QStringLiteral("songs");
        e.extra = QVariantMap{{QStringLiteral("forwardMethod"), QStringLiteral("GET")}};
        e.fields = QVariantMap{{QStringLiteral("id"), QStringLiteral("id")},
                               {QStringLiteral("title"), QStringLiteral("name")},
                               {QStringLiteral("artist"), QStringLiteral("artists[].name")},
                               {QStringLiteral("album"), QStringLiteral("album.name")},
                               {QStringLiteral("cover"), QStringLiteral("album.picUrl")},
                               {QStringLiteral("albumId"), QStringLiteral("album.id")},
                               {QStringLiteral("duration"), QStringLiteral("duration")},
                               {QStringLiteral("vip"), QStringLiteral("fee")},
                               {QStringLiteral("vipValues"), QVariantList{1, 4, 8}},
                               {QStringLiteral("durationScale"), 1}};
    }
    return e;
}

HttpClient::Reply failure(const QString &message)
{
    HttpClient::Reply r;
    r.error = message;
    return r;
}

// 由 AuthManager 原生实现二维码登录的平台（新增时同步改 AuthManager::startQrLogin 的分支）
bool hasNativeQrLogin(const QString &sourceId)
{
    // 咪咕 2026-11 起也走内置扫码（passport.migu.cn 的 qrcWeb 接口），酷我走微信开放平台，一并算原生
    // 汽水 2026-11：官方 passport/web 出码链路对浏览器常规头可直连，客户端内建「直接扫码」；
    // 2026-11-14 起歌单同步也内置直连（/luna/me/playlist，web 参数免签名），两者都不需要自建服务
    return sourceId == QLatin1String("qq") || sourceId == QLatin1String("kugou")
           || sourceId == QLatin1String("migu") || sourceId == QLatin1String("kuwo")
           || sourceId == QLatin1String("qishui");
}

} // namespace

UserApi *UserApi::instance()
{
    static UserApi *api = new UserApi();
    return api;
}

UserApi::UserApi(QObject *parent) : QObject(parent)
{
    // 两套加密都在启动时自检：Aes128 供酷狗/咪咕等登录与加密端点，
    // NeteaseCrypto 供 weapi（扫码/密码登录 + 歌单收藏同步）。坏了要当场知道，
    // 而不是等用户扫码无反应时才发现。原先只有前者自检，weapi 从未验证。
    if (!Aes128::selfTest())
        qWarning("[FuruiMusic] AES-128 self test failed: kugou/migu crypto will not work");
    if (!Netease::selfTest())
        qWarning("[FuruiMusic] weapi self test failed: netease login/sync will not work");
    if (!RsaPkcs1::selfTest())
        qWarning("[FuruiMusic] RSA self test failed: migu password login will not work");
    if (!KugouLoginCrypto::selfTest())
        qWarning("[FuruiMusic] kugou login crypto self test failed: password login will not work");
}

UserApiConfig UserApi::config(const QString &sourceId) const
{
    UserApiConfig c = SourceConfig::instance()->source(sourceId).userApi;
    // 网易云是内置实现，即使配置文件缺失也不应退化成外部服务
    if (sourceId == QLatin1String("netease") && c.driver.isEmpty())
        c.driver = QStringLiteral("netease");

    const QString perSource = Settings::string(QStringLiteral("accountApiBase/") + sourceId);
    const QString global = Settings::string(QStringLiteral("accountApiBase"));
    const QString base = perSource.isEmpty() ? global : perSource;
    const QString driverOverride = Settings::string(QStringLiteral("accountApiDriver/") + sourceId);

    if (!driverOverride.isEmpty()) c.driver = driverOverride;
    if (!base.isEmpty() && (c.driver.isEmpty() || c.driver == QLatin1String("http")
                            || driverOverride == QLatin1String("http"))) {
        c.base = base;
        c.driver = QStringLiteral("http");
    }
    return c;
}

bool UserApi::available(const QString &sourceId) const
{
    const UserApiConfig c = config(sourceId);
    if (c.driver == QLatin1String("netease")) return true;
    if (c.driver == QLatin1String("direct"))
        return !SourceConfig::instance()->source(sourceId).base.trimmed().isEmpty();
    if (c.driver == QLatin1String("http")) return !c.base.trimmed().isEmpty();
    return false;
}

QString UserApi::statusOf(const QString &sourceId) const
{
    const UserApiConfig c = config(sourceId);
    if (c.driver == QLatin1String("netease"))
        return QStringLiteral("内置网易云账号接口（登录态 + linuxapi 签名）");
    if (c.driver == QLatin1String("direct"))
        return QStringLiteral("内置直连账号接口（用登录态直接请求 %1 官方接口）")
                   .arg(SourceConfig::instance()->nameOf(sourceId));
    if (c.driver == QLatin1String("http") && !c.base.trimmed().isEmpty())
        return QStringLiteral("账号 API 服务：") + c.base;
    // 有内置扫码、但既没配账号 API 服务也没有内置直连的平台，不该被说成「必须部署服务」
    if (hasNativeQrLogin(sourceId))
        return QStringLiteral("未配置账号 API 服务：该平台可直接用内置方式登录，登录后的歌单同步暂不可用。");
    // 酷我/汽水这类既没有可用登录链路、也没有账号接口的平台：让用户「改用网易云」没有意义。
    // 这里只讲账号接口，登录方式的解释交给 qrUnavailableReason，两段话不要互相重复
    return QStringLiteral("该平台未内置账号接口：歌单与收藏同步需要在设置里配置账号 API 服务。");
}

QStringList UserApi::methods(const QString &sourceId) const
{
    // 登录方式以 sources.json 的 login.methods 为唯一事实来源：qrcode / password / phone。
    // 原生二维码（网易云/QQ/酷狗）与账号 API 服务声明的额外方式由这里统一吐给 UI，
    // 不再依赖已被清掉的 cookie 登录。
    const SourceDesc desc = SourceConfig::instance()->source(sourceId);
    QStringList out;
    for (const QString &m : desc.login.methods) {
        const QString mm = m.toLower();
        if ((mm == QLatin1String("qrcode") || mm == QLatin1String("password")
             || mm == QLatin1String("phone")) && !out.contains(mm))
            out << mm;
    }
    // 配置了账号 API 服务（driver=http）且声明了 extraMethods 时，也把它当成可用方式。
    // 必须限定 driver=http：汽水这类内置直连平台（driver=direct）把 qrcode 留在
    // extraMethods 里只是给自建服务用的，无条件并入会让官方 passport 扫码已下线的
    // 汽水在界面上重新出现「二维码」页签，用户点进去只能白等。
    const UserApiConfig c = config(sourceId);
    if (c.driver == QLatin1String("http") && !c.base.trimmed().isEmpty()) {
        for (const QString &m : c.extraMethods) {
            const QString mm = m.toLower();
            if ((mm == QLatin1String("qrcode") || mm == QLatin1String("phone")) && !out.contains(mm))
                out << mm;
        }
    }
    return out;
}

QString UserApi::loginUnavailableReason(const QString &sourceId) const
{
    if (sourceId == QLatin1String("kuwo")) {
        return QStringLiteral(
            "酷我的登录服务器 passport.kuwo.cn 整站 502，但站点真正的登录网关是 "
            "wapi.kuwo.cn（图形验证码 + 账号密码 / 手机短信 / 微信扫码）。"
            "本应用已按该网关内置三种登录方式；搜索与播放不受影响。"
            "要把「我的歌单/收藏」同步进来，仍需配置账号 API 服务。");
    }
    if (sourceId == QLatin1String("qishui")) {
        return QStringLiteral(
            "汽水音乐已内置扫码登录（官方 passport 出码链路直连）与「我的歌单 / 收藏」同步"
            "（用登录态 Cookie 直连 /luna/me/playlist 等 web 账号接口），两件事都不需要配置账号 API 服务。"
            "仅密码 / 账号密码登录不可用；扫码确认后会自动同步，也可在官网登录页登录后导入 Cookie。");
    }
    return QStringLiteral("该平台暂无可用的应用内登录方式。");
}

QString UserApi::qrUnavailableReason(const QString &sourceId) const
{
    if (methods(sourceId).contains(QStringLiteral("qrcode"))) return QString();
    // 2026-11-07 逐家实测线上接口后的结论：这三家当前拿不到「扫码后一定能登录」的证据，
    // 与其出一张扫了没反应的码，不如把卡在哪一步说清楚
    const QString apiHint = QStringLiteral("请在「设置」里配置自建账号 API 服务"
                                          "（src/tools/account_api_server.py）后同步歌单与收藏。");
    if (sourceId == QLatin1String("kuwo"))
        return QStringLiteral("酷我的扫码只能走微信：网页端「微信」图标打开的是开放平台 "
                              "snsapi_login（appid wx41c1275bb3e28427），回调落在 "
                              "i.kuwo.cn/US/platform/WeixinCallback.jsp。应用已内置这条链路；"
                              "QQ / 微博回调是 HTML 弹窗，需要内嵌浏览器，故未内置。") + apiHint;
    if (sourceId == QLatin1String("qishui"))
        // 汽水：官方 passport 出码链路已内建（出码/轮询走 api.qishui.com/passport/web/*），
        // 扫码可用；歌单同步另走内置直连账号端点，两者都不依赖自建服务
        return QStringLiteral("");

    return QStringLiteral("该平台未配置二维码登录接口，请在「设置」里配置实现了扫码端点的账号 API 服务。");
}

Endpoint UserApi::endpoint(const QString &sourceId, const QString &name) const
{
    const UserApiConfig c = config(sourceId);
    const Endpoint configured = c.endpoints.value(name);
    if (configured.valid()) return configured;
    if (c.driver == QLatin1String("netease")) return neteaseContract(name);
    if (c.driver == QLatin1String("http")) return contract(name);
    return Endpoint();
}

QVariantMap UserApi::vars(const QString &sourceId, const QString &cookie) const
{
    QVariantMap v;
    v.insert(QStringLiteral("source"), sourceId);
    v.insert(QStringLiteral("cookie"), cookie);
    const QVector<Account> accounts = Library::instance()->accounts();
    for (const Account &a : accounts) {
        if (a.source == sourceId) {
            v.insert(QStringLiteral("uid"), a.uid);
            v.insert(QStringLiteral("token"), a.token);
            break;
        }
    }
    v.insert(QStringLiteral("limit"), QString::number(Settings::integer(QStringLiteral("pageSize"), 30) * 3));
    v.insert(QStringLiteral("offset"), QStringLiteral("0"));
    v.insert(QStringLiteral("id"), QString());
    v.insert(QStringLiteral("favoriteId"), QString());
    if (config(sourceId).driver == QLatin1String("direct") && sourceId == QLatin1String("qq")) {
        // QQ 官方接口要求这三个参数从登录 Cookie 里现算：g_tk=hash33(登录 key)，
        // hostuin/musickey 分别是数字号与 qqmusic_key（Cookie 里没有时退回已保存的 uid）
        QString uin = cookieValue(cookie, {QStringLiteral("uin"), QStringLiteral("musicid")});
        if (uin.isEmpty()) uin = v.value(QStringLiteral("uid")).toString();
        v.insert(QStringLiteral("uin"), Qq::numericUin(uin));
        v.insert(QStringLiteral("musickey"), cookieValue(cookie, {QStringLiteral("qqmusic_key"),
                                                                 QStringLiteral("qm_keyst")}));
        v.insert(QStringLiteral("gtk"), Qq::gTk(cookie));
    }
    if (sourceId == QLatin1String("kugou")) {
        // 设备公共参数与登录态两项（kgToken/kgUserid）都从扫码存下的 Cookie 摊出来；
        // 网关接口不认 Cookie 头，这两个值是当参数送并进签名的
        Kugou::addDeviceVars(&v);
        Kugou::addAuthVars(&v, cookie);
    }
    if (sourceId == QLatin1String("kuwo")) {
        // 酷我 www 接口把 csrf 当校验头。开放源码里它取自一个固定的 Hm_Iuvt_* 会话 Cookie
        // （形如 7 位数字），与 kw_token 尾段哪种写法才是本机的正确值没有证据可验证：
        // www.kuwo.cn/api/www 的用户数据接口对非浏览器指纹一律回 "The request is illegal!"，
        // 游客态拿不到可比对的响应。这里按 kw_token 尾段填，拿不到就留空由适配器丢头。
        const QString kwToken = cookieValue(cookie, {QStringLiteral("kw_token")});
        if (!kwToken.isEmpty())
            v.insert(QStringLiteral("csrf"), kwToken.section(QLatin1Char('_'), -1));
        const QString uid = cookieValue(cookie, {QStringLiteral("userid"), QStringLiteral("uid")});
        if (!uid.isEmpty()) v.insert(QStringLiteral("uid"), uid);
    }
    return v;
}

void UserApi::call(const QString &sourceId, const QString &name, const QVariantMap &v,
                   const HttpClient::Callback &cb)
{
    const UserApiConfig c = config(sourceId);
    if (!available(sourceId)) {
        if (cb) cb(failure(statusOf(sourceId)));
        return;
    }
    const Endpoint ep = endpoint(sourceId, name);
    if (!ep.valid()) {
        if (cb) cb(failure(QStringLiteral("该平台的账号 API 未实现「%1」接口").arg(name)));
        return;
    }
    if (c.driver == QLatin1String("netease")) callNetease(c, ep, v, cb);
    else if (c.driver == QLatin1String("direct")) callDirect(sourceId, ep, v, cb);
    else callHttp(c, ep, v, cb);
}

// 直连驱动复用平台适配器：base/公共请求头（含 Cookie 模板）与端点渲染都由 MusicSource 负责。
// 变量表以平台适配器的公共变量为底，再用本模块算出的账号变量覆盖，
// 这样直连端点既能用 {cookie}/{limit}，也能用 {page}/{quality} 这些原有占位符。
void UserApi::callDirect(const QString &sourceId, const Endpoint &ep,
                         const QVariantMap &v, const HttpClient::Callback &cb)
{
    MusicSource *s = SourceManager::instance()->source(sourceId);
    MusicSource fallback(SourceConfig::instance()->source(sourceId));
    MusicSource *target = s ? s : &fallback;
    QVariantMap merged = target->baseVars();
    for (auto it = v.constBegin(); it != v.constEnd(); ++it) merged.insert(it.key(), it.value());
    target->call(ep, merged, cb);
}

void UserApi::callNetease(const UserApiConfig &cfg, const Endpoint &ep,
                          const QVariantMap &v, const HttpClient::Callback &cb)
{
    // 2026-11-30：/api/linux/forward 网关已全局失效（桌面 + 真机 curl 实测 502，
    // 合法 linuxapi 加密 body 同样 502，music.163.com 首页 200 正常），同步全部
    // 账号在第一步 profile 就报「Error transferring」。改走登录态校验/收藏同步
    // 已在用的 weapi 通道：ep.path 的 /api/ 换成 /weapi/，参数进 weapiForm，
    // csrf_token 与 Cookie 里的 __csrf 双提交保持一致。
    const QString base = cfg.extra.value(QStringLiteral("forwardBase"))
                             .toString().isEmpty()
        ? QStringLiteral("https://music.163.com")
        : cfg.extra.value(QStringLiteral("forwardBase")).toString();
    const QString cookie = v.value(QStringLiteral("cookie")).toString().trimmed();

    QString webPath = Json::render(ep.path, v);
    webPath.replace(QStringLiteral("/api/"), QStringLiteral("/weapi/"));
    // 账号资料的 weapi 端点带 /w/ 前缀（与登录态校验同端点，实测可用）
    if (webPath == QLatin1String("/weapi/nuser/account/get"))
        webPath = QStringLiteral("/weapi/w/nuser/account/get");
    // weapi 通道的版本号与 api 通道不同：歌单详情 v3→v6、歌曲详情 song→v3
    // （与 NeteaseCloudMusicApi 的 playlist_detail/song_detail 路径一致）
    if (webPath == QLatin1String("/weapi/v3/playlist/detail"))
        webPath = QStringLiteral("/weapi/v6/playlist/detail");
    if (webPath == QLatin1String("/weapi/song/detail"))
        webPath = QStringLiteral("/weapi/v3/song/detail");

    QJsonObject payload = QJsonObject::fromVariantMap(Json::renderMap(ep.params, v));
    // weapi 的歌曲详情不是 linuxapi 的「ids=1,2,3」：必须 c=[{"id":1},…] 且
    // ids=[1,2,3] 都是 JSON 串，缺 c 时服务端一律回「参数错误」（2026-11-30 实测，
    // 整库同步里只有歌单本身能拉到、歌单里的歌全被判定失败就是这个原因）。
    if (webPath == QLatin1String("/weapi/v3/song/detail")) {
        QStringList raw = v.value(QStringLiteral("ids")).toString().split(
            QLatin1Char(','), Qt::SkipEmptyParts);
        QJsonArray idsArr;
        QJsonArray cArr;
        for (QString id : raw) {
            id = id.trimmed();
            const qint64 n = id.toLongLong();
            if (n <= 0) continue;
            idsArr.append(QJsonValue(double(n)));
            QJsonObject one;
            one.insert(QStringLiteral("id"), QJsonValue(double(n)));
            cArr.append(one);
        }
        payload.insert(QStringLiteral("ids"),
                       QString::fromUtf8(QJsonDocument(idsArr).toJson(QJsonDocument::Compact)));
        payload.insert(QStringLiteral("c"),
                       QString::fromUtf8(QJsonDocument(cArr).toJson(QJsonDocument::Compact)));
    }
    payload.insert(QStringLiteral("csrf_token"),
                   cookieParam(cookie, QStringLiteral("__csrf")));

    QVariantMap headers = Json::renderMap(cfg.headers, v);
    const QVariantMap extraHeaders = Json::renderMap(ep.headers, v);
    for (auto it = extraHeaders.constBegin(); it != extraHeaders.constEnd(); ++it)
        headers.insert(it.key(), it.value());
    headers.insert(QStringLiteral("Cookie"), neteaseCookieWithCsrf(cookie));
    headers.insert(QStringLiteral("Content-Type"), QStringLiteral("application/x-www-form-urlencoded"));
    if (!headers.contains(QStringLiteral("User-Agent")))
        headers.insert(QStringLiteral("User-Agent"),
            QStringLiteral("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
                           "(KHTML, like Gecko) Chrome/60.0.3112.90 Safari/537.36"));
    if (!headers.contains(QStringLiteral("Referer")))
        headers.insert(QStringLiteral("Referer"), QStringLiteral("https://music.163.com/"));
    if (!headers.contains(QStringLiteral("Origin")))
        headers.insert(QStringLiteral("Origin"), QStringLiteral("https://music.163.com"));
    for (auto it = headers.begin(); it != headers.end();) {
        if (it.value().toString().trimmed().isEmpty()) it = headers.erase(it);
        else ++it;
    }

    HttpClient::instance()->request(QStringLiteral("POST"), QUrl(base + webPath), headers,
                                    Netease::weapiForm(payload), cb);
}

void UserApi::callHttp(const UserApiConfig &cfg, const Endpoint &ep,
                       const QVariantMap &v, const HttpClient::Callback &cb)
{
    if (cfg.base.trimmed().isEmpty()) {
        if (cb) cb(failure(QStringLiteral("账号 API 服务地址为空")));
        return;
    }
    const QString path = Json::render(ep.path, v);
    QUrl url(path.startsWith(QLatin1String("http"), Qt::CaseInsensitive)
                 ? path : cfg.base + path);
    QVariantMap headers = Json::renderMap(cfg.headers, v);
    const QVariantMap extraHeaders = Json::renderMap(ep.headers, v);
    for (auto it = extraHeaders.constBegin(); it != extraHeaders.constEnd(); ++it)
        headers.insert(it.key(), it.value());
    headers.insert(QStringLiteral("X-Account-Cookie"), v.value(QStringLiteral("cookie")).toString());
    for (auto it = headers.begin(); it != headers.end();) {
        if (it.value().toString().trimmed().isEmpty()) it = headers.erase(it);
        else ++it;
    }

    const QVariantMap params = Json::renderMap(ep.params, v);
    const bool isPost = (ep.method.toUpper() == QLatin1String("POST"));
    QUrlQuery query(url);
    QByteArray body;
    if (isPost && ep.contentType == QLatin1String("json")) {
        body = QJsonDocument(QJsonObject::fromVariantMap(Json::renderMap(ep.jsonBody, v)))
                   .toJson(QJsonDocument::Compact);
        headers.insert(QStringLiteral("Content-Type"), QStringLiteral("application/json"));
    } else if (isPost && ep.contentType == QLatin1String("form")) {
        QUrlQuery form;
        for (auto it = params.constBegin(); it != params.constEnd(); ++it)
            form.addQueryItem(it.key(), it.value().toString());
        body = form.toString(QUrl::FullyEncoded).toUtf8();
        headers.insert(QStringLiteral("Content-Type"),
                       QStringLiteral("application/x-www-form-urlencoded"));
    }
    for (auto it = params.constBegin(); it != params.constEnd(); ++it) {
        if (isPost && ep.contentType == QLatin1String("form")) continue;
        query.addQueryItem(it.key(), it.value().toString());
    }
    url.setQuery(query);
    HttpClient::instance()->request(ep.method, url, headers, body, cb);
}

QJsonValue UserApi::businessRoot(const QString &sourceId, const QString &name,
                                 const HttpClient::Reply &r, QString *error) const
{
    if (!r.ok) {
        if (error) *error = r.error.isEmpty()
            ? QStringLiteral("请求失败（%1）").arg(name) : r.error;
        return QJsonValue();
    }
    const QJsonValue root = Json::rootOf(r.json);
    const QString code = Json::stringAt(root, QStringLiteral("code"));
    if (!code.isEmpty() && code != QLatin1String("200") && code != QLatin1String("0")) {
        if (error) *error = QStringLiteral("%1：%2")
                                .arg(SourceConfig::instance()->nameOf(sourceId),
                                     Json::firstString(root, {QStringLiteral("message"),
                                                              QStringLiteral("msg")}));
        return QJsonValue();
    }
    if (Json::stringAt(root, QStringLiteral("ok")) == QLatin1String("false")) {
        if (error) *error = Json::firstString(root, {QStringLiteral("error"),
                                                     QStringLiteral("message")});
        return QJsonValue();
    }
    // 部分平台外层 code 恒为 0，真实成败写在业务包装里（QQ 的 musicu.fcg 是 req.code）
    const Endpoint ep = endpoint(sourceId, name);
    const QString codePath = ep.extra.value(QStringLiteral("codePath")).toString();
    if (!codePath.isEmpty()) {
        const QString inner = Json::stringAt(root, codePath);
        QStringList ok = listOf(ep.extra.value(QStringLiteral("successValues")));
        if (ok.isEmpty()) ok << QStringLiteral("0") << QStringLiteral("200");
        if (inner.isEmpty()) {
            // 不是所有端点都回状态码：汽水的 /luna/me/playlist 和
            // /luna/playlist/detail 只有 status_info + 数据本体（实测 2026-11），
            // 照「缺状态码即失败」判会把正常回包当成同步失败。
            // 数据本体在就按成功处理；本体也不在才是真的异常（反爬 HTML、
            // 风控拦截页这类），仍然报错，别让空包悄悄变成「0 个歌单」。
            if (!ep.root.isEmpty()) {
                const QJsonValue data = Json::valueAt(root, ep.root);
                if (!data.isUndefined() && !data.isNull())
                    return root;
            }
            if (error) *error = SourceConfig::instance()->nameOf(sourceId)
                + QStringLiteral("：接口未返回业务状态码");
            return QJsonValue();
        }
        if (!ok.contains(inner)) {
            // 平台把「登录态失效」编成自己的错误码（酷狗的 20010/20017），
            // 这类码要直接告诉用户该重新登录，而不是抛一个看不懂的数字
            const QStringList authCodes = listOf(ep.extra.value(QStringLiteral("authCodes")));
            if (authCodes.contains(inner)) {
                if (error) *error = SourceConfig::instance()->nameOf(sourceId)
                    + QStringLiteral("：登录态无效或已过期，请重新扫码登录");
                return QJsonValue();
            }
            QString msg = Json::firstString(root, {
                ep.extra.value(QStringLiteral("messagePath")).toString(),
                QStringLiteral("message"), QStringLiteral("msg")});
            if (msg.isEmpty()) msg = QStringLiteral("接口返回错误码 %1").arg(inner);
            // 端点可以把「这个错误码用户该做什么」写进配置（例如汽水 PC 接口
            // 要求设备签名头），比让用户对着一串英文错误码猜原因强。
            const QString hint = ep.extra.value(QStringLiteral("codeHint")).toString();
            if (!hint.isEmpty()) msg += hint;
            if (error) *error = SourceConfig::instance()->nameOf(sourceId) + QStringLiteral("：") + msg;
            return QJsonValue();
        }
    }
    return root;
}

UserProfile UserApi::parseProfile(const QString &sourceId, const QString &name,
                                  const HttpClient::Reply &r) const
{
    UserProfile p;
    QString error;
    const QJsonValue root = businessRoot(sourceId, name, r, &error);
    if (!root.isObject() && !root.isArray()) { p.message = error; return p; }
    const Endpoint ep = endpoint(sourceId, name);
    const QJsonValue obj = ep.root.isEmpty() ? root : Json::valueAt(root, ep.root);
    p.uid = Json::firstString(obj, {ep.fields.value(QStringLiteral("uid")).toString(),
                                    QStringLiteral("uid"), QStringLiteral("userId")});
    p.nickname = Json::firstString(obj, {ep.fields.value(QStringLiteral("nickname")).toString(),
                                         QStringLiteral("nickname"), QStringLiteral("nick")});
    p.avatar = Json::firstString(obj, {ep.fields.value(QStringLiteral("avatar")).toString(),
                                       QStringLiteral("avatar"), QStringLiteral("avatarUrl")});
    p.ok = !p.uid.isEmpty() || !p.nickname.isEmpty();
    if (!p.ok) p.message = QStringLiteral("登录态已失效，请重新扫码或登录");
    return p;
}

QVector<Playlist> UserApi::parsePlaylists(const QString &sourceId, const QString &name,
                                          const HttpClient::Reply &r) const
{
    QVector<Playlist> out;
    QString error;
    const QJsonValue root = businessRoot(sourceId, name, r, &error);
    if (root.isUndefined() || root.isNull()) return out;
    const Endpoint ep = endpoint(sourceId, name);
    const QJsonArray arr = Json::arrayAt(root, ep.root);
    for (const QJsonValue &v : arr) {
        Playlist p = Json::mapPlaylist(v, ep.fields, sourceId, QStringLiteral("user"));
        if (!p.title.isEmpty()) out << p;
    }
    return out;
}

QVector<Song> UserApi::parseSongs(const QString &sourceId, const QString &name,
                                  const HttpClient::Reply &r) const
{
    QVector<Song> out;
    QString error;
    const QJsonValue root = businessRoot(sourceId, name, r, &error);
    if (root.isUndefined() || root.isNull()) return out;
    const Endpoint ep = endpoint(sourceId, name);
    const QJsonArray arr = Json::arrayAt(root, ep.root);
    for (const QJsonValue &v : arr) {
        Song s = Json::mapSong(v, ep.fields, sourceId);
        if (!s.title.isEmpty()) out << s;
    }
    return out;
}

void UserApi::completePlaylistSongs(const QString &sourceId, const QString &cookie,
                                    const QString &name, const HttpClient::Reply &r, int maxSongs,
                                    const std::function<void(const QVector<Song> &)> &cb)
{
    completePlaylistSongs(sourceId, cookie, name, r, maxSongs, nullptr, cb);
}

void UserApi::completePlaylistSongs(const QString &sourceId, const QString &cookie,
                                    const QString &name, const HttpClient::Reply &r, int maxSongs,
                                    bool *requestOk,
                                    const std::function<void(const QVector<Song> &)> &cb)
{
    QString error;
    const QJsonValue root = businessRoot(sourceId, name, r, &error);
    bool businessOk = !root.isUndefined() && !root.isNull();
    const Endpoint ep = endpoint(sourceId, name);
    if (businessOk) {
        const QJsonValue collection = ep.root.isEmpty() ? root : Json::valueAt(root, ep.root);
        if (!collection.isArray()) {
            businessOk = false;
            error = QStringLiteral("歌曲列表字段缺失或格式错误");
        }
    }
    const QVector<Song> preview = parseSongs(sourceId, name, r);
    if (requestOk) *requestOk = businessOk;
    const QString idsPath = ep.extra.value(QStringLiteral("fullIdsPath")).toString();
    const QString fillName = ep.extra.value(QStringLiteral("fillEndpoint")).toString();
    // 没声明补全规则的端点（QQ/酷狗/咪咕…）直接回原结果
    if (!businessOk) {
        qWarning().noquote() << "[userapi]" << sourceId << name << "request failed:"
                             << (error.isEmpty() ? r.error : error)
                             << "status=" << r.status
                             << QString::fromUtf8(r.body.left(200));
        if (cb) cb(preview);
        return;
    }
    if (idsPath.isEmpty() || fillName.isEmpty()) {
        if (cb) cb(preview);
        return;
    }
    if (preview.isEmpty())
        qWarning().noquote() << "[userapi]" << sourceId << name << "preview empty, root="
                             << ep.root << "body=" << QString::fromUtf8(r.body.left(300));

    const QJsonValue idsValue = Json::valueAt(root, idsPath);
    if (!idsValue.isArray()) {
        qWarning().noquote() << "[userapi]" << sourceId << name << "full ids missing:"
                             << idsPath << "body=" << QString::fromUtf8(r.body.left(200));
        if (requestOk) *requestOk = false;
        if (cb) cb(preview);
        return;
    }
    QStringList ids;
    const QJsonArray arr = idsValue.toArray();
    ids.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        const QString id = v.isObject() ? Json::stringAt(v, QStringLiteral("id")) : Json::str(v);
        if (!id.isEmpty()) ids << id;
    }
    // trackIds 不比预览多 = 这份歌单本来就短（或接口没给全量 id）
    if (ids.size() <= preview.size()) {
        if (cb) cb(preview);
        return;
    }
    bool truncated = false;
    if (maxSongs > 0 && ids.size() > maxSongs) {
        qWarning().noquote() << "[userapi]" << sourceId << name << "sync capped:"
                             << ids.size() << "ids /" << maxSongs << "limit";
        truncated = true;
        ids = ids.mid(0, maxSongs);
    }

    const Endpoint fillEp = endpoint(sourceId, fillName);
    if (!fillEp.valid()) {
        qWarning().noquote() << "[userapi]" << sourceId << "fill endpoint missing:" << fillName;
        if (requestOk) *requestOk = false;
        if (cb) cb(preview);
        return;
    }
    // fillBatch 声明在「歌单详情」端点（fullIdsPath/fillEndpoint 旁边），不在填充端点上。
    // 之前从 fillEp 读，配置里的 200 永远读不到，退回默认 400 → 网易云每批静默丢 ~200 首。
    // 上限也收紧到 200：实测 /api/song/detail >=202 个 id 只回 201 首。
    const int batch = qBound(1,
                             ep.extra.value(QStringLiteral("fillBatch"),
                                            fillEp.extra.value(QStringLiteral("fillBatch"), 200))
                                 .toInt(),
                             200);
    if (ids.size() > batch)
        qInfo().noquote() << "[userapi]" << sourceId << name << "fill batches:" << ids.size()
                          << "ids /" << batch << "per batch";
    const QVariantMap base = vars(sourceId, cookie);

    auto want = std::make_shared<QStringList>(ids);
    auto got = std::make_shared<QHash<QString, Song>>();
    auto next = std::make_shared<int>(0);
    auto fillOk = std::make_shared<bool>(true);
    // 单批重试用尽次数：网易云对连续的 song/detail POST 有软限流，偶发 502/空包，
    // 空手重试一次基本都能补上；不重试就会把「网络抖一下」当成整单失败。
    auto retried = std::make_shared<QSet<int>>();
    auto step = std::make_shared<std::function<void()>>();
    *step = [this, sourceId, fillName, base, want, got, next, step, preview, cb, batch,
             requestOk, fillOk, retried]() {
        if (*next >= want->size()) {
            // 按配置上限截断（maxSongs）是正常行为，不算失败——之前把 truncated
            // 也算失败，导致任何超过默认 1000 首的歌单同步完都报「未拉全」。
            if (requestOk) *requestOk = *fillOk;
            QVector<Song> out;
            out.reserve(want->size());
            for (const QString &id : *want) {
                const auto it = got->constFind(id);
                if (it != got->constEnd()) out << it.value();
            }
            if (out.isEmpty()) out = preview;
            if (cb) cb(out);
            return;
        }
        const int sliceStart = *next;
        const QStringList slice = want->mid(sliceStart, batch);
        QVariantMap v = base;
        v.insert(QStringLiteral("ids"), slice.join(QLatin1Char(',')));
        call(sourceId, fillName, v,
             [this, sourceId, fillName, got, step, slice, sliceStart, fillOk, retried, next](const HttpClient::Reply &fr) {
                 QString error;
                const QJsonValue root = businessRoot(sourceId, fillName, fr, &error);
                if (root.isUndefined() || root.isNull()) *fillOk = false;
                const QVector<Song> songs = parseSongs(sourceId, fillName, fr);
                if (songs.isEmpty()) {
                    if (!retried->contains(sliceStart)) {
                        retried->insert(sliceStart);
                        qWarning().noquote() << "[userapi]" << sourceId << fillName
                                             << "songDetail batch empty, retrying:"
                                             << (error.isEmpty() ? fr.error : error) << fr.status;
                        QTimer::singleShot(700, [step] { (*step)(); });
                        return;
                    }
                    *fillOk = false;
                    qWarning().noquote() << "[userapi]" << sourceId << fillName << "songDetail batch empty:"
                                         << (error.isEmpty() ? fr.error : error) << fr.status;
                }
                 else if (songs.size() < slice.size())
                     qWarning().noquote() << "[userapi]" << sourceId << "songDetail batch short:"
                                          << songs.size() << "/" << slice.size();
                 for (const Song &s : songs) got->insert(s.sourceId, s);
                 *next = sliceStart + slice.size();
                 (*step)();
             });
    };
    (*step)();
}

void UserApi::verify(const QString &sourceId, const QString &cookie,
                     const std::function<void(const UserProfile &)> &cb)
{
    if (cookie.trimmed().isEmpty()) {
        UserProfile p;
        p.message = QStringLiteral("登录态为空，请先登录该平台");
        if (cb) cb(p);
        return;
    }
    const QVariantMap v = vars(sourceId, cookie.trimmed());
    // 没有账号接口的平台（酷我/咪咕/汽水）只能把 Cookie 交给播放鉴权用，
    // 应用内没有任何办法验证它，所以直说「未验证」，别让用户以为登录成功了
    if (!available(sourceId)) {
        UserProfile p;
        p.noAccountApi = true;
        p.message = QStringLiteral("登录态已保存：该平台未内置账号接口，"
                                   "只用于播放鉴权，应用内未做在线验证");
        if (cb) cb(p);
        return;
    }
    // 没有可用的用户资料端点时（酷狗的用户信息接口要 RSA，酷我 Web 端没有开放资料接口），
    // 改用「服务端是否接受了这套 Cookie」来判断登录态：能正常拉到自己的歌单列表即视为有效。
    if (!endpoint(sourceId, QStringLiteral("profile")).valid()
        && endpoint(sourceId, QStringLiteral("playlists")).valid()) {
        call(sourceId, QStringLiteral("playlists"), v,
            [this, sourceId, v, cb](const HttpClient::Reply &r) {
                QString error;
                const QJsonValue root = businessRoot(sourceId, QStringLiteral("playlists"), r, &error);
                UserProfile p;
                p.uid = v.value(QStringLiteral("uid")).toString();
                const QVector<Playlist> lists = parsePlaylists(sourceId, QStringLiteral("playlists"), r);
                p.ok = !root.isUndefined() && !root.isNull();
                p.networkError = !r.ok;      // 拿不到回复不等于登录态作废
                if (p.ok)
                    p.message = lists.isEmpty() ? QStringLiteral("登录态有效：未读到歌单")
                                                 : QStringLiteral("登录态有效：歌单 %1 个")
                                                       .arg(lists.size());
                else
                    p.message = error.isEmpty() ? QStringLiteral("登录态已失效，请重新扫码或登录")
                                                : error;
                if (cb) cb(p);
            });
        return;
    }
    call(sourceId, QStringLiteral("profile"), v,
        [this, sourceId, cb](const HttpClient::Reply &r) {
            UserProfile p = parseProfile(sourceId, QStringLiteral("profile"), r);
            p.networkError = !r.ok;          // 网络失败不能当成「登录态无效」
            if (p.ok) {
                p.message = QStringLiteral("登录态有效：%1")
                                .arg(p.nickname.isEmpty() ? p.uid : p.nickname);
            }
            if (cb) cb(p);
        });
}

void UserApi::fetchPlaylistSongs(const QString &sourceId, const QString &cookie,
                                const QString &id,
                                const std::function<void(const QVector<Song> &)> &cb)
{
    QVariantMap v = vars(sourceId, cookie);
    v.insert(QStringLiteral("id"), id);
    // 单个歌单：按 playlistMaxSongs 上限补全（与公共歌单同一个设置）
    const int maxSongs = qBound(1, Settings::integer(QStringLiteral("playlistMaxSongs"), 1000), 5000);
    call(sourceId, QStringLiteral("playlistSongs"), v,
        [this, sourceId, cookie, maxSongs, cb](const HttpClient::Reply &r) {
            completePlaylistSongs(sourceId, cookie, QStringLiteral("playlistSongs"), r, maxSongs, cb);
        });
}

void UserApi::fetchLibrary(const QString &sourceId, const QString &cookie,
                           const std::function<void(const UserLibraryData &)> &cb)
{
    auto out = std::make_shared<UserLibraryData>();
    auto finalize = [out, sourceId]() {
        const int songLists = out->playlistSongs.size();
        int songs = 0;
        for (const auto &pair : out->playlistSongs) songs += pair.second.size();
        // 只要拉到了数据（有歌单列表/收藏），同步的目标就达成了：未拉全的歌单
        // 已回退本地缓存、下次同步自动重试。按「部分失败也算完成」上报，避免
        // 用户看到「同步失败」却点开歌单什么都有、以为提示在说谎（2026-11-30 反馈）。
        out->ok = (!out->playlists.isEmpty() || out->favoritesLoaded)
            && (songLists > 0 || out->failedPlaylists == 0);
        const QString counts =
            QStringLiteral("%1：歌单 %2 个，收藏 %3 首，已拉取 %4 个歌单共 %5 首")
                .arg(SourceConfig::instance()->nameOf(sourceId))
                .arg(out->playlists.size()).arg(out->favorites.size())
                .arg(songLists).arg(songs);
        if (out->ok) {
            QString caveat;
            if (out->failedPlaylists > 0)
                caveat += QStringLiteral("；%1 个歌单未拉全，已保留本地缓存")
                              .arg(out->failedPlaylists);
            if (out->favoritesError)
                caveat += QStringLiteral("；收藏列表未拉到，已保留本地缓存");
            out->message = counts + caveat;
            return;
        }
        if (out->failedPlaylists > 0) {
            out->message = counts + QStringLiteral("；%1 个歌单未拉全，已保留本地缓存")
                                      .arg(out->failedPlaylists);
        } else if (out->message.isEmpty()) {
            // 服务端已经说明原因（签名不过、登录态失效等）时保留它，
            // 泛泛的「未读到数据」会把用户该做的事（重新扫码）藏起来。
            out->message = counts + QStringLiteral("；未读到数据，请检查登录态与账号接口配置");
        }
    };

    const QVariantMap base = vars(sourceId, cookie.trimmed());
    call(sourceId, QStringLiteral("profile"), base,
        [this, sourceId, base, out, finalize, cb](const HttpClient::Reply &pr) {
            QVariantMap v = base;
            const UserProfile p = parseProfile(sourceId, QStringLiteral("profile"), pr);
            if (p.ok) v.insert(QStringLiteral("uid"), p.uid);
            else out->message = p.message;

            call(sourceId, QStringLiteral("playlists"), v,
                [this, sourceId, v, out, finalize, cb](const HttpClient::Reply &lr) {
                    QString error;
                    const QJsonValue root = businessRoot(sourceId, QStringLiteral("playlists"), lr, &error);
                    if (root.isUndefined() || root.isNull()) {
                        out->message = error.isEmpty() ? QStringLiteral("歌单列表请求失败") : error;
                    } else {
                        // 歌单接口本身是通的，之前 profile 端点的提示不再相关
                        out->message.clear();
                    }
                    out->playlists = parsePlaylists(sourceId, QStringLiteral("playlists"), lr);

                    // 网易云的「我喜欢的音乐」是一个普通歌单，从歌单列表里识别
                    const UserApiConfig cfg = config(sourceId);
                    QString favoriteId;
                    const QString favoriteName = cfg.extra.value(QStringLiteral("favoritePlaylistName"))
                                                     .toString();
                    for (const Playlist &pl : out->playlists) {
                        if ((!favoriteName.isEmpty() && pl.title.contains(favoriteName))
                            || pl.title.contains(QStringLiteral("喜欢的音乐"))) {
                            favoriteId = pl.sourceId;
                            break;
                        }
                    }

                    // 收集阶段 C 的所有并行任务
                    // 平台没配「歌单内歌曲」端点时（酷狗目前只有歌单列表）不必逐个空跑，
                    // 否则每个歌单都会撞一次「未配置此接口」，还把失败数写进提示里
                    const bool listSongsKnown =
                        endpoint(sourceId, QStringLiteral("playlistSongs")).valid();
                    struct Task { QString name; QVariantMap v; QString uid; bool favorites; };
                    QVector<Task> tasks;
                    const bool canLoadFavorites = cfg.driver == QLatin1String("http")
                        && endpoint(sourceId, QStringLiteral("favorites")).valid()
                        && cfg.endpoints.contains(QStringLiteral("favorites"));
                    out->favoritesLoaded = canLoadFavorites || (!favoriteId.isEmpty() && listSongsKnown);
                    if (canLoadFavorites) {
                        QVariantMap fv = v;
                        tasks.append({QStringLiteral("favorites"), fv, QString(), true});
                    } else if (listSongsKnown && !favoriteId.isEmpty()) {
                        QVariantMap fv = v;
                        fv.insert(QStringLiteral("id"), favoriteId);
                        tasks.append({QStringLiteral("playlistSongs"), fv, QString(), true});
                    }
                    const int maxLists = qMax(1, Settings::integer(QStringLiteral("syncPlaylistLimit"), 12));
                    for (int i = 0; listSongsKnown && i < qMin(out->playlists.size(), maxLists); ++i) {
                        QVariantMap pv = v;
                        pv.insert(QStringLiteral("id"), out->playlists.at(i).sourceId);
                        tasks.append({QStringLiteral("playlistSongs"), pv,
                                      out->playlists.at(i).uid, false});
                    }

                    if (tasks.isEmpty()) {
                        finalize();
                        if (cb) cb(*out);
                        return;
                    }
                    auto remaining = std::make_shared<int>(tasks.size());
                    auto oneDone = [remaining, out, finalize, cb]() {
                        if (--(*remaining) > 0) return;
                        finalize();
                        if (cb) cb(*out);
                    };
                    // 串行逐个拉取：网易云对并发歌单请求有风控限流，一次并行 POST
                    // 十几个 /weapi/v6/playlist/detail 时实测只有第 1 个成功、其余
                    // 全部失败（2026-11-30 真机 toast「歌单 9 个…已拉取 1 个」）。
                    // 串行之外再加两件保险：任务之间留 200ms 间隔、单个歌单失败重试
                    // 一次（软限流多是瞬时 502/空包），整批可靠落库优先于总时长。
                    // 全部 lambda 都定义在函数作用域——嵌套 lambda 引用外层捕获要靠
                    // 默认捕获 [=]，显式列名在 MSVC/GCC 上都能过、行为却易错。
                    auto processTask = std::make_shared<std::function<void(int)>>();
                    auto handleTask =
                        std::make_shared<std::function<void(int, const HttpClient::Reply &)>>();
                    // 已重试过的任务下标：必须跨尝试持久，否则每次重试都会新建一份
                    // 「没重试过」的标记，拉不通的歌单会无限重试、同步永远不结束。
                    auto retriedTasks = std::make_shared<QSet<int>>();
                    *handleTask = [this, sourceId, v, out, oneDone, tasks, processTask, retriedTasks](
                                      int index, const HttpClient::Reply &r) {
                        const Task t = tasks.at(index);
                        // 整库同步按「每个歌单」限流：一次拉十几个大歌单时不能无上限
                        // 地翻 song/detail，否则同步会跑上几分钟。默认 1000 与单歌单
                        // 详情的 playlistMaxSongs 对齐——热门歌单动辄 500+ 首，旧的
                        // 默认 500 会把「我喜欢的音乐」这类歌单悄悄砍掉一半（实测
                        // 583 首只落库 500 首）。上限放宽到 5000 供大歌单用户配置。
                        const int cap = qBound(1, Settings::integer(
                            QStringLiteral("syncPlaylistMaxSongs"), 1000), 5000);
                        const QString cookie = v.value(QStringLiteral("cookie")).toString();
                        auto requestOk = std::make_shared<bool>(false);
                        completePlaylistSongs(sourceId, cookie, t.name, r, cap, requestOk.get(),
                            [=](const QVector<Song> &songs) {
                                if (!(*requestOk) && !retriedTasks->contains(index)) {
                                    retriedTasks->insert(index);
                                    QTimer::singleShot(900, [processTask, index] {
                                        (*processTask)(index);
                                    });
                                    return;
                                }
                                if (t.favorites) {
                                    out->favorites = songs;
                                    out->favoritesError = !(*requestOk);
                                } else if (*requestOk) {
                                    out->playlistSongs.append(qMakePair(t.uid, songs));
                                } else {
                                    ++out->failedPlaylists;
                                }
                                oneDone();
                                QTimer::singleShot(200, [processTask, index] {
                                    (*processTask)(index + 1);
                                });
                            });
                    };
                    *processTask = [this, sourceId, tasks, handleTask](int index) {
                        if (index >= tasks.size()) return;
                        const Task t = tasks.at(index);
                        call(sourceId, t.name, t.v,
                            [handleTask, index](const HttpClient::Reply &r) {
                                (*handleTask)(index, r);
                            });
                    };
                    (*processTask)(0);
                });
        });
}

bool UserApi::canSetFavorite(const QString &sourceId)
{
    // 目前只有网易云内置了写入「我喜欢的音乐」的 weapi 实现；其它平台没有可靠的
    // 写接口（QQ/酷狗需要各自的 g_tk/签名，自建账号 API 契约也没有收藏写入端点）。
    return sourceId == QLatin1String("netease");
}

void UserApi::setFavorite(const QString &sourceId, const QString &cookie, const QString &userId,
                          const QString &songId, bool favorite,
                          const std::function<void(bool, const QString &)> &cb)
{
    if (!canSetFavorite(sourceId)) {
        if (cb) cb(false, QStringLiteral("该平台暂不支持在线同步收藏，已仅更新本地收藏"));
        return;
    }
    if (cookie.trimmed().isEmpty() || songId.trimmed().isEmpty()) {
        if (cb) cb(false, QStringLiteral("缺少登录态或歌曲 ID，无法同步收藏"));
        return;
    }

    // 网易云 weapi 的 csrf_token 是双提交校验：body 与 Cookie 里的 __csrf 必须一致。
    // 浏览器登录的 Cookie 通常带 __csrf；没有就生成一个稳定随机值补进 Cookie 头。
    QString csrf = cookieValue(cookie, {QStringLiteral("__csrf")});
    if (csrf.isEmpty()) {
        static const char hex[] = "0123456789abcdef";
        for (int i = 0; i < 32; ++i)
            csrf.append(QChar(hex[QRandomGenerator::global()->bounded(16)]));
    }
    QString fullCookie = cookie;
    if (!fullCookie.contains(QStringLiteral("__csrf=")))
        fullCookie += QStringLiteral("; __csrf=") + csrf;

    // userid 兜底：账号里没存就从 Cookie 里取（网易云 Cookie 常带 userid/uid）
    QString effectiveUserId = userId;
    if (effectiveUserId.isEmpty())
        effectiveUserId = cookieValue(cookie, {QStringLiteral("userid"), QStringLiteral("uid"),
                                               QStringLiteral("musicid")});

    // 参数依据 NeteaseCloudMusicApiEnhanced 的官方逆向：/api/song/like 的 body 为
    // {trackId: 歌曲id, userid: 用户id, like: 布尔}。之前传 like="false"(字符串) + songid/id
    // 被服务端判「参数错误」(code 400)。改回 trackId + 布尔 like，并补 userid。
    // csrf_token 双提交。保留 id/songid/trackIds 兼容其它端点的历史实现。
    QJsonObject payload;
    payload.insert(QStringLiteral("trackId"), songId);
    payload.insert(QStringLiteral("id"), songId);
    payload.insert(QStringLiteral("songid"), songId);
    payload.insert(QStringLiteral("userid"), effectiveUserId);
    payload.insert(QStringLiteral("like"), favorite);   // 布尔，不是字符串
    payload.insert(QStringLiteral("trackIds"), QStringLiteral("[%1]").arg(songId));
    payload.insert(QStringLiteral("csrf_token"), csrf);

    QVariantMap headers;
    headers.insert(QStringLiteral("User-Agent"),
                   QStringLiteral("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                                  "(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36"));
    headers.insert(QStringLiteral("Referer"), QStringLiteral("https://music.163.com/"));
    headers.insert(QStringLiteral("Origin"), QStringLiteral("https://music.163.com"));
    headers.insert(QStringLiteral("Accept"), QStringLiteral("*/*"));
    headers.insert(QStringLiteral("Content-Type"),
                   QStringLiteral("application/x-www-form-urlencoded"));
    headers.insert(QStringLiteral("Cookie"), fullCookie);

    const QByteArray body = Netease::weapiForm(payload);
    Logger::write(QStringLiteral("I"),
                  QStringLiteral("[收藏同步] POST /weapi/song/like trackId=%1 userid=%2 like=%3 csrf=%4 bodyLen=%5")
                      .arg(songId, effectiveUserId, favorite ? QStringLiteral("true") : QStringLiteral("false"),
                           csrf, QString::number(body.size())));
    HttpClient::instance()->request(
        QStringLiteral("POST"),
        QUrl(QStringLiteral("https://music.163.com/weapi/song/like")),
        headers, body,
        [cb](const HttpClient::Reply &r) {
            bool ok = false;
            QString err;
            if (!r.ok) {
                err = r.error.isEmpty() ? QStringLiteral("网络请求失败") : r.error;
                Logger::write(QStringLiteral("W"),
                              QStringLiteral("[收藏同步] HTTP 失败 status=%1 error=%2")
                                  .arg(r.status).arg(err));
            } else {
                const QJsonObject o = r.json.object();
                const int code = o.value(QStringLiteral("code")).toInt(-1);
                if (code == 200) ok = true;
                else {
                    const QString msg = o.value(QStringLiteral("message")).toString();
                    err = msg.isEmpty() ? QStringLiteral("接口返回 %1").arg(code) : msg;
                }
                Logger::write(ok ? QStringLiteral("I") : QStringLiteral("W"),
                              QStringLiteral("[收藏同步] 响应 status=%1 code=%2 body=%3")
                                  .arg(r.status).arg(code)
                                  .arg(QString::fromUtf8(r.body.left(300))));
            }
            if (cb) cb(ok, err);
        });
}

} // namespace Furui
