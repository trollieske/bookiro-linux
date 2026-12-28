import QtQuick

// The empty parts of a header. Drag them to move the compact window, twice puts it back.
MouseArea {
    property var mover
    property bool twice: false
    preventStealing: true
    cursorShape: pressed && mover && mover.busy ? Qt.ClosedHandCursor : Qt.ArrowCursor
    onPressed: mouse => {
        twice = false;
        mover.press(mapToItem(null, mouse.x, mouse.y), 0, mouse.source !== Qt.MouseEventNotSynthesized);
    }
    onPositionChanged: mouse => {
        // A tap and then a drag is a drag.
        if (mover.drag(mapToItem(null, mouse.x, mouse.y)))
            twice = false;
    }
    onDoubleClicked: twice = true
    onCanceled: mover.release()
    onReleased: {
        mover.release();
        if (twice)
            mover.reset();
    }
}
