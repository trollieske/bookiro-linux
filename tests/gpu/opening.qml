import QtQuick
import Bookiro

// A shelf and a book, to look at BookBody.qml without the rest of the app:
//   tests/gpu/run tests/gpu/opening.qml --do '0:take(1)' --shot 0,150,300,450,620
Rectangle {
    id: scene
    property bool dark: true
    property int page: 1
    readonly property var papers: [dark ? ["#0c0d0c", "#e6e8e2"] : ["#f4f3ef", "#26241f"], ["#f6ead0", "#392e20"], ["#fafafa", "#222222"], ["#181a1e", "#e4e4e4"]]
    property string covers: "file:///tmp/covers/"
    property var names: ["b0", "b1", "b2", "", "white", "black", "square", "tall", "wide"]
    property int chosen: 0
    property bool reading: false
    property bool spread: body.canSpread
    property int bar: 210
    property int head: 52
    property alias body: body
    property var titles: ["Havet under isen", "The Cartographer's Winter", "Nattoget til Vardø", "Fjellboka", "White", "Black", "Square", "Tall", "Wide"]
    color: dark ? "#0c0d0c" : "#f4f3ef"
    readonly property string words: "Isen sang under støvlene da hun gikk ut på fjorden. Ingen hadde vært her siden før krigen, og lyset lå lavt og gyllent over de stille fjellene.<br>&nbsp;&nbsp;&nbsp;– Hører du det? spurte han, og stanset.<br>&nbsp;&nbsp;&nbsp;Hun svarte ikke med en gang, for lyden var der igjen, dyp og langsom som en klokke under vann. De ble stående lenge.<br>&nbsp;&nbsp;&nbsp;"

    Component {
        id: jacketOf
        Rectangle {
            id: jacket
            property var row: null
            color: ["#28474d", "#5a3529", "#34375c", "#4a4028", "#553045"][row ? row.title.length % 5 : 0]
            radius: 3
            clip: true
            Text {
                anchors.centerIn: parent
                width: parent.width - 24
                text: jacket.row ? jacket.row.title : ""
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
                font.family: "serif"
                font.pixelSize: Math.max(15, Math.round(jacket.width / 9))
                color: "#fff0d6"
            }
            Image {
                anchors.fill: parent
                source: jacket.row ? jacket.row.cover : ""
                sourceSize.width: 400
                asynchronous: true
                fillMode: Image.PreserveAspectCrop
            }
        }
    }
    function rowOf(i) {
        return { title: titles[i], cover: names[i] ? covers + names[i] + ".png" : "" };
    }
    function placeOf(i) {
        const item = shelf.itemAt(i);
        const at = item.mapToItem(scene, 0, 0);
        return Qt.rect(at.x, at.y, item.width, item.height);
    }
    function show(i) {
        chosen = i;
        reading = true;
    }
    function take(i) {
        const at = placeOf(i);
        show(i);
        body.open(at, rowOf(i));
    }
    function put() {
        body.close(() => {
            reading = false;
            return placeOf(chosen);
        }, true);
    }
    Rectangle {
        width: scene.bar
        height: parent.height
        x: body.mirrored ? parent.width - width : 0
        color: Qt.tint(scene.color, scene.dark ? "#0dffffff" : "#0a000000")
    }
    Grid {
        id: shelfGrid
        visible: !scene.reading
        x: (body.mirrored ? 0 : scene.bar) + 28
        y: 80
        columns: Math.max(1, Math.floor((scene.width - scene.bar - 28) / 200))
        spacing: 24
        Repeater {
            id: shelf
            model: scene.names.length
            Loader {
                required property int index
                width: 172
                height: 251
                sourceComponent: jacketOf
                onLoaded: item.row = scene.rowOf(index)
            }
        }
    }
    BookBody {
        id: body
        visible: scene.reading
        x: mirrored ? 0 : scene.bar
        y: scene.head
        width: parent.width - scene.bar
        height: parent.height - scene.head
        stage: scene
        shelf: shelfGrid
        ground: scene.color
        jacket: jacketOf
        row: scene.reading ? scene.rowOf(scene.chosen) : null
        cover: row ? row.cover : ""
        cloth: ["#28474d", "#5a3529", "#34375c", "#4a4028", "#553045"][row ? row.title.length % 5 : 0]
        paper: scene.papers[scene.page][0]
        spread: scene.spread
        share: 0.42
        marked: true
    }
    // --set warm=true: the first book after a start, once the shelf has been at rest.
    property bool warm: false
    BookWarmth {
        objectName: "warmth"
        stage: scene
        jacket: jacketOf
        paper: body.paper
        wanted: scene.warm && !scene.reading
    }
    component Words: Text {
        property int n
        readonly property rect paper: body.pages[n] || Qt.rect(0, 0, 1, 1)
        readonly property rect place: body.pageRects[n] || Qt.rect(0, 0, 1, 1)
        x: place.x - paper.x
        y: place.y - paper.y
        width: place.width
        height: Math.floor(place.height / 32) * 32
        clip: true
        text: scene.words.repeat(9)
        wrapMode: Text.Wrap
        horizontalAlignment: Text.AlignJustify
        lineHeight: 32
        lineHeightMode: Text.FixedHeight
        font.family: "serif"
        font.pixelSize: 21
        color: scene.papers[scene.page][1]
        visible: n < body.pages.length
    }
    Words { parent: body.firstPage; n: 0 }
    Words { parent: body.secondPage; n: 1 }
}
