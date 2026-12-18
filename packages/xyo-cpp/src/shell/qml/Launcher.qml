import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

Item {
    id: root
    width: 1120
    height: 760

    // 落ち着いたデスクトップ・ツール調のカラーパレット（xyo / Scratch 系の紫をアクセントに）
    // launcher.darkMode に連動してライト/ダークを切り替える。
    QtObject {
        id: pal
        readonly property bool dark: launcher.darkMode
        readonly property color windowBg:     dark ? "#17181D" : "#F3F4F6"
        readonly property color surface:      dark ? "#1F2129" : "#FFFFFF"
        readonly property color surfaceAlt:   dark ? "#272932" : "#F8F9FB"
        readonly property color sidebarBg:    dark ? "#1A1C22" : "#ECEEF2"
        readonly property color sidebarHover: dark ? "#262932" : "#E1E4EB"
        readonly property color sidebarSel:   dark ? "#332C52" : "#E3DCF8"
        readonly property color border:       dark ? "#34373F" : "#D5D9E2"
        readonly property color borderLight:  dark ? "#2E3139" : "#E6E9EF"
        readonly property color textPrimary:  dark ? "#E9EAF0" : "#1C2029"
        readonly property color textSecond:   dark ? "#A9AEBD" : "#5B6374"
        readonly property color textMuted:    dark ? "#6E7482" : "#8B93A4"
        readonly property color accent:       dark ? "#9A7BFF" : "#7C4DFF"
        readonly property color accentHover:  dark ? "#B39CFF" : "#6B3EE8"
        readonly property color accentSoft:   dark ? "#2E2750" : "#EFEAFF"
        readonly property color accentBorder: dark ? "#5B4B9E" : "#C5B3F9"
        readonly property color rowSelBg:     dark ? "#322B4E" : "#E9E3FC"
        readonly property color rowHoverBg:   dark ? "#262932" : "#F2F4F8"
        readonly property color toolHover:    dark ? "#2B2E37" : "#E5E8EE"
        readonly property color btnDisabled:  dark ? "#2A2D34" : "#ECEEF2"
        readonly property color btnHover:     dark ? "#2C2F38" : "#F3F4F8"
        readonly property color btnHoverLine: dark ? "#4A4E5B" : "#BFC5D2"
        readonly property color rowZebra:     dark ? "#23252C" : "#FAFBFD"
        readonly property color thumbBg:      dark ? "#262932" : "#EDEEF3"
        readonly property color thumbBgAlt:   dark ? "#2A2D35" : "#EEF0F5"
        readonly property color folderMain:   "#E8B857"
        readonly property color folderTab:    "#D19E3B"
        readonly property color folderShine:  "#F4CE7C"
        readonly property color ok:           dark ? "#41B36C" : "#2E9E5B"
        readonly property color danger:       dark ? "#E06969" : "#D64545"
        readonly property color warn:         dark ? "#E8B857" : "#C98A1B"
    }

    readonly property bool listMode: launcher.listView
    readonly property int gridCols: Math.max(1, Math.floor((contentPane.width - 28 + 12) / (176 + 12)))

    // 軽量ベクターアイコン（Canvas で 1.5px ストロークの線画アイコンを描画）
    component LineIcon: Canvas {
        property string kind: ""
        property color strokeColor: pal.textSecond
        property real strokeWidth: 1.5
        width: 16; height: 16
        onKindChanged: requestPaint()
        onStrokeColorChanged: requestPaint()
        onPaint: {
            var ctx = getContext("2d")
            ctx.reset()
            ctx.strokeStyle = strokeColor
            ctx.fillStyle = strokeColor
            ctx.lineWidth = strokeWidth
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            var w = width, h = height
            ctx.beginPath()
            if (kind === "back") {
                ctx.moveTo(w * 0.62, h * 0.22); ctx.lineTo(w * 0.32, h * 0.50); ctx.lineTo(w * 0.62, h * 0.78)
            } else if (kind === "forward") {
                ctx.moveTo(w * 0.38, h * 0.22); ctx.lineTo(w * 0.68, h * 0.50); ctx.lineTo(w * 0.38, h * 0.78)
            } else if (kind === "up") {
                ctx.moveTo(w * 0.50, h * 0.78); ctx.lineTo(w * 0.50, h * 0.24)
                ctx.moveTo(w * 0.24, h * 0.46); ctx.lineTo(w * 0.50, h * 0.22); ctx.lineTo(w * 0.76, h * 0.46)
            } else if (kind === "reload") {
                ctx.arc(w * 0.5, h * 0.5, w * 0.31, -0.4, Math.PI * 1.45)
                ctx.moveTo(w * 0.74, h * 0.22); ctx.lineTo(w * 0.80, h * 0.40); ctx.lineTo(w * 0.62, h * 0.40)
            } else if (kind === "search") {
                ctx.arc(w * 0.44, h * 0.44, w * 0.26, 0, Math.PI * 2)
                ctx.moveTo(w * 0.64, h * 0.64); ctx.lineTo(w * 0.84, h * 0.84)
            } else if (kind === "list") {
                ctx.moveTo(w * 0.20, h * 0.30); ctx.lineTo(w * 0.82, h * 0.30)
                ctx.moveTo(w * 0.20, h * 0.50); ctx.lineTo(w * 0.82, h * 0.50)
                ctx.moveTo(w * 0.20, h * 0.70); ctx.lineTo(w * 0.82, h * 0.70)
            } else if (kind === "grid") {
                ctx.rect(w * 0.18, h * 0.18, w * 0.25, h * 0.25)
                ctx.rect(w * 0.57, h * 0.18, w * 0.25, h * 0.25)
                ctx.rect(w * 0.18, h * 0.57, w * 0.25, h * 0.25)
                ctx.rect(w * 0.57, h * 0.57, w * 0.25, h * 0.25)
            } else if (kind === "settings") {
                ctx.arc(w * 0.5, h * 0.5, w * 0.17, 0, Math.PI * 2)
                for (var i = 0; i < 6; ++i) {
                    var a = i * Math.PI / 3
                    ctx.moveTo(w * 0.5 + Math.cos(a) * w * 0.25, h * 0.5 + Math.sin(a) * h * 0.25)
                    ctx.lineTo(w * 0.5 + Math.cos(a) * w * 0.38, h * 0.5 + Math.sin(a) * h * 0.38)
                }
            } else if (kind === "home") {
                ctx.moveTo(w * 0.18, h * 0.48); ctx.lineTo(w * 0.50, h * 0.20); ctx.lineTo(w * 0.82, h * 0.48)
                ctx.moveTo(w * 0.28, h * 0.42); ctx.lineTo(w * 0.28, h * 0.80); ctx.lineTo(w * 0.72, h * 0.80); ctx.lineTo(w * 0.72, h * 0.42)
            } else if (kind === "folder") {
                ctx.moveTo(w * 0.16, h * 0.26); ctx.lineTo(w * 0.42, h * 0.26); ctx.lineTo(w * 0.50, h * 0.34)
                ctx.lineTo(w * 0.84, h * 0.34); ctx.lineTo(w * 0.84, h * 0.76); ctx.lineTo(w * 0.16, h * 0.76); ctx.closePath()
            } else if (kind === "download") {
                ctx.moveTo(w * 0.50, h * 0.20); ctx.lineTo(w * 0.50, h * 0.64)
                ctx.moveTo(w * 0.30, h * 0.46); ctx.lineTo(w * 0.50, h * 0.66); ctx.lineTo(w * 0.70, h * 0.46)
                ctx.moveTo(w * 0.22, h * 0.80); ctx.lineTo(w * 0.78, h * 0.80)
            } else if (kind === "star") {
                ctx.moveTo(w * 0.50, h * 0.16); ctx.lineTo(w * 0.60, h * 0.38); ctx.lineTo(w * 0.84, h * 0.41)
                ctx.lineTo(w * 0.66, h * 0.58); ctx.lineTo(w * 0.71, h * 0.82); ctx.lineTo(w * 0.50, h * 0.70)
                ctx.lineTo(w * 0.29, h * 0.82); ctx.lineTo(w * 0.34, h * 0.58); ctx.lineTo(w * 0.16, h * 0.41)
                ctx.lineTo(w * 0.40, h * 0.38); ctx.closePath()
            } else if (kind === "play") {
                ctx.moveTo(w * 0.30, h * 0.22); ctx.lineTo(w * 0.78, h * 0.50); ctx.lineTo(w * 0.30, h * 0.78); ctx.closePath()
                ctx.stroke(); ctx.fill(); return
            } else if (kind === "bolt") {
                ctx.moveTo(w * 0.56, h * 0.16); ctx.lineTo(w * 0.26, h * 0.54); ctx.lineTo(w * 0.50, h * 0.54)
                ctx.lineTo(w * 0.44, h * 0.84); ctx.lineTo(w * 0.74, h * 0.46); ctx.lineTo(w * 0.50, h * 0.46); ctx.closePath()
            } else if (kind === "export") {
                ctx.moveTo(w * 0.22, h * 0.62); ctx.lineTo(w * 0.22, h * 0.80); ctx.lineTo(w * 0.78, h * 0.80); ctx.lineTo(w * 0.78, h * 0.62)
                ctx.moveTo(w * 0.50, h * 0.62); ctx.lineTo(w * 0.50, h * 0.18)
                ctx.moveTo(w * 0.32, h * 0.36); ctx.lineTo(w * 0.50, h * 0.18); ctx.lineTo(w * 0.68, h * 0.36)
            } else if (kind === "close") {
                ctx.moveTo(w * 0.26, h * 0.26); ctx.lineTo(w * 0.74, h * 0.74)
                ctx.moveTo(w * 0.74, h * 0.26); ctx.lineTo(w * 0.26, h * 0.74)
            } else if (kind === "moon") {
                // 三日月（2 円弧で構成）
                ctx.arc(w * 0.54, h * 0.5, w * 0.30, Math.PI * 0.62, Math.PI * 1.44)
                ctx.arc(w * 0.40, h * 0.5, w * 0.26, Math.PI * 1.52, Math.PI * 0.54)
                ctx.closePath()
            } else if (kind === "sun") {
                ctx.arc(w * 0.5, h * 0.5, w * 0.17, 0, Math.PI * 2)
                for (var j = 0; j < 8; ++j) {
                    var aj = j * Math.PI / 4
                    ctx.moveTo(w * 0.5 + Math.cos(aj) * w * 0.28, h * 0.5 + Math.sin(aj) * w * 0.28)
                    ctx.lineTo(w * 0.5 + Math.cos(aj) * w * 0.40, h * 0.5 + Math.sin(aj) * w * 0.40)
                }
            }
            ctx.stroke()
        }
    }

    // フォルダアイコン（シンプルで視認性の高い2トーン）
    component FolderIcon: Item {
        width: 24; height: 20
        Rectangle {
            x: 1; y: 1; width: parent.width * 0.44; height: parent.height * 0.35
            radius: 2; color: pal.folderTab
        }
        Rectangle {
            x: 1; y: parent.height * 0.22; width: parent.width - 2; height: parent.height * 0.72
            radius: 3; color: pal.folderMain
            Rectangle {
                anchors.top: parent.top; anchors.left: parent.left; anchors.right: parent.right
                height: 2; color: pal.folderShine
            }
        }
    }

    // ツールボタン（フラットで押しやすいデスクトップ風）
    component ToolBtn: Rectangle {
        property string iconKind: ""
        property string textLabel: ""
        property bool active: false
        property bool enabled: true
        property color fgColor: active ? pal.accent : (enabled ? pal.textPrimary : pal.textMuted)
        implicitWidth: textLabel !== "" ? Math.max(30, lbl.implicitWidth + (iconKind !== "" ? 32 : 18)) : 30
        implicitHeight: 28
        radius: 5
        color: !enabled ? "transparent"
             : active ? pal.accentSoft : "transparent"
        border.width: active ? 1 : 0
        border.color: pal.accentBorder
        scale: tma.pressed && enabled ? 0.96 : 1.0

        Rectangle {
            anchors.fill: parent
            radius: parent.radius
            color: pal.toolHover
            opacity: (parent.enabled && !parent.active && tma.containsMouse) ? 1.0 : 0.0
            Behavior on opacity { NumberAnimation { duration: 110; easing.type: Easing.OutCubic } }
        }
        Behavior on scale { NumberAnimation { duration: 90; easing.type: Easing.OutCubic } }

        Row {
            anchors.centerIn: parent
            spacing: 5
            LineIcon {
                visible: iconKind !== ""
                kind: parent.parent.iconKind
                strokeColor: parent.parent.fgColor
                anchors.verticalCenter: parent.verticalCenter
            }
            Text {
                id: lbl
                visible: textLabel !== ""
                text: textLabel
                color: parent.parent.fgColor
                font.pixelSize: 12
                font.weight: active ? Font.DemiBold : Font.Normal
                anchors.verticalCenter: parent.verticalCenter
            }
        }
        MouseArea {
            id: tma; anchors.fill: parent; hoverEnabled: true; enabled: parent.enabled
            onClicked: parent.clicked()
        }
        signal clicked()
    }

    // アクションボタン（右インスペクタの実行/編集/AOT等）
    component ActionBtn: Rectangle {
        property string iconKind: ""
        property string label: ""
        property bool primary: false
        property bool enabled: true
        implicitHeight: primary ? 38 : 32
        radius: 6
        color: !enabled ? pal.btnDisabled
             : primary ? (ama.containsMouse ? pal.accentHover : pal.accent)
             : (ama.containsMouse ? pal.btnHover : pal.surface)
        border.width: primary && enabled ? 0 : 1
        border.color: !enabled ? pal.borderLight : (ama.containsMouse ? pal.btnHoverLine : pal.border)
        scale: ama.pressed && enabled ? 0.985 : 1.0

        Behavior on color { ColorAnimation { duration: 120 } }
        Behavior on border.color { ColorAnimation { duration: 120 } }
        Behavior on scale { NumberAnimation { duration: 90; easing.type: Easing.OutCubic } }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 12; anchors.rightMargin: 12
            spacing: 8
            LineIcon {
                visible: iconKind !== ""
                kind: parent.parent.iconKind
                strokeColor: !parent.parent.enabled ? pal.textMuted
                           : (parent.parent.primary ? "#FFFFFF" : pal.textSecond)
            }
            Text {
                Layout.fillWidth: true
                text: parent.parent.label
                color: !parent.parent.enabled ? pal.textMuted
                     : (parent.parent.primary ? "#FFFFFF" : pal.textPrimary)
                font.pixelSize: parent.parent.primary ? 13 : 12
                font.weight: parent.parent.primary ? Font.DemiBold : Font.Medium
                elide: Text.ElideRight
            }
        }
        MouseArea {
            id: ama; anchors.fill: parent; hoverEnabled: true; enabled: parent.enabled
            onClicked: parent.clicked()
        }
        signal clicked()
    }

    Rectangle {
        anchors.fill: parent
        color: pal.windowBg
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // =====================================================
        // トップツールバー（ナビゲーション + パス + 検索 + 表示切替）
        // =====================================================
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 48
            color: pal.surface

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 8

                // アプリ識別（控えめで機能的なブランド表記）
                RowLayout {
                    spacing: 7
                    Rectangle {
                        width: 24; height: 24; radius: 6; color: pal.accent
                        Text {
                            anchors.centerIn: parent
                            text: "x"; color: "#FFFFFF"
                            font.pixelSize: 15; font.bold: true
                        }
                    }
                    Text {
                        text: "xyo"
                        color: pal.textPrimary
                        font.pixelSize: 15; font.bold: true
                    }
                }

                Rectangle { width: 1; height: 20; color: pal.borderLight }

                // 履歴・親フォルダ・再読込
                RowLayout {
                    spacing: 2
                    ToolBtn { iconKind: "back"; enabled: launcher.canGoBack; onClicked: launcher.goBack() }
                    ToolBtn { iconKind: "forward"; enabled: launcher.canGoForward; onClicked: launcher.goForward() }
                    ToolBtn { iconKind: "up"; enabled: launcher.canGoUp; onClicked: launcher.goUp() }
                    ToolBtn { iconKind: "reload"; onClicked: launcher.reload() }
                }

                // パスバー（通常はクリックできるパンくず、クリックまたは Ctrl+L で直接入力）
                Rectangle {
                    id: addressBar
                    Layout.fillWidth: true
                    Layout.preferredHeight: 30
                    radius: 5
                    color: pathEdit.visible ? pal.surface : pal.surfaceAlt
                    border.width: 1
                    border.color: pathEdit.visible ? pal.accent
                                : (addrMa.containsMouse ? pal.btnHoverLine : pal.border)
                    Behavior on border.color { ColorAnimation { duration: 120 } }

                    Row {
                        visible: !pathEdit.visible
                        anchors.left: parent.left; anchors.leftMargin: 8
                        anchors.right: parent.right; anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        clip: true
                        spacing: 2
                        Repeater {
                            model: launcher.crumbs
                            delegate: Row {
                                spacing: 2
                                height: 24
                                Text {
                                    visible: index > 0
                                    text: "/"
                                    color: pal.textMuted
                                    font.pixelSize: 12
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                                Rectangle {
                                    height: 22
                                    width: crumbTxt.implicitWidth + 10
                                    radius: 4
                                    anchors.verticalCenter: parent.verticalCenter
                                    color: cma.containsMouse ? pal.toolHover : "transparent"
                                    Text {
                                        id: crumbTxt
                                        anchors.centerIn: parent
                                        text: modelData.label
                                        color: index === launcher.crumbs.length - 1 ? pal.textPrimary : pal.textSecond
                                        font.pixelSize: 12
                                        font.weight: index === launcher.crumbs.length - 1 ? Font.DemiBold : Font.Normal
                                    }
                                    MouseArea {
                                        id: cma; anchors.fill: parent; hoverEnabled: true
                                        onClicked: launcher.openDir(modelData.path)
                                    }
                                }
                            }
                        }
                    }

                    TextInput {
                        id: pathEdit
                        visible: false
                        anchors.fill: parent
                        anchors.leftMargin: 10; anchors.rightMargin: 10
                        verticalAlignment: TextInput.AlignVCenter
                        font.pixelSize: 12
                        color: pal.textPrimary
                        selectByMouse: true
                        clip: true
                        function open() {
                            text = launcher.dirPath
                            visible = true
                            forceActiveFocus()
                            selectAll()
                        }
                        function close() { visible = false; focus = false }
                        Keys.onReturnPressed: { launcher.openDir(text); close() }
                        Keys.onEnterPressed: { launcher.openDir(text); close() }
                        Keys.onEscapePressed: close()
                        onActiveFocusChanged: if (!activeFocus && visible) close()
                    }

                    MouseArea {
                        id: addrMa
                        anchors.fill: parent
                        hoverEnabled: true
                        propagateComposedEvents: true
                        z: -1
                        onClicked: pathEdit.open()
                    }
                }

                // 検索フィールド
                Rectangle {
                    Layout.preferredWidth: Math.min(220, Math.max(140, root.width * 0.2))
                    Layout.preferredHeight: 30
                    radius: 5
                    color: searchInput.activeFocus ? pal.surface : pal.surfaceAlt
                    border.width: 1
                    border.color: searchInput.activeFocus ? pal.accent : pal.border
                    Behavior on border.color { ColorAnimation { duration: 120 } }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8; anchors.rightMargin: 6
                        spacing: 6
                        LineIcon { kind: "search"; width: 14; height: 14; strokeColor: pal.textMuted }
                        TextInput {
                            id: searchInput
                            Layout.fillWidth: true
                            font.pixelSize: 12
                            color: pal.textPrimary
                            selectByMouse: true
                            clip: true
                            onTextChanged: launcher.filter = text
                            Keys.onEscapePressed: { text = ""; focus = false }
                            Keys.onReturnPressed: { focus = false; launcher.activate() }
                            Keys.onEnterPressed: { focus = false; launcher.activate() }
                            Keys.onDownPressed: launcher.moveSelectionRows(1, root.listMode ? 1 : root.gridCols)
                            Keys.onUpPressed: launcher.moveSelectionRows(-1, root.listMode ? 1 : root.gridCols)
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                visible: !parent.text && !parent.activeFocus
                                text: "検索 (/)"
                                color: pal.textMuted
                                font.pixelSize: 12
                            }
                        }
                        ToolBtn {
                            visible: searchInput.text.length > 0
                            iconKind: "close"
                            implicitWidth: 20; implicitHeight: 20
                            onClicked: searchInput.text = ""
                        }
                    }
                    Connections {
                        target: launcher
                        function onFilterChanged() {
                            if (searchInput.text !== launcher.filter)
                                searchInput.text = launcher.filter
                        }
                    }
                }

                // リスト / アイコン切替セグメント
                Rectangle {
                    Layout.preferredHeight: 28
                    Layout.preferredWidth: 62
                    radius: 5
                    color: pal.surfaceAlt
                    border.width: 1; border.color: pal.border
                    RowLayout {
                        anchors.fill: parent; anchors.margins: 2; spacing: 2
                        Rectangle {
                            Layout.fillWidth: true; Layout.fillHeight: true; radius: 3
                            // コンテナ背景と同じ不透明色を未選択色にして透明補間を避ける
                            color: root.listMode ? pal.surface : pal.surfaceAlt
                            border.width: root.listMode ? 1 : 0; border.color: pal.borderLight
                            Behavior on color { ColorAnimation { duration: 120 } }
                            LineIcon {
                                anchors.centerIn: parent; width: 14; height: 14; kind: "list"
                                strokeColor: root.listMode ? pal.accent : pal.textSecond
                            }
                            MouseArea { anchors.fill: parent; onClicked: launcher.listView = true }
                        }
                        Rectangle {
                            Layout.fillWidth: true; Layout.fillHeight: true; radius: 3
                            color: !root.listMode ? pal.surface : pal.surfaceAlt
                            border.width: !root.listMode ? 1 : 0; border.color: pal.borderLight
                            Behavior on color { ColorAnimation { duration: 120 } }
                            LineIcon {
                                anchors.centerIn: parent; width: 14; height: 14; kind: "grid"
                                strokeColor: !root.listMode ? pal.accent : pal.textSecond
                            }
                            MouseArea { anchors.fill: parent; onClicked: launcher.listView = false }
                        }
                    }
                }

                ToolBtn {
                    textLabel: launcher.sortRecent ? "更新日順" : "名前順"
                    onClicked: launcher.sortRecent = !launcher.sortRecent
                }
                ToolBtn {
                    iconKind: pal.dark ? "sun" : "moon"
                    onClicked: launcher.darkMode = !launcher.darkMode
                }
                ToolBtn {
                    iconKind: "settings"
                    textLabel: "設定"
                    active: settingsDialog.open
                    onClicked: settingsDialog.open = !settingsDialog.open
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom; width: parent.width; height: 1
                color: pal.border
            }
        }

        // =====================================================
        // メイン 3 ペイン（左: 場所と履歴 | 中央: 一覧 | 右: プレビューと操作）
        // =====================================================
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            // -------------------------------------------------
            // 左サイドバー
            // -------------------------------------------------
            Rectangle {
                Layout.preferredWidth: root.width < 880 ? 176 : 204
                Layout.fillHeight: true
                color: pal.sidebarBg

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 4

                    Text {
                        text: "場所"
                        color: pal.textMuted
                        font.pixelSize: 11; font.weight: Font.DemiBold
                        Layout.leftMargin: 6; Layout.topMargin: 4; Layout.bottomMargin: 2
                    }

                    component SidebarItem: Rectangle {
                        property string iconKind: "folder"
                        property string label: ""
                        property string target: ""
                        property bool current: target !== "" && launcher.dirPath === target
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        visible: target !== ""
                        radius: 5
                        color: current ? pal.sidebarSel : "transparent"
                        Rectangle {
                            anchors.fill: parent
                            radius: parent.radius
                            color: pal.sidebarHover
                            opacity: (!parent.current && sma.containsMouse) ? 1.0 : 0.0
                            Behavior on opacity { NumberAnimation { duration: 110; easing.type: Easing.OutCubic } }
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8; anchors.rightMargin: 8
                            spacing: 8
                            LineIcon {
                                kind: parent.parent.iconKind
                                width: 15; height: 15
                                strokeColor: parent.parent.current ? pal.accent : pal.textSecond
                            }
                            Text {
                                Layout.fillWidth: true
                                text: parent.parent.label
                                color: parent.parent.current ? pal.textPrimary : pal.textSecond
                                font.pixelSize: 12
                                font.weight: parent.parent.current ? Font.DemiBold : Font.Normal
                                elide: Text.ElideRight
                            }
                        }
                        MouseArea {
                            id: sma; anchors.fill: parent; hoverEnabled: true
                            onClicked: launcher.openDir(parent.target)
                        }
                    }

                    SidebarItem { iconKind: "home";     label: "ホーム";       target: launcher.homeDir }
                    SidebarItem { iconKind: "folder";   label: "デスクトップ"; target: launcher.desktopDir }
                    SidebarItem { iconKind: "folder";   label: "書類";         target: launcher.documentsDir }
                    SidebarItem { iconKind: "download"; label: "ダウンロード"; target: launcher.downloadsDir }
                    SidebarItem { iconKind: "star";     label: "サンプル";     target: launcher.examplesDir }

                    Rectangle {
                        Layout.fillWidth: true; Layout.preferredHeight: 1
                        Layout.topMargin: 8; Layout.bottomMargin: 6
                        color: pal.border
                    }

                    Text {
                        text: "最近開いた項目"
                        color: pal.textMuted
                        font.pixelSize: 11; font.weight: Font.DemiBold
                        Layout.leftMargin: 6; Layout.bottomMargin: 2
                    }

                    // 履歴リスト + 空表示のオーバーレイ
                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        ListView {
                            anchors.fill: parent
                            clip: true
                            spacing: 2
                            model: launcher.recentList
                            boundsBehavior: Flickable.StopAtBounds
                            delegate: Rectangle {
                                width: ListView.view.width
                                height: 40
                                radius: 5
                                color: "transparent"
                                // 透明↔不透明の色補間は半透明の黒を通って暗く点滅するため、
                                // 不透明色のハイライトを opacity でフェードさせる
                                Rectangle {
                                    anchors.fill: parent
                                    radius: parent.radius
                                    color: pal.sidebarHover
                                    opacity: rma.containsMouse ? 1.0 : 0.0
                                    Behavior on opacity { NumberAnimation { duration: 110; easing.type: Easing.OutCubic } }
                                }
                                ColumnLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 8; anchors.rightMargin: 8
                                    anchors.topMargin: 5; anchors.bottomMargin: 5
                                    spacing: 1
                                    Text {
                                        Layout.fillWidth: true
                                        text: modelData.stem
                                        color: pal.textPrimary
                                        font.pixelSize: 12; font.weight: Font.Medium
                                        elide: Text.ElideRight
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: modelData.parent
                                        color: pal.textMuted
                                        font.pixelSize: 10
                                        elide: Text.ElideRight
                                    }
                                }
                                MouseArea {
                                    id: rma; anchors.fill: parent; hoverEnabled: true
                                    onClicked: launcher.openRecent(modelData.path)
                                    // 1 回目のクリックで既に openRecent 済みなので activate のみ
                                    onDoubleClicked: launcher.activate()
                                }
                            }
                        }

                        Text {
                            anchors.left: parent.left; anchors.leftMargin: 8
                            anchors.top: parent.top; anchors.topMargin: 4
                            visible: launcher.recentList.length === 0
                            text: "履歴はありません"
                            color: pal.textMuted
                            font.pixelSize: 11
                        }
                    }
                }

                Rectangle {
                    anchors.right: parent.right; width: 1; height: parent.height
                    color: pal.border
                }
            }

            // -------------------------------------------------
            // 中央: プロジェクト一覧（リスト / グリッド）
            // -------------------------------------------------
            Rectangle {
                id: contentPane
                Layout.fillWidth: true
                Layout.fillHeight: true
                color: pal.surface

                // リスト表示
                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0
                    opacity: root.listMode ? 1.0 : 0.0
                    visible: opacity > 0
                    enabled: root.listMode
                    Behavior on opacity { NumberAnimation { duration: 140; easing.type: Easing.OutCubic } }

                    // カラムヘッダ
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 28
                        color: pal.surfaceAlt
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14; anchors.rightMargin: 16
                            spacing: 8
                            Text {
                                Layout.fillWidth: true
                                text: "名前 (" + entryModel.rowCount() + ")"
                                color: pal.textSecond; font.pixelSize: 11; font.weight: Font.DemiBold
                            }
                            Text {
                                Layout.preferredWidth: 88
                                visible: contentPane.width >= 420
                                text: "更新日"
                                color: pal.textSecond; font.pixelSize: 11; font.weight: Font.DemiBold
                            }
                            Text {
                                Layout.preferredWidth: 68
                                visible: contentPane.width >= 420
                                horizontalAlignment: Text.AlignRight
                                text: "サイズ"
                                color: pal.textSecond; font.pixelSize: 11; font.weight: Font.DemiBold
                            }
                            Text {
                                Layout.preferredWidth: 54
                                visible: contentPane.width >= 500
                                horizontalAlignment: Text.AlignRight
                                text: "種類"
                                color: pal.textSecond; font.pixelSize: 11; font.weight: Font.DemiBold
                            }
                        }
                        Rectangle {
                            anchors.bottom: parent.bottom; width: parent.width; height: 1
                            color: pal.border
                        }
                    }

                    ListView {
                        id: fileList
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        model: entryModel
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        delegate: Rectangle {
                            width: fileList.width
                            height: 36
                            readonly property bool sel: model.path === launcher.selectedPath
                            color: sel ? pal.rowSelBg
                                 : (lma.containsMouse ? pal.rowHoverBg : (index % 2 === 1 ? pal.rowZebra : pal.surface))
                            Behavior on color { ColorAnimation { duration: 100 } }

                            Rectangle {
                                width: 3
                                height: sel ? 20 : 0
                                radius: 1.5
                                x: 3
                                anchors.verticalCenter: parent.verticalCenter
                                color: pal.accent
                                Behavior on height { NumberAnimation { duration: 130; easing.type: Easing.OutCubic } }
                            }

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 12; anchors.rightMargin: 16
                                spacing: 10

                                // アイコン or ミニサムネイル
                                Item {
                                    Layout.preferredWidth: 26
                                    Layout.preferredHeight: 20
                                    FolderIcon {
                                        anchors.centerIn: parent
                                        visible: model.isDir
                                        width: 20; height: 16
                                    }
                                    Rectangle {
                                        anchors.fill: parent; radius: 3
                                        visible: !model.isDir
                                        color: pal.thumbBg
                                        border.width: 1; border.color: pal.borderLight
                                        clip: true
                                        Image {
                                            id: listThumbImg
                                            anchors.fill: parent
                                            visible: model.thumbUrl !== ""
                                            source: visible ? model.thumbUrl : ""
                                            fillMode: Image.PreserveAspectCrop
                                            asynchronous: true
                                        }
                                        Text {
                                            anchors.centerIn: parent
                                            visible: model.thumbUrl === "" || listThumbImg.status !== Image.Ready
                                            text: model.ext.replace(".", "")
                                            color: pal.textMuted; font.pixelSize: 8; font.bold: true
                                        }
                                    }
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: model.displayName
                                    color: pal.textPrimary
                                    font.pixelSize: 13
                                    font.weight: sel ? Font.DemiBold : Font.Normal
                                    elide: Text.ElideRight
                                }
                                Text {
                                    Layout.preferredWidth: 88
                                    visible: contentPane.width >= 420
                                    text: model.dateText
                                    color: pal.textSecond; font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
                                Text {
                                    Layout.preferredWidth: 68
                                    visible: contentPane.width >= 420
                                    horizontalAlignment: Text.AlignRight
                                    text: model.sizeText
                                    color: pal.textSecond; font.pixelSize: 11
                                }
                                Text {
                                    Layout.preferredWidth: 54
                                    visible: contentPane.width >= 500
                                    horizontalAlignment: Text.AlignRight
                                    text: model.isDir ? "フォルダ" : model.ext.toUpperCase().replace(".", "")
                                    color: pal.textMuted; font.pixelSize: 11
                                }
                            }

                            Rectangle {
                                anchors.bottom: parent.bottom; width: parent.width; height: 1
                                color: pal.borderLight
                            }
                            MouseArea {
                                id: lma; anchors.fill: parent; hoverEnabled: true
                                onClicked: launcher.selectAt(index)
                                onDoubleClicked: launcher.activateAt(index)
                            }
                        }
                    }
                }

                // グリッド表示
                GridView {
                    id: fileGrid
                    opacity: !root.listMode ? 1.0 : 0.0
                    visible: opacity > 0
                    enabled: !root.listMode
                    Behavior on opacity { NumberAnimation { duration: 140; easing.type: Easing.OutCubic } }
                    anchors.fill: parent
                    anchors.margins: 14
                    clip: true
                    model: entryModel
                    cellWidth: Math.floor((width) / root.gridCols)
                    cellHeight: Math.round((cellWidth - 12) * 0.72) + 52
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    delegate: Item {
                        width: fileGrid.cellWidth
                        height: fileGrid.cellHeight
                        readonly property bool sel: model.path === launcher.selectedPath

                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 6
                            radius: 7
                            color: sel ? pal.accentSoft : (gma.containsMouse ? pal.surfaceAlt : pal.surface)
                            border.width: sel ? 2 : 1
                            border.color: sel ? pal.accent : (gma.containsMouse ? pal.btnHoverLine : pal.borderLight)
                            scale: gma.pressed ? 0.98 : 1.0
                            Behavior on color { ColorAnimation { duration: 110 } }
                            Behavior on border.color { ColorAnimation { duration: 110 } }
                            Behavior on scale { NumberAnimation { duration: 90; easing.type: Easing.OutCubic } }

                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 7
                                spacing: 6

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    radius: 4
                                    color: model.isDir ? "transparent" : pal.thumbBgAlt
                                    clip: true

                                    FolderIcon {
                                        anchors.centerIn: parent
                                        visible: model.isDir
                                        width: 58; height: 46
                                    }
                                    Image {
                                        id: gridThumbImg
                                        anchors.fill: parent
                                        visible: !model.isDir && model.thumbUrl !== ""
                                        source: visible ? model.thumbUrl : ""
                                        fillMode: Image.PreserveAspectCrop
                                        asynchronous: true
                                        opacity: status === Image.Ready ? 1.0 : 0.0
                                        Behavior on opacity { NumberAnimation { duration: 160; easing.type: Easing.OutQuad } }
                                    }
                                    Text {
                                        anchors.centerIn: parent
                                        visible: !model.isDir && (model.thumbUrl === "" || gridThumbImg.status !== Image.Ready)
                                        text: model.ext.toUpperCase().replace(".", "")
                                        color: pal.textMuted; font.pixelSize: 13; font.bold: true
                                    }
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 1
                                    Text {
                                        Layout.fillWidth: true
                                        text: model.displayName
                                        color: pal.textPrimary
                                        font.pixelSize: 12; font.weight: Font.DemiBold
                                        elide: Text.ElideRight
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: model.isDir ? "フォルダ" : (model.sizeText + (model.dateText !== "—" ? " · " + model.dateText : ""))
                                        color: pal.textMuted
                                        font.pixelSize: 10
                                        elide: Text.ElideRight
                                    }
                                }
                            }
                            MouseArea {
                                id: gma; anchors.fill: parent; hoverEnabled: true
                                onClicked: launcher.selectAt(index)
                                onDoubleClicked: launcher.activateAt(index)
                            }
                        }
                    }
                }

                // 空状態表示
                Column {
                    anchors.centerIn: parent
                    spacing: 6
                    visible: entryModel.rowCount() === 0
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: launcher.filter === "" ? "プロジェクトが見つかりません" : "検索条件に一致する項目がありません"
                        color: pal.textSecond; font.pixelSize: 14; font.weight: Font.Medium
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        visible: launcher.filter === ""
                        text: ".sb3 / .sb2 ファイルを置くか、ウィンドウにドロップしてください"
                        color: pal.textMuted; font.pixelSize: 12
                    }
                }
            }

            // -------------------------------------------------
            // 右インスペクタ（プレビュー + 実行/編集/AOT 操作）
            // -------------------------------------------------
            Rectangle {
                Layout.preferredWidth: 268
                Layout.fillHeight: true
                color: pal.surfaceAlt

                Rectangle {
                    anchors.left: parent.left; width: 1; height: parent.height
                    color: pal.border
                }

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 16
                    spacing: 12

                    // プレビュー枠（4:3）
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.round(width * 0.75)
                        radius: 6
                        color: pal.surface
                        border.width: 1; border.color: pal.border
                        clip: true

                        Text {
                            anchors.centerIn: parent
                            visible: !launcher.hasSelection
                            text: "未選択"
                            color: pal.textMuted; font.pixelSize: 12
                        }
                        FolderIcon {
                            anchors.centerIn: parent
                            visible: launcher.hasSelection && launcher.selectedIsDir
                            width: 64; height: 50
                        }
                        Image {
                            id: pvImg
                            anchors.fill: parent
                            visible: launcher.hasSelection && !launcher.selectedIsDir && launcher.selectedThumb !== ""
                            source: visible ? launcher.selectedThumb : ""
                            fillMode: Image.PreserveAspectFit
                            asynchronous: true
                            opacity: status === Image.Ready ? 1.0 : 0.0
                            Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutQuad } }
                        }
                        Text {
                            anchors.centerIn: parent
                            visible: launcher.hasSelection && !launcher.selectedIsDir && pvImg.status !== Image.Ready
                            text: "読込中..."
                            color: pal.textMuted; font.pixelSize: 11
                        }
                    }

                    // 選択アイテム情報
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 3
                        Text {
                            Layout.fillWidth: true
                            text: launcher.hasSelection ? launcher.selectedName : "ファイルを選択"
                            color: pal.textPrimary
                            font.pixelSize: 15; font.bold: true
                            elide: Text.ElideRight
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: launcher.hasSelection
                            text: launcher.selectedKind
                            color: pal.accent; font.pixelSize: 11; font.weight: Font.DemiBold
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: launcher.hasSelection
                            text: launcher.selectedIsDir ? "開いてフォルダ内を表示" : launcher.selectedMeta
                            color: pal.textSecond; font.pixelSize: 12
                            elide: Text.ElideRight
                        }
                    }

                    Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: pal.borderLight }

                    // 操作ボタン群
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        ActionBtn {
                            Layout.fillWidth: true
                            primary: true
                            iconKind: launcher.selectedIsDir ? "folder" : "play"
                            label: launcher.selectedIsDir ? "フォルダを開く" : "実行する"
                            enabled: launcher.hasSelection && (launcher.selectedIsDir || launcher.playAvailable)
                            onClicked: launcher.activate()
                        }
                        ActionBtn {
                            Layout.fillWidth: true
                            iconKind: "bolt"
                            label: "AOT コンパイル実行"
                            enabled: launcher.projectSelected && launcher.jitAvailable
                            onClicked: launcher.runAotProject()
                        }
                        ActionBtn {
                            Layout.fillWidth: true
                            iconKind: "export"
                            label: "単体実行ファイルを書き出し (A)"
                            enabled: launcher.projectSelected && launcher.jitAvailable
                            onClicked: launcher.exportAot()
                        }
                    }

                    Item { Layout.fillHeight: true }

                    // 現在の実行設定サマリ
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: optCol.implicitHeight + 16
                        radius: 6
                        color: pal.surface
                        border.width: 1; border.color: pal.borderLight

                        ColumnLayout {
                            id: optCol
                            anchors.fill: parent; anchors.margins: 8
                            spacing: 4
                            RowLayout {
                                Layout.fillWidth: true
                                Text {
                                    Layout.fillWidth: true
                                    text: "実行プロファイル"
                                    color: pal.textMuted; font.pixelSize: 11; font.weight: Font.DemiBold
                                }
                                Text {
                                    text: "変更..."
                                    color: pal.accent; font.pixelSize: 11; font.weight: Font.DemiBold
                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: settingsDialog.open = true
                                    }
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: launcher.optScale + "× · "
                                    + (launcher.optFps === -1 ? "FPS自動" : launcher.optFps + "fps") + " · "
                                    + (launcher.jitAvailable ? (launcher.optJit === 0 ? "HotSpot" : launcher.optJit === 1 ? "Eager" : "JIT OFF") : "Interp")
                                    + (launcher.optTurbo ? " · Turbo" : "")
                                    + (launcher.optDanger ? " · 危険" : "")
                                color: launcher.optDanger ? pal.danger : pal.textSecond
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: launcher.buildInfoSummary !== ""
                                text: launcher.buildInfoSummary
                                color: pal.textMuted
                                font.pixelSize: 10
                                elide: Text.ElideRight
                            }
                        }
                    }
                }
            }
        }

        // =====================================================
        // 最下部ステータスバー
        // =====================================================
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 28
            color: pal.surface

            Rectangle {
                anchors.top: parent.top; width: parent.width; height: 1
                color: pal.border
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12; anchors.rightMargin: 12
                spacing: 10

                Rectangle {
                    width: 7; height: 7; radius: 4
                    visible: launcher.statusText !== ""
                    color: launcher.statusIsError ? pal.danger : pal.ok
                }
                Text {
                    Layout.fillWidth: true
                    text: launcher.statusText !== ""
                          ? launcher.statusText
                          : (launcher.dirPath + "  —  " + entryModel.rowCount() + " 項目")
                    color: launcher.statusIsError ? pal.danger : pal.textSecond
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }

                // AOT 進捗バー
                Rectangle {
                    visible: launcher.aotProgress >= 0
                    Layout.preferredWidth: 160
                    Layout.preferredHeight: 6
                    radius: 3
                    color: pal.sidebarBg
                    Rectangle {
                        width: parent.width * Math.max(0, Math.min(1, launcher.aotProgress))
                        height: parent.height; radius: 3; color: pal.accent
                        Behavior on width { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                    }
                }

                Text {
                    text: "終了 (Esc)"
                    color: qma.containsMouse ? pal.textPrimary : pal.textMuted
                    font.pixelSize: 11
                    MouseArea {
                        id: qma; anchors.fill: parent; hoverEnabled: true
                        onClicked: launcher.quitApp()
                    }
                }
            }
        }
    }

    // =========================================================
    // 実行設定モーダル（コンパクトで明快なフォーム）
    // =========================================================
    Item {
        id: settingsDialog
        property bool open: false
        visible: open || backdrop.opacity > 0.01
        anchors.fill: parent

        // ビルド情報 — launcher.buildInfo（QVariantList）を
        // グループ見出し付きの行データへ展開する。
        readonly property var infoRows: buildInfoRows()
        function buildInfoRows() {
            var rows = []
            var items = launcher.buildInfo
            var lastGroup = ""
            for (var i = 0; i < items.length; ++i) {
                var it = items[i]
                if (it.group !== lastGroup) {
                    rows.push({ isHeader: true, text: it.group })
                    lastGroup = it.group
                }
                rows.push({ isHeader: false, label: it.label,
                            value: it.value, state: it.state })
            }
            return rows
        }
        function infoStateColor(s) {
            if (s === 0) return pal.ok
            if (s === 1) return pal.warn
            if (s === 2) return pal.danger
            return pal.textMuted
        }
        onOpenChanged: if (open) launcher.probeCapabilities()

        Rectangle {
            id: backdrop
            anchors.fill: parent
            color: "#8010141C"
            opacity: settingsDialog.open ? 1.0 : 0.0
            Behavior on opacity { NumberAnimation { duration: 150; easing.type: Easing.OutQuad } }
            MouseArea { anchors.fill: parent; onClicked: settingsDialog.open = false }
        }

        Rectangle {
            id: dialogCard
            width: Math.min(540, parent.width - 40)
            height: settingsCol.implicitHeight + 36
            anchors.centerIn: parent
            radius: 8
            color: pal.surface
            border.width: 1; border.color: pal.border
            opacity: settingsDialog.open ? 1.0 : 0.0
            scale: settingsDialog.open ? 1.0 : 0.96
            Behavior on opacity { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
            Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
            MouseArea { anchors.fill: parent } // クリック透過防止

            ColumnLayout {
                id: settingsCol
                anchors.fill: parent; anchors.margins: 18
                spacing: 14

                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        Layout.fillWidth: true
                        text: "実行設定"
                        color: pal.textPrimary; font.pixelSize: 16; font.bold: true
                    }
                    ToolBtn {
                        iconKind: "close"
                        onClicked: settingsDialog.open = false
                    }
                }

                Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: pal.borderLight }

                component SegRow: RowLayout {
                    property string title: ""
                    property var items: []
                    property int current: 0
                    property bool enabled: true
                    signal chosen(int idx)
                    Layout.fillWidth: true
                    spacing: 12

                    Text {
                        Layout.preferredWidth: 130
                        text: parent.title
                        color: pal.textSecond; font.pixelSize: 12; font.weight: Font.Medium
                    }
                    Rectangle {
                        Layout.fillWidth: true; Layout.preferredHeight: 30
                        radius: 5; color: pal.surfaceAlt
                        border.width: 1; border.color: pal.border
                        RowLayout {
                            anchors.fill: parent; anchors.margins: 2; spacing: 2
                            Repeater {
                                model: items.length
                                delegate: Rectangle {
                                    required property int index
                                    Layout.fillWidth: true; Layout.fillHeight: true; radius: 3
                                    // delegate → RowLayout → セグメント枠 → SegRow
                                    readonly property bool segEnabled: parent.parent.parent.enabled
                                    readonly property bool sel: index === current
                                    color: "transparent"
                                    Rectangle {
                                        anchors.fill: parent
                                        radius: parent.radius
                                        color: parent.segEnabled ? pal.accent : pal.textMuted
                                        opacity: parent.sel ? 1.0 : 0.0
                                        Behavior on opacity { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                                    }
                                    Text {
                                        anchors.centerIn: parent
                                        text: items[index]
                                        color: parent.sel ? "#FFFFFF" : (parent.segEnabled ? pal.textPrimary : pal.textMuted)
                                        Behavior on color { ColorAnimation { duration: 120 } }
                                        font.pixelSize: 12; font.weight: parent.sel ? Font.DemiBold : Font.Normal
                                    }
                                    MouseArea {
                                        anchors.fill: parent; enabled: parent.parent.parent.parent.enabled
                                        onClicked: chosen(index)
                                    }
                                }
                            }
                        }
                    }
                }

                SegRow {
                    title: "テーマ"; items: ["ライト", "ダーク"]
                    current: launcher.darkMode ? 1 : 0
                    onChosen: function(i) { launcher.darkMode = (i === 1) }
                }
                SegRow {
                    title: "画面倍率"; items: ["1×", "2×", "3×", "4×"]
                    current: launcher.optScale - 1
                    onChosen: function(i) { launcher.optScale = i + 1 }
                }
                SegRow {
                    title: "フレームレート"; items: ["自動", "30", "60", "120"]
                    current: launcher.optFps === -1 ? 0 : launcher.optFps === 30 ? 1 : launcher.optFps === 60 ? 2 : 3
                    onChosen: function(i) { launcher.optFps = [-1, 30, 60, 120][i] }
                }
                SegRow {
                    title: "JIT 実行方式"; items: ["HotSpot", "Eager", "OFF"]
                    current: launcher.jitAvailable ? launcher.optJit : 2
                    enabled: launcher.jitAvailable
                    onChosen: function(i) { launcher.optJit = i }
                }
                SegRow {
                    title: "遅延 JIT"; items: ["自動", "ON", "OFF"]
                    current: launcher.jitAvailable ? launcher.optLazy : 2
                    enabled: launcher.jitAvailable && launcher.optJit !== 2
                    onChosen: function(i) { launcher.optLazy = i }
                }
                SegRow {
                    title: "GPU 描画 (実験的)"; items: ["通常", "Ray", "Path"]
                    current: launcher.optGpu + 1
                    onChosen: function(i) { launcher.optGpu = i - 1 }
                }

                RowLayout {
                    Layout.fillWidth: true; spacing: 10; Layout.topMargin: 4
                    ActionBtn {
                        Layout.fillWidth: true
                        label: launcher.optTurbo ? "✓ Turbo モード強制 ON" : "Turbo モード: 自動"
                        primary: launcher.optTurbo
                        onClicked: launcher.optTurbo = !launcher.optTurbo
                    }
                    ActionBtn {
                        Layout.fillWidth: true
                        label: launcher.optDanger ? "✓ 危険モード (時間制限なし)" : "危険モード: 無効"
                        primary: launcher.optDanger
                        onClicked: launcher.optDanger = !launcher.optDanger
                    }
                }

                Text {
                    Layout.fillWidth: true
                    text: launcher.optDanger
                          ? "警告: スクリプトの実行時間制限が解除されます（起動ごとに無効へ戻ります）。"
                          : "設定は自動的に保存されます（危険モードのみ安全のため毎回無効に戻ります）。"
                    color: launcher.optDanger ? pal.danger : pal.textMuted
                    font.pixelSize: 11; wrapMode: Text.Wrap
                }

                Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: pal.borderLight }

                // ---- ビルド情報 / GPU ケイパビリティ ----
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    RowLayout {
                        Layout.fillWidth: true
                        Text {
                            Layout.fillWidth: true
                            text: "ビルド情報"
                            color: pal.textSecond; font.pixelSize: 12; font.weight: Font.Medium
                        }
                        Text {
                            visible: launcher.gpuProbeRunning
                            text: "検出中…"
                            color: pal.textMuted; font.pixelSize: 10
                        }
                        Text {
                            text: "再検出"
                            color: pal.accent; font.pixelSize: 11; font.weight: Font.DemiBold
                            MouseArea {
                                anchors.fill: parent
                                onClicked: launcher.reprobeCapabilities()
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: launcher.buildInfoSummary !== ""
                        text: launcher.buildInfoSummary
                        color: pal.textMuted; font.pixelSize: 10
                        elide: Text.ElideRight
                    }
                    Flickable {
                        id: infoFlick
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.min(infoCol.implicitHeight + 6, 210)
                        contentWidth: width
                        contentHeight: infoCol.implicitHeight
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        flickableDirection: Flickable.VerticalFlick

                        Column {
                            id: infoCol
                            width: infoFlick.width
                            spacing: 2

                            Repeater {
                                model: settingsDialog.infoRows
                                delegate: Item {
                                    required property var modelData
                                    required property int index
                                    width: infoCol.width
                                    height: modelData.isHeader ? 20
                                                                 : itemRow.implicitHeight + 4

                                    Text {
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.top: parent.top
                                        visible: modelData.isHeader
                                        text: modelData.text
                                        color: pal.textMuted
                                        font.pixelSize: 10
                                        font.weight: Font.DemiBold
                                    }

                                    RowLayout {
                                        id: itemRow
                                        visible: !modelData.isHeader
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.top: parent.top
                                        spacing: 6

                                        Rectangle {
                                            Layout.alignment: Qt.AlignTop
                                            Layout.topMargin: 5
                                            width: 7; height: 7; radius: 4
                                            color: settingsDialog.infoStateColor(modelData.state)
                                        }
                                        Text {
                                            Layout.preferredWidth: 158
                                            Layout.alignment: Qt.AlignTop
                                            width: 158
                                            text: modelData.label
                                            color: pal.textSecond
                                            font.pixelSize: 11
                                            wrapMode: Text.Wrap
                                        }
                                        Text {
                                            Layout.fillWidth: true
                                            Layout.alignment: Qt.AlignTop
                                            text: modelData.value
                                            color: pal.textPrimary
                                            font.pixelSize: 11
                                            wrapMode: Text.Wrap
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    Connections {
        target: launcher
        function onToggleSettingsRequested() {
            settingsDialog.open = !settingsDialog.open
        }
    }

    // ビジーオーバーレイ
    Rectangle {
        anchors.fill: parent
        visible: launcher.busy
        color: "#4010141C"
        MouseArea { anchors.fill: parent; enabled: parent.visible }
    }

    // D&D
    DropArea {
        anchors.fill: parent
        onDropped: function(drop) {
            if (drop.hasUrls && drop.urls.length > 0) {
                const p = decodeURIComponent(String(drop.urls[0]).replace(/^file:\/\//, ""))
                launcher.openDir(p)
            }
        }
    }

    // キーボードショートカット
    focus: true
    Keys.onPressed: function(ev) {
        if (settingsDialog.open) {
            if (ev.key === Qt.Key_Escape || ev.key === Qt.Key_Return || ev.key === Qt.Key_Enter) {
                settingsDialog.open = false
                ev.accepted = true
            }
            return
        }
        if (searchInput.activeFocus || pathEdit.visible) return
        const ctrl = ev.modifiers & (Qt.ControlModifier | Qt.MetaModifier)
        const alt = ev.modifiers & Qt.AltModifier
        if ((ctrl && ev.key === Qt.Key_Comma) || ev.key === Qt.Key_F4) {
            settingsDialog.open = !settingsDialog.open
        } else if (ctrl && (ev.key === Qt.Key_L || ev.key === Qt.Key_O)) {
            pathEdit.open()
        } else if (ctrl && ev.key === Qt.Key_F) {
            searchInput.forceActiveFocus()
        } else if (ctrl && ev.key === Qt.Key_1) {
            launcher.listView = false
        } else if (ctrl && ev.key === Qt.Key_2) {
            launcher.listView = true
        } else if (ctrl && ev.key === Qt.Key_Up) {
            launcher.goUp()
        } else if (ctrl && ev.key === Qt.Key_Down) {
            launcher.activate()
        } else if (alt && ev.key === Qt.Key_Left) {
            launcher.goBack()
        } else if (alt && ev.key === Qt.Key_Right) {
            launcher.goForward()
        } else if (ev.key === Qt.Key_Escape) {
            launcher.quitApp()
        } else if (ev.key === Qt.Key_F5) {
            launcher.reload()
        } else if (ev.key === Qt.Key_Up) {
            launcher.moveSelectionRows(-1, root.listMode ? 1 : root.gridCols)
        } else if (ev.key === Qt.Key_Down) {
            launcher.moveSelectionRows(1, root.listMode ? 1 : root.gridCols)
        } else if (ev.key === Qt.Key_Left) {
            if (root.listMode) launcher.goUp()
            else launcher.moveSelection(-1)
        } else if (ev.key === Qt.Key_Right) {
            if (root.listMode && launcher.selectedIsDir) launcher.activate()
            else if (!root.listMode) launcher.moveSelection(1)
        } else if (ev.key === Qt.Key_PageUp) {
            launcher.moveSelectionRows(-10, 1)
        } else if (ev.key === Qt.Key_PageDown) {
            launcher.moveSelectionRows(10, 1)
        } else if (ev.key === Qt.Key_Home) {
            launcher.selectHome()
        } else if (ev.key === Qt.Key_End) {
            launcher.selectEnd()
        } else if (ev.key === Qt.Key_Backspace) {
            launcher.goUp()
        } else if (ev.key === Qt.Key_Return || ev.key === Qt.Key_Enter) {
            launcher.activate()
        } else if (ev.text === "a") {
            launcher.exportAot()
        } else if (ev.text === "/") {
            searchInput.forceActiveFocus()
        } else {
            ev.accepted = false
            return
        }
        ev.accepted = true
    }

    Connections {
        target: launcher
        function onRevealSelection() {
            const row = launcher.proxyRowOf(launcher.selectedPath)
            if (row < 0) return
            if (root.listMode)
                fileList.positionViewAtIndex(row, ListView.EnsureVisible)
            else
                fileGrid.positionViewAtIndex(row, GridView.EnsureVisible)
        }
        function onScrollBy(delta) {
            if (root.listMode)
                fileList.contentY = Math.max(0, fileList.contentY + delta)
            else
                fileGrid.contentY = Math.max(0, fileGrid.contentY + delta)
        }
    }
}
