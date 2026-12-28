import QtQuick
import Bookiro

// A spread or a page to turn, with made-up text:
//   tests/gpu/run tests/gpu/turn.qml --do '0:turn(1)' --shot 0,100,200 --strip 3
Rectangle {
    id: scene
    property int tint: 2
    property bool spread: true
    property bool mirrored: false
    property int spot: 0
    property bool under: true
    readonly property var tints: [["#0b0c0c", "#e8e8e8"], ["#f6ead0", "#392e20"], ["#fafafa", "#222222"], ["#181a1e", "#e4e4e4"], ["#000000", "#cccccc"]]
    readonly property color paper: tints[tint][0]
    readonly property color ink: tints[tint][1]
    readonly property bool bright: paper.hslLightness > 0.5
    readonly property alias leaf: leaf
    property string said: ""
    color: bright ? "#d9d4cb" : "#050606"

    component Sheet: Rectangle {
        property int number: 0
        width: desk.pageWidth
        height: desk.height
        color: scene.paper
        visible: false
        Text {
            x: 64
            y: 60
            width: parent.width - 128
            height: parent.height - 130
            clip: true
            wrapMode: Text.Wrap
            textFormat: Text.RichText
            horizontalAlignment: Text.AlignJustify
            font.family: "serif"
            font.pixelSize: 18
            lineHeight: 1.35
            color: scene.ink
            text: {
                const words = "the harbour lay quiet and a boat came in under grey light with nets still wet from the night before while somebody on the quay sang low about snow and bread and the long road home".split(" ");
                let out = parent.number % 3 ? "" : "<h2>Chapter " + parent.number + "</h2>";
                for (let p = 0; p < 6; ++p) {
                    let line = "";
                    for (let i = 0; i < 58; ++i) line += words[(i * (parent.number % 5 + 3) + p * 7 + parent.number) % words.length] + " ";
                    out += "<p>" + line.charAt(0).toUpperCase() + line.slice(1).trim() + ".</p>";
                }
                return out;
            }
        }
        Text {
            anchors { bottom: parent.bottom; bottomMargin: 30; horizontalCenter: parent.horizontalCenter }
            text: parent.number
            color: scene.ink
            opacity: 0.6
            font.pixelSize: 13
        }
    }
    Item {
        id: desk
        readonly property real pageWidth: scene.spread ? width / 2 : width
        x: scene.spread ? 60 : Math.round(scene.width / 2 - width / 2)
        y: 50
        width: scene.spread ? scene.width - 120 : Math.min(scene.width - 80, 620)
        height: scene.height - 100
        Repeater {
            id: sheets
            model: 8
            Sheet { required property int index; number: index + 10 }
        }
        PageTurn {
            id: leaf
            anchors.fill: parent
            z: 1
            paper: scene.paper
            spread: scene.spread
            mirrored: scene.mirrored
            onLanded: direction => { scene.spot += direction * scene.step; scene.said += "landed " + direction + " "; scene.lay(); }
            onReturned: { scene.said += "returned "; scene.lay(); }
        }
    }
    readonly property int step: spread ? 2 : 1
    // The pages lying in the book: at rest, or beneath a leaf going one way.
    function lay(way) {
        const here = 2 + spot;
        const shown = !spread ? [way > 0 ? here + 1 : here] : way > 0 ? [here, here + 3] : way < 0 ? [here - 2, here + 1] : [here, here + 1];
        for (let i = 0; i < sheets.count; ++i) {
            const at = shown.indexOf(i), sheet = sheets.itemAt(i);
            sheet.visible = at >= 0;
            if (at >= 0) sheet.x = spread && (at === 1) !== mirrored ? desk.pageWidth : 0;
        }
    }
    function ready(way) {
        const here = 2 + spot;
        leaf.front = sheets.itemAt(spread ? (way > 0 ? here + 1 : here - 1) : way > 0 ? here : here - 1);
        leaf.back = spread ? sheets.itemAt(way > 0 ? here + 2 : here) : null;
        lay(way);
    }
    function prime() { ready(1); lay(); leaf.prime(); }
    function press(way) { leaf.finish(); ready(way); leaf.prepare(); }
    function turn(way) { leaf.finish(); ready(way); leaf.turn(way); }
    function begin(way, x, y) { if (leaf.phase !== -2) { leaf.finish(); ready(way); } leaf.begin(way, Qt.point(x * leaf.width, y * leaf.height)); }
    function move(x, y) { leaf.move(Qt.point(x * leaf.width, y * leaf.height)); }
    Component.onCompleted: lay()
}
