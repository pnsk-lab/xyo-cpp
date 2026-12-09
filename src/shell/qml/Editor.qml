import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Xyo.Editor 1.0

// xyo ビルトインエディタ（Qt Quick 版）。
// scratch-gui 準拠: 紫メニューバー / Code-Costumes-Sounds タブ /
// 左ツールボックス + フライアウト / ワークスペース / 右列（ステージ + スプライト）。
Item {
    id: root
    width: 1280
    height: 800
    focus: true

    // scratch-gui カラー
    readonly property color cMenu: "#855CD6"
    readonly property color cMenuDark: "#6B3EE8"
    readonly property color cBody: "#E9EEF2"
    readonly property color cPanel: "#FFFFFF"
    readonly property color cFlyout: "#F9F9F9"
    readonly property color cToolboxBg: "#E9EEF2"
    readonly property color cBorder: "#D5D9E2"
    readonly property color cFg: "#575E75"
    readonly property color cWsBg: "#FFFFFF"
    readonly property color cFgDim: "#8691A7"
    readonly property color cGreen: "#45993D"
    readonly property color cStop: "#EC5959"

    // ---- 寸法定数（scratch-gui src/css/units.css 準拠、1rem=16px 換算）----
    // $space 0.5rem / menu-bar 3rem / stage-menu 2.75rem /
    // sprite-info 6rem / menu-bar-button 2rem / form-radius space/2
    readonly property int uSpace:   8   // $space
    readonly property int uMenuH:  48   // $menu-bar-height
    readonly property int uTabH:   44   // $stage-menu-height（タブ行と共用）
    readonly property int uBtn:    34   // stage-button = 2rem + 2px 境界
    readonly property int uFlag:   32   // green-flag / stop-all = 2rem
    readonly property int uSprInfo:96   // $sprite-info-height
    readonly property int uTabW:  250   // tab-list = toolbox 幅
    readonly property int uRadius:  4   // $form-radius
    readonly property int uRound:   8   // タイル/大きい面の角丸 = $space
    readonly property int uFsBody: 12   // menu-bar-standard-font-size 0.75rem
    readonly property int uFsLbl:  10   // ラベル系 0.625rem
    readonly property int uFsSmall: 8   // 最小ラベル 0.5rem

    // ステージサイズモード（scratch-gui stage-size-toggle 準拠:
    // small / large / fullscreen）
    property bool stageLarge: false
    property bool stageFull: false
    function setStageMode(m) {
        stageLarge = (m >= 1)
        stageFull = (m === 2)
        if (m < 2) editor.persistStageMode(m)
    }

    // ---- キー入力（ステージへ転送 + ショートカット）----
    Keys.onPressed: function(ev) {
        if (ev.modifiers & Qt.ControlModifier) {
            if (ev.key === Qt.Key_S) { editor.save(); ev.accepted = true; return; }
            if (ev.key === Qt.Key_D) {
                editor.duplicateSelected(); ev.accepted = true; return;
            }
            if (ev.key === Qt.Key_Z) {
                if (ev.modifiers & Qt.ShiftModifier) editor.redo();
                else editor.undo();
                ev.accepted = true; return;
            }
            if (ev.key === Qt.Key_Y) { editor.redo(); ev.accepted = true; return; }
            // Ctrl+1/2/3: Code/Costumes/Sounds タブ切替
            if (ev.key === Qt.Key_1 || ev.key === Qt.Key_2 ||
                ev.key === Qt.Key_3) {
                editor.setTab(ev.key - Qt.Key_1);
                ev.accepted = true; return;
            }
            // Ctrl+=/-/0: ワークスペースズーム
            if (ev.key === Qt.Key_Equal || ev.key === Qt.Key_Plus) {
                editor.zoomBy(1.25); ev.accepted = true; return;
            }
            if (ev.key === Qt.Key_Minus) {
                editor.zoomBy(0.8); ev.accepted = true; return;
            }
            if (ev.key === Qt.Key_0) {
                editor.zoomReset(); ev.accepted = true; return;
            }
        }
        if (ev.key === Qt.Key_Escape) {
            // ドラッグ → メニュー → フィールド編集 の順で閉じる
            editor.cancelDrag();
            editor.menuDismiss();
            editor.fieldEditCancel();
            ev.accepted = true; return;
        }
        if (ev.key === Qt.Key_Delete || ev.key === Qt.Key_Backspace) {
            editor.deleteSelected(); ev.accepted = true; return;
        }
        editor.keyEvent(ev.key, true);
    }
    Keys.onReleased: function(ev) { editor.keyEvent(ev.key, false); }

    // ---- レイアウト ----
    // menuBar(48) + 主行。寸法は上の u* 定数（scratch-gui units.css）準拠。
    Component.onCompleted: setStageMode(editor.loadStageMode())
    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // ---- メニューバー ($menu-bar-height = 3rem = 48px) ----
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: uMenuH
            color: cMenu
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: uSpace
                anchors.rightMargin: uSpace
                spacing: uSpace
                // ロゴ（$menu-bar-button-size 2rem = 32px）
                Rectangle {
                    width: uFlag; height: uFlag; radius: uFlag / 2
                    color: "#FFFFFF"; opacity: 0.9
                    Text { anchors.centerIn: parent; text: "x"; color: cMenu
                           font.pixelSize: 16; font.bold: true }
                }
                MenuButton {
                    text: "File"
                    menuItems: [
                        { label: "Save to your computer", act: "save" }
                    ]
                }
                MenuButton {
                    text: "Edit"
                    menuItems: [
                        { label: "Undo", act: "undo" },
                        { label: "Redo", act: "redo" }
                    ]
                }
                Item { Layout.fillWidth: true }
                // タイトル（点線で挟む）
                RowLayout {
                    spacing: uSpace
                    Repeater {
                        model: 3
                        Rectangle { width: 3; height: 3; radius: 1.5
                                    color: "#FFFFFF"; opacity: 0.7 }
                    }
                    Text {
                        text: editor.projectName
                        color: "white"; font.pixelSize: uFsBody
                    }
                    Repeater {
                        model: 3
                        Rectangle { width: 3; height: 3; radius: 1.5
                                    color: "#FFFFFF"; opacity: 0.7 }
                    }
                }
                Item { Layout.fillWidth: true }
                // Save ボタン（32px ピル）
                Rectangle {
                    width: 56; height: uFlag; radius: uFlag / 2
                    color: saveHov.containsMouse ? cMenuDark : "#9A7BFF"
                    Text { anchors.centerIn: parent; text: "Save"
                           color: "white"; font.pixelSize: uFsBody
                           font.bold: true }
                    MouseArea {
                        id: saveHov; anchors.fill: parent
                        hoverEnabled: true
                        onClicked: editor.save()
                    }
                }
            }
        }

        // ---- 本体 ----
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            // ---- 左: タブ + ツールボックス + フライアウト ----
            // tab-list 幅 250px = toolbox 幅（scratch-gui gui.css）。
            // カテゴリレール 72px + フライアウト 250px で 322px。
            ColumnLayout {
                Layout.preferredWidth: 322
                Layout.maximumWidth: 322
                Layout.fillHeight: true
                spacing: 0
                // 大ステージ時はエディタ部を隠す（scratch-gui large-stage
                // と同等: ステージ側が全幅を占める）
                visible: !root.stageLarge

                // タブ（Code / Costumes / Sounds）。
                // scratch-gui: 高さは行の 80%（選択時 90%）、角丸 1rem、
                // 左右 -0.5rem で重なり、選択タブが最前に来る。
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: uTabH
                    color: cToolboxBg
                    Row {
                        width: uTabW + 16   // -8px オーバーラップ×2 分
                        height: parent.height
                        spacing: -8
                        Repeater {
                            model: [
                                { name: "Code",     col: "#4C97FF" },
                                { name: "Costumes", col: "#9966FF" },
                                { name: "Sounds",   col: "#CF63CF" }
                            ]
                            delegate: Item {
                                width: uTabW / 3; height: uTabH
                                z: editor.tab === index ? 4 : 3 - index
                                Rectangle {
                                    anchors.bottom: parent.bottom
                                    width: parent.width
                                    // 非選択 80% (35px)、選択 90% (40px)
                                    height: editor.tab === index
                                            ? uTabH * 0.9 : uTabH * 0.8
                                    radius: uSpace * 2   // 上角 1rem
                                    border.color: cBorder
                                    border.width: 1
                                    // 選択 = $ui-white、非選択 = $ui-tertiary
                                    color: editor.tab === index
                                           ? cPanel : "#E5F0FF"
                                    // 上角だけ丸くするため下端を 4px だけ
                                    // 削り矩形で覆う
                                    Rectangle {
                                        anchors.bottom: parent.bottom
                                        width: parent.width
                                        height: parent.height / 2
                                        color: parent.color
                                        Rectangle {
                                            anchors.bottom: parent.bottom
                                            width: parent.width; height: 1
                                            color: editor.tab === index
                                                   ? cPanel : "transparent"
                                        }
                                    }
                                    // 上部カラー帯はタブ固有の慣習を維持
                                    Rectangle {
                                        width: parent.width - 12; height: 4
                                        anchors.top: parent.top
                                        anchors.topMargin: 6
                                        anchors.horizontalCenter:
                                            parent.horizontalCenter
                                        radius: 2
                                        color: modelData.col
                                        visible: editor.tab === index
                                    }
                                    Text {
                                        anchors.centerIn: parent
                                        text: modelData.name
                                        font.pixelSize: uFsBody
                                        font.bold: editor.tab === index
                                        // 選択 = $looks-secondary、
                                        // 非選択 = $text-primary-transparent
                                        color: editor.tab === index
                                               ? "#9966FF" : "#9C9EA5"
                                    }
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: editor.tab = index
                                }
                            }
                        }
                    }
                }

                // Code タブ: ツールボックス + フライアウト
                RowLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0
                    visible: editor.tab === 0

                    // カテゴリツールボックス（72px、scratch-blocks 相当）
                    Rectangle {
                        Layout.preferredWidth: 72
                        Layout.fillHeight: true
                        color: cToolboxBg
                        ListView {
                            anchors.fill: parent
                            model: editor.categoryNames.length
                            // Add Extension ボタン（ツールボックス最下部、
                            // editor.cpp::addExtRect_ 相当）
                            footer: Item {
                                width: 72; height: 64
                                Rectangle {
                                    width: 28; height: 28; radius: 14
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    y: 10
                                    color: extMa.containsMouse
                                           ? "#6A4CA0" : "#855CD6"
                                    Text { anchors.centerIn: parent; text: "+"
                                           color: "white"; font.pixelSize: 18
                                           font.bold: true }
                                }
                                Text {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    y: 40; width: 70
                                    horizontalAlignment: Text.AlignHCenter
                                    text: "Add Ext."
                                    font.pixelSize: uFsLbl; color: cFg
                                }
                                MouseArea {
                                    id: extMa; anchors.fill: parent
                                    hoverEnabled: true
                                    onClicked: extMenu.popup(
                                        parent.width, parent.height / 2)
                                }
                                Menu {
                                    id: extMenu
                                    MenuItem {
                                        text: "Pen"
                                        property bool en: {
                                            var n = editor.layoutRev
                                            return editor.enabledExtensions()
                                                   .indexOf("pen") >= 0
                                        }
                                        enabled: !en
                                        onTriggered: editor.addExtension("pen")
                                    }
                                    MenuItem {
                                        text: "Music"
                                        property bool en: {
                                            var n = editor.layoutRev
                                            return editor.enabledExtensions()
                                                   .indexOf("music") >= 0
                                        }
                                        enabled: !en
                                        onTriggered: editor.addExtension("music")
                                    }
                                }
                            }
                            delegate: Item {
                                // scratch-blocks: アイテム 80px、上 8px
                                // パッド、バブル 20px + ラベル 10.4px
                                width: 72; height: 80
                                Rectangle {
                                    anchors.fill: parent
                                    color: editor.categorySel === index
                                           ? "#FFFFFF" : "transparent"
                                }
                                Rectangle {   // カテゴリ色バブル
                                    width: 20; height: 20; radius: 10
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    y: uSpace
                                    color: editor.categoryColors[index] || "#999"
                                }
                                Text {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    y: 32
                                    width: 70
                                    horizontalAlignment: Text.AlignHCenter
                                    elide: Text.ElideRight
                                    text: editor.categoryNames[index] || ""
                                    font.pixelSize: 10
                                    color: editor.categorySel === index
                                           ? cFg : cFgDim
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: editor.categorySel = index
                                }
                            }
                        }
                        // 右枠線（toolbox border-right 1px）
                        Rectangle { anchors.right: parent.right
                                    width: 1; height: parent.height
                                    color: cBorder }
                    }

                    // フライアウト（実ブロック一覧）
                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        BlockCanvas {
                            id: flyCanvas
                            anchors.fill: parent
                            ctrl: editor
                            flyout: true
                        }
                        // フライアウトのマウス処理。ドラッグ中は grab が続く
                        // ので、ws 上への移動・ドロップ・ws 外でのキャンセルも
                        // この MouseArea が全て追う。
                        MouseArea {
                            id: flyMa
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: flyMa.containsMouse
                                ? editor.flyCursor(flyMa.mouseX, flyMa.mouseY,
                                                   flyCanvas.width)
                                : Qt.ArrowCursor
                            onWheel: function(w) {
                                editor.flyWheel(w.angleDelta.y, flyCanvas.height)
                            }
                            onPressed: function(m) {
                                editor.flyMousePress(m.x, m.y, flyCanvas.width)
                            }
                            onPositionChanged: function(m) {
                                if (!pressed) return
                                var p = mapToItem(wsCanvas, m.x, m.y)
                                editor.wsDragMove(p.x, p.y)
                            }
                            onReleased: function(m) {
                                var p = mapToItem(wsCanvas, m.x, m.y)
                                if (p.x >= 0 && p.y >= 0 &&
                                    p.x < wsCanvas.width && p.y < wsCanvas.height)
                                    editor.wsMouseRelease(p.x, p.y)
                                else
                                    editor.flyMouseRelease()
                            }
                        }
                    }
                }

                // Costumes / Sounds タブ: 左にアセットセレクタ。
                // scratch-gui asset-panel: 全パディング = $space 単位。
                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    visible: editor.tab !== 0
                    color: cPanel
                    Column {
                        anchors.fill: parent
                        anchors.margins: uSpace
                        spacing: uSpace
                        Text {
                            text: editor.tab === 1 ? "Costumes" : "Sounds"
                            color: cFgDim
                            font.pixelSize: uFsLbl; font.bold: true
                        }
                        // アセットタイル一覧
                        Flickable {
                            width: parent.width
                            height: parent.height - 56 - newBtn.height
                            contentHeight: assetCol.height
                            clip: true
                            Column {
                                id: assetCol
                                spacing: uSpace
                                Repeater {
                                    model: {
                                        var n = editor.layoutRev
                                        return editor.tab === 1
                                                ? editor.costumeItems()
                                                : editor.soundItems()
                                    }
                                    delegate: Rectangle {
                                        required property var modelData
                                        width: 200; height: 72
                                        radius: uRound
                                        color: (editor.tab === 1
                                                ? modelData.current
                                                : editor.soundSel() === modelData.index)
                                               ? "#E4DEFF" : "white"
                                        border.color: (editor.tab === 1
                                                       ? modelData.current
                                                       : editor.soundSel() === modelData.index)
                                                      ? "#855CD6" : "#D9D9D9"
                                        border.width: (editor.tab === 1
                                                       ? modelData.current
                                                       : editor.soundSel() === modelData.index)
                                                      ? 2 : 1
                                        Image {
                                            visible: editor.tab === 1
                                            x: uSpace; y: uSpace
                                            width: 56; height: 56
                                            source: "image://xyocostume/" +
                                                    editor.selTarget + "_" +
                                                    modelData.index + "/" +
                                                    editor.layoutRev
                                            fillMode: Image.PreserveAspectFit
                                        }
                                        Text {
                                            visible: editor.tab === 2
                                            x: uSpace; y: 24; text: "🔊"
                                            font.pixelSize: 24
                                        }
                                        Text {
                                            x: 72; y: 20
                                            width: 124
                                            text: modelData.name
                                            color: cFg
                                            font.pixelSize: uFsBody
                                            elide: Text.ElideRight
                                        }
                                        Text {
                                            visible: editor.tab === 2
                                            x: 72; y: 38
                                            text: Number(modelData.secs).toFixed(2) + " s"
                                            color: cFgDim
                                            font.pixelSize: uFsLbl
                                        }
                                        MouseArea {
                                            anchors.fill: parent
                                            onClicked: {
                                                if (editor.tab === 1)
                                                    editor.selectCostume(modelData.index)
                                                else
                                                    editor.selectSound(modelData.index)
                                            }
                                        }
                                    }
                                }
                            }
                        }
                        // + ボタン（新規アセット）
                        Rectangle {
                            id: newBtn
                            width: 48; height: 48; radius: 24
                            color: "#4C97FF"
                            anchors.horizontalCenter: parent.horizontalCenter
                            Text {
                                anchors.centerIn: parent
                                text: "+"; color: "white"
                                font.pixelSize: 24; font.bold: true
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: {
                                    if (editor.tab === 1) editor.addCostume()
                                    else editor.addSound()
                                }
                            }
                        }
                    }
                }
            }

            // ---- 中央: ワークスペース ----
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: !root.stageLarge
                BlockCanvas {
                    id: wsCanvas
                    anchors.fill: parent
                    ctrl: editor
                    flyout: false
                }
                MouseArea {
                    id: wsMa
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    // ブロック上=手、フィールド上=I-beam、ドラッグ中=掴み手
                    cursorShape: (wsMa.containsMouse || wsMa.pressed)
                        ? editor.wsCursor(wsMa.mouseX, wsMa.mouseY)
                        : Qt.ArrowCursor
                    onPressed: function(m) {
                        if (m.button === Qt.RightButton) {
                            editor.openWsContextMenu(m.x, m.y)
                            ctxMenu.popup(m.x, m.y)
                            return
                        }
                        editor.wsMousePress(m.x, m.y)
                    }
                    onPositionChanged: function(m) {
                        if (pressed) editor.wsMouseMove(m.x, m.y)
                    }
                    onReleased: function(m) {
                        // ws 外（ツールボックス等）で解放 = 削除ドロップ
                        if (m.x < 0 || m.y < 0 ||
                            m.x >= wsCanvas.width || m.y >= wsCanvas.height)
                            editor.wsDropDelete()
                        else
                            editor.wsMouseRelease(m.x, m.y)
                    }
                    onWheel: function(w) {
                        editor.wsWheel(w.x, w.y, w.angleDelta.y)
                    }
                }
                // ズームボタン（右下）+ 現在倍率
                Column {
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.margins: 12
                    spacing: 6
                    Repeater {
                        model: ["+", "−", "⊙"]
                        delegate: Rectangle {
                            width: 36; height: 36; radius: 18
                            color: zoomMa.containsMouse ? "#EDF1F5" : "#FFFFFF"
                            border.color: cBorder
                            Text {
                                anchors.centerIn: parent
                                text: modelData
                                font.pixelSize: 18; color: cFg
                            }
                            MouseArea {
                                id: zoomMa; anchors.fill: parent
                                hoverEnabled: true
                                onClicked: {
                                    if (index === 0) editor.zoomBy(1.25)
                                    else if (index === 1) editor.zoomBy(0.8)
                                    else editor.zoomReset()
                                }
                            }
                        }
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: {
                            var n = editor.layoutRev
                            return Math.round(editor.zoomLevel() * 100) + "%"
                        }
                        color: cFgDim; font.pixelSize: 10
                    }
                }
                // 保存完了トースト（中央上部、1.4 秒で消える）
                Rectangle {
                    id: saveToast
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.top: parent.top
                    anchors.topMargin: 12
                    width: saveTxt.implicitWidth + 24; height: 30
                    radius: 15
                    color: "#E6253E8C"; z: 30
                    property bool toastOn: false
                    opacity: toastOn ? 1 : 0
                    visible: opacity > 0
                    Behavior on opacity { NumberAnimation { duration: 200 } }
                    Text { id: saveTxt; anchors.centerIn: parent
                           text: "Saved"; color: "white"; font.pixelSize: 12 }
                    Connections {
                        target: editor
                        function onSaved() {
                            saveToast.toastOn = true
                            saveToastTimer.restart()
                        }
                    }
                    Timer {
                        id: saveToastTimer; interval: 1400
                        onTriggered: saveToast.toastOn = false
                    }
                }
                // コンテキストメニュー（scratch-blocks showContextMenu_ 準拠:
                // C++ 側で項目を構築し ctxItems() で受け取る）
                Menu {
                    id: ctxMenu
                    Repeater {
                        model: {
                            var n = editor.layoutRev
                            return editor.ctxItems()
                        }
                        delegate: MenuItem {
                            required property var modelData
                            text: modelData.label
                            enabled: modelData.enabled
                            onTriggered: editor.runCtxItem(
                                index, wsCanvas.width, wsCanvas.height)
                        }
                    }
                }

                // ---- インラインフィールド編集 ----
                Rectangle {
                    id: fieldBox
                    visible: editor.fieldEditActive
                    x: editor.fieldEditRect.x
                    y: editor.fieldEditRect.y
                    width: Math.max(48, editor.fieldEditRect.width)
                    height: Math.max(26, editor.fieldEditRect.height)
                    color: "white"
                    border.color: "#4C97FF"
                    border.width: 2
                    radius: 4
                    z: 10
                    TextInput {
                        id: fieldInput
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        verticalAlignment: Text.AlignVCenter
                        font.pixelSize: Math.max(11, parent.height * 0.45)
                        color: cFg
                        selectByMouse: true
                        clip: true
                        text: editor.fieldEditText
                        onAccepted: editor.fieldEditCommit(text)
                        Keys.onEscapePressed: editor.fieldEditCancel()
                    }
                    onVisibleChanged: {
                        if (visible) {
                            fieldInput.text = editor.fieldEditText
                            fieldInput.forceActiveFocus()
                            fieldInput.selectAll()
                        }
                    }
                }

                // ---- ドロップダウンメニュー（blocklyDropDownDiv 準拠） ----
                Rectangle {
                    id: dropMenu
                    visible: editor.menuOpen
                    x: editor.menuPos.x
                    y: editor.menuPos.y
                    width: menuCol.implicitWidth + 16
                    height: menuCol.implicitHeight + 8
                    color: editor.menuBg
                    border.color: editor.menuBorder
                    border.width: 1
                    radius: 4
                    z: 10
                    Column {
                        id: menuCol
                        x: 8; y: 4
                        Repeater {
                            model: editor.menuItems
                            delegate: Rectangle {
                                width: Math.max(120, itemText.implicitWidth + 34)
                                height: 26
                                radius: 4
                                color: itemMa.containsMouse ? "#33000000"
                                        : "transparent"
                                Row {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    spacing: 6
                                    Text {
                                        text: index === editor.menuChecked ? "✓" : ""
                                        color: "white"
                                        font.pixelSize: 12; font.bold: true
                                        anchors.verticalCenter: parent.verticalCenter
                                        width: 12
                                    }
                                    Text {
                                        id: itemText
                                        text: modelData
                                        color: "white"
                                        font.pixelSize: 12; font.bold: true
                                        anchors.verticalCenter: parent.verticalCenter
                                    }
                                }
                                MouseArea {
                                    id: itemMa
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    onClicked: editor.menuPick(index)
                                }
                            }
                        }
                    }
                }
                // メニュー/編集の外側クリックで閉じる
                MouseArea {
                    anchors.fill: parent
                    z: 9
                    visible: editor.menuOpen || editor.fieldEditActive
                    onPressed: function(m) {
                        if (editor.menuOpen) editor.menuDismiss()
                        if (editor.fieldEditActive)
                            editor.fieldEditCommit(fieldInput.text)
                        m.accepted = true
                    }
                }

                // ---- コメント編集（scratchComment 準拠の黄色吹き出し）----
                Rectangle {
                    id: cmtBox
                    property int rev: editor.layoutRev
                    visible: {
                        var n = rev
                        return editor.commentActive()
                    }
                    anchors.centerIn: parent
                    width: 300
                    height: cmtInput.implicitHeight + 60
                    color: "#FEF49C"
                    border.color: "#BCA903"
                    border.width: 1
                    radius: 4
                    z: 11
                    TextInput {
                        id: cmtInput
                        anchors.fill: parent
                        anchors.margins: 8
                        anchors.bottomMargin: 32
                        wrapMode: TextInput.Wrap
                        font.pixelSize: 12
                        color: "#000000"
                        clip: true
                        onAccepted: editor.commentCommit(text)
                        Keys.onEscapePressed: editor.commentCancel()
                    }
                    Rectangle {
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.margins: 6
                        width: 44; height: 22; radius: 4
                        color: "#4C97FF"
                        Text { anchors.centerIn: parent; text: "OK"
                               color: "white"; font.pixelSize: 11 }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: editor.commentCommit(cmtInput.text)
                        }
                    }
                    onVisibleChanged: {
                        if (visible) {
                            cmtInput.text = editor.commentText()
                            cmtInput.forceActiveFocus()
                            cmtInput.selectAll()
                        }
                    }
                }

                // ---- Costumes / Sounds 詳細エリア ----
                Rectangle {
                    id: assetDetail
                    anchors.fill: parent
                    visible: editor.tab !== 0
                    color: cWsBg
                    z: 5
                    // プレビュー描画は C++ 側の image provider を利用。
                    // costume タブのみ画像、sound は再生ボタン。
                    // layoutRev を参照してモデル変更時に再評価させる
                    property int rev: editor.layoutRev
                    property var items: {
                        var n = rev
                        return editor.tab === 1 ? editor.costumeItems()
                                : editor.soundItems()
                    }
                    // sel が -1（未選択）なら先頭アセットを表示
                    property int sel: {
                        var n = rev
                        var s = editor.tab === 1 ? editor.costumeSel()
                                                 : editor.soundSel()
                        return (s < 0 && items.length > 0) ? 0 : s
                    }
                    property var cur: (sel >= 0 && sel < items.length)
                                      ? items[sel] : null
                    // paint-editor ツール（旧 editor.cpp 同様、選択状態のみ）
                    property int paintTool: 0
                    property real paintZoom: 1.0
                    // tools row（fixed-tools.jsx/mode-tools.jsx 準拠:
                    // 名前 | undo/redo | Group/Ungroup | Forward/Backward/
                    // Front/Back）。サウンドタブでは名前行のみ。
                    Row {
                        anchors.horizontalCenter: parent.horizontalCenter
                        visible: editor.tab === 1
                        spacing: 4
                        // undo/redo（fixed-tools.jsx の先頭相当、機能する）
                        Repeater {
                            model: ["↶", "↷"]
                            delegate: Rectangle {
                                required property var modelData
                                required property int index
                                width: 26; height: 24; radius: 12
                                color: peUrMa.containsMouse
                                       ? "#EDF1F5" : "white"
                                border.color: cBorder
                                Text {
                                    anchors.centerIn: parent
                                    text: modelData
                                    font.pixelSize: 12; color: cFg
                                }
                                MouseArea {
                                    id: peUrMa; anchors.fill: parent
                                    hoverEnabled: true
                                    onClicked: index === 0 ? editor.undo()
                                                           : editor.redo()
                                }
                            }
                        }
                        Repeater {
                            model: ["Group", "Ungroup", "Forward",
                                    "Backward", "Front", "Back"]
                            delegate: Rectangle {
                                required property var modelData
                                required property int index
                                width: index < 2 ? 66 : 60
                                height: 24; radius: 12
                                color: "white"; border.color: cBorder
                                opacity: 0.45   // 旧版同様 disabled 表示
                                Text {
                                    anchors.centerIn: parent
                                    text: modelData
                                    font.pixelSize: 10; color: cFg
                                }
                            }
                        }
                    }
                    Column {
                        anchors.centerIn: parent
                        spacing: 14
                        // プレビュー（コスチューム画像 or 波形）
                        // コスチュームタブは左に mode-selector ツール列
                        Row {
                            anchors.horizontalCenter: parent.horizontalCenter
                            spacing: 8
                            // ツール列（mode-selector: 2 列 wrap、選択=紫）
                            Flow {
                                visible: editor.tab === 1
                                width: 76; spacing: 3
                                Repeater {
                                    model: [
                                        { i: "◱", n: "Select" },
                                        { i: "◉", n: "Reshape" },
                                        { i: "✎", n: "Brush" },
                                        { i: "◌", n: "Eraser" },
                                        { i: "▩", n: "Fill" },
                                        { i: "T",  n: "Text" },
                                        { i: "―", n: "Line" },
                                        { i: "◯", n: "Oval" },
                                        { i: "▭", n: "Rect" }
                                    ]
                                    delegate: Rectangle {
                                        required property var modelData
                                        required property int index
                                        width: 36; height: 36; radius: 4
                                        color: assetDetail.paintTool === index
                                               ? "#CDDCF7" : "white"
                                        border.color: assetDetail.paintTool
                                                      === index
                                                      ? "#4C97FF" : cBorder
                                        Text {
                                            anchors.centerIn: parent
                                            text: modelData.i
                                            font.pixelSize: 14
                                            color: assetDetail.paintTool
                                                   === index
                                                   ? "#4C97FF" : cFgDim
                                        }
                                        MouseArea {
                                            anchors.fill: parent
                                            onClicked:
                                                assetDetail.paintTool = index
                                        }
                                    }
                                }
                            }
                            Rectangle {
                                width: 320; height: 240; radius: 8
                                color: "white"; border.color: cBorder
                                clip: true
                                Image {
                                visible: editor.tab === 1
                                anchors.fill: parent
                                anchors.margins: 10
                                scale: assetDetail.paintZoom
                                transformOrigin: Item.Center
                                source: assetDetail.cur
                                        ? "image://xyocostume/" +
                                          editor.selTarget + "_" +
                                          assetDetail.cur.index + "/" +
                                          editor.layoutRev
                                        : ""
                                fillMode: Image.PreserveAspectFit
                            }
                            // キャンバス右下の zoom グループ（−/⌂/+）
                            Row {
                                visible: editor.tab === 1
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.margins: 6
                                spacing: 2
                                Repeater {
                                    model: ["−", "⌂", "+"]
                                    delegate: Rectangle {
                                        required property var modelData
                                        required property int index
                                        width: 26; height: 26; radius: 4
                                        color: zoomMa.containsMouse
                                               ? "#EDF1F5" : "white"
                                        border.color: cBorder
                                        Text {
                                            anchors.centerIn: parent
                                            text: modelData
                                            font.pixelSize: 12; color: cFg
                                        }
                                        MouseArea {
                                            id: zoomMa
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            onClicked: {
                                                if (index === 0)
                                                    assetDetail.paintZoom =
                                                        Math.max(0.25,
                                                            assetDetail.paintZoom / 1.25)
                                                else if (index === 1)
                                                    assetDetail.paintZoom = 1
                                                else
                                                    assetDetail.paintZoom =
                                                        Math.min(8,
                                                            assetDetail.paintZoom * 1.25)
                                            }
                                        }
                                    }
                                }
                            }
                            // 波形（sound-editor.jsx wavEnvelope 準拠:
                            // 120 バケット包絡、容器 hsla(300,53%,60%,.15)）
                            Rectangle {
                                visible: editor.tab === 2
                                anchors.fill: parent
                                anchors.margins: 10
                                color: "#26E9EEF2"   // hsla(300,53%,60%,.15)
                                radius: 4
                                Canvas {
                                    id: waveCanvas
                                    anchors.fill: parent
                                    anchors.margins: 4
                                    Component.onCompleted: requestPaint()
                                    onWidthChanged: requestPaint()
                                    onHeightChanged: requestPaint()
                                    Connections {
                                        target: assetDetail
                                        function onSelChanged() {
                                            waveCanvas.requestPaint()
                                        }
                                        function onCurChanged() {
                                            waveCanvas.requestPaint()
                                        }
                                    }
                                    onPaint: {
                                        var ctx = getContext("2d")
                                        ctx.reset()
                                        if (editor.tab !== 2 ||
                                            !assetDetail.cur) return
                                        var env = editor.soundEnvelope(
                                            assetDetail.sel)
                                        var n = env.length
                                        if (n === 0) {
                                            ctx.fillStyle = "#8691A7"
                                            ctx.font = "11px sans-serif"
                                            ctx.fillText(
                                                "(no waveform)", 8, 20)
                                            return
                                        }
                                        var w = width, h = height
                                        var mid = h / 2
                                        ctx.fillStyle = "#9966FF"
                                        for (var i = 0; i < n; ++i) {
                                            var x = i * w / n
                                            var bw = Math.max(1, w / n - 0.5)
                                            var bh = Math.max(1,
                                                              env[i] * h * 0.95)
                                            ctx.fillRect(x, mid - bh / 2,
                                                         bw, bh)
                                        }
                                    }
                                }
                                // 再生ボタン（波形の左下に重ねる）
                                Rectangle {
                                    x: 8; y: 8
                                    width: 40; height: 40; radius: 20
                                    color: playMa.containsMouse
                                           ? "#3D8534" : cGreen
                                    border.color: "white"
                                    border.width: 3
                                    Text {
                                        anchors.centerIn: parent
                                        text: "▶"; color: "white"
                                        font.pixelSize: 16
                                    }
                                    MouseArea {
                                        id: playMa; anchors.fill: parent
                                        hoverEnabled: true
                                        onClicked: editor.playSound(
                                            assetDetail.sel)
                                    }
                                }
                            }
                            }   // preview Rectangle
                        }       // ツール列+プレビュー Row
                        // 名前 + 操作ボタン
                        Row {
                            anchors.horizontalCenter: parent.horizontalCenter
                            spacing: 8
                            TextField {
                                id: assetName
                                width: 220
                                text: assetDetail.cur ? assetDetail.cur.name : ""
                                font.pixelSize: 13
                                selectByMouse: true
                                onAccepted: {
                                    if (!assetDetail.cur) return
                                    if (editor.tab === 1)
                                        editor.renameCostume(assetDetail.sel, text)
                                    else
                                        editor.renameSound(assetDetail.sel, text)
                                }
                            }
                            Rectangle {
                                width: 84; height: 30; radius: 15
                                color: dupMa.containsMouse ? "#EDF1F5" : "white"
                                border.color: cBorder
                                Text { anchors.centerIn: parent
                                       text: "Duplicate"
                                       font.pixelSize: 11; color: cFg }
                                MouseArea {
                                    id: dupMa; anchors.fill: parent
                                    hoverEnabled: true
                                    onClicked: {
                                        if (!assetDetail.cur) return
                                        if (editor.tab === 1)
                                            editor.duplicateCostume(assetDetail.sel)
                                        else
                                            editor.duplicateSound(assetDetail.sel)
                                    }
                                }
                            }
                            Rectangle {
                                width: 70; height: 30; radius: 15
                                color: delMa.containsMouse ? "#FFF0EB" : "white"
                                border.color: "#FF8C1A"
                                Text { anchors.centerIn: parent
                                       text: "Delete"
                                       font.pixelSize: 11; color: "#FF8C1A" }
                                MouseArea {
                                    id: delMa; anchors.fill: parent
                                    hoverEnabled: true
                                    onClicked: {
                                        if (!assetDetail.cur) return
                                        if (editor.tab === 1)
                                            editor.deleteCostume(assetDetail.sel)
                                        else
                                            editor.deleteSound(assetDetail.sel)
                                    }
                                }
                            }
                        }
                        // サウンドエフェクト行（sound-editor.jsx row3 相当）
                        Flow {
                            visible: editor.tab === 2
                            width: Math.min(parent.width - 40, 560)
                            anchors.horizontalCenter: parent.horizontalCenter
                            spacing: 6
                            Repeater {
                                model: [
                                    { t: "Faster",   f: "faster" },
                                    { t: "Slower",   f: "slower" },
                                    { t: "Louder",   f: "louder" },
                                    { t: "Softer",   f: "softer" },
                                    { t: "Mute",     f: "mute" },
                                    { t: "Fade In",  f: "fadein" },
                                    { t: "Fade Out", f: "fadeout" },
                                    { t: "Reverse",  f: "reverse" },
                                    { t: "Robot",    f: "robot" }
                                ]
                                delegate: Rectangle {
                                    required property var modelData
                                    property bool hov: fxMa.containsMouse
                                    width: 76; height: 26; radius: 13
                                    color: hov ? "#EDF1F5" : "white"
                                    border.color: cBorder
                                    Text {
                                        anchors.centerIn: parent
                                        text: modelData.t
                                        font.pixelSize: 10; color: cFg
                                    }
                                    MouseArea {
                                        id: fxMa; anchors.fill: parent
                                        hoverEnabled: true
                                        onClicked: {
                                            if (!assetDetail.cur) return
                                            editor.soundEffect(
                                                assetDetail.sel,
                                                modelData.f)
                                        }
                                    }
                                }
                            }
                        }
                        // Convert to Bitmap（paint-editor のボタン相当）
                        Rectangle {
                            visible: editor.tab === 1 && assetDetail.cur
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 150; height: 30; radius: 15
                            color: ctbMa.containsMouse ? "#EDF1F5" : "white"
                            border.color: cBorder
                            Text {
                                anchors.centerIn: parent
                                text: "Convert to Bitmap"
                                font.pixelSize: 11; color: cFg
                            }
                            MouseArea {
                                id: ctbMa; anchors.fill: parent
                                hoverEnabled: true
                                onClicked: {
                                    if (!assetDetail.cur) return
                                    editor.convertCostumeToBitmap(
                                        assetDetail.sel)
                                }
                            }
                        }
                    }
                    // キー入力を ws のキーハンドラから遮断
                    MouseArea { anchors.fill: parent }
                }
            }

            // ---- 右列: 緑旗/停止 + ステージ + スプライト ----
            // stage-and-target-wrapper: 左右 $space の余白、横幅はステージ
            // 幅 + 2*(8+1)。small=408+18=426px、large= フル幅。
            ColumnLayout {
                Layout.preferredWidth: root.stageLarge ? -1 : 426
                Layout.maximumWidth: root.stageLarge
                                     ? Number.POSITIVE_INFINITY : 426
                Layout.fillWidth: root.stageLarge
                Layout.fillHeight: true
                spacing: 0

                // ステージメニュー（stage-menu-height 44px、上下 $space 分の
                // 高さを含む → 内側行は 28px 基準）
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: uTabH
                    color: cPanel
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: uSpace
                        anchors.rightMargin: uSpace
                        spacing: uSpace
                        // 緑旗（scratch-gui green-flag.css: 白地+枠、
                        // 中に緑の三角アイコン）
                        Rectangle {
                            width: uFlag; height: uFlag; radius: uRadius
                            color: flagMa.containsMouse ? "#F0F4FA" : "white"
                            border.color: cBorder
                            Text {
                                anchors.centerIn: parent
                                text: "▶"; color: cGreen; font.pixelSize: 15
                            }
                            MouseArea {
                                id: flagMa; anchors.fill: parent
                                hoverEnabled: true
                                onClicked: editor.greenFlag()
                            }
                        }
                        // 停止（stop-all.css: 白地+枠、赤い四角アイコン）
                        Rectangle {
                            width: uFlag; height: uFlag; radius: uRadius
                            color: stopMa.containsMouse ? "#F0F4FA" : "white"
                            border.color: cBorder
                            Rectangle {
                                anchors.centerIn: parent
                                width: 13; height: 13; radius: 2
                                color: cStop
                            }
                            MouseArea {
                                id: stopMa; anchors.fill: parent
                                hoverEnabled: true
                                onClicked: editor.stopAll()
                            }
                        }
                        Item { Layout.fillWidth: true }
                        // ステージサイズ切替（stage-button = 2rem+2px = 34px、
                        // form-radius 4px、間隔 0.25rem = 4px）
                        Rectangle {
                            width: uBtn * 2; height: uBtn; radius: uRadius
                            color: "white"; border.color: cBorder
                            Row {
                                anchors.fill: parent
                                Rectangle {   // small stage
                                    width: uBtn; height: uBtn
                                    radius: uRadius
                                    color: !root.stageLarge
                                           ? "#CDDCF7" : "white"
                                    Text {
                                        anchors.centerIn: parent
                                        text: "▫"
                                        font.pixelSize: 15
                                        color: root.stageLarge
                                               ? "#8691A7" : "#4C97FF"
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: root.setStageMode(0)
                                    }
                                }
                                Rectangle { width: 1; height: uBtn
                                            color: cBorder }
                                Rectangle {   // large stage
                                    width: uBtn - 1; height: uBtn
                                    radius: uRadius
                                    color: root.stageLarge
                                           ? "#CDDCF7" : "white"
                                    Text {
                                        anchors.centerIn: parent
                                        text: "▢"
                                        font.pixelSize: 15
                                        color: root.stageLarge
                                               ? "#4C97FF" : "#8691A7"
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: root.setStageMode(1)
                                    }
                                }
                            }
                        }
                        // フルスクリーン（34px、4px 間隔）
                        Rectangle {
                            width: uBtn; height: uBtn; radius: uRadius
                            color: fullMa.containsMouse ? "#F0F4FA" : "white"
                            border.color: cBorder
                            Text {
                                anchors.centerIn: parent
                                text: "⛶"; font.pixelSize: 16; color: cFg
                            }
                            MouseArea {
                                id: fullMa; anchors.fill: parent
                                hoverEnabled: true
                                onClicked: root.setStageMode(2)
                            }
                        }
                    }
                    Rectangle { anchors.bottom: parent.bottom
                                width: parent.width; height: 1
                                color: cBorder }
                }

                // ステージ（4:3、左右 $space マージン + 1px 境界。
                // stage-standard: radius 無し・細枠。視認のため 4px は残す）
                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: width * 0.75
                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: uSpace
                        radius: uRadius
                        color: "white"
                        border.color: cBorder
                        clip: true
                        StageItem {
                            id: stageItem
                            anchors.fill: parent
                            ctrl: editor
                            onWidthChanged: editor.setStageDisplay(width, height)
                            onHeightChanged: editor.setStageDisplay(width, height)
                            Component.onCompleted: editor.setStageDisplay(width, height)
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        anchors.margins: uSpace
                        hoverEnabled: true
                        onPressed: function(m) {
                            var p = mapToItem(stageItem, m.x, m.y)
                            editor.stageMouseDown(p.x, p.y)
                        }
                        onPositionChanged: function(m) {
                            var p = mapToItem(stageItem, m.x, m.y)
                            editor.stageMouseMove(p.x, p.y)
                        }
                        onReleased: function(m) {
                            var p = mapToItem(stageItem, m.x, m.y)
                            editor.stageMouseUp(p.x, p.y)
                        }
                    }
                }

                // スプライト情報パネル（$sprite-info-height = 6rem = 96px、
                // 内部パディング 0.75rem = 12px）
                Rectangle {
                    id: spInfoPanel
                    Layout.fillWidth: true
                    Layout.preferredHeight: (root.stageLarge || root.stageFull)
                                            ? uTabH : uSprInfo
                    color: cPanel
                    Rectangle { anchors.top: parent.top
                                width: parent.width; height: 1
                                color: cBorder }
                    property bool isStage: editor.selTarget === 0
                    // sprite-info: パディング 0.75rem=12px、入力高 1.85rem≈30px
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: uSpace
                        RowLayout {
                            spacing: uSpace
                            Text {
                                text: "Sprite"
                                color: cFg
                                font.pixelSize: uFsLbl; font.bold: true
                            }
                            Rectangle {
                                Layout.preferredWidth: 128
                                Layout.preferredHeight: 30
                                radius: 15
                                color: "white"; border.color: cBorder
                                TextInput {
                                    id: spNameInput
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    verticalAlignment: TextInput.AlignVCenter
                                    font.pixelSize: uFsBody; color: cFg
                                    text: editor.spriteInfo.length > 0
                                          ? editor.spriteInfo[0] : ""
                                    enabled: !spInfoPanel.isStage
                                    onAccepted: editor.setSpriteName(text)
                                    onActiveFocusChanged:
                                        if (!activeFocus)
                                            editor.setSpriteName(text)
                                }
                            }
                            Item { Layout.fillWidth: true }
                            // x / y 入力
                            RowLayout {
                                spacing: 4
                                visible: editor.spriteInfo.length > 2
                                Text { text: "x"; color: cFg
                                       font.pixelSize: uFsLbl
                                       font.bold: true }
                                Rectangle {
                                    Layout.preferredWidth: 52
                                    Layout.preferredHeight: 30; radius: 15
                                    color: "white"; border.color: cBorder
                                    TextInput {
                                        anchors.fill: parent
                                        horizontalAlignment: TextInput.AlignHCenter
                                        verticalAlignment: TextInput.AlignVCenter
                                        font.pixelSize: uFsLbl; color: cFg
                                        validator: DoubleValidator {}
                                        text: Math.round(
                                                  (editor.spriteInfo[1] || 0))
                                        onAccepted: editor.setSpriteX(
                                                        parseFloat(text))
                                        onActiveFocusChanged:
                                            if (!activeFocus)
                                                editor.setSpriteX(
                                                    parseFloat(text))
                                    }
                                }
                                Text { text: "y"; color: cFg
                                       font.pixelSize: uFsLbl
                                       font.bold: true }
                                Rectangle {
                                    Layout.preferredWidth: 52
                                    Layout.preferredHeight: 30; radius: 15
                                    color: "white"; border.color: cBorder
                                    TextInput {
                                        anchors.fill: parent
                                        horizontalAlignment: TextInput.AlignHCenter
                                        verticalAlignment: TextInput.AlignVCenter
                                        font.pixelSize: uFsLbl; color: cFg
                                        validator: DoubleValidator {}
                                        text: Math.round(
                                                  (editor.spriteInfo[2] || 0))
                                        onAccepted: editor.setSpriteY(
                                                        parseFloat(text))
                                        onActiveFocusChanged:
                                            if (!activeFocus)
                                                editor.setSpriteY(
                                                    parseFloat(text))
                                    }
                                }
                            }
                        }
                        // 行2: Show トグル + Size + Direction（stage は非表示、
                        // small stage 時も sprite-info.jsx small 分岐で非表示）
                        RowLayout {
                            spacing: uSpace
                            visible: editor.spriteInfo.length > 2
                                     && !root.stageLarge
                                     && !root.stageFull
                            Text { text: "Show"; color: cFgDim
                                   font.pixelSize: uFsLbl }
                            // 連結トグル（stage-button 34px 準拠）
                            Rectangle {
                                Layout.preferredWidth: uBtn * 2
                                Layout.preferredHeight: uBtn
                                radius: uRadius; color: "white"
                                border.color: cBorder
                                Row {
                                    anchors.fill: parent
                                    Rectangle {   // Show（左）
                                        width: uBtn; height: uBtn
                                        radius: uRadius
                                        color: editor.spriteInfo[5]
                                               ? "#CDDCF7" : "white"
                                        Text { anchors.centerIn: parent
                                               text: "👁"; font.pixelSize: 12 }
                                        MouseArea {
                                            anchors.fill: parent
                                            onClicked:
                                                editor.setSpriteVisible(true)
                                        }
                                    }
                                    Rectangle { width: 1; height: uBtn
                                                color: cBorder }
                                    Rectangle {   // Hide（右）
                                        width: uBtn - 1; height: uBtn
                                        radius: uRadius
                                        color: !editor.spriteInfo[5]
                                               ? "#CDDCF7" : "white"
                                        Text { anchors.centerIn: parent
                                               text: "👁"
                                               color: "#999"
                                               font.pixelSize: 12 }
                                        MouseArea {
                                            anchors.fill: parent
                                            onClicked:
                                                editor.setSpriteVisible(false)
                                        }
                                    }
                                }
                            }
                            Item { Layout.fillWidth: true }
                            Text { text: "Size"; color: cFgDim
                                   font.pixelSize: uFsLbl }
                            Rectangle {
                                Layout.preferredWidth: 52
                                Layout.preferredHeight: 30; radius: 15
                                color: "white"; border.color: cBorder
                                TextInput {
                                    anchors.fill: parent
                                    horizontalAlignment: TextInput.AlignHCenter
                                    verticalAlignment: TextInput.AlignVCenter
                                    font.pixelSize: uFsLbl; color: cFg
                                    validator: DoubleValidator {}
                                    text: Math.round(editor.spriteInfo[3] || 0)
                                    onAccepted: editor.setSpriteSize(
                                                    parseFloat(text))
                                    onActiveFocusChanged:
                                        if (!activeFocus)
                                            editor.setSpriteSize(
                                                parseFloat(text))
                                }
                            }
                            Text { text: "Direction"; color: cFgDim
                                   font.pixelSize: uFsLbl }
                            Rectangle {
                                id: dirInput
                                Layout.preferredWidth: 52
                                Layout.preferredHeight: 30; radius: 15
                                color: "white"; border.color: cBorder
                                TextInput {
                                    id: dirText
                                    anchors.fill: parent
                                    horizontalAlignment: TextInput.AlignHCenter
                                    verticalAlignment: TextInput.AlignVCenter
                                    font.pixelSize: uFsLbl; color: cFg
                                    validator: DoubleValidator {}
                                    text: Math.round(editor.spriteInfo[4] || 0)
                                    onAccepted: editor.setSpriteDirection(
                                                    parseFloat(text))
                                    onActiveFocusChanged:
                                        if (!activeFocus)
                                            editor.setSpriteDirection(
                                                parseFloat(text))
                                }
                                // クリックで DirectionPicker
                                MouseArea {
                                    anchors.fill: parent
                                    propagateComposedEvents: true
                                    onClicked: function(m) {
                                        dirPicker.popup(dirInput,
                                                        dirInput.width + 4, 0)
                                        m.accepted = true
                                    }
                                }
                                // DirectionPicker 準拠: 方向ダイヤル +
                                // 回転スタイル3ボタン
                                Popup {
                                    id: dirPicker
                                    width: 190; height: 190
                                    padding: uSpace
                                    onOpened: dirDial.reqUpdate()
                                    background: Rectangle {
                                        color: "white"
                                        border.color: "#DDDDDD"
                                        radius: 4
                                    }
                                    contentItem: Item {
                                        // 中央ダイヤル（方向へ回転する矢印）
                                        Canvas {
                                            id: dirDial
                                            anchors.centerIn: parent
                                            width: 150; height: 150
                                            signal reqUpdate()
                                            onReqUpdate: requestPaint()
                                            onPaint: {
                                                var ctx = getContext("2d")
                                                ctx.reset()
                                                var cx = 75, cy = 75, r = 66
                                                ctx.fillStyle = "#F5F7FA"
                                                ctx.beginPath()
                                                ctx.arc(cx, cy, r, 0,
                                                        Math.PI * 2)
                                                ctx.fill()
                                                ctx.strokeStyle = "#D5D9E2"
                                                ctx.lineWidth = 1
                                                ctx.stroke()
                                                var d = editor.spriteInfo[4] || 0
                                                var a = (d - 90) * Math.PI / 180
                                                var len = 52
                                                ctx.strokeStyle = "#4C97FF"
                                                ctx.lineWidth = 3
                                                ctx.beginPath()
                                                ctx.moveTo(cx, cy)
                                                ctx.lineTo(
                                                    cx + Math.cos(a) * len,
                                                    cy + Math.sin(a) * len)
                                                ctx.stroke()
                                                ctx.fillStyle = "#4C97FF"
                                                ctx.beginPath()
                                                ctx.arc(cx, cy, 4, 0,
                                                        Math.PI * 2)
                                                ctx.fill()
                                            }
                                            MouseArea {
                                                anchors.fill: parent
                                                function set(m) {
                                                    var dx = m.x - 75
                                                    var dy = m.y - 75
                                                    var d = Math.atan2(dy, dx)
                                                            * 180 / Math.PI + 90
                                                    d = Math.round(d)
                                                    if (d > 180) d -= 360
                                                    editor.setSpriteDirection(d)
                                                    dirDial.requestPaint()
                                                }
                                                onPressed: set
                                                onPositionChanged: set
                                            }
                                        }
                                        // 回転スタイル 3 ボタン（左列、上から）
                                        Column {
                                            x: 0; y: 0; spacing: 4
                                            Repeater {
                                                model: [
                                                    { t: "↻", s: "all around" },
                                                    { t: "↔", s: "left-right" },
                                                    { t: "•", s: "don't rotate" }
                                                ]
                                                delegate: Rectangle {
                                                    required property var modelData
                                                    property int rev:
                                                        editor.layoutRev
                                                    property bool sel: {
                                                        var n = rev
                                                        return editor.spriteRotStyle()
                                                               === modelData.s
                                                    }
                                                    width: 22; height: 22
                                                    radius: 11
                                                    color: sel ? "#CDDCF7"
                                                               : "white"
                                                    border.color: "#4C97FF"
                                                    Text {
                                                        anchors.centerIn: parent
                                                        text: modelData.t
                                                        font.pixelSize: 12
                                                        color: "#4C97FF"
                                                    }
                                                    MouseArea {
                                                        anchors.fill: parent
                                                        onClicked: {
                                                            editor.setSpriteRotStyle(
                                                                modelData.s)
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
                }

                // スプライトセレクタ
                Rectangle {
                    id: sprPanel
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    color: cBody
                    Flow {
                        id: sprFlow
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 8
                        Repeater {
                            model: editor.spriteNames.length
                            delegate: Rectangle {
                                id: tile
                                required property int index
                                // タイル 88x100（5 列相当の目安）、
                                // 角丸 $space = 8px、名ラベル 0.625rem
                                width: 88; height: 100
                                radius: uRound
                                // ドラッグ中は半透明（旧 editor の sdr_ ghost 準拠）
                                opacity: tileMa.dragging ? 0.4 : 1.0
                                color: editor.selTarget === index ? cPanel : "#F5F7FA"
                                border.color: editor.selTarget === index
                                              ? cMenu : cBorder
                                border.width: editor.selTarget === index ? 2 : 1
                                Rectangle {   // コスチュームサムネイル
                                    width: 56; height: 48; radius: uRadius
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    y: uSpace
                                    color: index === 0 ? "#D9E3F2" : "#FFFFFF"
                                    border.color: cBorder
                                    clip: true
                                    Image {
                                        anchors.fill: parent
                                        anchors.margins: 3
                                        fillMode: Image.PreserveAspectFit
                                        source: "image://xyocostume/" + index
                                                + "/" + editor.layoutRev
                                        asynchronous: true
                                    }
                                }
                                Text {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    y: 60
                                    width: parent.width - uSpace
                                    horizontalAlignment: Text.AlignHCenter
                                    elide: Text.ElideRight
                                    text: editor.spriteNames[index] || ""
                                    font.pixelSize: uFsLbl; color: cFg
                                }
                                // 削除バッジ（ステージ以外・選択時）
                                Rectangle {
                                    visible: index !== 0 && editor.selTarget === index
                                    width: 20; height: 20; radius: 10
                                    x: parent.width - 14; y: -6
                                    color: cStop
                                    Text { anchors.centerIn: parent; text: "×"
                                           color: "white"; font.pixelSize: 12 }
                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: editor.deleteSprite(index)
                                    }
                                }
                                MouseArea {
                                    id: tileMa
                                    anchors.fill: parent
                                    z: -1
                                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                                    property bool dragging: false
                                    property real sx: 0
                                    property real sy: 0
                                    onPressed: function(m) {
                                        if (m.button === Qt.RightButton) {
                                            if (index !== 0) {
                                                sprCtxMenu.tileIndex = index
                                                sprCtxMenu.popup(
                                                    m.x, m.y)
                                            }
                                            return
                                        }
                                        sx = m.x; sy = m.y; dragging = false
                                        sprDragItem.tileIndex = index
                                    }
                                    onPositionChanged: function(m) {
                                        if (!pressed) return
                                        if (!dragging &&
                                            Math.abs(m.x - sx) +
                                            Math.abs(m.y - sy) < 6) return
                                        if (index === 0) return  // Stage は動かせない
                                        dragging = true
                                        var gp = tile.mapToItem(sprPanel,
                                                                m.x, m.y)
                                        sprDragItem.x = gp.x - 44
                                        sprDragItem.y = gp.y - 50
                                        sprDragItem.visible = true
                                        sprDragItem.ins =
                                            sprInsertIndex(gp.x, gp.y)
                                        sprInsLine.x =
                                            sprInsLineX(sprDragItem.ins) - 1
                                        sprInsLine.y =
                                            sprInsLineY(sprDragItem.ins)
                                        sprInsLine.visible = true
                                    }
                                    onReleased: function(m) {
                                        if (dragging) {
                                            editor.spriteReorder(
                                                index, sprDragItem.ins)
                                        }
                                        dragging = false
                                        sprDragItem.visible = false
                                        sprInsLine.visible = false
                                    }
                                    onClicked: function(m) {
                                        if (m.button === Qt.LeftButton)
                                            editor.selTarget = index
                                    }
                                    // 挿入位置計算（旧 spriteInsertIndex 準拠:
                                    // グリッド、行の先頭〜末尾を半分で区切る。
                                    // mx,my は sprPanel 座標（margin 10 込み））
                                    function sprInsertIndex(mx, my) {
                                        var n = editor.spriteNames.length - 1
                                        if (n <= 0) return 0
                                        var tw = 88, th = 100, gap = 8
                                        var cols = Math.max(1,
                                            Math.floor(
                                                (sprFlow.width - 20) / (tw + gap)))
                                        var relY = my - 10, relX = mx - 10
                                        var row = Math.max(0, Math.min(
                                            Math.floor(
                                                (relY + th / 2) / (th + gap)),
                                            Math.floor((n - 1) / cols) + 1))
                                        var first = row * cols
                                        var last = Math.min(n, first + cols)
                                        if (first >= n) return n
                                        var ins = first
                                        for (var i = first; i < last; ++i) {
                                            var cx = (i % cols) * (tw + gap) + tw / 2
                                            if (relX < cx) { ins = i; break }
                                            ins = i + 1
                                        }
                                        return Math.max(0, Math.min(ins, n))
                                    }
                                    function sprInsLineX(ins) {
                                        var tw = 88, gap = 8
                                        var cols = Math.max(1,
                                            Math.floor(
                                                (sprFlow.width - 20) / (tw + gap)))
                                        return 10 + (ins % cols) * (tw + gap) - gap / 2
                                    }
                                    function sprInsLineY(ins) {
                                        var th = 100, gap = 8
                                        var cols = Math.max(1,
                                            Math.floor(
                                                (sprFlow.width - 20) / (88 + gap)))
                                        return 10 + Math.floor(ins / cols) * (th + gap)
                                    }
                                }
                            }
                        }
                    }
                    // 挿入位置インジケータ（2px 紫線、旧 sdr_ 準拠）
                    Rectangle {
                        id: sprInsLine
                        visible: false
                        width: 2; height: 100
                        color: "#855CD6"
                        z: 5
                    }
                    // ドラッグゴースト
                    Rectangle {
                        id: sprDragItem
                        visible: false
                        property int tileIndex: -1
                        property int ins: 0
                        width: 88; height: 100; radius: uRound
                        color: "white"; border.color: cMenu; border.width: 2
                        opacity: 0.75
                        z: 6
                        Image {
                            width: 48; height: 40
                            anchors.horizontalCenter: parent.horizontalCenter
                            y: 8
                            fillMode: Image.PreserveAspectFit
                            source: sprDragItem.tileIndex >= 0
                                    ? "image://xyocostume/" +
                                      sprDragItem.tileIndex + "/" +
                                      editor.layoutRev : ""
                        }
                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            y: 54
                            width: parent.width - 8
                            horizontalAlignment: Text.AlignHCenter
                            elide: Text.ElideRight
                            text: sprDragItem.tileIndex >= 0
                                  ? editor.spriteNames[sprDragItem.tileIndex] : ""
                            font.pixelSize: 11; color: cFg
                        }
                    }
                    // スプライト右クリックメニュー
                    // （context-menu.css 準拠: duplicate / export / delete）
                    Menu {
                        id: sprCtxMenu
                        property int tileIndex: -1
                        MenuItem {
                            text: "duplicate"
                            onTriggered: editor.duplicateSprite(sprCtxMenu.tileIndex)
                        }
                        MenuItem {
                            text: "export"
                            onTriggered: editor.exportSprite(sprCtxMenu.tileIndex)
                        }
                        MenuItem {
                            text: "delete"
                            onTriggered: editor.deleteSprite(sprCtxMenu.tileIndex)
                        }
                    }
                    // Add Sprite ボタン（ActionMenu 44px 青丸 +
                    // topMenu which 3 準拠の Choose/Paint/Surprise/Upload）
                    Rectangle {
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.margins: 8
                        width: 44; height: 44; radius: 22
                        color: addSprMa.containsMouse ? "#3E7BD8" : "#4C97FF"
                        Text { anchors.centerIn: parent; text: "＋"
                               color: "white"; font.pixelSize: 22 }
                        MouseArea {
                            id: addSprMa; anchors.fill: parent
                            hoverEnabled: true
                            onClicked: addSprMenu.popup(
                                -addSprMenu.width + width, -addSprMenu.height)
                        }
                        Menu {
                            id: addSprMenu
                            MenuItem { text: "Choose a Sprite"
                                       onTriggered: editor.addSprite() }
                            MenuItem { text: "Paint"
                                       onTriggered: editor.addSprite() }
                            MenuItem { text: "Surprise"
                                       onTriggered: editor.addSprite() }
                            MenuItem { text: "Upload"
                                       onTriggered: editor.addSprite() }
                        }
                    }
                }
            }
        }

        // ---- バックパックバー ----
        Rectangle {
            id: bpBar
            Layout.fillWidth: true
            property int rev: editor.layoutRev
            property bool open: {
                var n = rev
                return editor.backpackOpen()
            }
            Layout.preferredHeight: open ? 136 : 32
            color: cPanel
            border.color: cBorder
            border.width: 1
            // ヘッダー（クリックで開閉）
            Rectangle {
                anchors.top: parent.top
                width: parent.width; height: 32
                color: "transparent"
                Text {
                    anchors.centerIn: parent
                    text: "Backpack"
                    color: cFg; font.pixelSize: uFsBody; font.bold: true
                }
                MouseArea {
                    anchors.fill: parent
                    onClicked: editor.toggleBackpack()
                }
            }
            // 項目一覧
            Flickable {
                visible: bpBar.open
                anchors.top: parent.top
                anchors.topMargin: 36
                anchors.bottom: parent.bottom
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.margins: uSpace
                contentWidth: bpRow.width
                clip: true
                Row {
                    id: bpRow
                    spacing: 8
                    Text {
                        property int rev: bpBar.rev
                        visible: { var n = rev; return editor.backpackCount() === 0 }
                        text: "Backpack is empty"
                        color: cFgDim; font.pixelSize: 13
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Repeater {
                        model: {
                            var n = bpBar.rev
                            return editor.backpackItems()
                        }
                        delegate: Rectangle {
                            required property var modelData
                            required property int index
                            width: 96; height: 84
                            radius: 4
                            color: bpItemMa.containsMouse ? "#EDF1F5" : "#F9F9F9"
                            border.color: cBorder
                            Text {
                                anchors.centerIn: parent
                                width: 88
                                text: modelData.label
                                color: cFg; font.pixelSize: 10
                                horizontalAlignment: Text.AlignHCenter
                                elide: Text.ElideRight
                                maximumLineCount: 3
                                wrapMode: Text.WordWrap
                            }
                            MouseArea {
                                id: bpItemMa
                                anchors.fill: parent
                                hoverEnabled: true
                                onClicked: editor.backpackPasteAt(
                                    index, wsCanvas.width, wsCanvas.height)
                            }
                        }
                    }
                }
            }
        }
    }

    // ---- フルスクリーンステージ（stage-wrapper.css 準拠:
    // $ui-white 背景・4:3 中央配置。Esc で復帰）----
    Rectangle {
        id: fullStage
        visible: root.stageFull
        anchors.fill: parent
        color: "white"
        z: 100
        focus: visible
        Keys.onEscapePressed: root.setStageMode(0)
        Item {
            anchors.centerIn: parent
            width: Math.min(parent.width, parent.height * 4 / 3)
            height: width * 0.75
            StageItem {
                anchors.fill: parent
                ctrl: editor
                onWidthChanged: editor.setStageDisplay(width, height)
                onHeightChanged: editor.setStageDisplay(width, height)
            }
            // ステージ入力（既存 stageItem と同じ合成 SDL_Event 経路）
            MouseArea {
                anchors.fill: parent
                onPressed: function(m) {
                    var p = mapToItem(parent.children[0], m.x, m.y)
                    editor.stageMouseDown(p.x, p.y)
                }
                onPositionChanged: function(m) {
                    var p = mapToItem(parent.children[0], m.x, m.y)
                    editor.stageMouseMove(p.x, p.y)
                }
                onReleased: function(m) {
                    var p = mapToItem(parent.children[0], m.x, m.y)
                    editor.stageMouseUp(p.x, p.y)
                }
            }
        }
        // 復帰ボタン（右上）
        Rectangle {
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.margins: 12
            width: 34; height: 34; radius: 4
            color: shrinkMa.containsMouse ? "#F0F4FA" : "white"
            border.color: cBorder
            Text { anchors.centerIn: parent; text: "⛶"
                   font.pixelSize: 16; color: cFg }
            MouseArea {
                id: shrinkMa; anchors.fill: parent
                hoverEnabled: true
                onClicked: root.setStageMode(0)
            }
        }
        Text {
            anchors.bottom: parent.bottom
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottomMargin: 12
            text: "Esc or ⛶ to exit"
            color: cFgDim; font.pixelSize: 11
        }
    }

    // ---- メニューボタン ----
    component MenuButton: Item {
        property string text: ""
        property var menuItems: []
        width: mbLabel.implicitWidth + 24; height: 44
        Text {
            id: mbLabel
            anchors.centerIn: parent
            text: parent.text
            color: "white"; font.pixelSize: 13
        }
        Rectangle {
            anchors.fill: parent
            color: "#FFFFFF"; opacity: mbMa.containsMouse ? 0.15 : 0
        }
        MouseArea {
            id: mbMa; anchors.fill: parent
            hoverEnabled: true
            onClicked: mbMenu.open()
        }
        Menu {
            id: mbMenu
            y: 44
            Repeater {
                model: menuItems
                MenuItem {
                    text: modelData.label
                    onTriggered: {
                        if (modelData.act === "save") editor.save()
                        else if (modelData.act === "undo") editor.undo()
                        else if (modelData.act === "redo") editor.redo()
                    }
                }
            }
        }
    }

    // ---- Make a Block ダイアログ（custom-procedures 準拠）----
    Rectangle {
        id: makeBlockOverlay
        anchors.fill: parent
        property int rev: editor.layoutRev   // mbOpen/mbWarp 再評価フック
        visible: { var n = rev; return editor.mbOpen() }
        color: "#E6253E8C"                // $ui-modal-overlay 青90%
        z: 20
        MouseArea { anchors.fill: parent }   // モーダル: 裏を遮断
        Rectangle {
            width: 700; height: 340
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.top: parent.top
            anchors.topMargin: 50
            color: "transparent"
            border.color: "#59FFFFFF"
            border.width: 4; radius: 8
            Row {
                anchors.fill: parent
                anchors.margins: 12
                spacing: 16
                // 左ピンク列: プレビューピル
                Rectangle {
                    width: 240; height: 300
                    color: "#ECA0D2"
                    radius: 4
                    Rectangle {
                        anchors.centerIn: parent
                        width: prevTxt.implicitWidth + 36; height: 44
                        radius: 22; color: "#FF6680"
                        Text {
                            id: prevTxt
                            anchors.centerIn: parent
                            text: {
                                var s = ""
                                var ps = editor.mbParts()
                                for (var i = 0; i < ps.length; i++) {
                                    if (ps[i].kind === 0)
                                        s += (s ? " " : "") + ps[i].text
                                    else
                                        s += (ps[i].kind === 2 ? " ◇" : " ○")
                                }
                                return s || "block name"
                            }
                            color: "white"; font.pixelSize: 14; font.bold: true
                        }
                    }
                }
                // 右列: パーツ編集 + ボタン
                Column {
                    width: 700 - 24 - 240 - 16
                    height: 300
                    spacing: 10
                    Text {
                        text: "Make a Block"
                        color: "white"; font.pixelSize: 16; font.bold: true
                    }
                    // parts 一覧
                    Flickable {
                        width: parent.width; height: 128
                        contentHeight: partCol.height
                        clip: true
                        Column {
                            id: partCol
                            width: parent.width - 8
                            spacing: 6
                            Repeater {
                                model: {
                                    var n = editor.layoutRev  // 再評価フック
                                    return editor.mbOpen() ? editor.mbParts() : []
                                }
                                delegate: Row {
                                    required property var modelData
                                    required property int index
                                    spacing: 6
                                    Rectangle {
                                        width: 250; height: 30; radius: 15
                                        color: "white"; border.color: cBorder
                                        TextInput {
                                            anchors.fill: parent
                                            anchors.leftMargin: 12
                                            anchors.rightMargin: 12
                                            verticalAlignment: Text.AlignVCenter
                                            font.pixelSize: 12; color: cFg
                                            selectByMouse: true; clip: true
                                            text: modelData.text
                                            onEditingFinished:
                                                editor.mbSetPartText(index, text)
                                        }
                                    }
                                    Text {
                                        text: modelData.kind === 0 ? "label"
                                              : modelData.kind === 1 ? "input"
                                              : "bool"
                                        color: "white"; font.pixelSize: 11
                                        anchors.verticalCenter: parent.verticalCenter
                                    }
                                    Rectangle {
                                        width: 30; height: 30; radius: 15
                                        color: "transparent"
                                        Text { anchors.centerIn: parent
                                               text: "✕"; color: "white"
                                               font.pixelSize: 13 }
                                        MouseArea {
                                            anchors.fill: parent
                                            onClicked: editor.mbRemovePart(index)
                                        }
                                    }
                                }
                            }
                        }
                    }
                    // Add input / label
                    Row {
                        spacing: 8
                        Repeater {
                            model: [
                                { t: "Add input string or number", k: 1, c: "#4C97FF" },
                                { t: "Add input boolean", k: 2, c: "#9966FF" },
                                { t: "Add label text", k: 0, c: "#CF63CF" }
                            ]
                            delegate: Rectangle {
                                required property var modelData
                                width: addTxt.implicitWidth + 20; height: 34
                                radius: 17; color: modelData.c
                                Text {
                                    id: addTxt; anchors.centerIn: parent
                                    text: modelData.t
                                    color: "white"; font.pixelSize: 12
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: editor.mbAddPart(modelData.k)
                                }
                            }
                        }
                    }
                    // warp
                    Row {
                        spacing: 8
                        Rectangle {
                            width: 16; height: 16; radius: 2
                            property bool w: { var n = makeBlockOverlay.rev
                                               return editor.mbWarp() }
                            color: w ? "#4C97FF" : "white"
                            border.color: w ? "#4C97FF" : cBorder
                            anchors.verticalCenter: parent.verticalCenter
                            Text {
                                anchors.centerIn: parent
                                text: parent.w ? "✓" : ""
                                color: "white"; font.pixelSize: 11
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: editor.mbSetWarp(!editor.mbWarp())
                            }
                        }
                        Text {
                            text: "Run without screen refresh"
                            color: "white"; font.pixelSize: 12
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }
                    // Cancel / OK
                    Row {
                        spacing: 10
                        anchors.right: parent.right
                        Rectangle {
                            width: 80; height: 36; radius: 4
                            color: "transparent"; border.color: "white"
                            Text { anchors.centerIn: parent; text: "Cancel"
                                   color: "white"; font.pixelSize: 13 }
                            MouseArea { anchors.fill: parent
                                        onClicked: editor.mbCancel() }
                        }
                        Rectangle {
                            width: 80; height: 36; radius: 4
                            color: "#FF8C1A"
                            Text { anchors.centerIn: parent; text: "OK"
                                   color: "white"; font.pixelSize: 13
                                   font.bold: true }
                            MouseArea { anchors.fill: parent
                                        onClicked: editor.mbOk() }
                        }
                    }
                }
            }
        }
    }

}
