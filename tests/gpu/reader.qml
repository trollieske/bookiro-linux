import QtQuick
import QtQuick.Controls.Material
import Bookiro

// The whole app with a book of real text open, drawn on the graphics chip:
//   tests/gpu/run tests/gpu/reader.qml --set 'file="/path/book.epub"' --do '0:main.scroll(1)' --shot 0,100,200
// The window itself is never shown. What is in it is moved here.
Item {
    id: scene
    // What the window hands down to all that is in it.
    Material.theme: main.Material.theme
    Material.accent: main.Material.accent
    Material.foreground: main.Material.foreground
    Material.background: main.Material.background
    property string file
    property int paper: 0
    property int skip: 2
    // Begin at the shelf with this tab in view, before the book is opened.
    property int shelf: -1
    property alias main: main
    property bool waiting: true
    onFileChanged: backend.run("scan", file)
    Main {
        id: main
        visible: false
        paper: scene.paper
        motion: 1
        muteForTest: true
    }
    Component.onCompleted: {
        for (const item of Array.from(main.contentItem.children))
            if (item.children.length > 3) {
                item.anchors.fill = undefined;
                item.parent = scene;
                item.anchors.fill = scene;
            }
    }
    Timer {
        interval: 60
        running: scene.waiting && !!main.reader && main.reader.counted
        onTriggered: {
            for (let i = 0; i < scene.skip; i++) {
                main.scroll(1);
                main.reader.finish();
            }
            if (scene.shelf >= 0) {
                main.leave();
                main.home = false;
                main.tab = scene.shelf;
            }
            settled.start();
        }
    }
    // A folder is only put on the shelf.
    Timer {
        interval: 700
        running: !main.book && scene.waiting && !settled.running && main.library.length > 0
        onTriggered: main.openFrom(main.library.find(row => row.kind === 0), false)
    }
    Timer {
        id: settled
        interval: 400
        onTriggered: scene.waiting = false
    }
}
