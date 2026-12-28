import QtQuick
import QtQuick.Controls

// A desktop in miniature, where Ctrl+M does what it does on the real one.
WelcomeScene {
    id: scene
    title: qsTr("Small when you need the space")
    about: qsTr("Press Ctrl+M. The book moves to a small panel and remembers where you were. Press again to get the window back.")
    note: qsTr("Move it and resize it as you like. The window you click comes in front.")

    property bool small: false
    property bool touched: false
    function flip() {
        touched = true;
        small = !small;
    }
    Shortcut {
        sequence: "Ctrl+M"
        enabled: scene.playing
        onActivated: scene.flip()
    }
    // Shows it once to those who only watch.
    Timer {
        interval: 1300
        running: scene.playing && !scene.touched && !look.still
        onTriggered: scene.flip()
    }
    // 0 is the full window, 1 the panel. Every edge follows this one number, so
    // they arrive together.
    property real shrunk: small ? 1 : 0
    Behavior on shrunk { enabled: !look.still; NumberAnimation { duration: 320; easing.type: Easing.OutCubic } }
    function between(full, panel) {
        return Math.round(full + (panel - full) * shrunk);
    }

    Item {
        id: area
        anchors { fill: parent; margins: parent.height > 250 ? 26 : 8 }
        Rectangle {
            id: screen
            readonly property real gap: Math.max(3, Math.round(width / 80))
            readonly property real bar: Math.max(9, Math.round(height * 0.07))
            readonly property color shell: look.app.color
            anchors { top: parent.top; horizontalCenter: parent.horizontalCenter; topMargin: Math.max(0, (parent.height - height - keys.height - 12) / 2) }
            width: Math.floor(Math.min(parent.width, (parent.height - keys.height - 6) * 1.6))
            height: Math.floor(width / 1.6)
            radius: 6
            color: Qt.tint(shell, Qt.alpha(look.ink, 0.12))
            border.color: look.line
            clip: true
            Accessible.role: Accessible.Graphic
            Accessible.name: scene.small ? qsTr("Compact reader") : qsTr("Full window")
            // The desktop's own bar, with Bookiro's button in it.
            Rectangle {
                width: parent.width
                height: screen.bar
                color: screen.shell
                Image {
                    anchors { right: parent.right; rightMargin: screen.gap * 2; verticalCenter: parent.verticalCenter }
                    source: "qrc:/mark.png"
                    sourceSize.width: 32
                    height: parent.height - 3
                    width: height
                }
                Row {
                    anchors { left: parent.left; leftMargin: screen.gap * 2; verticalCenter: parent.verticalCenter }
                    spacing: 4
                    Repeater { model: 3; Rectangle { required property int index; width: 4; height: 4; radius: 2; color: index ? look.faint : look.lime } }
                }
            }
            // Your other work gets the width the window gives up. It is laid out
            // under the book, which uncovers it.
            Rectangle {
                x: screen.gap
                y: screen.bar + screen.gap
                width: scene.shrunk > 0 ? parent.width - screen.gap * 2 : Math.round(parent.width * 0.33)
                height: parent.height - y - screen.gap
                color: screen.shell
                border.color: look.line
                clip: true
                Column {
                    x: screen.gap * 2.5
                    y: screen.gap * 3
                    spacing: screen.height / 28
                    Repeater {
                        model: [0.18, 0.24, 0.13, 0.2, 0.22, 0.1, 0.16, 0.23, 0.12]
                        Rectangle {
                            required property int index
                            required property real modelData
                            x: [0, 1, 2, 2, 1, 2, 2, 1, 0][index] * screen.width / 50
                            width: screen.width * modelData
                            height: Math.max(2, screen.height / 70)
                            radius: 1
                            color: Qt.alpha(look.ink, index % 4 === 0 ? 0.5 : 0.24)
                        }
                    }
                }
            }
            Rectangle {
                id: book
                objectName: "welcomeBook"
                x: parent.width - width - scene.between(screen.gap, screen.gap * 2)
                y: screen.bar + scene.between(screen.gap, screen.gap * 2)
                width: scene.between(parent.width * 0.67 - screen.gap * 3, parent.width * 0.36)
                height: scene.between(parent.height - screen.bar - screen.gap * 2, parent.height * 0.76)
                color: screen.shell
                border.color: scene.small ? look.lime : look.line
                clip: true
                Rectangle {
                    id: head
                    x: 1
                    y: 1
                    width: parent.width - 2
                    height: Math.max(12, screen.height * 0.085)
                    color: look.surface
                    Text {
                        anchors { left: parent.left; leftMargin: screen.gap * 2; verticalCenter: parent.verticalCenter }
                        text: "󰁍"
                        font.family: look.icons
                        font.pixelSize: parent.height * 0.62
                        color: look.faint
                    }
                }
                // The same words wrap anew as the window changes.
                Text {
                    readonly property string passage: qsTr("The light lay low over the fjord. She found the page where she had stopped, and the room went quiet.").replace(/&/g, "&amp;").replace(/</g, "&lt;")
                    readonly property int cut: passage.indexOf(". ") + 2
                    x: (parent.width - width) / 2
                    y: head.height + screen.gap * 2
                    width: Math.min(parent.width - screen.gap * 5, screen.width * 0.5)
                    height: parent.height - y - screen.gap * 5
                    clip: true
                    maximumLineCount: Math.max(1, Math.floor(height / (font.pixelSize * 1.56)))
                    text: passage.slice(0, cut) + '<font color="' + look.lime + '">' + passage.slice(cut) + '</font> ' + passage
                    textFormat: Text.StyledText
                    wrapMode: Text.Wrap
                    lineHeight: 1.3
                    font.family: "serif"
                    font.pixelSize: Math.max(8, screen.width / 32)
                    color: look.ink
                    Accessible.ignored: true
                }
                Rectangle {
                    anchors { bottom: parent.bottom; left: parent.left; right: parent.right; margins: screen.gap * 2 }
                    height: 3
                    radius: 1
                    color: look.line
                    Rectangle { width: parent.width * 0.42; height: 3; radius: 1; color: look.lime }
                }
            }
            MouseArea { anchors.fill: parent; onClicked: scene.flip() }
        }
        AbstractButton {
            id: keys
            objectName: "welcomeShrink"
            anchors { horizontalCenter: parent.horizontalCenter; top: screen.bottom; topMargin: area.height > 230 ? 12 : 4 }
            implicitHeight: 46
            implicitWidth: caps.width + 20
            hoverEnabled: true
            Accessible.name: qsTr("Compact reader") + ", Ctrl+M"
            Keys.onReturnPressed: click()
            onClicked: scene.flip()
            background: Rectangle { radius: 8; color: "transparent"; border.width: keys.visualFocus ? 2 : 0; border.color: look.lime }
            contentItem: Item {
                Row {
                    id: caps
                    anchors.centerIn: parent
                    spacing: 8
                    LayoutMirroring.enabled: false
                    Repeater {
                        model: ["Ctrl", "M"]
                        Rectangle {
                            id: base
                            required property string modelData
                            width: Math.max(36, cap.implicitWidth + 20)
                            height: 34
                            radius: 6
                            color: keys.hovered ? Qt.alpha(look.lime, 0.5) : look.line
                            Rectangle {
                                y: keys.down ? 3 : 0
                                width: parent.width
                                height: parent.height - 4
                                radius: 6
                                color: screen.shell
                                border.color: keys.hovered ? look.lime : look.faint
                                Text { id: cap; anchors.centerIn: parent; text: base.modelData; font.family: "monospace"; font.bold: true; font.pixelSize: 14; color: look.lime }
                            }
                        }
                    }
                }
            }
        }
    }
}
