import QtQuick

// What the compact window is resized by: every edge and corner, a grip to see and
// touch, and the keyboard. It lies above dialogs, so those can be resized as well.
Item {
    id: frame
    property var mover
    property color ink
    z: 2000000

    component Edge: MouseArea {
        property int edges
        preventStealing: true
        cursorShape: edges === (Qt.LeftEdge | Qt.TopEdge) || edges === (Qt.RightEdge | Qt.BottomEdge) ? Qt.SizeFDiagCursor
            : edges === (Qt.RightEdge | Qt.TopEdge) || edges === (Qt.LeftEdge | Qt.BottomEdge) ? Qt.SizeBDiagCursor
            : edges & (Qt.LeftEdge | Qt.RightEdge) ? Qt.SizeHorCursor : Qt.SizeVerCursor
        onPressed: mouse => frame.mover.press(mapToItem(null, mouse.x, mouse.y), edges, mouse.source !== Qt.MouseEventNotSynthesized)
        onPositionChanged: mouse => frame.mover.drag(mapToItem(null, mouse.x, mouse.y))
        onReleased: frame.mover.release()
        onCanceled: frame.mover.release()
    }
    Edge {
        objectName: "edgeTop"
        edges: Qt.TopEdge
        width: parent.width
        height: 8
    }
    Edge {
        objectName: "edgeBottom"
        edges: Qt.BottomEdge
        y: parent.height - height
        width: parent.width
        height: 8
    }
    Edge {
        objectName: "edgeLeft"
        edges: Qt.LeftEdge
        width: 8
        height: parent.height
    }
    Edge {
        objectName: "edgeRight"
        edges: Qt.RightEdge
        x: parent.width - width
        width: 8
        height: parent.height
    }
    Edge {
        objectName: "edgeTopLeft"
        edges: Qt.TopEdge | Qt.LeftEdge
        width: 14
        height: 14
    }
    Edge {
        objectName: "edgeTopRight"
        edges: Qt.TopEdge | Qt.RightEdge
        x: parent.width - width
        width: 14
        height: 14
    }
    // Under the grip a finger gets a larger corner. It is cut slantwise, away from the buttons.
    component Foot: Edge {
        id: foot
        readonly property bool grip: frame.mover.gripLeft === !!(edges & Qt.LeftEdge)
        width: grip ? 36 : 14
        height: width
        y: parent.height - height
        containmentMask: QtObject {
            function contains(point: point): bool {
                const x = foot.edges & Qt.LeftEdge ? point.x : foot.width - point.x;
                const y = foot.height - point.y;
                return x >= 0 && y >= 0 && x + y <= (foot.grip ? 36 : 28);
            }
        }
    }
    Foot {
        objectName: "edgeBottomLeft"
        edges: Qt.BottomEdge | Qt.LeftEdge
    }
    Foot {
        objectName: "edgeBottomRight"
        edges: Qt.BottomEdge | Qt.RightEdge
        x: parent.width - width
    }
    Item {
        objectName: "grip"
        width: 14
        height: 14
        x: frame.mover.gripLeft ? 3 : parent.width - width - 3
        y: parent.height - height - 3
        clip: true
        Accessible.role: Accessible.Grip
        Accessible.name: qsTr("Resize the panel")
        // Three slanted lines, the longest nearest the middle of the panel.
        Repeater {
            model: 3
            Rectangle {
                required property int index
                width: 20
                height: 1.5
                antialiasing: true
                color: frame.ink
                rotation: frame.mover.gripLeft ? 45 : -45
                x: (frame.mover.gripLeft ? 5 - index * 2.5 : index * 2.5 + 9) - width / 2
                y: 8 + index * 2.5
            }
        }
    }
    Shortcut { sequence: "Ctrl+Alt+Left"; onActivated: frame.mover.nudge(-24, 0) }
    Shortcut { sequence: "Ctrl+Alt+Right"; onActivated: frame.mover.nudge(24, 0) }
    Shortcut { sequence: "Ctrl+Alt+Up"; onActivated: frame.mover.nudge(0, -24) }
    Shortcut { sequence: "Ctrl+Alt+Down"; onActivated: frame.mover.nudge(0, 24) }
    Shortcut { sequence: "Ctrl+Alt+Shift+Left"; onActivated: frame.mover.grow(-24, 0) }
    Shortcut { sequence: "Ctrl+Alt+Shift+Right"; onActivated: frame.mover.grow(24, 0) }
    Shortcut { sequence: "Ctrl+Alt+Shift+Up"; onActivated: frame.mover.grow(0, -24) }
    Shortcut { sequence: "Ctrl+Alt+Shift+Down"; onActivated: frame.mover.grow(0, 24) }
    Shortcut { sequence: "Ctrl+Alt+Home"; onActivated: frame.mover.reset() }
}
