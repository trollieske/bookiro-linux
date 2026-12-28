import QtQuick
import QtQuick.Controls

// The reader itself with a very short book in it. The book opens, a hand turns
// the first page and lets go, and from then on it is yours.
FocusScope {
    id: scene
    required property var look
    // True while this is the scene in view. Nothing moves otherwise.
    property bool playing: false
    readonly property bool wide: width >= 700
    readonly property bool roomy: height >= 420
    readonly property color paper: "#f6ead0"
    readonly property bool lively: !look.still && book.turning.canDraw

    readonly property var tale: {
        const chapters = [
            [qsTr("First light"),
             qsTr("The light lay low over the fjord. She found the page where she had stopped, and the room went quiet."),
             qsTr("It was a small room with a lamp, a chair and one window to the water. Every evening she took down the same book, and every evening it opened where she had left it."),
             qsTr("She liked the way a page lifted at the corner, hesitated, and then made up its mind.")],
            [qsTr("The voice"),
             qsTr("Some nights her eyes were tired, and then the book could speak. It had a low voice and plenty of time."),
             qsTr("It kept her company through the dishes and along the shore. If she fell asleep, the voice grew softer and stopped."),
             qsTr("In the morning it went on from the very same place.")],
            [qsTr("A yellow line"),
             qsTr("On the third evening she met a sentence she wanted to keep. She drew a finger under it, and it turned the color of late sun."),
             qsTr("There were others after that. A joke on page twelve. The name of a boat. By winter the yellow lines were almost a book of their own.")],
            [qsTr("The next page"),
             qsTr("One day the shelf was full, and still it took no more room than her hand. Novels stood beside voices, and voices beside strangers with stories to tell."),
             qsTr("She moved the chair closer to the window and took hold of the corner of the page."),
             qsTr("This is where your book begins.")]
        ];
        // A picture is a letter of its own, and has the page to itself.
        const chunks = chapters.map((parts, i) => String.fromCharCode(0xe000 + i) + "\n\n" + parts.join("\n\n"));
        return {
            count: chunks.length,
            chunks: chunks,
            files: ["1", "2", "3", "4"],
            styles: chapters.map((parts, i) => [i, 3, 3 + parts[0].length, 1]),
            images: ["light", "voice", "line", "page"].map(name => "qrc:/tale/" + name + ".svg")
        };
    }
    // The sentence that the third chapter is about.
    readonly property var kept: {
        const text = tale.chunks[2], first = text.indexOf("\n\n", 3) + 2;
        return [{ page: 2, start: first, end: text.indexOf(". ", first) + 1, offset: 0 }];
    }

    // Shown once. It comes back as it was left.
    property bool begun: false
    readonly property bool set: playing && book.counted && width > 0
    onSetChanged: begin()
    Component.onCompleted: begin()
    function begin() {
        if (!set || begun)
            return;
        begun = true;
        lively ? entrance.start() : closed.visible = false;
    }
    onPlayingChanged: if (!playing)
        leave()
    // Whoever takes hold of the book has it to themselves.
    function leave() {
        if (!begun)
            return;
        entrance.stop();
        closed.visible = false;
        book.body.finish();
        lesson.stop();
        finger.opacity = 0;
        if (!book.touched)
            book.finish();
    }
    function turn(direction) {
        leave();
        return book.turn(direction);
    }

    Rectangle {
        id: desk
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0; color: Qt.tint(look.surface, Qt.alpha(look.lime, 0.035)) }
            GradientStop { position: 1; color: Qt.darker(look.surface, 1.35) }
        }
    }
    Item {
        id: place
        objectName: "welcomeLeaf"
        anchors { left: parent.left; right: parent.right; top: parent.top; bottom: words.top }
        anchors.margins: scene.wide ? 14 : 4
        anchors.bottomMargin: 0
        activeFocusOnTab: true
        Accessible.role: Accessible.Slider
        Accessible.name: qsTr("A book with pages to turn")
        Accessible.focusable: true
        Accessible.onIncreaseAction: scene.turn(1)
        Accessible.onDecreaseAction: scene.turn(-1)
        Keys.onPressed: event => {
            const by = event.key === Qt.Key_Right || event.key === Qt.Key_Space ? 1 : event.key === Qt.Key_Left ? -1 : 0;
            if (!by)
                return;
            event.accepted = true;
            scene.turn(by);
        }
        BookView {
            id: book
            objectName: "welcomeTale"
            LayoutMirroring.enabled: false
            LayoutMirroring.childrenInherit: true
            anchors.fill: parent
            opacity: closed.visible ? 0 : 1
            doc: scene.tale
            marks: scene.kept
            paper: scene.paper
            ink: "#392e20"
            accent: look.lime
            size: height >= 460 ? 19 : height > 300 ? 17 : 15
            leading: 1.42
            slim: !scene.wide
            moving: !look.still
            body.cloth: "#1c4436"
            body.thread: look.lime
            body.stage: scene
            body.shelf: closed
            body.ground: look.surface
            body.takes: 1150
            body.jacket: Component { Cover {} }
            onTouchedChanged: if (touched)
                scene.leave()
            onTapped: turn(1)
        }
        Rectangle {
            anchors.fill: parent
            visible: place.activeFocus && !book.touched
            color: "transparent"
            radius: 8
            border.width: 2
            border.color: look.lime
        }
    }

    component Cover: Rectangle {
        id: front
        property var row: null
        // Books are of many shapes, and the mark is always in the middle.
        readonly property real unit: Math.min(width, height * 0.85)
        color: "#1c4436"
        radius: 3
        border.color: "#12302a"
        gradient: Gradient {
            GradientStop { position: 0; color: "#235242" }
            GradientStop { position: 1; color: "#153529" }
        }
        Rectangle {
            anchors { fill: parent; margins: front.unit * 0.065; leftMargin: front.unit * 0.1 }
            color: "transparent"
            radius: 3
            border.width: Math.max(1, front.unit / 180)
            border.color: "#bef93f"
            opacity: 0.75
        }
        Image {
            anchors { horizontalCenter: parent.horizontalCenter; horizontalCenterOffset: front.unit * 0.018 }
            y: front.height / 2 - front.unit * 0.33
            width: front.unit * 0.5
            height: width
            source: "qrc:/mark.png"
            sourceSize.width: 512
            mipmap: true
            fillMode: Image.PreserveAspectFit
        }
        Text {
            anchors { horizontalCenter: parent.horizontalCenter; horizontalCenterOffset: front.unit * 0.03 }
            y: front.height / 2 + front.unit * 0.2
            text: "BOOKIRO"
            font.family: "monospace"
            font.bold: true
            font.pixelSize: Math.max(8, Math.round(front.unit / 14))
            font.letterSpacing: front.unit / 45
            color: "#f4efdc"
        }
    }
    // The book before it is opened.
    Cover {
        id: closed
        objectName: "welcomeCover"
        readonly property rect goal: book.body.shut
        width: Math.round(goal.width * 0.82)
        height: Math.round(goal.height * 0.82)
        x: Math.round(place.x + goal.x + (goal.width - width) / 2)
        y: Math.round(place.y + goal.y + (goal.height - height) / 2)
        opacity: 0
    }
    SequentialAnimation {
        id: entrance
        ParallelAnimation {
            NumberAnimation { target: closed; property: "opacity"; from: 0; to: 1; duration: 320 }
            NumberAnimation { target: closed; property: "scale"; from: 0.92; to: 1; duration: 620; easing.type: Easing.OutCubic }
        }
        PauseAnimation { duration: 420 }
        ScriptAction {
            script: {
                book.body.open(Qt.rect(closed.x, closed.y, closed.width, closed.height), ({}));
                closed.visible = false;
            }
        }
        PauseAnimation { duration: 1950 }
        ScriptAction { script: lesson.start() }
    }

    // The hand that shows how. It goes where a real one would, through the same door.
    property real drawn: 0
    readonly property point tip: {
        const leaf = book.turning, one = leaf.pageWidth;
        const x = leaf.width - 14 - drawn * (one * (book.sides > 1 ? 1.72 : 0.94));
        return Qt.point(x, leaf.height - 16 - Math.sin(Math.min(1, drawn) * Math.PI) * leaf.height * 0.2);
    }
    onDrawnChanged: if (lesson.running && book.turning.dragging)
        book.turning.move(tip)
    SequentialAnimation {
        id: lesson
        ScriptAction { script: scene.drawn = 0 }
        NumberAnimation { target: finger; property: "opacity"; to: 1; duration: 260 }
        ScriptAction {
            script: if (book.lift(1))
                book.turning.begin(1, scene.tip)
        }
        NumberAnimation { target: scene; property: "drawn"; to: 0.4; duration: 1000; easing.type: Easing.InOutQuad }
        // Long enough to look at the print on the back.
        NumberAnimation { target: scene; property: "drawn"; to: 0.5; duration: 650; easing.type: Easing.InOutSine }
        NumberAnimation { target: scene; property: "drawn"; to: 1; duration: 620; easing.type: Easing.InOutQuad }
        ScriptAction { script: book.turning.release(-1200) }
        NumberAnimation { target: finger; property: "opacity"; to: 0; duration: 260 }
        PauseAnimation { duration: 1900 }
        ScriptAction { script: book.turn(1) }
    }
    Rectangle {
        id: finger
        objectName: "welcomeHand"
        x: place.x + book.turning.x + scene.tip.x - width / 2
        y: place.y + book.turning.y + scene.tip.y - height / 2
        width: 34
        height: 34
        radius: 17
        opacity: 0
        visible: opacity > 0
        color: Qt.alpha(look.lime, 0.35)
        border.width: 2
        border.color: Qt.darker(look.lime, 1.5)
    }

    Item {
        id: words
        readonly property bool mirrored: Qt.application.layoutDirection === Qt.RightToLeft
        readonly property int margin: scene.wide ? 28 : 16
        readonly property int above: scene.roomy ? 14 : 5
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom; leftMargin: margin; rightMargin: margin }
        height: above + (scene.wide ? Math.max(title.height, about.height) : title.height + 4 + about.height) + (scene.roomy ? 18 : 8)
        Label {
            id: title
            x: scene.wide && words.mirrored ? parent.width - width : 0
            y: words.above + (scene.wide ? Math.max(0, (about.height - height) / 2) : 0)
            width: scene.wide ? undefined : parent.width
            text: qsTr("Turn the page")
            textFormat: Text.PlainText
            wrapMode: scene.wide ? Text.NoWrap : Text.Wrap
            horizontalAlignment: words.mirrored ? Text.AlignRight : Text.AlignLeft
            font.pixelSize: scene.wide ? 27 : scene.roomy ? 22 : 17
            font.bold: true
            Accessible.role: Accessible.Heading
            Accessible.name: text
        }
        Label {
            id: about
            x: scene.wide && !words.mirrored ? title.width + 24 : 0
            y: words.above + (scene.wide ? Math.max(0, (title.height - height) / 2) : title.height + 4)
            width: scene.wide ? parent.width - title.width - 24 : parent.width
            text: qsTr("Pull a corner, click near the edge or use the arrow keys. Bookiro keeps your place.")
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            horizontalAlignment: words.mirrored ? Text.AlignRight : Text.AlignLeft
            font.pixelSize: scene.roomy ? 15 : 13
        }
    }
}
