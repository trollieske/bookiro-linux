import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A page to mark, with the reader's own highlight and paper colors.
WelcomeScene {
    id: scene
    title: qsTr("Keep the lines you like")
    about: qsTr("Drag across the text to highlight it. Try another text size or page color too.")
    keys: ["Ctrl+D", qsTr("Bookmark or highlight"), "Ctrl+E", qsTr("Text and colors"), "Ctrl+T", qsTr("Contents")]
    note: qsTr("Opens EPUB, PDF, comics and text files. PDF and comics take bookmarks, but not highlights.")

    readonly property string passage: qsTr("The light lay low over the fjord. She found the page where she had stopped, and the room went quiet.")
    readonly property var words: {
        const found = [];
        passage.replace(/[^\s,،]+/g, (word, at) => found.push({ start: at, end: at + word.length }));
        return found;
    }
    // The second sentence, whatever the language.
    readonly property int opening: Math.max(0, words.findIndex((w, i) => i > 0 && /[.؟。]$/.test(passage.slice(words[i - 1].start, words[i - 1].end))))
    // To its last comma, where the clause ends in every language.
    readonly property int closing: Math.max(opening, words.map(w => /[,،]/.test(passage[w.end])).lastIndexOf(true))
    property int from: opening
    property int to: opening
    property bool shown: false
    property int paper: 1
    property int size: sheet.height > 480 ? 41 : sheet.height > 330 ? 29 : sheet.roomy ? 21 : 18
    readonly property var colors: look.app.papers[paper]
    readonly property string marked: passage.slice(words[from].start, words[to].end)
    function mark(a, b) {
        demo.stop();
        from = Math.max(0, Math.min(a, b));
        to = Math.min(words.length - 1, Math.max(a, b));
    }
    onPlayingChanged: if (playing && !shown) {
        shown = true;
        if (look.still)
            to = closing;
        else
            demo.start();
    }
    SequentialAnimation {
        id: demo
        paused: running && !scene.playing
        PauseAnimation { duration: 500 }
        NumberAnimation { target: scene; property: "to"; to: scene.closing; duration: 900; easing.type: Easing.InOutQuad }
    }

    Rectangle {
        id: sheet
        readonly property bool roomy: parent.height > 250
        anchors { fill: parent; margins: roomy ? 26 : 10 }
        radius: 8
        color: scene.colors.back
        border.color: look.line
        Behavior on color { enabled: !look.still; ColorAnimation { duration: 160 } }
        Item {
            id: page
            objectName: "welcomePage"
            anchors { left: parent.left; right: parent.right; top: parent.top; margins: sheet.roomy ? 26 : 12; topMargin: sheet.roomy ? 24 : 9 }
            // Whole lines only. What does not fit would be on the next page.
            property real pitch: 1
            height: pitch > 1 ? Math.max(1, Math.floor((sheet.height - tools.height - anchors.topMargin) / pitch)) * pitch : 0
            clip: true
            activeFocusOnTab: true
            Accessible.role: Accessible.Slider
            Accessible.name: qsTr("Highlighted text")
            Accessible.description: scene.marked
            Accessible.focusable: true
            Accessible.onIncreaseAction: scene.mark(scene.from, scene.to + 1)
            Accessible.onDecreaseAction: scene.mark(scene.from, Math.max(scene.from, scene.to - 1))
            Keys.onPressed: event => {
                const by = event.key === Qt.Key_Right ? 1 : event.key === Qt.Key_Left ? -1 : 0;
                if (!by)
                    return;
                event.accepted = true;
                const along = /[\u0590-\u08ff]/.test(scene.passage) ? -by : by;
                if (event.modifiers & Qt.ShiftModifier)
                    scene.mark(Math.min(scene.to, scene.from + along), scene.to);
                else
                    scene.mark(scene.from, Math.max(scene.from, scene.to + along));
            }
            TextEdit {
                id: body
                // Room for a handle at either edge.
                x: 7
                width: parent.width - 14
                readOnly: true
                selectByMouse: false
                activeFocusOnPress: false
                activeFocusOnTab: false
                Accessible.ignored: true
                textFormat: TextEdit.RichText
                wrapMode: TextEdit.Wrap
                font.family: "serif"
                font.pixelSize: scene.size
                onContentSizeChanged: page.pitch = contentHeight / Math.max(1, lineCount)
                color: scene.colors.ink
                text: {
                    const plain = s => s.replace(/&/g, "&amp;").replace(/</g, "&lt;");
                    const a = scene.words[scene.from].start, b = scene.words[scene.to].end;
                    return '<p style="line-height:145%">' + plain(scene.passage.slice(0, a)) + '<span style="background-color:#f6ce70;color:#292114">' + plain(scene.passage.slice(a, b)) + '</span>' + plain(scene.passage.slice(b)) + '</p>';
                }
            }
            Repeater {
                model: 2
                Item {
                    required property int index
                    // Asked again whenever the text is laid out anew.
                    readonly property rect spot: [body.text, body.width, body.contentHeight] && body.positionToRectangle(Math.min(body.length, index ? scene.words[scene.to].end : scene.words[scene.from].start))
                    x: body.x + spot.x
                    y: body.y + spot.y
                    height: spot.height
                    Rectangle { x: -1; width: 2; height: parent.height; color: scene.colors.ink }
                    Rectangle {
                        anchors { horizontalCenter: parent.left; top: parent.bottom; topMargin: -3 }
                        width: page.activeFocus && parent.index ? 16 : 11
                        height: width
                        radius: width / 2
                        color: scene.colors.ink
                    }
                }
            }
            MouseArea {
                property int anchor: 0
                anchors.fill: parent
                preventStealing: true
                cursorShape: Qt.IBeamCursor
                function wordAt(x, y) {
                    const at = body.positionAt(x - body.x, y);
                    const hit = scene.words.findIndex(w => w.end >= at);
                    return hit < 0 ? scene.words.length - 1 : hit;
                }
                function near(x, y, position) {
                    const r = body.positionToRectangle(position);
                    return Math.abs(x - body.x - r.x) < 18 && Math.abs(y - r.y - r.height) < 18;
                }
                onPressed: mouse => {
                    // Take a handle, and the other end stays put.
                    if (near(mouse.x, mouse.y, scene.words[scene.to].end))
                        anchor = scene.from;
                    else if (near(mouse.x, mouse.y, scene.words[scene.from].start))
                        anchor = scene.to;
                    else {
                        anchor = wordAt(mouse.x, mouse.y);
                        scene.mark(anchor, anchor);
                    }
                }
                onPositionChanged: mouse => scene.mark(anchor, wordAt(mouse.x, mouse.y))
            }
        }
        RowLayout {
            id: tools
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom; leftMargin: 6; rightMargin: 10 }
            height: 48
            spacing: 0
            Repeater {
                model: [-1, 1]
                AbstractButton {
                    id: letter
                    required property int modelData
                    objectName: modelData > 0 ? "welcomeBigger" : "welcomeSmaller"
                    implicitWidth: 44
                    implicitHeight: 44
                    Accessible.name: qsTr("Text size") + (modelData > 0 ? " +" : " −")
                    Keys.onReturnPressed: click()
                    onClicked: scene.size = Math.max(13, Math.min(sheet.height > 480 ? 53 : sheet.roomy ? 38 : 26, scene.size + modelData * 3))
                    background: Rectangle { radius: 6; color: "transparent"; border.width: letter.visualFocus ? 2 : 0; border.color: scene.colors.ink }
                    contentItem: Text {
                        text: "A"
                        font.family: "serif"
                        font.pixelSize: letter.modelData > 0 ? 25 : 16
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        color: scene.colors.ink
                    }
                }
            }
            Item { Layout.fillWidth: true }
            Repeater {
                model: look.app.papers
                AbstractButton {
                    id: swatch
                    required property int index
                    required property var modelData
                    readonly property bool chosen: index === scene.paper
                    objectName: "welcomePaper" + index
                    implicitWidth: 44
                    implicitHeight: 44
                    Accessible.role: Accessible.RadioButton
                    Accessible.checked: chosen
                    Accessible.name: qsTr("Page color") + " " + (index + 1)
                    Keys.onReturnPressed: click()
                    onClicked: scene.paper = index
                    contentItem: Item {
                        Rectangle {
                            anchors.centerIn: parent
                            width: swatch.visualFocus ? 34 : 26
                            height: width
                            radius: width / 2
                            color: swatch.modelData.back
                            border.width: swatch.chosen || swatch.visualFocus ? 3 : 1
                            border.color: swatch.chosen || swatch.visualFocus ? scene.colors.ink : "#909090"
                        }
                    }
                }
            }
        }
    }
}
