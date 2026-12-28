import QtQuick
import Bookiro.Playback

// The Bookiro mark. While something plays, its three bars follow the low,
// middle and high part of the voice. Paused, it is the plain mark again.
Item {
    id: mark
    property var app
    property color color: app.lime
    readonly property bool live: voice.live
    implicitWidth: 34
    implicitHeight: 34
    Item {
        anchors.centerIn: parent
        width: Math.round(Math.min(parent.width, parent.height * 240 / 244))
        height: Math.round(width * 244 / 240)
        readonly property real unit: width / 240
        MarkItem {
            anchors.fill: parent
            color: mark.color
        }
        Voice {
            id: voice
            player: mark.app.player
            playing: mark.app.player.playing && mark.app.lively
        }
        Repeater {
            model: [
                { x: 82, rest: 38 },
                { x: 110, rest: 71 },
                { x: 137, rest: 106 }
            ]
            // In whole pixels, for sharp edges and no repaint without a visible step.
            Rectangle {
                objectName: "liveBar"
                required property var modelData
                required property int index
                readonly property real level: index === 0 ? voice.low : index === 1 ? voice.middle : voice.high
                x: Math.round(modelData.x * parent.unit)
                width: Math.round(16 * parent.unit)
                height: Math.round((voice.live ? 16 + 90 * level : modelData.rest) * parent.unit)
                y: Math.round(128 * parent.unit - height / 2)
                radius: width / 2
                color: mark.color
            }
        }
    }
}
