import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Window 2.15

// 统一入口：同一套 QML 资源，按窗口宽度切换移动/桌面外壳
ApplicationWindow {
    id: win
    visible: true
    width: platform.isMobile ? 420 : 1280
    height: platform.isMobile ? 780 : 820
    minimumWidth: platform.minimumWindowWidth
    minimumHeight: platform.minimumWindowHeight
    title: app.appName + (platform.isMobile ? "" : " - " + platform.platformName)

    // 桌面端去掉系统边框，标题栏与拉伸热区由 QML 自绘；移动端保持系统窗口
    flags: platform.framelessSupported
           ? (Qt.Window | Qt.FramelessWindowHint)
           : Qt.Window

    // Qt 6.9+ ApplicationWindow 会自动把 window.safeArea 绑到 contentItem 的 padding。
    // 我们全程手工管理安全区（下面 Loader 的 topMargin + 车机兜底），必须显式覆盖这些
    // 自动绑定，否则键盘弹出时 Android 把 IME 高度算进 safeArea.top（40→96），自动
    // padding 会把整页推下 56dp —— 这是「一点搜索框就下移」的根因。osSafeTop 已被
    // PlatformAdapter 在 IME 可见期间冻结，绑定它即可全程不跟随键盘。
    // 官方做法参见 Qt 示例 qtquickcontrols-appwindow-safeareas.qml。
    //
    // 这四个属性是 Qt 6 的 ApplicationWindow 才有的（Qt5 的 ApplicationWindow 没有
    // padding，写成声明式会直接「Cannot assign to non-existent property」导致整个
    // 界面加载失败），所以在下面的 onCompleted 里运行时探测 + 建绑定：
    // Qt5 上 typeof 为 undefined，跳过即可，行为等同于不设置。
    function bindSafeAreaPadding() {
        if (typeof win.bottomPadding === "undefined")
            return
        win.topPadding = Qt.binding(function() { return platform.osSafeTop })
        win.leftPadding = 0
        win.rightPadding = 0
        win.bottomPadding = 0
    }

    // 窗口底色与主题同步，避免切换深色时闪白；加渐变防止明暗切换瞬间硬跳
    color: theme.bg
    Behavior on color { ColorAnimation { duration: theme.durationBase } }

    // 全窗封面氛围底（仅移动端）：铺满整个窗口，含状态栏/挖孔区。
    // Android 上状态栏已设为透明，透出的必须是这张图本身；若背景留在外壳
    // （被安全区 topMargin 内缩），状态栏那条就只剩窗口纯色，和下面封面背景
    // 之间出现明显分界。参考 legado：窗口级铺图，状态栏与页面共用同一张底图。
    // 桌面端外壳有自己的背景，这里不启用；账号/设置页仍用纯主题底。
    Backdrop {
        // Qt 把内容区按安全区内缩了 osSafeTop（状态栏/挖孔高度），insetTop 此时为 0。
        // 背景要盖住状态栏那条，必须反向延伸回去：topMargin = -osSafeTop。
        anchors.fill: parent
        anchors.topMargin: -platform.osSafeTop
        // 横屏挖孔在左侧：系统把内容区让出 osSafeLeft 时窗口本身可能仍铺满整屏，
        // 背景要盖住摄像头那条（不然是一条黑/白竖条），所以向左反向延伸。
        // 内容区（外壳）由下面的 insetLeft 负责内缩，两者互不影响。
        anchors.leftMargin: -platform.osSafeLeft
        visible: platform.isMobile && theme.coverLyricBackground
                 && shell.item && shell.item.pageIndex !== 2 && shell.item.pageIndex !== 3
                 && shell.item.pageIndex !== 4   // MV 页自己铺满整窗（含挖孔），不再垫模糊封面
        source: app.currentCover.length > 0 ? app.currentCover
                                            : "qrc:/qml/art/default_cover.jpg"
        dark: theme.dark
        veil: shell.item && shell.item.pageIndex === 1 ? 0.62 : 0.90
        Behavior on veil { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
    }

    // 修复 Qt 6.11 部分 GSI 机型：软键盘收起后 safeArea.top 卡在 80dp
    // （IME 高度 56dp 被算进状态栏），且不发 safeAreaMarginsChanged，
    // ApplicationWindow 的 contentItem 被误推下去，整页下移
    // （搜索框离顶部一大截）。键盘显示时的内缩合理，只在他收起后拉回纯状态栏高度。
    // platform.statusBarTop 来自 JNI 状态栏高度，不受 IME 影响。
    // 触发条件必须是「Qt 真的把 IME 高度卡进了 safeArea.top」
    // （osSafeTop 明显大于纯状态栏高度）——另一类 edge-to-edge 机型 Qt 不内缩
    // 内容区（contentItem.y 恒 0、osSafeTop=0），由 C++ 差额算法给 QML 补
    // insetTop，这种机型绝不能动 contentItem，否则整页多下移一个状态栏高度、
    // 窗口背景跟着露不出顶条（v1.4.55 在差额机型上的回归）。
    Timer {
        id: imeSafeFix
        interval: 400
        running: platform.isMobile
        repeat: true
        onTriggered: {
            if (Qt.inputMethod && Qt.inputMethod.visible) return
            const ci = win.contentItem
            if (!ci) return
            // 目标值对称化（v1.4.59 首启播放页贴底的根因）：
            //   - osSafeTop 明显大于纯状态栏 = IME 高度卡进了 safeArea → 钳回状态栏；
            //   - 污染解除后必须恢复自然值，否则 contentItem 永远停在被钳的位置——
            //     旧实现「osSafeTop <= statusBarTop+1 就 return」是单向棘轮：逍遥模拟器
            //     首启键盘/过渡态污染触发一次钉扎后 ci.y 永久=28dp，叠加 shell topMargin
            //     后播放页控件被推出屏底（旋转看似恢复只是 topMargin 归 0 掩盖了钉扎）。
            //   自然值取 osSafeTop 本身对两类机型都自洽：差额机型 Qt 不内缩、ci.y 自然
            //   为 0（osSafeTop 此时也是 0）；Qt 6.9+ 自动内缩机型 ci.y 本来就等于
            //     safeArea.top（= osSafeTop），写回同值 = 无操作，不会与 Qt 打架。
            const expected = platform.osSafeTop > platform.statusBarTop + 1
                             ? platform.statusBarTop : platform.osSafeTop
            if (Math.abs(ci.y - expected) <= 1) return
            const delta = ci.y - expected
            console.log("IMEFIX ci.y=" + ci.y + "->" + expected
                        + " safeTop=" + platform.osSafeTop
                        + " h=" + ci.height + "+" + delta)
            ci.y = expected
            ci.height = ci.height + delta
        }
    }

    // ---- Android 返回键主通道（onClosing）----
    // Keys.onReleased（见下方 Loader）依赖 activeFocusItem 的焦点链，实测在部分
    // 机型/页面状态下收不到返回键（ColorOS Android16 上 MV 页 100% 收不到）；
    // 一旦没人 accept，窗口走关闭流程 → quitOnLastWindowClosed → main() 返回 →
    // Activity 销毁，若此时 MV 视频在渲染，hwuiTask 线程会撞上已销毁的 mutex
    // 直接 SIGABRT（表现为「从 MV 返回整个 App 闪退」）。
    // onClosing 不依赖焦点链，是 Android 返回键唯一可靠的拦截点：
    // 一律不关闭窗口，逐级回退交给 handleBack；没有层级可退则退到后台。
    // 桌面端（托盘可用时）也拦：按记住的 closeAction 决定最小化到托盘 / 直接退出，
    // 没记住过就弹询问框，让用户选并可选「记住我的选择」。
    onClosing: function(close) {
        if (Qt.platform.os !== "android") {
            if (platform.isDesktop && typeof tray !== "undefined" && tray.available) {
                const action = app.setting("closeAction", "ask")
                if (action === "tray") {
                    close.accepted = false
                    tray.hideWindow()
                    return
                }
                if (action === "exit") return   // 记住了退出：走系统默认关闭流程
                close.accepted = false
                closeAsk.openCloseDialog()
                return
            }
            return   // 无托盘平台保持默认关闭行为
        }
        close.accepted = false
        if (win.handleBrowserBack()) return
        const item = shell.item
        const handled = item && item.handleBack && item.handleBack()
        if (!handled)
            app.backgroundApp()
    }

    // ---- 形态判定：车机四种形态（横屏/竖屏/横分屏/竖分屏）靠这里统一决策 ----
    // 单一阈值（width<760）在分屏拖动时会在阈值附近来回换外壳，每换一次整棵页面树
    // 重建、滚动位置与在播高亮全丢。改为「进入窄阈值 + 离开宽阈值」的滞后带 + 去抖。
    readonly property int compactEnterWidth: 760
    readonly property int compactLeaveWidth: 830
    // 手机（非平板）始终用移动壳；这里提前算出来，让冷启动第一次装载就是正确外壳。
    // 否则手机上会先按桌面壳建一整棵页面树、再在 Component.onCompleted 里销毁重建。
    // 分屏/多窗口也算「必须移动壳」：车机半屏可能仍有 960dp 宽，只看宽度会误选桌面壳。
    property bool inMultiWindow: false
    readonly property bool forceMobileShell: platform.isMobile
                                             && (!platform.isTablet || inMultiWindow)
    // compact 始终保持为绑定：forceMobileShell 由 platform 的状态推导，
    // 宽度滞后判定只写 backing 属性，避免命令式赋值把绑定永久打断。
    property bool compactByWidth: false
    property bool compact: forceMobileShell || compactByWidth
    // 用 visibility 而不是平台查询，最大化状态变化时才能自动刷新
    readonly property bool maximized: win.visibility === Window.Maximized
                      || win.visibility === Window.FullScreen

    // 外壳（移动/桌面）切换会销毁重建子树，状态必须常驻在窗口层，否则切回来就回首页
    property int pageIndex: 0
    property bool queueOpen: false
    property bool commentsOpen: false
    property int lastContentPage: 0
    // MV 覆盖层的来路页与播放载荷也常驻窗口层：形态切换会销毁重建外壳，
    // 不同步的话新外壳拿到 pageIndex=4 但 MvPage 从没 open 过 → 黑屏 / 返回错页。
    property int mvReturnPage: 1
    property var mvSession: null
    // 反向同步时压制回写，避免 win <-> shell.item 互相触发形成循环
    property bool shellSyncing: false

    onCompactChanged: {
        win.uiLog("外壳形态 compact=" + (compact ? 1 : 0)
                  + " forceMobile=" + (forceMobileShell ? 1 : 0))
        applyQueuedFormFactor()
    }
    // 外壳真的换了（Loader 会销毁重建整棵页面树）：这时日志里的 swap 序号与
    // 新外壳边距才是判断「重建后位置不对」的依据
    onShellSourceChanged: win.uiLog("外壳切换 -> " + shellSource
                                    + " swaps=" + shell.swaps)
    // 分屏状态迁移：系统可能不改窗口矩形，只改这个标志，几何日志抓不到，
    // 所以这里单独记一行，并立刻重算一次安全区（车机切分屏后系统栏上报值会变）
    onInMultiWindowChanged: {
        win.uiLog("多窗口标志 " + (inMultiWindow ? "进入分屏" : "退出分屏"))
        platform.refreshInsets(win)
        win.diagSoon("分屏切换")
    }

    // 尺寸变化先去抖，稳定后再定形态：拖动分屏滑杆过程中不做重建
    Timer {
        id: formFactorTimer
        interval: 170
        repeat: false
        onTriggered: win.evaluateFormFactor()
    }

    function applyQueuedFormFactor()
    {
        // 旧写法直接写死字符串，会打断 shellSource 的声明式绑定：之后
        // platform 报 formFactorChanged 时外壳再也切不回正确形态。
        // 这里用 Qt.binding 重绑，forceMobileShell / compact 任一变化都能自动跟随。
        win.shellSource = Qt.binding(function () {
            return (win.forceMobileShell || win.compact)
                   ? "MainMobile.qml" : "MainDesktop.qml"
        })
    }

    function evaluateFormFactor()
    {
        // 先判多窗口：车机分屏进入/退出时窗口宽度未必跨过 760/830 阈值，
        // 但形态必须和竖屏一致（移动壳 + 底部标签栏），不能等宽度触发。
        win.inMultiWindow = platform.isMultiWindow(win)
        // 手机（非平板）横竖屏一律用移动壳：手机横屏宽度常越过 760 阈值，若按宽度
        // 判定会窜到桌面壳，在窄高屏上布局极不合理。平板（含车机矮宽屏）仍按窗口宽度
        // 判定（横屏用桌面壳，用户已确认平板横屏体验正常）。
        var forceMobile = win.forceMobileShell
        var nextCompact = forceMobile ? true
                : (win.compact
                   ? win.width <= win.compactLeaveWidth
                   : win.width < win.compactEnterWidth)
        if (nextCompact !== win.compact) {
            win.compactByWidth = nextCompact
            // 命令式写值会打断 compact 绑定；立刻用 Qt.binding 恢复，
            // 让 platform 后续上报的形态/触控变化继续驱动 compact。
            win.compact = Qt.binding(function () {
                return win.forceMobileShell || win.compactByWidth
            })
        } else
            win.applyQueuedFormFactor()
        // 令牌缩放与安全区每次尺寸变化都重新上报（与外壳无关）
        theme.setViewport(win.width, win.height, true)
        platform.refreshInsets(win)
        // 外壳没重建时也要把多窗口状态送进去（只同步这一项，别碰 pageIndex：
        // 用户可能正好在这一刻点了标签页）
        const shellItem = shell.item
        if (shellItem && shellItem.inMultiWindow !== undefined)
            shellItem.inMultiWindow = win.inMultiWindow
    }

    property string shellSource: forceMobileShell ? "MainMobile.qml" : "MainDesktop.qml"

    Loader {
        id: shell
        // 外壳重建次数：形态切换的回归指标，来回切四种形态时它只应在真正跨阈值时增长
        property int swaps: 0
        anchors.fill: parent
        // 安全区：状态栏/导航栏/刘海占掉的边距，直接内缩内容区，页面无需各自猜。
        // 四边统一用「差额」语义：insetLeft/Right/Top/Bottom 都是 C++ 算出的
        // 「系统还没让出、需要 QML 自己补」的量——系统把窗口摆在挖孔右侧时为 0，
        // 不会重复内缩。横屏挖孔的左/右现在也走这套（旧版是 insetLeft - osSafeLeft，
        // 负 margin 把整块外壳推出窗口左侧，导航栏被裁掉一半，用户反馈「横屏太靠左」）。
        // 现在只补正数差额，内容正好贴着摄像头边缘开始——贴边但完整。
        // 顶部：MV 全屏时去掉安全区内缩（margin=0，让黑底视频铺满状态栏/挖孔区）。
        // 不能用负值：anchors.fill + 负 topMargin 在本机把 Loader 高度从 1612 算成 321，
        // 视频和控制条全挤在顶部一小条。margin=0 既铺满又不会触发塌缩。
        // 桌面 osSafeTop=0，两值相同无影响。
        // 顶部再回收 4dp：OS 给的 inset 含挖孔缓冲，实际观感偏大（用户反馈
        // 「各页顶部 padding 再小几个像素」）；40-4=36 仍高于状态栏 24，不遮挡。
        // 挖孔全面屏手机（移动壳 + 系统上报安全区）再收 4dp → 40-8=32，
        // 用户要求「顶部再靠上点」。车机/平板走桌面壳，保持 -4 不受影响。
        // 内缩型机型/桌面 insetTop=0，Math.max 钳住不受影响。
        readonly property bool cutoutPhone: platform.isMobile && forceMobileShell
                                            && platform.osSafeTop > 0
        // 系统是否报告过任何顶部安全区。车机（比亚迪等）把状态栏画在自己那层，
        // 三类 inset 全是 0 —— 这类设备只能靠 48dp 兜底，绝不能走「横屏收紧」。
        readonly property bool anyTopInset: platform.insetTop > 0
                                            || platform.osSafeTop > 0
                                            || platform.statusBarTop > 0
        // 横屏移动壳（模拟器/横屏手机）：窗口铺满整屏、状态栏透明覆盖，
        // Qt 已通过 contentItem 让出状态栏位置。此时 Loader 再按 insetTop 补一层，
        // 状态栏那 28dp 就被扣两次 —— 搜索框离顶部 30dp、卡片区被挤、底部贴边
        // （用户反馈「上面大下面距离又太小」）。横屏只留少量呼吸，把高度还给内容。
        // 三个保护：① 竖屏（宽<高）不命中，挖孔全面屏竖屏避让照旧；
        // ② 横屏挖孔在左侧（osSafeLeft>0，如真机 3B663）不命中，摄像头不被压到；
        // ③ 车机一类「不上报任何顶部 inset」的设备不命中 —— 收紧会让搜索框
        //    贴死屏幕顶、被车机自绘的状态栏盖住一半（用户反馈的车机 bug）。
        // ④ 不读编译期 Qt 版本号，改用运行时探测：「Qt 已自动让出安全区」指的是
        //    ApplicationWindow 把 safeAreaMargins 折进 contentItem 的 padding（Qt 6.9
        //    新增的行为），但与其背版本号，不如直接量渲染结果 —— contentItem 顶部
        //    相对窗口被内缩 ≥4dp 即认定已让出。任何 Qt 小版本（6.2/6.5/6.8/6.11…）
        //    行为一致；启动早期 contentItem 尚无尺寸时按 false（保守方向：宁可完整
        //    让出，不让内容钻进状态栏底下），布局稳定后绑定自动重算。
        readonly property bool qtAutoSafeArea: {
            const ci = win.contentItem
            if (!ci || ci.height <= 0 || win.height <= 0)
                return false
            return ci.y >= 4
        }
        readonly property bool landscapeShell: forceMobileShell && win.width > win.height
                                               && platform.osSafeLeft <= 0
                                               && anyTopInset
                                               && qtAutoSafeArea
        // 车机兜底：状态栏由车机自行绘制并盖在窗口上，不向 Qt 上报任何顶部 inset，
        // QML 无从得知被压掉多少，曲库页搜索框会被盖住一半。补 48dp 让出空间。
        // 只在 Android + 三类顶部 inset 全 0 时生效：手机/平板/模拟器都有
        // statusBarTop 或 osSafeTop，不会误命中。
        readonly property bool carNoTopInset: Qt.platform.os === "android"
                                              && platform.isMobile
                                              && !anyTopInset
        anchors.leftMargin: platform.insetLeft
        anchors.rightMargin: platform.insetRight
        anchors.topMargin: shell.item && shell.item.pageIndex === 4
                           ? 0 : (landscapeShell
                                  ? 2   // 横屏：状态栏已由 contentItem 让出，只留呼吸
                                  : Math.max(0, platform.insetTop - (cutoutPhone ? 8 : 4)))
                                 + (carNoTopInset ? 48 : 0)
        // 「忽略底部安全区」只用来抵消「ROM 上报的系统栏高度不可信」造成的多余留白，
        // 不能连「内容真的越界」一起抹掉：分屏状态直接启动时车机把窗口顶进 dock 32dp，
        // 那 32dp 必须收回（insetBottomOverflow）。开关开着也不吃这部分，
        // 否则用户一旦留下这个开关，修复永远生效不了（2026-12-11 车机实测踩过）。
        anchors.bottomMargin: (app.ignoreBottomInset && !platform.insetBottomOverflow)
                              ? 0 : platform.insetBottom
    source: win.shellSource

    // Qt 只把按键派发给 activeFocusItem，焦点为空时事件直接被丢弃（不是发给 contentItem），
        // 所以外壳自己持有焦点；页面里的输入框被点按时仍会正常抢走焦点。
        focus: true
        // 媒体实体键兜底：车机的 KeyEvent 若没被 Activity 接住（例如落在 WebView
        // 原生子窗口上），Qt 会把它派发成 Key_Media* 到这里。只处理按下，
        // 避免同一次按键在按下/抬起各触发一次切歌。
        Keys.onPressed: function(event) {
            if (event.key === Qt.Key_MediaNext) {
                app.next(); event.accepted = true
            } else if (event.key === Qt.Key_MediaPrevious) {
                app.previous(); event.accepted = true
            } else if (event.key === Qt.Key_MediaTogglePlayPause
                       || event.key === Qt.Key_MediaPlay
                       || event.key === Qt.Key_MediaPause) {
                app.togglePause(); event.accepted = true
            }
        }
        // 返回键 / Esc 兜底：焦点落在页面内任意子控件时，事件沿父链冒泡到 Loader，
        // 这里再转给外壳处理，顺序仍是「队列面板 → 播放页 → 首页」逐级回退。
        // 不能挂在 ApplicationWindow 上：Window 不是 Item，Keys 是无效的附加属性。
        Keys.onReleased: function(event) {
            if (event.key === Qt.Key_Back || event.key === Qt.Key_Escape) {
                if (win.handleBrowserBack()) {
                    event.accepted = true
                    return
                }
                const item = shell.item
                // 关键：Android 上必须无条件 accept 返回键。若 handleBack() 返回 false
                // （例如桌面壳已在首页）却又不 accept，事件会落到 Qt Android 默认处理
                // → finish() 直接杀进程。这就是全面屏手势偶发「滑一下就退出」的根因；
                // 正确行为是退到后台，播放/媒体会话继续存活。
                const handled = item && item.handleBack && item.handleBack()
                console.log("[返回] shell Keys 捕获 Back，handled=", handled,
                            "platform=", Qt.platform.os)
                if (handled) {
                    event.accepted = true
                } else if (Qt.platform.os === "android") {
                    app.backgroundApp()
                    event.accepted = true
                }
            }
        }
        onLoaded: {
            ++swaps
            // 外壳自己也有 Keys.onReleased（更内层，会先吃掉返回键），所以把
            // 「浏览器返回」作为回调注入外壳：无论事件落在哪一层，都先走网页
            // 历史后退、退无可退才关浏览器，并且共用同一套去抖逻辑。
            if (item) {
                item.browserBack = function() { return win.handleBrowserBack() }
                // 外壳在 onMvOpened 时主动回传 MV 载荷与来路页，窗口层常驻保存
                item.saveMvSession = function(mv, ret) {
                    win.mvSession = mv
                    win.mvReturnPage = ret
                }
            }
            win.syncShellState()
            // 外壳刚建好：记一次现场，之后任何布局变化都可以和这一条对照
            win.diagSoon("外壳加载 " + win.shellSource)
        }
    }

    // 页面切走时会主动清掉输入框焦点（见 MainMobile），此时 activeFocusItem 变空，
    // 返回键就没人接收了。这里把焦点还回外壳，保证「键盘收起后按返回仍能逐级回退」。
    Connections {
        target: win
        function onActiveFocusItemChanged() {
            if (!win.activeFocusItem && win.visible)
                shell.forceActiveFocus()
        }
    }

    // PlatformAdapter 在启动 1200ms 后才上报最终形态/触控方式（分屏、外接屏、
    // 触屏切换），此前一直没有消费者，外壳会停留在冷启动时的错误形态。
    Connections {
        target: platform
        function onFormFactorChanged() { win.evaluateFormFactor() }
        function onTouchPrimaryChanged() { win.evaluateFormFactor() }
        // 安全区变化（转屏 / 分屏 / 导航栏显隐）是布局问题的高发点，记一笔现场
        function onInsetsChanged() { win.diagSoon("安全区变化") }
    }

    // ── 界面切换日志（[UI] 前缀）────────────────────────────────────────
    // 车机上调试很不方便：出问题后既不能 adb，也未必能当场复现。所以「切分屏、
    // 切横竖屏、切页、换外壳」这四件事全部打一行 [UI]，内容固定为「窗口 + 外壳边距 +
    // 安全区 + 多窗口标志」，事后 http://<车机IP>:23330/logs?filter=UI 一条 URL 取走，
    // 或设置页「诊断报告」复制/分享。字段刻意保持同一顺序，方便两行之间肉眼 diff。
    function pageName(i) {
        return ["曲库", "播放", "账号", "设置", "MV"][i] || ("#" + i)
    }
    function uiState() {
        return "win=" + Math.round(width) + "x" + Math.round(height)
                + " shell=" + shellSource.replace(".qml", "")
                + " tm=" + Math.round(shell.anchors.topMargin)
                + " bm=" + Math.round(shell.anchors.bottomMargin)
                + " inset=" + [platform.insetLeft, platform.insetTop,
                               platform.insetRight, platform.insetBottom].join("/")
                + " ovfB=" + (platform.insetBottomOverflow ? 1 : 0)
                + " ignoreB=" + (app.ignoreBottomInset ? 1 : 0)
                + " multi=" + (inMultiWindow ? 1 : 0)
                + " compact=" + (compact ? 1 : 0)
                + " page=" + pageName(pageIndex)
    }
    function uiLog(tag) {
        console.info("[UI] " + tag + " " + uiState())
    }

    // ── 现场诊断 ──────────────────────────────────────────────────────────
    // 车机 / 一体机没有 adb：把「窗口 + 系统安全区 + 外壳选择 + 页面几何」打成
    // 键值快照写进日志（diag 单例负责落盘与历史缓冲），设置页可一键复制 / 分享。
    // 只在布局真正变化时记，避免日志被定时器刷满。
    property string diagPendingTag: "布局变化"

    Timer {
        id: diagTimer
        interval: 700
        repeat: false
        onTriggered: win.diagSnapshot(win.diagPendingTag)
    }

    function diagSoon(tag) {
        win.diagPendingTag = tag
        diagTimer.restart()
    }

    function diagSnapshot(tag) {
        if (typeof diag === "undefined")
            return
        // 一行摘要先落：[UI] 前缀的行构成时间轴，下面的多行块才是细节。
        // 分屏后「整页上移」只可能是两件事之一 —— 窗口没恢复（win= 变小/avail 变了），
        // 或底部边距多补（bm= / inset 第四位变大），两个数在同一行里对比即可。
        win.uiLog("快照 " + tag)
        const s = shell
        const m = {
            // 安全区现场快照排最前：分屏/旋转后「整页上移」时，这一行就能看出是
            // 边距多补、还是窗口本身没恢复（设置页对话框视野有限，关键项必须靠前）。
            "pf.geom": platform.insetsDiag,
            "page.index": pageIndex,
            "win.w": Math.round(width),
            "win.h": Math.round(height),
            // Qt5 的 ApplicationWindow 没有 padding 系列属性（见 bindSafeAreaPadding），
            // 裸引用会 ReferenceError，用 win. 前缀访问并在缺失时回 -1。
            "win.topPadding": win.topPadding === undefined ? -1 : Math.round(win.topPadding),
            "win.bottomPadding": win.bottomPadding === undefined ? -1 : Math.round(win.bottomPadding),
            "win.dpr": screen ? screen.devicePixelRatio : 0,
            "screen.w": screen ? Math.round(screen.width * (screen.devicePixelRatio || 1)) : 0,
            "screen.h": screen ? Math.round(screen.height * (screen.devicePixelRatio || 1)) : 0,
            "shell.source": shellSource,
            "shell.status": s.status,
            "shell.swaps": s.swaps,
            "shell.topMargin": Math.round(s.anchors.topMargin),
            "shell.bottomMargin": Math.round(s.anchors.bottomMargin),
            "shell.leftMargin": Math.round(s.anchors.leftMargin),
            "shell.anyTopInset": s.anyTopInset,
            "shell.landscapeShell": s.landscapeShell,
            "shell.carNoTopInset": s.carNoTopInset,
            "shell.cutoutPhone": s.cutoutPhone,
            "pf.isMobile": platform.isMobile,
            "pf.isTablet": platform.isTablet,
            "pf.inset": [platform.insetLeft, platform.insetTop,
                         platform.insetRight, platform.insetBottom].join("/"),
            "pf.osSafe": platform.osSafeTop + "/" + platform.osSafeLeft,
            "pf.statusBarTop": platform.statusBarTop,
            "pf.platform": platform.platformName + " qt" + platform.qtMajor,
            "ui.forceMobileShell": forceMobileShell,
            "ui.compact": compact,
            "app.searchActive": app.searchActive,
            "app.title": app.currentTitle
        }
        // 外壳自己知道页面区 / 播放条 / 导航栏的真实几何，交给它补
        const item = s.item
        if (item && item.diagMetrics) {
            const extra = item.diagMetrics()
            for (const k in extra)
                m[k] = extra[k]
        }
        diag.capture(tag, m)
    }

    function syncShellState()
    {
        const item = shell.item
        if (!item)
            return
        win.shellSyncing = true
        item.pageIndex = win.pageIndex
        if (item.queueOpen !== undefined)
            item.queueOpen = win.queueOpen
        if (item.commentsOpen !== undefined)
            item.commentsOpen = win.commentsOpen
        if (item.lastContentPage !== undefined)
            item.lastContentPage = win.lastContentPage
        // MV 状态回填：新外壳重建后，若正处于 MV 页，用保存的载荷重新 open。
        if (item.mvReturnPage !== undefined)
            item.mvReturnPage = win.mvReturnPage
        if (item.restoreMv !== undefined && win.pageIndex === 4 && win.mvSession)
            item.restoreMv(win.mvSession)
        // 分屏状态也要进外壳：移动壳在宽而矮的半屏里默认会切成左侧导航，
        // 车机要求跟竖屏一致（底部标签栏），所以由它关掉侧栏布局。
        if (item.inMultiWindow !== undefined)
            item.inMultiWindow = win.inMultiWindow
        win.shellSyncing = false
    }

    Connections {
        target: shell.item
        ignoreUnknownSignals: true
        function onPageIndexChanged() {
            const item = shell.item
            if (!item || win.shellSyncing)
                return
            win.pageIndex = item.pageIndex
            if (item.lastContentPage !== undefined)
                win.lastContentPage = item.lastContentPage
            if (item.queueOpen !== undefined)
                win.queueOpen = item.queueOpen
            if (item.commentsOpen !== undefined)
                win.commentsOpen = item.commentsOpen
        }
        function onQueueOpenChanged() {
            const item = shell.item
            if (item && !win.shellSyncing)
                win.queueOpen = item.queueOpen
        }
        function onCommentsOpenChanged() {
            const item = shell.item
            if (item && !win.shellSyncing)
                win.commentsOpen = item.commentsOpen
        }
    }

    // 横竖屏与分屏切换：尺寸、可见状态、屏幕、DPR 任一变化都重新评估
    onWidthChanged: { formFactorTimer.restart(); win.diagSoon("尺寸变化") }
    onHeightChanged: { formFactorTimer.restart(); win.diagSoon("尺寸变化") }
    onVisibilityChanged: {
        platform.refreshInsets(win)
        theme.setViewport(win.width, win.height, true)
        formFactorTimer.restart()
        win.diagSoon("可见性变化")
    }
    onScreenChanged: { formFactorTimer.restart(); win.diagSoon("换屏") }
    onPageIndexChanged: {
        win.uiLog("切页 -> " + win.pageName(win.pageIndex))
        win.diagSoon("切页 " + win.pageIndex)
    }

    Component.onCompleted: {
        // Qt6 才有自动 safeArea padding，先接管掉（Qt5 内部直接返回）
        win.bindSafeAreaPadding()
        // 首次运行许可协议：未签署就全屏弹出（在 showPlayerOnStart 之前，
        // 协议未接受时不该直接进播放页）
        pact.init()
        // 车机冷启动时窗口尺寸可能要到 show 之后才落到真实值，先按当前尺寸定一次形态
        win.evaluateFormFactor()
        formFactorTimer.restart()
        win.diagSoon("启动")
        // 有播放历史/续播状态：冷启动直接进播放页（用户上次在听歌）。
        // 同步外壳：Loader.onLoaded 可能早于这里发生，必须主动推一次 pageIndex。
        if (app.showPlayerOnStart && win.pageIndex === 0) {
            win.pageIndex = 1
            win.lastContentPage = 0
            win.syncShellState()
        }
        // 桌面端托盘：把窗口交给托盘控制器（托盘菜单「显示主界面」、点 ✕ 隐藏用）
        if (Qt.platform.os !== "android" && Qt.platform.os !== "ios"
                && typeof tray !== "undefined")
            tray.attach(win)
    }

    // 边缘拉伸热区：仅桌面端、非最大化时启用
    Item {
        id: resizeLayer
        anchors.fill: parent
        visible: platform.framelessSupported && !win.maximized
        z: 9999

        readonly property int edge: 5
        readonly property int corner: 14

        ResizeHandle {
            targetWindow: win
            edges: Qt.LeftEdge
            x: 0; y: resizeLayer.corner
            width: resizeLayer.edge
            height: parent.height - resizeLayer.corner * 2
        }
        ResizeHandle {
            targetWindow: win
            edges: Qt.RightEdge
            x: parent.width - resizeLayer.edge; y: resizeLayer.corner
            width: resizeLayer.edge
            height: parent.height - resizeLayer.corner * 2
        }
        ResizeHandle {
            targetWindow: win
            edges: Qt.TopEdge
            x: resizeLayer.corner; y: 0
            width: parent.width - resizeLayer.corner * 2
            height: resizeLayer.edge
        }
        ResizeHandle {
            targetWindow: win
            edges: Qt.BottomEdge
            x: resizeLayer.corner; y: parent.height - resizeLayer.edge
            width: parent.width - resizeLayer.corner * 2
            height: resizeLayer.edge
        }
        ResizeHandle {
            targetWindow: win
            edges: Qt.LeftEdge | Qt.TopEdge
            x: 0; y: 0
            width: resizeLayer.corner
            height: resizeLayer.corner
        }
        ResizeHandle {
            targetWindow: win
            edges: Qt.RightEdge | Qt.TopEdge
            x: parent.width - resizeLayer.corner; y: 0
            width: resizeLayer.corner
            height: resizeLayer.corner
        }
        ResizeHandle {
            targetWindow: win
            edges: Qt.LeftEdge | Qt.BottomEdge
            x: 0; y: parent.height - resizeLayer.corner
            width: resizeLayer.corner
            height: resizeLayer.corner
        }
        ResizeHandle {
            targetWindow: win
            edges: Qt.RightEdge | Qt.BottomEdge
            x: parent.width - resizeLayer.corner; y: parent.height - resizeLayer.corner
            width: resizeLayer.corner
            height: resizeLayer.corner
        }
    }

    // 内置浏览器（应用内 WebView）：用字符串 source 条件加载，Qt 5 兼容构建
    // 没有 QtWebView 模块时根本不解析这个文件，不会把整个 Main.qml 拖垮。
    Loader {
        id: browserLoader
        anchors.fill: parent
        z: 9000
        source: browser.available ? "qrc:/qml/BrowserWindow.qml" : ""
    }

    // 返回键优先级：内置浏览器（先网页历史后退，退无可退再关闭）最优先，
    // 否则外层页面的逐级回退会动到浮层背后的页面。
    //
    // Android 的返回键会同时走 Keys.onReleased 和 onClosing 两条通道（两条都要接，
    // 因为部分机型只剩其中一条）。同一次按键如果两边都处理，第一条浏览器后退、
    // 第二条又退一级（甚至把浏览器关掉）。用时间戳把同一次按键的后续调用吞掉。
    property double browserBackAt: 0
    function handleBrowserBack() {
        const now = Date.now()
        // 统一去抖：无论浏览器是否打开，同一次按键的两条通道间隔仅几 ms，
        // 这里只放第一条通过。150ms 足够覆盖双通道，又不误伤用户的下一次独立按键。
        // 关键：以前这个时间戳只在浏览器打开时更新，浏览器关闭后走 handleBack 的两条
        // 通道都不更新它 → 一次按键退两级（播放页→首页→直接退后台）。
        if (now - win.browserBackAt < 150) return true
        win.browserBackAt = now
        if (browser.opened) {
            // 浏览器场景始终吞掉本次按键：退网页历史，退无可退才关浏览器，
            // 绝不让底层页面同时回退。
            const item = browserLoader.item
            if (!(item && item.handleBack && item.handleBack()))
                browser.close()
            return true
        }
        // 浏览器未打开：放行给调用方逐级 handleBack；时间戳已更新，
        // 同一次按键的第二条通道会被上面的去抖吞掉。
        return false
    }

    // 无边框窗口没有系统边框：浅色主题下窗口边缘与桌面/白底完全融合，拖动和
    // 缩放时找不到边界。补一圈 1px 强边界（最大化时贴屏幕边，不需要）。
    Rectangle {
        anchors.fill: parent
        visible: platform.framelessSupported && !win.maximized
        color: "transparent"
        border.width: 1
        border.color: theme.lineStrong
        z: 8500
    }

    // 全局轻提示：所有页面通过 app 信号统一在这里展示。
    // 挂在窗口层而不是 Overlay.overlay，跨 Qt5/Qt6 行为一致；
    // z 高于窗口拉伸热区，但隐藏时 visible=false 不拦截点击。
    Toast {
        id: toast
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Math.round(theme.spaceLg * 5)
        z: 10000
    }

    // 首次运行许可协议（参照 lx-music-mobile 的 PactModal）：
    // 未签署前全屏盖住整个应用，「不接受」直接退出；签署状态持久化 pactAccepted。
    PactDialog {
        id: pact
        z: 10050
        visible: false
        afterAccept: function() {
            toast.show("本软件完全免费且开源，如果你是花钱购买的，请直接给差评！", "info")
        }
    }

    // ---- 点 ✕ 时的行为询问（托盘可用且没记住过选择时才弹）----
    // 「最小化到托盘」= 隐藏窗口、音乐继续、托盘点开恢复；「退出」= 真正结束进程。
    // 勾选「记住我的选择」后写 settings.ini 的 closeAction 键，onClosing 直接走记住的行为。
    Popup {
        id: closeAsk
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(420, win.width - 48)
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            color: theme.card
            border.color: theme.line
            border.width: 1
            radius: theme.radiusLg
        }
        function openCloseDialog() { rememberClose.checked = false; open() }
        contentItem: ColumnLayout {
            spacing: theme.spaceSm
            Label {
                text: "关闭福瑞音乐"
                font.pixelSize: theme.fontLg
                font.weight: Font.DemiBold
                color: theme.text
            }
            Label {
                text: "点关闭按钮时想执行什么？勾选后下次将不再询问。"
                wrapMode: Text.WordWrap
                color: theme.subText
                font.pixelSize: theme.fontSm
            }
            CheckBox {
                id: rememberClose
                text: "记住我的选择"
                font.pixelSize: theme.fontSm
                contentItem: Label {
                    text: rememberClose.text
                    font: rememberClose.font
                    color: theme.text
                    verticalAlignment: Text.AlignVCenter
                    leftPadding: rememberClose.indicator ? rememberClose.indicator.width + rememberClose.spacing : 0
                }
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: theme.spaceSm
                Button {
                    text: "最小化到托盘"
                    onClicked: {
                        if (rememberClose.checked)
                            app.setSetting("closeAction", "tray")
                        tray.hideWindow()
                        closeAsk.close()
                    }
                }
                Button {
                    text: "退出"
                    highlighted: true
                    onClicked: {
                        if (rememberClose.checked)
                            app.setSetting("closeAction", "exit")
                        closeAsk.close()
                        tray.quitApp()
                    }
                }
            }
        }
    }

    Connections {
        target: app
        function onToast(message) { toast.show(message, "info") }
        // 带语义色的通知（登录失败 / MV 解析失败 / 无数据等）
        function onNotify(message, kind) { toast.show(message, kind) }
        // 搜索完成 / 换源成功之类的好消息不再弹条：
        // 页面里已经有「搜索到 N 首」和「VIP 替代 · X」角标，这里再弹只是噪音
        function onLoginStateChanged(sourceId, ok, message) {
            toast.show((ok ? "登录成功：" : "登录失败：") + message,
                       ok ? "success" : "error")
        }
        function onDownloadFinished(path) { toast.show("下载完成：" + path, "success") }
        // 兜底开关：车机分屏后底部多出空白时用户会来关这个开关。
        // 关/开都必须留痕（含当时的安全区），否则这次尝试在日志里查不到任何证据。
        function onIgnoreBottomInsetChanged() {
            win.uiLog("忽略底部安全区=" + (app.ignoreBottomInset ? 1 : 0))
            platform.refreshInsets(win)
            win.diagSoon("忽略安全区开关")
        }
    }

    // 在线更新：启动自动检查与下载失败用全局 Toast；有新版本时引导到「设置」页，
    // 弹层（更新说明/下载进度/安装）内聚在 SettingsPage 里
    Connections {
        target: updater
        function onCheckFinished(hasUpdate, message) {
            if (hasUpdate)
                toast.show("发现新版本 " + updater.remoteVersion + "，可到「设置」页更新", "info")
        }
        function onDownloadFinished(path) { toast.show("更新包下载完成：" + path, "success") }
        function onDownloadFailed(error) { toast.show("更新下载失败：" + error, "error") }
    }

}
