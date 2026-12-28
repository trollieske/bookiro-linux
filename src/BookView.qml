import QtQuick
import Bookiro.Playback

// A text book as pages to turn. The place in it is a letter, `at`: the first one on
// the page when the reader last turned it. It stays the same while the window,
// the type or the panels change, and the page that holds it is shown.
Item {
    id: view
    property var doc: ({})
    property var marks: []
    property string family: "serif"
    property int size: 22
    property real leading: 1.45
    property color paper: "#f6ead0"
    property color ink: "#392e20"
    property color accent: "#bef93f"
    property bool slim: false

    property double at: 0
    // The first leaf of the opening on show, -1 until there is one.
    property int opening: -1
    readonly property int part: leaves.revision >= 0 ? leaves.part(at) : 0
    readonly property int letter: leaves.revision >= 0 ? leaves.letter(at) : 0
    // Where the opening ends, to tell how much is read.
    readonly property double end: {
        const now = leaves.revision;
        return opening < 0 ? at : leaves.has(opening + sides - 1) ? leaves.to(opening + sides - 1) : leaves.to(opening + (sides > 1 && leaves.has(opening + 1) ? 1 : 0));
    }
    // The share of the book that is read, counted as in the scrolling view.
    readonly property real share: {
        const now = leaves.revision, last = leaves.part(end);
        return doc.count ? Math.min(1, (last + leaves.letter(end) / Math.max(1, doc.chunks[last].length)) / doc.count) : 0;
    }
    function reached(part, letter) {
        return leaves.raw(part, letter) < Math.max(end, at + 1);
    }
    readonly property int number: leaves.revision >= 0 ? leaves.number(opening) : 0
    readonly property alias counted: leaves.counted
    readonly property alias total: leaves.total
    readonly property bool rtl: leaves.rtl
    readonly property int sides: spread ? 2 : 1
    readonly property bool spread: body.spread
    property bool moving: true
    property var hit: null
    readonly property var chosen: slots.find(page => page.chosen && (page.parent === body.firstPage || page.parent === body.secondPage)) || null
    readonly property string selectedText: chosen ? chosen.text.selectedText : ""
    // Where the bookmarks are, and the first of them on this opening.
    readonly property var places: {
        const now = leaves.revision;
        return marks.map(m => m.page < 0 || m.end > m.start ? -1 : leaves.raw(m.page, m.start || Math.round(m.offset * (doc.chunks?.[m.page] || "").length)));
    }
    readonly property int ribbon: opening < 0 ? -1 : places.findIndex(at => at >= leaves.from(opening) && at < end)
    signal unmark(int index)
    signal moved
    // A leaf was turned, 1 onwards or -1 back, and not leafed to in one go.
    signal turned(int direction)
    signal tapped

    readonly property font face: Qt.font({ family: family, pixelSize: size })
    readonly property var ranges: {
        const now = leaves.revision;
        return marks.filter(m => m.page >= 0 && m.end > m.start).map(m => {
            const from = leaves.raw(m.page, m.start);
            return { from: from, to: from + m.end - m.start };
        });
    }

    // Goes to a letter in a part. Nothing moves until its page is laid out.
    function go(part, letter, length) {
        finish();
        at = leaves.raw(part, letter);
        hit = length ? { from: at, to: at + length } : null;
        relayout();
        settle();
    }
    function turn(direction) {
        finish();
        if (opening < 0)
            return false;
        if (!lift(direction))
            return false;
        turning.turn(direction);
        return true;
    }
    // Lays out a turn: the two sides of the leaf, and what comes to view beneath it.
    property int bound: -1
    function lift(direction) {
        const next = opening < 0 ? -1 : leaves.step(opening, direction);
        if (next < 0)
            return false;
        bound = next;
        deselect();
        const beside = leaf => leaves.has(leaf + 1) ? leaf + 1 : -1;
        const from = direction > 0 ? opening : next, to = direction > 0 ? next : opening;
        place(recto, sides > 1 ? beside(from) : from);
        place(verso, sides > 1 ? to : -2);
        place(body.firstPage, sides > 1 ? from : to);
        place(body.secondPage, sides > 1 ? beside(to) : -2);
        return true;
    }
    // The beginning or end of the chapter, or of the book.
    function edge(direction, whole) {
        finish();
        if (opening < 0)
            return;
        const there = whole ? leaves.raw(direction < 0 ? 0 : doc.count - 1, direction < 0 ? 0 : 1e9)
                            : direction < 0 ? leaves.chapterFrom(opening) : leaves.chapterTo(opening) - 1;
        const leaf = leaves.leafNow(there);
        if (leaf >= 0)
            land(leaf - leaf % 65536 % sides);
    }
    // The number of the page with a letter on it, and the way back from a number.
    function numberOf(part, letter) {
        return leaves.number(leaves.leafAt(leaves.raw(part, letter)));
    }
    function goTo(number) {
        const leaf = leaves.leafWith(number);
        if (leaf < 0)
            return;
        finish();
        land(leaf - leaf % 65536 % sides);
    }
    function finish() {
        turning.finish();
    }
    function land(leaf) {
        deselect();
        hit = null;
        at = leaves.from(leaf);
        show(leaf);
        moved();
    }
    function deselect() {
        for (let page of slots)
            page.text.deselect();
    }
    // What is selected, as a part and the letters in it.
    function selection() {
        if (!chosen)
            return null;
        const from = leaves.rawAt(chosen.leaf, chosen.text.selectionStart), to = leaves.rawAt(chosen.leaf, chosen.text.selectionEnd);
        const part = leaves.part(from), start = leaves.letter(from);
        return { page: part, start: start, end: start + to - from, text: selectedText.replace(/[\u2028\u2029\ufffc]+/g, " ").trim() };
    }

    function relayout() {
        finish();
        if (doc.chunks && width > 0 && height > 0)
            leaves.layout(face, leading, areas[0].width, areas[0].height, sides, at);
    }
    // Several of these change together, and the text is laid out once for all.
    readonly property var type: [areas, face, leading, sides]
    // Without a book this view is about to go.
    onTypeChanged: if (doc.chunks)
        Qt.callLater(relayout)
    onDocChanged: {
        opening = -1;
        at = 0;
        hit = null;
        for (let page of slots)
            page.put(-1);
        leaves.setBook(doc.chunks || [], doc.files || doc.hrefs || [], doc.styles || [], doc.images || [], !!(doc.styles || doc.hrefs));
    }
    Paginator {
        id: leaves
        onChanged: view.settle()
    }

    // Puts the page with the reader's place on show, once it is known.
    function settle() {
        if (turning.busy)
            return;
        const leaf = leaves.leafAt(at);
        if (leaf >= 0)
            show(leaf - leaf % 65536 % sides);
    }
    // Six pages of text: the opening on show, the one before and the one after.
    readonly property list<BookPage> slots: [
        Leaf {}, Leaf {}, Leaf {}, Leaf {}, Leaf {}, Leaf {}
    ]
    component Leaf: BookPage {
        parent: backstage
        width: body.pages[0].width
        height: body.pages[0].height
        area: view.insets[view.sideOf(leaf)] || view.insets[0]
        book: leaves
        face: view.face
        ink: view.ink
        marks: view.ranges
        hit: view.hit
        accent: view.accent
        marker: view.ink.hslLightness > 0.5 ? "#66f6ce70" : "#a8f6ce70"
        folio: !body.slight
    }
    property string stamp: ""
    function show(leaf) {
        const now = [leaves.edition, sides].join();
        if (stamp !== now) {
            stamp = now;
            for (let page of slots)
                page.filled = false;
        }
        opening = leaf;
        place(body.firstPage, leaf);
        place(body.secondPage, sides > 1 ? (leaves.has(leaf + 1) ? leaf + 1 : -1) : -2);
        ahead.restart();
    }
    function place(host, leaf) {
        for (let page of slots)
            if (page.parent === host && (page.leaf !== leaf || !page.filled))
                page.parent = backstage;
        // One that is there already stays, or each blank page would take another.
        if (leaf < -1 || slots.some(page => page.parent === host))
            return;
        const page = ready(leaf);
        page.parent = host;
    }
    // A page with this leaf's text, filled now unless it was.
    function ready(leaf) {
        let page = slots.find(p => p.filled && p.leaf === leaf && p.parent === backstage)
            || slots.find(p => p.filled && p.leaf === leaf && leaf >= 0);
        if (page)
            return page;
        const spare = slots.filter(p => p.parent === backstage);
        page = spare.find(p => !p.filled) || spare.reduce((a, b) => Math.abs(b.leaf - opening) > Math.abs(a.leaf - opening) ? b : a);
        page.put(leaf);
        return page;
    }
    Timer {
        id: ahead
        property bool primed: false
        interval: 60
        onTriggered: {
            for (let direction of [1, -1]) {
                if (opening < 0)
                    return;
                const next = leaves.step(opening, direction, false);
                for (let i = 0; next >= 0 && i < sides; i++)
                    if (leaves.has(next + i))
                        ready(next + i);
            }
            if (!primed) {
                primed = true;
                turning.prime();
            }
        }
    }

    readonly property alias body: body
    readonly property alias turning: turning
    // Someone has a hand on it.
    readonly property alias touched: hand.pressed
    readonly property var areas: body.pageRects
    // Where the text is on its own page, for a left and a right one.
    readonly property var insets: areas.map((a, i) => Qt.rect(a.x - body.pages[i].x, a.y - body.pages[i].y, a.width, a.height))
    function sideOf(leaf) {
        return leaf < 0 ? sides - 1 : leaf % 65536 % sides;
    }
    Item {
        id: backstage
        visible: false
    }
    BookBody {
        id: body
        objectName: "body"
        anchors.fill: parent
        paper: view.paper
        thread: view.accent
        slim: view.slim
        spread: canSpread && !slim
        mirrored: view.rtl
        measure: view.size * 30
        least: view.size * 15.5
        moving: view.moving
        share: view.share
        marked: view.ribbon >= 0
        markedPage: view.ribbon < 0 ? 0 : sideOfMark
        readonly property int sideOfMark: view.sideOf(pages.length > 1 ? leaves.leafAt(view.places[view.ribbon]) : 0)
        onRibbonClicked: view.unmark(view.ribbon)
    }

    // A leaf on its way over: what is up while it lies ahead, and what is up after.
    component Side: Item {
        id: side
        property int facing: 0
        visible: false
        width: turning.pageWidth
        height: turning.height
        BookPaper {
            anchors.fill: parent
            paper: view.paper
            side: side.facing
            corner: body.corner
        }
    }
    Side {
        id: recto
        facing: body.sideOf(view.sides - 1)
    }
    Side {
        id: verso
        facing: body.sideOf(0)
    }
    PageTurn {
        id: turning
        objectName: "turning"
        x: Math.min(...body.pages.map(p => p.x))
        y: body.pages[0].y
        width: body.pageWidth * view.sides
        height: body.pageHeight
        front: recto
        back: view.sides > 1 ? verso : null
        paper: view.paper
        spread: view.sides > 1
        mirrored: view.rtl
        animated: view.moving
        block: body.block
        foot: body.foot
        corner: body.corner
        onLanded: direction => {
            view.turned(direction);
            view.land(view.bound);
        }
        onReturned: view.show(view.opening)
    }

    // One hand for the mouse, a finger or a pen. A mouse on the text selects, a
    // finger that rests selects, anything else takes hold of the page.
    MouseArea {
        id: hand
        objectName: "hand"
        anchors.fill: parent
        hoverEnabled: true
        pressAndHoldInterval: 420
        property point down
        property string doing: ""
        property BookPage sheet: null
        property int fixed: 0
        property int fixedEnd: 0
        property int clicks: 0
        property bool finger: false
        property bool hadChosen: false
        property double then: 0
        property real was: 0
        property real speed: 0
        cursorShape: containsMouse && sheetAt(mouseX, mouseY, true) ? Qt.IBeamCursor : Qt.ArrowCursor

        function sheetAt(x, y, exact) {
            for (let host of view.sides > 1 ? [body.firstPage, body.secondPage] : [body.firstPage]) {
                for (let page of view.slots)
                    if (page.parent === host) {
                        const p = page.mapFromItem(hand, x, y);
                        if (exact ? page.onText(p.x, p.y) : page.contains(p))
                            return page;
                    }
            }
            return null;
        }
        function letter(x, y) {
            const p = sheet.mapFromItem(hand, x, y);
            return sheet.letterAt(p.x, p.y);
        }
        function grab(x, y) {
            sheet = sheetAt(x, y, true);
            if (!sheet)
                return false;
            view.deselect();
            const here = letter(x, y);
            // Between two words the nearest one is meant.
            for (let aside of [0, -1, 1, -2, 2, -3, 3]) {
                sheet.text.cursorPosition = Math.max(0, Math.min(sheet.text.length, here + aside));
                sheet.text.selectWord();
                if (/[^\s!-\/:-@\[-`{-~«»“”‘’–—…]/.test(sheet.text.selectedText))
                    break;
            }
            fixed = sheet.text.selectionStart;
            fixedEnd = sheet.text.selectionEnd;
            return true;
        }
        function reach(x, y) {
            const here = letter(x, y);
            if (fixedEnd > fixed)
                here < fixed ? sheet.text.select(fixedEnd, here) : sheet.text.select(fixed, Math.max(fixedEnd, here));
            else
                sheet.text.select(fixed, here);
        }
        onPressed: mouse => {
            body.finish();
            view.finish();
            single.stop();
            const ribbon = body.ribbonPlace;
            if (body.marked && Math.abs(mouse.x - ribbon.x - ribbon.width / 2) < 20 && Math.abs(mouse.y - ribbon.y - ribbon.height / 2) < Math.max(20, ribbon.height / 2)) {
                mouse.accepted = false;
                return;
            }
            finger = mouse.source !== Qt.MouseEventNotSynthesized;
            const near = Math.abs(mouse.x - down.x) < 8 && Math.abs(mouse.y - down.y) < 8;
            clicks = near && pace.running ? clicks + 1 : 1;
            pace.restart();
            down = Qt.point(mouse.x, mouse.y);
            doing = "";
            then = Date.now();
            was = mouse.x;
            speed = 0;
            hadChosen = !!view.chosen;
            if (!finger && clicks === 3 && sheet) {
                const at = letter(mouse.x, mouse.y), text = sheet.text.getText(0, sheet.text.length);
                const before = text.lastIndexOf("\u2029", at - 1) + 1, after = text.indexOf("\u2029", at);
                sheet.text.select(before, after < 0 ? text.length : after);
                doing = "chosen";
            }
        }
        onDoubleClicked: mouse => {
            if (!finger && grab(mouse.x, mouse.y)) {
                clicks = 2;
                pace.restart();
                doing = "select";
            }
        }
        onPressAndHold: mouse => {
            if (finger && !doing && grab(mouse.x, mouse.y)) {
                doing = "select";
                preventStealing = true;
            }
        }
        onPositionChanged: mouse => {
            if (!pressed)
                return;
            const dx = mouse.x - down.x, dy = mouse.y - down.y;
            if (!doing && Math.hypot(dx, dy) > (finger ? 14 : 5)) {
                sheet = finger ? null : sheetAt(down.x, down.y, true);
                if (sheet) {
                    view.deselect();
                    fixed = fixedEnd = letter(down.x, down.y);
                    doing = "select";
                } else {
                    const way = (dx < 0) !== view.rtl ? 1 : -1;
                    doing = Math.abs(dx) > Math.abs(dy) && view.lift(way) ? "turn" : "nothing";
                    if (doing === "turn")
                        turning.begin(way, mapToItem(turning, down));
                }
                preventStealing = true;
            }
            if (doing === "select")
                reach(mouse.x, mouse.y);
            else if (doing === "turn") {
                turning.move(mapToItem(turning, mouse.x, mouse.y));
                const now = Date.now(), since = now - then;
                if (since > 0) {
                    // Smoothed, as single events are uneven.
                    const mix = since > 80 ? 1 : 1 - Math.exp(-since / 24);
                    speed += ((mouse.x - was) / since * 1000 - speed) * mix;
                    was = mouse.x;
                    then = now;
                }
            }
        }
        onCanceled: {
            turning.release(0);
            doing = "";
            preventStealing = false;
        }
        onReleased: mouse => {
            const did = doing;
            preventStealing = false;
            if (did === "turn") {
                // Held still before it was let go, it has no speed.
                turning.release(Date.now() - then > 90 ? 0 : speed);
            } else if (!did && hadChosen)
                view.deselect();
            else if (!did) {
                const share = mouse.x / width;
                if (share < 0.2 || share > 0.8)
                    view.turn((share > 0.8) !== view.rtl ? 1 : -1);
                else if (finger || !sheetAt(mouse.x, mouse.y, true))
                    view.tapped();
                else if (clicks === 1)
                    single.restart();
            }
        }
        // A click on the text may be the first of two, which select a word.
        Timer {
            id: single
            interval: Application.styleHints.mouseDoubleClickInterval
            onTriggered: view.tapped()
        }
        Timer {
            id: pace
            interval: Application.styleHints.mouseDoubleClickInterval
        }

        // A page for each notch of a wheel, and one for each sweep over a touchpad
        // however long it is.
        property real rolled: 0
        property bool spent: false
        onWheel: wheel => {
            const across = Math.abs(wheel.angleDelta.x) > Math.abs(wheel.angleDelta.y);
            const delta = across ? wheel.angleDelta.x * (view.rtl ? -1 : 1) : wheel.angleDelta.y;
            const smooth = wheel.pixelDelta.x !== 0 || wheel.pixelDelta.y !== 0 || Math.abs(delta) % 120 !== 0;
            if (!quiet.running) {
                rolled = 0;
                spent = false;
            }
            quiet.interval = smooth ? 160 : 90;
            quiet.restart();
            if (spent && smooth)
                return;
            rolled += delta;
            if (Math.abs(rolled) >= (smooth ? 60 : 120)) {
                const direction = rolled < 0 ? 1 : -1;
                rolled = 0;
                spent = true;
                view.turn(direction);
            }
        }
        Timer {
            id: quiet
        }
    }
}
