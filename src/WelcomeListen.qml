import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A small player. It makes no sound, and says so.
WelcomeScene {
    id: scene
    title: qsTr("Listen on from where you stopped")
    about: qsTr("Press play or drag along the wave. Change the speed, or let the sleep timer stop for you.")
    keys: ["Ctrl+Space", qsTr("Play or pause"), "Ctrl+P", qsTr("Now playing")]
    note: qsTr("Podcast episodes can be streamed or downloaded.")

    property int kind: 1
    readonly property bool podcast: kind === 2
    readonly property var starts: podcast ? [0] : [0, 0.19, 0.44, 0.7]
    readonly property int chapter: starts.filter(s => s <= wave.value + 0.0001).length
    readonly property real length: podcast ? 2520000 : 9060000
    property bool running: false
    property real rate: 1
    property bool nap: false
    property real saved: 0
    onKindChanged: wave.value = podcast ? 0.12 : 0.31
    // The whole recording in half a minute.
    FrameAnimation {
        running: scene.running && scene.playing
        onTriggered: {
            wave.value = Math.min(1, wave.value + frameTime * scene.rate / 30);
            if (wave.value >= 1)
                scene.running = false;
        }
    }
    NumberAnimation { id: fetch; target: scene; property: "saved"; from: 0; to: 1; duration: look.still ? 0 : 1100; paused: running && !scene.playing }

    ColumnLayout {
        id: deck
        readonly property bool roomy: parent.height > 250
        anchors { fill: parent; margins: roomy ? 26 : 8; leftMargin: roomy ? 26 : 14; rightMargin: roomy ? 26 : 14 }
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: roomy ? 12 : 0
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Repeater {
                model: [1, 2]
                AbstractButton {
                    id: tile
                    required property int modelData
                    readonly property bool chosen: scene.kind === modelData
                    objectName: "welcomeKind" + modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    implicitHeight: deck.roomy ? 66 : 44
                    padding: 0
                    hoverEnabled: true
                    text: modelData === 1 ? qsTr("Audiobook") : qsTr("Podcast")
                    Accessible.role: Accessible.RadioButton
                    Accessible.name: text
                    Accessible.checked: chosen
                    Keys.onReturnPressed: click()
                    onClicked: scene.kind = modelData
                    background: Rectangle {
                        radius: 7
                        color: tile.chosen ? Qt.alpha(look.lime, 0.12) : tile.hovered ? Qt.alpha(look.ink, 0.06) : "transparent"
                        border.width: tile.visualFocus ? 2 : 1
                        border.color: tile.chosen || tile.visualFocus ? look.lime : look.line
                    }
                    contentItem: RowLayout {
                        spacing: 10
                        Rectangle {
                            Layout.leftMargin: deck.roomy ? 9 : 6
                            implicitWidth: deck.roomy ? 48 : 32
                            implicitHeight: implicitWidth
                            radius: 3
                            color: tile.modelData === 1 ? "#28474d" : "#34375c"
                            Text { anchors.centerIn: parent; text: look.app.glyphs[tile.modelData]; font.family: look.icons; font.pixelSize: deck.roomy ? 22 : 16; color: "#fff0d6" }
                        }
                        Label {
                            Layout.fillWidth: true
                            text: tile.text
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            horizontalAlignment: Text.AlignLeft
                            font.pixelSize: 14
                            font.bold: tile.chosen
                        }
                    }
                }
            }
        }
        Slider {
            id: wave
            objectName: "welcomeWave"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 30
            padding: 0
            value: 0.31
            stepSize: 0.02
            snapMode: Slider.NoSnap
            Accessible.name: qsTr("Position")
            background: Item {
                Repeater {
                    id: bars
                    model: Math.max(20, Math.floor(wave.width / 7))
                    Rectangle {
                        required property int index
                        readonly property real at: (index + 0.5) / bars.count
                        readonly property bool here: scene.running && Math.abs(at - wave.value) < 0.045
                        // A fixed, speech-like shape: phrases with pauses between.
                        readonly property real tall: Math.abs(Math.sin(at * 23 + scene.kind) * 0.55 + Math.sin(at * 71 * scene.kind) * 0.3) * (0.7 + 0.3 * Math.sin(index * 12.9898))
                        // A new chapter begins here.
                        readonly property bool seam: scene.starts.some(s => s > 0 && Math.abs(s - at) < 0.5 / bars.count)
                        x: (wave.mirrored ? 1 - at : at) * wave.width - width / 2
                        anchors.verticalCenter: parent.verticalCenter
                        width: 4
                        radius: 2
                        height: seam ? 4 : Math.max(5, Math.min(1, tall * (here ? 1.35 : 1)) * wave.height * 0.94)
                        color: seam ? look.ink : at <= wave.value ? look.lime : Qt.alpha(look.ink, 0.28)
                        Behavior on height { enabled: scene.running && !look.still; NumberAnimation { duration: 110 } }
                    }
                }
            }
            handle: Rectangle {
                x: wave.visualPosition * (wave.width - width)
                width: wave.visualFocus ? 4 : 2
                height: wave.height
                radius: 1
                color: look.ink
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: scene.podcast ? qsTr("Episode %1").arg(12) : qsTr("Chapter %1").arg(scene.chapter)
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
                font.pixelSize: 13
            }
            Label {
                visible: !deck.roomy
                text: qsTr("Silent preview")
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: look.faint
            }
            Item { visible: !deck.roomy; Layout.fillWidth: true }
            Label {
                text: look.app.clock(wave.value * scene.length)
                font.family: "monospace"
                font.pixelSize: 13
                color: look.faint
            }
        }
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            spacing: deck.roomy ? 14 : 8
            WelcomeButton {
                objectName: "welcomeRate"
                look: scene.look
                implicitWidth: 68
                text: scene.rate + "×"
                label: qsTr("Playback speed") + ", " + text
                lit: scene.rate > 1
                onClicked: scene.rate = scene.rate >= 2 ? 1 : scene.rate + 0.5
            }
            AbstractButton {
                id: play
                objectName: "welcomePlay"
                implicitWidth: deck.roomy ? 62 : 46
                implicitHeight: implicitWidth
                hoverEnabled: true
                Accessible.name: qsTr("Play or pause")
                Keys.onReturnPressed: click()
                onClicked: {
                    if (wave.value >= 1)
                        wave.value = 0;
                    scene.running = !scene.running;
                }
                background: Rectangle {
                    radius: width / 2
                    color: play.hovered ? Qt.lighter(look.lime, 1.12) : look.lime
                    border.width: play.visualFocus ? 3 : 0
                    border.color: look.ink
                }
                contentItem: Text {
                    text: scene.running ? "󰏤" : "󰐊"
                    font.family: look.icons
                    font.pixelSize: deck.roomy ? 28 : 22
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    color: look.limeInk
                }
            }
            WelcomeButton {
                objectName: "welcomeNap"
                look: scene.look
                implicitWidth: 68
                glyph: scene.nap ? "" : "󰖔"
                text: scene.nap ? "15 min" : ""
                label: qsTr("Sleep timer") + (scene.nap ? ", 15 min" : "")
                lit: scene.nap
                onClicked: scene.nap = !scene.nap
            }
            WelcomeButton {
                objectName: "welcomeFetch"
                visible: scene.podcast
                look: scene.look
                glyph: scene.saved >= 1 ? "󰄬" : "󰇚"
                label: scene.saved >= 1 ? qsTr("Available offline") : qsTr("Download episode")
                lit: scene.saved >= 1
                onClicked: {
                    if (scene.saved >= 1)
                        scene.saved = 0;
                    else if (!fetch.running)
                        fetch.start();
                }
                Rectangle {
                    visible: scene.saved > 0 && scene.saved < 1
                    anchors { left: parent.left; bottom: parent.bottom; leftMargin: 6; bottomMargin: 4 }
                    width: (parent.width - 12) * scene.saved
                    height: 3
                    radius: 1
                    color: look.lime
                }
            }
        }
        Label {
            visible: deck.roomy
            Layout.fillWidth: true
            text: qsTr("Silent preview")
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            font.pixelSize: 12
            color: look.faint
        }
    }
}
