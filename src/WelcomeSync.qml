import QtQuick
import QtQuick.Controls

// Two machines and the folder between them.
WelcomeScene {
    id: scene
    title: qsTr("One book, two machines")
    about: qsTr("Move one slider and the other follows. Your place, bookmarks and highlights go through a folder you already share between them, for example with Syncthing.")
    note: qsTr("Between Linux machines for now. The Android app does not sync yet. Each machine needs its own copy of the book.")

    property var places: [0.24, 0.24]
    property int sender: 0
    property bool touched: false
    function send(from, place) {
        touched = true;
        sender = from;
        places = from ? [places[0], place] : [place, places[1]];
        trip.stop();
        if (look.still)
            deliver();
        else
            trip.start();
    }
    function deliver() {
        places = [places[sender], places[sender]];
    }
    Timer {
        interval: 900
        running: scene.playing && !scene.touched && !look.still
        onTriggered: scene.send(0, 0.62)
    }

    Item {
        id: area
        readonly property bool roomy: parent.height > 250
        readonly property bool mirrored: Qt.application.layoutDirection === Qt.RightToLeft
        readonly property real part: Math.min(190, width * 0.37)
        readonly property real screenHeight: Math.min(part * 0.72, height - (roomy ? 160 : 82))
        readonly property real above: roomy ? (height - screenHeight - 82 + 62) / 2 : 0
        anchors { fill: parent; margins: roomy ? 24 : 10 }
        Repeater {
            model: 2
            Item {
                id: machine
                required property int index
                readonly property real place: scene.places[index]
                width: area.part
                height: area.screenHeight + 82
                x: (index === 1) !== area.mirrored ? area.width - width : 0
                y: area.above
                Rectangle {
                    id: display
                    width: parent.width
                    height: area.screenHeight
                    radius: 6
                    color: look.app.color
                    border.width: 2
                    border.color: look.faint
                    Item {
                        id: page
                        anchors { fill: parent; margins: 10 }
                        clip: true
                        // The page runs past a line that stays where you read.
                        Column {
                            y: page.height / 2 - machine.place * 21 * 13 - 2
                            width: parent.width
                            spacing: 9
                            Repeater {
                                model: 22
                                Rectangle {
                                    required property int index
                                    width: page.width * (index % 5 === 4 ? 0.45 : 0.82 + 0.15 * Math.sin(index * 7))
                                    height: 4
                                    radius: 2
                                    color: index === Math.round(machine.place * 21) ? look.lime : Qt.alpha(look.ink, 0.25)
                                }
                            }
                        }
                    }
                }
                // A laptop, and a screen on a stand.
                Rectangle {
                    visible: machine.index === 0
                    anchors { top: display.bottom; horizontalCenter: display.horizontalCenter }
                    width: display.width + 14
                    height: 7
                    radius: 3
                    color: look.faint
                }
                Rectangle {
                    visible: machine.index === 1
                    anchors { top: display.bottom; horizontalCenter: display.horizontalCenter }
                    width: 14
                    height: 8
                    color: look.faint
                    Rectangle { anchors { top: parent.bottom; horizontalCenter: parent.horizontalCenter } width: 58; height: 4; radius: 2; color: look.faint }
                }
                Item {
                    id: name
                    anchors { top: display.bottom; topMargin: 20; left: display.left; right: display.right }
                    height: 18
                    Text {
                        anchors { left: parent.left; right: percent.left; rightMargin: 4 }
                        text: machine.index ? qsTr("At home") : qsTr("On the go")
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignLeft
                        font.pixelSize: 13
                        color: look.ink
                    }
                    Text {
                        id: percent
                        anchors.right: parent.right
                        text: Math.round(machine.place * 100) + "%"
                        font.family: "monospace"
                        font.pixelSize: 13
                        color: look.lime
                    }
                }
                Slider {
                    id: slider
                    objectName: "welcomePlace" + machine.index
                    anchors { top: name.bottom; left: display.left; right: display.right }
                    height: 44
                    padding: 0
                    stepSize: 0.05
                    snapMode: Slider.NoSnap
                    Accessible.name: (machine.index ? qsTr("At home") : qsTr("On the go")) + ", " + qsTr("Position in the book")
                    onMoved: scene.send(machine.index, value)
                    Binding on value { value: machine.place }
                    background: Rectangle {
                        y: slider.height / 2 - 2
                        width: slider.width
                        height: 4
                        radius: 2
                        color: look.line
                        Rectangle {
                            x: slider.mirrored ? parent.width - width : 0
                            width: slider.position * parent.width
                            height: 4
                            radius: 2
                            color: look.lime
                        }
                    }
                    handle: Rectangle {
                        x: slider.visualPosition * (slider.width - width)
                        y: (slider.height - height) / 2
                        width: slider.visualFocus ? 22 : 18
                        height: width
                        radius: width / 2
                        color: look.lime
                        border.width: slider.visualFocus ? 3 : 0
                        border.color: look.ink
                    }
                }
            }
        }
        Text {
            id: folder
            anchors.horizontalCenter: parent.horizontalCenter
            y: area.roomy ? area.above - 74 : 0
            text: letter.visible || letter.leg === 0 || letter.leg === 2 ? "󰉋" : "󰝰"
            font.family: look.icons
            font.pixelSize: Math.min(68, area.width * 0.17)
            color: look.lime
            Accessible.role: Accessible.Graphic
            Accessible.name: qsTr("Sync folder")
        }
        // The bookmark: up into the folder (0 to 1), out on the other side (1 to 2).
        Text {
            id: letter
            property real leg: 0
            readonly property real side: (scene.sender === 1) !== area.mirrored ? 1 : -1
            readonly property real high: folder.y + folder.height / 2
            readonly property real low: area.above + area.screenHeight / 2
            visible: trip.running && Math.abs(1 - leg) > 0.12
            x: area.width / 2 + side * (area.width - area.part) / 2 * (1 - leg) - width / 2
            y: high + (low - high) * (1 - leg) * (1 - leg) - height / 2
            text: "󰃀"
            font.family: look.icons
            font.pixelSize: area.roomy ? 30 : 22
            color: look.lime
            style: Text.Outline
            styleColor: look.app.color
            Accessible.ignored: true
        }
        SequentialAnimation {
            id: trip
            paused: running && !scene.playing
            NumberAnimation { target: letter; property: "leg"; from: 0; to: 1; duration: 480; easing.type: Easing.InOutQuad }
            PauseAnimation { duration: 160 }
            NumberAnimation { target: letter; property: "leg"; from: 1; to: 2; duration: 480; easing.type: Easing.InOutQuad }
            ScriptAction { script: scene.deliver() }
        }
    }
}
