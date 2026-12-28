import QtQuick
import Bookiro.Playback

// The graphics chip's programs are made the first time they are used, and the
// first book opened after a start would pay for them in the middle of the
// movement. So at a quiet moment on the shelf a book opens and a page turns once,
// a few frames in all and outside the window. Then it is gone.
Item {
    id: root
    // Covers the whole window.
    property Item stage: null
    property Component jacket: null
    property color paper: "#fafafa"
    // Books will open with movement, none has yet, and the shelf is on show.
    property bool wanted: true
    property bool done: false
    property bool canDraw: GraphicsInfo.api > GraphicsInfo.OpenVG
    readonly property bool able: wanted && !done && canDraw
    readonly property bool working: work.active

    // A quiet moment is when the window has had nothing new to show for a while.
    // That is well after its first picture, and never while a list is moving.
    // Whoever does something in the meantime comes first, also once it has begun.
    Connections {
        target: root.able && !work.active ? root.Window.window : null
        function onAfterAnimating() {
            rest.restart();
        }
    }
    Loader {
        active: root.able
        sourceComponent: Hands {
            onMoved: {
                work.active = false;
                rest.restart();
            }
        }
    }
    onAbleChanged: {
        // Back on the shelf, or the first time on it.
        if (able) {
            rest.restart();
            return;
        }
        rest.stop();
        work.active = false;
    }
    Timer {
        id: rest
        interval: 1200
        onTriggered: work.active = root.able
    }
    Loader {
        id: work
        active: false
        asynchronous: true
        sourceComponent: Item {
            id: scene
            parent: root.stage
            // Nothing outside the window is seen, but all of it is drawn.
            x: -4 * width
            width: 1000
            height: 700
            Rectangle {
                id: shelf
                width: 8
                height: 8
            }
            BookBody {
                id: body
                anchors.fill: parent
                stage: scene
                shelf: shelf
                jacket: root.jacket
                row: null
                paper: root.paper
                spread: true
                share: 0.5
                marked: true
            }
            component Words: TextEdit {
                text: "a"
                readOnly: true
                font.pixelSize: 21
            }
            Words { parent: body.firstPage }
            Words { parent: body.secondPage }
            Item {
                id: side
                visible: false
                width: turning.pageWidth
                height: turning.height
                BookPaper { anchors.fill: parent }
            }
            PageTurn {
                id: turning
                width: 800
                height: 500
                spread: true
                front: side
                back: side
                paper: root.paper
            }
            // One thing a frame, so none of them is long.
            FrameAnimation {
                property int step: 0
                running: true
                onTriggered: {
                    const at = [0.02, 0.2, 0.4, 0.6, 0.8][step++];
                    if (at) {
                        body.hold(at);
                    } else if (step === 6) {
                        body.finish();
                    } else if (step === 7) {
                        turning.prime();
                    } else if (step > 9 && !turning.phase) {
                        root.done = true;
                    }
                }
            }
        }
    }
}
