import QtQuick 2.15

// 全屏收款码查看层（设置 → 支持开发者 → 点收款码）。
//
// 为什么挂在窗口根、而不是留在设置页里：设置页只占内容区，页面内的遮罩会把左侧
// 导航栏和底部播放栏亮在一边，一半深一半亮非常割裂。挂窗口根后整窗铺满，
// 四周才是同一片暗场。
//
// 四周不用死黑（原来是 #E6000000，90% 纯黑，还叠在弹层遮罩之上，等于整屏糊成
// 一个黑洞）：改成偏冷的半透明暗场，下层界面轮廓能透出来一点，画面有层次；
// 卡片再垫一圈极淡的白柔光，白卡边缘不再是硬切线。
// 不依赖 GraphicalEffects（Qt6 已移除该模块，Qt5Compat 还要额外部署）。
Rectangle {
    id: root

    // 调用方 open() 时填入
    property string source: ""
    property color barColor: "#07C160"
    property string barLabel: ""

    // 淡入淡出由 opacity 驱动：visible 跟着 opacity>0，动画过程中不会先消失
    visible: opacity > 0
    opacity: 0
    focus: visible
    color: Qt.rgba(0.10, 0.11, 0.14, 0.80)
    Behavior on opacity { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }

    function open(src, color, label) {
        root.source = src
        root.barColor = color
        root.barLabel = label
        root.opacity = 1
        root.forceActiveFocus()
    }
    function close() { root.opacity = 0 }

    // 返回键与 Esc 都在这一层吃掉：否则事件沿父链冒到外壳的 handleBack，
    // 会一边把页面切走、一边把全屏码留在屏幕上。
    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Back || event.key === Qt.Key_Escape) {
            root.close()
            event.accepted = true
        }
    }

    MouseArea {
        anchors.fill: parent
        onClicked: root.close()
    }

    Rectangle {
        id: card
        anchors.centerIn: parent
        // 略微上移：给下方提示条腾出位置
        anchors.verticalCenterOffset: -14
        // 竖图优先：宽受屏宽限制；高度再多扣 82（上下留白 + 提示条），
        // 否则在矮窗口（车机分屏 660 高）里卡片会顶到播放条，提示条直接压上去。
        width: Math.min(parent.width - 48, parent.height - 250)
        height: width + 50
        radius: 14
        color: "#ffffff"
        // 跟着淡入一起轻微放大，比硬切换自然（不另开动画，省一层）
        scale: 0.96 + 0.04 * root.opacity

        Image {
            id: qr
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 12
            height: width
            source: root.source
            fillMode: Image.PreserveAspectFit
            smooth: true
            asynchronous: false
        }

        // 品牌条：放大后依然能一眼认出是微信还是支付宝
        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: qr.bottom
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            anchors.topMargin: 10
            height: 40
            radius: 8
            color: root.barColor

            Text {
                anchors.centerIn: parent
                text: root.barLabel
                color: "#ffffff"
                font.pixelSize: 16
                font.bold: true
            }
        }
    }

    // 卡片外圈柔光：多层极淡白、逐层外扩，压在卡片背面（z 为负）。
    // 层间只错开 10px 且层数给到 4，叠出来才是连续光晕，不是同心方框。
    // 放在 card 之后声明，anchors 才能立刻解析到它。
    Repeater {
        model: 4

        delegate: Rectangle {
            required property int index

            readonly property int m: index + 1

            anchors.centerIn: card
            width: card.width + m * 10
            height: card.height + m * 10
            radius: card.radius + m * 5
            color: Qt.rgba(1, 1, 1, 0.07 / m)
            scale: card.scale
            z: -1 - index
        }
    }

    // 提示做成半透明胶囊，紧贴卡片下沿：固定在窗口底边会压到播放条上，
    // 窗口越矮越明显；跟着卡片走则任何尺寸下都成组、不会和其它界面元素打架。
    Rectangle {
        anchors.horizontalCenter: card.horizontalCenter
        anchors.top: card.bottom
        anchors.topMargin: 12
        width: hint.implicitWidth + 26
        height: hint.implicitHeight + 12
        radius: height / 2
        color: Qt.rgba(0, 0, 0, 0.26)

        Text {
            id: hint
            anchors.centerIn: parent
            text: "点击任意处返回"
            color: "#D9FFFFFF"
            font.pixelSize: theme.fontSm
        }
    }
}
