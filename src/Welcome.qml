import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The introduction: a book to turn the pages of and five small working models of the app, one idea each.
// Main.qml loads this file when it is asked for and drops it when it closes.
// Nothing here changes a setting or the library before the last scene.
Popup {
    id: sheet
    objectName: "welcomeSheet"
    required property var app
    signal chosen(string what)
    readonly property color lime: app.lime
    readonly property color limeInk: app.limeInk
    readonly property color ink: app.ink
    readonly property color faint: app.faint
    readonly property color line: app.line
    readonly property color surface: app.surface
    readonly property string icons: app.icons
    readonly property bool wide: width >= 720
    // Asked for on the desktop, and known to Qt since 6.12.
    property bool still: Number(Qt.styleHints.accessibility?.motionPreference ?? 0) === 1
    property alias index: pages.currentIndex
    readonly property var names: [qsTr("Read"), qsTr("Mark"), qsTr("Listen"), qsTr("Compact"), qsTr("Sync"), qsTr("Start")]
    readonly property bool last: index === names.length - 1
    function step(by) {
        index = Math.max(0, Math.min(names.length - 1, index + by));
    }

    anchors.centerIn: parent
    width: Math.min(980, parent.width - (parent.width < 690 ? 16 : 48))
    height: Math.min(wide ? 720 : 660, parent.height - (parent.height < 560 ? 16 : 48))
    padding: 0
    modal: true
    focus: true
    // A stray click beside it is no answer. Escape and Skip are.
    closePolicy: Popup.CloseOnEscape
    Overlay.modal: Item {
        Rectangle {
            x: sheet.parent.x
            y: sheet.parent.y
            width: sheet.parent.width
            height: sheet.parent.height
            color: "#c0000000"
        }
    }
    background: Rectangle {
        color: app.color
        border.color: line
        radius: 12
    }
    enter: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: sheet.still ? 0 : 140 }
        NumberAnimation { property: "scale"; from: sheet.still ? 1 : 0.97; to: 1; duration: sheet.still ? 0 : 180; easing.type: Easing.OutCubic }
    }
    exit: Transition {
        NumberAnimation { property: "opacity"; to: 0; duration: sheet.still ? 0 : 90 }
    }
    onOpened: next.forceActiveFocus()
    onIndexChanged: {
        // What had the focus may have gone with its scene.
        if (!footer.activeFocus)
            next.forceActiveFocus();
        next.Accessible.announce(names[index]);
    }

    contentItem: ColumnLayout {
        id: whole
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 0
        Keys.onPressed: event => {
            const mirrored = LayoutMirroring.enabled;
            if (event.key === (mirrored ? Qt.Key_Left : Qt.Key_Right) || event.key === Qt.Key_PageDown)
                sheet.step(1);
            else if (event.key === (mirrored ? Qt.Key_Right : Qt.Key_Left) || event.key === Qt.Key_PageUp)
                sheet.step(-1);
            else
                return;
            event.accepted = true;
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: sheet.wide ? 22 : 14
            Layout.rightMargin: sheet.wide ? 14 : 6
            Layout.preferredHeight: sheet.wide ? 58 : 46
            Layout.maximumHeight: Layout.preferredHeight
            spacing: 10
            Image {
                source: "qrc:/mark.png"
                sourceSize.width: 64
                fillMode: Image.PreserveAspectFit
                Layout.preferredWidth: 28
                Layout.preferredHeight: 28
                Accessible.ignored: true
            }
            Label {
                text: "BOOKIRO"
                font.family: "monospace"
                font.letterSpacing: 4
                font.bold: true
                font.pixelSize: 15
                horizontalAlignment: Text.AlignLeft
                Layout.fillWidth: true
            }
            WelcomeButton {
                objectName: "welcomeSkip"
                visible: !sheet.last
                look: sheet
                text: qsTr("Skip")
                onClicked: sheet.close()
            }
        }
        Rectangle { Layout.fillWidth: true; Layout.leftMargin: 1; Layout.rightMargin: 1; implicitHeight: 1; color: line }
        SwipeView {
            id: pages
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: 1
            Layout.rightMargin: 1
            clip: true
            // A finger on the book turns its pages.
            interactive: currentIndex > 0
            // The usual one, except that it can hold still.
            contentItem: ListView {
                model: pages.contentModel
                interactive: pages.interactive
                currentIndex: pages.currentIndex
                orientation: ListView.Horizontal
                snapMode: ListView.SnapOneItem
                boundsBehavior: Flickable.StopAtBounds
                highlightRangeMode: ListView.StrictlyEnforceRange
                preferredHighlightBegin: 0
                preferredHighlightEnd: 0
                highlightMoveDuration: sheet.still ? 0 : 260
                maximumFlickVelocity: 4 * width
            }
            Repeater {
                model: ["WelcomeBook.qml", "WelcomeRead.qml", "WelcomeListen.qml", "WelcomeCompact.qml", "WelcomeSync.qml", "WelcomeStart.qml"]
                Loader {
                    id: slot
                    required property int index
                    required property string modelData
                    readonly property bool current: SwipeView.isCurrentItem
                    readonly property bool near: Math.abs(index - pages.currentIndex) <= (warm.done ? 1 : 0)
                    // Out of sight is out of reach, for Tab and screen readers too.
                    enabled: current
                    function fetch() {
                        if (near && status === Loader.Null)
                            setSource(modelData, { look: sheet, playing: Qt.binding(() => slot.current && sheet.opened) });
                    }
                    onNearChanged: fetch()
                    Component.onCompleted: fetch()
                }
            }
        }
        // The first scene shows at once, its neighbor a moment later.
        Timer {
            id: warm
            property bool done: false
            interval: 350
            running: true
            onTriggered: done = true
        }
        Rectangle { Layout.fillWidth: true; Layout.leftMargin: 1; Layout.rightMargin: 1; implicitHeight: 1; color: line }
        FocusScope {
            id: footer
            Layout.fillWidth: true
            Layout.preferredHeight: sheet.wide ? 68 : 56
            RowLayout {
                anchors { fill: parent; leftMargin: sheet.wide ? 22 : 12; rightMargin: sheet.wide ? 14 : 8 }
                // Every tab is wide enough for a finger, also in the narrowest window.
                spacing: sheet.wide ? 6 : 0
                Repeater {
                    model: sheet.names
                    AbstractButton {
                        id: tab
                        required property int index
                        required property string modelData
                        objectName: "welcomeTab" + index
                        Layout.fillWidth: true
                        Layout.maximumWidth: 96
                        Layout.preferredWidth: 90
                        implicitHeight: 44
                        hoverEnabled: true
                        Accessible.role: Accessible.PageTab
                        Accessible.name: modelData
                        Accessible.selected: index === sheet.index
                        Keys.onReturnPressed: click()
                        onClicked: sheet.index = index
                        contentItem: Item {
                            Label {
                                visible: sheet.wide
                                anchors { left: parent.left; right: parent.right; bottom: bar.top; bottomMargin: 6 }
                                horizontalAlignment: Text.AlignLeft
                                text: tab.modelData
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.family: "monospace"
                                font.pixelSize: 11
                                font.letterSpacing: 1
                                font.capitalization: Font.AllUppercase
                                color: tab.index === sheet.index || tab.hovered || tab.visualFocus ? ink : faint
                            }
                            Rectangle {
                                id: bar
                                anchors { left: parent.left; right: parent.right; margins: sheet.wide ? 0 : 3; verticalCenter: parent.verticalCenter; verticalCenterOffset: sheet.wide ? 11 : 0 }
                                height: tab.visualFocus ? 5 : 3
                                radius: 2
                                color: tab.index <= sheet.index ? lime : line
                            }
                        }
                    }
                }
                Item { Layout.fillWidth: true; Layout.preferredWidth: 1 }
                WelcomeButton {
                    objectName: "welcomeBack"
                    // The tabs go back as well.
                    visible: sheet.width > 440
                    look: sheet
                    enabled: sheet.index > 0
                    opacity: enabled ? 1 : 0
                    glyph: sheet.wide ? "" : whole.LayoutMirroring.enabled ? "󰁔" : "󰁍"
                    text: sheet.wide ? qsTr("Back") : ""
                    label: qsTr("Back")
                    onClicked: sheet.step(-1)
                }
                WelcomeButton {
                    id: next
                    objectName: "welcomeNext"
                    look: sheet
                    primary: true
                    implicitWidth: Math.max(96, wanted)
                    text: sheet.last ? qsTr("Done") : qsTr("Next")
                    onClicked: sheet.last ? sheet.close() : sheet.step(1)
                }
            }
        }
    }
}
