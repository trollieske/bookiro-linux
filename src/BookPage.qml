import QtQuick

// The print on one page of a book: ordinary text, sharp at any size, with
// highlights behind it and pictures in their places. It has no paper of its own.
Item {
    id: sheet
    required property var book      // the Paginator
    property int leaf: -1
    property rect area
    property font face
    property color ink
    property color marker
    property color accent
    property var marks: []          // [{ from, to }] counted from the start of the book
    property var hit: null
    property bool folio: true
    property bool filled: false
    property real measure: 100
    property var pictures: []
    readonly property alias text: letters
    readonly property bool chosen: letters.selectionEnd > letters.selectionStart

    function put(which) {
        if (filled && which === leaf)
            return;
        letters.deselect();
        leaf = which;
        filled = true;
        measure = book.measure;
        pictures = book.show(letters.textDocument, which);
        paint();
    }
    function paint() {
        const from = book.from(leaf), to = book.to(leaf);
        const found = [];
        const add = (stretch, color) => {
            if (stretch && stretch.to > from && stretch.from < to)
                for (let place of book.rects(letters.textDocument, leaf, stretch.from, stretch.to))
                    found.push({ at: place, color: color });
        };
        if (leaf >= 0) {
            for (let mark of marks)
                add(mark, marker);
            add(hit, Qt.alpha(accent, 0.38));
        }
        bands.model = found;
    }
    onMarksChanged: if (filled)
        paint()
    onHitChanged: if (filled)
        paint()
    onMarkerChanged: if (filled)
        paint()

    // The letter nearest a point on the page.
    function letterAt(x, y) {
        return letters.positionAt(x - letters.x, Math.max(0, Math.min(letters.contentHeight - 1, y - letters.y)));
    }
    function onText(x, y) {
        return leaf >= 0 && x > letters.x - 12 && x < letters.x + letters.width + 12 && y > letters.y - 6 && y < letters.y + letters.contentHeight + 6;
    }

    Item {
        x: sheet.area.x
        y: sheet.area.y
        Repeater {
            id: bands
            Rectangle {
                required property var modelData
                x: modelData.at.x - 1
                y: modelData.at.y
                width: modelData.at.width + 2
                height: modelData.at.height
                radius: 2
                color: modelData.color
            }
        }
    }
    TextEdit {
        id: letters
        objectName: "print"
        x: sheet.area.x
        y: sheet.area.y
        // The width this text was laid out for, also while the window is dragged.
        width: sheet.measure
        readOnly: true
        activeFocusOnPress: false
        selectByMouse: false
        persistentSelection: true
        textFormat: TextEdit.RichText
        wrapMode: Text.Wrap
        font: sheet.face
        color: sheet.ink
        selectionColor: Qt.alpha(sheet.accent, 0.35)
        selectedTextColor: sheet.ink
    }
    Item {
        x: sheet.area.x
        y: sheet.area.y
        Repeater {
            model: sheet.pictures
            Image {
                required property var modelData
                x: modelData.at.x
                y: modelData.at.y
                width: modelData.at.width
                height: modelData.at.height
                source: modelData.source
                sourceSize: Qt.size(Math.ceil(width * Screen.devicePixelRatio), 0)
                asynchronous: true
                mipmap: true
            }
        }
    }
    Text {
        visible: sheet.folio && sheet.leaf >= 0
        anchors.horizontalCenter: parent.left
        anchors.horizontalCenterOffset: sheet.area.x + sheet.area.width / 2
        y: Math.round(sheet.area.y + sheet.area.height + (sheet.height - sheet.area.y - sheet.area.height - height) * 0.4)
        text: book.revision >= 0 && book.counted ? book.number(sheet.leaf) : ""
        font.family: sheet.face.family
        font.pixelSize: Math.max(11, Math.min(14, sheet.face.pixelSize * 0.6))
        color: Qt.alpha(sheet.ink, 0.6)
        Accessible.ignored: true
    }
}
