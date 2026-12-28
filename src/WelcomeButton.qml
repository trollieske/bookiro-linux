import QtQuick
import QtQuick.Controls

// A flat button for the introduction, with a glyph, a text or both.
AbstractButton {
    id: button
    required property var look
    property string glyph: ""
    property string label: ""
    property bool primary: false
    property bool lit: false
    readonly property real wanted: row.implicitWidth + (glyph && !text ? 22 : 30)
    implicitHeight: 44
    implicitWidth: Math.max(44, wanted)
    hoverEnabled: true
    Accessible.name: label || text
    Keys.onReturnPressed: click()
    background: Rectangle {
        radius: 7
        color: button.primary ? button.down ? Qt.darker(look.lime, 1.25) : button.hovered ? Qt.lighter(look.lime, 1.12) : look.lime
             : button.lit ? Qt.alpha(look.lime, 0.16) : button.down || button.hovered ? Qt.alpha(look.ink, 0.08) : "transparent"
        border.width: button.visualFocus ? 2 : 0
        border.color: button.primary ? look.ink : look.lime
    }
    contentItem: Item {
        Row {
            id: row
            anchors.centerIn: parent
            spacing: 8
            Text {
                visible: !!button.glyph
                anchors.verticalCenter: parent.verticalCenter
                text: button.glyph
                textFormat: Text.PlainText
                font.family: look.icons
                font.pixelSize: 19
                color: button.primary ? look.limeInk : button.lit ? look.lime : look.ink
            }
            Text {
                visible: !!button.text
                anchors.verticalCenter: parent.verticalCenter
                text: button.text
                textFormat: Text.PlainText
                font.bold: button.primary
                font.pixelSize: 14
                color: button.primary ? look.limeInk : button.lit ? look.lime : look.ink
            }
        }
    }
}
