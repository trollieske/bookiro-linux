import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Dialogs as Pick
import QtMultimedia
import Bookiro.Playback
import "locator.js" as Locator
import "reasons.js" as Reasons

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
    readonly property color faint: Qt.alpha(ink, 0.68)
    property bool compact: false
    // One interface in three layouts. Narrow windows and the panel use the
    // bottom bar, laptops and half screens an icon rail, large ones a sidebar.
    // The width is 0 until the window is laid out, which says nothing yet.
    readonly property bool narrow: stage.width > 0 && stage.width < 690
    readonly property bool wide: stage.width >= 1080
    // Hover reveals secondary buttons. A finger can't hover, so once the
    // screen has been touched they stay visible.
    property bool touched: false
    readonly property string icons: "JetBrainsMono Nerd Font"
    readonly property color limeInk: desktopColors ? theme.accentForeground : "#101010"
    property bool home: true
    property bool settingsOpen: false
    property var activity: JSON.parse(backend.get("recent", "[]"))
    // Copied once: every look into backend.library converts its rows again.
    readonly property var library: Array.from(backend.library)
    readonly property var kinds: [0, 1, 2].map(k => {
        const rows = library.filter(r => r.kind === k);
        // The newest episode first, whichever show was fetched last.
        return k === 2 && rows.some(r => r.date) ? rows.sort((a, b) => (b.date || 0) - (a.date || 0)) : rows;
    })
    readonly property var historyRows: {
        let source = library;
        return activity.map(key => source.find(row => row.key === key)).filter(x => !!x);
    }
    function visit(index) {
        if (nowPlaying.visible)
            nowPlaying.close();
        if (book)
            back();
        dash.contentY = 0;
        shelf.keep();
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
    function hidePanel() {
        storePosition();
        placer.close();
        if (!track && !transfer)
            Qt.quit();
    }
    function raiseCurrent() {
        // MPRIS Raise should neither toggle a visible panel nor change modes.
        if (compact && !pocket.visible) {
            present(true);
        } else if (compact) {
            placer.front(false);
        } else {
            win.show();
            win.requestActivate();
        }
    }
    function present(small) {
        if (small && compact && pocket.visible) {
            placer.front(true);
            return;
        }
        if (book && doc.chunks && !restore.running)
            preserveLine();
        compact = small;
        if (small) {
            placer.open();
            if (Qt.platform.pluginName !== "wayland")
                pocket.requestActivate();
            win.hide();
            if (!book && !track && home && !settingsOpen) {
                const lastBook = kinds[0].find(r => r.key === backend.get("lastBook", ""));
                if (lastBook)
                    openFrom(lastBook, false);
            }
        } else {
            win.show();
            placer.close();
            win.requestActivate();
        }
        stage.forceActiveFocus();
        Qt.callLater(() => {
            if (book)
                focusText();
            else if (!home && !settingsOpen)
                shelf.forceActiveFocus();
        });
    }
    ApplicationWindow {
        id: pocket
        objectName: "pocket"
        transientParent: null
        flags: Qt.Tool | Qt.FramelessWindowHint
        title: "Bookiro"
        color: win.color
        Material.theme: win.Material.theme
        Material.accent: win.lime
        Material.background: win.color
        Material.foreground: win.ink
        // Closing the only window would end the app, and what it plays. When the app
        // is to end, the panel is hidden before it is asked.
        onClosing: close => {
            if (!pocket.visible)
                return;
            close.accepted = false;
            storePosition();
            placer.close();
        }
        PanelFrame {
            // Beside the overlay, not below it.
            parent: {
                let top = pocket.contentItem;
                while (top.parent)
                    top = top.parent;
                return top;
            }
            anchors.fill: parent
            visible: compact
            mover: placer
            ink: win.faint
        }
    }
    Panel {
        id: placer
        objectName: "placer"
        window: pocket
        onDismissed: hidePanel()
        places: backend.get("panelPlaces", {})
        onPlacesChanged: backend.save("panelPlaces", places)
    }
    property int tab: Number(backend.get("tab", 0))
    property var book: null
    property bool readingOnly: false
    function chrome() {
        preserveLine();
        readingOnly = !readingOnly;
    }
    // Text as a book with pages to turn, or as one long page to scroll.
    property int bookMode: Number(backend.get("bookMode", 1))
    onBookModeChanged: backend.save("bookMode", bookMode)
    readonly property bool paged: bookMode === 1 && !!doc.chunks
    readonly property var reader: leaves.item
    // Pictures of pages are not bound.
    function binds(row) {
        return bookMode === 1 && !!row && !/^(pdf|cbz|cbr)$/i.test(row.ext);
    }
    readonly property bool selecting: paged ? !!reader && !!reader.selectedText.length : body.selectedText.length > 0
    property var leftAt: null
    function readAs(mode) {
        if (mode === bookMode)
            return;
        const text = !!doc.chunks && !restore.running;
        let at = text ? readingAnchor() : 0;
        // Straight back to the book, it is on the page it was on.
        if (leftAt && leftAt.page === page && leftAt.y === view.contentY && !paged)
            at = leftAt.letter;
        leftAt = paged ? { page: page, letter: at, y: -1 } : null;
        if (text)
            stampReading();
        bookMode = mode;
        if (!text)
            return;
        rebase = true;
        anchorChar = at;
        restore.fraction = 0;
        restore.restart();
        focusText();
    }
    function focusText() {
        bookMode === 1 && !doc.image ? leaves.forceActiveFocus() : view.forceActiveFocus();
    }
    // Left turns forward in a book that is read from right to left.
    function steer(dir) {
        scroll(paged && reader && reader.rtl ? -dir : dir);
    }
    property string cachedKey: ""
    property var cachedDoc: ({})
    property var doc: ({})
    property int page: 0
    property int typeSize: Number(backend.get("font", 22))
    property int paper: Number(backend.get("paper", 0))
    readonly property var papers: [{ back: theme.background, ink: theme.foreground }, { back: "#f6ead0", ink: "#392e20" }, { back: "#fafafa", ink: "#222222" }, { back: "#181a1e", ink: "#e4e4e4" }]
    property real leading: Number(backend.get("leading", 1.45))
    property bool grid: Number(backend.get("grid", 1)) === 1
    property var track: null
    property var chapters: []
    property int resumeMs: -1
    // Minutes asked for, or -1 for the end of the chapter.
    property int sleepPick: 0
    // How many ends to hear, and the time left in ms. -1 is not known yet.
    property int sleepEnds: 0
    property real sleepLeft: 0
    property bool sleepBeyond: false
    property real fade: 1
    // The file a night's sleep came before.
    property var afterSleep: null
    onChaptersChanged: sleep.aim()
    property string message: ""
    // What a batch of jobs has brought so far. -1 is nothing to tell.
    property int gained: -1
    property int found: 0
    property bool stumbled: false
    property bool refreshing: false
    readonly property string busy: {
        const op = backend.working[backend.working.length - 1];
        if (!op)
            return "";
        if (op === "scan")
            return found ? qsTr("Importing… %1").arg(found) : qsTr("Importing…");
        if (op === "feed")
            return qsTr("Refreshing…");
        if (op === "lookups")
            return looking ? qsTr("Looking up %1 of %2").arg(looking.found).arg(looking.total) : qsTr("Searching…");
        if (op === "lookup")
            return qsTr("Searching…");
        return op === "acquire" ? qsTr("Downloading…") : qsTr("One moment…");
    }
    // The speed is a habit, so it lasts.
    property real pace: Math.max(0.5, Math.min(3, Number(backend.get("pace", 1)) || 1))
    onPaceChanged: backend.save("pace", pace)
    property string transfer: ""
    property var pending: JSON.parse(backend.get("torrents", "[]"))
    function queueTorrent(src) {
        if (!pending.includes(src))
            pending = pending.concat([src]);
        backend.save("torrents", JSON.stringify(pending));
        if (!transfer)
            runNext();
    }
    // Those that came to nothing since the start. They wait behind the others.
    property var tired: []
    function runNext() {
        if (!pending.length)
            return;
        const next = Math.max(0, pending.findIndex(src => !tired.includes(src)));
        if (next) {
            pending = [pending[next]].concat(pending.filter((src, i) => i !== next));
            backend.save("torrents", JSON.stringify(pending));
        }
        tired = tired.filter(src => src !== pending[0]);
        transfer = "…";
        backend.run("torrent", pending[0], 0);
    }
    // One that failed must not keep the others waiting. That it ended and that it
    // failed are told in either order.
    function passOn() {
        if (!transfer && tired.includes(pending[0]) && pending.some(src => !tired.includes(src)))
            nextJob.restart();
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
        typeSize = Math.max(14, Math.min(46, typeSize + delta));
    }
    // The first letter in view, kept while the text is laid out anew.
    property int held: 0
    property real heldWidth: 0
    function hold() {
        if (!paged && doc.chunks && view.width === heldWidth && !restore.running)
            held = readingAnchor();
    }
    function preserveLine() {
        if (!doc.chunks || restore.running)
            return;
        stampReading();
        // A book keeps the place itself.
        if (paged)
            return;
        rebase = true;
        anchorChar = held;
        restore.fraction = view.contentY / Math.max(1, view.contentHeight);
        restore.restart();
    }
    onTypefaceChanged: backend.save("typeface", typeface)
    onJumpChanged: backend.save("skip", jump)
    // Newest, title, creator, last opened.
    property int order: Number(backend.get("order", 0))
    onOrderChanged: backend.save("order", order)
    property bool hideDone: Number(backend.get("hideDone", 0)) === 1
    onHideDoneChanged: backend.save("hideDone", hideDone ? 1 : 0)
    // Episodes are told apart by their words, not by a picture they share.
    readonly property bool tiled: grid && tab !== 2
    readonly property string term: search.text.trim().toLowerCase()
    function matches(row) {
        return (row.title + " " + row.author).toLowerCase().includes(term);
    }
    property var items: {
        // A search looks at everything, also what is finished.
        const subset = kinds[tab].filter(r => (tab !== 2 || !onlyFeed || r.feed === onlyFeed) && (term ? matches(r) : !hideDone || !finished(r)));
        if (order === 1)
            subset.sort((a, b) => a.title.localeCompare(b.title));
        if (order === 2)
            subset.sort((a, b) => a.author.localeCompare(b.author));
        if (order === 3) {
            const place = new Map(activity.map((key, i) => [key, i - activity.length]));
            subset.sort((a, b) => (place.get(a.key) || 0) - (place.get(b.key) || 0));
        }
        return subset;
    }
    // What the same search would find on the other shelves.
    readonly property var elsewhere: !term ? [] : [0, 1, 2].filter(k => k !== tab).map(k => ({ kind: k, count: kinds[k].filter(matches).length })).filter(hit => hit.count)
    function notify(s) {
        message = s;
        offerUndo = false;
        offerMore = false;
        hide.restart();
    }
    // The last thing taken away or ticked off, and how to get it back.
    property var lastChange: null
    property bool offerUndo: false
    property bool offerMore: false
    function regret(words, how) {
        notify(words);
        lastChange = how;
        offerUndo = true;
    }
    function takeBack() {
        const how = lastChange;
        lastChange = null;
        message = "";
        if (how)
            how();
    }
    function forget(rows, words) {
        if (!rows.length)
            return;
        const keys = rows.map(row => row.key);
        if (track && keys.includes(track.key))
            closePlayer();
        const taken = backend.take(keys);
        regret(words, () => backend.putBack(taken));
    }
    // Titles and covers from the web. Only when someone asks, or has said always.
    property bool lookOnline: Number(backend.get("lookOnline", 0)) === 1
    onLookOnlineChanged: backend.save("lookOnline", lookOnline ? 1 : 0)
    readonly property string country: Qt.locale().name.split("_")[1] || ""
    property var looking: null
    property var renewing: []
    property var renewed: []
    property var noted: []
    // The files of one audiobook share its folder and its cover, and are named
    // by number. Two books in a folder are not.
    function parts(row) {
        if (row.kind !== 1 || row.ext === "M4B")
            return [row];
        const place = row.key.lastIndexOf("/") + 1, folder = row.key.slice(0, place);
        const bare = name => name.replace(/\.[^.]*$/, "").replace(/[\d\s._-]+/g, "");
        const numbered = /^\d{1,3}(\D|$)/.test(row.key.slice(place)), mine = bare(row.key.slice(place));
        const rest = kinds[1].filter(other => other.key.startsWith(folder) && !other.key.includes("/", place) && (/^\d{1,3}(\D|$)/.test(other.key.slice(place)) ? numbered : bare(other.key.slice(place)) === mine));
        return rest.length > 1 ? rest : [row];
    }
    function describe(changes) {
        const before = backend.describe(changes);
        if (track) {
            const now = library.find(row => row.key === track.key);
            if (now && changes.some(change => change.key === now.key)) {
                track = Object.assign({}, track, { title: now.title, author: now.author });
                playingCover = coverOf(now);
            }
        }
        return before;
    }
    function renew(wish, cover) {
        const changes = wish.keys.map(key => Object.assign({ key: key }, wish.names || {}, cover ? { cover: cover, picked: true } : {}));
        if (!cover && !wish.names)
            return;
        const before = describe(changes);
        if (before.length)
            regret(wish.names ? qsTr("Updated %1").arg(wish.names.title) : qsTr("New cover"), () => describe(before));
    }
    function renewSome() {
        const changes = renewing;
        renewing = [];
        if (changes.length)
            renewed = renewed.concat(describe(changes));
        for (const key of noted)
            backend.save("looked" + key, 1);
        noted = [];
    }
    function enough(told) {
        renewSome();
        const before = renewed;
        renewed = [];
        looking = null;
        if (before.length)
            regret(qsTr("%n updated", "", before.length), () => describe(before));
        else if (told)
            notify(qsTr("Found nothing new"));
    }
    // Only what lacks a title or a sharp cover is asked about.
    function lookUpAll(fresh) {
        if (backend.working.includes("lookups"))
            return;
        const seen = new Set(), rows = [];
        for (const row of kinds[0].concat(kinds[1])) {
            if (seen.has(row.key) || (fresh && backend.get("looked" + row.key, 0)))
                continue;
            const all = parts(row);
            for (const part of all) {
                seen.add(part.key);
                rows.push({ key: part.key, title: part.title, author: part.author, kind: part.kind, cover: coverOf(part), edited: !!part.edited, picked: !!part.picked, shared: all.length > 1 });
            }
        }
        if (rows.length)
            backend.run("lookups", JSON.stringify({ country: country, rows: rows }), 0);
        else if (!fresh)
            notify(qsTr("Found nothing new"));
    }
    function leaveOut(row) {
        forget([row], qsTr("Removed %1").arg(row.title));
    }
    function unfollow(feed) {
        const rows = kinds[2].filter(row => row.feed === feed);
        onlyFeed = "";
        forget(rows, qsTr("No longer following %1").arg(rows[0]?.author || feed));
    }
    function setFinished(row, done) {
        if (track && track.key === row.key)
            closePlayer();
        const names = ["progress", "audio", "pos"].map(name => name + row.key);
        const before = names.map(name => backend.get(name, ""));
        const pos = positionOf(row.key);
        if (row.kind > 0) {
            backend.save("audio" + row.key, 0);
            backend.save("pos" + row.key, JSON.stringify({ updated: after(pos.updated), ms: 0, duration: pos.duration || row.length || 0, finished: done }));
        }
        // A book keeps its place, so it also knows how far it had come.
        const share = pos.locator?.locations?.totalProgression;
        backend.save("progress" + row.key, done ? "✓" : row.kind === 0 && share > 0 ? Math.min(99, Math.round(100 * share)) + "%" : "");
        revision++;
        regret(done ? qsTr("Marked as finished") : qsTr("Marked as not finished"), () => {
            // Later than the change it takes back, for the other devices.
            if (row.kind > 0) {
                const now = positionOf(row.key);
                before[2] = JSON.stringify(Object.assign({ ms: Number(before[1]) || 0, finished: before[0] === "✓" }, JSON.parse(before[2] || "{}"), { updated: after(now.updated) }));
            }
            names.forEach((name, i) => backend.save(name, before[i]));
            revision++;
        });
    }
    // Media goes together. One job for each of a thousand files takes minutes.
    function importAll(urls) {
        const media = [];
        for (let url of urls) {
            const path = backend.path(url);
            if (/^(https?|magnet):/i.test(url))
                followLink(String(url));
            else if (/\.(zip|torrent)$/i.test(path))
                importPath(path);
            else if (path)
                media.push(path);
        }
        backend.bring(media);
    }
    // A feed, or a magnet link, which asks first.
    function followLink(s) {
        if (/^magnet:/i.test(s))
            importPath(s);
        else
            backend.run("feed", s, 0);
    }
    function importPath(s) {
        if (s.toLowerCase().endsWith(".zip")) {
            restoreDialog.sourcePath = s;
            restoreDialog.open();
        } else if (s.toLowerCase().endsWith(".torrent") || /^magnet:/i.test(s)) {
            consent.src = s;
            consent.open();
        } else
            backend.run("scan", s, 0);
    }
    // Podcasts can be limited to one show.
    property string onlyFeed: ""
    readonly property var shows: {
        const found = new Map();
        for (let row of kinds[2])
            if (row.feed && !found.has(row.feed))
                found.set(row.feed, row.author || row.feed);
        return Array.from(found, ([feed, title]) => ({ feed: feed, title: title }));
    }
    function refreshFeeds() {
        for (let entry of shows)
            backend.run("feed", entry.feed, 0);
    }
    // A downloaded episode, for as long as its file is there.
    function kept(row) {
        const file = backend.get("offline" + row.key, "");
        return file && backend.exists(file) ? file : "";
    }
    // The file only. The episode and how far it is heard stay.
    function dropDownload(row) {
        if (!backend.discard(kept(row))) {
            notify(qsTr("The download could not be deleted"));
            return;
        }
        backend.save("offline" + row.key, "");
        revision++;
        notify(qsTr("Download deleted"));
    }
    function progressOf(row) {
        const tick = revision;
        return backend.get("progress" + row.key, "");
    }
    // What a book without a cover is bound in.
    function clothOf(row) {
        return ["#28474d", "#5a3529", "#34375c", "#4a4028", "#553045"][Array.from(row ? row.title : "").reduce((v, c) => (v * 31 + c.charCodeAt(0)) % 5, 0)];
    }
    function coverOf(row) {
        const tick = revision;
        return row.cover || backend.get("art" + row.key, "");
    }
    function ended(text) {
        return text === "✓" || text === "100%";
    }
    function finished(row) {
        return ended(progressOf(row));
    }
    readonly property var unfinished: historyRows.filter(row => !finished(row))
    // The newest that aren't heard yet. It stops at enough, as a shelf can hold thousands.
    function fresh(count, skip) {
        const found = [];
        for (let row of kinds[2]) {
            if (found.length === count)
                break;
            if (!finished(row) && !skip?.includes(row.key))
                found.push(row);
        }
        return found;
    }
    // Where something was left. A place taken back to nothing is an empty text.
    function positionOf(key) {
        return JSON.parse(backend.get("pos" + key, "") || "{}");
    }
    // How far something has come, 0 to 1, and the same in words.
    function lengthOf(row) {
        return positionOf(row.key).duration || row.length || 0;
    }
    function shareOf(row, text = progressOf(row)) {
        if (ended(text))
            return 1;
        if (text.endsWith("%"))
            return Math.min(1, (parseFloat(text) || 0) / 100);
        const whole = text && row.kind > 0 ? lengthOf(row) : 0;
        return whole ? Math.min(1, Number(backend.get("audio" + row.key, 0)) / whole) : 0;
    }
    function statusOf(row, text = progressOf(row), share = shareOf(row, text)) {
        if (track && track.key === row.key)
            return qsTr("Now playing");
        if (share === 1)
            return "✓";
        return row.kind > 0 && share ? qsTr("%1 left").arg(span(lengthOf(row) * (1 - share))) : text;
    }
    function span(ms) {
        const minutes = Math.max(1, Math.round(ms / 60000));
        return minutes < 60 ? qsTr("%1 min").arg(minutes) : qsTr("%1 h %2 min").arg(Math.floor(minutes / 60)).arg(minutes % 60);
    }
    function dayOf(ms) {
        const then = new Date(ms), now = new Date();
        const days = Math.round((new Date(now.getFullYear(), now.getMonth(), now.getDate()) - new Date(then.getFullYear(), then.getMonth(), then.getDate())) / 86400000);
        if (days === 0)
            return qsTr("Today");
        if (days === 1)
            return qsTr("Yesterday");
        return then.toLocaleDateString(Qt.locale(translator.language), then.getFullYear() === now.getFullYear() ? qsTr("d MMM") : qsTr("d MMM yyyy"));
    }
    function comingOf(row) {
        const mark = depot.markOf(row.key);
        return !mark || mark.state === "done" ? "" : mark.state === "fail" ? qsTr("The download failed") : mark.state === "wait" ? qsTr("Waiting") : mark.share > 0 ? qsTr("Downloading, %1 %").arg(Math.floor(mark.share * 100)) : qsTr("Downloading…");
    }
    // The line below a title. An episode is chosen by its day and its length.
    function aboutOf(row) {
        if (row.kind !== 2)
            return row.author;
        const tick = revision;
        return [row.date ? dayOf(row.date) : "", row.length ? span(row.length) : "", kept(row) ? qsTr("Downloaded") : comingOf(row), onlyFeed && !home ? "" : row.author].filter(part => part).join("  ·  ");
    }
    function bed(pick) {
        sleepPick = pick;
        sleepEnds = pick < 0 ? 1 : 0;
        sleepLeft = Math.max(0, pick) * 60000;
        sleep.hush();
        sleep.aim();
    }
    // Is there more to hear after the end that was chosen?
    function canStay() {
        return sleepPick > 0 || (sleepPick < 0 && !!track && (sleep.goal >= 0 || (track.kind === 1 && !!neighbour(true))));
    }
    function stayUp() {
        if (!canStay())
            return;
        if (sleepPick < 0)
            ++sleepEnds;
        else
            sleepLeft += 15 * 60000;
        sleep.hush();
        sleep.aim();
    }
    // The sound comes back at full strength with the next press on play.
    function nod(ms) {
        asked = false;
        player.pause();
        if (ms >= 0)
            player.position = ms;
        bed(0);
    }
    function closePlayer() {
        remember();
        letGo();
        player.stop();
        track = null;
        bed(0);
        afterSleep = null;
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
        // The worker knows the place, except in a document it read before.
        const found = entry.start !== undefined ? entry : Locator.find(doc, { href: entry.href, locations: { progression: 0 }, text: { highlight: entry.title } });
        return found ? { title: entry.title, level: entry.level, page: found.page, start: found.start } : null;
    }).filter(entry => entry)
    readonly property int chapter: {
        const at = settled && settled.page === page ? settled.anchor : 0;
        let current = -1;
        if (paged && reader) {
            for (let i = 0; i < places.length; i++)
                if (reader.reached(places[i].page, places[i].start))
                    current = i;
            return current;
        }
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
        focusText();
    }
    function jumpTo(part, start, fraction) {
        if (!docked)
            panel = false;
        if (paged) {
            const length = (doc.chunks[part] || "").length;
            openAt(part, start > 0 ? start : Math.round(Math.max(0, fraction || 0) * length));
            return;
        }
        turn(part - page);
        anchorChar = start;
        restore.fraction = fraction || 0;
        restore.restart();
        focusText();
    }
    // Shows a place in the book at once. What was looked for is lit up.
    function openAt(part, letter, length) {
        restore.stop();
        page = part;
        reader.go(part, letter, length || 0);
        remember();
        focusText();
    }
    property var marks: []
    function markup(raw) {
        function escape(value) {
            return value.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/\r/g, " ").replace(/\n/g, "<br>").replace(/[\ue000-\ue1ff]/g, c => {
                const uri = doc.images?.[c.charCodeAt(0) - 0xe000];
                if (!uri)
                    return c;
                return '<img width="' + Math.max(30, Math.floor(Math.min(540, body.width - 4))) + '" src="' + uri.replace(/&/g, "&amp;").replace(/\x22/g, "&quot;") + '">';
            });
        }
        let start = 0;
        let output = "";
        // One that began in the part before may go on in this.
        const before = (doc.chunks[page - 1] || "").length;
        const highlights = marks.filter(m => m.end > m.start && (m.page === page || (m.page === page - 1 && m.end > before)))
            .map(m => m.page === page ? m : { start: 0, end: m.end - before }).sort((a, b) => a.start - b.start);
        for (let mark of highlights) {
            if (mark.end <= start)
                continue;
            output += escape(raw.slice(start, Math.max(start, mark.start)));
            output += '<span style="background-color:#f6ce70;color:#292114">' + escape(raw.slice(Math.max(start, mark.start), mark.end)) + '</span>';
            start = mark.end;
        }
        return '<p style="white-space:pre-wrap;line-height:' + Math.round(leading * 100) + '%">' + output + escape(raw.slice(start)) + '</p>';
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
        if (paged) {
            const chosen = reader.selection();
            const at = readingAnchor();
            const label = chosen ? chosen.text.slice(0, 120) : qsTr("Bookmark");
            updateMarks(marks.concat([{
                page: chosen ? chosen.page : page,
                updated: Date.now(),
                start: chosen ? chosen.start : at,
                end: chosen ? chosen.end : at,
                label: label,
                offset: (chosen ? chosen.start : at) / Math.max(1, doc.chunks[chosen ? chosen.page : page].length)
            }]).map(identify));
            reader.deselect();
            notify(label);
            return;
        }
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
    // The open book was finished when it was opened. A look inside doesn't change
    // that. Reading on from an earlier place does.
    property bool over: false
    property var arriving: null
    function readingAnchor() {
        if (paged)
            return reader && !restore.running ? reader.letter : Math.max(0, anchorChar);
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
        const old = positionOf(book.key);
        if (first && (old.updated || (!here.page && !here.anchor)))
            return;
        backend.save("pos" + book.key, JSON.stringify({
            updated: first ? 1 : after(old.updated),
            locator: Locator.make(doc, here.page, here.anchor, here.anchor)
        }));
    }
    function stampAudio(ms, finished) {
        const old = positionOf(track.key);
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
            if (mark.page >= 0 && Locator.fits(doc, mark))
                return identify(mark);
            const place = Locator.find(doc, mark.locator);
            // Words that are gone from the text leave the highlight where it was.
            if (!place || (mark.page >= 0 && place.end <= place.start))
                return mark;
            return Object.assign({}, mark, place, {
                offset: doc.chunks ? place.start / Math.max(1, doc.chunks[place.page].length) : 0
            });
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
        const server = syncFolder.includes("://") ? depot.holding(syncFolder) : null;
        if (syncFolder.includes("://") && !server) {
            syncStarted = 0;
            syncStatus = qsTr("The server is no longer here. Choose where to sync again");
            return;
        }
        backend.run("sync", JSON.stringify({ folder: syncFolder, server: server ? depot.given(server) : undefined, device: syncDevice(), rows: rows }), 0);
    }
    function applySync(data) {
        syncStarted = 0;
        syncStatus = data.problem ? Reasons.explain(data.problem) : qsTr("Last synced %1").arg(Qt.formatTime(new Date(), "HH:mm"));
        remember();
        for (let change of data.synced) {
            const row = backend.library.find(r => r.key === change.key);
            if (!row)
                continue;
            if (change.marks)
                applyMarks(row, change.marks);
            const mine = positionOf(row.key);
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
                    Object.assign(list[index], { updated: mark.updated, label: mark.label });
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
    function noteShare(share) {
        if (!over)
            backend.save("progress" + book.key, Math.round(100 * share) + "%");
    }
    function remember() {
        if (book && doc.count) {
            stampReading();
            if (paged && restore.running)
                return;
            backend.save("page" + book.key, page);
            if (paged) {
                backend.save("anchor" + book.key, reader.letter > 0 ? reader.letter : -1);
                backend.save("offset" + book.key, reader.letter / Math.max(1, doc.chunks[page].length));
                noteShare(reader.share);
            } else {
                if (doc.chunks && !restore.running)
                    backend.save("anchor" + book.key, view.contentY > body.y ? body.positionAt(1, view.contentY - body.y) : -1);
                backend.save("offset" + book.key, Math.max(0, view.contentY) / Math.max(1, view.contentHeight));
                noteShare((page + Math.min(1, (view.contentY + view.height) / Math.max(1, view.contentHeight))) / doc.count);
            }
        }
        if (track && resumeMs < 0 && player.position > 0) {
            let done = track.kind === 2 && player.duration > 60000 && player.position >= player.duration - 30000;
            stampAudio(done ? 0 : player.position, done);
            backend.save("audio" + track.key, done ? 0 : player.position);
            backend.save("progress" + track.key, done ? "✓" : clock(player.position));
        }
    }
    function openItem(row) {
        openFrom(row, null);
    }
    // from is what was clicked, or false to skip the way from the shelf.
    function openFrom(row, from) {
        if (!row)
            return;
        const bound = row.kind === 0 && from !== false && binds(row);
        let start = null;
        let asked = false;
        if (row.kind === 0) {
            // The first book is fetched while the desk is set for it.
            asked = !desked && !book && !Number(backend.get("jump" + row.key, 0));
            if (asked)
                backend.run("read", row.key, Number(backend.get("page" + row.key, 0)));
            desked = true;
            if (reader) {
                reader.body.finish();
                start = bound && !book ? reader.body.find(row.key, from || null) : null;
            }
        }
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
            focusText();
            marks = JSON.parse(backend.get("marks" + row.key, "[]"));
            doc = {};
            page = Number(backend.get("page" + row.key, 0));
            restore.fraction = Number(backend.get("offset" + row.key, 0));
            settled = null;
            rebase = true;
            over = ["100%", "✓"].includes(progressOf(row));
            arriving = Number(backend.get("jump" + row.key, 0)) ? positionOf(row.key).locator || null : null;
            openImagePlace();
            if (cachedKey === backend.fingerprint(row.key) && cachedDoc.count) {
                doc = cachedDoc;
                arrive();
                restore.restart();
            } else if (!asked)
                backend.run("read", row.key, page);
            if (bound && reader && start)
                reader.body.open(start);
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
            afterSleep = null;
            letGo();
            if (row.kind === 1)
                backend.run("chapters", row.key, 0);
            load(Number(backend.get("audio" + row.key, 0)));
        }
    }
    function turn(delta) {
        if (!doc.count)
            return;
        if (page + delta < 0 || page + delta >= doc.count)
            return;
        anchorChar = -1;
        if (delta > 0)
            over = false;
        page += delta;
        view.contentY = 0;
        view.contentX = 0;
        restore.fraction = 0;
        // The old picture stays until the new one is there, so quick presses count.
        if (doc.image)
            backend.run("read", book.key, page);
        else
            remember();
    }
    function scroll(dir) {
        const end = Math.max(0, view.contentHeight - view.height);
        if (!doc.count)
            return;
        if (paged) {
            if (!restore.running)
                reader.turn(dir);
            return;
        }
        restore.stop();
        heldWidth = view.width;
        view.cancelFlick();
        if ((dir > 0 && view.contentY >= end - 1) || (dir < 0 && view.contentY <= 1)) {
            if (page + dir < 0 || page + dir >= doc.count)
                return;
            turn(dir);
            if (dir < 0) {
                restore.fraction = 1;
                if (doc.chunks)
                    restore.restart();
            }
        } else {
            // Carry one complete line over the edge even with large type.
            let stride = Math.max(1, view.height - Math.max(typeSize * leading * 1.4, 32));
            let goal = Math.max(0, Math.min(end, view.contentY + dir * stride));
            if (doc.chunks && goal > 0 && goal < end) {
                let pos = body.positionAt(1, Math.max(0, goal - body.y));
                let snap = body.positionToRectangle(pos).y + body.y;
                if (Math.abs(snap - goal) < typeSize * leading && dir * (snap - view.contentY) > 1 && Math.abs(snap - view.contentY) < view.height - typeSize)
                    goal = snap;
            }
            if (dir > 0)
                over = false;
            view.contentY = Math.max(0, Math.min(end, goal));
        }
    }
    // To the beginning or the end, of the book or of what is read now.
    function toEdge(dir, all) {
        if (!doc.count)
            return;
        if (paged) {
            reader.edge(dir, all);
            return;
        }
        if (all || doc.image)
            turn((dir < 0 ? 0 : doc.count - 1) - page);
        if (doc.image)
            return;
        restore.stop();
        anchorChar = -1;
        restore.fraction = dir < 0 ? 0 : 1;
        restore.restart();
    }
    // The reader, made for the first book that is opened, and kept.
    property bool desked: false
    // Shuts the book, and puts it back on the shelf when it is seen there.
    function back() {
        if (paged && reader && !reader.body.busy) {
            const key = book.key;
            remember();
            reader.body.close(() => {
                leave();
                return () => reader ? reader.body.find(key) : null;
            }, true);
        } else if (reader && reader.body.busy) {
            // In a hurry, so without the way back.
            reader.body.finish();
            if (book)
                leave();
        } else
            leave();
    }
    function leave() {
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
            const eligible = chapters.filter(c => next ? c.ms > mediaPosition + 300 : c.ms < mediaPosition - 1500);
            if (eligible.length) {
                seekTo(next ? eligible[0].ms : eligible[eligible.length - 1].ms);
                return;
            }
        }
        const row = neighbour(next);
        if (row)
            openItem(row);
        else if (!next)
            seekTo(0);
    }
    // The file or episode after this one, or before it.
    function neighbour(next) {
        const prefix = track.key.slice(0, track.key.lastIndexOf("/") + 1);
        let sequence = library.filter(r => r.kind === track.kind && (r.kind === 2 ? r.feed === track.feed : r.key.slice(0, r.key.lastIndexOf("/") + 1) === prefix));
        if (track.kind === 1)
            sequence.sort((a, b) => a.key.localeCompare(b.key, undefined, {
                    numeric: true
                }));
        const index = sequence.findIndex(r => r.key === track.key);
        return index >= 0 && sequence[index + (next ? 1 : -1)] || null;
    }
    readonly property var chapterStarts: chapters.map(c => c.ms)
    // Off, on, or whatever the desktop asks for until someone chooses.
    property int motion: Number(backend.get("motion", -1))
    onMotionChanged: backend.save("motion", motion)
    readonly property bool lively: motion < 0 ? Application.styleHints.accessibility?.motionPreference !== 1 : motion === 1
    readonly property Waveform wave: Waveform {
        source: audioEngine.item ? audioEngine.item.source : ""
    }
    Dialog {
        id: nowPlaying
        parent: stage
        objectName: "nowPlaying"
        Overlay.modal: Shade { color: "#99000000" }
        modal: true
        anchors.centerIn: parent
        width: stage.width
        height: stage.height
        padding: 0
        topPadding: 0
        bottomPadding: 0
        background: Rectangle { color: win.color }
        contentItem: NowPlaying {
            app: win
            mover: compact ? placer : null
            onCloseRequested: nowPlaying.close()
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                spacing: narrow ? 10 : 22
                Glyph {
                    text: "󰒮"
                    tip: qsTr("Previous chapter")
                    font.pixelSize: 22
                    onClicked: chapterStep(false)
                }
                Action {
                    text: "−" + jump
                    tip: qsTr("Back %1 seconds").arg(jump)
                    onClicked: seekTo(mediaPosition - jump * 1000)
                }
                AbstractButton {
                    implicitHeight: 62
                    implicitWidth: 62
                    Accessible.name: qsTr("Play or pause")
                    background: Rectangle {
                        color: lime
                        radius: 31
                    }
                    contentItem: Caption {
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        font.pixelSize: 30
                        color: desktopColors ? theme.accentForeground : "black"
                        font.family: icons
                        text: going ? "󰏤" : "󰐊"
                    }
                    onClicked: playPause()
                }
                Action {
                    text: "+" + jump
                    tip: qsTr("Forward %1 seconds").arg(jump)
                    onClicked: seekTo(mediaPosition + jump * 1000)
                }
                Glyph {
                    text: "󰒭"
                    tip: qsTr("Next chapter")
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
                        audioMarks = Array.from(new Set(audioMarks.concat([mediaPosition]))).sort((a, b) => a - b);
                        backend.save("cue" + track.key, JSON.stringify(audioMarks));
                    }
                }
            }
            Action {
                objectName: "stayUp"
                visible: canStay()
                Layout.alignment: Qt.AlignHCenter
                text: sleepPick < 0 ? qsTr("One more chapter") : qsTr("15 more minutes")
                Material.foreground: lime
                onClicked: stayUp()
                // The window's own keys rest while this is open.
                Shortcut {
                    sequence: "Ctrl+J"
                    enabled: nowPlaying.visible
                    onActivated: stayUp()
                }
            }
        }
    }
    // Asked to play, also while the sound is still on its way.
    readonly property bool going: player.playing || waiting || (dropped && asked)
    readonly property bool waiting: !!track && resumeMs >= 0 && asked && !dropped && player.mediaStatus === MediaPlayer.LoadingMedia
    property bool asked: false
    readonly property string playState: going && !stuck ? "Playing" : (track ? "Paused" : "Stopped")
    readonly property string mediaTitle: track ? track.title : ""
    // The place that is asked for counts until the sound is there.
    readonly property real mediaPosition: resumeMs > 0 ? resumeMs : player.position
    readonly property real mediaDuration: player.duration || spanned
    function seekTo(ms) {
        if (!track)
            return;
        const to = Math.max(0, mediaDuration > 0 ? Math.min(ms, mediaDuration) : ms);
        if (resumeMs >= 0 && (dropped || waiting))
            resumeMs = to;
        else
            player.position = to;
    }
    // The line is down. What was playing is let go, so FFmpeg doesn't try again
    // many times a second, and the place is kept in resumeMs.
    property bool dropped: false
    property int tries: 0
    property bool patient: false
    // Nothing is heard, though something should be.
    property bool dry: false
    property real dryAt: 0
    readonly property bool stuck: going && dry
    property real spanned: 0
    function reopen(ms) {
        spanned = mediaDuration;
        dropped = false;
        load(ms);
    }
    function load(ms) {
        player.stop();
        player.source = "";
        resumeMs = ms;
        player.source = track.kind === 2 ? kept(track) || track.source : backend.local(track.key);
        asked = true;
        player.play();
    }
    function lineDown() {
        drain.stop();
        spanned = mediaDuration;
        const at = mediaPosition;
        remember();
        patient = patient || resumeMs < 0;
        player.stop();
        resumeMs = at;
        dropped = true;
        dry = asked;
        dryAt = at;
        if (!asked)
            return;
        // The first at once, as hosts hang up on a long pause, and then for about
        // ten minutes. Qt doesn't tell a refusal from a line that is down, so
        // what never opened is given up after a few seconds.
        if (tries > (patient ? 42 : 3)) {
            asked = dry = false;
            notify(qsTr("Can't play this now. Check the connection"));
            return;
        }
        redial.interval = [200, 1000, 2000, 4000, 8000][tries] ?? 15000;
        redial.restart();
        if (++tries === 2)
            notify(qsTr("Waiting for the connection"));
    }
    function letGo() {
        redial.stop();
        drain.stop();
        asked = dropped = dry = patient = false;
        tries = 0;
        spanned = 0;
    }
    Timer {
        id: redial
        onTriggered: reopen(resumeMs)
    }
    // What has already come is played first.
    Timer {
        id: drain
        property real heard: -1
        interval: 500
        repeat: true
        onRunningChanged: heard = -1
        onTriggered: {
            if (player.playing && resumeMs < 0 && player.position !== heard) {
                heard = player.position;
                return;
            }
            asked = asked && player.playing;
            lineDown();
        }
    }
    // Quiet without an error: a slow line, or a far place in an episode that has
    // to be read up to. That is only told. To open again would be to start the
    // reading over, and Qt gives up by itself when nothing at all has come for 20 seconds.
    Timer {
        property real seen: -1
        // How many times it has moved, or stood still when below zero.
        property int run: 0
        interval: 2000
        repeat: true
        running: going && !dropped && !!track && track.kind === 2
        onRunningChanged: {
            seen = -1;
            run = 0;
        }
        onTriggered: {
            const still = mediaPosition === seen;
            run = still ? Math.min(0, run) - 1 : Math.max(0, run) + 1;
            seen = mediaPosition;
            if (still) {
                if (!dry && tries < 2)
                    notify(qsTr("Waiting for the connection"));
                dry = true;
                dryAt = seen;
            }
            if (run > 3)
                tries = 0;
        }
    }
    function playPause() {
        if (!track)
            return;
        if (dropped || player.mediaStatus === MediaPlayer.InvalidMedia) {
            if (going) {
                redial.stop();
                asked = dry = false;
                return;
            }
            tries = 0;
            dry = patient = false;
            reopen(Math.max(0, mediaPosition));
            return;
        }
        if (player.mediaStatus === MediaPlayer.EndOfMedia) {
            const next = afterSleep;
            afterSleep = null;
            if (next && library.some(r => r.key === next.key)) {
                openItem(next);
                return;
            }
            resumeMs = -1;
            asked = true;
            player.position = 0;
            player.play();
            return;
        }
        asked = !going;
        dry = false;
        if (asked)
            player.play();
        else
            player.pause();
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
    // Built when it is shown and gone when it closes, so it costs a start nothing.
    Loader {
        id: welcome
        objectName: "welcome"
        visible: !!item && item.visible
        function open() {
            if (!item)
                setSource("Welcome.qml", { app: win, parent: stage });
            item.open();
        }
        function close() {
            item?.close();
        }
        function release() {
            if (!visible)
                source = "";
        }
        Connections {
            target: welcome.item
            function onClosed() {
                backend.save("welcomeSeen", 1);
                Qt.callLater(welcome.release);
            }
            function onChosen(what) {
                welcome.close();
                if (what === "podcast") {
                    method.currentIndex = 1;
                    link.open();
                } else
                    (what === "folder" ? folder : files).open();
            }
        }
    }
    onClosing: storePosition()
    onTabChanged: backend.save("tab", tab)
    onTypeSizeChanged: backend.save("font", typeSize)
    onPaperChanged: backend.save("paper", paper)
    onLeadingChanged: backend.save("leading", leading)
    onGridChanged: backend.save("grid", grid ? 1 : 0)
    Timer {
        id: hide
        interval: 6000
        onTriggered: message = ""
    }
    // Most jobs are over before anyone could read about them.
    Timer {
        id: linger
        property bool passed: false
        readonly property bool over: passed && !!busy
        interval: 400
        running: !!busy
        onRunningChanged: if (running)
            passed = false
        onTriggered: passed = true
    }
    Timer {
        id: restore
        property real fraction: 0
        interval: paged ? 0 : 50
        onTriggered: {
            if (paged) {
                const length = (doc.chunks[page] || "").length;
                reader.go(page, anchorChar > 0 ? anchorChar : Math.round(fraction * length));
                anchorChar = -1;
                if (rebase) {
                    rebase = false;
                    settled = null;
                    Qt.callLater(stampReading);
                }
                return;
            }
            let target = doc.chunks && anchorChar > 0 ? body.positionToRectangle(anchorChar).y + body.y : fraction * view.contentHeight;
            heldWidth = view.width;
            view.contentY = Math.max(0, Math.min(Math.max(0, view.contentHeight - view.height), target));
            held = anchorChar > 0 ? anchorChar : readingAnchor();
            anchorChar = -1;
            if (leftAt)
                leftAt.y = leftAt.y < 0 ? view.contentY : leftAt.y;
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
    // Counts only while there is sound, so a pause doesn't use up the time.
    Timer {
        id: sleep
        property real next: -1
        property real goal: -1
        property real seen: 0
        property real at: 0
        property real slope: 0
        property bool told: false
        // The ends ahead of here. The last one is the end of the file.
        function aim() {
            at = Date.now();
            seen = player.position;
            slope = 0;
            const ends = sleepPick < 0 ? chapters.map(c => c.ms).filter(ms => ms > seen + 300 && (player.duration <= 0 || ms < player.duration - 300)) : [];
            next = ends.length ? ends[0] : -1;
            goal = ends[sleepEnds - 1] ?? -1;
            sleepBeyond = sleepEnds > ends.length + 1;
            measure();
        }
        function measure() {
            if (sleepPick < 0)
                sleepLeft = player.duration > 0 ? Math.max(0, (goal < 0 ? player.duration : goal) - player.position) / pace : -1;
            if (!sleepPick || sleepLeft < 0 || sleepBeyond) {
                if (player.playing)
                    fade = 1;
                return;
            }
            slope = slope || Math.max(1, Math.min(10000, sleepLeft));
            fade = Math.pow(Math.min(1, sleepLeft / slope), 2);
        }
        function hush() {
            told = false;
            if (offerMore)
                message = "";
        }
        interval: sleepLeft >= 0 && sleepLeft < 12000 ? 100 : 1000
        running: !!sleepPick && player.playing
        repeat: true
        onRunningChanged: {
            if (!running)
                hush();
            else if (Math.abs(player.position - seen) > 500)
                aim();
            at = Date.now();
        }
        onTriggered: follow()
        function follow() {
            const passed = Date.now() - at, moved = player.position - seen;
            at += passed;
            seen += moved;
            if (sleepPick > 0) {
                // The computer may have slept too.
                sleepLeft = Math.max(0, sleepLeft - Math.min(passed, 3000));
                if (!sleepLeft) {
                    nod();
                    return;
                }
            } else if (moved < -500 || moved > passed * pace + 1000)
                aim(); // Someone moved, and is awake.
            else if (next >= 0 && seen >= next) {
                if (sleepEnds < 2) {
                    nod(next);
                    return;
                }
                --sleepEnds;
                aim();
            }
            measure();
            if (sleepLeft < 0 || sleepLeft > 60000 || sleepBeyond)
                hush();
            else if (!told && !message && canStay()) {
                told = true;
                notify(qsTr("Stopping soon"));
                offerMore = true;
                hide.stop();
            }
        }
    }
    Connections {
        target: backend
        function onActivate(small) {
            present(small);
        }
        function onTransferEnded() {
            transfer = "";
            passOn();
        }
        function onFailed(reason, op, src) {
            if (op === "services") {
                servers.item?.heard([]);
                return;
            }
            if (["browse", "survey", "grab", "follow", "forget"].includes(op)) {
                depot.failed(op, reason, src);
                return;
            }
            if (op === "offline" && depot.episodeFailed(src, reason))
                return;
            const show = op === "feed" ? shows.find(entry => entry.feed === src) : null;
            notify((show ? show.title + ": " : "") + Reasons.explain(reason));
            if (op === "torrent" && !tired.includes(src)) {
                tired = tired.concat([src]);
                passOn();
            }
            // The rest went well, and has said so or will.
            if (op === "lookups")
                enough(false);
            else if (op === "lookup" && lookupForm)
                lookupForm.told(src, [], Reasons.explain(reason));
            else if (op === "cover") {
                // The names can be taken back, and why the cover is missing is still said.
                const why = message;
                renew(JSON.parse(src), "");
                message = why;
            }
            else
                stumbled = true;
            if (op === "read" && book && !doc.count)
                back();
        }
        // One sentence when all of it is done, unless something else needs saying.
        function onWorkingChanged() {
            if (backend.working.some(op => op !== "lookups"))
                return;
            const fresh = gained > 0 && !refreshing;
            if (gained > 0 && !stumbled)
                notify(qsTr("%n added", "", gained));
            else if (gained === 0 && !stumbled)
                notify(refreshing ? qsTr("No new episodes") : qsTr("Already in the library"));
            gained = -1;
            found = 0;
            stumbled = false;
            if (fresh && lookOnline)
                lookUpAll(true);
        }
        function onResult(op, src, data) {
            if (data.id !== undefined) {
                depot.told(op, data);
                return;
            }
            if (op === "offline" && !data.offline) {
                depot.episodeTold(src, data);
                return;
            }
            if (data.nearby) {
                servers.item?.heard(data.nearby);
                return;
            }
            if (op === "lookups") {
                if (data.total)
                    looking = data;
                if (data.looked)
                    noted.push(data.looked);
                if (data.details) {
                    renewing = renewing.concat(data.details);
                    if (renewing.length > 7)
                        renewSome();
                }
                if (data.finished)
                    enough(true);
                return;
            }
            if (data.answers) {
                if (lookupForm)
                    lookupForm.told(src, data.answers, "", data.asked);
                return;
            }
            if (data.cover) {
                renew(JSON.parse(src), data.cover);
                return;
            }
            if (data.found !== undefined) {
                found = data.found;
                return;
            }
            if (data.synced) {
                applySync(data);
                return;
            }
            if (data.saved) {
                if (data.left.length) {
                    leftOut.names = data.left;
                    leftOut.open();
                } else {
                    notify(qsTr("Backup saved"));
                }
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
                revision++;
                depot.episodeTold(src, data);
            } else if (data.rows) {
                if (op === "torrent") {
                    forgetTransfer();
                    if (pending.some(src => !tired.includes(src)))
                        nextJob.restart();
                }
                // What comes on its own, or adds to what is here, must not
                // take anyone away from what they are looking at.
                const opened = op === "scan" && data.rows.length === 1 && src === data.rows[0].key;
                refreshing = op === "feed";
                if (op === "torrent")
                    notify(qsTr("%n added", "", data.added));
                else if (!opened)
                    gained = Math.max(gained, 0) + data.added;
                if (data.rows.length && op !== "torrent" && (op !== "feed" || data.added === data.rows.length)) {
                    shelf.keep();
                    tab = data.rows[0].kind;
                    home = false;
                    settingsOpen = false;
                    onlyFeed = "";
                    search.clear();
                }
                if (opened)
                    openFrom(library.find(row => row.key === src), false);
            } else if (op === "read" && book && book.key === src) {
                const turned = !!doc.image;
                doc = data;
                if (doc.chunks) {
                    cachedKey = backend.fingerprint(src);
                    cachedDoc = doc;
                }
                page = Math.max(0, Math.min(page, data.count - 1));
                arrive();
                // The next picture has the size of the one before, so its place is known.
                // Later, it would undo a wheel that has already moved it.
                if (turned) {
                    restore.stop();
                    restore.triggered();
                } else {
                    restore.restart();
                }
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
        readonly property int mediaStatus: MediaPlayer.NoMedia
        function stop() {}
    }
    Loader {
        id: audioEngine
        active: false
        sourceComponent: MediaPlayer {
            // Qt keeps the way to the speakers open while paused, and them awake
            // with silence. After a few seconds it is let go until the next play.
            property bool resting: false
            readonly property AudioOutput speakers: AudioOutput {
                objectName: "output"
                muted: win.muteForTest
                volume: fade
            }
            readonly property Timer rest: Timer {
                interval: 4000
                running: playbackState === MediaPlayer.PausedState
                onTriggered: resting = true
            }
            audioOutput: resting ? null : speakers
            playbackRate: pace
            // Seen at once, or a jump to just before the end would look like one past it.
            onPositionChanged: () => {
                if (dry && playing && resumeMs < 0 && Math.abs(position - dryAt) > 250)
                    dry = false;
                if (sleepPick < 0 && playing)
                    sleep.follow();
            }
            onErrorOccurred: () => {
                if (track && track.kind === 2) {
                    if (resumeMs >= 0)
                        lineDown();
                    else if (!drain.running)
                        drain.start();
                } else
                    notify(qsTr("Can't play this file. It may be moved or damaged"));
            }
            onPlaybackStateChanged: {
                if (playbackState !== MediaPlayer.PausedState)
                    resting = false;
                if (playbackState === MediaPlayer.PausedState)
                    remember();
                else if (playbackState === MediaPlayer.PlayingState && !sleepPick)
                    fade = 1;
            }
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
                    const rows = kinds[1].slice().sort((a, b) => a.key.localeCompare(b.key, undefined, {
                            numeric: true
                        }));
                    let i = rows.findIndex(r => r.key === track.key);
                    let next = rows[i + 1];
                    if (!(i >= 0 && track.kind === 1 && next && next.kind === 1 && next.key.slice(0, next.key.lastIndexOf("/")) === track.key.slice(0, track.key.lastIndexOf("/"))))
                        next = null;
                    if (sleepPick < 0 && (--sleepEnds < 1 || !next)) {
                        nod();
                        afterSleep = next;
                    } else if (next)
                        Qt.callLater(() => openItem(next));
                }
            }
        }
    }
    // A plain frame. The style draws its own with a shader, which leaves
    // nothing behind the text where graphics are rendered in software.
    // Sheets that are open. A press with the other button goes through them.
    property int covers: 0
    component Sheet: Dialog {
        onVisibleChanged: covers += visible ? 1 : -1
        Overlay.modal: Shade { color: "#99000000" }
        background: Rectangle {
            color: win.color
            border.color: line
            radius: Math.min(10, theme.radius + 6)
        }
        Component.onCompleted: {
            if (footer)
                footer.background = null;
        }
        onAboutToShow: {
            const no = standardButton(Dialog.Cancel);
            if (no)
                no.text = qsTr("Cancel");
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
    // The same for a menu.
    component Choices: Menu {
        background: Rectangle {
            implicitWidth: 200
            implicitHeight: 48
            color: win.color
            border.color: line
            radius: Math.min(8, theme.radius + 4)
        }
    }
    // Enter chooses here too, not only the space bar.
    component MenuChoice: MenuItem {
        id: entry
        property string glyph: ""
        property string about: ""
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        implicitHeight: about ? 58 : 46
        Accessible.name: text
        Accessible.description: about
        contentItem: RowLayout {
            spacing: 14
            Text {
                visible: !!entry.glyph
                Layout.preferredWidth: 22
                horizontalAlignment: Text.AlignHCenter
                text: entry.glyph
                textFormat: Text.PlainText
                font.family: icons
                font.pixelSize: 20
                color: lime
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1
                Caption {
                    Layout.fillWidth: true
                    text: entry.text
                    font.pixelSize: 15
                    opacity: entry.enabled ? 1 : 0.5
                }
                Caption {
                    visible: !!text
                    Layout.fillWidth: true
                    text: entry.about
                    font.pixelSize: 12
                    color: faint
                }
            }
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
                    model: ["Ctrl+M", qsTr("Compact reader"), "Ctrl+Alt+← → ↑ ↓", qsTr("Move the panel, Shift resizes it"), "Ctrl+Alt+Home", qsTr("Put the panel back"), "Ctrl+H", qsTr("Home"), "Ctrl+P", qsTr("Now playing"), "Ctrl+O", qsTr("Add files"), "Ctrl+Shift+O", qsTr("Folder"), "Ctrl+L", qsTr("Add a link"), "Ctrl+Shift+L", qsTr("Servers"), "Ctrl+Shift+D", qsTr("Downloads"), "Ctrl+1 / 2 / 3", qsTr("Books") + " · " + qsTr("Audiobooks") + " · " + qsTr("Podcasts"), "Ctrl+F", qsTr("Search"), "Ctrl+G", qsTr("List") + " / " + qsTr("Grid"), "Delete", qsTr("Remove from library"), "Ctrl+Z", qsTr("Undo"), "Ctrl+D", qsTr("Bookmark or highlight"), "Ctrl+T / Ctrl+B", qsTr("Contents") + " · " + qsTr("Bookmarks"), "Ctrl+E", qsTr("Text and colors"), "←  →", qsTr("Previous or next page"), "Ctrl+Space", qsTr("Play or pause"), "Ctrl+J", qsTr("Extend the sleep timer"), "F11", qsTr("Full screen"), "Ctrl+Q", qsTr("Quit")]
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
            importAll(selectedFiles);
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
        objectName: "exportDialog"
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
                        progress: backend.get("progress" + r.key, ""),
                        pos: JSON.parse(backend.get("pos" + r.key, "") || "{}"),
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
    // Stays until it is read, as something may need to be found again.
    Sheet {
        id: leftOut
        objectName: "leftOut"
        property var names: []
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(460, stage.width - 28)
        title: qsTr("The backup is incomplete")
        standardButtons: Dialog.Ok
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("%n files could not be read and were left out. Everything else is saved.", "", leftOut.names.length)
            }
            ListView {
                objectName: "leftNames"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, stage.height - 320)
                clip: true
                model: leftOut.names
                ScrollBar.vertical: ScrollBar {}
                delegate: Caption {
                    required property string modelData
                    width: ListView.view.width - 14
                    text: modelData
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    bottomPadding: 6
                }
            }
        }
    }
    Sheet {
        id: link
        objectName: "link"
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(520, stage.width - 40)
        title: [qsTr("Add a link"), qsTr("Find a podcast"), qsTr("Open a book catalog")][method.currentIndex]
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: address.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 14
            Choice {
                id: method
                property int currentIndex: 0
                Layout.fillWidth: true
                options: [qsTr("Link"), qsTr("Podcast"), qsTr("Book catalog")]
                chosen: currentIndex
                onPicked: index => {
                    currentIndex = index;
                    address.forceActiveFocus();
                }
            }
            TextField {
                id: address
                Layout.fillWidth: true
                placeholderText: method.currentIndex === 1 ? qsTr("Podcast name") : method.currentIndex === 2 ? "http://server:8080/opds" : "https://…"
                onAccepted: link.accept()
            }
            Caption {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                font.pixelSize: 13
                color: faint
                text: [qsTr("Paste the address of a feed, a magnet, a book or audio file on the web, or a server such as ftp://nas.local"), qsTr("Searches Apple Podcasts. The address of a feed works too"), qsTr("The address of a Calibre library or another OPDS catalog")][method.currentIndex]
            }
        }
        onAccepted: {
            let s = address.text.trim();
            if (!s)
                return;
            if (/^(ftps?|sftp|smb|davs?|webdavs?):/i.test(s))
                browseServer(s);
            else if (method.currentIndex !== 2 && depot.isFile(s))
                depot.grabLink(s);
            else if (!method.currentIndex && !/[.:\/]/.test(s))
                // Words are no address, but may be the name of a podcast.
                backend.run("discover", s, 0);
            else if (/^magnet:/i.test(s) || method.currentIndex === 0 || (method.currentIndex === 1 && /^https?:\/\//i.test(s)))
                // The search by name also takes the address of a feed.
                followLink(s);
            else
                backend.run(method.currentIndex === 1 ? "discover" : "catalog", s, 0);
            address.clear();
        }
    }
    ServerDesk {
        id: depot
        objectName: "serverDesk"
        app: win
    }
    function reason(text) {
        return Reasons.explain(text);
    }
    // Books that came from a server get the same care as others.
    function arrived(count) {
        if (count && lookOnline)
            lookUpAll(true);
    }
    function openCatalog(url) {
        backend.run("catalog", url, 0);
    }
    function browseServer(url) {
        serverSheet.choosing = null;
        serverSheet.open();
        if (url)
            servers.item.start(url);
    }
    function openFetched(book) {
        serverSheet.close();
        openItem(book);
    }
    function showDownloads() {
        jobs.open();
    }
    // Made when it is first opened, and kept, so that it is where it was left.
    Sheet {
        id: serverSheet
        objectName: "serverSheet"
        property var choosing: null
        parent: stage
        modal: true
        anchors.centerIn: parent
        padding: narrow ? 8 : 18
        width: Math.min(820, stage.width - (narrow ? 12 : 48))
        height: Math.min(760, stage.height - (narrow ? 12 : 48))
        onAboutToShow: servers.active = true
        onOpened: servers.item.arrived()
        contentItem: Loader {
            id: servers
            active: false
            focus: true
            sourceComponent: Servers {
                app: win
                desk: win.serverDesk
                choosing: serverSheet.choosing
                focus: true
                onCloseRequested: serverSheet.close()
            }
        }
    }
    readonly property var serverDesk: depot
    readonly property bool downloading: !depot.idle
    // How it goes, in a line.
    readonly property string downloadWords: {
        if (depot.paused)
            return qsTr("Paused") + "  ·  " + qsTr("%n left", "", depot.behind);
        if (depot.resting)
            return qsTr("The server doesn't answer. Trying again soon");
        const parts = [depot.total > 1 ? qsTr("%1 of %2").arg(Math.min(depot.total, depot.finished + depot.broken + Math.max(1, depot.active))).arg(depot.total) : qsTr("Downloading…")];
        if (depot.rate > 0)
            parts.push(Qt.locale().formattedDataSize(depot.rate, 1, Locale.DataSizeTraditionalFormat) + "/s");
        if (depot.share > 0)
            parts.push(Math.floor(depot.share * 100) + " %");
        return parts.join("  ·  ");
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
        title: mode === "discover" ? qsTr("Select a podcast to subscribe") : "Calibre · OPDS"
        contentItem: ListView {
            clip: true
            model: choices.entries
            activeFocusOnTab: true
            ScrollBar.vertical: ScrollBar {}
            delegate: ItemDelegate {
                highlighted: ListView.isCurrentItem && ListView.view.activeFocus
                required property var modelData
                width: ListView.view.width
                text: modelData.title
                contentItem: Caption {
                    text: parent.text
                }
                onClicked: {
                    choices.close();
                    backend.run(choices.mode === "discover" ? "feed" : modelData.ext ? "acquire" : "catalog", modelData.ext ? JSON.stringify(modelData) : modelData.link, 0);
                }
            }
        }
    }
    Sheet {
        id: finder
        objectName: "finder"
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(stage.width - 48, 620)
        height: Math.min(stage.height - 48, 560)
        title: qsTr("Find text or jump to a section")
        property var matches: []
        function collect() {
            const term = query.text.trim();
            const rows = [];
            if (doc.count) {
                // The number on the page, or that of a part where none is shown.
                const number = Number(term);
                if (Number.isInteger(number) && number > 0 && number <= (paged && reader ? reader.total : doc.count))
                    rows.push({
                        part: number - 1,
                        number: number,
                        pos: 0,
                        length: 0,
                        label: ""
                    });
                if (doc.chunks) {
                    // A line may break between any two words, and a keyboard has only
                    // the plain quotes.
                    const words = new RegExp(term.replace(/[.*+?^${}()|[\]\\]/g, "\\$&").replace(/\s+/g, "\\s+").replace(/['’‘]/g, "['’‘]").replace(/["“”„]/g, "[\"“”„]"), "gi");
                    for (let i = 0; i < doc.count && rows.length < 1000; i++) {
                        const text = doc.chunks[i];
                        words.lastIndex = 0;
                        for (let hit; rows.length < 1000 && (hit = words.exec(text));) {
                            rows.push({
                                part: i,
                                pos: hit.index,
                                length: hit[0].length,
                                label: text.slice(Math.max(0, hit.index - 18), hit.index + 96).replace(/\s+/g, " ")
                            });
                            // Without a word to look for, the parts are listed.
                            if (!hit[0])
                                break;
                        }
                    }
                }
            }
            matches = rows;
        }
        function jumpTo(row) {
            if (!row)
                return;
            close();
            if (paged) {
                if (row.number)
                    reader.goTo(row.number);
                else
                    openAt(row.part, row.pos, row.length);
                focusText();
                return;
            }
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
                activeFocusOnTab: true
                ScrollBar.vertical: ScrollBar {}
                delegate: ItemDelegate {
                    highlighted: ListView.isCurrentItem && ListView.view.activeFocus
                    objectName: "found"
                    required property var modelData
                    width: ListView.view.width
                    contentItem: Caption {
                        text: modelData.number ? "→ " + modelData.number : (paged && reader ? reader.numberOf(modelData.part, modelData.pos) : modelData.part + 1) + "   " + modelData.label
                    }
                    onClicked: finder.jumpTo(modelData)
                }
            }
        }
    }
    Sheet {
        id: consent
        objectName: "consent"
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
    readonly property var counts: kinds.map(rows => rows.length)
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
                color: faint
            }
        }
    }
    component Recent: AbstractButton {
        id: recent
        required property var row
        Keys.onReturnPressed: click()
        Accessible.name: [row.title, row.author].filter(part => part).join(", ")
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
        readonly property string status: statusOf(row)
        readonly property real share: shareOf(row)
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
                    text: [recent.status, aboutOf(recent.row)].filter(part => part).join("  ·  ")
                    font.pixelSize: 13
                    color: faint
                }
                Rectangle {
                    visible: recent.share > 0
                    height: 2
                    width: parent.width
                    color: line
                    Rectangle {
                        height: 2
                        width: parent.width * recent.share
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
        id: jobs
        objectName: "jobs"
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(620, stage.width - (narrow ? 12 : 48))
        height: Math.min(implicitHeight, 680, stage.height - (narrow ? 12 : 48))
        padding: narrow ? 8 : 16
        onAboutToShow: pile.active = true
        onOpened: pile.item.settle()
        contentItem: Loader {
            id: pile
            active: false
            focus: true
            sourceComponent: Downloads {
                app: win
                desk: win.serverDesk
                focus: true
                onCloseRequested: jobs.close()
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
        implicitWidth: Math.max(44, contentItem.implicitWidth + leftPadding + rightPadding + 6)
        implicitHeight: 44
        Material.roundedScale: theme.radius
        property string tip: ""
        ToolTip.visible: tip && hovered && !touched
        ToolTip.delay: 500
        ToolTip.text: tip
        Accessible.name: tip || text
    }
    component Shade: Item {
        property alias color: shade.color
        Rectangle {
            id: shade
            x: stage.x
            y: stage.y
            width: stage.width
            height: stage.height
        }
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
        color: clothOf(row)
        radius: 3
        clip: true
        Caption {
            anchors.centerIn: parent
            width: parent.width - 24
            visible: jacket.large
            text: jacket.row && jacket.large ? jacket.row.title : ""
            wrapMode: Text.Wrap
            maximumLineCount: 4
            horizontalAlignment: Text.AlignHCenter
            font.family: "serif"
            font.pixelSize: Math.max(15, Math.round(jacket.width / 9))
            color: "#fff0d6"
        }
        // Its own item, as a symbol shown for a moment in the title's font has Qt look through every font.
        Caption {
            x: Math.round((jacket.width - width) / 2)
            y: jacket.large ? jacket.height - height - 12 : Math.round((jacket.height - height) / 2)
            text: jacket.row ? glyphs[jacket.row.kind] : ""
            font.family: icons
            font.pixelSize: jacket.large ? 15 : 18
            color: jacket.large ? "#b3fff0d6" : "#fff0d6"
        }
        Image {
            anchors.fill: parent
            source: jacket.row ? coverOf(jacket.row) : ""
            sourceSize.width: Math.max(400, Math.ceil(jacket.width * Screen.devicePixelRatio / 200) * 200)
            asynchronous: true
            fillMode: Image.PreserveAspectCrop
        }
    }
    component Meter: Rectangle {
        property real share: 0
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
        // Looked up once, as a shelf has many of these.
        readonly property string progress: row ? progressOf(row) : ""
        readonly property real share: row ? shareOf(row, progress) : 0
        readonly property string status: row ? statusOf(row, progress, share) : ""
        readonly property string about: row ? aboutOf(row) : ""
        readonly property bool playing: !!row && !!track && track.key === row.key
        padding: 0
        hoverEnabled: true
        Accessible.name: row ? [row.title, about, share === 1 ? qsTr("Finished") : status].filter(part => part).join(", ") : ""
        onClicked: openFrom(row, entryButton)
        onPressAndHold: ask(row, entryButton, pressX, pressY)
        Keys.onReturnPressed: click()
        Keys.onMenuPressed: ask(row, entryButton, width / 2, 40)
        TapHandler {
            acceptedButtons: Qt.RightButton
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus // a finger has no buttons, and would always ask
            enabled: !covers
            onTapped: point => ask(entryButton.row, entryButton, point.position.x, point.position.y)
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
            onClicked: ask(entryButton.row, this, 0, height)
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
            // Read or heard. A full line looks much like an almost full one.
            Loader {
                active: card.share === 1
                anchors { right: front.right; bottom: front.bottom; margins: 8 }
                sourceComponent: Rectangle {
                    width: 26
                    height: 26
                    radius: 13
                    color: lime
                    Text {
                        anchors.centerIn: parent
                        text: "󰄬"
                        font.family: icons
                        font.pixelSize: 17
                        color: limeInk
                    }
                }
            }
            Column {
                anchors { left: parent.left; right: parent.right; top: front.bottom; topMargin: 9 }
                spacing: 2
                Caption {
                    width: parent.width
                    text: card.row ? card.row.title : ""
                    font.bold: true
                    font.pixelSize: 14
                    color: card.playing ? lime : ink
                }
                Caption {
                    width: parent.width
                    text: card.row ? card.row.author : ""
                    color: faint
                    font.pixelSize: 13
                }
                Item { width: 1; height: 3 }
                Meter {
                    visible: share > 0 && share < 1
                    width: parent.width
                    share: card.share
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
                    wrapMode: listRow.row && listRow.row.kind === 2 ? Text.Wrap : Text.NoWrap
                    maximumLineCount: 2
                    font.bold: true
                    font.pixelSize: 15
                    color: listRow.playing ? lime : listRow.share === 1 ? faint : ink
                }
                Caption {
                    width: parent.width
                    text: listRow.about
                    color: faint
                    font.pixelSize: 13
                }
            }
            Column {
                id: outcome
                anchors { right: parent.right; rightMargin: 58; verticalCenter: parent.verticalCenter }
                width: Math.max(said.implicitWidth, listRow.share > 0 && listRow.share < 1 ? 62 : 0)
                spacing: 5
                Caption {
                    id: said
                    anchors.right: parent.right
                    text: listRow.share === 1 && !listRow.playing ? "󰄬" : listRow.status || (listRow.row && listRow.row.kind !== 2 ? listRow.row.ext : "")
                    color: listRow.status ? lime : faint
                    font.family: listRow.share === 1 && !listRow.playing ? icons : "monospace"
                    font.pixelSize: listRow.share === 1 && !listRow.playing ? 19 : 12
                }
                Meter {
                    visible: share > 0 && share < 1
                    width: parent.width
                    share: listRow.share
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
        property real share: 0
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
            Rectangle {
                visible: sideItem.share > 0
                anchors { left: parent.left; bottom: parent.bottom; leftMargin: 6 }
                width: (parent.width - 12) * sideItem.share
                height: 3
                radius: 1.5
                color: lime
            }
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
                color: sideItem.chosen || sideItem.framed ? lime : faint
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
                color: faint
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
    // The menus are made when first asked for.
    component RateButton: Action {
        id: rateButton
        objectName: "speed"
        property Menu menu: null
        implicitHeight: 44
        text: pace + "×"
        tip: qsTr("Playback speed")
        onClicked: {
            menu = menu || rates.createObject(rateButton);
            menu.popup(rateButton, 0, -menu.height);
        }
        Component {
            id: rates
            Choices {
                Repeater {
                    model: [0.75, 1, 1.25, 1.5, 1.75, 2, 2.5]
                    MenuChoice {
                        required property real modelData
                        text: modelData + "×"
                        font.bold: Math.abs(pace - modelData) < 0.01
                        onTriggered: pace = modelData
                    }
                }
            }
        }
    }
    component SleepButton: Action {
        id: sleepButton
        objectName: "sleep"
        property Menu menu: null
        implicitHeight: 44
        readonly property bool counting: !!sleepPick && sleepLeft >= 0
        text: !counting ? "󰖔" : sleepBeyond ? Math.ceil(sleepLeft / 60000) + " min +" : sleepLeft > 60000 ? Math.ceil(sleepLeft / 60000) + " min" : Math.ceil(sleepLeft / 1000) + " s"
        font.family: counting ? Qt.application.font.family : icons
        font.pixelSize: counting ? 14 : 19
        tip: qsTr("Sleep timer")
        onClicked: {
            menu = menu || naps.createObject(sleepButton);
            menu.popup(sleepButton, 0, -menu.height);
        }
        Component {
            id: naps
            Choices {
                Repeater {
                    model: [0, -1, 15, 30, 45, 60, 90]
                    MenuChoice {
                        required property int modelData
                        text: modelData > 0 ? modelData + " min" : !modelData ? qsTr("Off") : track && track.kind === 2 ? qsTr("End of episode") : qsTr("End of chapter")
                        font.bold: sleepPick === modelData
                        onTriggered: bed(modelData)
                    }
                }
            }
        }
    }
    // Made when first asked for, as above.
    property Menu askMenu: null
    function ask(row, from, x, y) {
        askMenu = askMenu || askMaker.createObject(win);
        askMenu.ask(row, from, x, y);
    }
    Component {
        id: askMaker
        Choices {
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
            component Offer: MenuChoice { height: visible ? implicitHeight : 0 }
            readonly property bool episode: !!row && row.kind === 2
            width: 300
            Offer {
                text: itemMenu.row && itemMenu.row.kind > 0 ? qsTr("Play") : qsTr("Read")
                onTriggered: openItem(itemMenu.row)
            }
            Offer {
                readonly property bool done: !!itemMenu.row && finished(itemMenu.row)
                text: done ? qsTr("Mark as not finished") : qsTr("Mark as finished")
                onTriggered: setFinished(itemMenu.row, !done)
            }
            Offer {
                visible: !itemMenu.episode
                text: qsTr("Edit title and creator…")
                onTriggered: editDetails(itemMenu.row)
            }
            Offer {
                visible: !itemMenu.episode || (revision >= 0 && !kept(itemMenu.row))
                readonly property bool coming: itemMenu.episode && ["wait", "run"].includes(depot.markOf(itemMenu.row.key)?.state)
                text: coming ? qsTr("Cancel the download") : itemMenu.episode ? qsTr("Download episode") : qsTr("Find title and cover online…")
                onTriggered: coming ? depot.dropFile(itemMenu.row.key) : itemMenu.episode ? depot.episode(itemMenu.row) : lookUp(itemMenu.row)
            }
            Offer {
                visible: itemMenu.episode && revision >= 0 && !!kept(itemMenu.row)
                text: qsTr("Delete download")
                onTriggered: dropDownload(itemMenu.row)
            }
            MenuSeparator {}
            // One episode would be back with the next refresh.
            Offer {
                readonly property bool show: itemMenu.episode && !!itemMenu.row.feed
                text: show ? qsTr("Stop following %1").arg(itemMenu.row.author) : qsTr("Remove from library")
                onTriggered: show ? unfollow(itemMenu.row.feed) : leaveOut(itemMenu.row)
            }
        }
    }
    // Made when it is asked for, so the start doesn't wait for it.
    property Dialog detailsForm: null
    function editDetails(row) {
        detailsForm = detailsForm || detailsMaker.createObject(win);
        detailsForm.edit(row);
    }
    Component {
        id: detailsMaker
        Sheet {
            id: details
            objectName: "details"
            property var row: null
            function edit(entry) {
                row = entry;
                titleField.text = entry.title;
                authorField.text = entry.author;
                open();
            }
            parent: stage
            modal: true
            anchors.centerIn: parent
            width: Math.min(460, stage.width - 28)
            title: qsTr("Edit title and creator")
            standardButtons: Dialog.Ok | Dialog.Cancel
            onOpened: {
                titleField.forceActiveFocus();
                titleField.selectAll();
            }
            contentItem: ColumnLayout {
                spacing: 14
                TextField {
                    id: titleField
                    objectName: "titleField"
                    Layout.fillWidth: true
                    maximumLength: 300
                    placeholderText: qsTr("Title")
                    onAccepted: details.accept()
                }
                TextField {
                    id: authorField
                    Layout.fillWidth: true
                    maximumLength: 300
                    placeholderText: qsTr("Creator")
                    onAccepted: details.accept()
                }
            }
            onAccepted: {
                const title = titleField.text.trim() || row.title, author = authorField.text.trim();
                backend.rename(row.key, title, author);
                if (track && track.key === row.key)
                    track = Object.assign({}, track, { title: title, author: author });
            }
        }
    }
    property Dialog lookupForm: null
    function lookUp(row) {
        lookupForm = lookupForm || lookupMaker.createObject(win);
        lookupForm.look(row);
    }
    Component {
        id: lookupMaker
        Sheet {
            id: lookup
            objectName: "lookup"
            property var row: null
            property var files: []
            property var answers: []
            property string waiting: ""
            property string trouble: ""
            readonly property bool shared: files.length > 1
            function look(entry) {
                row = entry;
                files = parts(entry);
                words.clear();
                onlyCover.checked = false;
                open();
                send();
            }
            function send() {
                trouble = "";
                answers = [];
                waiting = JSON.stringify({ row: { key: row.key, title: row.title, author: row.author, kind: row.kind, shared: shared }, country: country, typed: words.text.trim() });
                backend.run("lookup", waiting, 0);
            }
            // An answer to an earlier question is late.
            function told(src, found, problem, asked) {
                if (src !== waiting)
                    return;
                waiting = "";
                answers = found;
                trouble = problem;
                if (asked && !words.text)
                    words.text = (asked.title + " " + asked.author).trim();
                if (found.length && !words.activeFocus)
                    hits.forceActiveFocus();
            }
            function pick(found) {
                if (!found)
                    return;
                close();
                const names = shared || onlyCover.checked ? null : { title: found.title, author: found.author || row.author, edited: true };
                const wish = { keys: files.map(file => file.key), names: names, pictures: found.pictures };
                // Some catalogs have names only. The cover stays.
                if (found.pictures.length)
                    backend.run("cover", JSON.stringify(wish), 0);
                else
                    renew(wish, "");
            }
            parent: stage
            modal: true
            focus: true
            anchors.centerIn: parent
            width: Math.min(620, stage.width - 28)
            height: Math.min(640, stage.height - 28)
            title: qsTr("Find title and cover")
            onClosed: waiting = ""
            contentItem: ColumnLayout {
                spacing: 10
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    TextField {
                        id: words
                        objectName: "lookupWords"
                        Layout.fillWidth: true
                        maximumLength: 200
                        placeholderText: qsTr("Title and creator")
                        onAccepted: lookup.send()
                        Keys.onDownPressed: hits.forceActiveFocus()
                    }
                    Action {
                        implicitHeight: 44
                        text: qsTr("Search")
                        onClicked: lookup.send()
                    }
                }
                Label {
                    Layout.fillWidth: true
                    visible: lookup.shared
                    text: qsTr("All %n files in this folder get the cover you choose", "", lookup.files.length)
                    color: win.faint
                    wrapMode: Text.Wrap
                }
                CheckBox {
                    id: onlyCover
                    objectName: "onlyCover"
                    visible: !lookup.shared
                    text: qsTr("Change only the cover")
                }
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Label {
                        objectName: "lookupNote"
                        anchors.centerIn: parent
                        width: parent.width - 24
                        visible: !hits.count
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        textFormat: Text.PlainText
                        color: win.faint
                        text: lookup.waiting ? qsTr("Searching…") : lookup.trouble || qsTr("No matches. Try other words, such as only the title.")
                    }
                    ListView {
                        id: hits
                        objectName: "lookupHits"
                        anchors.fill: parent
                        clip: true
                        spacing: 4
                        model: onlyCover.checked ? lookup.answers.filter(found => found.pictures.length) : lookup.answers
                        keyNavigationEnabled: true
                        ScrollBar.vertical: ScrollBar {}
                        Keys.onReturnPressed: lookup.pick(model[currentIndex])
                        Keys.onEnterPressed: lookup.pick(model[currentIndex])
                        delegate: AbstractButton {
                            id: hit
                            required property var modelData
                            required property int index
                            width: ListView.view.width
                            height: 116
                            Accessible.name: modelData.title + ", " + modelData.author
                            onClicked: lookup.pick(modelData)
                            HoverHandler { cursorShape: Qt.PointingHandCursor }
                            background: Rectangle {
                                radius: Math.min(8, theme.radius + 4)
                                color: hit.down || hit.hovered ? Qt.alpha(lime, 0.08) : "transparent"
                                border.width: hits.activeFocus && hits.currentIndex === hit.index ? 2 : 0
                                border.color: lime
                            }
                            contentItem: RowLayout {
                                spacing: 16
                                Rectangle {
                                    Layout.leftMargin: 10
                                    implicitWidth: 68
                                    implicitHeight: 100
                                    color: surface
                                    border.color: line
                                    Image {
                                        anchors.fill: parent
                                        source: hit.modelData.thumb
                                        asynchronous: true
                                        sourceSize.height: 100 * Screen.devicePixelRatio
                                        fillMode: Image.PreserveAspectFit
                                    }
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.rightMargin: 12
                                    spacing: 3
                                    Caption {
                                        Layout.fillWidth: true
                                        text: hit.modelData.title
                                        font.pixelSize: 16
                                        font.bold: true
                                        wrapMode: Text.Wrap
                                        maximumLineCount: 2
                                    }
                                    Caption {
                                        Layout.fillWidth: true
                                        text: hit.modelData.author
                                    }
                                    Caption {
                                        Layout.fillWidth: true
                                        text: [hit.modelData.year, hit.modelData.origin, hit.modelData.pictures.length ? "" : qsTr("No cover")].filter(Boolean).join("  ·  ")
                                        color: win.faint
                                        font.pixelSize: 13
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    property Menu adding: null
    Component {
        id: addMaker
        Choices {
            parent: stage
            objectName: "addMenu"
            width: Math.min(340, stage.width - 24)
            MenuChoice { glyph: "\u{F0224}"; text: qsTr("Files"); about: qsTr("Books, audio, a torrent or a backup"); onTriggered: files.open() }
            MenuChoice { glyph: "\u{F024B}"; text: qsTr("Folder"); about: qsTr("With all that is in it"); onTriggered: folder.open() }
            MenuSeparator {}
            MenuChoice {
                objectName: "addServers"
                glyph: "\u{F048B}"
                text: qsTr("Server")
                about: depot.servers.length ? depot.servers.slice(0, 3).map(server => server.name).join(", ") : qsTr("FTP, NAS, Windows share or WebDAV")
                onTriggered: browseServer("")
            }
            MenuChoice { glyph: "\u{F0994}"; text: qsTr("Podcast"); about: qsTr("Search by name"); onTriggered: askFor(1) }
            MenuChoice { glyph: "\u{F0337}"; text: qsTr("Link"); about: qsTr("A feed, a magnet or a book on the web"); onTriggered: askFor(0) }
            MenuChoice { glyph: "\u{F0331}"; text: qsTr("Book catalog"); about: "Calibre · OPDS"; onTriggered: askFor(2) }
            MenuSeparator {}
            MenuChoice { glyph: "\u{F01DA}"; text: qsTr("Downloads"); about: downloading ? downloadWords : ""; onTriggered: jobs.open() }
        }
    }
    // 0 a link, 1 a podcast by name, 2 a catalog
    function askFor(what) {
        method.currentIndex = what;
        link.open();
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
                    color: faint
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
                border.color: setting.checked ? lime : faint
                Rectangle {
                    x: setting.checked !== setting.mirrored ? parent.width - width - 4 : 4
                    anchors.verticalCenter: parent.verticalCenter
                    width: 16
                    height: 16
                    radius: 8
                    color: setting.checked ? limeInk : faint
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
                objectName: "bookSetting"
                text: qsTr("Pages like a book")
                about: qsTr("Turn pages when you read. Off, the text is one long page to scroll")
                checkable: true
                checked: bookMode === 1
                onToggled: readAs(checked ? 1 : 0)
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
            Setting {
                objectName: "motionSetting"
                text: qsTr("Moving graphics")
                about: qsTr("Let the bars in the Bookiro mark follow the voice")
                checkable: true
                checked: lively
                onToggled: motion = checked ? 1 : 0
            }
            Kicker { Layout.topMargin: 20; text: qsTr("Library") }
            Setting {
                objectName: "lookUpAll"
                text: qsTr("Find missing titles and covers")
                about: qsTr("Asks Apple Books and Open Library about what lacks a title or a sharp cover, and the National Library of Norway about Norwegian titles. Only certain matches are used")
                enabled: !backend.working.includes("lookups")
                value: looking ? looking.found + " / " + looking.total : ""
                onClicked: lookUpAll(false)
            }
            Setting {
                objectName: "lookOnline"
                text: qsTr("Do this for new books")
                about: qsTr("Sends their titles to Apple and Open Library as you add them, and Norwegian ones to the National Library of Norway")
                checkable: true
                checked: lookOnline
                onToggled: lookOnline = checked
            }
            Kicker { Layout.topMargin: 20; text: qsTr("Sync and backup") }
            Setting {
                text: syncFolder ? qsTr("Sync folder") : qsTr("Sync with another device…")
                about: qsTr("Positions, bookmarks and highlights, through a folder you choose")
                value: {
                    const server = syncFolder.includes("://") ? depot.holding(syncFolder) : null;
                    return server ? server.name : syncFolder.split("/").pop();
                }
                onClicked: syncPicker.open()
            }
            Setting {
                objectName: "syncServer"
                text: qsTr("Sync through a server")
                about: qsTr("The same, in a folder on your FTP server, NAS or cloud. Passages you highlight are stored there as plain text")
                onClicked: {
                    serverSheet.choosing = url => shareWith(url);
                    serverSheet.open();
                }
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
    // As wide for every digit, or the bar beside it would move and be painted again.
    component Clock: Caption {
        id: hand
        property real ms: 0
        text: clock(ms)
        Layout.preferredWidth: Math.ceil(Math.max(..."0123456789".split("").map(digit => metrics.boundingRect(text.replace(/\d/g, digit)).right))) + 2
        FontMetrics {
            id: metrics
            font: hand.font
        }
    }
    Item {
        id: stage
        objectName: "stage"
        EnterKey {}
        DropArea {
            anchors.fill: parent
            onDropped: drop => {
                // A link can come as an address or as marked text.
                const text = drop.text.trim();
                importAll(drop.urls.length ? drop.urls : /^(https?:\/\/|magnet:)\S+$/i.test(text) ? [text] : []);
            }
        }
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
            enabled: compact && !book && !search.activeFocus && !nowPlaying.visible && !jobs.visible && !link.visible && !help.visible && !choices.visible && !consent.visible
            onActivated: hidePanel()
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
            sequence: "Ctrl+Shift+L"
            onActivated: browseServer("")
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+Shift+D"
            onActivated: jobs.visible ? jobs.close() : jobs.open()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+G"
            enabled: tab !== 2
            onActivated: grid = !grid
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+Z"
            enabled: !!lastChange && !book && !search.activeFocus
            onActivated: takeBack()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+Space"
            onActivated: playPause()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+J"
            onActivated: stayUp()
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
                if (paged && selecting)
                    reader.deselect();
                else if (side.visible && !docked)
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
            onActivated: steer(1)
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Left"
            enabled: !!book
            onActivated: steer(-1)
        }
        Repeater {
            model: ["Home", "End", "Ctrl+Home", "Ctrl+End"]
            Item {
                id: edge
                required property string modelData
                Shortcut {
                    context: Qt.WindowShortcut
                    sequence: edge.modelData
                    enabled: !!book && !finder.visible && !help.visible && !typeMenu.visible && !nowPlaying.visible
                    onActivated: toEdge(edge.modelData.endsWith("Home") ? -1 : 1, edge.modelData.startsWith("Ctrl"))
                }
            }
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Shift+Space"
            enabled: !!book && !onButton && !finder.visible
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
            onActivated: book ? scroll(1) : playPause()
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
        // Above the buttons, as one that takes a touch keeps it from what is beneath.
        Item {
            anchors.fill: parent
            z: 1000
            PointHandler {
                acceptedDevices: PointerDevice.TouchScreen
                onActiveChanged: touched = true
            }
        }
        BookWarmth {
            objectName: "warmth"
            stage: stage
            jacket: Component {
                Jacket {}
            }
            paper: papers[win.paper].back
            wanted: (rack.visible || dash.visible) && !desked && lively && library.some(row => row.kind === 0 && binds(row))
        }
        // The side button of a mouse goes back, as in a browser.
        TapHandler {
            acceptedButtons: Qt.BackButton
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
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
                    z: 1
                    // A panel as wide as this has no heading, so it is held here and by its top.
                    PanelHandle {
                        objectName: "sideHandle"
                        anchors.fill: parent
                        enabled: compact
                        mover: placer
                    }
                    PanelHandle {
                        objectName: "topHandle"
                        width: stage.width
                        height: 20
                        enabled: compact
                        mover: placer
                    }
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
                                source: "qrc:/mark-144.png"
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
                            objectName: "busy"
                            visible: linger.over
                            enabled: false
                            glyph: "󰔟"
                            text: busy
                        }
                        SideItem {
                            objectName: "sideDownloads"
                            visible: downloading || depot.line.count > 0 || pending.length > 0
                            glyph: downloading || !depot.line.count ? "\u{F01DA}" : depot.broken ? "\u{F0026}" : "\u{F012C}"
                            text: wide || !downloading ? qsTr("Downloads") : depot.paused ? qsTr("Paused") : Math.floor(depot.share * 100) + " %"
                            trailing: !downloading ? depot.broken || transfer.split(" ")[0] : depot.paused ? qsTr("Paused") : Math.floor(depot.share * 100) + " %"
                            share: downloading ? depot.share : 0
                            Accessible.description: downloadWords
                            onClicked: jobs.open()
                        }
                        SideItem {
                            id: addItem
                            objectName: "add"
                            glyph: "󰐕"
                            text: qsTr("Add")
                            framed: true
                            onClicked: {
                                adding = adding || addMaker.createObject(win);
                                adding.popup(addItem, addItem.width + 6, 0);
                            }
                        }
                        SideItem {
                            glyph: "󱂪"
                            objectName: "sideCompact"
                            text: compact ? qsTr("Expand") : wide ? qsTr("Compact reader") : qsTr("Compact")
                            onClicked: present(!compact)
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
                    // Only a narrow window has this heading, so a wide one never makes it.
                    Loader {
                        visible: !book && narrow
                        active: narrow
                        Layout.fillWidth: true
                        Layout.leftMargin: 14
                        Layout.rightMargin: 14
                        Layout.topMargin: 8
                        PanelHandle {
                            objectName: "headHandle"
                            anchors.fill: parent
                            anchors.margins: -14
                            anchors.bottomMargin: 0
                            z: -1
                            enabled: compact
                            mover: placer
                        }
                        sourceComponent: ColumnLayout {
                            spacing: 7
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6
                                Item {
                                    Layout.preferredWidth: 36
                                    Layout.preferredHeight: 38
                                    Image {
                                        source: "qrc:/mark-144.png"
                                        anchors.centerIn: parent
                                        width: 66
                                        height: 66
                                        sourceSize: Qt.size(144, 144)
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        anchors.margins: -4
                                        onClicked: visit(3)
                                        Accessible.role: Accessible.Button
                                        Accessible.name: qsTr("Home")
                                        Accessible.onPressAction: visit(3)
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
                                Glyph {
                                    visible: !home && !settingsOpen && tab === 2
                                    text: "󰑐"
                                    tip: qsTr("Refresh")
                                    onClicked: refreshFeeds()
                                }
                                Glyph {
                                    visible: !home && !settingsOpen && tab !== 2
                                    text: grid ? "󰕲" : "󰕰"
                                    tip: grid ? qsTr("List") : qsTr("Grid")
                                    onClicked: grid = !grid
                                }
                                Glyph {
                                    text: "󰐕"
                                    tip: qsTr("Add files")
                                    onClicked: files.open()
                                }
                                Glyph {
                                    text: compact ? "󰘖" : "󱂪"
                                    tip: compact ? qsTr("Expand") : qsTr("Compact reader")
                                    onClicked: present(!compact)
                                }
                                Glyph {
                                    visible: compact
                                    text: "󰅖"
                                    tip: qsTr("Close")
                                    onClicked: hidePanel()
                                }
                            }
                            Label {
                                visible: home || linger.over
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                textFormat: Text.PlainText
                                text: linger.over ? busy : counts.map((n, i) => names[i] + "  " + n).join("    ·    ")
                                font.family: "monospace"
                                font.pixelSize: narrow ? 11 : 13
                                color: faint
                            }
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 1
                                color: line
                                Layout.topMargin: 5
                            }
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
                                            color: faint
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
                                                share: hero.first ? shareOf(hero.first) : 0
                                            }
                                            Caption {
                                                text: hero.first ? statusOf(hero.first) : ""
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
                                    readonly property var rows: modelData === 2 ? fresh(6) : kinds[modelData].slice(0, fits)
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
                                    property var rows: unfinished.filter(r => r.kind === modelData).slice(0, 3)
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
                                visible: home && narrow && latest.count > 0
                                Layout.fillWidth: true
                                spacing: 2
                                Kicker {
                                    text: qsTr("Latest episodes")
                                }
                                Repeater {
                                    id: latest
                                    model: home && narrow ? fresh(2, activity) : []
                                    Recent {
                                        required property var modelData
                                        row: modelData
                                    }
                                }
                            }
                            ColumnLayout {
                                visible: home && !library.length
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
                                    color: faint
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
                                text: qsTr("Add")
                            }
                            GridLayout {
                                visible: narrow
                                Layout.fillWidth: true
                                columns: 3
                                columnSpacing: 10
                                rowSpacing: 9
                                Repeater {
                                    model: [
                                        { glyph: "\u{F0224}", text: qsTr("Files"), run: () => files.open() },
                                        { glyph: "\u{F024B}", text: qsTr("Folder"), run: () => folder.open() },
                                        { glyph: "\u{F048B}", text: qsTr("Server"), run: () => browseServer("") },
                                        { glyph: "\u{F0994}", text: qsTr("Podcast"), run: () => askFor(1) },
                                        { glyph: "\u{F0337}", text: qsTr("Link"), run: () => askFor(0) },
                                        { glyph: "\u{F01DA}", text: qsTr("Downloads"), run: () => jobs.open() }
                                    ]
                                    Tile {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        glyph: modelData.glyph
                                        text: modelData.text
                                        onClicked: modelData.run()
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
                        id: rack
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
                                objectName: "sorter"
                                Accessible.name: qsTr("Sort by")
                                model: [qsTr("Newest"), qsTr("Title"), qsTr("Creator"), qsTr("Last opened")]
                                currentIndex: order
                                onActivated: index => order = index
                                Layout.preferredWidth: narrow ? 148 : 178
                                implicitHeight: 48
                                font.pixelSize: 13
                            }
                            Glyph {
                                objectName: "hideDone"
                                text: hideDone ? "󰗠" : "󰗡"
                                tip: hideDone ? qsTr("Show finished") : qsTr("Hide finished")
                                highlighted: hideDone
                                onClicked: hideDone = !hideDone
                            }
                            Glyph {
                                visible: !narrow && tab === 2
                                text: "󰑐"
                                tip: qsTr("Refresh")
                                onClicked: refreshFeeds()
                            }
                            Glyph {
                                visible: !narrow && tab !== 2
                                text: grid ? "󰕲" : "󰕰"
                                tip: (grid ? qsTr("List") : qsTr("Grid")) + "  ·  Ctrl+G"
                                onClicked: grid = !grid
                            }
                        }
                        ListView {
                            objectName: "chips"
                            visible: count > (term ? 0 : 2)
                            Layout.fillWidth: true
                            implicitHeight: 44
                            orientation: ListView.Horizontal
                            spacing: 8
                            clip: true
                            model: term ? elsewhere.map(hit => ({ kind: hit.kind, title: names[hit.kind] + "  " + hit.count })) : tab === 2 ? [{ feed: "", title: qsTr("All") }].concat(shows) : []
                            delegate: AbstractButton {
                                id: chip
                                required property var modelData
                                readonly property bool chosen: onlyFeed === modelData.feed
                                Keys.onReturnPressed: click()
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
                                onClicked: {
                                    if (modelData.kind === undefined) {
                                        onlyFeed = modelData.feed;
                                        return;
                                    }
                                    // The last line here, as it takes this button away.
                                    const next = modelData.kind;
                                    shelf.forceActiveFocus();
                                    onlyFeed = "";
                                    tab = next;
                                }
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
                            cellWidth: tiled ? width / across : width
                            cellHeight: tiled ? (cellWidth - 20) * (tab === 0 ? 1.46 : 1) + 92 : 76
                            model: []
                            // A changed library must not send the reader back to the top.
                            property string shown: ""
                            // Where each shelf was left.
                            property var spots: ({})
                            function keep() {
                                if (shown && !term)
                                    spots[shown] = { top: contentY - originY, index: currentIndex };
                            }
                            function settle() {
                                const place = spots[shown];
                                if (!place)
                                    return;
                                currentIndex = Math.min(place.index, items.length - 1);
                                forceLayout();
                                contentY = originY + Math.max(0, Math.min(place.top, contentHeight - height));
                            }
                            // By a click, which must not move the shelf under it.
                            function choose(index) {
                                const top = contentY;
                                currentIndex = index;
                                forceLayout();
                                contentY = top;
                            }
                            function fill() {
                                const what = [tab, onlyFeed, order, hideDone, term].join("\n");
                                const same = what === shown && model.length > 0;
                                const top = contentY - originY, index = currentIndex, key = model[index]?.key;
                                shown = what;
                                model = items;
                                if (!same) {
                                    // A new shelf starts at the top by itself.
                                    if (!spots[what])
                                        return;
                                    settle();
                                    // Again when the cells have the size of this shelf.
                                    Qt.callLater(settle);
                                    return;
                                }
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
                            activeFocusOnTab: true
                            Keys.onReturnPressed: openItem(items[currentIndex])
                            Keys.onEnterPressed: openItem(items[currentIndex])
                            Keys.onDeletePressed: if (items[currentIndex] && tab !== 2)
                                leaveOut(items[currentIndex])
                            Keys.onMenuPressed: if (currentItem)
                                ask(items[currentIndex], currentItem, currentItem.width / 2, 40)
                            ScrollBar.vertical: ScrollBar {}
                            delegate: Item {
                                id: cell
                                required property var modelData
                                required property int index
                                readonly property bool current: GridView.isCurrentItem && shelf.activeFocus && !touched
                                width: shelf.cellWidth
                                height: shelf.cellHeight
                                Loader {
                                    anchors { fill: parent; leftMargin: tiled ? 10 : 0; rightMargin: 10; topMargin: tiled ? 8 : 2; bottomMargin: 2 }
                                    sourceComponent: tiled ? asCard : asLine
                                }
                                Component {
                                    id: asCard
                                    Card {
                                        row: cell.modelData
                                        current: cell.current
                                        focusPolicy: Qt.NoFocus
                                        // The keys go on from what was opened.
                                        onClicked: shelf.choose(cell.index)
                                    }
                                }
                                Component {
                                    id: asLine
                                    Line {
                                        row: cell.modelData
                                        current: cell.current
                                        focusPolicy: Qt.NoFocus
                                        onClicked: shelf.choose(cell.index)
                                    }
                                }
                            }
                            Loader {
                                active: !items.length
                                anchors.centerIn: parent
                                sourceComponent: Column {
                                    objectName: "emptyShelf"
                                    width: Math.min(shelf.width - 20, 460)
                                    spacing: 14
                                    readonly property bool allDone: !term && kinds[tab].length > 0
                                    Label {
                                        width: parent.width
                                        horizontalAlignment: Text.AlignHCenter
                                        wrapMode: Text.Wrap
                                        font.pixelSize: narrow ? 19 : 26
                                        font.family: "serif"
                                        text: term ? qsTr("No matches") : parent.allDone ? qsTr("You have finished everything here") : tab === 2 ? qsTr("Subscribe to a podcast") : tab === 1 ? qsTr("No audiobooks yet") : qsTr("No books yet")
                                    }
                                    Label {
                                        visible: !!text
                                        width: parent.width
                                        horizontalAlignment: Text.AlignHCenter
                                        wrapMode: Text.Wrap
                                        color: faint
                                        text: term || parent.allDone ? "" : tab === 2 ? qsTr("Search by name, or paste the address of a feed") : qsTr("Drop books, audio or a Calibre folder here")
                                    }
                                    Primary {
                                        objectName: "emptyAction"
                                        anchors.horizontalCenter: parent.horizontalCenter
                                        text: term ? qsTr("Clear the search") : parent.allDone ? qsTr("Show finished") : tab === 2 ? qsTr("Follow a podcast") : qsTr("Add files")
                                        onClicked: {
                                            if (term)
                                                search.clear();
                                            else if (parent.allDone)
                                                hideDone = false;
                                            else if (tab === 2) {
                                                method.currentIndex = 1;
                                                link.open();
                                            } else
                                                files.open();
                                        }
                                    }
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
                            id: bookHead
                            visible: !readingOnly
                            Layout.fillWidth: true
                            Layout.margins: 4
                            spacing: narrow ? 0 : 2
                            Glyph {
                                text: mirrored ? "󰁔" : "󰁍"
                                tip: qsTr("Library") + "  ·  Esc"
                                onClicked: back()
                                // Behind the whole row. The first in it, as a layout would place it anew.
                                PanelHandle {
                                    objectName: "bookHandle"
                                    x: -parent.x - 4
                                    y: -parent.y - 4
                                    z: -1
                                    width: bookHead.width + 8
                                    height: bookHead.height + 8
                                    enabled: compact
                                    mover: placer
                                }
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
                                    color: faint
                                }
                            }
                            Glyph {
                                objectName: "find"
                                text: "󰍉"
                                tip: qsTr("Find text or jump to a section") + "  ·  Ctrl+F"
                                onClicked: finder.open()
                            }
                            Glyph {
                                text: selecting ? "󰙒" : "󰃃"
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
                                            Action { implicitWidth: 64; implicitHeight: 44; text: "A−"; tip: "Ctrl+−"; Accessible.name: (doc.image ? qsTr("Zoom") : qsTr("Text size")) + " −"; onClicked: changeType(-2) }
                                            Caption {
                                                Layout.fillWidth: true
                                                horizontalAlignment: Text.AlignHCenter
                                                text: doc.image ? Math.round(zoom * 100) + "%" : typeSize
                                            }
                                            Action { implicitWidth: 64; implicitHeight: 44; text: "A+"; tip: "Ctrl++"; Accessible.name: (doc.image ? qsTr("Zoom") : qsTr("Text size")) + " +"; onClicked: changeType(2) }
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
                                            visible: !doc.image
                                            text: qsTr("Reading view")
                                        }
                                        Choice {
                                            objectName: "bookMode"
                                            visible: !doc.image
                                            Layout.fillWidth: true
                                            options: [qsTr("Book"), qsTr("Scroll")]
                                            chosen: bookMode === 1 ? 0 : 1
                                            onPicked: index => readAs(index === 0 ? 1 : 0)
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
                            // Above the bars while the cover is on its way.
                            z: reader && reader.body.busy ? 1 : 0
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Rectangle {
                                id: paperArea
                                // The edges turn, the middle shows or hides the bars. It lies on
                                // what takes the press, as nothing beneath that is told of a tap.
                                component PaperTap: TapHandler {
                                    property bool moved: false
                                    property bool chosen: false
                                    property bool middle: false
                                    enabled: !paged
                                    gesturePolicy: TapHandler.DragThreshold
                                    // A double click chooses a word, so the bars wait to see.
                                    exclusiveSignals: TapHandler.SingleTap | TapHandler.DoubleTap
                                    // A press that stops the page or lets go of words does no more.
                                    onPressedChanged: if (pressed) {
                                        moved = view.moving;
                                        chosen = body.selectedText.length > 0;
                                    }
                                    onTapped: point => {
                                        const x = paperArea.mapFromItem(null, point.scenePosition).x;
                                        middle = false;
                                        if (chosen)
                                            body.deselect();
                                        else if (moved || !doc.count || x > paperArea.width - 14)
                                            return;
                                        else if (x < paperArea.width * 0.2)
                                            scroll(-1);
                                        else if (x > paperArea.width * 0.8)
                                            scroll(1);
                                        else
                                            middle = true;
                                    }
                                    onSingleTapped: if (middle && !body.selectedText.length)
                                        chrome()
                                }
                                anchors { top: parent.top; bottom: parent.bottom; right: parent.right; left: side.visible && docked ? side.right : parent.left }
                                color: paged || !doc.count && binds(book) ? win.color : papers[paper].back
                                // Use the actual laid-out baseline at either edge. Only hide
                                // incomplete text lines, never mask a large illustration.
                                function clippedLine(y, atBottom) {
                                    if (!doc.chunks || !body.length || !body.contentHeight || view.moving)
                                        return 0;
                                    const line = body.positionToRectangle(body.positionAt(1, Math.max(0, y)));
                                    if (line.height > typeSize * 2.4 || line.y >= y - 0.5 || line.y + line.height <= y + 0.5)
                                        return 0;
                                    return Math.ceil(atBottom ? y - line.y : line.y + line.height - y) + 1;
                                }
                                Flickable {
                                    id: view
                                    objectName: "viewport"
                                    onContentYChanged: hold()
                                    property real began: 0
                                    onMovingChanged: {
                                        if (view.moving)
                                            began = contentY;
                                        else if (contentY > began + height / 2)
                                            over = false;
                                    }
                                    // The text has already moved, so go by what was held.
                                    onWidthChanged: {
                                        if (paged)
                                            return;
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
                                    visible: !paged
                                    anchors.fill: parent
                                    anchors.topMargin: doc.chunks ? (narrow ? 12 : 20) : 0
                                    anchors.bottomMargin: anchors.topMargin
                                    clip: true
                                    contentWidth: doc.image ? width * zoom : width
                                    contentHeight: doc.image ? height * zoom : Math.max(height, body.contentHeight + 2 * body.y)
                                    boundsBehavior: Flickable.StopAtBounds
                                    ScrollBar.vertical: ScrollBar {
                                        objectName: "bookBar"
                                        // The outermost part of the panel resizes it, and
                                        // just inside of the bar a tap turns the page.
                                        rightPadding: compact ? 8 : 1
                                        implicitWidth: compact ? 18 : implicitContentWidth + leftPadding + rightPadding
                                    }
                                    PaperTap {}
                                    // Past the end the wheel turns, but only one that was at rest
                                    // there. A picture that fits turns with every notch.
                                    WheelHandler {
                                        id: roll
                                        property real rolled: 0
                                        property int edge: 0
                                        property bool spent: false
                                        enabled: !paged
                                        target: null
                                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                                        blocking: spent
                                        onWheel: wheel => {
                                            const delta = wheel.angleDelta.y;
                                            const direction = delta < 0 ? 1 : -1;
                                            const smooth = wheel.pixelDelta.y !== 0 || Math.abs(delta) % 120 !== 0;
                                            const end = Math.max(0, view.contentHeight - view.height);
                                            if (!quiet.running) {
                                                rolled = 0;
                                                spent = false;
                                                edge = (direction > 0 ? view.contentY >= end - 1 : view.contentY <= 1) ? direction : 0;
                                            }
                                            quiet.interval = smooth ? 160 : 90;
                                            quiet.restart();
                                            if (!doc.count || edge !== direction && end > 0 || spent && (smooth || end > 0))
                                                return;
                                            rolled += delta;
                                            if (Math.abs(rolled) < (smooth ? 60 : 120))
                                                return;
                                            rolled = 0;
                                            spent = true;
                                            // The view has the same wheel to go through first.
                                            Qt.callLater(scroll, direction);
                                        }
                                    }
                                    Timer {
                                        id: quiet
                                        onTriggered: roll.spent = false
                                    }
                                    TextEdit {
                                        id: body
                                        activeFocusOnPress: false
                                        readOnly: true
                                        selectByMouse: true
                                        persistentSelection: true
                                        textFormat: TextEdit.RichText
                                        objectName: "readerText"
                                        width: Math.max(40, Math.min(view.width - (narrow ? 36 : 96), typeSize * 33))
                                        x: (view.width - width) / 2
                                        y: 0
                                        wrapMode: Text.Wrap
                                        font.family: ["serif", "sans-serif", "monospace"][typeface]
                                        font.pixelSize: typeSize
                                        color: papers[paper].ink
                                        text: doc.chunks && !paged ? markup(doc.chunks[page] || "") : ""
                                        PaperTap {}
                                    }
                                    Image {
                                        width: view.width * zoom
                                        height: view.height * zoom
                                        source: doc.image || ""
                                        retainWhileLoading: true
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
                                // Made when a book is opened, while its text is fetched.
                                Loader {
                                    id: leaves
                                    anchors.fill: parent
                                    active: desked && bookMode === 1
                                    // Reading never waits for the cover. The key still does what it does.
                                    Keys.onShortcutOverride: event => {
                                        if (reader)
                                            reader.body.finish();
                                        event.accepted = false;
                                    }
                                    visible: !!book && !doc.image
                                    sourceComponent: BookView {
                                        objectName: "book"
                                        LayoutMirroring.enabled: false
                                        LayoutMirroring.childrenInherit: true
                                        doc: paged ? win.doc : ({})
                                        marks: win.marks
                                        family: ["serif", "sans-serif", "monospace"][typeface]
                                        size: win.typeSize
                                        leading: win.leading
                                        paper: papers[win.paper].back
                                        ink: papers[win.paper].ink
                                        accent: lime
                                        slim: narrow
                                        moving: win.lively
                                        body.row: book
                                        body.cover: book ? coverOf(book) : ""
                                        body.cloth: clothOf(book)
                                        body.jacket: Component {
                                            Jacket {}
                                        }
                                        body.stage: stage
                                        body.shelf: home || settingsOpen ? dash : rack
                                        body.ground: win.color
                                        onUnmark: index => dropMark(index)
                                        onTurned: direction => {
                                            if (direction > 0)
                                                over = false;
                                        }
                                        onMoved: {
                                            const onward = part !== page;
                                            page = part;
                                            if (onward)
                                                remember();
                                        }
                                        onTapped: chrome()
                                    }
                                }
                                BusyIndicator {
                                    // Most texts are here before it would help, and none is
                                    // covered by it.
                                    readonly property bool wanted: !!book && !doc.count
                                    onWantedChanged: {
                                        running = false;
                                        wanted ? patience.restart() : patience.stop();
                                    }
                                    running: false
                                    visible: running
                                    anchors.centerIn: parent
                                    Timer {
                                        id: patience
                                        interval: 300
                                        onTriggered: parent.running = true
                                    }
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
                                        activeFocusOnTab: true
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
                                            highlighted: ListView.isCurrentItem && ListView.view.activeFocus
                                            background: Rectangle {
                                                radius: 6
                                                border.width: placeRow.highlighted ? 2 : 0
                                                border.color: lime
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
                                            color: faint
                                            text: qsTr("This book has no table of contents")
                                        }
                                    }
                                    ListView {
                                        visible: panelTab === 1
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        clip: true
                                        model: marks
                                        activeFocusOnTab: true
                                        Keys.onDeletePressed: if (currentIndex >= 0)
                                            dropMark(currentIndex)
                                        boundsBehavior: Flickable.StopAtBounds
                                        ScrollBar.vertical: ScrollBar {}
                                        delegate: ItemDelegate {
                                            id: markRow
                                            required property int index
                                            required property var modelData
                                            width: ListView.view.width
                                            enabled: modelData.page >= 0
                                            highlighted: ListView.isCurrentItem && ListView.view.activeFocus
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
                                            color: faint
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
                                    value: page + (doc.image ? 0 : paged && reader ? reader.letter / Math.max(1, (doc.chunks?.[page] || "").length) : view.contentY / Math.max(1, view.contentHeight))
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
                                color: faint
                                objectName: "whereText"
                                text: {
                                    if (!doc.count)
                                        return "";
                                    if (paged && reader && reader.total > 0) {
                                        const at = where.pressed ? Math.max(1, Math.round(where.value / where.to * reader.total)) : reader.number;
                                        const of = reader.counted ? [at, reader.total] : ["≈ " + at, reader.total];
                                        return narrow ? of[0] + " / " + of[1] : qsTr("Page %1 of %2").arg(of[0]).arg(of[1]);
                                    }
                                    return doc.image ? Math.round(where.value + 1) + " / " + doc.count : Math.round(100 * (where.pressed ? where.value / where.to : (page + Math.min(1, (view.contentY + view.height) / Math.max(1, view.contentHeight))) / Math.max(1, doc.count))) + "%";
                                }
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
                // Made when it is first needed.
                Loader {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 12
                    active: !!track && !narrow
                    sourceComponent: RowLayout {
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
                                        text: stuck ? qsTr("Waiting for the connection") : track ? track.author : ""
                                        font.pixelSize: 13
                                        color: faint
                                    }
                                }
                                LiveMark {
                                    app: win
                                    visible: !nowPlaying.visible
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
                                Action { implicitHeight: 44; text: "−" + jump; tip: qsTr("Back %1 seconds").arg(jump); onClicked: seekTo(mediaPosition - jump * 1000) }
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
                                        text: going ? "󰏤" : "󰐊"
                                        font.family: icons
                                        font.pixelSize: 24
                                        color: limeInk
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    onClicked: playPause()
                                }
                                Action { implicitHeight: 44; text: "+" + jump; tip: qsTr("Forward %1 seconds").arg(jump); onClicked: seekTo(mediaPosition + jump * 1000) }
                                Glyph { text: "󰒭"; tip: qsTr("Next chapter"); onClicked: chapterStep(true) }
                            }
                            RowLayout {
                                spacing: 8
                                Clock { ms: mediaPosition; font.family: "monospace"; font.pixelSize: 12; color: faint }
                                SeekBar {
                                    objectName: "barSeek"
                                    app: win
                                    Layout.fillWidth: true
                                    bar: 2
                                }
                                Clock { ms: mediaDuration; font.family: "monospace"; font.pixelSize: 12; color: faint }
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
                }
                Loader {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    active: !!track && narrow
                    sourceComponent: ColumnLayout {
                        spacing: 0
                        RowLayout {
                            AbstractButton {
                                Layout.fillWidth: true
                                implicitHeight: 44
                                Accessible.name: qsTr("Now playing")
                                onClicked: nowPlaying.open()
                                contentItem: RowLayout {
                                    spacing: 10
                                    LiveMark {
                                        app: win
                                        visible: !nowPlaying.visible
                                    }
                                    Caption {
                                        Layout.fillWidth: true
                                        text: stuck ? qsTr("Waiting for the connection") : track ? track.title : ""
                                        font.bold: true
                                    }
                                }
                            }
                            Action {
                                visible: !narrow || stage.width > 434
                                text: "−" + jump
                                tip: qsTr("Back %1 seconds").arg(jump)
                                onClicked: seekTo(mediaPosition - jump * 1000)
                            }
                            Action {
                                font.family: icons
                                font.pixelSize: 20
                                text: going ? "󰏤" : "󰐊"
                                tip: qsTr("Play or pause")
                                onClicked: playPause()
                            }
                            Action {
                                visible: !narrow || stage.width > 434
                                text: "+" + jump
                                tip: qsTr("Forward %1 seconds").arg(jump)
                                onClicked: seekTo(mediaPosition + jump * 1000)
                            }
                            RateButton {}
                            SleepButton {}
                            Action {
                                font.family: icons
                                text: "󰅖"
                                tip: qsTr("Close player")
                                onClicked: closePlayer()
                            }
                        }
                        RowLayout {
                            Clock { ms: mediaPosition }
                            SeekBar {
                                app: win
                                Layout.fillWidth: true
                                bar: 2
                            }
                            Clock { ms: mediaDuration }
                        }
                    }
                }
            }
            // Where there is no sidebar to tell of it.
            AbstractButton {
                id: strip
                objectName: "downloadStrip"
                visible: !book && narrow && (downloading || depot.broken > 0)
                Layout.fillWidth: true
                implicitHeight: 44
                hoverEnabled: true
                Accessible.name: qsTr("Downloads") + ", " + downloadWords
                Keys.onReturnPressed: click()
                onClicked: jobs.open()
                background: Rectangle {
                    color: strip.hovered || strip.visualFocus ? Qt.alpha(lime, 0.1) : surface
                    Rectangle { width: parent.width; height: 1; color: line }
                    Rectangle { width: parent.width * depot.share; height: 2; color: lime }
                }
                contentItem: RowLayout {
                    spacing: 10
                    Text {
                        Layout.leftMargin: 16
                        text: downloading ? "\u{F01DA}" : "\u{F0026}"
                        textFormat: Text.PlainText
                        font.family: icons
                        font.pixelSize: 18
                        color: lime
                    }
                    Caption {
                        Layout.fillWidth: true
                        text: downloading ? downloadWords : qsTr("%n downloads failed", "", depot.broken)
                        font.pixelSize: 13
                    }
                    Caption {
                        Layout.rightMargin: 16
                        text: "›"
                        color: faint
                        font.pixelSize: 18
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
                        model: narrow ? [0, 1, 3, 2, 4] : []
                        AbstractButton {
                            id: nav
                            required property int modelData
                            property bool chosen: route === modelData
                            width: parent.width / 5
                            height: parent.height
                            onClicked: visit(modelData)
                            Accessible.name: names[modelData]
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
                                        color: nav.chosen ? lime : faint
                                    }
                                    Image {
                                        visible: nav.modelData === 3
                                        anchors.centerIn: parent
                                        source: "qrc:/mark-144.png"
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
                                    color: nav.chosen ? lime : faint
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
            anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: (!track ? 84 : narrow ? 188 : 128) + (strip.visible ? strip.height : 0) }
            width: Math.min(stage.width - 32, note.implicitWidth + 36)
            height: note.height + 24
            radius: Math.min(8, theme.radius + 4)
            color: win.color
            border.color: lime
            TapHandler {
                onTapped: message = ""
            }
            RowLayout {
                id: note
                anchors.centerIn: parent
                spacing: 14
                Label {
                    Layout.maximumWidth: stage.width - 68 - (regretButton.visible ? regretButton.implicitWidth + 14 : 0)
                    text: message
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    elide: Text.ElideRight
                }
                Action {
                    id: regretButton
                    objectName: "undo"
                    visible: offerUndo || offerMore
                    Layout.topMargin: -8
                    Layout.bottomMargin: -8
                    text: !offerMore ? qsTr("Undo") : sleepPick < 0 ? qsTr("One more chapter") : qsTr("15 more minutes")
                    font.bold: true
                    Material.foreground: lime
                    onClicked: offerMore ? stayUp() : takeBack()
                }
            }
        }
    }
}
