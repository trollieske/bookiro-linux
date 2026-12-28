import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Your own shelf. From here on the buttons are real.
WelcomeScene {
    id: scene
    title: qsTr("What goes on the shelf first?")
    about: qsTr("You can also drop files and folders straight onto the window.")
    note: qsTr("Kindle books must be DRM-free, and Calibre must be installed. You'll find this introduction again in Settings.")

    onPlayingChanged: if (playing && !area.landed) landing.start()

    extra: RowLayout {
        Layout.fillWidth: true
        spacing: 8
        Repeater {
            model: 2
            AbstractButton {
                id: choice
                required property int index
                readonly property bool chosen: look.app.desktopColors === (index === 1)
                readonly property color front: index ? theme.foreground : "#e4e4e4"
                readonly property color spark: index ? theme.accent : "#bef93f"
                objectName: "welcomeColors" + index
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                implicitHeight: scene.roomy ? 70 : 46
                padding: 0
                hoverEnabled: true
                text: index ? qsTr("Omarchy theme") : "Bookiro"
                Accessible.role: Accessible.RadioButton
                Accessible.name: text
                Accessible.checked: chosen
                Keys.onReturnPressed: click()
                onClicked: look.app.desktopColors = index === 1
                background: Rectangle {
                    radius: 7
                    color: choice.index ? theme.background : "#0c0c0c"
                    border.width: choice.chosen || choice.visualFocus ? 2 : 1
                    border.color: choice.visualFocus ? look.ink : choice.chosen ? look.lime : look.line
                }
                contentItem: Item {
                    Text {
                        anchors { left: parent.left; right: tick.left; leftMargin: 11; rightMargin: 4; verticalCenter: parent.verticalCenter; verticalCenterOffset: scene.roomy ? -9 : 0 }
                        text: choice.text
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignLeft
                        font.pixelSize: 13
                        font.bold: choice.chosen
                        color: choice.front
                    }
                    Text {
                        id: tick
                        anchors { right: parent.right; rightMargin: 9; verticalCenter: parent.verticalCenter; verticalCenterOffset: scene.roomy ? -9 : 0 }
                        text: choice.chosen ? "󰄬" : ""
                        font.family: look.icons
                        font.pixelSize: 16
                        color: choice.spark
                    }
                    Rectangle {
                        visible: scene.roomy
                        anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: 11; bottomMargin: 14 }
                        height: 4
                        radius: 2
                        color: Qt.alpha(choice.front, 0.2)
                        Rectangle { width: parent.width * 0.6; height: 4; radius: 2; color: choice.spark }
                    }
                }
            }
        }
    }

    Item {
        id: area
        readonly property bool roomy: parent.height > 250
        readonly property real tile: Math.min(132, (width - 24) / 3)
        readonly property real tallest: Math.min(tile * 1.4, height - labels.height - 26)
        readonly property var kinds: [
            { what: "files", name: qsTr("Add files"), glyph: look.app.glyphs[0], hint: "EPUB · PDF\nMP3 · M4B", color: "#28474d", tall: 1 },
            { what: "folder", name: qsTr("Add a folder"), glyph: "󰉋", hint: "Calibre", color: "#5a3529", tall: 0.9 },
            { what: "podcast", name: qsTr("Follow a podcast"), glyph: look.app.glyphs[2], hint: "Apple · RSS", color: "#34375c", tall: 0.75 }
        ]
        // How far the covers have come down onto the shelf, 0 to 3.
        property real landed: 0
        anchors { fill: parent; margins: roomy ? 26 : 12; bottomMargin: roomy ? 26 : 6 }
        NumberAnimation {
            id: landing
            target: area
            property: "landed"
            to: 3
            duration: look.still ? 0 : 900
            paused: running && !scene.playing
        }
        Row {
            anchors { horizontalCenter: parent.horizontalCenter; bottom: board.top }
            spacing: 12
            LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
            Repeater {
                model: area.kinds
                AbstractButton {
                    id: jacket
                    required property int index
                    required property var modelData
                    readonly property real drop: Math.max(0, Math.min(1, area.landed - index * 0.8))
                    readonly property bool lifted: hovered || visualFocus
                    objectName: "welcome_" + modelData.what
                    anchors.bottom: parent.bottom
                    width: area.tile
                    height: area.tallest * modelData.tall
                    hoverEnabled: true
                    opacity: drop
                    Accessible.name: modelData.name
                    Keys.onReturnPressed: click()
                    onClicked: look.chosen(modelData.what)
                    transform: Translate {
                        property real lift: jacket.lifted ? 6 : 0
                        y: -(1 - jacket.drop) * (1 - jacket.drop) * 90 - lift
                        Behavior on lift { enabled: !look.still; NumberAnimation { duration: 120 } }
                    }
                    background: Rectangle {
                        radius: 3
                        color: jacket.modelData.color
                        border.width: jacket.visualFocus ? 3 : 1
                        border.color: jacket.lifted ? look.lime : Qt.alpha("#fff0d6", 0.2)
                    }
                    contentItem: Item {
                        Text {
                            anchors { horizontalCenter: parent.horizontalCenter; verticalCenter: parent.verticalCenter; verticalCenterOffset: area.roomy ? -14 : 0 }
                            text: jacket.modelData.glyph
                            font.family: look.icons
                            font.pixelSize: area.roomy ? 44 : 30
                            color: "#fff0d6"
                        }
                        Text {
                            visible: area.roomy
                            anchors { bottom: parent.bottom; bottomMargin: 4; horizontalCenter: parent.horizontalCenter }
                            text: jacket.modelData.hint
                            textFormat: Text.PlainText
                            horizontalAlignment: Text.AlignHCenter
                            font.family: "monospace"
                            font.pixelSize: 11
                            color: "#fff0d6"
                        }
                        Rectangle {
                            anchors { right: parent.right; top: parent.top }
                            width: 20
                            height: 20
                            radius: 10
                            color: look.lime
                            Text { anchors.centerIn: parent; text: "󰐕"; font.family: look.icons; font.pixelSize: 14; color: look.limeInk }
                        }
                    }
                }
            }
        }
        Rectangle {
            id: board
            y: (area.height + area.tallest - labels.height - 13) / 2
            width: parent.width
            height: 5
            radius: 2
            color: look.faint
        }
        Row {
            id: labels
            anchors { horizontalCenter: parent.horizontalCenter; top: board.bottom; topMargin: 8 }
            spacing: 12
            LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
            Repeater {
                model: area.kinds
                Text {
                    required property var modelData
                    width: area.tile
                    text: modelData.name
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                    font.pixelSize: 13
                    font.bold: true
                    color: look.ink
                    Accessible.ignored: true
                }
            }
        }
    }
}
