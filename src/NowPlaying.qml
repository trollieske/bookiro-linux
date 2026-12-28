import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Bookiro.Playback

// Everything about what is playing. The buttons come from Main.qml, which
// shares them with the bar along the bottom.
Item {
    id: now
    property var app
    property var mover: null
    default property alias controls: transport.data
    signal closeRequested
    readonly property var track: app.track
    readonly property var chapters: app.chapters
    readonly property bool roomy: width >= 860 && height >= 700
    readonly property bool listed: roomy && width >= 1100 && chapters.length > 1
    readonly property real length: app.mediaDuration
    // The chapter being heard. -1 when there are none.
    readonly property int current: {
        const at = app.mediaPosition;
        let found = chapters.length ? 0 : -1;
        for (let i = 1; i < chapters.length && chapters[i].ms <= at; ++i)
            found = i;
        return found;
    }
    readonly property real opens: current >= 0 ? chapters[current].ms : 0
    readonly property real closes: current >= 0 && chapters[current + 1] ? chapters[current + 1].ms : length
    // Two rows: all of it, and a part up close where pauses can be seen. That is
    // this chapter, in stretches of ten minutes at most.
    readonly property bool drawn: app.wave.ready || app.wave.busy
    readonly property int stretches: drawn ? Math.max(1, Math.ceil((closes - opens) / 600000)) : 1
    readonly property int stretch: Math.max(0, Math.min(stretches - 1, Math.floor((app.mediaPosition - opens) / Math.max(1, closes - opens) * stretches)))
    readonly property real begins: opens + (closes - opens) * stretch / stretches
    readonly property real ends: opens + (closes - opens) * (stretch + 1) / stretches
    readonly property bool split: length > 0 && (chapters.length > 1 || stretches > 1) && height >= 540
    readonly property string next: {
        if (current >= 0 && chapters[current + 1])
            return chapters[current + 1].name;
        const row = track ? app.neighbour(true) : null;
        return row ? row.title : "";
    }
    property color wash: app.color
    focus: true
    Keys.onSpacePressed: app.playPause()
    Keys.onLeftPressed: app.seekTo(app.mediaPosition - app.jump * 1000)
    Keys.onRightPressed: app.seekTo(app.mediaPosition + app.jump * 1000)

    component Words: Label {
        textFormat: Text.PlainText
        elide: Text.ElideRight
        color: now.app.ink
    }
    // Chapters where they aren't listed, and the bookmarks.
    component Picks: RowLayout {
        readonly property bool any: (now.chapters.length > 0 && !now.listed) || now.app.audioMarks.length > 0
        ComboBox {
            visible: now.chapters.length > 0 && !now.listed
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            model: now.chapters
            textRole: "name"
            currentIndex: now.current
            Accessible.name: qsTr("Chapters")
            onActivated: i => now.app.seekTo(now.chapters[i].ms)
        }
        ComboBox {
            visible: now.app.audioMarks.length > 0
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            model: now.app.audioMarks.map(ms => "★  " + now.app.clock(ms))
            Accessible.name: qsTr("Bookmarks")
            onActivated: i => now.app.seekTo(now.app.audioMarks[i])
        }
    }
    CoverTint { id: tint }
    onVisibleChanged: if (visible)
        Qt.callLater(dye)
    function dye() {
        if (picture.status !== Image.Ready) {
            wash = app.color;
            return;
        }
        if (!visible || !Window.window)
            return;
        picture.grabToImage(result => wash = tint.wash(result.image, app.color, app.ink, app.lime), Qt.size(24, 24));
    }
    Connections {
        target: now.app
        function onColorChanged() { now.dye(); }
        function onInkChanged() { now.dye(); }
        function onLimeChanged() { now.dye(); }
    }
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0; color: now.wash }
            GradientStop { position: 0.85; color: now.app.color }
        }
    }
    PanelHandle {
        objectName: "playerHandle"
        width: parent.width
        height: 56
        enabled: !!mover
        mover: now.mover
    }
    ColumnLayout {
        anchors.fill: parent
        anchors.margins: now.roomy ? 36 : 16
        anchors.topMargin: now.roomy ? 24 : 10
        anchors.bottomMargin: now.roomy ? 24 : 10
        spacing: now.roomy ? 14 : 6
        RowLayout {
            spacing: 12
            LiveMark {
                app: now.app
                visible: !!now.app.playingCover
                implicitWidth: now.roomy ? 44 : 34
                implicitHeight: implicitWidth
            }
            Words {
                Layout.fillWidth: true
                text: qsTr("Now playing")
                font.family: "monospace"
                font.letterSpacing: 1.8
                font.capitalization: Font.AllUppercase
                font.pixelSize: 12
                font.bold: true
                color: now.app.lime
            }
            RoundButton {
                flat: true
                implicitWidth: 44
                implicitHeight: 44
                text: "󰅖"
                font.family: now.app.icons
                font.pixelSize: 20
                Accessible.name: qsTr("Close")
                onClicked: now.closeRequested()
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 44
            // Beside each other in a large window, else the cover on top.
            Item {
                id: about
                objectName: "about"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Item {
                    id: sleeve
                    // In a very low window the words need all of it.
                    visible: now.roomy || about.height - words.implicitHeight >= 60
                    width: Math.max(48, now.roomy ? Math.min(about.height, about.width * 0.44, 460) : Math.min(about.height - words.implicitHeight - 12, about.width * 0.8, 320))
                    height: width
                    x: now.roomy ? 0 : (about.width - width) / 2
                    y: now.roomy ? (about.height - height) / 2 : Math.max(0, (about.height - height - 12 - words.implicitHeight) / 2)
                    // Without a cover the mark takes its place, and speaks.
                    Loader {
                        anchors.fill: parent
                        active: !now.app.playingCover || picture.status === Image.Error
                        sourceComponent: Rectangle {
                            color: now.app.surface
                            border.color: now.app.line
                            radius: 6
                            LiveMark {
                                app: now.app
                                anchors.centerIn: parent
                                width: parent.width * 0.6
                                height: width
                            }
                        }
                    }
                    Image {
                        id: picture
                        anchors.fill: parent
                        source: now.app.playingCover
                        sourceSize: Qt.size(920, 920)
                        asynchronous: true
                        fillMode: Image.PreserveAspectFit
                        onStatusChanged: now.dye()
                    }
                }
                ColumnLayout {
                    id: words
                    objectName: "words"
                    x: now.roomy ? sleeve.width + 40 : 0
                    y: now.roomy || !sleeve.visible ? Math.max(0, (about.height - height) / 2) : sleeve.y + sleeve.height + 12
                    width: about.width - x
                    spacing: now.roomy ? 8 : 3
                    readonly property int side: now.roomy ? Text.AlignLeft : Text.AlignHCenter
                    Words {
                        visible: now.current >= 0
                        Layout.fillWidth: true
                        horizontalAlignment: words.side
                        text: qsTr("Chapter %1 of %2").arg(now.current + 1).arg(now.chapters.length)
                        font.family: "monospace"
                        font.pixelSize: 13
                        color: now.app.lime
                    }
                    Words {
                        Layout.fillWidth: true
                        horizontalAlignment: words.side
                        text: now.current >= 0 ? now.chapters[now.current].name : now.track ? now.track.title : ""
                        wrapMode: Text.Wrap
                        maximumLineCount: now.height >= 820 ? 3 : now.height >= 740 || !now.roomy && now.height >= 600 ? 2 : 1
                        font.bold: true
                        font.pixelSize: now.roomy ? Math.max(26, Math.min(42, about.width / 22)) : 20
                    }
                    Words {
                        visible: now.current >= 0
                        Layout.fillWidth: true
                        horizontalAlignment: words.side
                        text: now.track ? now.track.title : ""
                        font.pixelSize: now.roomy ? 18 : 15
                    }
                    Words {
                        visible: !!text
                        Layout.fillWidth: true
                        horizontalAlignment: words.side
                        text: now.app.stuck ? qsTr("Waiting for the connection") : now.track ? now.track.author || "" : ""
                        font.pixelSize: now.roomy ? 15 : 13
                        color: now.app.faint
                    }
                    Words {
                        visible: !!now.next && !now.listed
                        Layout.fillWidth: true
                        Layout.topMargin: now.roomy ? (now.height >= 820 ? 18 : 8) : 4
                        horizontalAlignment: words.side
                        text: qsTr("Next: %1").arg(now.next)
                        font.pixelSize: 13
                        color: now.app.faint
                    }
                    Picks {
                        visible: any && now.roomy
                        Layout.fillWidth: true
                        Layout.maximumWidth: now.listed ? 240 : 480
                        Layout.topMargin: now.height >= 820 ? 16 : 8
                    }
                }
            }
            ListView {
                id: list
                objectName: "chapterList"
                visible: now.listed
                Layout.preferredWidth: Math.min(380, now.width * 0.28)
                Layout.fillHeight: true
                clip: true
                model: now.listed ? now.chapters : []
                currentIndex: now.current
                activeFocusOnTab: true
                boundsBehavior: Flickable.StopAtBounds
                highlightMoveDuration: now.app.lively ? 250 : 0
                highlightRangeMode: ListView.ApplyRange
                preferredHighlightBegin: height * 0.3
                preferredHighlightEnd: height * 0.6
                ScrollBar.vertical: ScrollBar {}
                delegate: ItemDelegate {
                    id: row
                    required property var modelData
                    required property int index
                    readonly property bool here: index === now.current
                    readonly property real end: now.chapters[index + 1] ? now.chapters[index + 1].ms : now.length
                    width: ListView.view.width
                    height: 48
                    highlighted: ListView.isCurrentItem && ListView.view.activeFocus
                    Accessible.name: modelData.name
                    onClicked: now.app.seekTo(modelData.ms)
                    background: Rectangle {
                        radius: 6
                        color: row.here ? Qt.alpha(now.app.lime, 0.13) : row.hovered || row.highlighted ? Qt.alpha(now.app.ink, 0.07) : "transparent"
                        border.width: row.highlighted ? 2 : 0
                        border.color: now.app.lime
                    }
                    contentItem: RowLayout {
                        spacing: 12
                        Words {
                            Layout.fillWidth: true
                            text: row.modelData.name
                            font.pixelSize: 14
                            font.bold: row.here
                            color: row.here ? now.app.lime : row.index < now.current ? now.app.faint : now.app.ink
                        }
                        Words {
                            text: row.end > row.modelData.ms ? now.app.clock(row.end - row.modelData.ms) : ""
                            font.family: "monospace"
                            font.pixelSize: 12
                            color: now.app.faint
                        }
                    }
                }
            }
        }
        Picks {
            visible: any && !now.roomy
            Layout.fillWidth: true
        }
        SeekBar {
            id: closeUp
            objectName: "closeUp"
            app: now.app
            visible: now.split
            Layout.fillWidth: true
            Layout.topMargin: now.roomy ? 10 : 4
            Layout.preferredHeight: !now.drawn ? 36 : now.roomy ? (now.height >= 820 ? 116 : 80) : 64
            // It turns the page as time passes, but not under a finger.
            Binding on from { value: now.begins; when: !closeUp.pressed; restoreMode: Binding.RestoreNone }
            Binding on to { value: Math.max(now.begins + 1, now.ends); when: !closeUp.pressed; restoreMode: Binding.RestoreNone }
            bar: now.roomy ? 4 : 3
            gap: now.roomy ? 3 : 2
            chapterMarks: false
            Accessible.name: now.stretches > 1 ? qsTr("Position, close up") : qsTr("Position in chapter")
        }
        RowLayout {
            visible: now.split
            Words {
                text: now.app.clock(now.stretches > 1 ? now.begins : Math.max(0, now.app.mediaPosition - now.begins))
                font.family: "monospace"
                font.pixelSize: 12
                color: now.stretches > 1 ? now.app.faint : now.app.ink
            }
            Item { Layout.fillWidth: true }
            Words {
                text: now.stretches > 1 ? now.app.clock(now.ends) : "−" + now.app.clock(Math.max(0, now.ends - now.app.mediaPosition))
                font.family: "monospace"
                font.pixelSize: 12
                color: now.app.faint
            }
        }
        SeekBar {
            objectName: "whole"
            app: now.app
            Layout.fillWidth: true
            Layout.preferredHeight: !now.drawn || now.height < 540 ? 32 : now.split ? (now.roomy ? 40 : 32) : now.roomy ? (now.height >= 820 ? 116 : 80) : 64
            bar: now.split ? 2 : now.roomy ? 4 : 3
            gap: now.split ? 2 : now.roomy ? 3 : 2
        }
        RowLayout {
            Words {
                text: now.app.clock(now.app.mediaPosition)
                font.family: "monospace"
                font.pixelSize: now.split ? 12 : 13
            }
            Item { Layout.fillWidth: true }
            Words {
                visible: now.length > 0
                text: "−" + now.app.clock(Math.max(0, now.length - now.app.mediaPosition))
                font.family: "monospace"
                font.pixelSize: now.split ? 12 : 13
                color: now.app.faint
            }
        }
        ColumnLayout {
            id: transport
            Layout.alignment: Qt.AlignHCenter
            spacing: now.roomy ? 6 : 2
        }
    }
}
