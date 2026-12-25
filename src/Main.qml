import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Dialogs as Pick
import QtMultimedia
import "locator.js" as Locator

ApplicationWindow {
    id: win
    visible: !Qt.application.arguments.includes("--compact")
    width: 1240
    height: 800
    minimumWidth: 400
    minimumHeight: 460
    title: "Bookiro"
    property bool desktopColors: Number(backend.get("desktopColors", 0)) === 1
    onDesktopColorsChanged: backend.save("desktopColors", desktopColors ? 1 : 0)
    color: desktopColors ? theme.background : "#0c0c0c"
    Material.theme: desktopColors && theme.light ? Material.Light : Material.Dark
    Material.accent: lime
    Material.foreground: ink
    Material.background: win.color
    readonly property color surface: Qt.tint(win.color, Qt.alpha(ink, 0.047))
    readonly property color lime: desktopColors ? theme.accent : "#bef93f"
    readonly property color ink: desktopColors ? theme.foreground : "#e4e4e4"
    readonly property color line: Qt.alpha(ink, 0.15)
    readonly property color dim: Qt.alpha(ink, 0.68)
    property bool compact: false
    // One interface in three layouts. Narrow windows and the panel use the
    // bottom bar, laptops and half screens an icon rail, large ones a sidebar.
    readonly property bool narrow: stage.width < 690
    readonly property bool wide: stage.width >= 1080
    // Hover reveals secondary buttons. A finger can't hover, so once the
    // screen has been touched they stay visible.
    property bool touched: false
    readonly property string icons: "JetBrainsMono Nerd Font"
    readonly property color limeInk: desktopColors ? theme.accentForeground : "#101010"
    property bool home: true
    property bool settingsOpen: false
    property var activity: JSON.parse(backend.get("recent", "[]"))
    readonly property var historyRows: {
        let source = backend.library;
        return activity.map(key => source.find(row => row.key === key)).filter(x => !!x);
    }
    function visit(index) {
        if (nowPlaying.visible)
            nowPlaying.close();
        if (book)
            back();
        dash.contentY = 0;
        home = index === 3;
        settingsOpen = index === 4;
        if (index < 3)
            tab = index;
        onlyFeed = "";
        search.clear();
        if (index < 3)
            shelf.forceActiveFocus();
        else
            stage.forceActiveFocus();
    }
    function storePosition() {
        remember();
        syncNow(true);
        backend.flush();
    }
    function dismiss() {
        storePosition();
        pocket.hide();
        if (!track && !transfer)
            Qt.quit();
    }
    function raiseCurrent() {
        // MPRIS Raise should neither toggle a visible panel nor change modes.
        if (compact && !pocket.visible) {
            present(true);
            return;
        }
        const current = compact ? pocket : win;
        if (!compact)
            current.show();
        current.requestActivate();
    }
    function present(small) {
        if (small && compact && pocket.visible) {
            dismiss();
            return;
        }
        if (book && doc.chunks && !restore.running)
            preserveLine();
        compact = small;
        if (small) {
            if (!pocket.configured) {
                backend.configurePanel(pocket);
                pocket.configured = true;
            }
            pocket.show();
            if (Qt.platform.pluginName !== "wayland")
                pocket.requestActivate();
            win.hide();
            if (!book && !track && home && !settingsOpen) {
                const lastBook = backend.library.find(r => r.kind === 0 && r.key === backend.get("lastBook", ""));
                if (lastBook)
                    openItem(lastBook);
            }
        } else {
            win.show();
            pocket.hide();
            win.requestActivate();
        }
        stage.forceActiveFocus();
        Qt.callLater(() => {
            if (book)
                view.forceActiveFocus();
        });
    }
    ApplicationWindow {
        id: pocket
        objectName: "pocket"
        property bool configured: false
        transientParent: null
        flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
        title: "Bookiro"
        color: win.color
        Material.theme: win.Material.theme
        Material.accent: win.lime
        Material.background: win.color
        Material.foreground: win.ink
        // Layer-shell focus is transient. Only explicit actions dismiss the panel.
        onClosing: storePosition()
    }
    property int tab: Number(backend.get("tab", 0))
    property var book: null
    property bool readingOnly: false
    function chrome() {
        preserveLine();
        readingOnly = !readingOnly;
    }
    property string cachedKey: ""
    property var cachedDoc: ({})
    property var doc: ({})
    property int page: 0
    property int size: Number(backend.get("font", 22))
    property int paper: Number(backend.get("paper", 0))
    readonly property var papers: [{ back: theme.background, ink: theme.foreground }, { back: "#f6ead0", ink: "#392e20" }, { back: "#fafafa", ink: "#222222" }, { back: "#181a1e", ink: "#e4e4e4" }]
    property real leading: Number(backend.get("leading", 1.45))
    property bool grid: Number(backend.get("grid", 1)) === 1
    property var track: null
    property var chapters: []
    property int resumeMs: -1
    property int sleepMinutes: 0
    property string message: ""
    property string transfer: ""
    property var pending: JSON.parse(backend.get("torrents", "[]"))
    function queueTorrent(src) {
        if (!pending.includes(src))
            pending = pending.concat([src]);
        backend.save("torrents", JSON.stringify(pending));
        if (!transfer)
            runNext();
    }
    function runNext() {
        if (!pending.length)
            return;
        transfer = "…";
        backend.run("torrent", pending[0], 0);
    }
    function forgetTransfer() {
        pending = pending.slice(1);
        backend.save("torrents", JSON.stringify(pending));
        transfer = "";
    }
    Timer {
        id: nextJob
        interval: 500
        onTriggered: runNext()
    }
    property string last: backend.get("last", "")
    property int revision: 0
    property int anchorChar: -1
    property int typeface: Number(backend.get("typeface", 0))
    property real zoom: 1
    property int jump: Number(backend.get("skip", 15))
    function changeType(delta) {
        if (doc.image) {
            zoom = Math.max(1, Math.min(4, zoom + delta / 8));
            return;
        }
        preserveLine();
        size = Math.max(14, Math.min(46, size + delta));
    }
    // The first letter in view, kept while the text is laid out anew.
    property int held: 0
    property real heldWidth: 0
    function hold() {
        if (doc.chunks && view.width === heldWidth && !restore.running)
            held = readingAnchor();
    }
    function preserveLine() {
        if (!doc.chunks || restore.running)
            return;
        stampReading();
        rebase = true;
        anchorChar = held;
        restore.fraction = view.contentY / Math.max(1, view.contentHeight);
        restore.restart();
    }
    onTypefaceChanged: backend.save("typeface", typeface)
    onJumpChanged: backend.save("skip", jump)
    property var items: {
        let term = search.text.toLowerCase();
        let subset = backend.library.filter(r => r.kind === tab && (tab !== 2 || !onlyFeed || r.feed === onlyFeed) && (r.title + " " + r.author).toLowerCase().includes(term));
        if (sorter.currentIndex === 1)
            subset.sort((a, b) => a.title.localeCompare(b.title));
        if (sorter.currentIndex === 2)
            subset.sort((a, b) => a.author.localeCompare(b.author));
        return subset;
    }
    function notify(s) {
        message = s;
        hide.restart();
    }
    function importPath(s) {
        if (s.toLowerCase().endsWith(".zip")) {
            restoreDialog.sourcePath = s;
            restoreDialog.open();
        } else if (s.endsWith(".torrent") || s.startsWith("magnet:")) {
            consent.src = s;
            consent.open();
        } else
            backend.run("scan", s, 0);
    }
    // Podcasts can be limited to one show.
    property string onlyFeed: ""
    readonly property var shows: {
        const found = new Map();
        for (let row of backend.library)
            if (row.kind === 2 && row.feed && !found.has(row.feed))
                found.set(row.feed, row.author || row.feed);
        return Array.from(found, ([feed, title]) => ({ feed: feed, title: title }));
    }
    function refreshFeeds() {
        for (let entry of shows)
            backend.run("feed", entry.feed, 0);
    }
    function progressOf(row) {
        const tick = revision;
        return backend.get("progress" + row.key, "");
    }
    function coverOf(row) {
        const tick = revision;
        return row.cover || backend.get("art" + row.key, "");
    }
    readonly property var unfinished: historyRows.filter(row => !["100%", "✓"].includes(progressOf(row)))
    function closePlayer() {
        remember();
        player.stop();
        track = null;
        sleepMinutes = 0;
        revision++;
    }
    function fullScreen() {
        if (compact)
            present(false);
        else if (win.visibility === Window.FullScreen)
            win.showNormal();
        else
            win.showFullScreen();
    }
    // Contents and marks beside the text, docked when there is room for both.
    property bool panel: false
    property int panelTab: 0
    readonly property bool docked: stage.width >= 980
    readonly property var places: (doc.toc || []).map(entry => {
        const found = Locator.find(doc, { href: entry.href, locations: { progression: 0 }, text: { highlight: entry.title } });
        return found ? { title: entry.title, level: entry.level, page: found.page, start: found.start } : null;
    }).filter(entry => entry)
    readonly property int chapter: {
        const at = settled && settled.page === page ? settled.anchor : 0;
        let current = -1;
        for (let i = 0; i < places.length; i++)
            if (places[i].page < page || (places[i].page === page && places[i].start <= at + 40))
                current = i;
        return current;
    }
    function openPanel(which) {
        if (side.visible && panelTab === which) {
            closePanel();
            return;
        }
        preserveLine();
        panelTab = which;
        readingOnly = false;
        panel = true;
    }
    function closePanel() {
        preserveLine();
        panel = false;
        view.forceActiveFocus();
    }
    function jumpTo(part, start, fraction) {
        if (!docked)
            panel = false;
        turn(part - page);
        anchorChar = start;
        restore.fraction = fraction || 0;
        restore.restart();
        view.forceActiveFocus();
    }
    property var marks: []
    function markup(raw) {
        function escape(value) {
            return value.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/\n/g, "<br>").replace(/[\ue000-\ue1ff]/g, c => {
                const uri = doc.images?.[c.charCodeAt(0) - 0xe000];
                if (!uri)
                    return c;
                return '<img width="' + Math.max(30, Math.floor(Math.min(540, body.width - 4))) + '" src="' + uri.replace(/&/g, "&amp;").replace(/\x22/g, "&quot;") + '">';
            });
        }
        let start = 0;
        let output = "";
        const highlights = marks.filter(m => m.page === page && m.end > m.start).sort((a, b) => a.start - b.start);
        for (let mark of highlights) {
            if (mark.end <= start)
                continue;
            output += escape(raw.slice(start, Math.max(start, mark.start)));
            output += '<span style="background-color:#f6ce70;color:#292114">' + escape(raw.slice(Math.max(start, mark.start), mark.end)) + '</span>';
            start = mark.end;
        }
        return '<p style="white-space:normal;line-height:' + Math.round(leading * 100) + '%">' + output + escape(raw.slice(start)) + '</p>';
    }
    function updateMarks(values) {
        if (!book)
            return;
        marks = values;
        backend.save("marks" + book.key, JSON.stringify(values));
    }
    // The same mark gets the same name everywhere, also after a restored backup.
    function identify(mark) {
        if (mark.id || !doc.count)
            return mark;
        const place = mark.end > mark.start || !doc.chunks ? mark.start : mark.page === page ? readingAnchor() : Math.round(mark.offset * (doc.chunks[mark.page] || "").length);
        return Object.assign({}, mark, {
            id: [mark.page, mark.start, mark.end, Math.round(mark.offset * 1000)].join("."),
            updated: mark.updated || 1,
            locator: Locator.make(doc, mark.page, place, Math.max(place, mark.end))
        });
    }
    // What happens here is newer than what it replaces, also when another
    // device's clock runs ahead of ours.
    function after(stamp) {
        return Math.max(Date.now(), (Number(stamp) || 0) + 1);
    }
    function dropMark(index) {
        const id = marks[index].id;
        if (id) {
            const gone = JSON.parse(backend.get("gone" + book.key, "{}"));
            gone[id] = after(marks[index].updated);
            backend.save("gone" + book.key, JSON.stringify(gone));
        }
        updateMarks(marks.filter((v, i) => i !== index));
    }
    function markPage() {
        if (!book || !doc.count)
            return;
        let label = body.selectedText.slice(0, 120) || qsTr("Bookmark");
        updateMarks(marks.concat([
            {
                page: page,
                updated: Date.now(),
                start: body.selectionStart,
                end: body.selectionEnd,
                label: label,
                offset: view.contentY / Math.max(1, view.contentHeight)
            }
        ]).map(identify));
        body.deselect();
        notify(label);
    }
    // Positions carry the time the reader last moved. Opening a book or a
    // reflow is not a move, so a stale device never overrules a newer one.
    property var settled: null
    property bool rebase: false
    property var arriving: null
    function readingAnchor() {
        if (doc.chunks && heldWidth && view.width !== heldWidth)
            return held;
        return doc.chunks && view.contentY > body.y ? body.positionAt(1, view.contentY - body.y) : 0;
    }
    function stampReading() {
        if (!book || !doc.count || restore.running)
            return;
        const here = { page: page, anchor: readingAnchor() };
        const first = !settled;
        if (!first && here.page === settled.page && Math.abs(here.anchor - settled.anchor) < 150)
            return;
        settled = here;
        const old = JSON.parse(backend.get("pos" + book.key, "{}"));
        if (first && (old.updated || (!here.page && !here.anchor)))
            return;
        backend.save("pos" + book.key, JSON.stringify({
            updated: first ? 1 : after(old.updated),
            locator: Locator.make(doc, here.page, here.anchor, here.anchor)
        }));
    }
    function stampAudio(ms, finished) {
        const old = JSON.parse(backend.get("pos" + track.key, "{}"));
        if (old.finished === finished && Math.abs((old.ms || 0) - ms) < 2000)
            return;
        backend.save("pos" + track.key, JSON.stringify({
            updated: after(old.updated),
            ms: Math.round(ms),
            duration: Math.round(player.duration),
            finished: finished
        }));
    }
    // Runs once the text is known: go to a place another device left us.
    function arrive() {
        if (arriving) {
            const place = Locator.find(doc, arriving);
            if (place) {
                page = place.page;
                anchorChar = place.start;
                restore.fraction = 0;
            }
            arriving = null;
            backend.save("jump" + book.key, 0);
        }
        placeMarks();
    }
    function placeMarks() {
        const placed = marks.map(mark => {
            if (mark.page >= 0)
                return identify(mark);
            const place = Locator.find(doc, mark.locator);
            return place ? Object.assign({}, mark, place, {
                offset: doc.chunks ? place.start / Math.max(1, doc.chunks[place.page].length) : 0
            }) : mark;
        });
        if (JSON.stringify(placed) !== JSON.stringify(marks))
            updateMarks(placed);
    }
    property string syncFolder: backend.get("syncFolder", "")
    property string syncStatus: ""
    property double syncStarted: 0
    function shareWith(folder) {
        syncFolder = folder;
        backend.save("syncFolder", folder);
        syncStatus = "";
        syncStarted = 0;
        syncNow();
    }
    function syncDevice() {
        let id = backend.get("syncDevice", "");
        if (!id) {
            while (id.length < 16)
                id += Math.floor(Math.random() * 36).toString(36);
            backend.save("syncDevice", id);
        }
        return id;
    }
    function syncNow(leaving) {
        if (!syncFolder || (!leaving && Date.now() - syncStarted < 160000))
            return;
        syncStarted = Date.now();
        remember();
        const rows = backend.library.map(row => {
            const out = { key: row.key, kind: row.kind, sync: row.sync || "", marks: {} };
            const pos = backend.get("pos" + row.key, "");
            const ms = Number(backend.get("audio" + row.key, 0));
            if (pos)
                out.position = JSON.parse(pos);
            else if (row.kind > 0 && ms > 0)
                out.position = { updated: 1, ms: ms, finished: false };
            if (row.kind === 0) {
                for (let mark of JSON.parse(backend.get("marks" + row.key, "[]")))
                    if (mark.id && mark.locator)
                        out.marks[mark.id] = {
                            updated: mark.updated,
                            kind: mark.locator.text?.highlight ? "highlight" : "bookmark",
                            label: mark.label,
                            locator: mark.locator
                        };
            } else {
                for (let cue of JSON.parse(backend.get("cue" + row.key, "[]")))
                    out.marks["cue-" + Math.round(cue)] = { updated: 1, kind: "bookmark", label: "", ms: Math.round(cue) };
            }
            const gone = JSON.parse(backend.get("gone" + row.key, "{}"));
            for (let id in gone)
                if (!out.marks[id] || out.marks[id].updated <= gone[id])
                    out.marks[id] = { updated: gone[id], deleted: true };
            return out;
        });
        backend.run("sync", JSON.stringify({ folder: syncFolder, device: syncDevice(), rows: rows }), 0);
    }
    function applySync(data) {
        syncStarted = 0;
        syncStatus = data.problem || qsTr("Last synced %1").arg(Qt.formatTime(new Date(), "HH:mm"));
        remember();
        for (let change of data.synced) {
            const row = backend.library.find(r => r.key === change.key);
            if (!row)
                continue;
            if (change.marks)
                applyMarks(row, change.marks);
            const mine = JSON.parse(backend.get("pos" + row.key, "{}"));
            if (change.position && (mine.updated || 0) <= change.position.updated)
                applyPosition(row, change.position);
        }
        if (data.synced.length)
            revision++;
    }
    function applyMarks(row, incoming) {
        const gone = JSON.parse(backend.get("gone" + row.key, "{}"));
        const name = (row.kind === 0 ? "marks" : "cue") + row.key;
        let list = JSON.parse(backend.get(name, "[]"));
        for (let id in incoming) {
            const mark = incoming[id];
            const index = list.findIndex(m => row.kind === 0 ? m.id === id : "cue-" + Math.round(m) === id);
            if ((index >= 0 && list[index].updated > mark.updated) || gone[id] > mark.updated)
                continue;
            if (mark.deleted) {
                gone[id] = mark.updated;
                if (index >= 0)
                    list.splice(index, 1);
            } else if (row.kind > 0) {
                if (index < 0 && mark.ms !== undefined)
                    list.push(mark.ms);
            } else if (mark.locator) {
                delete gone[id];
                if (index >= 0)
                    list[index].updated = mark.updated;
                else
                    list.push({ id: id, updated: mark.updated, page: -1, start: 0, end: 0, offset: 0, label: mark.label, locator: mark.locator });
            }
        }
        if (row.kind > 0)
            list.sort((a, b) => a - b);
        backend.save("gone" + row.key, JSON.stringify(gone));
        backend.save(name, JSON.stringify(list));
        if (book && book.key === row.key) {
            marks = list;
            if (doc.count)
                placeMarks();
        }
        if (track && track.key === row.key)
            audioMarks = list;
    }
    function applyPosition(row, position) {
        backend.save("pos" + row.key, JSON.stringify(position));
        if (row.kind === 0) {
            if (!position.locator)
                return;
            backend.save("jump" + row.key, 1);
            const share = position.locator.locations.totalProgression;
            if (share !== undefined)
                backend.save("progress" + row.key, Math.round(100 * share) + "%");
            if (!book || book.key !== row.key || !doc.count)
                return;
            arriving = position.locator;
            rebase = true;
            settled = null;
            if (doc.image) {
                openImagePlace();
                backend.run("read", book.key, page);
            } else {
                arrive();
                restore.restart();
            }
        } else {
            if (position.ms === undefined)
                return;
            const ms = position.finished ? 0 : position.ms;
            backend.save("audio" + row.key, ms);
            backend.save("progress" + row.key, position.finished ? "✓" : clock(ms));
            if (!track || track.key !== row.key || player.playing)
                return;
            if (resumeMs >= 0)
                resumeMs = ms;
            else
                player.position = ms;
        }
        notify(qsTr("Continuing from another device"));
    }
    // PDF and comic pages are fetched one at a time, so choose it up front.
    function openImagePlace() {
        if (arriving?.href || !(arriving?.locations?.position > 0))
            return;
        page = arriving.locations.position - 1;
        arriving = null;
        backend.save("jump" + book.key, 0);
    }
    Timer {
        interval: 60000
        running: !!syncFolder
        repeat: true
        onTriggered: syncNow()
    }
    function remember() {
        if (book && doc.count) {
            stampReading();
            backend.save("page" + book.key, page);
            if (doc.chunks && !restore.running)
                backend.save("anchor" + book.key, view.contentY > body.y ? body.positionAt(1, view.contentY - body.y) : -1);
            backend.save("offset" + book.key, Math.max(0, view.contentY) / Math.max(1, view.contentHeight));
            backend.save("progress" + book.key, Math.round(100 * (page + Math.min(1, (view.contentY + view.height) / Math.max(1, view.contentHeight))) / doc.count) + "%");
        }
        if (track && resumeMs < 0 && player.position > 0) {
            let done = track.kind === 2 && player.duration > 60000 && player.position >= player.duration - 30000;
            stampAudio(done ? 0 : player.position, done);
            backend.save("audio" + track.key, done ? 0 : player.position);
            backend.save("progress" + track.key, done ? "✓" : clock(player.position));
        }
    }
    function openItem(row) {
        if (!row)
            return;
        remember();
        last = row.key;
        activity = [row.key].concat(activity.filter(k => k !== row.key)).slice(0, 24);
        backend.save("recent", JSON.stringify(activity));
        if (row.kind === 0)
            backend.save("lastBook", row.key);
        backend.save("last", last);
        if (row.kind === 0) {
            book = row;
            readingOnly = false;
            zoom = 1;
            view.contentX = 0;
            anchorChar = Number(backend.get("anchor" + row.key, -1));
            view.forceActiveFocus();
            marks = JSON.parse(backend.get("marks" + row.key, "[]"));
            doc = {};
            page = Number(backend.get("page" + row.key, 0));
            restore.fraction = Number(backend.get("offset" + row.key, 0));
            settled = null;
            rebase = true;
            arriving = Number(backend.get("jump" + row.key, 0)) ? JSON.parse(backend.get("pos" + row.key, "{}")).locator || null : null;
            openImagePlace();
            if (cachedKey === backend.fingerprint(row.key) && cachedDoc.count) {
                doc = cachedDoc;
                arrive();
                restore.restart();
            } else
                backend.run("read", row.key, page);
        } else {
            audioEngine.active = true;
            player.stop();
            track = row;
            playingCover = row.cover || backend.get("art" + row.key, "");
            audioMarks = JSON.parse(backend.get("cue" + row.key, "[]"));
            // Wide windows already have the whole player along the bottom.
            if (!book && narrow)
                nowPlaying.open();
            chapters = [];
            resumeMs = Number(backend.get("audio" + row.key, 0));
            player.source = "";
            player.source = row.kind === 2 ? backend.get("offline" + row.key, row.source) : backend.local(row.key);
            if (row.kind === 1)
                backend.run("chapters", row.key, 0);
            player.play();
        }
    }
    function turn(delta) {
        if (!doc.count)
            return;
        if (page + delta < 0 || page + delta >= doc.count)
            return;
        anchorChar = -1;
        page += delta;
        view.contentY = 0;
        view.contentX = 0;
        restore.fraction = 0;
        if (doc.image) {
            doc = {};
            backend.run("read", book.key, page);
        } else
            remember();
    }
    function scroll(dir) {
        const end = Math.max(0, view.contentHeight - view.height);
        if (!doc.count)
            return;
        restore.stop();
        heldWidth = view.width;
        view.cancelFlick();
        if ((dir > 0 && view.contentY >= end - 1) || (dir < 0 && view.contentY <= 1)) {
            if (page + dir < 0 || page + dir >= doc.count)
                return;
            turn(dir);
            if (dir < 0 && doc.chunks) {
                restore.fraction = 1;
                restore.restart();
            }
        } else {
            // Carry one complete line over the edge even with large type.
            let stride = Math.max(1, view.height - Math.max(size * leading * 1.4, 32));
            let goal = Math.max(0, Math.min(end, view.contentY + dir * stride));
            if (doc.chunks && goal > 0 && goal < end) {
                let pos = body.positionAt(1, Math.max(0, goal - body.y));
                let snap = body.positionToRectangle(pos).y + body.y;
                if (Math.abs(snap - goal) < size * leading && dir * (snap - view.contentY) > 1 && Math.abs(snap - view.contentY) < view.height - size)
                    goal = snap;
            }
            view.contentY = Math.max(0, Math.min(end, goal));
        }
    }
    function back() {
        remember();
        restore.stop();
        book = null;
        doc = {};
        revision++;
        if (home || settingsOpen)
            stage.forceActiveFocus();
        else
            shelf.forceActiveFocus();
    }
    property string playingCover: ""
    property var audioMarks: []
    function chapterStep(next) {
        if (!track)
            return;
        if (chapters.length) {
            const eligible = chapters.filter(c => next ? c.ms > player.position + 300 : c.ms < player.position - 1500);
            if (eligible.length) {
                seekTo(next ? eligible[0].ms : eligible[eligible.length - 1].ms);
                return;
            }
        }
        const prefix = track.key.slice(0, track.key.lastIndexOf("/") + 1);
        let sequence = backend.library.filter(r => r.kind === track.kind && (r.kind === 2 ? r.feed === track.feed : r.key.slice(0, r.key.lastIndexOf("/") + 1) === prefix));
        if (track.kind === 1)
            sequence.sort((a, b) => a.key.localeCompare(b.key, undefined, {
                    numeric: true
                }));
        const index = sequence.findIndex(r => r.key === track.key);
        if (index >= 0 && sequence[index + (next ? 1 : -1)])
            openItem(sequence[index + (next ? 1 : -1)]);
        else if (!next)
            seekTo(0);
    }
    Dialog {
        id: nowPlaying
        parent: stage
        objectName: "nowPlaying"
        Overlay.modal: Rectangle { color: "#99000000" }
        modal: true
        anchors.centerIn: parent
        width: Math.min(stage.width - 20, 550)
        height: Math.min(stage.height - 20, 670)
        padding: 16
        background: Rectangle {
            color: win.color
            border.color: line
            radius: theme.radius
        }
        contentItem: ColumnLayout {
            spacing: 6
            RowLayout {
                Kicker {
                    text: qsTr("Now playing")
                }
                Action {
                    text: "×"
                    onClicked: nowPlaying.close()
                }
            }
            Flickable {
                id: record
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentHeight: recordInfo.height
                contentWidth: width
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                Column {
                    id: recordInfo
                    width: record.width
                    spacing: 7
                    Rectangle {
                        anchors.horizontalCenter: parent.horizontalCenter
                        height: Math.max(64, Math.min(210, nowPlaying.height - 345))
                        width: height
                        color: surface
                        border.color: line
                        Image {
                            visible: !playingCover
                            anchors.fill: parent
                            source: "qrc:/mark.png"
                        }
                        Image {
                            anchors.fill: parent
                            source: playingCover
                            asynchronous: true
                            fillMode: Image.PreserveAspectFit
                        }
                    }
                    Label {
                        text: track ? track.title : ""
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                        width: parent.width
                        font.bold: true
                        font.pixelSize: 19
                    }
                    Label {
                        text: track ? track.author : ""
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                        width: parent.width
                        color: dim
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: chapters.length > 0 || audioMarks.length > 0
                ComboBox {
                    visible: chapters.length > 0
                    Layout.fillWidth: true
                    model: chapters
                    textRole: "name"
                    onActivated: i => seekTo(chapters[i].ms)
                }
                ComboBox {
                    visible: audioMarks.length > 0
                    Layout.fillWidth: true
                    model: audioMarks.map(ms => "★  " + clock(ms))
                    onActivated: i => seekTo(audioMarks[i])
                }
            }
            Slider {
                Layout.fillWidth: true
                from: 0
                to: Math.max(1, player.duration)
                value: player.position
                onMoved: seekTo(value)
            }
            RowLayout {
                Caption {
                    text: clock(player.position)
                    font.family: "monospace"
                }
                Item {
                    Layout.fillWidth: true
                }
                Caption {
                    text: "−" + clock(Math.max(0, player.duration - player.position))
                    font.family: "monospace"
                    color: dim
                }
            }
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                spacing: narrow ? 10 : 22
                Action {
                    text: "󰒮"
                    font.pixelSize: 22
                    onClicked: chapterStep(false)
                }
                Action {
                    text: "−" + jump
                    onClicked: seekTo(player.position - jump * 1000)
                }
                AbstractButton {
                    implicitHeight: 62
                    implicitWidth: 62
                    background: Rectangle {
                        color: lime
                        radius: 31
                    }
                    contentItem: Caption {
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        font.pixelSize: 25
                        color: desktopColors ? theme.accentForeground : "black"
                        text: player.playing ? "Ⅱ" : "▶"
                    }
                    onClicked: toggle()
                }
                Action {
                    text: "+" + jump
                    onClicked: seekTo(player.position + jump * 1000)
                }
                Action {
                    text: "󰒭"
                    font.pixelSize: 22
                    onClicked: chapterStep(true)
                }
            }
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                RateButton {}
                SleepButton {}
                Action {
                    text: "☆  " + qsTr("Bookmark")
                    onClicked: {
                        audioMarks = Array.from(new Set(audioMarks.concat([player.position]))).sort((a, b) => a - b);
                        backend.save("cue" + track.key, JSON.stringify(audioMarks));
                    }
                }
            }
        }
    }
    readonly property string playState: player.playing ? "Playing" : (track ? "Paused" : "Stopped")
    readonly property string mediaTitle: track ? track.title : ""
    readonly property real mediaPosition: player.position
    readonly property real mediaDuration: player.duration
    function seekTo(ms) {
        if (!track)
            return;
        player.position = Math.max(0, Math.min(ms, player.duration));
    }
    function toggle() {
        if (!track)
            return;
        if (player.mediaStatus === MediaPlayer.EndOfMedia) {
            resumeMs = -1;
            player.position = 0;
            player.play();
            return;
        }
        if (player.playing)
            player.pause();
        else if (track)
            player.play();
    }
    function clock(ms) {
        let seconds = Math.floor(ms / 1000);
        return Math.floor(seconds / 3600) + ":" + String(Math.floor(seconds / 60) % 60).padStart(2, "0") + ":" + String(seconds % 60).padStart(2, "0");
    }
    Component.onCompleted: {
        backend.start();
        Qt.callLater(syncNow);
        if (Qt.application.name === "bookiro" && Qt.application.arguments.length === 1 && !Number(backend.get("welcomeSeen", 0)))
            welcome.open();
    }
    Dialog {
        id: welcome
        objectName: "welcome"
        parent: stage
        anchors.centerIn: parent
        modal: true
        width: Math.min(520, stage.width - 24)
        height: Math.min(532, stage.height - 24)
        padding: width < 420 ? 16 : 26
        Overlay.modal: Rectangle { color: "#c0000000" }
        background: Rectangle {
            color: win.color
            border.color: line
            radius: 12
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                width: 76
                height: 3
                color: lime
            }
        }
        onClosed: backend.save("welcomeSeen", 1)
        contentItem: ColumnLayout {
            spacing: 8
            RowLayout {
                Image { source: "qrc:/mark.png"; sourceSize.width: 38; fillMode: Image.PreserveAspectFit; Layout.preferredHeight: 38 }
                Caption { text: "BOOKIRO"; font.family: "monospace"; font.letterSpacing: 4; font.bold: true; font.pixelSize: 17; Layout.fillWidth: true }
                ToolButton { text: "×"; onClicked: welcome.close() }
            }
            Flickable {
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentHeight: features.height
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                ColumnLayout {
                    id: features
                    width: parent.width
                    spacing: 8
                    Label {
                        text: qsTr("Read. Listen. Pick up where you left off.")
                        font.pixelSize: welcome.width < 420 ? 23 : 28
                        font.bold: true
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                        Layout.bottomMargin: 6
                    }
                    Repeater {
                        model: [qsTr("Read EPUBs and PDFs. Save highlights and bookmarks."), qsTr("Listen to audiobooks with chapters, speed controls and a sleep timer."), qsTr("Follow podcasts by RSS and download episodes for later."), qsTr("Press Ctrl+M to keep reading in a compact panel.")]
                        RowLayout {
                            required property int index
                            required property string modelData
                            spacing: 14
                            Layout.fillWidth: true
                            Rectangle {
                                color: Qt.alpha(lime, .1)
                                implicitWidth: 42
                                implicitHeight: 42
                                radius: 8
                                Label { anchors.centerIn: parent; text: index < 3 ? glyphs[index] : "⤢"; color: lime; font.pixelSize: 21 }
                            }
                            Label { text: modelData; wrapMode: Text.Wrap; Layout.fillWidth: true; font.pixelSize: 14 }
                        }
                    }
                }
            }
            Switch {
                text: qsTr("Follow Omarchy theme")
                checked: desktopColors
                onToggled: desktopColors = checked
            }
            RowLayout {
                Layout.fillWidth: true
                Button { text: qsTr("Home"); onClicked: { welcome.close(); visit(3); } }
                Button {
                    Layout.fillWidth: true
                    text: qsTr("Add files")
                    background: Rectangle { color: lime; radius: 7 }
                    contentItem: Label {
                        text: parent.text
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        color: desktopColors ? theme.accentForeground : "black"
                        font.bold: true
                    }
                    onClicked: { welcome.close(); files.open(); }
                }
            }
        }
    }
    onClosing: storePosition()
    onTabChanged: backend.save("tab", tab)
    onSizeChanged: backend.save("font", size)
    onPaperChanged: backend.save("paper", paper)
    onLeadingChanged: backend.save("leading", leading)
    onGridChanged: backend.save("grid", grid ? 1 : 0)
    Timer {
        id: hide
        interval: 6000
        onTriggered: message = ""
    }
    Timer {
        id: restore
        property real fraction: 0
        interval: 50
        onTriggered: {
            let target = doc.chunks && anchorChar > 0 ? body.positionToRectangle(anchorChar).y + body.y : fraction * view.contentHeight;
            heldWidth = view.width;
            view.contentY = Math.max(0, Math.min(Math.max(0, view.contentHeight - view.height), target));
            held = anchorChar > 0 ? anchorChar : readingAnchor();
            anchorChar = -1;
            if (rebase) {
                rebase = false;
                settled = null;
                stampReading();
            }
        }
    }
    Timer {
        interval: 4000
        running: !!book || player.playing
        repeat: true
        onTriggered: remember()
    }
    Timer {
        id: sleep
        interval: 60000
        running: sleepMinutes > 0
        repeat: true
        onTriggered: if (--sleepMinutes === 0)
            player.pause()
    }
    Connections {
        target: backend
        function onActivate(small) {
            present(small);
        }
        function onTransferEnded() {
            transfer = "";
        }
        function onFailed(reason, op) {
            notify(reason);
            if (op === "read" && book && !doc.count)
                back();
        }
        function onResult(op, src, data) {
            if (data.synced) {
                applySync(data);
                return;
            }
            if (data.saved) {
                notify(qsTr("Backup saved"));
                return;
            }
            if (data.choices) {
                if (data.choices.length === 0) {
                    notify(qsTr("No matches"));
                    return;
                }
                choices.mode = op;
                choices.entries = data.choices;
                choices.open();
            } else if (data.offline) {
                backend.save("offline" + data.key, data.offline);
                notify(qsTr("Available offline"));
            } else if (data.rows) {
                if (op === "torrent") {
                    forgetTransfer();
                    nextJob.restart();
                }
                if (data.rows.length) {
                    tab = data.rows[0].kind;
                    if (op !== "cover" && op !== "torrent") {
                        home = false;
                        settingsOpen = false;
                    }
                }
                search.clear();
                if (op === "scan" && data.rows.length === 1 && src === data.rows[0].key)
                    openItem(data.rows[0]);
            } else if (op === "read" && book && book.key === src) {
                doc = data;
                if (doc.chunks) {
                    cachedKey = backend.fingerprint(src);
                    cachedDoc = doc;
                }
                page = Math.max(0, Math.min(page, data.count - 1));
                arrive();
                restore.restart();
            } else if (op === "chapters" && track && track.key === src) {
                chapters = data.chapters;
                if (data.art) {
                    backend.save("art" + src, data.art);
                    playingCover = data.art;
                    revision++;
                }
            } else if (op === "torrent")
                transfer = Math.round(data.progress * 100) + "%  ·  " + Math.round(data.rate / 1024) + " KiB/s";
        }
    }
    // Leave FFmpeg and the sound server asleep until the first playback request.
    readonly property var player: audioEngine.item || idle
    property bool muteForTest: false
    QtObject {
        id: idle
        readonly property int position: 0
        readonly property int duration: 0
        readonly property bool playing: false
        readonly property real playbackRate: 1
    }
    Loader {
        id: audioEngine
        active: false
        sourceComponent: MediaPlayer {
            audioOutput: AudioOutput {
                objectName: "output"
                muted: win.muteForTest
            }
            onErrorOccurred: (error, description) => notify(description)
            onPlaybackStateChanged: if (playbackState === MediaPlayer.PausedState)
                remember()
            onMediaStatusChanged: {
                if ((mediaStatus === MediaPlayer.LoadedMedia || mediaStatus === MediaPlayer.BufferedMedia) && resumeMs >= 0) {
                    if (resumeMs > 0 && (duration <= 0 || resumeMs < duration - 1000))
                        position = resumeMs;
                    resumeMs = -1;
                }
                if (mediaStatus === MediaPlayer.EndOfMedia && track) {
                    stampAudio(0, true);
                    backend.save("audio" + track.key, 0);
                    backend.save("progress" + track.key, "✓");
                    resumeMs = 0;
                    const rows = backend.library.filter(r => r.kind === 1).sort((a, b) => a.key.localeCompare(b.key, undefined, {
                            numeric: true
                        }));
                    let i = rows.findIndex(r => r.key === track.key);
                    let next = rows[i + 1];
                    if (i >= 0 && track.kind === 1 && next && next.kind === 1 && next.key.slice(0, next.key.lastIndexOf("/")) === track.key.slice(0, track.key.lastIndexOf("/")))
                        Qt.callLater(() => openItem(next));
                }
            }
        }
    }
    // A plain frame. The style draws its own with a shader, which leaves
    // nothing behind the text where graphics are rendered in software.
    component Sheet: Dialog {
        Overlay.modal: Rectangle { color: "#99000000" }
        background: Rectangle {
            color: win.color
            border.color: line
            radius: Math.min(10, theme.radius + 6)
        }
        header: Label {
            visible: !!text
            text: title
            textFormat: Text.PlainText
            elide: Text.ElideRight
            padding: 24
            bottomPadding: 0
            font.pixelSize: 22
        }
    }
    Sheet {
        id: help
        objectName: "help"
        parent: stage
        width: Math.min(550, stage.width - 32)
        height: Math.min(implicitHeight, stage.height - 32)
        implicitWidth: 550
        anchors.centerIn: parent
        modal: true
        title: qsTr("Keyboard shortcuts")
        contentItem: Flickable {
            implicitHeight: keys.implicitHeight
            contentHeight: keys.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            GridLayout {
                id: keys
                width: parent.width
                columns: 2
                rowSpacing: 9
                columnSpacing: 22
                Repeater {
                    model: ["Ctrl+M", qsTr("Compact reader"), "Ctrl+H", qsTr("Home"), "Ctrl+P", qsTr("Now playing"), "Ctrl+O", qsTr("Add files"), "Ctrl+Shift+O", qsTr("Folder"), "Ctrl+L", qsTr("Sources"), "Ctrl+1 / 2 / 3", qsTr("Books") + " · " + qsTr("Audiobooks") + " · " + qsTr("Podcasts"), "Ctrl+F", qsTr("Search"), "Ctrl+G", qsTr("List") + " / " + qsTr("Grid"), "Ctrl+D", qsTr("Bookmark or highlight"), "Ctrl+T / Ctrl+B", qsTr("Contents") + " · " + qsTr("Bookmarks"), "Ctrl+E", qsTr("Text and colors"), "←  →", qsTr("Previous or next page"), "Ctrl+Space", qsTr("Play or pause"), "F11", qsTr("Full screen"), "Ctrl+Q", qsTr("Quit")]
                    Caption {
                        required property string modelData
                        required property int index
                        text: modelData
                        color: index % 2 ? ink : lime
                    }
                }
            }
        }
    }
    Pick.FileDialog {
        id: files
        parentWindow: compact ? pocket : win
        fileMode: Pick.FileDialog.OpenFiles
        onAccepted: {
            for (let url of selectedFiles)
                importPath(backend.path(url));
        }
    }
    Pick.FolderDialog {
        id: folder
        parentWindow: compact ? pocket : win
        onAccepted: importPath(backend.path(selectedFolder))
    }
    Pick.FolderDialog {
        id: syncPicker
        parentWindow: compact ? pocket : win
        title: qsTr("Choose a folder your devices share")
        onAccepted: shareWith(backend.path(selectedFolder))
    }
    DropArea {
        anchors.fill: parent
        onDropped: drop => {
            for (let url of drop.urls)
                importPath(backend.path(url));
        }
    }
    Sheet {
        id: restoreDialog
        parent: stage
        implicitHeight: 256
        property string sourcePath
        anchors.centerIn: parent
        width: Math.min(460, stage.width - 28)
        modal: true
        title: qsTr("Import Bookiro backup?")
        contentItem: Label {
            wrapMode: Text.Wrap
            text: qsTr("Import trusted media into Downloads/Bookiro. Matching podcast positions will be replaced.")
        }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: backend.run("restore", sourcePath, 0)
    }
    Pick.FileDialog {
        id: exportDialog
        parentWindow: compact ? pocket : win
        fileMode: Pick.FileDialog.SaveFile
        defaultSuffix: "zip"
        title: qsTr("Save library to a new ZIP file")
        onAccepted: {
            remember();
            let data = backend.library.map(r => Object.assign({}, r, {
                    state: {
                        marks: JSON.parse(backend.get("marks" + r.key, "[]")),
                        page: Number(backend.get("page" + r.key, 0)),
                        audio: Number(backend.get("audio" + r.key, 0)),
                        cues: JSON.parse(backend.get("cue" + r.key, "[]")),
                        offset: Number(backend.get("offset" + r.key, 0))
                    }
                }));
            backend.run("backup", JSON.stringify({
                path: backend.path(selectedFile),
                rows: data
            }), 0);
        }
    }
    Sheet {
        id: link
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(520, stage.width - 40)
        title: qsTr("Subscribe or download")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onRejected: secret.clear()
        onOpened: address.forceActiveFocus()
        contentItem: ColumnLayout {
            ComboBox {
                id: method
                Layout.fillWidth: true
                model: [qsTr("RSS, Atom or magnet link"), qsTr("Search Apple Podcasts"), "Calibre · OPDS", "FTP / FTPS / SFTP / SMB / WebDAV", qsTr("Find LAN services")]
            }
            TextField {
                id: address
                visible: method.currentIndex !== 4
                Layout.fillWidth: true
                placeholderText: method.currentIndex === 1 ? qsTr("Podcast name") : method.currentIndex === 2 ? "http://server:8080/opds" : "https://…"
                onAccepted: link.accept()
            }
            TextField {
                id: user
                visible: method.currentIndex === 3
                Layout.fillWidth: true
                placeholderText: qsTr("Username (optional)")
            }
            TextField {
                id: secret
                visible: method.currentIndex === 3
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: qsTr("Password for this transfer")
            }
            Caption {
                visible: method.currentIndex === 3
                Layout.fillWidth: true
                text: qsTr("Enter the full URL of a book or audio file.")
            }
        }
        onAccepted: {
            let s = address.text.trim();
            if (method.currentIndex === 4)
                backend.run("services", "lan", 0);
            else if (method.currentIndex === 3) {
                backend.run("remote", JSON.stringify({
                    url: s,
                    user: user.text,
                    secret: secret.text
                }), 0);
                secret.clear();
            } else if (s.startsWith("magnet:"))
                importPath(s);
            else
                backend.run(["feed", "discover", "catalog"][method.currentIndex], s, 0);
            address.clear();
        }
    }
    Sheet {
        id: choices
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(550, stage.width - 40)
        height: Math.min(600, stage.height - 40)
        property var entries: []
        property string mode: ""
        title: mode === "services" ? qsTr("Find LAN services") : mode === "discover" ? qsTr("Select a podcast to subscribe") : "Calibre · OPDS"
        contentItem: ListView {
            clip: true
            model: choices.entries
            ScrollBar.vertical: ScrollBar {}
            delegate: ItemDelegate {
                required property var modelData
                width: ListView.view.width
                contentItem: Caption {
                    text: modelData.title
                }
                onClicked: {
                    choices.close();
                    if (choices.mode === "services") {
                        method.currentIndex = 3;
                        address.text = modelData.link;
                        link.open();
                        return;
                    }
                    backend.run(choices.mode === "discover" ? "feed" : modelData.ext ? "acquire" : "catalog", modelData.ext ? JSON.stringify(modelData) : modelData.link, 0);
                }
            }
        }
    }
    Sheet {
        id: finder
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(stage.width - 48, 620)
        height: Math.min(stage.height - 48, 560)
        title: qsTr("Find text or jump to a section")
        property var matches: []
        function collect() {
            let term = query.text.trim().toLowerCase();
            let rows = [];
            if (doc.count) {
                let number = Number(term);
                if (Number.isInteger(number) && number > 0 && number <= doc.count)
                    rows.push({
                        part: number - 1,
                        pos: 0,
                        label: "→ " + number
                    });
                if (doc.chunks) {
                    for (let i = 0; i < doc.count && rows.length < 1000; i++) {
                        let text = doc.chunks[i];
                        let pos = term ? text.toLowerCase().indexOf(term) : 0;
                        if (pos >= 0)
                            rows.push({
                                part: i,
                                pos: pos,
                                label: text.slice(Math.max(0, pos - 18), pos + 96).replace(/\s+/g, " ")
                            });
                    }
                }
            }
            matches = rows;
        }
        function jumpTo(row) {
            if (!row)
                return;
            close();
            turn(row.part - page);
            anchorChar = row.pos;
            restore.fraction = 0;
            restore.restart();
        }
        onOpened: {
            query.clear();
            collect();
            query.forceActiveFocus();
        }
        Timer {
            id: debounce
            interval: 140
            onTriggered: finder.collect()
        }
        contentItem: ColumnLayout {
            TextField {
                id: query
                Layout.fillWidth: true
                placeholderText: qsTr("Text or number")
                onTextChanged: debounce.restart()
                onAccepted: {
                    finder.collect();
                    finder.jumpTo(finder.matches[0]);
                }
            }
            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                model: finder.matches
                clip: true
                ScrollBar.vertical: ScrollBar {}
                delegate: ItemDelegate {
                    required property var modelData
                    width: ListView.view.width
                    contentItem: Caption {
                        text: (modelData.part + 1) + "   " + modelData.label
                    }
                    onClicked: finder.jumpTo(modelData)
                }
            }
        }
    }
    Sheet {
        id: consent
        parent: stage
        implicitHeight: 268
        property string src
        modal: true
        anchors.centerIn: parent
        width: Math.min(480, stage.width - 28)
        title: qsTr("Start BitTorrent?")
        contentItem: Label {
            wrapMode: Text.Wrap
            text: qsTr("Peers can see your IP address. Files upload while downloading. Save to Downloads/Bookiro and import on completion?")
        }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: queueTorrent(src)
    }
    readonly property var names: [qsTr("Books"), qsTr("Audiobooks"), qsTr("Podcasts"), qsTr("Home"), qsTr("Settings")]
    readonly property var glyphs: ["󰂺", "", "", "", ""]
    readonly property var counts: [0, 1, 2].map(k => backend.library.filter(r => r.kind === k).length)
    // A button reached with Tab keeps Space for itself.
    readonly property bool onButton: !!(compact ? pocket : win).activeFocusControl?.visualFocus
    readonly property int route: settingsOpen ? 4 : home ? 3 : tab
    component Kicker: Caption {
        font.family: "monospace"
        font.letterSpacing: 1.8
        font.capitalization: Font.AllUppercase
        font.pixelSize: 12
        font.bold: true
        color: lime
        // Said outright, so that it mirrors.
        horizontalAlignment: Text.AlignLeft
        Layout.topMargin: 9
        Layout.fillWidth: true
    }
    component Tile: AbstractButton {
        Keys.onReturnPressed: click()
        property string glyph: ""
        property string legend: ""
        implicitHeight: legend ? 102 : 76
        topPadding: legend ? 14 : 12
        hoverEnabled: true
        background: Rectangle {
            radius: Math.min(8, theme.radius + 4)
            color: parent.down ? Qt.alpha(lime, .17) : parent.hovered ? Qt.alpha(lime, .08) : surface
            border.color: parent.hovered || parent.visualFocus ? lime : line
        }
        contentItem: Column {
            anchors.centerIn: parent
            spacing: 5
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                textFormat: Text.PlainText
                text: parent.parent.glyph
                color: lime
                font.family: "JetBrainsMono Nerd Font"
                font.pixelSize: 22
            }
            Caption {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: !!text
                text: parent.parent.legend
                font.family: "monospace"
                font.pixelSize: 18
                font.bold: true
            }
            Caption {
                anchors.horizontalCenter: parent.horizontalCenter
                text: parent.parent.text
                font.pixelSize: 13
                color: dim
            }
        }
    }
    component Recent: AbstractButton {
        id: recent
        required property var row
        Keys.onReturnPressed: click()
        Layout.fillWidth: true
        implicitHeight: Math.max(88, copy.implicitHeight + 24)
        background: Rectangle {
            color: recent.hovered || recent.visualFocus ? surface : "transparent"
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: line
            }
        }
        property string status: {
            let tick = revision;
            return backend.get("progress" + row.key, row.ext);
        }
        onClicked: openItem(row)
        contentItem: Item {
            Rectangle {
                width: 46
                height: 64
                anchors.verticalCenter: parent.verticalCenter
                color: surface
                border.color: line
                Caption {
                    anchors.centerIn: parent
                    text: recent.row.ext
                    color: lime
                    font.family: "monospace"
                    font.pixelSize: 10
                }
                Image {
                    anchors.fill: parent
                    source: {let tick=revision;return recent.row.cover||backend.get("art"+recent.row.key,"")}
                    asynchronous: true
                    sourceSize.width: 126
                    fillMode: Image.PreserveAspectCrop
                    clip: true
                }
            }
            Column {
                id: copy
                x: 61
                width: parent.width - x - 34
                anchors.verticalCenter: parent.verticalCenter
                spacing: 5
                Label {
                    width: parent.width
                    textFormat: Text.PlainText
                    text: recent.row.title
                    wrapMode: Text.Wrap
                    font.pixelSize: narrow ? 15 : 17
                    font.bold: true
                }
                Caption {
                    width: parent.width
                    text: recent.row.author + "   ·   " + recent.status
                    font.pixelSize: 13
                    color: dim
                }
                Rectangle {
                    height: 2
                    width: parent.width
                    color: line
                    Rectangle {
                        height: 2
                        width: parent.width * Math.min(1, (parseFloat(recent.status) || 0) / 100)
                        visible: recent.status.endsWith("%")
                        color: lime
                    }
                }
            }
            Caption {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                text: recent.row.kind === 0 ? "›" : "▶"
                color: lime
                font.pixelSize: 19
            }
        }
    }

    Sheet {
        id: torrentMenu
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(410, stage.width - 32)
        title: "BitTorrent"
        contentItem: ColumnLayout {
            Action {
                text: qsTr("Open torrent file")
                onClicked: {
                    torrentMenu.close();
                    files.open();
                }
            }
            Action {
                text: qsTr("Paste magnet link")
                onClicked: {
                    torrentMenu.close();
                    method.currentIndex = 0;
                    link.open();
                }
            }
        }
    }
    Sheet {
        id: jobs
        objectName: "jobs"
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(480, stage.width - 32)
        title: qsTr("Transfers")
        contentItem: ColumnLayout {
            Caption {
                Layout.fillWidth: true
                text: pending.length ? "BitTorrent   " + pending.length + "    " + transfer : qsTr("No queued torrents")
            }
            ListView {
                Layout.preferredHeight: Math.min(220, contentHeight)
                Layout.fillWidth: true
                clip: true
                model: pending
                delegate: Caption {
                    required property string modelData
                    width: ListView.view.width
                    text: modelData.startsWith("magnet:") ? "Magnet · " + modelData.slice(20, 40) : modelData.split("/").pop()
                    height: 30
                }
            }
            Action {
                visible: pending.length > 0
                text: transfer ? qsTr("Pause") : qsTr("Resume")
                onClicked: {
                    if (transfer)
                        backend.stopTransfer();
                    else
                        runNext();
                }
            }
            Action {
                objectName: "dropTransfer"
                visible: pending.length > 0 && !transfer
                text: qsTr("Remove from queue")
                onClicked: forgetTransfer()
            }
        }
    }
    component Action: Button {
        flat: true
        Keys.onReturnPressed: click()
        font.capitalization: Font.MixedCase
        font.pixelSize: 14
        leftPadding: narrow ? 5 : 10
        rightPadding: narrow ? 5 : 10
        implicitWidth: Math.max(narrow ? 34 : 40, contentItem.implicitWidth + leftPadding + rightPadding + 6)
        implicitHeight: 40
        Material.roundedScale: theme.radius
        property string tip: ""
        ToolTip.visible: tip && hovered && !touched
        ToolTip.delay: 500
        ToolTip.text: tip
        Accessible.name: tip || text
    }
    // An icon button, large enough for a finger.
    component Glyph: Action {
        implicitWidth: 44
        implicitHeight: 44
        leftPadding: 0
        rightPadding: 0
        font.family: icons
        font.pixelSize: 20
    }
    component Jacket: Rectangle {
        id: jacket
        property var row: null
        readonly property bool large: width > 90
        color: ["#28474d", "#5a3529", "#34375c", "#4a4028", "#553045"][Array.from(row ? row.title : "").reduce((v, c) => (v * 31 + c.charCodeAt(0)) % 5, 0)]
        radius: 3
        clip: true
        Caption {
            anchors.centerIn: parent
            width: parent.width - (jacket.large ? 24 : 6)
            text: jacket.row ? jacket.large ? jacket.row.title : glyphs[jacket.row.kind] : ""
            wrapMode: Text.Wrap
            maximumLineCount: 4
            horizontalAlignment: Text.AlignHCenter
            font.family: jacket.large ? "serif" : icons
            font.pixelSize: jacket.large ? Math.max(15, Math.round(jacket.width / 9)) : 18
            color: "#fff0d6"
        }
        Caption {
            visible: jacket.large
            anchors { bottom: parent.bottom; bottomMargin: 12; horizontalCenter: parent.horizontalCenter }
            text: jacket.row ? glyphs[jacket.row.kind] : ""
            font.family: icons
            font.pixelSize: 15
            color: "#b3fff0d6"
        }
        Image {
            anchors.fill: parent
            source: jacket.row ? coverOf(jacket.row) : ""
            sourceSize.width: 400
            asynchronous: true
            fillMode: Image.PreserveAspectCrop
        }
    }
    component Meter: Rectangle {
        property string status: ""
        readonly property real share: status === "✓" ? 1 : status.endsWith("%") ? Math.min(1, (parseFloat(status) || 0) / 100) : 0
        implicitHeight: 3
        radius: 1.5
        color: line
        Rectangle {
            width: parent.width * parent.share
            height: parent.height
            radius: 1.5
            color: lime
        }
    }
    // Shared by covers and rows: click opens, right click or a long press asks.
    component Entry: AbstractButton {
        id: entryButton
        property var row: null
        property bool current: false
        readonly property string status: row ? progressOf(row) : ""
        padding: 0
        hoverEnabled: true
        Accessible.name: row ? row.title + ", " + row.author : ""
        onClicked: openItem(row)
        onPressAndHold: itemMenu.ask(row, entryButton, pressX, pressY)
        Keys.onReturnPressed: click()
        Keys.onMenuPressed: itemMenu.ask(row, entryButton, width / 2, 40)
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: point => itemMenu.ask(entryButton.row, entryButton, point.position.x, point.position.y)
        }
        Glyph {
            z: 2
            anchors { right: parent.right; top: parent.top; margins: 4 }
            visible: entryButton.hovered || touched || entryButton.visualFocus
            text: "󰇙"
            tip: qsTr("More")
            focusPolicy: Qt.NoFocus
            background: Rectangle {
                radius: 6
                color: Qt.alpha(win.color, 0.82)
            }
            onClicked: itemMenu.ask(entryButton.row, this, 0, height)
        }
    }
    component Card: Entry {
        id: card
        // Records are square and books are not.
        readonly property real coverHeight: row && row.kind === 0 ? width * 1.46 : width
        implicitHeight: coverHeight + 70
        background: Item {}
        contentItem: Item {
            Jacket {
                id: front
                width: parent.width
                height: card.coverHeight
                row: card.row
            }
            Rectangle {
                anchors.fill: front
                radius: 3
                color: card.down ? "#40000000" : "transparent"
                border.width: card.current || card.visualFocus ? 3 : 1
                border.color: card.current || card.visualFocus || card.hovered ? lime : line
            }
            Column {
                anchors { left: parent.left; right: parent.right; top: front.bottom; topMargin: 9 }
                spacing: 2
                Caption {
                    width: parent.width
                    text: card.row ? card.row.title : ""
                    font.bold: true
                    font.pixelSize: 14
                }
                Caption {
                    width: parent.width
                    text: card.row ? card.row.author : ""
                    color: dim
                    font.pixelSize: 13
                }
                Item { width: 1; height: 3 }
                Meter {
                    visible: share > 0
                    width: parent.width
                    status: card.status
                }
            }
        }
    }
    component Line: Entry {
        id: listRow
        implicitHeight: 72
        background: Rectangle {
            radius: 6
            color: listRow.hovered ? Qt.alpha(ink, 0.06) : "transparent"
            border.color: listRow.current || listRow.visualFocus ? lime : "transparent"
            border.width: 2
        }
        contentItem: Item {
            Jacket {
                anchors { left: parent.left; leftMargin: 10; verticalCenter: parent.verticalCenter }
                height: 54
                width: listRow.row && listRow.row.kind === 0 ? 38 : 54
                row: listRow.row
            }
            Column {
                anchors { left: parent.left; leftMargin: 78; right: outcome.left; rightMargin: 14; verticalCenter: parent.verticalCenter }
                spacing: 3
                Caption {
                    width: parent.width
                    text: listRow.row ? listRow.row.title : ""
                    font.bold: true
                    font.pixelSize: 15
                }
                Caption {
                    width: parent.width
                    text: listRow.row ? listRow.row.author : ""
                    color: dim
                    font.pixelSize: 13
                }
            }
            Column {
                id: outcome
                anchors { right: parent.right; rightMargin: 58; verticalCenter: parent.verticalCenter }
                width: listRow.width < 560 ? 62 : 110
                spacing: 5
                Caption {
                    width: parent.width
                    horizontalAlignment: Text.AlignRight
                    text: listRow.status || (listRow.row ? listRow.row.ext : "")
                    color: listRow.status ? lime : dim
                    font.family: "monospace"
                    font.pixelSize: 12
                }
                Meter {
                    visible: share > 0
                    width: parent.width
                    status: listRow.status
                }
            }
        }
    }
    component Primary: AbstractButton {
        id: primary
        property string glyph: ""
        implicitHeight: 46
        implicitWidth: caption.implicitWidth + 44
        hoverEnabled: true
        Accessible.name: text
        Keys.onReturnPressed: click()
        background: Rectangle {
            radius: Math.min(8, theme.radius + 4)
            color: primary.down ? Qt.darker(lime, 1.25) : primary.hovered ? Qt.lighter(lime, 1.12) : lime
            border.width: primary.visualFocus ? 3 : 0
            border.color: ink
        }
        contentItem: Item {
            Row {
                id: caption
                anchors.centerIn: parent
                spacing: 10
                Text {
                    visible: !!primary.glyph
                    anchors.verticalCenter: parent.verticalCenter
                    text: primary.glyph
                    font.family: icons
                    font.pixelSize: 18
                    color: limeInk
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: primary.text
                    font.bold: true
                    font.pixelSize: 15
                    color: limeInk
                }
            }
        }
    }
    component SideItem: AbstractButton {
        id: sideItem
        property string glyph: ""
        property string trailing: ""
        property bool chosen: false
        property bool framed: false
        Layout.fillWidth: true
        implicitHeight: wide ? 46 : 60
        padding: 0
        hoverEnabled: true
        Accessible.name: text
        Keys.onReturnPressed: click()
        background: Rectangle {
            radius: Math.min(8, theme.radius + 4)
            color: sideItem.chosen ? Qt.alpha(lime, 0.13) : sideItem.hovered || sideItem.down ? Qt.alpha(ink, 0.07) : "transparent"
            border.color: sideItem.visualFocus ? lime : sideItem.framed ? line : "transparent"
        }
        contentItem: Item {
            Text {
                anchors.horizontalCenter: parent.left
                anchors.horizontalCenterOffset: wide ? 25 : parent.width / 2
                y: wide ? (parent.height - height) / 2 : 9
                text: sideItem.glyph
                textFormat: Text.PlainText
                font.family: icons
                font.pixelSize: 20
                color: sideItem.chosen || sideItem.framed ? lime : dim
            }
            Caption {
                anchors.left: parent.left
                anchors.leftMargin: wide ? 50 : 2
                anchors.right: total.left
                anchors.rightMargin: wide ? 6 : 2
                y: wide ? (parent.height - height) / 2 : parent.height - height - 8
                horizontalAlignment: wide ? Text.AlignLeft : Text.AlignHCenter
                text: sideItem.text
                font.pixelSize: wide ? 14 : 11
                font.bold: sideItem.chosen
                color: sideItem.chosen ? lime : ink
            }
            Caption {
                id: total
                anchors { right: parent.right; rightMargin: wide ? 14 : 0; verticalCenter: parent.verticalCenter }
                text: wide ? sideItem.trailing : ""
                font.family: "monospace"
                font.pixelSize: 12
                color: dim
            }
        }
    }
    // Pick one of a few values, all in sight.
    component Choice: RowLayout {
        id: choice
        property var options: []
        property int chosen: 0
        signal picked(int index)
        spacing: 6
        Repeater {
            model: choice.options
            AbstractButton {
                id: option
                required property int index
                required property string modelData
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                implicitHeight: 44
                hoverEnabled: true
                Accessible.name: modelData
                Keys.onReturnPressed: click()
                background: Rectangle {
                    radius: 6
                    color: option.index === choice.chosen ? Qt.alpha(lime, 0.16) : option.hovered ? Qt.alpha(ink, 0.08) : "transparent"
                    border.color: option.index === choice.chosen || option.visualFocus ? lime : line
                }
                contentItem: Caption {
                    text: option.modelData
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    font.pixelSize: 13
                    color: option.index === choice.chosen ? lime : ink
                }
                onClicked: choice.picked(index)
            }
        }
    }
    component RateButton: Action {
        implicitHeight: 44
        text: player.playbackRate + "×"
        tip: qsTr("Playback speed")
        onClicked: rates.popup(this, 0, -rates.height)
        Menu {
            id: rates
            Repeater {
                model: [0.75, 1, 1.25, 1.5, 1.75, 2, 2.5]
                MenuItem {
                    required property real modelData
                    text: modelData + "×"
                    font.bold: Math.abs(player.playbackRate - modelData) < 0.01
                    onTriggered: player.playbackRate = modelData
                }
            }
        }
    }
    component SleepButton: Action {
        implicitHeight: 44
        text: sleepMinutes ? sleepMinutes + " min" : "󰖔"
        font.family: sleepMinutes ? Qt.application.font.family : icons
        font.pixelSize: sleepMinutes ? 14 : 19
        tip: qsTr("Sleep timer")
        onClicked: naps.popup(this, 0, -naps.height)
        Menu {
            id: naps
            Repeater {
                model: [0, 15, 30, 45, 60, 90]
                MenuItem {
                    required property int modelData
                    text: modelData ? modelData + " min" : qsTr("Off")
                    font.bold: sleepMinutes === modelData
                    onTriggered: sleepMinutes = modelData
                }
            }
        }
    }
    Menu {
        id: itemMenu
        objectName: "itemMenu"
        parent: stage
        property var row: null
        // Where it was asked for. A finger or a key doesn't move the cursor.
        function ask(entry, from, x, y) {
            row = entry;
            const at = from.mapToItem(stage, x, y);
            popup(stage, at.x, at.y);
        }
        MenuItem {
            text: itemMenu.row && itemMenu.row.kind > 0 ? qsTr("Play") : qsTr("Read")
            onTriggered: openItem(itemMenu.row)
        }
        MenuItem {
            text: itemMenu.row && itemMenu.row.kind === 2 ? qsTr("Download episode") : qsTr("Find cover on Open Library")
            onTriggered: backend.run(itemMenu.row.kind === 2 ? "offline" : "cover", JSON.stringify(itemMenu.row), 0)
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Remove from library")
            onTriggered: backend.remove(itemMenu.row.key)
        }
    }
    Menu {
        id: addMenu
        parent: stage
        width: 300
        MenuItem { text: qsTr("Add files"); onTriggered: files.open() }
        MenuItem { text: qsTr("Folder"); onTriggered: folder.open() }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Podcast, feed or link")
            onTriggered: {
                method.currentIndex = 0;
                link.open();
            }
        }
        MenuItem {
            text: "FTP / SMB"
            onTriggered: {
                method.currentIndex = 3;
                link.open();
            }
        }
        MenuItem { text: "BitTorrent"; onTriggered: torrentMenu.open() }
        MenuSeparator {}
        MenuItem { text: qsTr("Transfers"); onTriggered: jobs.open() }
    }
    // One setting: what it is, what it does, and what it is set to.
    component Setting: AbstractButton {
        id: setting
        property string about: ""
        property string value: ""
        Layout.fillWidth: true
        implicitHeight: Math.max(56, words.implicitHeight + 22)
        Accessible.name: text + (value ? ", " + value : "")
        Keys.onReturnPressed: click()
        HoverHandler { cursorShape: Qt.PointingHandCursor }
        background: Rectangle {
            radius: Math.min(8, theme.radius + 4)
            color: setting.down || setting.hovered ? Qt.alpha(lime, 0.08) : "transparent"
            border.width: setting.visualFocus ? 2 : 0
            border.color: lime
        }
        contentItem: RowLayout {
            spacing: 16
            ColumnLayout {
                id: words
                Layout.fillWidth: true
                Layout.leftMargin: 14
                spacing: 2
                Label {
                    Layout.fillWidth: true
                    text: setting.text
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    font.pixelSize: 15
                }
                Label {
                    visible: !!text
                    Layout.fillWidth: true
                    text: setting.about
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    font.pixelSize: 13
                    color: dim
                }
            }
            Caption {
                visible: !!text && !setting.checkable
                Layout.rightMargin: 14
                Layout.maximumWidth: setting.width * 0.4
                text: setting.value
                font.family: "monospace"
                font.pixelSize: 13
                color: lime
            }
            Rectangle {
                visible: setting.checkable
                Layout.rightMargin: 14
                implicitWidth: 44
                implicitHeight: 24
                radius: 12
                color: setting.checked ? lime : "transparent"
                border.color: setting.checked ? lime : dim
                Rectangle {
                    x: setting.checked !== setting.mirrored ? parent.width - width - 4 : 4
                    anchors.verticalCenter: parent.verticalCenter
                    width: 16
                    height: 16
                    radius: 8
                    color: setting.checked ? limeInk : dim
                    Behavior on x { NumberAnimation { duration: 90 } }
                }
            }
        }
    }
    Component {
        id: preferences
        ColumnLayout {
            spacing: 2
            Label {
                visible: !narrow
                text: qsTr("Settings")
                font.pixelSize: 28
                font.bold: true
                Layout.bottomMargin: 8
            }
            Kicker { text: qsTr("Appearance") }
            Setting {
                text: qsTr("Follow Omarchy theme")
                about: qsTr("Use the colors of your desktop instead of Bookiro's own")
                checkable: true
                checked: desktopColors
                onToggled: desktopColors = checked
            }
            Setting {
                text: qsTr("Compact reader")
                about: qsTr("A small window beside your other work")
                value: "Ctrl+M"
                onClicked: present(!compact)
            }
            Kicker { Layout.topMargin: 20; text: qsTr("Listening") }
            Setting {
                text: qsTr("Skip interval")
                about: qsTr("How far the skip buttons jump")
                value: qsTr("%1 s").arg(jump)
                onClicked: jump = jump === 15 ? 30 : jump === 30 ? 10 : 15
            }
            Kicker { Layout.topMargin: 20; text: qsTr("Sync and backup") }
            Setting {
                text: syncFolder ? qsTr("Sync folder") : qsTr("Sync with another device…")
                about: qsTr("Positions, bookmarks and highlights, through a folder you choose")
                value: syncFolder.split("/").pop()
                onClicked: syncPicker.open()
            }
            Setting {
                visible: !!syncFolder
                text: qsTr("Sync now")
                about: syncStatus
                onClicked: syncNow()
            }
            Setting {
                visible: !!syncFolder
                text: qsTr("Turn off sync")
                onClicked: shareWith("")
            }
            Setting {
                text: qsTr("Back up library…")
                onClicked: exportDialog.open()
            }
            Setting {
                text: qsTr("Import backup…")
                onClicked: files.open()
            }
            Kicker { Layout.topMargin: 20; text: qsTr("Help") }
            Setting {
                text: qsTr("Keyboard shortcuts")
                onClicked: help.open()
            }
            Setting {
                text: qsTr("Welcome to Bookiro")
                onClicked: welcome.open()
            }
        }
    }
    component Caption: Label {
        textFormat: Text.PlainText
        elide: Text.ElideRight
    }
    Item {
        id: stage
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+P"
            enabled: !!track
            onActivated: nowPlaying.visible ? nowPlaying.close() : nowPlaying.open()
        }
        Shortcut {
            sequence: "Ctrl+M"
            onActivated: win.present(!compact)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+H"
            onActivated: visit(3)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+,"
            onActivated: visit(4)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Escape"
            enabled: compact && !book && !search.activeFocus && !nowPlaying.visible && !jobs.visible && !torrentMenu.visible && !link.visible && !help.visible && !choices.visible && !consent.visible
            onActivated: dismiss()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl++"
            enabled: !!book
            onActivated: changeType(2)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+-"
            enabled: !!book
            onActivated: changeType(-2)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+1"
            onActivated: {
                visit(0);
            }
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+2"
            onActivated: {
                visit(1);
            }
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+3"
            onActivated: {
                visit(2);
            }
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+L"
            onActivated: link.open()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+G"
            onActivated: grid = !grid
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+Space"
            onActivated: toggle()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "?"
            enabled: !search.activeFocus && !link.visible && !finder.visible
            onActivated: help.open()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+Q"
            onActivated: {
                storePosition();
                Qt.quit();
            }
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+O"
            onActivated: files.open()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+Shift+O"
            onActivated: folder.open()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+F"
            onActivated: {
                if (book)
                    finder.open();
                else {
                    visit(tab);
                    search.forceActiveFocus();
                }
            }
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Escape"
            enabled: !!book && !nowPlaying.visible && !finder.visible && !help.visible && !typeMenu.visible
            onActivated: {
                if (side.visible && !docked)
                    closePanel();
                else if (readingOnly)
                    chrome();
                else
                    back();
            }
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Right"
            enabled: !!book
            onActivated: scroll(1)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Left"
            enabled: !!book
            onActivated: scroll(-1)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "PgDown"
            enabled: !!book
            onActivated: scroll(1)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "PgUp"
            enabled: !!book
            onActivated: scroll(-1)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Space"
            enabled: !onButton && !search.activeFocus && !link.visible && !finder.visible
            onActivated: book ? scroll(1) : toggle()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "F11"
            onActivated: fullScreen()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+D"
            enabled: !!book
            onActivated: markPage()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+T"
            enabled: !!book
            onActivated: openPanel(0)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+E"
            enabled: !!book && !typeMenu.visible
            onActivated: typeMenu.open()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+B"
            enabled: !!book
            onActivated: openPanel(1)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "/"
            enabled: !search.activeFocus && !link.visible && !finder.visible
            onActivated: {
                if (book) {
                    finder.open();
                    return;
                }
                if (home || settingsOpen)
                    visit(tab);
                search.forceActiveFocus();
            }
        }
        parent: compact ? pocket.contentItem : win.contentItem
        anchors.fill: parent
        focus: true
        PointHandler {
            acceptedDevices: PointerDevice.TouchScreen
            onActiveChanged: touched = true
        }
        // The side button of a mouse goes back, as in a browser.
        TapHandler {
            acceptedButtons: Qt.BackButton
            onTapped: book ? back() : visit(3)
        }
        Rectangle {
            anchors.fill: parent
            visible: compact
            color: "transparent"
            border.color: win.line
        }
        ColumnLayout {
            anchors.fill: parent
            spacing: 0
            LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
            LayoutMirroring.childrenInherit: true
            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0
                Rectangle {
                    objectName: "sidebar"
                    visible: !book && !narrow
                    Layout.fillHeight: true
                    Layout.preferredWidth: wide ? 232 : 88
                    color: surface
                    Rectangle {
                        anchors.right: parent.right
                        width: 1
                        height: parent.height
                        color: line
                    }
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: wide ? 14 : 8
                        spacing: 4
                        Item {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 54
                            Image {
                                source: "qrc:/mark.png"
                                x: wide ? -7 : (parent.width - width) / 2
                                anchors.verticalCenter: parent.verticalCenter
                                width: 62
                                height: 62
                                sourceSize: Qt.size(144, 144)
                            }
                            Caption {
                                visible: wide
                                anchors { left: parent.left; leftMargin: 50; verticalCenter: parent.verticalCenter }
                                text: "BOOKIRO"
                                font.family: "monospace"
                                font.bold: true
                                font.pixelSize: 18
                                font.letterSpacing: 3
                            }
                        }
                        Repeater {
                            model: [3, 0, 1, 2]
                            SideItem {
                                required property int modelData
                                glyph: modelData === 3 ? "󰋜" : glyphs[modelData]
                                text: names[modelData]
                                trailing: modelData < 3 && counts[modelData] ? counts[modelData] : ""
                                chosen: route === modelData
                                onClicked: visit(modelData)
                            }
                        }
                        Item {
                            Layout.fillHeight: true
                        }
                        SideItem {
                            visible: pending.length > 0
                            glyph: "󰇚"
                            text: qsTr("Transfers")
                            trailing: transfer.split(" ")[0]
                            onClicked: jobs.open()
                        }
                        SideItem {
                            id: addItem
                            objectName: "add"
                            glyph: "󰐕"
                            text: qsTr("Add")
                            framed: true
                            onClicked: addMenu.popup(addItem, addItem.width + 6, 0)
                        }
                        SideItem {
                            glyph: "󱂪"
                            text: wide ? qsTr("Compact reader") : qsTr("Compact")
                            onClicked: present(true)
                        }
                        SideItem {
                            glyph: glyphs[4]
                            text: names[4]
                            chosen: route === 4
                            onClicked: visit(4)
                        }
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0
                    ColumnLayout {
                        visible: !book && narrow
                        Layout.fillWidth: true
                        Layout.leftMargin: narrow ? 14 : 30
                        Layout.rightMargin: narrow ? 14 : 30
                        Layout.topMargin: narrow ? 8 : 16
                        spacing: 7
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Item {
                                Layout.preferredWidth: 36
                                Layout.preferredHeight: 38
                                Image {
                                    source: "qrc:/mark.png"
                                    anchors.centerIn: parent
                                    width: 66
                                    height: 66
                                    sourceSize: Qt.size(144, 144)
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: visit(3)
                                }
                            }
                            Caption {
                                text: home ? "BOOKIRO" : names[route].toUpperCase()
                                font.family: "monospace"
                                font.bold: true
                                font.pixelSize: narrow ? 18 : 22
                                font.letterSpacing: narrow ? 2 : 4
                                Layout.fillWidth: true
                            }
                            Action {
                                visible: !home && !settingsOpen && tab === 2
                                text: "↻"
                                onClicked: refreshFeeds()
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Refresh")
                            }
                            Action {
                                visible: !home && !settingsOpen
                                text: grid ? "☷" : "⊞"
                                font.pixelSize: 22
                                onClicked: grid = !grid
                                ToolTip.visible: hovered
                                ToolTip.text: grid ? qsTr("List") : qsTr("Grid")
                            }
                            Action {
                                text: "+"
                                font.pixelSize: 24
                                onClicked: files.open()
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Add files")
                            }
                            Action {
                                text: compact ? "⤢" : "▣"
                                font.pixelSize: 19
                                onClicked: present(!compact)
                                ToolTip.visible: hovered
                                ToolTip.text: compact ? qsTr("Expand") : qsTr("Compact reader")
                            }
                            Action {
                                visible: compact
                                text: "×"
                                font.pixelSize: 20
                                onClicked: dismiss()
                            }
                        }
                        Label {
                            visible: home
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            textFormat: Text.PlainText
                            text: counts.map((n, i) => names[i] + "  " + n).join("    ·    ")
                            font.family: "monospace"
                            font.pixelSize: narrow ? 11 : 13
                            color: dim
                        }
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: 1
                            color: line
                            Layout.topMargin: 5
                        }
                    }
                    Flickable {
                        id: dash
                        visible: !book && (home || settingsOpen)
                        Layout.fillHeight: true
                        Layout.fillWidth: true
                        clip: true
                        contentWidth: width
                        contentHeight: dashboard.height + 32
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar {}
                        onVisibleChanged: if (visible)
                            contentY = 0
                        ColumnLayout {
                            id: dashboard
                            // Settings are read, not scanned: keep the lines short.
                            x: narrow ? 14 : Math.max(32, (dash.width - width) / 2)
                            y: narrow ? 10 : 26
                            width: Math.min(dash.width - (narrow ? 28 : 64), settingsOpen ? 760 : 1500)
                            spacing: 10
                            // Large windows: what you were in the middle of, then covers.
                            GridLayout {
                                id: hero
                                visible: home && !narrow && unfinished.length > 0
                                readonly property var first: unfinished[0] || null
                                readonly property bool split: dashboard.width >= 860 && unfinished.length > 1
                                Layout.fillWidth: true
                                columns: split ? 2 : 1
                                columnSpacing: 28
                                rowSpacing: 18
                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 3
                                    Layout.alignment: Qt.AlignTop
                                    implicitHeight: 268
                                    radius: Math.min(10, theme.radius + 6)
                                    color: surface
                                    border.color: line
                                    Jacket {
                                        id: heroCover
                                        anchors { left: parent.left; leftMargin: 24; verticalCenter: parent.verticalCenter }
                                        height: hero.first && hero.first.kind === 0 ? 220 : width
                                        width: hero.first && hero.first.kind === 0 ? 151 : Math.min(220, parent.width * 0.36)
                                        row: hero.first
                                        MouseArea {
                                            anchors.fill: parent
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: openItem(hero.first)
                                        }
                                    }
                                    ColumnLayout {
                                        anchors { left: heroCover.right; leftMargin: 26; right: parent.right; rightMargin: 24; verticalCenter: parent.verticalCenter }
                                        spacing: 8
                                        Kicker {
                                            Layout.topMargin: 0
                                            text: hero.first && hero.first.kind > 0 ? qsTr("Continue listening") : qsTr("Continue reading")
                                        }
                                        Label {
                                            Layout.fillWidth: true
                                            text: hero.first ? hero.first.title : ""
                                            textFormat: Text.PlainText
                                            wrapMode: Text.Wrap
                                            maximumLineCount: 2
                                            elide: Text.ElideRight
                                            font.pixelSize: 27
                                            font.bold: true
                                        }
                                        Caption {
                                            Layout.fillWidth: true
                                            text: hero.first ? hero.first.author : ""
                                            color: dim
                                            font.pixelSize: 15
                                        }
                                        RowLayout {
                                            Layout.topMargin: 4
                                            Layout.bottomMargin: 8
                                            spacing: 12
                                            Meter {
                                                id: heroMeter
                                                visible: share > 0
                                                Layout.fillWidth: true
                                                Layout.maximumWidth: 360
                                                status: hero.first ? progressOf(hero.first) : ""
                                            }
                                            Caption {
                                                text: heroMeter.status
                                                color: lime
                                                font.family: "monospace"
                                                font.pixelSize: 13
                                            }
                                        }
                                        Primary {
                                            objectName: "resume"
                                            glyph: hero.first && hero.first.kind > 0 ? "󰐊" : glyphs[0]
                                            text: hero.first && hero.first.kind > 0 ? qsTr("Listen on") : qsTr("Read on")
                                            onClicked: openItem(hero.first)
                                        }
                                    }
                                }
                                ColumnLayout {
                                    visible: unfinished.length > 1
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 2
                                    Layout.alignment: Qt.AlignTop
                                    spacing: 2
                                    Kicker {
                                        Layout.topMargin: 0
                                        Layout.bottomMargin: 6
                                        text: qsTr("Also in progress")
                                    }
                                    Repeater {
                                        model: home && !narrow ? unfinished.slice(1, 4) : []
                                        Line {
                                            required property var modelData
                                            Layout.fillWidth: true
                                            row: modelData
                                        }
                                    }
                                }
                            }
                            Repeater {
                                model: home && !narrow ? [0, 1, 2] : []
                                ColumnLayout {
                                    id: band
                                    required property int modelData
                                    readonly property int fits: Math.max(2, Math.floor((dashboard.width + 20) / 172))
                                    readonly property var rows: backend.library.filter(r => r.kind === modelData).slice(0, modelData === 2 ? 6 : fits)
                                    visible: rows.length > 0
                                    Layout.fillWidth: true
                                    Layout.topMargin: 16
                                    spacing: 10
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Kicker {
                                            Layout.topMargin: 0
                                            text: band.modelData === 2 ? qsTr("Latest episodes") : names[band.modelData]
                                        }
                                        Action {
                                            rightPadding: 0
                                            text: qsTr("Show all %1").arg(counts[band.modelData])
                                            onClicked: visit(band.modelData)
                                        }
                                    }
                                    RowLayout {
                                        visible: band.modelData !== 2
                                        Layout.fillWidth: true
                                        spacing: 20
                                        Repeater {
                                            model: band.modelData === 2 ? [] : band.rows
                                            Card {
                                                required property var modelData
                                                Layout.alignment: Qt.AlignTop
                                                Layout.preferredWidth: (dashboard.width - 20 * (band.fits - 1)) / band.fits
                                                row: modelData
                                            }
                                        }
                                        Item {
                                            visible: band.rows.length < band.fits
                                            Layout.fillWidth: true
                                        }
                                    }
                                    GridLayout {
                                        visible: band.modelData === 2
                                        Layout.fillWidth: true
                                        columns: dashboard.width >= 860 ? 2 : 1
                                        columnSpacing: 20
                                        rowSpacing: 2
                                        Repeater {
                                            model: band.modelData === 2 ? band.rows : []
                                            Line {
                                                required property var modelData
                                                Layout.fillWidth: true
                                                Layout.preferredWidth: 1
                                                row: modelData
                                            }
                                        }
                                    }
                                }
                            }
                            Repeater {
                                model: home && narrow ? [0, 1, 2] : []
                                ColumnLayout {
                                    id: group
                                    required property int modelData
                                    property var rows: historyRows.filter(r => r.kind === modelData).slice(0, 3)
                                    visible: rows.length > 0
                                    Layout.fillWidth: true
                                    spacing: 2
                                    Kicker {
                                        text: [qsTr("Continue reading"), qsTr("Continue listening"), qsTr("Up next")][group.modelData]
                                    }
                                    Repeater {
                                        model: group.rows
                                        Recent {
                                            required property var modelData
                                            row: modelData
                                        }
                                    }
                                }
                            }
                            ColumnLayout {
                                visible: home && narrow && counts[2] > 0
                                Layout.fillWidth: true
                                spacing: 2
                                Kicker {
                                    text: qsTr("Latest episodes")
                                }
                                Repeater {
                                    model: backend.library.filter(r => r.kind === 2 && !activity.includes(r.key)).slice(0, 2)
                                    Recent {
                                        required property var modelData
                                        row: modelData
                                    }
                                }
                            }
                            ColumnLayout {
                                visible: home && !backend.library.length
                                Layout.fillWidth: true
                                Layout.topMargin: 12
                                spacing: 6
                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    text: qsTr("Bring your library to Bookiro")
                                    font.pixelSize: 21
                                    font.bold: true
                                }
                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    text: qsTr("Drop books, audio or a Calibre folder here")
                                    color: dim
                                }
                                Primary {
                                    Layout.topMargin: 10
                                    visible: !narrow
                                    text: qsTr("Add files")
                                    onClicked: files.open()
                                }
                            }
                            Kicker {
                                visible: home && narrow
                                text: qsTr("Your media")
                            }
                            RowLayout {
                                visible: home && narrow
                                Layout.fillWidth: true
                                spacing: 10
                                Repeater {
                                    model: 3
                                    Tile {
                                        required property int index
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        glyph: glyphs[index]
                                        text: names[index]
                                        legend: String(counts[index])
                                        onClicked: visit(index)
                                    }
                                }
                            }
                            Kicker {
                                visible: narrow
                                text: qsTr("Sources and tools")
                            }
                            GridLayout {
                                visible: narrow
                                Layout.fillWidth: true
                                columns: 3
                                columnSpacing: 10
                                rowSpacing: 9
                                Repeater {
                                    model: ["FTP / SMB", "BitTorrent", qsTr("Add files"), qsTr("Sources"), qsTr("Folder"), qsTr("Transfers")]
                                    Tile {
                                        required property int index
                                        required property string modelData
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        glyph: ["󰒋", "", "", "", "", ""][index]
                                        text: modelData
                                        onClicked: {
                                            if (index === 2)
                                                files.open();
                                            else if (index === 4)
                                                folder.open();
                                            else if (index === 5)
                                                jobs.open();
                                            else if (index === 1)
                                                torrentMenu.open();
                                            else {
                                                method.currentIndex = index === 0 ? 3 : 0;
                                                link.open();
                                            }
                                        }
                                    }
                                }
                            }
                            Loader {
                                active: settingsOpen
                                visible: active
                                Layout.fillWidth: true
                                sourceComponent: preferences
                            }
                        }
                    }
                    ColumnLayout {
                        visible: !book && !home && !settingsOpen
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.leftMargin: narrow ? 14 : 30
                        Layout.rightMargin: narrow ? 14 : 30
                        Layout.topMargin: narrow ? 0 : 22
                        spacing: narrow ? 6 : 12
                        RowLayout {
                            spacing: 10
                            Caption {
                                visible: !narrow
                                Layout.fillWidth: true
                                text: names[tab]
                                font.pixelSize: 26
                                font.bold: true
                            }
                            TextField {
                                id: search
                                objectName: "search"
                                Layout.fillWidth: narrow
                                Layout.preferredWidth: narrow ? 120 : Math.min(380, stage.width * 0.3)
                                Layout.minimumWidth: 0
                                implicitHeight: 48
                                Keys.onDownPressed: shelf.forceActiveFocus()
                                Keys.onEscapePressed: {
                                    clear();
                                    shelf.forceActiveFocus();
                                }
                                placeholderText: narrow ? qsTr("Search") : qsTr("Search library  ·  Ctrl+F")
                                onAccepted: openItem(items[0])
                            }
                            ComboBox {
                                id: sorter
                                model: [qsTr("Imported"), qsTr("Title"), qsTr("Creator")]
                                Layout.preferredWidth: narrow ? 148 : 178
                                implicitHeight: 48
                                font.pixelSize: 13
                            }
                            Glyph {
                                visible: !narrow && tab === 2
                                text: "󰑐"
                                tip: qsTr("Refresh")
                                onClicked: refreshFeeds()
                            }
                            Glyph {
                                visible: !narrow
                                text: grid ? "󰕲" : "󰕰"
                                tip: (grid ? qsTr("List") : qsTr("Grid")) + "  ·  Ctrl+G"
                                onClicked: grid = !grid
                            }
                        }
                        ListView {
                            visible: tab === 2 && shows.length > 1
                            Layout.fillWidth: true
                            implicitHeight: 44
                            orientation: ListView.Horizontal
                            spacing: 8
                            clip: true
                            model: [{ feed: "", title: qsTr("All") }].concat(shows)
                            delegate: AbstractButton {
                                id: chip
                                required property var modelData
                                readonly property bool chosen: onlyFeed === modelData.feed
                                height: 44
                                width: Math.min(260, chipText.implicitWidth + 32)
                                hoverEnabled: true
                                Accessible.name: modelData.title
                                background: Rectangle {
                                    radius: 22
                                    color: chip.chosen ? Qt.alpha(lime, 0.16) : chip.hovered ? Qt.alpha(ink, 0.08) : "transparent"
                                    border.color: chip.chosen || chip.visualFocus ? lime : line
                                }
                                contentItem: Caption {
                                    id: chipText
                                    text: chip.modelData.title
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                    font.pixelSize: 13
                                    color: chip.chosen ? lime : ink
                                }
                                onClicked: onlyFeed = modelData.feed
                            }
                        }
                        GridView {
                            id: shelf
                            objectName: "shelf"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            // Covers line up with the title, their outlines fit outside.
                            Layout.leftMargin: -10
                            Layout.rightMargin: -10
                            clip: true
                            readonly property int across: Math.max(2, Math.floor(width / (narrow ? 150 : 190)))
                            cellWidth: grid ? width / across : width
                            cellHeight: grid ? (cellWidth - 20) * (tab === 0 ? 1.46 : 1) + 92 : 76
                            model: []
                            // A changed library must not send the reader back to the top.
                            property string shown: ""
                            function fill() {
                                const what = [tab, onlyFeed, sorter.currentIndex, search.text].join("\n");
                                const same = what === shown && model.length > 0;
                                const top = contentY - originY, index = currentIndex, key = model[index]?.key;
                                shown = what;
                                model = items;
                                if (!same)
                                    return;
                                const found = items.findIndex(row => row.key === key);
                                currentIndex = found >= 0 ? found : Math.min(index, items.length - 1);
                                forceLayout();
                                contentY = originY + Math.max(0, Math.min(top, contentHeight - height));
                            }
                            Component.onCompleted: fill()
                            Connections {
                                target: win
                                function onItemsChanged() {
                                    shelf.fill();
                                }
                            }
                            keyNavigationEnabled: true
                            boundsBehavior: Flickable.StopAtBounds
                            Keys.onReturnPressed: openItem(items[currentIndex])
                            Keys.onMenuPressed: if (currentItem)
                                itemMenu.ask(items[currentIndex], currentItem, currentItem.width / 2, 40)
                            ScrollBar.vertical: ScrollBar {}
                            delegate: Item {
                                id: cell
                                required property var modelData
                                readonly property bool current: GridView.isCurrentItem && shelf.activeFocus && !touched
                                width: shelf.cellWidth
                                height: shelf.cellHeight
                                Loader {
                                    anchors { fill: parent; leftMargin: grid ? 10 : 0; rightMargin: 10; topMargin: grid ? 8 : 2; bottomMargin: 2 }
                                    sourceComponent: grid ? asCard : asLine
                                }
                                Component {
                                    id: asCard
                                    Card {
                                        row: cell.modelData
                                        current: cell.current
                                        focusPolicy: Qt.NoFocus
                                    }
                                }
                                Component {
                                    id: asLine
                                    Line {
                                        row: cell.modelData
                                        current: cell.current
                                        focusPolicy: Qt.NoFocus
                                    }
                                }
                            }
                            Column {
                                visible: !items.length
                                anchors.centerIn: parent
                                spacing: 14
                                Caption {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    font.pixelSize: narrow ? 19 : 26
                                    font.family: "serif"
                                    text: search.text ? qsTr("No matches") : tab === 2 ? qsTr("Subscribe to a podcast") : qsTr("Bring your library to Bookiro")
                                }
                                Caption {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    opacity: 0.7
                                    text: tab === 2 ? qsTr("Add an RSS or Atom feed above") : qsTr("Drop books, audio or a Calibre folder here")
                                }
                            }
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        visible: !!book
                        spacing: 0
                        RowLayout {
                            visible: !readingOnly
                            Layout.fillWidth: true
                            Layout.margins: 4
                            spacing: narrow ? 0 : 2
                            Glyph {
                                text: mirrored ? "󰁔" : "󰁍"
                                tip: qsTr("Library") + "  ·  Esc"
                                onClicked: back()
                            }
                            Glyph {
                                text: "󰉹"
                                tip: qsTr("Contents") + "  ·  Ctrl+T"
                                highlighted: panel
                                onClicked: panel ? closePanel() : openPanel(panelTab)
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.leftMargin: 8
                                spacing: 0
                                Caption {
                                    Layout.fillWidth: true
                                    text: book ? book.title : ""
                                    font.bold: true
                                    font.pixelSize: 14
                                }
                                Caption {
                                    Layout.fillWidth: true
                                    visible: !!text
                                    text: places[chapter] ? places[chapter].title : ""
                                    font.pixelSize: 12
                                    color: dim
                                }
                            }
                            Glyph {
                                objectName: "find"
                                text: "󰍉"
                                tip: qsTr("Find text or jump to a section") + "  ·  Ctrl+F"
                                onClicked: finder.open()
                            }
                            Glyph {
                                text: body.selectedText.length ? "󰙒" : "󰃃"
                                tip: qsTr("Bookmark or highlight") + "  ·  Ctrl+D"
                                onClicked: markPage()
                            }
                            Glyph {
                                id: typeButton
                                text: "Aa"
                                font.family: Qt.application.font.family
                                font.pixelSize: 17
                                tip: qsTr("Text and colors") + "  ·  Ctrl+E"
                                highlighted: typeMenu.visible
                                onClicked: typeMenu.visible ? typeMenu.close() : typeMenu.open()
                                Popup {
                                    id: typeMenu
                                    objectName: "typeMenu"
                                    y: typeButton.height + 6
                                    x: typeButton.width - width
                                    width: Math.min(340, stage.width - 24)
                                    margins: 12
                                    padding: 18
                                    focus: true
                                    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
                                    background: Rectangle {
                                        color: win.color
                                        border.color: line
                                        radius: Math.min(10, theme.radius + 6)
                                    }
                                    contentItem: ColumnLayout {
                                        spacing: 10
                                        // An open popup keeps the window's own shortcuts out.
                                        Shortcut {
                                            sequence: "Ctrl+E"
                                            enabled: typeMenu.visible
                                            onActivated: typeMenu.close()
                                        }
                                        Kicker {
                                            Layout.topMargin: 0
                                            text: doc.image ? qsTr("Zoom") : qsTr("Text size")
                                        }
                                        RowLayout {
                                            Action { implicitWidth: 64; implicitHeight: 44; text: "A−"; tip: "Ctrl+−"; onClicked: changeType(-2) }
                                            Caption {
                                                Layout.fillWidth: true
                                                horizontalAlignment: Text.AlignHCenter
                                                text: doc.image ? Math.round(zoom * 100) + "%" : size
                                            }
                                            Action { implicitWidth: 64; implicitHeight: 44; text: "A+"; tip: "Ctrl++"; onClicked: changeType(2) }
                                        }
                                        Choice {
                                            visible: !doc.image
                                            Layout.fillWidth: true
                                            options: [qsTr("Serif"), qsTr("Sans"), qsTr("Mono")]
                                            chosen: typeface
                                            onPicked: index => {
                                                preserveLine();
                                                typeface = index;
                                            }
                                        }
                                        Kicker {
                                            visible: !doc.image
                                            text: qsTr("Line spacing")
                                        }
                                        Choice {
                                            visible: !doc.image
                                            Layout.fillWidth: true
                                            options: [qsTr("Tight"), qsTr("Normal"), qsTr("Airy")]
                                            chosen: leading < 1.35 ? 0 : leading < 1.6 ? 1 : 2
                                            onPicked: index => {
                                                preserveLine();
                                                leading = [1.2, 1.45, 1.7][index];
                                            }
                                        }
                                        Kicker {
                                            text: qsTr("Page color")
                                        }
                                        RowLayout {
                                            spacing: 10
                                            Repeater {
                                                model: papers
                                                AbstractButton {
                                                    id: swatch
                                                    required property int index
                                                    required property var modelData
                                                    Layout.fillWidth: true
                                                    implicitHeight: 48
                                                    Accessible.name: qsTr("Page color") + " " + (index + 1)
                                                    background: Rectangle {
                                                        radius: 6
                                                        color: swatch.modelData.back
                                                        border.width: paper === swatch.index ? 3 : 1
                                                        border.color: paper === swatch.index || swatch.visualFocus ? lime : line
                                                    }
                                                    contentItem: Text {
                                                        text: "Aa"
                                                        font.family: "serif"
                                                        font.pixelSize: 18
                                                        color: swatch.modelData.ink
                                                        horizontalAlignment: Text.AlignHCenter
                                                        verticalAlignment: Text.AlignVCenter
                                                    }
                                                    onClicked: paper = index
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            Glyph {
                                text: compact ? "󰘖" : "󱂪"
                                tip: (compact ? qsTr("Expand") : qsTr("Compact reader")) + "  ·  Ctrl+M"
                                onClicked: present(!compact)
                            }
                            Glyph {
                                visible: !narrow
                                text: "󰊓"
                                tip: qsTr("Full screen") + "  ·  F11"
                                onClicked: fullScreen()
                            }
                        }
                        Item {
                            id: desk
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Rectangle {
                                id: paperArea
                                TapHandler {
                                    gesturePolicy: TapHandler.DragThreshold
                                    onTapped: (point, button) => {
                                        if (!doc.count || body.selectedText.length || view.moving || point.position.x > paperArea.width - 14)
                                            return;
                                        if (point.position.x < paperArea.width * 0.2)
                                            scroll(-1);
                                        else if (point.position.x > paperArea.width * 0.8)
                                            scroll(1);
                                        else
                                            chrome();
                                    }
                                }
                                anchors { top: parent.top; bottom: parent.bottom; right: parent.right; left: side.visible && docked ? side.right : parent.left }
                                color: papers[paper].back
                                // Use the actual laid-out baseline at either edge. Only hide
                                // incomplete text lines, never mask a large illustration.
                                function clippedLine(y, atBottom) {
                                    if (!doc.chunks || !body.length || !body.contentHeight || view.moving)
                                        return 0;
                                    const line = body.positionToRectangle(body.positionAt(1, Math.max(0, y)));
                                    if (line.height > size * 2.4 || line.y >= y - 0.5 || line.y + line.height <= y + 0.5)
                                        return 0;
                                    return Math.ceil(atBottom ? y - line.y : line.y + line.height - y) + 1;
                                }
                                Flickable {
                                    id: view
                                    objectName: "viewport"
                                    onContentYChanged: hold()
                                    // The text has already moved, so go by what was held.
                                    onWidthChanged: {
                                        if (doc.chunks && !restore.running) {
                                            stampReading();
                                            anchorChar = held;
                                            restore.fraction = 0;
                                            rebase = true;
                                        }
                                        settled = null;
                                        if (doc.count)
                                            restore.restart();
                                    }
                                    anchors.fill: parent
                                    anchors.topMargin: doc.chunks ? (narrow ? 12 : 20) : 0
                                    anchors.bottomMargin: anchors.topMargin
                                    clip: true
                                    contentWidth: doc.image ? width * zoom : width
                                    contentHeight: doc.image ? height * zoom : Math.max(height, body.contentHeight + 2 * body.y)
                                    boundsBehavior: Flickable.StopAtBounds
                                    ScrollBar.vertical: ScrollBar {}
                                    TextEdit {
                                        id: body
                                        activeFocusOnPress: false
                                        readOnly: true
                                        selectByMouse: true
                                        persistentSelection: true
                                        textFormat: TextEdit.RichText
                                        objectName: "readerText"
                                        width: Math.max(40, Math.min(view.width - (narrow ? 36 : 96), size * 33))
                                        x: (view.width - width) / 2
                                        y: 0
                                        wrapMode: Text.Wrap
                                        font.family: ["serif", "sans-serif", "monospace"][typeface]
                                        font.pixelSize: size
                                        color: papers[paper].ink
                                        text: doc.chunks ? markup(doc.chunks[page] || "") : ""
                                    }
                                    Image {
                                        width: view.width * zoom
                                        height: view.height * zoom
                                        source: doc.image || ""
                                        fillMode: Image.PreserveAspectFit
                                        asynchronous: true
                                    }
                                }
                                Rectangle {
                                    anchors.left: view.left
                                    anchors.right: view.right
                                    anchors.rightMargin: 12
                                    anchors.top: view.top
                                    height: paperArea.clippedLine(view.contentY, false)
                                    color: paperArea.color
                                }
                                Rectangle {
                                    anchors.left: view.left
                                    anchors.right: view.right
                                    anchors.rightMargin: 12
                                    anchors.bottom: view.bottom
                                    height: paperArea.clippedLine(view.contentY + view.height, true)
                                    color: paperArea.color
                                }
                                BusyIndicator {
                                    running: !!book && !doc.count
                                    anchors.centerIn: parent
                                }
                            }
                            // Beside the text on a large window, above it on a small one.
                            Rectangle {
                                objectName: "shade"
                                anchors.fill: parent
                                visible: side.visible && !docked
                                color: "#99000000"
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: closePanel()
                                }
                            }
                            Rectangle {
                                id: side
                                objectName: "side"
                                visible: panel && !readingOnly
                                anchors { top: parent.top; bottom: parent.bottom; left: parent.left }
                                width: Math.min(320, desk.width - 44)
                                color: surface
                                // Keep taps from turning the page underneath.
                                MouseArea {
                                    anchors.fill: parent
                                }
                                ColumnLayout {
                                    anchors.fill: parent
                                    anchors.margins: 12
                                    spacing: 10
                                    Choice {
                                        Layout.fillWidth: true
                                        options: [qsTr("Contents"), qsTr("Bookmarks") + (marks.length ? "  " + marks.length : "")]
                                        chosen: panelTab
                                        onPicked: index => panelTab = index
                                    }
                                    ListView {
                                        visible: panelTab === 0
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        clip: true
                                        model: places
                                        boundsBehavior: Flickable.StopAtBounds
                                        ScrollBar.vertical: ScrollBar {}
                                        onVisibleChanged: if (visible && chapter >= 0)
                                            positionViewAtIndex(chapter, ListView.Center)
                                        delegate: ItemDelegate {
                                            id: placeRow
                                            required property int index
                                            required property var modelData
                                            width: ListView.view.width
                                            height: 44
                                            leftPadding: 12 + modelData.level * 16
                                            background: Rectangle {
                                                radius: 6
                                                color: placeRow.index === chapter ? Qt.alpha(lime, 0.13) : placeRow.hovered ? Qt.alpha(ink, 0.07) : "transparent"
                                            }
                                            contentItem: Caption {
                                                text: placeRow.modelData.title
                                                verticalAlignment: Text.AlignVCenter
                                                font.pixelSize: 14
                                                font.bold: placeRow.index === chapter
                                                color: placeRow.index === chapter ? lime : ink
                                            }
                                            onClicked: jumpTo(modelData.page, modelData.start)
                                        }
                                        Label {
                                            anchors.centerIn: parent
                                            width: parent.width - 30
                                            visible: !places.length
                                            wrapMode: Text.Wrap
                                            horizontalAlignment: Text.AlignHCenter
                                            color: dim
                                            text: qsTr("This book has no table of contents")
                                        }
                                    }
                                    ListView {
                                        visible: panelTab === 1
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        clip: true
                                        model: marks
                                        boundsBehavior: Flickable.StopAtBounds
                                        ScrollBar.vertical: ScrollBar {}
                                        delegate: ItemDelegate {
                                            id: markRow
                                            required property int index
                                            required property var modelData
                                            width: ListView.view.width
                                            enabled: modelData.page >= 0
                                            rightPadding: 48
                                            contentItem: Column {
                                                spacing: 3
                                                Caption {
                                                    width: parent.width
                                                    wrapMode: Text.Wrap
                                                    maximumLineCount: 3
                                                    text: markRow.modelData.label
                                                    font.pixelSize: 14
                                                }
                                                Caption {
                                                    text: (markRow.modelData.end > markRow.modelData.start ? "󰙒  " : "󰃀  ") + (markRow.modelData.page < 0 ? "?" : markRow.modelData.page + 1)
                                                    font.family: icons
                                                    font.pixelSize: 12
                                                    color: lime
                                                }
                                            }
                                            onClicked: jumpTo(modelData.page, doc.chunks && modelData.end > modelData.start ? modelData.start : -1, modelData.offset)
                                            Glyph {
                                                anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                                                text: "󰅖"
                                                font.pixelSize: 16
                                                tip: qsTr("Remove")
                                                onClicked: dropMark(markRow.index)
                                            }
                                        }
                                        Label {
                                            anchors.centerIn: parent
                                            width: parent.width - 30
                                            visible: !marks.length
                                            wrapMode: Text.Wrap
                                            horizontalAlignment: Text.AlignHCenter
                                            color: dim
                                            text: qsTr("Select text and press Ctrl+D")
                                        }
                                    }
                                }
                            }
                        }
                        RowLayout {
                            visible: !readingOnly
                            Layout.fillWidth: true
                            Layout.leftMargin: 4
                            Layout.rightMargin: 4
                            spacing: 4
                            Glyph {
                                text: mirrored ? "󰅂" : "󰅁"
                                tip: qsTr("Previous or next page") + "  ·  ←  →"
                                onClicked: scroll(-1)
                            }
                            Slider {
                                id: where
                                objectName: "where"
                                Layout.fillWidth: true
                                implicitHeight: 44
                                focusPolicy: Qt.NoFocus
                                from: 0
                                to: Math.max(1, doc.image ? doc.count - 1 : doc.count || 1)
                                stepSize: doc.image ? 1 : 0
                                Accessible.name: qsTr("Position in the book")
                                Binding on value {
                                    when: !where.pressed
                                    value: page + (doc.image ? 0 : view.contentY / Math.max(1, view.contentHeight))
                                }
                                // Load the place when the handle is let go, not on the way.
                                onPressedChanged: {
                                    if (pressed || !doc.count)
                                        return;
                                    const part = Math.min(doc.count - 1, Math.floor(value));
                                    if (doc.image)
                                        turn(part - page);
                                    else
                                        jumpTo(part, -1, value - part);
                                }
                            }
                            Caption {
                                Layout.minimumWidth: 46
                                horizontalAlignment: Text.AlignRight
                                font.family: "monospace"
                                font.pixelSize: 13
                                color: dim
                                text: doc.image ? Math.round(where.value + 1) + " / " + doc.count : Math.round(100 * (where.pressed ? where.value / where.to : (page + Math.min(1, (view.contentY + view.height) / Math.max(1, view.contentHeight))) / Math.max(1, doc.count))) + "%"
                            }
                            Glyph {
                                text: mirrored ? "󰅁" : "󰅂"
                                tip: qsTr("Previous or next page") + "  ·  ←  →"
                                onClicked: scroll(1)
                            }
                        }
                    }
                }
            }
            RowLayout {
                Action {
                    visible: !transfer
                    text: qsTr("Remove from queue")
                    onClicked: forgetTransfer()
                }
                visible: pending.length > 0 && narrow
                Layout.alignment: Qt.AlignHCenter
                Caption {
                    text: "BitTorrent   " + pending.length + "   " + transfer
                }
                Action {
                    text: transfer ? qsTr("Pause") : qsTr("Resume")
                    onClicked: {
                        if (transfer) {
                            backend.stopTransfer();
                            transfer = "";
                        } else
                            runNext();
                    }
                }
            }
            Rectangle {
                visible: !!track && !(book && readingOnly)
                Layout.fillWidth: true
                implicitHeight: narrow ? 112 : 92
                color: surface
                Rectangle {
                    width: parent.width
                    height: 1
                    color: line
                }
                // What plays on the left, the controls in the middle where the
                // eye is, and the rest on the right.
                RowLayout {
                    visible: !narrow
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 12
                    spacing: 16
                    AbstractButton {
                        Layout.preferredWidth: 1
                        Layout.fillWidth: true
                        implicitHeight: 68
                        Accessible.name: qsTr("Now playing")
                        onClicked: nowPlaying.open()
                        contentItem: RowLayout {
                            spacing: 14
                            Jacket {
                                implicitWidth: 60
                                implicitHeight: 60
                                row: track
                            }
                            ColumnLayout {
                                spacing: 3
                                Caption {
                                    Layout.fillWidth: true
                                    text: track ? track.title : ""
                                    font.bold: true
                                    font.pixelSize: 14
                                }
                                Caption {
                                    Layout.fillWidth: true
                                    text: track ? track.author : ""
                                    font.pixelSize: 13
                                    color: dim
                                }
                            }
                        }
                    }
                    ColumnLayout {
                        Layout.preferredWidth: 2
                        Layout.fillWidth: true
                        spacing: 0
                        RowLayout {
                            Layout.alignment: Qt.AlignHCenter
                            spacing: 6
                            Glyph { text: "󰒮"; tip: qsTr("Previous chapter"); onClicked: chapterStep(false) }
                            Action { implicitHeight: 44; text: "−" + jump; tip: qsTr("Back %1 seconds").arg(jump); onClicked: seekTo(player.position - jump * 1000) }
                            AbstractButton {
                                id: playButton
                                implicitWidth: 44
                                implicitHeight: 44
                                hoverEnabled: true
                                Accessible.name: qsTr("Play or pause")
                                background: Rectangle {
                                    radius: 22
                                    color: playButton.hovered ? Qt.lighter(lime, 1.12) : lime
                                    border.width: playButton.visualFocus ? 3 : 0
                                    border.color: ink
                                }
                                contentItem: Text {
                                    text: player.playing ? "󰏤" : "󰐊"
                                    font.family: icons
                                    font.pixelSize: 24
                                    color: limeInk
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                onClicked: toggle()
                            }
                            Action { implicitHeight: 44; text: "+" + jump; tip: qsTr("Forward %1 seconds").arg(jump); onClicked: seekTo(player.position + jump * 1000) }
                            Glyph { text: "󰒭"; tip: qsTr("Next chapter"); onClicked: chapterStep(true) }
                        }
                        RowLayout {
                            spacing: 8
                            Caption { text: clock(player.position); font.family: "monospace"; font.pixelSize: 12; color: dim }
                            Slider {
                                Layout.fillWidth: true
                                implicitHeight: 32
                                from: 0
                                to: Math.max(1, player.duration)
                                value: player.position
                                Accessible.name: qsTr("Position")
                                onMoved: seekTo(value)
                            }
                            Caption { text: clock(player.duration); font.family: "monospace"; font.pixelSize: 12; color: dim }
                        }
                    }
                    RowLayout {
                        Layout.preferredWidth: 1
                        Layout.fillWidth: true
                        spacing: 2
                        Item { Layout.fillWidth: true }
                        RateButton {}
                        SleepButton {}
                        Glyph { text: "󰘖"; tip: qsTr("Now playing") + "  ·  Ctrl+P"; onClicked: nowPlaying.open() }
                        Glyph { text: "󰅖"; tip: qsTr("Close player"); onClicked: closePlayer() }
                    }
                }
                ColumnLayout {
                    visible: narrow
                    anchors.fill: parent
                    anchors.leftMargin: narrow ? 6 : 16
                    anchors.rightMargin: narrow ? 6 : 16
                    spacing: 0
                    RowLayout {
                        Action {
                            text: "⤢"
                            onClicked: nowPlaying.open()
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Now playing")
                        }
                        Caption {
                            Layout.fillWidth: true
                            visible: !narrow
                            text: track ? track.title : ""
                            font.bold: true
                        }
                        Action {
                            visible: !narrow || stage.width > 434
                            text: "−" + jump
                            onClicked: player.position = Math.max(0, player.position - jump * 1000)
                        }
                        Action {
                            text: player.playing ? "Ⅱ" : "▶"
                            onClicked: toggle()
                        }
                        Action {
                            visible: !narrow || stage.width > 434
                            text: "+" + jump
                            onClicked: player.position = Math.min(player.duration, player.position + jump * 1000)
                        }
                        RateButton {}
                        SleepButton {}
                        Action {
                            text: "×"
                            tip: qsTr("Close player")
                            onClicked: closePlayer()
                        }
                    }
                    RowLayout {
                        ComboBox {
                            visible: chapters.length > 0
                            model: chapters
                            textRole: "name"
                            Layout.preferredWidth: 150
                            onActivated: i => player.position = chapters[i].ms
                        }
                        Caption {
                            text: clock(player.position)
                        }
                        Slider {
                            Layout.fillWidth: true
                            from: 0
                            to: Math.max(1, player.duration)
                            value: player.position
                            onMoved: player.position = value
                        }
                        Caption {
                            text: clock(player.duration)
                        }
                    }
                }
            }
            Rectangle {
                objectName: "bottomBar"
                visible: !book && narrow
                Layout.fillWidth: true
                implicitHeight: 64
                color: win.color
                Rectangle {
                    width: parent.width
                    height: 1
                    color: line
                }
                Row {
                    anchors.fill: parent
                    Repeater {
                        model: [0, 1, 3, 2, 4]
                        AbstractButton {
                            id: nav
                            required property int modelData
                            property bool chosen: route === modelData
                            width: parent.width / 5
                            height: parent.height
                            onClicked: visit(modelData)
                            background: Rectangle {
                                color: nav.hovered || nav.visualFocus ? surface : "transparent"
                                Rectangle {
                                    width: 42
                                    height: 2
                                    color: lime
                                    visible: nav.chosen
                                    anchors.horizontalCenter: parent.horizontalCenter
                                }
                            }
                            contentItem: Column {
                                spacing: 1
                                anchors.centerIn: parent
                                Item {
                                    width: parent.width
                                    height: 32
                                    Caption {
                                        visible: nav.modelData !== 3
                                        anchors.centerIn: parent
                                        text: glyphs[nav.modelData]
                                        font.family: "JetBrainsMono Nerd Font"
                                        font.pixelSize: 20
                                        color: nav.chosen ? lime : dim
                                    }
                                    Image {
                                        visible: nav.modelData === 3
                                        anchors.centerIn: parent
                                        source: "qrc:/mark.png"
                                        width: 52
                                        height: 52
                                        sourceSize: Qt.size(96, 96)
                                    }
                                }
                                Caption {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    text: names[nav.modelData]
                                    font.pixelSize: narrow ? 11 : 13
                                    font.bold: nav.chosen
                                    color: nav.chosen ? lime : dim
                                }
                            }
                        }
                    }
                }
            }
        }
        // A passing note never moves what is being read.
        Rectangle {
            visible: !!message
            anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: track ? 128 : 84 }
            width: Math.min(stage.width - 32, note.implicitWidth + 36)
            height: note.height + 24
            radius: Math.min(8, theme.radius + 4)
            color: win.color
            border.color: lime
            Label {
                id: note
                anchors.centerIn: parent
                width: Math.min(implicitWidth, stage.width - 68)
                text: message
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
            }
            TapHandler {
                onTapped: message = ""
            }
        }
    }
}
