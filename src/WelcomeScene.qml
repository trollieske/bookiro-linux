import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One scene: a picture you can touch, and a few words about it. Side by side
// where there is room, otherwise the picture on top.
Item {
    id: scene
    required property var look
    // True while this is the scene in view. Nothing moves otherwise.
    property bool playing: false
    property string title: ""
    property string about: ""
    property string note: ""
    property var keys: []
    default property alias picture: frame.data
    property alias extra: more.data
    readonly property bool wide: width >= 700
    readonly property bool roomy: height >= 420

    Rectangle {
        id: frame
        x: scene.wide && words.mirrored ? parent.width - width : 0
        width: scene.wide ? Math.round(parent.width * 0.58) : parent.width
        height: scene.wide ? parent.height : Math.round(parent.height * 0.55)
        color: look.surface
        clip: true
    }
    Flickable {
        id: words
        readonly property bool mirrored: LayoutMirroring.enabled
        readonly property int margin: scene.wide ? 28 : 16
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        x: scene.wide && !mirrored ? frame.width : 0
        y: scene.wide ? 0 : frame.height
        width: scene.wide ? parent.width - frame.width : parent.width
        height: parent.height - y
        contentHeight: column.y + column.height + (scene.roomy ? margin : 10)
        interactive: contentHeight > height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}
        ColumnLayout {
            id: column
            x: words.margin
            y: scene.wide ? Math.max(words.margin, (words.height - height) / 2) : scene.roomy ? words.margin : 10
            width: words.width - words.margin * 2
            spacing: scene.roomy ? 12 : 7
            Label {
                Layout.fillWidth: true
                text: scene.title
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                font.pixelSize: scene.wide ? 27 : scene.roomy ? 23 : 18
                font.bold: true
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            Label {
                Layout.fillWidth: true
                text: scene.about
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                lineHeight: 1.15
                font.pixelSize: scene.roomy ? 15 : 13
            }
            ColumnLayout {
                id: more
                visible: children.length > 0
                Layout.fillWidth: true
            }
            GridLayout {
                visible: scene.keys.length > 0 && scene.roomy
                Layout.fillWidth: true
                Layout.topMargin: 4
                columns: 2
                columnSpacing: 14
                rowSpacing: 7
                Repeater {
                    model: scene.keys
                    Label {
                        required property int index
                        required property string modelData
                        Layout.fillWidth: index % 2 === 1
                        text: modelData
                        textFormat: Text.PlainText
                        wrapMode: index % 2 ? Text.Wrap : Text.NoWrap
                        horizontalAlignment: Text.AlignLeft
                        font.family: index % 2 ? Qt.application.font.family : "monospace"
                        font.pixelSize: 13
                        color: index % 2 ? look.ink : look.lime
                    }
                }
            }
            Label {
                visible: !!text
                Layout.fillWidth: true
                text: scene.note
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                font.pixelSize: scene.roomy ? 13 : 12
                color: look.faint
            }
        }
    }
}
