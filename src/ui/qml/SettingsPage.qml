import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
// FileDialog：Qt6 在 Android/Windows/macOS 是原生选择器；Qt5.15 兼容层用
// QtQuick.Dialogs 1.x（fileUrl/fileUrls），onAccepted 里已做两套 API 兼容
import QtQuick.Dialogs
// Window.window：收款码全屏层挂在窗口根，页面靠它取到（页面自身只占内容区）
import QtQuick.Window 2.15

Item {
    id: root

    readonly property bool isDark: theme.dark
    readonly property color cBg: theme.bg
    readonly property color cCard: theme.card
    readonly property color cText: theme.text
    readonly property color cSub: theme.subText
    readonly property color cPrimary: theme.accent
    readonly property color cVip: theme.vip
    readonly property color cLine: theme.line
    readonly property color cPrimarySoft: theme.accentSoft
    readonly property color cPrimaryPress: Qt.darker(theme.accent, 1.18)
    readonly property color cPrimaryHover: Qt.lighter(theme.accent, 1.1)

    readonly property var qualityKeys: ["standard", "high", "lossless", "hires"]
    // 离线缓存容量档位（MB）：与后端 Settings 的 offlineCacheLimitMB 对应
    readonly property var offlineLimitSizes: [1024, 2048, 4096, 8192]
    // 取链顺序：与后端 Settings 的 sourceFirst 取值一一对应（旧值 platform 已下线）
    readonly property var sourceFirstKeys: ["vip", "custom"]
    // 响应式左右留白
    readonly property real sideMargin: Math.max(16, Math.min(36, Math.round(root.width * 0.035)))
    // 在线解析音源风险确认：输入「我自己承担后果」后连点「导入」的已点次数（满 7 次才初始化）
    property int unlockClicks: 0
    // 表单最大宽度：横屏手机只有 300dp 高，再让一行下拉框铺满 700dp 宽会非常难读；
    // 大屏（平板横屏/车机）反而要宽一点，免得 900dp 宽度只用到中间一条。
    readonly property real formMaxWidth: root.width >= 1000 ? 900
                                        : (root.width > root.height * 1.12 ? 680 : 820)
    // 安全区（状态栏/挖孔）已由外壳统一内缩，这里只留少量呼吸空间（旧值 12/16/28 偏大）
    readonly property real pageTopMargin: root.height < 480 ? 6 : (root.width < 700 ? 5 : 10)
    // 在线音源（LX 脚本）列表默认收起：脚本可能有十几个，每项又有能力说明、状态和时间，
    // 全展开会把设置页撑得很长；点标题即可展开/收起。
    property bool sourcesExpanded: false
    // 本次检查更新是否由用户在本页主动点「检查更新」发起。
    // 后台/启动自动检查只留一条全局 Toast，不再自动弹更新说明盖住整页；
    // 只有手动点检查才展开弹层（否则用户正在用别的设置项，突然被一层说明挡住）。
    property bool manualCheck: false
    // 诊断日志尾部同样默认收起：那块是等宽字体的原始快照/日志尾巴，平时没人看，
    // 摊在页面上能占掉半屏。只在打开「写入日志文件」后出现，点标题才展开。
    property bool diagLogExpanded: false


    // themeCombo.currentIndex 已经绑到 theme.mode，外部（标题栏快捷按钮）改主题时会自动跟随，
    // 这里再用 Connections 赋值等于把绑定改成一次性数值，反而让后续变化失效

    Flickable {
        anchors.fill: parent
        contentWidth: width
        contentHeight: formCol.height + formCol.anchors.topMargin + 28
        clip: true

        ColumnLayout {
            id: formCol
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.top: parent.top
            width: Math.max(240, Math.min(parent.width - 2 * root.sideMargin, root.formMaxWidth))
            anchors.topMargin: root.pageTopMargin
            spacing: 8

            // 大标题（与搜索/音乐库同版式）
            Text {
                Layout.fillWidth: true
                text: "设置"
                color: cText
                // 与账号页页头统一到 24px / 次级 13px（旧值 30/14 明显更大）
                font.pixelSize: theme.fontXl + 4
                font.bold: true
                font.letterSpacing: -0.3
            }
            Text {
                Layout.fillWidth: true
                text: "外观、音质与在线音源"
                color: cSub
                font.pixelSize: theme.fontMd
            }

            Text { Layout.fillWidth: true; text: "外观主题"; color: cSub; font.pixelSize: 12 }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6
                ComboBox {
                    id: themeCombo
                    Layout.fillWidth: true
                    Layout.preferredHeight: theme.touchMin
                    // 跟随系统 / 浅色 / 深色，选择后立即生效并写入设置
                    model: ["跟随系统", "浅色", "深色"]
                    currentIndex: theme.mode === "light" ? 1 : (theme.mode === "dark" ? 2 : 0)
                    background: Rectangle { color: cCard; radius: 6; border.color: cLine }
                    contentItem: Text {
                        text: themeCombo.displayText
                        color: cText
                        font.pixelSize: 13
                        leftPadding: 8
                        verticalAlignment: Text.AlignVCenter
                    }
                    onActivated: theme.mode = index === 0 ? "system" : (index === 1 ? "light" : "dark")
                }
                Text {
                    visible: !theme.systemThemeSupported
                    Layout.fillWidth: true
                    text: "当前平台不支持跟随系统"
                    color: cSub
                    font.pixelSize: theme.fontSm
                    wrapMode: Text.Wrap
                }
            }

            // 底部安全区完全自动：系统栏让位、表面真实越界、可用区让出三种情况在
            // PlatformAdapter 里已经按窗口几何 + 系统上报值分清，不再提供手动开关
            // （手动开关会让「自动判错」与「开关没关」混在一起，反而更难排查）。

            // 歌词字号与外观：字号、译文缩放、行距、对齐、背景、进度线均由设置页持久化
            Text { Layout.fillWidth: true; text: "歌词字号"; color: cSub; font.pixelSize: 12 }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text { Layout.fillWidth: true; text: "字号缩放"; color: cText; font.pixelSize: 13 }
                    Text {
                        text: theme.lyricFontScale + "%"
                        color: cPrimary
                        font.pixelSize: theme.fontSm
                        font.bold: true
                    }
                    Button {
                        id: resetLyricScaleBtn
                        text: "默认"
                        Layout.preferredWidth: 56
                        Layout.preferredHeight: theme.touchMin
                        background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                        contentItem: Text {
                            text: resetLyricScaleBtn.text
                            color: cPrimary
                            font.pixelSize: theme.fontSm
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        onClicked: theme.lyricFontScale = 100
                    }
                }
                Slider {
                    id: lyricScaleSlider
                    Layout.fillWidth: true
                    Layout.preferredHeight: theme.touchMin
                    from: 75
                    to: 175
                    stepSize: 5
                    // 不能用 value 绑定：Slider 拖动时会自行写 value，绑定会被悄悄清掉，
                    // 之后点「默认」或外部改设置滑块就不跟了。用 Connections 双向同步。
                    Component.onCompleted: value = theme.lyricFontScale
                    Connections {
                        target: theme
                        function onLyricFontScaleChanged() {
                            if (Math.abs(lyricScaleSlider.value - theme.lyricFontScale) > 0.5)
                                lyricScaleSlider.value = theme.lyricFontScale
                        }
                    }
                    onMoved: theme.lyricFontScale = Math.round(value)
                    background: Rectangle {
                        x: lyricScaleSlider.leftPadding
                        y: lyricScaleSlider.topPadding + lyricScaleSlider.availableHeight / 2 - 2
                        width: lyricScaleSlider.availableWidth
                        height: 4
                        radius: 2
                        color: cLine
                        Rectangle {
                            width: lyricScaleSlider.visualPosition * parent.width
                            height: parent.height
                            radius: 2
                            color: cPrimary
                        }
                    }
                    handle: Rectangle {
                        x: lyricScaleSlider.leftPadding
                           + lyricScaleSlider.visualPosition * lyricScaleSlider.availableWidth - 9
                        y: lyricScaleSlider.topPadding + lyricScaleSlider.availableHeight / 2 - 9
                        width: 18
                        height: 18
                        radius: 9
                        color: cPrimary
                        border.color: cCard
                        border.width: 2
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 0
                    Text {
                        text: "未唱歌词"
                        color: Qt.rgba(cText.r, cText.g, cText.b, 0.45)
                        font.pixelSize: Math.round(14 * theme.lyricFontScale / 100)
                    }
                    Text {
                        text: " · 正在唱"
                        color: theme.lyricHighlight
                        font.pixelSize: Math.round(14 * theme.lyricFontScale / 100)
                        font.bold: true
                    }
                    Item { Layout.fillWidth: true }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text { Layout.fillWidth: true; text: "封面作为歌词背景"; color: cText; font.pixelSize: 13 }
                    Switch {
                        checked: theme.coverLyricBackground
                        onToggled: theme.coverLyricBackground = checked
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text { Layout.fillWidth: true; text: "歌词对齐"; color: cText; font.pixelSize: 13 }
                    ComboBox {
                        id: lyricAlignCombo
                        Layout.preferredWidth: 160
                        Layout.preferredHeight: theme.touchMin
                        model: ["自动（宽屏左/竖屏中）", "左对齐", "居中", "右对齐"]
                        currentIndex: ["auto", "left", "center", "right"].indexOf(theme.lyricAlign)
                        onActivated: theme.lyricAlign = ["auto", "left", "center", "right"][index]
                        background: Rectangle { color: cCard; radius: 6; border.color: cLine }
                        contentItem: Text {
                            text: lyricAlignCombo.displayText
                            color: cText
                            font.pixelSize: theme.fontSm
                            verticalAlignment: Text.AlignVCenter
                            leftPadding: 8
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text { Layout.fillWidth: true; text: "译文缩放"; color: cText; font.pixelSize: 13 }
                    Text { text: theme.lyricTransScale + "%"; color: cPrimary; font.pixelSize: theme.fontSm }
                    Button {
                        text: "默认"
                        Layout.preferredWidth: 56
                        Layout.preferredHeight: theme.touchMin
                        background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                        contentItem: Text {
                            text: parent.text
                            color: cPrimary
                            font.pixelSize: theme.fontSm
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        onClicked: theme.lyricTransScale = 100
                    }
                }
                Slider {
                    id: transScaleSlider
                    Layout.fillWidth: true
                    Layout.preferredHeight: theme.touchMin
                    from: 60; to: 160; stepSize: 5
                    Component.onCompleted: value = theme.lyricTransScale
                    Connections {
                        target: theme
                        function onLyricStyleChanged() {
                            if (Math.abs(transScaleSlider.value - theme.lyricTransScale) > 0.5)
                                transScaleSlider.value = theme.lyricTransScale
                        }
                    }
                    onMoved: theme.lyricTransScale = Math.round(value)
                    background: Rectangle {
                        x: transScaleSlider.leftPadding
                        y: transScaleSlider.topPadding + transScaleSlider.availableHeight / 2 - 2
                        width: transScaleSlider.availableWidth; height: 4; radius: 2; color: cLine
                        Rectangle {
                            width: transScaleSlider.visualPosition * parent.width
                            height: parent.height; radius: 2; color: cPrimary
                        }
                    }
                    handle: Rectangle {
                        x: transScaleSlider.leftPadding
                           + transScaleSlider.visualPosition * transScaleSlider.availableWidth - 9
                        y: transScaleSlider.topPadding + transScaleSlider.availableHeight / 2 - 9
                        width: 18; height: 18; radius: 9; color: cPrimary; border.color: cCard; border.width: 2
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text { Layout.fillWidth: true; text: "歌词行距"; color: cText; font.pixelSize: 13 }
                    Text { text: theme.lyricLineGap + " px"; color: cPrimary; font.pixelSize: theme.fontSm }
                    Button {
                        text: "默认"
                        Layout.preferredWidth: 56
                        Layout.preferredHeight: theme.touchMin
                        background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                        contentItem: Text {
                            text: parent.text
                            color: cPrimary
                            font.pixelSize: theme.fontSm
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        onClicked: theme.lyricLineGap = 2
                    }
                }
                Slider {
                    id: lineGapSlider
                    Layout.fillWidth: true
                    Layout.preferredHeight: theme.touchMin
                    from: 0; to: 24; stepSize: 1
                    Component.onCompleted: value = theme.lyricLineGap
                    Connections {
                        target: theme
                        function onLyricStyleChanged() {
                            if (Math.abs(lineGapSlider.value - theme.lyricLineGap) > 0.5)
                                lineGapSlider.value = theme.lyricLineGap
                        }
                    }
                    onMoved: theme.lyricLineGap = Math.round(value)
                    background: Rectangle {
                        x: lineGapSlider.leftPadding
                        y: lineGapSlider.topPadding + lineGapSlider.availableHeight / 2 - 2
                        width: lineGapSlider.availableWidth; height: 4; radius: 2; color: cLine
                        Rectangle {
                            width: lineGapSlider.visualPosition * parent.width
                            height: parent.height; radius: 2; color: cPrimary
                        }
                    }
                    handle: Rectangle {
                        x: lineGapSlider.leftPadding
                           + lineGapSlider.visualPosition * lineGapSlider.availableWidth - 9
                        y: lineGapSlider.topPadding + lineGapSlider.availableHeight / 2 - 9
                        width: 18; height: 18; radius: 9; color: cPrimary; border.color: cCard; border.width: 2
                    }
                }
            }

            Text { Layout.fillWidth: true; text: "音质"; color: cSub; font.pixelSize: 12 }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                ComboBox {
                    id: qualityCombo
                    Layout.fillWidth: true
                    Layout.preferredHeight: theme.touchMin
                    model: ["标准", "高品", "无损", "Hi-Res"]
                    // 绑定而不是在 onCompleted 里赋一次值：开放接口/其它页面改 app.quality 时这里才不会留在旧档
                    currentIndex: Math.max(0, root.qualityKeys.indexOf(app.quality))
                    background: Rectangle { color: cCard; radius: 6; border.color: cLine }
                    contentItem: Text {
                        text: qualityCombo.displayText
                        color: cText
                        font.pixelSize: 13
                        leftPadding: 8
                        verticalAlignment: Text.AlignVCenter
                    }
                    onActivated: app.setSetting("quality", root.qualityKeys[index])
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text { Layout.fillWidth: true; text: "取链顺序"; color: cText; font.pixelSize: 13 }
                ComboBox {
                    id: orderCombo
                    Layout.preferredWidth: 168
                    Layout.preferredHeight: theme.touchMin
                    model: ["VIP 优先", "全部自定义"]
                    currentIndex: Math.max(0, root.sourceFirstKeys.indexOf(app.sourceFirstOrder))
                    background: Rectangle { color: cCard; radius: 6; border.color: cLine }
                    contentItem: Text {
                        text: orderCombo.displayText
                        color: cText
                        font.pixelSize: 13
                        leftPadding: 8
                        verticalAlignment: Text.AlignVCenter
                    }
                    onActivated: app.setSetting("sourceFirst", root.sourceFirstKeys[index])
                }
            }

            Text {
                Layout.fillWidth: true
                text: app.sourceFirstOrder === "custom"
                      ? "所有歌曲都先向自定义/在线音源取链，取不到再回落原平台直链。自定义音源失败少、起播快，但音质取决于音源本身。"
                      : "VIP / 平台判定不可播的歌曲跳过原平台直链，直接从自定义/在线音源取链，省掉一次注定失败的请求；普通歌曲仍走平台正版直链。"
                color: cSub
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }

            // 「VIP 替代音源」「自动跨源换源」固定开启，不再暴露开关

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text { Layout.fillWidth: true; text: "音源并行竞速"; color: cText; font.pixelSize: 13 }
                Switch {
                    checked: app.sourceRaceEnabled
                    onToggled: app.setSetting("sourceRace", checked)
                }
            }

            Text {
                Layout.fillWidth: true
                text: "开启后最多同时向 3 个在线音源取链，谁先返回可用地址就用谁，慢源不会拖住其他源；关闭则按成绩从高到低逐个尝试。"
                color: cSub
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }

            // 前台播放时自动屏幕常亮，不再暴露开关

            // ---- 收藏歌单离线缓存 ----
            // 只针对各平台「我喜欢的音乐」：整首音频 + 歌词落本机，播放直接本地起播。
            // 不放「全部歌单」的选项：普通歌单几十上百首，缓存一次能把手机塞满，
            // 而收藏才是用户反复听、最在意切歌速度的那一档。
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text { Layout.fillWidth: true; text: "收藏歌单离线缓存"; color: cText; font.pixelSize: 13 }
                Switch {
                    checked: app.offlineCacheEnabled
                    onToggled: app.offlineCacheEnabled = checked
                }
            }

            Text {
                Layout.fillWidth: true
                text: "默认「听过就缓存」：收藏里的歌播过一次，就把整首音频和歌词存到本机，"
                      + "下次再听直接从本地起播，切歌不用等取链和缓冲；歌词一起就位，不会出现歌响了词还在转圈。"
                      + "没听过的不会预先下载，不白烧流量。"
                      + "想整个歌单都能离线听，在曲库里长按歌单封面，选「缓存全部曲目」。"
                color: cSub
                font.pixelSize: theme.fontSm
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    Layout.fillWidth: true
                    text: app.offlineCacheStatus
                    color: app.offlineCacheBusy ? cPrimary : cSub
                    font.pixelSize: theme.fontSm
                    elide: Text.ElideRight
                }
                ComboBox {
                    id: offlineLimitCombo
                    Layout.preferredWidth: 108
                    Layout.preferredHeight: theme.touchMin
                    model: ["1 GB", "2 GB", "4 GB", "8 GB"]
                    currentIndex: Math.max(0, root.offlineLimitSizes.indexOf(app.offlineCacheLimitMB))
                    background: Rectangle { color: cCard; radius: 6; border.color: cLine }
                    contentItem: Text {
                        text: offlineLimitCombo.displayText
                        color: cText
                        font.pixelSize: 13
                        leftPadding: 8
                        verticalAlignment: Text.AlignVCenter
                    }
                    onActivated: app.offlineCacheLimitMB = root.offlineLimitSizes[index]
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Rectangle {
                    Layout.preferredHeight: theme.touchMin
                    Layout.preferredWidth: 148
                    radius: 6
                    color: cPrimarySoft
                    Text {
                        anchors.centerIn: parent
                        text: app.offlineCacheBusy ? "正在缓存…" : "缓存全部收藏"
                        color: cPrimary
                        font.pixelSize: theme.fontSm
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: {
                            if (app.offlineCacheBusy) {
                                app.notify("正在缓存中，等这一轮跑完再点", "info")
                                return
                            }
                            app.cacheFavoritesNow()
                        }
                    }
                }
                Rectangle {
                    Layout.preferredHeight: theme.touchMin
                    Layout.preferredWidth: 72
                    radius: 6
                    color: cLine
                    Text { anchors.centerIn: parent; text: "清理"; color: cText; font.pixelSize: theme.fontSm }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: app.clearOfflineCache()
                    }
                }
                Item { Layout.fillWidth: true }
            }


            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text { Layout.fillWidth: true; text: "漫游模式"; color: cText; font.pixelSize: 13 }
                Switch {
                    checked: app.roamMode
                    onToggled: app.setSetting("roamMode", checked)
                }
            }

            Text {
                Layout.fillWidth: true
                text: "开启后，从搜索/单曲/推荐进入的队列播完会自动按当前歌曲推荐相似歌曲继续播放；"
                      + "从歌单/榜单/收藏/历史进入的队列仍按歌单顺序播完。推荐取自汽水音乐公开接口，需联网。"
                color: cSub
                font.pixelSize: theme.fontSm
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text { Layout.fillWidth: true; text: "开放 API"; color: cText; font.pixelSize: 13 }
                Switch {
                    checked: app.openApiEnabled
                    onToggled: app.setSetting("openApi", checked)
                }
            }

            Text {
                Layout.fillWidth: true
                text: app.openApiEnabled
                      ? ("已开启 · 浏览器打开 " + app.openApiAddress
                         + " 即是本机网页控制台：播放状态、上一/下一首、进度与音量、播放队列，"
                         + "以及查看并一键复制运行日志；同一局域网里的手机/平板/电脑打开这个地址也能用")
                      : "关闭状态。开启后本机开放一个 HTTP 接口，供第三方脚本/工具（如桌面歌词、遥控脚本）读取播放状态与控制播放，与洛雪音乐开放 API 同类；同一局域网的手机/平板/电脑也能直接打开"
                color: cSub
                font.pixelSize: theme.fontSm
                wrapMode: Text.Wrap
            }

            // 访问令牌输入框已移除：开放 API 仅在可信局域网内使用，无需令牌鉴权。
            // C++ 侧 OpenApiServer 的 token 校验仍保留（未设置时放行），不影响既有行为。
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text { Layout.fillWidth: true; text: "写入日志文件"; color: cText; font.pixelSize: 13 }
                Switch {
                    checked: app.logToFile
                    onToggled: app.setSetting("logToFile", checked)
                }
            }

            Text {
                Layout.fillWidth: true
                text: app.logToFile
                      ? ("日志写入 " + app.logFilePath + "（单文件 furui.log，上限 80 MB，超限只保留最近一段）")
                      : "关闭状态。建议保持开启：车机/一体机没有 adb，出问题时只能靠这份日志"
                color: cSub
                font.pixelSize: theme.fontSm
                wrapMode: Text.Wrap
            }

            // 诊断区块（车机/平板排障：复制报告 / 分享 / 再抓一次）已按需求下线；
            // Main.qml 的 diagSnapshot 采集与 diag.copy/share 接口保留，布局钩子仍可
            // 通过 FURUI_CAPTURE 系列环境变量在无 UI 的情况下拿到现场数据。

            // 日志尾部折叠条：没开「写入日志文件」就整块不出现——关了日志压根没有
            // 内容可看，平白占半屏只会把下面的设置项挤走。
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                visible: app.logToFile
                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: theme.touchMin
                    Row {
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 6
                        // 与「在线音源」同一个 Canvas 三角：不依赖字体（▸/▾ 在部分
                        // Android 字体下渲染成方块，车机和真机都出现过）
                        Canvas {
                            id: diagChevron
                            width: 10
                            height: 10
                            onPaint: {
                                const ctx = getContext("2d")
                                ctx.clearRect(0, 0, width, height)
                                ctx.fillStyle = cPrimary
                                ctx.beginPath()
                                if (root.diagLogExpanded) {
                                    ctx.moveTo(1, 3); ctx.lineTo(9, 3); ctx.lineTo(5, 8)
                                } else {
                                    ctx.moveTo(2, 1); ctx.lineTo(8, 5); ctx.lineTo(2, 9)
                                }
                                ctx.closePath()
                                ctx.fill()
                            }
                            Component.onCompleted: requestPaint()
                            Connections {
                                target: root
                                function onDiagLogExpandedChanged() { diagChevron.requestPaint() }
                                function onCPrimaryChanged() { diagChevron.requestPaint() }
                            }
                        }
                        Text {
                            text: "最近一次布局快照与日志尾部"
                                  + (root.diagLogExpanded ? "" : " · 点击展开")
                            color: cText
                            font.pixelSize: 13
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: root.diagLogExpanded = !root.diagLogExpanded
                    }
                }
            }
            // 展开后才摊开：车机上连复制都嫌麻烦时，拍照也能带走
            Rectangle {
                Layout.fillWidth: true
                visible: app.logToFile && root.diagLogExpanded
                Layout.preferredHeight: visible
                                        ? Math.min(160, Math.max(60, diagText.implicitHeight + 16))
                                        : 0
                radius: 6
                color: root.isDark ? Qt.rgba(1, 1, 1, 0.05) : Qt.rgba(0, 0, 0, 0.03)
                border.width: 1
                border.color: cLine
                Flickable {
                    anchors.fill: parent
                    anchors.margins: 8
                    clip: true
                    contentWidth: width
                    contentHeight: diagText.implicitHeight
                    Text {
                        id: diagText
                        width: parent.width
                        // lastReport 在首次进入曲库页之前是 null（QRect 尚未采集），
                        // 直接取 .length 会抛 TypeError，这里按空串兜底
                        // lastReport 在首次采集前是空串；退出时引擎析构还可能让 diag 变空，
                        // 两种都要兜住，否则控制台会刷 TypeError
                        text: (typeof diag !== "undefined" && diag !== null
                               && (diag.lastReport || "").length > 0)
                              ? diag.lastReport
                              : "（还没有布局快照：切换一次页面或转一次屏就会记录）"
                        color: cSub
                        font.pixelSize: 11
                        font.family: "monospace"
                        wrapMode: Text.WrapAnywhere
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: cLine }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: theme.touchMin
                    Row {
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 6
                        // 用 Canvas 画三角形，不依赖字体：之前用「▸/▾」在部分 Android
                        // 字体下渲染成方块/乱码（车机和真机都出现过）
                        Canvas {
                            id: expandChevron
                            width: 10
                            height: 10
                            onPaint: {
                                const ctx = getContext("2d")
                                ctx.clearRect(0, 0, width, height)
                                ctx.fillStyle = cPrimary
                                ctx.beginPath()
                                if (root.sourcesExpanded) {
                                    ctx.moveTo(1, 3); ctx.lineTo(9, 3); ctx.lineTo(5, 8)
                                } else {
                                    ctx.moveTo(2, 1); ctx.lineTo(8, 5); ctx.lineTo(2, 9)
                                }
                                ctx.closePath()
                                ctx.fill()
                            }
                            Component.onCompleted: requestPaint()
                            Connections {
                                target: root
                                function onSourcesExpandedChanged() { expandChevron.requestPaint() }
                                function onCPrimaryChanged() { expandChevron.requestPaint() }
                            }
                        }
                        Text {
                            text: "在线音源（LX 脚本）"
                                  + (app.scriptSources.length > 0 ? "（" + app.scriptSources.length + "）" : "")
                                  + (root.sourcesExpanded ? "" : " · 点击展开")
                            color: cText
                            font.pixelSize: 13
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: root.sourcesExpanded = !root.sourcesExpanded
                    }
                }
                Rectangle {
                    Layout.preferredWidth: 72
                    Layout.preferredHeight: theme.touchMin
                    radius: 6
                    color: cPrimarySoft
                    Text { anchors.centerIn: parent; text: "发现音源"; color: cPrimary; font.pixelSize: theme.fontSm }
                    // 在线解析音源未通过风险确认前，手动重扫仓库同样被拦下
                    MouseArea {
                        anchors.fill: parent
                        onClicked: {
                            if (!app.onlineSourcesUnlocked) {
                                app.notify("在线解析音源未启用：请在下方输入「我自己承担后果」并连点「导入」完成风险确认", "warning")
                                return
                            }
                            app.rescanScriptSources()
                        }
                    }
                }
                Rectangle {
                    Layout.preferredWidth: 72
                    Layout.preferredHeight: theme.touchMin
                    radius: 6
                    color: cPrimarySoft
                    Text { anchors.centerIn: parent; text: "全部检查"; color: cPrimary; font.pixelSize: theme.fontSm }
                    MouseArea { anchors.fill: parent; onClicked: app.checkAllScriptSources() }
                }
            }
            // 列表详情（说明 + 导入框 + 每个源的状态卡片）整体可折叠
            ColumnLayout {
                Layout.fillWidth: true
                visible: root.sourcesExpanded
                spacing: 8

                Text {
                    Layout.fillWidth: true
                    text: "音源（内置平台与在线解析）默认都不初始化：需在下方输入框输入「我自己承担后果」并连点「导入」7 次完成风险确认，未确认前内置平台（网易云/QQ/酷狗/酷我/咪咕/汽水）的搜索与取链请求全部被拦下、也不会从 pdone/lx-music-source 仓库解析导入脚本。确认后立即解锁内置平台并解析仓库（LX 脚本协议）。脚本在内嵌 QuickJS 中运行，无 Node/文件/进程能力，仅开放受限网络请求；上游已下架的恶意脚本（如 LX 独家音源）会被拒绝并自动移除。多数公开源只提供播放取链、不提供搜索，能力会如实标注在下方。列表顺序即实际取链优先级（成功升权、失败降权）。"
                color: cSub
                font.pixelSize: theme.fontSm
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                TextField {
                    id: scriptUrlField
                    Layout.fillWidth: true
                    Layout.preferredHeight: theme.touchMin
                    placeholderText: "https://.../latest.js"
                    color: cText
                    font.pixelSize: 12
                    leftPadding: 8
                    background: Rectangle { color: cCard; radius: 6; border.color: cLine }
                    // 文字一变（哪怕改一个字符）就重置连点计数，防止半路粘贴干扰
                    onTextChanged: if (text.trim() !== "我自己承担后果") root.unlockClicks = 0
                }
                Button {
                    id: importScriptBtn
                    text: "导入"
                    Layout.preferredWidth: 56
                    Layout.preferredHeight: theme.touchMin
                    background: Rectangle { radius: 6; color: importScriptBtn.down ? cPrimaryPress : cPrimary }
                    contentItem: Text { text: importScriptBtn.text; color: "#FFFFFF"; font.pixelSize: 12; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    onClicked: {
                        var u = scriptUrlField.text.trim()
                        // 风险确认闸门：在线解析音源（pdone/lx-music-source 仓库自动发现）
                        // 默认不初始化，必须输入「我自己承担后果」并连点「导入」满 7 次
                        // 才调用 app.seedOnlineSources() 放开。这不是普通 URL，走专用分支。
                        if (u === "我自己承担后果") {
                            if (app.onlineSourcesUnlocked) {
                                app.notify("在线解析音源已初始化过，无需重复确认", "info")
                                scriptUrlField.text = ""
                                root.unlockClicks = 0
                                return
                            }
                            root.unlockClicks++
                            if (root.unlockClicks >= 7) {
                                root.unlockClicks = 0
                                app.seedOnlineSources()
                                scriptUrlField.text = ""
                            } else {
                                app.notify("已确认风险，还需再点击「导入」" + (7 - root.unlockClicks) + " 次", "warning")
                            }
                            return
                        }
                        root.unlockClicks = 0
                        if (!u) return
                        app.importScriptSource(u)
                        scriptUrlField.text = ""
                    }
                }
            }
            Repeater {
                model: app.scriptSources
                delegate: ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            Layout.fillWidth: true
                            text: modelData.name + "  " + modelData.version
                            color: cText
                            font.pixelSize: 13
                            elide: Text.ElideRight
                        }
                        Rectangle {
                            // 状态徽标不可点，宽度跟着文字走：字号随 uiScale 放大才不会挤出边界
                            Layout.preferredWidth: Math.max(44, statusLabel.implicitWidth + 12)
                            Layout.preferredHeight: 20
                            radius: 4
                            color: modelData.status === "ok" ? cPrimarySoft
                                 : (modelData.status === "error" ? "#33FF5A5A" : cLine)
                            Text {
                                id: statusLabel
                                anchors.centerIn: parent
                                text: modelData.statusText
                                color: modelData.status === "ok" ? cPrimary
                                     : (modelData.status === "error" ? theme.danger : cSub)
                                font.pixelSize: theme.fontXs
                            }
                        }
                        Text {
                            text: modelData.enabled ? "禁用" : "启用"
                            color: cSub
                            font.pixelSize: theme.fontSm
                            // 行内文字按钮：热区撑到触控最小值，否则两个字宽手指点不准
                            Layout.preferredWidth: Math.max(theme.touchMin, implicitWidth)
                            Layout.preferredHeight: theme.touchMin
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            MouseArea {
                                anchors.fill: parent
                                onClicked: app.setScriptSourceEnabled(modelData.id, !modelData.enabled)
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text {
                            Layout.fillWidth: true
                            text: modelData.capability
                            color: cSub
                            font.pixelSize: theme.fontSm
                            elide: Text.ElideRight
                        }
                        Text {
                            text: "更新"
                            color: cPrimary
                            font.pixelSize: theme.fontSm
                            Layout.preferredWidth: Math.max(theme.touchMin, implicitWidth)
                            Layout.preferredHeight: theme.touchMin
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            MouseArea { anchors.fill: parent; onClicked: app.updateScriptSource(modelData.id) }
                        }
                        Text {
                            text: "检查"
                            color: cPrimary
                            font.pixelSize: theme.fontSm
                            Layout.preferredWidth: Math.max(theme.touchMin, implicitWidth)
                            Layout.preferredHeight: theme.touchMin
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            MouseArea { anchors.fill: parent; onClicked: app.checkScriptSource(modelData.id) }
                        }
                        Text {
                            text: "删除"
                            color: theme.danger
                            font.pixelSize: theme.fontSm
                            Layout.preferredWidth: Math.max(theme.touchMin, implicitWidth)
                            Layout.preferredHeight: theme.touchMin
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            MouseArea { anchors.fill: parent; onClicked: app.removeScriptSource(modelData.id) }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: modelData.sourcesText.length > 0
                        text: modelData.sourcesText
                        color: cSub
                        font.pixelSize: theme.fontXs
                        wrapMode: Text.Wrap
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: modelData.status === "error" && modelData.errorMsg.length > 0
                        text: "失败原因（" + modelData.errorType + "）：" + modelData.errorMsg
                        color: theme.danger
                        font.pixelSize: theme.fontXs
                        wrapMode: Text.Wrap
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "检查于 " + modelData.checkedText + " · 更新于 " + modelData.updatedText
                        color: cSub
                        font.pixelSize: theme.fontXs
                    }
                }
            }
            } // 在线音源详情（默认收起）

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: cLine }

            Text {
                Layout.fillWidth: true
                text: "登录全部在应用内完成：网易云 / QQ / 酷狗 / 咪咕支持内置二维码登录，网易云与咪咕另支持账号密码登录。"
                color: cSub
                font.pixelSize: theme.fontSm
                wrapMode: Text.Wrap
            }

            // Android / 车机：没有物理返回键兜底，给一个显式的「退出应用」入口。
            // 桌面（含触控优先的车机桌面壳）不展示，避免多余入口。
            RowLayout {
                Layout.fillWidth: true
                visible: !platform.isDesktop
                spacing: 8
                Text { Layout.fillWidth: true; text: "退出应用"; color: cText; font.pixelSize: 12 }
                Button {
                    id: quitAppBtn
                    text: "退出"
                    Layout.preferredWidth: 72
                    Layout.preferredHeight: theme.touchMin
                    background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                    contentItem: Text { text: quitAppBtn.text; color: cPrimary; font.pixelSize: 12; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    onClicked: app.quitApp()
                }
            }

            // 内置浏览器：地址栏可打开任意网页；登录页的官网登录也复用这个外壳。
            // 没有 QtWebView 后端的 Qt 5 兼容构建自动隐藏。
            RowLayout {
                Layout.fillWidth: true
                visible: browser.available
                spacing: 8
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Text { text: "内置浏览器"; color: cText; font.pixelSize: theme.fontMd }
                    Text {
                        Layout.fillWidth: true
                        text: "在应用内打开任意网页，地址栏可手动输入网址"
                        color: cSub
                        font.pixelSize: theme.fontSm
                        wrapMode: Text.Wrap
                    }
                }
                Button {
                    id: openBrowserBtn
                    text: "打开"
                    Layout.preferredWidth: 72
                    Layout.preferredHeight: theme.touchMin
                    background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                    contentItem: Text {
                        text: openBrowserBtn.text
                        color: cPrimary
                        font.pixelSize: 12
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    onClicked: browser.open("https://music.163.com/", "browse")
                }
            }

            // 汽水音乐设置区已移除（账号同步说明 + 汽水漫游开关）。汽水漫游保持默认开启，
            // 默认值见 AppController::qishuiRoam / PlayerController::advance。
            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: cLine }

            // 支持开发者：点开弹层看收款码。本软件免费无广告，开发全靠热情，
            // 这个入口是唯一「变现」途径，放在检查更新上面显眼但不打扰的位置。
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Text { text: "支持开发者"; color: cText; font.pixelSize: theme.fontMd }
                    Text {
                        Layout.fillWidth: true
                        text: "软件免费且无广告，请作者喝杯咖啡，鼓励持续更新"
                        color: cSub
                        font.pixelSize: theme.fontSm
                        wrapMode: Text.Wrap
                    }
                }
                Button {
                    id: supportBtn
                    text: "支持一下"
                    Layout.preferredHeight: theme.touchMin
                    background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                    contentItem: Text { text: supportBtn.text; color: cPrimary; font.pixelSize: theme.fontSm; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    onClicked: supportOverlay.show = true
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: cLine }

            // 意见反馈：组正文/截图/日志，调起系统邮件客户端发到指定邮箱
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Text { text: "意见反馈"; color: cText; font.pixelSize: theme.fontMd }
                    Text {
                        Layout.fillWidth: true
                        text: "遇到问题或有功能建议？写几句话发邮件给我们"
                        color: cSub
                        font.pixelSize: theme.fontSm
                        wrapMode: Text.Wrap
                    }
                }
                Button {
                    id: fbBtn
                    text: "写反馈"
                    Layout.preferredHeight: theme.touchMin
                    background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                    contentItem: Text { text: fbBtn.text; color: cPrimary; font.pixelSize: theme.fontSm; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    onClicked: feedbackOverlay.show = true
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: cLine }

            // 在线检测更新：检查 -> 弹层展示更新说明 -> 同意后应用内直接下载 -> 安装
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Text { text: app.appName + " v" + app.version; color: cText; font.pixelSize: theme.fontMd }
                    Text {
                        Layout.fillWidth: true
                        text: {
                            if (updater.checking) return "正在检查更新…"
                            if (updater.verifying) return "正在校验更新包 SHA-256…"
                            if (updater.downloading)
                                return "正在下载更新 " + (updater.progress >= 0 ? updater.progress + "%" : "…")
                            if (updater.downloadedPath.length > 0) return "更新包已就绪：" + updater.downloadedPath
                            // 只认 C++ 侧按点分版本号比较得出的结论：不能拿远端版本和本地版本做
                            // 字符串不等判断，否则远端清单比本机旧（如本机 1.4.9、镜像缓存里的
                            // 清单还是 1.4.8）时会误报「发现新版本 v1.4.8」
                            if (updater.hasUpdate)
                                return updater.lastResult.length > 0 ? updater.lastResult : "发现新版本 v" + updater.remoteVersion
                            // 「拿到清单且确实不新」与「一条清单都没拉到」要分开显示，
                            // 否则断网时也会写「已是最新版本」
                            return updater.lastResult.length > 0 ? updater.lastResult : "已是最新版本"
                        }
                        color: updater.hasUpdate ? cPrimary : cSub
                        font.pixelSize: theme.fontSm
                        elide: Text.ElideMiddle
                    }
                }
                Button {
                    id: checkBtn
                    text: updater.checking ? "检查中…" : "检查更新"
                    Layout.preferredHeight: theme.touchMin
                    enabled: !updater.checking && !updater.downloading && !updater.verifying
                    background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                    contentItem: Text { text: checkBtn.text; color: cPrimary; font.pixelSize: theme.fontSm; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    onClicked: {
                        // 手动检查：允许弹出更新说明（自动检查只提示、不弹层）
                        root.manualCheck = true
                        updater.checkForUpdates()
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: cLine }

            Text {
                Layout.fillWidth: true
                text: app.appName + " " + app.version + "\n仅用于学习研究；请使用你拥有合法授权的自定义音源"
                color: cSub
                font.pixelSize: 12
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
            }
        }
    }

    // 意见反馈弹层：正文 + 截图（至多 4 张）+ 可选日志，经系统邮件客户端发出
    Rectangle {
        id: feedbackOverlay
        objectName: "feedbackOverlay"
        anchors.fill: parent
        z: 20
        color: "#88000000"
        visible: opacity > 0
        opacity: show ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 150 } }
        property bool show: false
        // 选中待发的截图（file:// URL 或本地路径，交 C++ 统一转换/校验）
        property var photos: []
        // 关闭不清内容：写到一半误触返回，回来还能接着写

        MouseArea { anchors.fill: parent; onClicked: feedbackOverlay.show = false }

        Rectangle {
            anchors.centerIn: parent
            width: Math.min(parent.width - 32, 520)
            height: Math.min(parent.height - 40, 640)
            radius: theme.radiusLg
            color: cCard

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 20
                spacing: 12

                Text {
                    Layout.fillWidth: true
                    text: "意见反馈"
                    color: cText
                    font.pixelSize: 18
                    font.bold: true
                }
                Text {
                    Layout.fillWidth: true
                    text: "内容将调起邮件应用发送到 justrock@outlook.com；设备信息会自动附在正文里。"
                    color: cSub
                    font.pixelSize: theme.fontSm
                    wrapMode: Text.Wrap
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(180, feedbackOverlay.height * 0.32)
                    radius: 8
                    color: cBg
                    border.width: 1
                    border.color: cLine

                    TextArea {
                        id: fbBody
                        anchors.fill: parent
                        anchors.margins: 8
                        placeholderText: "说说遇到的问题（怎么操作、什么表现），或想要的功能…"
                        color: cText
                        placeholderTextColor: cSub
                        font.pixelSize: theme.fontSm
                        wrapMode: TextArea.Wrap
                        background: null
                        selectionColor: cPrimary
                    }
                }

                // 截图区：已选文件 chip + 添加按钮，超出 4 张给出提示
                Flow {
                    Layout.fillWidth: true
                    spacing: 8

                    Repeater {
                        model: feedbackOverlay.photos

                        Rectangle {
                            width: fbChipName.width + 30
                            height: 28
                            radius: 14
                            color: cPrimarySoft
                            Row {
                                anchors.verticalCenter: parent.verticalCenter
                                x: 10
                                spacing: 6
                                Text {
                                    id: fbChipName
                                    text: String(modelData).split("/").pop()
                                    color: cPrimary
                                    font.pixelSize: theme.fontXs
                                    horizontalAlignment: Text.AlignHCenter
                                }
                                Text {
                                    text: "×"
                                    color: cPrimary
                                    font.pixelSize: theme.fontSm
                                    MouseArea {
                                        anchors.fill: parent
                                        anchors.margins: -6
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            const rest = feedbackOverlay.photos.filter(
                                                function (p) { return p !== modelData })
                                            feedbackOverlay.photos = rest
                                        }
                                    }
                                }
                            }
                        }
                    }

                    Rectangle {
                        width: fbAddLabel.width + 24
                        height: 28
                        radius: 14
                        color: cLine
                        Text {
                            id: fbAddLabel
                            anchors.centerIn: parent
                            text: "+ 添加截图"
                            color: cText
                            font.pixelSize: theme.fontXs
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: photoDialog.open()
                        }
                    }
                }

                CheckBox {
                    id: fbLogCheck
                    // 日志是定位问题最直接的线索，默认勾上，用户不想带可以手动去掉
                    checked: true
                    text: "附带最近日志（用于定位问题）"
                    font.pixelSize: theme.fontSm
                    contentItem: Text {
                        text: fbLogCheck.text
                        color: cText
                        font.pixelSize: theme.fontSm
                        verticalAlignment: Text.AlignVCenter
                        leftPadding: fbLogCheck.indicator ? fbLogCheck.indicator.width + fbLogCheck.spacing : 0
                    }
                }

                Item { Layout.fillHeight: true }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Button {
                        id: fbCancel
                        text: "取消"
                        Layout.fillWidth: true
                        Layout.preferredHeight: theme.touchMin
                        background: Rectangle { radius: 6; color: cLine }
                        contentItem: Text { text: fbCancel.text; color: cText; font.pixelSize: theme.fontSm; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                        onClicked: feedbackOverlay.show = false
                    }
                    Button {
                        id: fbSend
                        text: "发送"
                        Layout.fillWidth: true
                        Layout.preferredHeight: theme.touchMin
                        background: Rectangle { radius: 6; color: cPrimary }
                        contentItem: Text { text: fbSend.text; color: "#FFFFFF"; font.pixelSize: theme.fontSm; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                        onClicked: {
                            const res = feedback.send(fbBody.text,
                                                      feedbackOverlay.photos,
                                                      fbLogCheck.checked)
                            app.notify(res, "success")
                            feedbackOverlay.show = false
                        }
                    }
                }
            }
        }
    }

    // 截图选择器：Qt6（Android/桌面）走 selectedFiles，Qt5 兼容层走 fileUrls/fileUrl
    FileDialog {
        id: photoDialog
        title: "选择截图"
        nameFilters: ["图片 (*.jpg *.jpeg *.png *.webp *.gif *.bmp)"]
        onAccepted: {
            let picked = []
            if (typeof selectedFiles !== "undefined" && selectedFiles && selectedFiles.length > 0)
                picked = selectedFiles
            else if (typeof fileUrls !== "undefined" && fileUrls && fileUrls.length > 0)
                picked = fileUrls
            else if (typeof fileUrl !== "undefined" && fileUrl && String(fileUrl).length > 0)
                picked = [fileUrl]
            let rest = feedbackOverlay.photos.slice()
            for (let i = 0; i < picked.length && rest.length < 4; i++) {
                const u = picked[i].toString()
                if (rest.indexOf(u) < 0)
                    rest.push(u)
            }
            feedbackOverlay.photos = rest
        }
    }

    // 支持开发者弹层：微信 / 支付宝收款码并排展示。
    // 只允许点「下次再说」关闭：收款码在车机/平板上很容易被误触，
    // 以前点空白处就消失，用户还没来得及扫码页面就没了。
    // 点收款码本身可全屏放大（参照福瑞阅读 SupportMePage 的 zoom 层）。
    Rectangle {
        id: supportOverlay
        objectName: "supportOverlay"
        anchors.fill: parent
        z: 20
        color: "#88000000"
        visible: opacity > 0
        opacity: show ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 150 } }
        property bool show: false

        function openZoom(src, barColor, barLabel) {
            // 全屏层在窗口根（Main.qml 的 qrZoom），不在本页内——
            // 本页只占内容区，在这里铺遮罩会把左侧导航栏与底栏亮在一边。
            const w = root.Window.window
            if (w && w.qrZoom) {
                w.qrZoom.open(src, barColor, barLabel)
                return
            }
            console.warn("[UI] 收款码全屏层不可用：窗口未就绪")
        }
        onShowChanged: if (!show && root.Window.window && root.Window.window.qrZoom)
                            root.Window.window.qrZoom.close()

        // 只吃掉空白处的点击、拦穿透，不再关闭弹层
        MouseArea { anchors.fill: parent }

        Rectangle {
            anchors.centerIn: parent
            width: Math.min(parent.width - 32, 580)
            // 高度跟着内容走：卡片尺寸由列宽决定，不会被拉出一大片留白
            height: Math.min(parent.height - 40, supportCol.implicitHeight + 40)
            radius: theme.radiusLg
            color: cCard

            ColumnLayout {
                id: supportCol
                anchors.fill: parent
                anchors.margins: 20
                spacing: 12

                Text {
                    Layout.fillWidth: true
                    // 不带 ☕：Qt 在 Windows/车机上没装 emoji 字体，会渲染成方块
                    text: "请作者喝杯咖啡"
                    color: cText
                    font.pixelSize: 18
                    font.bold: true
                    horizontalAlignment: Text.AlignHCenter
                }
                Text {
                    Layout.fillWidth: true
                    text: "本软件完全免费、无广告。如果它帮到了你，\n欢迎请作者喝杯咖啡——点击收款码可全屏放大。"
                    color: cSub
                    font.pixelSize: theme.fontSm
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 16

                    // 收款码卡片：方形二维码 + 底部品牌条（品牌色 + 文案）。
                    // 两张卡片用同一套锚点和高度规则，宽高必然一致——
                    // 原来直接用原图，原图版式不同（微信码只占图宽 43%、支付宝 56%，
                    // 且一个底部是白底黑字、一个蓝底白字），同尺寸显示时必然一大一小。
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        implicitHeight: wechatQrImg.height + 62   // 上 10 + 间距 8 + 条 34 + 下 10
                        radius: 10
                        color: "#ffffff"
                        border.width: 1
                        border.color: cLine

                        Image {
                            id: wechatQrImg
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            height: width
                            source: "qrc:/support/wechatpay_qr.jpg"
                            fillMode: Image.PreserveAspectFit
                            // 收款码本身带彩色 logo，插值过高会把码糊掉
                            mipmap: false
                            smooth: true
                            asynchronous: true
                        }
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: wechatQrImg.bottom
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            anchors.topMargin: 8
                            height: 34
                            radius: 6
                            color: "#07C160"
                            Text {
                                anchors.centerIn: parent
                                text: "微信支付"
                                color: "#ffffff"
                                font.pixelSize: theme.fontSm
                                font.bold: true
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: supportOverlay.openZoom(
                                           "qrc:/support/wechatpay_qr.jpg",
                                           "#07C160", "微信支付")
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        implicitHeight: alipayQrImg.height + 62
                        radius: 10
                        color: "#ffffff"
                        border.width: 1
                        border.color: cLine

                        Image {
                            id: alipayQrImg
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            height: width
                            source: "qrc:/support/aipay_qr.jpg"
                            fillMode: Image.PreserveAspectFit
                            mipmap: false
                            smooth: true
                            asynchronous: true
                        }
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: alipayQrImg.bottom
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            anchors.topMargin: 8
                            height: 34
                            radius: 6
                            color: "#1677FF"
                            Text {
                                anchors.centerIn: parent
                                text: "打开支付宝 · 扫一扫"
                                color: "#ffffff"
                                font.pixelSize: theme.fontSm
                                font.bold: true
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: supportOverlay.openZoom(
                                           "qrc:/support/aipay_qr.jpg",
                                           "#1677FF", "打开支付宝 · 扫一扫")
                        }
                    }
                }

                Button {
                    id: supportLaterBtn
                    Layout.alignment: Qt.AlignHCenter
                    text: "下次再说"
                    Layout.preferredHeight: theme.touchMin
                    Layout.preferredWidth: Math.min(parent.width * 0.5, 220)
                    background: Rectangle { radius: 6; color: cLine }
                    contentItem: Text { text: supportLaterBtn.text; color: cText; font.pixelSize: theme.fontSm; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    onClicked: supportOverlay.show = false
                }
            }
        }
    }

    // 更新弹层：设置页内聚展示，有新版本时由 checkFinished 打开
    Rectangle {
        id: updateOverlay
        anchors.fill: parent
        z: 20
        color: "#88000000"
        visible: opacity > 0
        opacity: show ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 150 } }
        property bool show: false
        property string errorText: ""
        // 阻断穿透点击：空白处点击不关闭，避免误触丢掉更新提示
        MouseArea { anchors.fill: parent }

        Rectangle {
            anchors.centerIn: parent
            width: Math.min(parent.width - 32, 520)
            height: Math.min(parent.height - 40, 620)
            radius: theme.radiusLg
            color: cCard

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 20
                spacing: 10

                Text {
                    Layout.fillWidth: true
                    text: "发现新版本 v" + updater.remoteVersion
                    color: cText
                    font.pixelSize: 18
                    font.bold: true
                }
                Text {
                    Layout.fillWidth: true
                    text: "当前版本 v" + app.version
                    color: cSub
                    font.pixelSize: theme.fontSm
                }
                Text {
                    Layout.fillWidth: true
                    text: "更新内容"
                    color: cSub
                    font.pixelSize: theme.fontSm
                }
                Flickable {
                    id: logFlick
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    contentWidth: width
                    contentHeight: logText.implicitHeight
                    boundsBehavior: Flickable.StopAtBounds
                    Text {
                        id: logText
                        width: logFlick.width
                        text: updater.changelog
                        color: cText
                        font.pixelSize: theme.fontSm
                        wrapMode: Text.Wrap
                    }
                    ScrollBar.vertical: ScrollBar { }
                }

                Text {
                    Layout.fillWidth: true
                    visible: updateOverlay.errorText.length > 0
                    text: updateOverlay.errorText
                    color: theme.danger
                    font.pixelSize: theme.fontSm
                    wrapMode: Text.Wrap
                }
                ProgressBar {
                    Layout.fillWidth: true
                    visible: updater.downloading || updater.verifying || updater.downloadedPath.length > 0
                    from: 0
                    to: 100
                    value: updater.progress >= 0 ? updater.progress : 0
                    indeterminate: updater.downloading && updater.progress < 0
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Button {
                        id: updateBtn
                        Layout.fillWidth: true
                        Layout.preferredHeight: theme.touchMin
                        // 下载中不再是禁用的「下载中…」：卡死/断网时用户必须能自救，
                        // 按钮改为可点的「重新下载」——C++ downloadUpdate() 在下载中
                        // 再调用会取消旧请求、重新探测镜像并从头下载。
                        text: updater.verifying ? "校验中…"
                              : updater.downloadedPath.length > 0 ? "安装更新"
                              : updater.downloading ? "重新下载"
                              : "下载更新"
                        enabled: !updater.verifying && (updater.hasUpdate || updater.downloadedPath.length > 0)
                        background: Rectangle { radius: 6; color: updateBtn.down ? cPrimaryPress : cPrimary }
                        contentItem: Text { text: updateBtn.text; color: "#FFFFFF"; font.pixelSize: theme.fontSm; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                        onClicked: {
                            updateOverlay.errorText = ""
                            if (updater.downloadedPath.length > 0)
                                updater.installUpdate()
                            else
                                updater.downloadUpdate()
                        }
                    }
                    // 下载转入后台：关掉弹层继续下，进度在设置页更新入口那行实时显示，
                    // 完成/失败分别走自动拉起安装器与全局 Toast，不需要守着这个弹层。
                    Button {
                        id: laterBtn
                        Layout.preferredWidth: Math.max(72, theme.touchMin)
                        Layout.preferredHeight: theme.touchMin
                        text: "稍后"
                        enabled: true
                        background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                        contentItem: Text { text: laterBtn.text; color: cPrimary; font.pixelSize: theme.fontSm; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                        onClicked: updateOverlay.show = false
                    }
                    Button {
                        id: browseBtn
                        Layout.preferredWidth: Math.max(96, theme.touchMin)
                        Layout.preferredHeight: theme.touchMin
                        text: "浏览下载结果"
                        // 移动端车机文件管理器进不去应用私有目录，浏览按钮无用；
                        // 且与「复制到下载目录」并存会挤爆窄屏按钮行（主按钮被裁切）。
                        visible: !platform.isMobile && updater.downloadedPath.length > 0
                        enabled: !updater.downloading && !updater.verifying
                        background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                        contentItem: Text { text: browseBtn.text; color: cPrimary; font.pixelSize: theme.fontXs; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                        onClicked: updater.openDownloadFolder()
                    }
                    Button {
                        id: copyDownloadBtn
                        Layout.preferredWidth: Math.max(96, theme.touchMin)
                        Layout.preferredHeight: theme.touchMin
                        text: "复制到下载目录"
                        // copyToDownloads() 的 JNI 实现只在 Qt6 Android 有效；
                        // Qt5 Android 上该按钮点了只会走桌面 openUrl 分支，故隐藏。
                        visible: platform.isMobile && platform.qtMajor >= 6 && updater.downloadedPath.length > 0
                        enabled: !updater.downloading && !updater.verifying
                        background: Rectangle { radius: 6; color: cPrimarySoft; border.color: cLine }
                        contentItem: Text { text: copyDownloadBtn.text; color: cPrimary; font.pixelSize: theme.fontXs; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                        // 车机禁止应用内安装：把 APK 复制到公共 Download，供系统文件管理器手动安装
                        onClicked: updater.copyToDownloads()
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: "更新包将直接在应用内下载，并以 GitHub 官方 SHA-256 校验后自动拉起安装（桌面端打开所在文件夹）。"
                          + (platform.isMobile && platform.qtMajor >= 6
                             ? "若车机限制了自动安装，点「复制到下载目录」在系统文件管理器中找到更新包手动安装。"
                             : "若车机限制了自动安装，请用系统文件管理器到应用下载目录手动安装。")
                    color: cSub
                    font.pixelSize: theme.fontXs
                    wrapMode: Text.Wrap
                }
            }
        }
    }

    Connections {
        target: updater
        function onCheckFinished(hasUpdate, message) {
            // 只有本页手动点「检查更新」才展开弹层；启动/后台自动检查保持安静，
            // 提示由 Main.qml 的全局 Toast 负责（用户原话：检测到升级别跳页面，提示一下即可）
            const manual = root.manualCheck
            root.manualCheck = false
            if (hasUpdate && manual) {
                updateOverlay.errorText = ""
                updateOverlay.show = true
            }
        }
        function onDownloadFinished(path) {
            // 下载完成即自动拉起安装器（Android）或打开所在文件夹（桌面）；
            // 弹层可能早已被「稍后」关掉（后台下载），自动拉起就是完成信号
            updater.installUpdate()
        }
        function onDownloadFailed(error) {
            updateOverlay.errorText = error
            // 弹层关着（后台下载）时错误只写在这里没人看得见，补一条全局 Toast
            if (!updateOverlay.show)
                app.notify("更新包下载失败：" + error + "（可回设置页重新下载）", "error")
        }
    }
}
