import QtQuick
import Bookiro.Playback

// The book around the text: boards, the block of pages and the ribbon. The
// pages themselves are firstPage and secondPage, which hold the text. At rest
// nothing here moves or is captured. The cover that lifts from the shelf and
// swings open exists only while it does so.
Item {
    id: root

    property var row: null
    property url cover
    // Draws the front of row at any size: Jacket in Main.qml.
    property Component jacket: null
    property color paper: "#fafafa"
    // Its colour until the cover's own is known, and without a cover.
    property color cloth: "#28474d"
    // The theme's accent, for the ribbon of a book without a colour.
    property color thread: "#b7e000"
    property real share: 0
    property bool spread: false
    property bool mirrored: false
    // No book around the text at all.
    property bool quiet: false
    // Small windows and the compact panel: every pixel to the page.
    property bool slim: false
    // Width of a line of text: what reads best, and the least two pages may have.
    property int measure: 640
    property int least: 400
    property bool marked: false
    property int markedPage: pages.length - 1
    property bool moving: true
    // Milliseconds from the shelf until it lies open.
    property int takes: 480
    // Covers the whole window. The book flies home across it.
    property Item stage: null

    // What is on show before the book, and the colour behind it. It fades as the
    // cover leaves it, and comes back the same way.
    property Item shelf: null
    property color ground: "#0c0d0c"

    signal ribbonClicked
    signal opened
    signal closed

    // Where the paper is and where text may go, in reading order. The window
    // decides, never the place in the book, so a turn can't move a line.
    readonly property bool slight: !quiet && (slim || width < 560 || height < 460)
    readonly property int lip: quiet || slight ? 0 : 6
    readonly property int block: quiet ? 0 : slight ? 4 : Math.max(12, Math.min(20, Math.round(width * 0.014)))
    // The same leaves at the foot, seen more from above.
    readonly property int foot: quiet ? 0 : slight ? 3 : Math.round(block * 0.65)
    readonly property real corner: quiet ? 0 : slight ? 3 : 6
    readonly property int air: quiet || slight ? 0 : Math.max(10, Math.round(Math.min(width, height) * 0.022))
    readonly property int pageHeight: Math.max(1, Math.round(height - 2 * (air + lip) - foot))
    readonly property int room: Math.max(1, width - 2 * (air + lip + block))
    // The shape of a book, unless a low window would make the lines too short.
    readonly property int widest: Math.floor(Math.max(pageHeight / 1.25, measure * 0.8))
    readonly property int pageWidth: {
        const each = Math.floor(spread ? room / 2 : room);
        return quiet || slight ? each : Math.min(each, widest, Math.ceil(measure / 0.79));
    }
    readonly property bool canSpread: !slight && height >= 420 && lineOf(Math.min(Math.floor(room / 2), widest)) >= least
    readonly property int startX: Math.round((width - pageWidth * (spread ? 2 : 1)) / 2)
    readonly property var pages: {
        const all = [Qt.rect(startX, air + lip, pageWidth, pageHeight)];
        if (spread)
            all.push(Qt.rect(startX + pageWidth, air + lip, pageWidth, pageHeight));
        return mirrored ? all.reverse() : all;
    }
    // Wider at the outer edge than by the spine, and widest at the foot.
    readonly property var pageRects: pages.map((page, i) => {
        const small = quiet || slight;
        const top = Math.round(Math.max(small ? 12 : 26, page.height * (small ? 0.02 : 0.065)));
        const below = Math.round(small ? Math.max(14, page.height * 0.025) : Math.max(44, page.height * 0.085));
        const inner = innerOf(page.width), line = Math.max(1, Math.min(measure, lineOf(page.width)));
        const spare = page.width - inner - outerOf(page.width) - line;
        return Qt.rect(page.x + (sideOf(i) < 0 ? page.width - inner - line : inner) + Math.round(spare / 2) * (sideOf(i) < 0 ? -1 : 1), page.y + top, line, Math.max(1, page.height - top - below));
    })
    function innerOf(w) {
        return Math.round(quiet || slight ? Math.max(18, w * 0.05) : Math.max(34, w * 0.095));
    }
    function outerOf(w) {
        return Math.round(quiet || slight ? Math.max(18, w * 0.05) : Math.max(36, w * 0.115));
    }
    function lineOf(w) {
        return w - innerOf(w) - outerOf(w);
    }
    readonly property alias firstPage: first
    readonly property alias secondPage: second
    readonly property rect ribbonPlace: Qt.rect(ribbon.x, ribbon.y, ribbon.width, ribbon.height)
    readonly property int toward: mirrored ? -1 : 1
    function sideOf(i) {
        return quiet ? 0 : (spread && i === 0 ? -1 : 1) * toward;
    }

    // The boards take the cover's colour, kept away from black and white so
    // they read as cloth against any desktop.
    property color dye: cloth
    readonly property color board: Qt.hsla(Math.max(0, dye.hslHue), Math.min(0.36, dye.hslSaturation), Math.max(0.2, Math.min(0.36, dye.hslLightness)), 1)
    // The ribbon belongs to the binding: the same hue, a step away from the paper.
    readonly property color silk: {
        const dark = 0.299 * paper.r + 0.587 * paper.g + 0.114 * paper.b < 0.45;
        const hue = dye.hslSaturation > 0.08 ? dye.hslHue : thread.hslHue;
        return Qt.hsla(Math.max(0, hue), 0.34, dark ? 0.54 : 0.36, 1);
    }
    readonly property color endpaper: Qt.tint(paper, Qt.alpha(board, 0.34))
    readonly property real dpr: Screen.devicePixelRatio
    property url dyed
    CoverTint {
        id: tint
        onToned: (file, color) => {
            if (file.toString() !== root.cover.toString())
                return;
            root.dye = color;
            root.dyed = file;
        }
    }
    function colour() {
        if (dyed.toString() === cover.toString() && cover.toString())
            return;
        dye = cloth;
        dyed = "";
        if (!quiet && cover.toString())
            tint.ask(cover);
    }
    onCoverChanged: colour()
    onClothChanged: colour()
    onQuietChanged: colour()

    // One clock for all of it: 0 is on the shelf, 1 lies open.
    property real t: 1
    property bool homeward: false
    property bool fading: false
    property rect from
    property var arrived: null
    readonly property bool busy: clock.running || away.running || fade.running || waiting || homing || posing
    // Held still at one moment of the way, by hold().
    property bool posing: false
    property bool waiting: false
    readonly property bool still: !busy
    function soft(v) {
        v = Math.max(0, Math.min(1, v));
        return v * v * (3 - 2 * v);
    }
    function landing(v) {
        return 1 - Math.pow(1 - Math.max(0, Math.min(1, v)), 3);
    }
    readonly property real grown: landing(t / 0.42)
    readonly property real swing: soft((t - 0.22) / 0.52)
    readonly property real leaf: soft((t - 0.28) / 0.68)
    readonly property bool able: moving && GraphicsInfo.api > GraphicsInfo.OpenVG && width > 0

    function open(rect, item) {
        finish();
        if (item !== undefined)
            row = item;
        if (!moving || GraphicsInfo.api <= GraphicsInfo.OpenVG) {
            opened();
            return;
        }
        fading = !rect || !(rect.width > 0) || !stage;
        homeward = false;
        if (fading) {
            fade.from = 0;
            fade.to = 1;
            fade.restart();
            return;
        }
        t = 0;
        takeoff = rect;
        scenery.show(false);
        waiting = true;
    }
    // Shows the book at one moment of opening, for BookWarmth. finish() ends it.
    function hold(at) {
        if (!posing) {
            from = Qt.rect(0, 0, shut.width / 3, shut.height / 3);
            scenery.show(false);
            scenery.opacity = 0.5;
        }
        posing = true;
        t = at;
    }
    // done() runs once the book is shut: it brings the shelf back and may return
    // the cover's place there, or a function that finds it once the shelf has been
    // laid out. Nothing when it is out of view.
    function close(done, likely) {
        finish();
        if (!able || !stage) {
            if (done)
                done();
            closed();
            return;
        }
        arrived = done || null;
        homeward = true;
        fading = !likely;
        if (fading) {
            fade.from = 1;
            fade.to = 0;
            fade.restart();
        } else {
            from = Qt.rect(0, 0, 0, 0);
            clock.from = 1;
            clock.to = 0.22;
            clock.duration = 180;
            clock.restart();
        }
    }
    // Where a book's front shows in the window, the largest if there are several,
    // or nothing when it is scrolled away. Looks inside within first.
    function find(key, within) {
        let best = Qt.rect(0, 0, 0, 0);
        const look = (item, area) => {
            if (!item.visible || item === root || item === flight || !item.opacity)
                return;
            const front = item.large !== undefined && item.row !== undefined;
            if (item.clip || front) {
                const at = item.mapToItem(stage, 0, 0);
                const x = Math.max(area.x, at.x), y = Math.max(area.y, at.y);
                const seen = Qt.rect(x, y, Math.min(area.right, at.x + item.width) - x, Math.min(area.bottom, at.y + item.height) - y);
                if (front) {
                    if (item.row && item.row.key === key && seen.width > 0 && seen.height > item.height * 0.4 && item.width > best.width)
                        best = Qt.rect(at.x, at.y, item.width, item.height);
                    return;
                }
                if (seen.width <= 0 || seen.height <= 0)
                    return;
                area = seen;
            }
            for (const child of item.children)
                look(child, area);
        };
        if (!stage)
            return best;
        const all = Qt.rect(0, 0, stage.width, stage.height);
        if (within)
            look(within, all);
        if (!best.width)
            look(stage, all);
        return best;
    }
    // Reading never waits for any of it.
    function finish() {
        if (!busy)
            return;
        waiting = false;
        posing = false;
        clock.stop();
        fade.stop();
        away.stop();
        settle();
    }
    function settle() {
        const done = arrived, back = homeward;
        arrived = null;
        homing = false;
        homeward = false;
        fading = false;
        inner.opacity = 1;
        t = 1;
        flight.active = false;
        curtain.stop();
        scenery.active = false;
        if (done)
            done();
        if (back)
            closed();
        else
            opened();
    }
    property rect takeoff
    Connections {
        target: root.waiting ? root.Window.window : null
        // The page has been laid out and is about to be drawn for the first time.
        function onAfterAnimating() {
            if (root.width <= 0)
                return;
            root.from = root.mapFromItem(root.stage, root.takeoff);
            scenery.place = root.mapFromItem(root.stage, scenery.place);
            clock.from = 0;
            clock.to = 1;
            clock.duration = root.takes;
            clock.start();
            curtain.start();
            root.waiting = false;
        }
    }
    property bool homing: false
    Connections {
        target: root.homing ? root.stage.Window.window : null
        function onAfterAnimating() {
            const place = typeof clock.home === "function" ? clock.home() : clock.home;
            clock.home = null;
            if (!place || !(place.width > 0)) {
                root.settle();
                return;
            }
            scenery.show(true);
            curtain.start();
            flight.end = place;
            away.start();
            root.homing = false;
        }
    }
    NumberAnimation {
        id: clock
        property var home: null
        target: root
        property: "t"
        onFinished: {
            if (!root.homeward) {
                root.settle();
                return;
            }
            const done = root.arrived;
            root.arrived = null;
            const start = root.mapToItem(root.stage, root.shut);
            // done() closes the book, and the row goes with it.
            flight.begin = start;
            flight.row = root.row;
            flight.picture = root.cover;
            home = done ? done() : null;
            if (!home) {
                root.settle();
                return;
            }
            // Until the shelf has been laid out again.
            flight.end = start;
            flight.active = true;
            root.homing = true;
        }
    }
    NumberAnimation {
        id: away
        target: flight
        property: "way"
        from: 0
        to: 1
        duration: 220
        easing.type: Easing.InOutCubic
        onFinished: root.settle()
    }
    // One picture of the shelf, taken as it goes and dropped 120 ms later. Coming
    // back it is the shelf itself, under a cloth of the background.
    Loader {
        id: scenery
        property rect place
        property bool bare: false
        function show(empty) {
            if (!root.shelf)
                return;
            bare = empty;
            place = root.shelf.mapToItem(root.stage, Qt.rect(0, 0, root.shelf.width, root.shelf.height));
            opacity = 1;
            active = true;
        }
        parent: bare ? root.stage : root
        z: bare ? 999 : 0
        x: place.x
        y: place.y
        active: false
        sourceComponent: Rectangle {
            width: scenery.place.width
            height: scenery.place.height
            color: root.ground
            ShaderEffectSource {
                anchors.fill: parent
                visible: !scenery.bare
                sourceItem: scenery.bare ? null : root.shelf
                live: false
            }
        }
    }
    NumberAnimation {
        id: curtain
        target: scenery
        property: "opacity"
        from: 1
        to: 0
        duration: 120
        onFinished: scenery.active = false
    }
    NumberAnimation {
        id: fade
        target: inner
        property: "opacity"
        duration: 130
        onFinished: root.settle()
    }

    // The closed book: the board on the far side of the spine, in the middle.
    readonly property rect front: Qt.rect(mirrored ? hinge - pageWidth - block - lip : hinge, air, pageWidth + block + lip, pageHeight + foot + 2 * lip)
    readonly property int hinge: spread ? startX + pageWidth : mirrored ? startX + pageWidth : startX
    readonly property rect shut: Qt.rect(Math.round((width - front.width) / 2), front.y, front.width, front.height)
    // Where that board is now. The rest of the book hangs on to it.
    readonly property rect pose: {
        const x = shut.x + (front.x - shut.x) * swing;
        if (homeward || grown >= 1)
            return Qt.rect(x, front.y, front.width, front.height);
        const mix = (a, b) => a + (b - a) * grown;
        return Qt.rect(mix(from.x, x), mix(from.y, front.y), mix(from.width, front.width), mix(from.height, front.height));
    }
    readonly property real sx: pose.width / Math.max(1, front.width)
    readonly property real sy: pose.height / Math.max(1, front.height)

    // Turns an item round the spine, seen from four page widths away.
    component Hinged: Matrix4x4 {
        property real at
        property real middle
        property real angle
        property int out: 1
        readonly property real k: out * Math.sin(angle) / (4 * root.pageWidth)
        readonly property real c: Math.cos(angle)
        matrix: Qt.matrix4x4(c - at * k, 0, 0, at * (1 + at * k) - at * c,
                             -middle * k, 1, 0, middle * at * k,
                             0, 0, 1, 0,
                             -k, 0, 0, 1 + at * k)
    }

    component Strip: ShaderEffect {
        required property Edges pile
        property point origin
        property real side: pile.side
        property real dpr: root.dpr
        property real corner: pile.behind ? 0 : root.corner
        property size size: Qt.size(width, height)
        property size page: Qt.size(pile.behind ? 0 : root.pageWidth, root.pageHeight)
        property size deep: pile.deep
        property color paper: root.paper
        fragmentShader: "qrc:/Bookiro/shaders/leaves.frag.qsb"
    }
    // The edges of all the leaves on one side, beside the page and below it.
    component Edges: Item {
        id: edges
        property int side: 1
        property real part: 0
        readonly property real heap: 0.3 + 0.7 * Math.max(0, Math.min(1, part))
        readonly property size deep: Qt.size(Math.max(1, root.block * heap), Math.max(1, root.foot * heap))
        // On its own, a page has the leaves before it folded away behind the spine.
        readonly property bool behind: !root.spread && side !== root.toward
        readonly property real bright: 0.299 * root.paper.r + 0.587 * root.paper.g + 0.114 * root.paper.b
        readonly property bool drawn: GraphicsInfo.api > GraphicsInfo.OpenVG
        readonly property int spine: root.spread ? root.hinge : side > 0 ? root.startX : root.startX + root.pageWidth
        visible: root.block > 0
        Loader {
            active: edges.drawn && edges.visible
            sourceComponent: Item {
                Strip {
                    pile: edges
                    id: beside
                    origin: Qt.point(page.width - corner, 0)
                    width: root.block + corner
                    height: root.pageHeight + root.foot
                    x: edges.behind ? (edges.side > 0 ? root.startX + root.pageWidth : root.startX - width) : edges.side > 0 ? edges.spine + origin.x : edges.spine - origin.x - width
                    y: root.air + root.lip
                }
                Strip {
                    pile: edges
                    visible: !edges.behind
                    width: Math.max(1, root.pageWidth - corner)
                    height: root.foot
                    origin: Qt.point(0, root.pageHeight)
                    x: edges.side > 0 ? edges.spine : edges.spine - width
                    y: beside.y + root.pageHeight
                }
            }
        }
        // The same without a graphics chip, in plain lines.
        Loader {
            active: !edges.drawn && edges.visible
            sourceComponent: Rectangle {
                x: edges.behind ? (edges.side > 0 ? root.startX + root.pageWidth : root.startX - width) : edges.side > 0 ? edges.spine : edges.spine - width
                y: root.air + root.lip
                width: Math.round((edges.behind ? 0 : root.pageWidth) + edges.deep.width)
                height: Math.round(root.pageHeight + (edges.behind ? 0 : edges.deep.height))
                color: edges.bright > 0.35 ? Qt.darker(root.paper, 1.06) : Qt.tint(root.paper, "#30ffffff")
                Repeater {
                    model: Math.max(1, Math.floor(edges.deep.width / 2))
                    Rectangle {
                        required property int index
                        x: edges.side > 0 ? parent.width - 1 - index * 2 : index * 2
                        width: 1
                        height: parent.height
                        color: edges.bright > 0.35 ? Qt.darker(root.paper, 1.3) : Qt.tint(root.paper, "#0cffffff")
                    }
                }
            }
        }
    }
    component Board: Rectangle {
        color: root.board
        radius: 3
        border.width: 1
        border.color: Qt.darker(root.board, 1.35)
    }
    // The front of the book at any size, exactly as it stands on the shelf.
    component Front: Item {
        id: face
        // The stretch the parents put on it, taken out of the picture again.
        property var row: root.row
        property url picture: root.cover
        property real across: 1
        property real down: 1
        clip: false
        Board { anchors.fill: parent }
        Loader {
            width: face.width
            height: face.height * face.down / face.across
            transform: Scale { yScale: face.across / face.down }
            sourceComponent: root.jacket
            onLoaded: item.row = Qt.binding(() => face.row)
            Image {
                anchors.fill: parent
                z: 1
                source: face.width * root.dpr > 480 ? face.picture : ""
                sourceSize.width: Math.min(1200, Math.round(face.width * root.dpr))
                asynchronous: true
                fillMode: Image.PreserveAspectCrop
            }
        }
        // The groove along the hinge.
        Rectangle {
            x: root.mirrored ? parent.width - width : 0
            width: Math.round(parent.width * 0.045)
            height: parent.height
            rotation: root.mirrored ? 180 : 0
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0; color: "#2affffff" }
                GradientStop { position: 0.35; color: "#08ffffff" }
                GradientStop { position: 0.7; color: "#38000000" }
                GradientStop { position: 1; color: "#00000000" }
            }
        }
    }
    component Shadow: Item {
        property real strength: 1
        Repeater {
            model: root.air ? 7 : 0
            Rectangle {
                required property int index
                anchors.fill: parent
                anchors.margins: -index - 1
                anchors.topMargin: 1 - index
                anchors.bottomMargin: -index - 3
                radius: 4 + index
                color: "transparent"
                border.width: 2
                border.color: Qt.rgba(0, 0, 0, 0.13 * parent.strength * Math.pow(1 - index / 7, 1.6))
            }
        }
    }

    Item {
        id: inner
        width: root.width
        height: root.height
        transform: root.busy && !root.fading ? placed : []
        Matrix4x4 {
            id: placed
            matrix: Qt.matrix4x4(root.sx, 0, 0, root.pose.x - root.front.x * root.sx,
                                 0, root.sy, 0, root.pose.y - root.front.y * root.sy,
                                 0, 0, 1, 0, 0, 0, 0, 1)
        }
        readonly property real coverAngle: Math.PI * root.swing
        readonly property real leafAngle: Math.PI * root.leaf
        readonly property bool whole: root.still || root.fading
        readonly property real farX: root.mirrored ? root.hinge : root.hinge - root.front.width
        // The outer rectangle of what is on the table.
        readonly property real reach: whole ? 1 : Math.max(0, -Math.cos(coverAngle))
        readonly property int span: root.spread ? 2 * root.front.width : root.pageWidth + 2 * (root.block + root.lip)

        Shadow {
            x: root.mirrored ? root.front.x : root.front.x + root.front.width - width
            y: root.front.y
            width: root.front.width + (inner.span - root.front.width) * inner.reach
            height: root.front.height
        }
        // Boards. A single page shows the lip of the one behind it.
        Board {
            visible: root.lip > 0
            x: root.spread ? root.front.x : root.mirrored || inner.whole ? root.startX - root.block - root.lip : root.front.x
            y: root.front.y
            width: root.spread || !inner.whole ? root.front.width : inner.span
            height: root.front.height
        }
        // Alone, a page has nothing beside it to land on, so the cover leaves
        // through the edge of the reading area.
        Item {
            width: root.width
            height: root.height
            clip: !root.spread && !inner.whole
            Item {
                id: farBoard
                visible: inner.whole ? root.spread && root.lip > 0 : inner.coverAngle > Math.PI / 2
                x: inner.farX
                y: root.front.y
                width: root.front.width
                height: root.front.height
                // One page has no room beside it, so there the cover leaves.
                opacity: root.spread || inner.whole ? 1 : 1 - root.soft((root.swing - 0.75) / 0.25)
                transform: inner.whole ? [] : farHinge
                Hinged {
                    id: farHinge
                    at: root.hinge - farBoard.x
                    middle: root.height / 2 - farBoard.y
                    angle: Math.PI - inner.coverAngle
                    out: -root.toward
                }
                Board { anchors.fill: parent }
                Rectangle {
                    visible: !inner.whole
                    anchors.fill: parent
                    anchors.margins: root.lip
                    color: root.endpaper
                    // Gone by the time the leaf is down, so nothing jumps.
                    opacity: root.spread ? 1 - root.soft((root.leaf - 0.65) / 0.3) : 1
                }
                Rectangle {
                    visible: !inner.whole
                    anchors.fill: parent
                    color: "#000000"
                    opacity: 0.3 * Math.sin(inner.coverAngle)
                }
            }
            // The page on the cover's side, which follows it over.
            Item {
                id: farSide
                visible: inner.whole || inner.leafAngle > Math.PI / 2
                width: root.width
                height: root.height
                opacity: root.spread || inner.whole ? 1 : 1 - root.soft((root.leaf - 0.75) / 0.25)
                transform: inner.whole ? [] : sideHinge
                Hinged {
                    id: sideHinge
                    at: root.hinge
                    middle: root.height / 2
                    angle: Math.PI - inner.leafAngle
                    out: -root.toward
                }
                Edges {
                    side: -root.toward
                    part: root.share
                }
                BookPaper {
                    corner: root.corner
                    visible: !root.spread && !inner.whole
                    x: root.mirrored ? root.hinge : root.hinge - width
                    y: root.air + root.lip
                    width: root.pageWidth
                    height: root.pageHeight
                    paper: root.paper
                    side: -root.toward
                }
            }
        }
        Edges {
            side: root.toward
            part: 1 - root.share
        }
        Item {
            id: second
            objectName: "secondPage"
            visible: root.spread
            readonly property rect place: root.pages[1] || Qt.rect(0, 0, 0, 0)
            x: place.x
            y: place.y
            width: place.width
            height: place.height
            BookPaper {
                corner: root.corner
                anchors.fill: parent
                paper: root.paper
                side: root.sideOf(1)
            }
        }
        Item {
            id: first
            objectName: "firstPage"
            readonly property rect place: root.pages[0]
            visible: !root.spread || farSide.visible
            x: place.x
            y: place.y
            width: place.width
            height: place.height
            transform: root.spread && !inner.whole ? firstHinge : []
            Hinged {
                id: firstHinge
                at: root.hinge - first.x
                middle: root.height / 2 - first.y
                angle: Math.PI - inner.leafAngle
                out: -root.toward
            }
            BookPaper {
                corner: root.corner
                anchors.fill: parent
                paper: root.paper
                side: root.sideOf(0)
            }
        }
        // The ribbon hangs over the head of the page.
        Item {
            id: ribbon
            objectName: "ribbon"
            readonly property rect page: root.pages[Math.max(0, Math.min(root.pages.length - 1, root.markedPage))]
            readonly property int side: root.sideOf(root.markedPage) || root.toward
            readonly property real drop: Math.round(Math.max(20, Math.min(46, page.height * 0.055)))
            visible: root.marked && inner.whole
            width: root.slight || root.quiet ? 11 : 15
            height: drop
            // In the outer margin, clear of the text.
            readonly property real inset: root.slight || root.quiet ? 4 : Math.max(16, page.width * 0.05)
            x: Math.round(side > 0 ? page.x + page.width - width - inset : page.x + inset)
            y: page.y - (root.lip ? 2 : 0)
            clip: true
            Repeater {
                model: 2
                Rectangle {
                    required property int index
                    x: index * ribbon.width / 2
                    y: -ribbon.width
                    width: ribbon.width / 2
                    height: ribbon.height + ribbon.width / 2
                    color: index ? Qt.darker(root.silk, 1.1) : root.silk
                    antialiasing: true
                    transform: Matrix4x4 {
                        readonly property real lean: index ? 1 : -1
                        matrix: Qt.matrix4x4(1, 0, 0, 0, lean, 1, 0, lean < 0 ? ribbon.width / 2 : 0, 0, 0, 1, 0, 0, 0, 0, 1)
                    }
                }
            }
        }
        MouseArea {
            visible: ribbon.visible
            x: ribbon.x - (width - ribbon.width) / 2
            y: ribbon.page.y
            width: 40
            height: Math.max(40, ribbon.height)
            cursorShape: Qt.PointingHandCursor
            onClicked: root.ribbonClicked()
        }

        // Only while it opens or closes.
        Loader {
            active: root.busy && !root.fading && (!root.homeward || clock.running)
            x: root.front.x
            y: root.front.y
            width: root.front.width
            height: root.front.height
            sourceComponent: Item {
                // What the cover and the leaf keep the light from.
                Rectangle {
                    x: root.mirrored ? root.lip + root.block : 0
                    y: root.lip
                    width: root.pageWidth
                    height: root.pageHeight
                    rotation: root.mirrored ? 180 : 0
                    opacity: 1 - root.leaf
                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0; color: "#66000000" }
                        GradientStop { position: 0.5; color: "#2e000000" }
                        GradientStop { position: 1; color: "#12000000" }
                    }
                }
                Item {
                    id: loose
                    visible: root.swing > 0 && inner.leafAngle <= Math.PI / 2
                    x: root.mirrored ? root.lip + root.block : 0
                    y: root.lip
                    width: root.pageWidth
                    height: root.pageHeight
                    transform: Hinged {
                        at: root.mirrored ? loose.width : 0
                        middle: root.height / 2 - root.front.y - loose.y
                        angle: inner.leafAngle
                        out: root.toward
                    }
                    Rectangle {
                        anchors.fill: parent
                        color: root.endpaper
                    }
                    Rectangle {
                        anchors.fill: parent
                        color: "#000000"
                        opacity: 0.22 * Math.sin(inner.leafAngle) + 0.16 * (1 - root.swing)
                    }
                }
                Front {
                    id: lid
                    visible: inner.coverAngle <= Math.PI / 2
                    anchors.fill: parent
                    across: root.sx
                    down: root.sy
                    transform: Hinged {
                        at: root.mirrored ? lid.width : 0
                        middle: root.height / 2 - root.front.y
                        angle: inner.coverAngle
                        out: root.toward
                    }
                    Rectangle {
                        anchors.fill: parent
                        color: "#000000"
                        opacity: 0.4 * Math.sin(inner.coverAngle)
                    }
                }
            }
        }
        // A click during it goes to the page.
        MouseArea {
            anchors.fill: parent
            visible: root.busy
            onPressed: mouse => {
                root.finish();
                mouse.accepted = false;
            }
        }
    }

    // The way home, over the shelf that is back in view.
    Loader {
        id: flight
        property rect begin
        property rect end
        property var row: null
        property url picture
        property real way: 0
        readonly property real across: 1 + (end.width / Math.max(1, begin.width) - 1) * way
        readonly property real down: 1 + (end.height / Math.max(1, begin.height) - 1) * way
        parent: root.stage || root
        z: 1000
        active: false
        sourceComponent: Front {
            x: flight.begin.x + (flight.end.x - flight.begin.x) * flight.way
            y: flight.begin.y + (flight.end.y - flight.begin.y) * flight.way
            width: flight.begin.width
            height: flight.begin.height
            row: flight.row
            picture: flight.picture
            across: flight.across
            down: flight.down
            transform: Scale { xScale: flight.across; yScale: flight.down }
        }
    }
}
