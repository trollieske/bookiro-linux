import QtQuick

// One leaf of the book, turning. At rest there is nothing here: no texture, no
// shader and no clock. For a turn, both sides of the leaf are drawn once into
// textures and bent on a mesh, while the pages beneath stay ordinary text.
//
// It fills the pages: two side by side with the spine between them, or one with
// the spine at its edge. A leaf has a front, up while it lies ahead in the book,
// and a back, up once it is turned. The direction doesn't change which is which.
// Put what shall be seen beneath in place, then turn(1) or turn(-1), or begin(),
// move() and release() for a finger. landed() or returned() is always the answer,
// at once where nothing can or should move.
Item {
    id: leaf
    property Item front
    // None in a single page. The back is then blank paper, with a hint of the print.
    property Item back
    property color paper: "#fafafa"
    property bool spread: true
    // For books read from right to left.
    property bool mirrored: false
    property bool animated: true
    // How far the shadow may fall outside the pages at the sides, on the page block.
    property real block: 0
    // And below them.
    property real foot: 0
    // How round the pages' two outer corners are.
    property real corner: 0
    property int duration: 420
    property bool canDraw: GraphicsInfo.api > GraphicsInfo.OpenVG
    readonly property bool busy: phase > 0
    readonly property bool dragging: phase === 1
    readonly property int direction: heading
    signal landed(int direction)
    signal returned()

    // 0 at rest, 1 held by a finger, 2 turning by itself, 3 let go of. Below it, unseen:
    // -1 is prime(), -2 is prepare().
    property int phase: 0
    property int heading: 1
    readonly property real pageWidth: spread ? width / 2 : width
    readonly property real tall: pageWidth > 0 ? height / pageWidth : 1
    // Every turn is worked out as one from right to left. This mirrors the others.
    property real way: 1
    readonly property real spine: spread ? width / 2 : mirrored ? width : 0
    readonly property real distance: 7.5
    readonly property real darkness: {
        const light = 0.299 * paper.r + 0.587 * paper.g + 0.114 * paper.b;
        return Math.max(0, Math.min(1, (0.55 - light) / 0.35));
    }

    // The held point: v down the free edge, where it is now, and how it is going.
    property real grip: 0.5
    property point tip: Qt.point(1, 0.5)
    // The same without the perspective.
    property point held: Qt.point(1, 0.5)
    property point slack: Qt.point(0, 0)
    property point from: Qt.point(0, 0)
    property real angle: 0
    property real speed: 0
    property real goal: Math.PI
    property real sag: 0
    property real time: 0
    property real length: duration
    property double before: 0
    // The side facing down is drawn a frame after the one facing up, which is all
    // that can be seen at first.
    property bool both: false

    property rect frontPlace: Qt.rect(0, 0, 1, 1)
    property rect backPlace: Qt.rect(0, 0, 1, 1)
    property vector4d bend: Qt.vector4d(1, 0, 1, 0.2)
    property vector4d turning: Qt.vector4d(0, Math.PI, distance, 0)
    // How far to either side the shadow can reach, and if the leaf shades itself.
    property vector4d reaches: Qt.vector4d(-1, 1, 0, 0)

    // The graphics chip's programs are made the first time they are used, which
    // can take several frames. Call this at a quiet moment, after the first page
    // is shown: it uses them once, unseen, and leaves nothing running.
    function prime() {
        if (phase || !ready())
            return;
        aim();
        pose(0.5, grip);
        phase = -1;
        go();
    }
    // For a finger or button just put down where a drag may begin, with front and
    // back in place. A chip at rest is slow at first, so the sides are drawn here,
    // one a frame and unseen, and the leaf is ready once the finger moves. Then
    // begin(), or finish() if nothing came of it.
    function prepare() {
        if (phase || !ready())
            return;
        aim();
        grip = 0;
        pose(1, 0);
        both = false;
        phase = -2;
        go();
    }
    function turn(way) {
        finish();
        const now = Date.now(), since = now - before;
        before = now;
        heading = way < 0 ? -1 : 1;
        // Held down, a key turns pages faster than a leaf can be seen to move.
        if (!ready() || since < 110) {
            landed(heading);
            return;
        }
        length = Math.max(170, Math.min(duration, since * 0.8));
        aim();
        grip = tall * 0.86;
        // A frame ahead, so the first picture already moves. In a single page a leaf
        // coming back starts out of sight, so begin where it comes into view.
        time = !spread && heading < 0 ? length * 0.4 : 8;
        phase = 2;
        both = false;
        play();
        go();
    }
    function begin(way, point) {
        const prepared = phase === -2;
        if (prepared)
            ticking.stop();
        else
            finish();
        heading = way < 0 ? -1 : 1;
        aim();
        const at = place(point), corner = Math.min(0.22, tall * 0.2);
        grip = at.y < corner ? 0 : at.y > tall - corner ? tall : Math.max(0, Math.min(tall, at.y));
        // The edge comes to the finger over the first bit of the way.
        slack = Qt.point(1 - at.x, grip - at.y);
        from = at;
        phase = 1;
        both = both && prepared;
        if (ready())
            pose(1, grip);
        else
            tip = Qt.point(1, grip);
    }
    function move(point) {
        if (phase !== 1)
            return;
        const at = place(point);
        const left = Math.max(0, 1 - Math.hypot(at.x - from.x, at.y - from.y) / Math.max(0.12, 0.45 * Math.hypot(slack.x, slack.y)));
        const x = at.x + slack.x * left * left, y = at.y + slack.y * left * left;
        const to = reach(x, y, grip);
        both = true;
        if (ready())
            hold(to.x, to.y);
        else
            tip = to;
    }
    // Pixels a second, a point or just the part across the page.
    function release(velocity) {
        if (phase !== 1)
            return;
        const across = (typeof velocity === "number" ? velocity : velocity ? velocity.x : 0) * way / Math.max(1, pageWidth);
        const on = Math.abs(across) > 0.45 ? across < 0 : tip.x < 0.15;
        goal = on ? Math.PI : 0;
        if (!ready()) {
            end(on);
            return;
        }
        angle = Math.acos(Math.max(-1, Math.min(1, tip.x)));
        const steep = Math.max(0.35, Math.sin(angle));
        speed = Math.max(-14, Math.min(14, -across / steep));
        sag = (grip - held.y) / Math.max(0.02, Math.pow(Math.sin(angle), 2));
        phase = 3;
        go();
    }
    function finish() {
        if (phase < 0)
            rest();
        else if (phase)
            end(phase === 2 || phase === 3 && goal > 0 || phase === 1 && tip.x < 0);
    }

    onWidthChanged: finish()
    onHeightChanged: finish()
    onVisibleChanged: if (!visible) finish()

    function ready() { return animated && canDraw && visible && width > 0 && height > 0 && !!front; }
    function aim() {
        way = heading * (mirrored ? -1 : 1);
        const ahead = spread && !mirrored ? pageWidth : 0;
        frontPlace = grid(ahead);
        backPlace = grid(pageWidth - ahead);
    }
    // What to draw of a page that starts at x, so that the picture's pixels are the
    // screen's own at any scale: from one line to another of a grid across the window
    // which all the usual scales, 1.25 to 2, put on whole pixels.
    function grid(x) {
        const at = leaf.mapToItem(null, x, 0), left = at.x - Math.floor(at.x / 60) * 60, top = at.y - Math.floor(at.y / 60) * 60;
        return Qt.rect(-left, -top, Math.ceil((left + pageWidth) / 60) * 60, Math.ceil((top + height) / 60) * 60);
    }
    function within(place) { return Qt.vector4d(-place.x / place.width, -place.y / place.height, pageWidth / place.width, height / place.height); }
    function place(point) { return Qt.point((point.x - spine) * way / Math.max(1, pageWidth), point.y / Math.max(1, pageWidth)); }
    function go() {
        seen = 0;
        ticking.restart();
    }
    function rest() {
        ticking.stop();
        phase = 0;
        if (canDraw)
            tidying.restart();
    }
    function end(on) {
        rest();
        if (on)
            landed(heading);
        else
            returned();
    }

    // Textures are only let go of when a frame is drawn, and none is once the book
    // lies still. So ask for one, a while after the last turn.
    Timer {
        id: tidying
        interval: 3000
        onTriggered: if (leaf.phase === 0 && leaf.Window.window) leaf.Window.window.update()
    }

    function play() {
        const t = Math.min(1, time / length);
        // A quick lift and a long, soft landing on the air beneath.
        angle = Math.PI * t * t * (4.5 - 5 * t + 1.5 * t * t);
        pose(Math.cos(angle), grip - 0.13 * Math.pow(Math.sin(angle), 2));
    }
    function fall(dt) {
        // A spring without overshoot. The paper meets the book before it could.
        const pull = 19, off = angle - goal, push = (speed + pull * off) * dt, fade = Math.exp(-pull * dt);
        angle = goal + (off + push) * fade;
        speed = (speed - pull * push) * fade;
        const there = goal > 0 ? angle > goal - 0.006 : angle < 0.006;
        if (there)
            return true;
        const y = grip - Math.max(-tall, Math.min(tall, sag * Math.pow(Math.sin(angle), 2)));
        const to = reach(Math.cos(angle), y, grip);
        pose(to.x, to.y);
        return false;
    }

    // Milliseconds since the leaf went its own way, from the clock that follows the
    // screen. FrameAnimation measures for itself and is less even.
    property real clock: 0
    property real seen: 0
    NumberAnimation on clock {
        id: ticking
        running: false
        from: 0
        to: 60000
        duration: 60000
    }
    onClockChanged: {
        // A late frame slows the leaf rather than making it jump.
        const dt = Math.max(0, Math.min(34, clock - seen));
        seen = clock;
        if (!dt)
            return;
        both = true;
        if (phase === -1)
            finish();
        else if (phase === -2)
            ticking.stop();
        if (phase === 2) {
            time += dt;
            if (time >= length)
                end(true);
            else
                play();
        } else if (phase === 3 && fall(dt / 1000)) {
            end(goal > 0);
        }
    }

    // Paper doesn't stretch: the held point stays as near to both ends of the
    // spine as it is on the sheet.
    function reach(x, y, v) {
        for (let i = 0; i < 4; ++i)
            for (const s of [0, tall]) {
                const most = Math.hypot(1, v - s), is = Math.hypot(x, y - s);
                if (is > most) {
                    x *= most / is;
                    y = s + (y - s) * most / is;
                }
            }
        return Qt.point(x, y);
    }

    // How much a point d into the bend falls behind where it lay.
    function lag(d, r, most) {
        const a = Math.min(d / r, most), rest = Math.max(0, d - r * most);
        return d - r * Math.sin(a) - rest * Math.cos(a);
    }
    function depth(gone, r, most) {
        let low = 0, high = gone + r * Math.PI + 1;
        for (let i = 0; i < 26; ++i) {
            const mid = (low + high) / 2;
            if (lag(mid, r, most) < gone)
                low = mid;
            else
                high = mid;
        }
        return (low + high) / 2;
    }

    // A raised leaf looks taller, but no wider: the reader's eye is a line across
    // the book. So the held point can only be in one place for each x, and the
    // leaf never leaves the book at the sides.
    function hold(x, y) {
        const flat = z => tall / 2 + (y - tall / 2) * (distance - z) / distance;
        let z = 0;
        for (let i = 0; i < 12; ++i) {
            const next = pose(x, flat(z), true), near = Math.abs(next - z) < 0.0005;
            z = next;
            if (near)
                break;
        }
        pose(x, flat(z));
        tip = Qt.point(x, y);
    }

    // Finds the one bend and angle at the spine that put the held point at x, y,
    // and says how high it gets. Some of the way is bending and the rest turning: a
    // curl to begin with, a sweep in the middle and a flat landing.
    function pose(x, y, asking) {
        const p = Math.max(0, Math.min(1, (1 - x) / 2)), v = grip;
        const most = Math.PI * (1 - 0.5 * p), wide = 0.17 + 0.30 * p, share = Math.pow(1 - p, 1.15);
        const gone = Math.max(0, 1 - x), down = v - y;
        // The bend may not reach the spine.
        let least = 1.5 * Math.abs(down);
        for (const s of [0, tall])
            least = Math.max(least, 1 - Math.sqrt(Math.max(0, 1 - down * down + 2 * down * (v - s))));
        const across = least < gone ? least + (gone - least) * share : gone;
        const far = Math.hypot(across, down);
        let nx = 1, ny = 0, r = wide, d = 0;
        if (far > 1e-7) {
            nx = across / far;
            ny = down / far;
            const room = Math.min(nx + ny * v, nx + ny * (v - tall));
            d = depth(far, r, most);
            if (d > room) {
                let low = 0.004, high = wide;
                for (let k = 0; k < 16; ++k) {
                    r = (low + high) / 2;
                    if (depth(far, r, most) > room)
                        high = r;
                    else
                        low = r;
                }
                r = low;
                d = depth(far, r, most);
            }
        }
        const a = Math.min(d / r, most), rest = Math.max(0, d - r * most);
        const bx = 1 - nx * far, bz = r * (1 - Math.cos(a)) + rest * Math.sin(a), whole = Math.hypot(bx, bz);
        const about = whole > 1e-6 ? Math.max(0, Math.min(Math.PI, Math.acos(Math.max(-1, Math.min(1, x / whole))) - Math.atan2(bz, bx))) : 0;
        const high = Math.max(0, bx * Math.sin(about) + bz * Math.cos(about));
        if (asking)
            return high;
        tip = held = Qt.point(x, y);
        bend = Qt.vector4d(nx, ny, nx + ny * v - d, r);
        turning = Qt.vector4d(about, most, distance, 0);
        // Where along the page the leaf is, and how high, tells where it can shade.
        // Up to the bend it covers the page itself, so there it need not.
        let left = 1, right = 0, steep = 0, open = 1;
        for (const s of [0, tall]) {
            open = Math.min(open, Math.max(0, (bend.z - ny * s) / nx) * Math.cos(about));
            for (let i = 0; i <= 8; ++i) {
                const u = i / 8, l = nx * u + ny * s - bend.z, f = Math.min(Math.max(0, l) / r, most), o = Math.max(0, l - r * most);
                const lx = l > 0 ? u + nx * (r * Math.sin(f) + o * Math.cos(f) - l) : u, lz = l > 0 ? r * (1 - Math.cos(f)) + o * Math.sin(f) : 0;
                const px = lx * Math.cos(about) - lz * Math.sin(about), pz = Math.max(0, lx * Math.sin(about) + lz * Math.cos(about));
                left = Math.min(left, px - pz);
                right = Math.max(right, px + 1.3 * pz);
                steep = Math.max(steep, f);
            }
        }
        reaches = Qt.vector4d(left < -0.001 ? left - 0.08 : Math.max(0, open - 0.02), right + 0.08, steep > 1 ? 1 : 0, 0);
        return high;
    }

    // Leaves nothing behind when it is unloaded, the textures least of all.
    Loader {
        active: leaf.phase !== 0 && leaf.canDraw && leaf.GraphicsInfo.api > GraphicsInfo.OpenVG
        // A single page turns away past the edge of the paper.
        x: leaf.spread ? -leaf.width : 0
        y: -leaf.height
        width: leaf.spread ? leaf.width * 3 : leaf.width
        height: leaf.height * 3
        clip: !leaf.spread
        sourceComponent: Item {
            id: scene
            // Too little to change any pixel, enough to be drawn.
            opacity: leaf.phase < 0 ? 0.0015 : 1
            readonly property vector4d page: Qt.vector4d(leaf.pageWidth, leaf.tall, leaf.way, leaf.spine)
            readonly property vector4d tone: Qt.vector4d(leaf.paper.r, leaf.paper.g, leaf.paper.b, leaf.darkness)
            readonly property vector4d extra: Qt.vector4d(leaf.back ? 0 : leaf.heading, 0.5 / (leaf.pageWidth * Screen.devicePixelRatio), leaf.block, leaf.corner / leaf.pageWidth)
            ShaderEffectSource {
                id: frontPrint
                sourceItem: leaf.phase === -1 || leaf.heading < 0 && leaf.back && !leaf.both ? null : leaf.front
                sourceRect: leaf.frontPlace
                live: false
                visible: false
                width: leaf.pageWidth
                height: leaf.height
            }
            ShaderEffectSource {
                id: backPrint
                sourceItem: leaf.phase === -1 || leaf.heading > 0 && !leaf.both ? null : leaf.back
                sourceRect: leaf.backPlace
                live: false
                visible: false
                width: leaf.pageWidth
                height: leaf.height
            }
            component Paper: ShaderEffect {
                property vector4d bend: leaf.bend
                property vector4d turn: leaf.turning
                property vector4d page: scene.page
                property vector4d paper: scene.tone
                property vector4d extra: scene.extra
                property vector4d span: leaf.reaches
                property vector4d rose: leaf.within(leaf.heading > 0 || !leaf.back ? leaf.frontPlace : leaf.backPlace)
                property vector4d lands: leaf.within(leaf.heading < 0 || !leaf.back ? leaf.frontPlace : leaf.backPlace)
            }
            component Shade: Paper {
                x: -parent.parent.x - leaf.block
                y: leaf.height
                width: leaf.width + 2 * leaf.block
                height: leaf.height
                vertexShader: "qrc:/Bookiro/shaders/leafshade.vert.qsb"
                fragmentShader: "qrc:/Bookiro/shaders/leafshade.frag.qsb"
            }
            Shade {}
            // The leaf hides none of what lies below the page.
            Shade {
                visible: leaf.foot > 0
                height: leaf.height + leaf.foot
                turn: Qt.vector4d(leaf.turning.x, leaf.turning.y, leaf.turning.z, leaf.tall)
                span: Qt.vector4d(Math.min(0, leaf.reaches.x), leaf.reaches.y, 0, 0)
            }
            Paper {
                readonly property var rising: leaf.heading > 0 || !leaf.back ? frontPrint : backPrint
                readonly property var landing: leaf.heading < 0 || !leaf.back ? frontPrint : backPrint
                x: -parent.parent.x
                y: leaf.height
                width: leaf.width
                height: leaf.height
                mesh: GridMesh { resolution: Qt.size(48, 80) }
                vertexShader: "qrc:/Bookiro/shaders/leaf.vert.qsb"
                fragmentShader: "qrc:/Bookiro/shaders/leaf.frag.qsb"
            }
        }
    }
}
