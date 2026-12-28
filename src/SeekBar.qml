import QtQuick
import QtQuick.Controls
import QtQuick.Templates as T
import Bookiro.Playback

// A slider along the sound itself. The played part is lime, chapters are the
// openings in the row and bookmarks the stars above it. It is a real slider to
// the keyboard and to screen readers, also when there is no waveform to show.
T.Slider {
    id: seek
    property var app
    property real bar: 3
    property real gap: 2
    property bool chapterMarks: true
    readonly property bool usable: app.mediaDuration > 0 && to > from
    // Where a drag will end up. Playback moves once, when it is let go.
    property real aim: -1
    readonly property real shown: pressed && aim >= 0 ? aim : Math.max(from, Math.min(to, app.mediaPosition))
    function place(ms) {
        return to > from ? (ms - from) / (to - from) * width : 0;
    }
    function chapterAt(ms) {
        let name = "";
        for (const c of app.chapters) {
            if (c.ms > ms)
                break;
            name = c.name;
        }
        return name;
    }
    function step(delta) {
        app.seekTo(Math.max(from, Math.min(to, app.mediaPosition + delta * app.jump * 1000)));
    }
    // Time runs from left to right in every language.
    LayoutMirroring.enabled: false
    from: 0
    to: Math.max(1, app.mediaDuration)
    value: app.mediaPosition
    enabled: usable
    implicitWidth: 200
    implicitHeight: 32
    padding: 0
    live: true
    hoverEnabled: true
    Accessible.role: Accessible.Slider
    Accessible.name: qsTr("Position")
    Accessible.description: activeFocus ? qsTr("%1 of %2").arg(app.clock(app.mediaPosition)).arg(app.clock(app.mediaDuration)) : ""
    Accessible.onIncreaseAction: step(1)
    Accessible.onDecreaseAction: step(-1)
    // The skip interval, not a tenth of the book.
    Keys.onLeftPressed: step(-1)
    Keys.onRightPressed: step(1)
    Keys.onDownPressed: step(-1)
    Keys.onUpPressed: step(1)
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
            // The very end would start the next file.
            app.seekTo(event.key === Qt.Key_Home ? from : Math.max(from, to - 5000));
            event.accepted = true;
        } else if (event.key === Qt.Key_PageUp || event.key === Qt.Key_PageDown) {
            app.chapterStep(event.key === Qt.Key_PageUp);
            event.accepted = true;
        }
    }
    onMoved: aim = value
    onPressedChanged: {
        if (!pressed && aim >= 0)
            app.seekTo(aim);
        aim = -1;
    }
    background: Item {
        id: track
        readonly property real played: seek.usable ? Math.round(seek.place(seek.shown)) : 0
        WaveItem {
            id: ahead
            anchors.fill: parent
            anchors.topMargin: 4
            anchors.bottomMargin: 4
            wave: seek.app.wave
            from: seek.from
            to: seek.usable ? seek.to : 0
            bar: seek.bar
            gap: seek.gap
            breaks: seek.chapterMarks ? seek.app.chapterStarts : []
            color: Qt.alpha(seek.app.ink, 0.45)
        }
        // Both rows are painted once and only this edge moves, a pixel at a time.
        Item {
            width: track.played
            height: parent.height
            clip: true
            WaveItem {
                y: ahead.y
                width: ahead.width
                height: ahead.height
                wave: ahead.wave
                from: ahead.from
                to: ahead.to
                bar: ahead.bar
                gap: ahead.gap
                breaks: ahead.breaks
                color: seek.app.lime
            }
        }
        Repeater {
            model: seek.usable ? seek.app.audioMarks.filter(ms => ms >= seek.from && ms <= seek.to) : []
            Text {
                required property real modelData
                x: Math.round(seek.place(modelData) - width / 2)
                y: -7
                text: "󰓎"
                font.family: seek.app.icons
                font.pixelSize: 13
                color: seek.app.ink
            }
        }
        Rectangle {
            visible: hover.hovered && seek.usable && !seek.pressed
            x: hover.point.position.x
            width: 1
            height: parent.height
            color: seek.app.ink
        }
        // Where it is now, also when the played color is hard to tell apart.
        Rectangle {
            visible: seek.usable
            x: Math.round(Math.min(parent.width - width, track.played))
            width: 2
            height: parent.height
            radius: 1
            color: seek.app.ink
        }
        Rectangle {
            visible: seek.visualFocus || seek.pressed
            anchors.fill: parent
            anchors.margins: -3
            color: "transparent"
            border.color: seek.app.lime
            border.width: seek.visualFocus ? 2 : 0
            radius: 4
        }
    }
    HoverHandler {
        id: hover
        cursorShape: Qt.PointingHandCursor
    }
    Rectangle {
        id: note
        readonly property bool wanted: seek.usable && (seek.pressed || hover.hovered)
        readonly property real at: seek.pressed ? seek.place(seek.shown) : hover.point.position.x
        readonly property real ms: seek.from + (seek.to - seek.from) * Math.max(0, Math.min(1, at / Math.max(1, seek.width)))
        visible: wanted
        z: 5
        x: Math.round(Math.max(0, Math.min(seek.width - width, at - width / 2)))
        y: -height - 6
        width: Math.min(seek.width, words.implicitWidth + 18)
        height: words.implicitHeight + 10
        radius: 4
        color: seek.app.color
        border.color: seek.app.line
        Label {
            id: words
            anchors.centerIn: parent
            width: Math.min(implicitWidth, seek.width - 18)
            readonly property string chapter: note.wanted ? seek.chapterAt(note.ms) : ""
            text: note.wanted ? seek.app.clock(note.ms) + (chapter ? "  ·  " + chapter : "") : ""
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font.pixelSize: 12
            color: seek.app.ink
        }
    }
}
