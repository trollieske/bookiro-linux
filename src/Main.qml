import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Dialogs as Pick
import QtMultimedia

ApplicationWindow {
    id: win
    visible: !Qt.application.arguments.includes("--compact")
    width: 1040
    height: 740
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
    readonly property bool narrow: stage.width < 690
    property bool switching: false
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
        search.clear();
        stage.forceActiveFocus();
    }
    function storePosition() {
        remember();
        backend.flush();
    }
    function dismiss() {
        storePosition();
        pocket.hide();
        if (!track && !transfer)
            Qt.quit();
    }
    function present(small) {
        if (small && compact && pocket.visible) {
            dismiss();
            return;
        }
        switching = true;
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
            switching = false;
            if (book)
                view.forceActiveFocus();
        });
    }
    ApplicationWindow {
        id: pocket
        objectName: "pocket"
        property bool configured: false
        property bool hadFocus: false
        transientParent: null
        flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
        title: "Bookiro"
        color: win.color
        Material.theme: win.Material.theme
        Material.accent: win.lime
        Material.background: win.color
        Material.foreground: win.ink
        onActiveChanged: {
            if (active)
                hadFocus = true;
            else if (hadFocus && visible && compact && !switching)
                blurDelay.restart();
        }
        onClosing: storePosition()
        Timer {
            id: blurDelay
            interval: 180
            onTriggered: if (compact && pocket.visible && !pocket.active && !switching && !files.visible && !folder.visible && !exportDialog.visible)
                dismiss()
        }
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
    function preserveLine() {
        if (!doc.chunks || restore.running)
            return;
        anchorChar = body.positionAt(1, Math.max(0, view.contentY - body.y));
        restore.fraction = view.contentY / Math.max(1, view.contentHeight);
        restore.restart();
    }
    onTypefaceChanged: backend.save("typeface", typeface)
    onJumpChanged: backend.save("skip", jump)
    property var items: {
        let term = search.text.toLowerCase();
        let subset = backend.library.filter(r => r.kind === tab && (r.title + " " + r.author).toLowerCase().includes(term));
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
    function markPage() {
        if (!book || !doc.count)
            return;
        let label = body.selectedText.slice(0, 120) || qsTr("Bookmark");
        updateMarks(marks.concat([
            {
                page: page,
                start: body.selectionStart,
                end: body.selectionEnd,
                label: label,
                offset: view.contentY / Math.max(1, view.contentHeight)
            }
        ]));
        body.deselect();
        notify(label);
    }
    function remember() {
        if (book && doc.count) {
            backend.save("page" + book.key, page);
            if (doc.chunks && !restore.running)
                backend.save("anchor" + book.key, view.contentY > body.y ? body.positionAt(1, view.contentY - body.y) : -1);
            backend.save("offset" + book.key, Math.max(0, view.contentY) / Math.max(1, view.contentHeight));
            backend.save("progress" + book.key, Math.round(100 * (page + Math.min(1, (view.contentY + view.height) / Math.max(1, view.contentHeight))) / doc.count) + "%");
        }
        if (track && resumeMs < 0 && player.position > 0) {
            let done = track.kind === 2 && player.duration > 60000 && player.position >= player.duration - 30000;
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
            if (cachedKey === backend.fingerprint(row.key) && cachedDoc.count) {
                doc = cachedDoc;
                restore.restart();
            } else
                backend.run("read", row.key, page);
        } else {
            audioEngine.active = true;
            player.stop();
            track = row;
            playingCover = row.cover || backend.get("art" + row.key, "");
            audioMarks = JSON.parse(backend.get("cue" + row.key, "[]"));
            if (!book)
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
                Action {
                    text: player.playbackRate + "×"
                    onClicked: player.playbackRate = player.playbackRate >= 2 ? 0.75 : player.playbackRate + 0.25
                }
                Action {
                    text: sleepMinutes ? sleepMinutes + " min" : qsTr("Sleep")
                    onClicked: sleepMinutes = sleepMinutes >= 60 ? 0 : sleepMinutes + 15
                }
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
            view.contentY = Math.max(0, Math.min(Math.max(0, view.contentHeight - view.height), target));
            anchorChar = -1;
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
        function onFailed(reason) {
            notify(reason);
            if (book && !doc.count)
                back();
        }
        function onResult(op, src, data) {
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
                page = Math.min(page, data.count - 1);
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
    Dialog {
        id: help
        parent: stage
        width: Math.min(550, stage.width - 32)
        implicitWidth: 550
        anchors.centerIn: parent
        modal: true
        title: qsTr("Keyboard shortcuts")
        contentItem: GridLayout {
            columns: 2
            rowSpacing: 9
            columnSpacing: 22
            Repeater {
                model: ["Ctrl+M", qsTr("Compact reader"), "Ctrl+H", qsTr("Home"), "Ctrl+P", qsTr("Now playing"), "Ctrl+O", qsTr("Add files"), "Ctrl+Shift+O", qsTr("Folder"), "Ctrl+L", qsTr("Sources"), "Ctrl+1 / 2 / 3", qsTr("Books") + " · " + qsTr("Audiobooks") + " · " + qsTr("Podcasts"), "Ctrl+F", qsTr("Search"), "Ctrl+G", qsTr("List") + " / " + qsTr("Grid"), "Ctrl+D", qsTr("Bookmarks and highlights"), "←  →", qsTr("Previous or next page"), "Ctrl+Space", qsTr("Play or pause"), "F11", qsTr("Full screen"), "Ctrl+Q", qsTr("Quit")]
                Caption {
                    required property string modelData
                    required property int index
                    text: modelData
                    color: index % 2 ? theme.foreground : theme.accent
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
    DropArea {
        anchors.fill: parent
        onDropped: drop => {
            for (let url of drop.urls)
                importPath(backend.path(url));
        }
    }
    Dialog {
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
                        offset: Number(backend.get("offset" + r.key, 0))
                    }
                }));
            backend.run("backup", JSON.stringify({
                path: backend.path(selectedFile),
                rows: data
            }), 0);
        }
    }
    Dialog {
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
    Dialog {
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
    Dialog {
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
    Dialog {
        id: annotations
        parent: stage
        modal: true
        anchors.centerIn: parent
        width: Math.min(stage.width - 50, 520)
        height: Math.min(stage.height - 50, 460)
        title: qsTr("Bookmarks and highlights")
        contentItem: ListView {
            model: marks
            clip: true
            delegate: RowLayout {
                required property int index
                required property var modelData
                width: ListView.view.width
                ItemDelegate {
                    Layout.fillWidth: true
                    contentItem: Caption {
                        text: (modelData.page + 1) + "   " + modelData.label
                    }
                    onClicked: {
                        annotations.close();
                        turn(modelData.page - page);
                        restore.fraction = modelData.offset;
                        restore.restart();
                    }
                }
                Action {
                    text: "×"
                    onClicked: updateMarks(marks.filter((v, i) => i !== index))
                }
            }
            Caption {
                anchors.centerIn: parent
                visible: !marks.length
                text: qsTr("Select text and press Ctrl+D")
            }
        }
    }
    Dialog {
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
    readonly property int route: settingsOpen ? 4 : home ? 3 : tab
    component Kicker: Caption {
        font.family: "monospace"
        font.letterSpacing: 1.8
        font.capitalization: Font.AllUppercase
        font.pixelSize: 12
        font.bold: true
        color: lime
        Layout.topMargin: 9
        Layout.fillWidth: true
    }
    component Tile: AbstractButton {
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

    Dialog {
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
    Dialog {
        id: jobs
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
        }
    }
    component Action: Button {
        flat: true
        font.capitalization: Font.MixedCase
        font.pixelSize: 14
        leftPadding: narrow ? 5 : 10
        rightPadding: narrow ? 5 : 10
        implicitWidth: Math.max(narrow ? 34 : 40, contentItem.implicitWidth + leftPadding + rightPadding + 6)
        implicitHeight: 40
        Material.roundedScale: theme.radius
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
            enabled: compact && !book && !nowPlaying.visible && !jobs.visible && !torrentMenu.visible && !link.visible && !help.visible && !choices.visible && !consent.visible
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
            enabled: !!book && !nowPlaying.visible && !finder.visible && !help.visible && !annotations.visible
            onActivated: readingOnly ? chrome() : back()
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
            enabled: !search.activeFocus && !link.visible && !finder.visible
            onActivated: book ? scroll(1) : toggle()
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "F11"
            onActivated: {
                if (compact)
                    present(false);
                else if (win.visibility === Window.FullScreen)
                    win.showNormal();
                else
                    win.showFullScreen();
            }
        }
        Shortcut {
            context: Qt.WindowShortcut
            sequence: "Ctrl+D"
            enabled: !!book
            onActivated: markPage()
        }
        parent: compact ? pocket.contentItem : win.contentItem
        anchors.fill: parent
        focus: true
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
            ColumnLayout {
                visible: !book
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
                        onClicked: {
                            let feeds = new Set(backend.library.filter(x => x.feed).map(x => x.feed));
                            for (let url of feeds)
                                backend.run("feed", url, 0);
                        }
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
                    x: narrow ? 14 : 30
                    y: 10
                    width: dash.width - 2 * x
                    spacing: 10
                    Repeater {
                        model: home ? [0, 1, 2] : []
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
                        visible: home && counts[2] > 0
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
                    }
                    Kicker {
                        visible: home
                        text: qsTr("Your media")
                    }
                    RowLayout {
                        visible: home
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
                        text: qsTr("Sources and tools")
                    }
                    GridLayout {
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
                    Kicker {
                        visible: settingsOpen
                        text: qsTr("Settings")
                    }
                    SwitchDelegate {
                        visible: settingsOpen
                        Layout.fillWidth: true
                        text: qsTr("Follow Omarchy theme")
                        checked: desktopColors
                        onToggled: desktopColors = checked
                    }
                    ItemDelegate {
                        visible: settingsOpen
                        Layout.fillWidth: true
                        text: qsTr("Welcome to Bookiro")
                        onClicked: welcome.open()
                    }
                    Repeater {
                        model: settingsOpen ? [qsTr("Keyboard shortcuts"), qsTr("Skip interval · %1 s").arg(jump), qsTr("Back up library…"), qsTr("Import backup…"), qsTr("Compact reader")] : []
                        ItemDelegate {
                            required property int index
                            required property string modelData
                            Layout.fillWidth: true
                            text: modelData
                            onClicked: {
                                if (index === 0)
                                    help.open();
                                if (index === 1)
                                    jump = jump === 15 ? 30 : jump === 30 ? 10 : 15;
                                if (index === 2)
                                    exportDialog.open();
                                if (index === 3)
                                    files.open();
                                if (index === 4)
                                    present(!compact);
                            }
                        }
                    }
                }
            }
            ColumnLayout {
                visible: !book && !home && !settingsOpen
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.leftMargin: narrow ? 14 : 30
                Layout.rightMargin: narrow ? 14 : 30
                spacing: 6
                RowLayout {
                    TextField {
                        id: search
                        objectName: "search"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        placeholderText: narrow ? qsTr("Search") : qsTr("Search library  ·  Ctrl+F")
                        onAccepted: openItem(items[0])
                    }
                    ComboBox {
                        id: sorter
                        model: [qsTr("Imported"), qsTr("Title"), qsTr("Creator")]
                        Layout.preferredWidth: narrow ? 148 : 178
                        font.pixelSize: 13
                    }
                }
                Action {
                    id: resumeAction
                    property var entry: backend.library.find(r => r.key === last)
                    visible: !!entry && entry.kind === tab && !search.text
                    Layout.fillWidth: true
                    contentItem: Caption {
                        text: resumeAction.entry ? qsTr("Continue   →   %1").arg(resumeAction.entry.title) : ""
                        color: lime
                        font.bold: true
                        verticalAlignment: Text.AlignVCenter
                    }
                    onClicked: openItem(entry)
                }
                GridView {
                    id: shelf
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    cellWidth: grid ? width / Math.max(1, Math.floor(width / 178)) : width
                    cellHeight: grid ? 291 : 104
                    model: items
                    ScrollBar.vertical: ScrollBar {}
                    delegate: Item {
                        required property var modelData
                        property var row: modelData
                        width: shelf.cellWidth
                        height: shelf.cellHeight
                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 4
                            radius: 4
                            color: hit.containsMouse ? Qt.alpha(lime, 0.14) : surface
                            Rectangle {
                                id: cover
                                x: grid ? (parent.width - width) / 2 : 10
                                y: 10
                                width: grid ? 110 : 44
                                height: grid ? 151 : 58
                                color: ["#375b62", "#784635", "#444878", "#615033", "#703f59"][Array.from(row.title).reduce((v, c) => (v * 31 + c.charCodeAt(0)) % 5, 0)]
                                radius: 3
                                Rectangle {
                                    x: 6
                                    width: 1
                                    height: parent.height
                                    color: "#44ffffff"
                                }
                                Caption {
                                    anchors.centerIn: parent
                                    text: grid ? row.title : row.title.slice(0, 1)
                                    width: parent.width - 18
                                    wrapMode: Text.Wrap
                                    maximumLineCount: 4
                                    horizontalAlignment: Text.AlignHCenter
                                    font.family: "serif"
                                    font.pixelSize: grid ? (row.title.length < 16 ? 18 : 15) : 22
                                    color: "#fff0d6"
                                }
                                Rectangle {
                                    visible: grid
                                    width: 18
                                    height: 2
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    y: 19
                                    color: "#ddc198"
                                }
                                Caption {
                                    visible: grid
                                    anchors.bottom: parent.bottom
                                    anchors.bottomMargin: 12
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    text: row.ext
                                    color: "#fff0d6"
                                    font.letterSpacing: 2
                                    font.pixelSize: 10
                                }
                                Image {
                                    anchors.fill: parent
                                    source: {
                                        let tick = revision;
                                        return row.cover || backend.get("art" + row.key, "");
                                    }
                                    sourceSize.width: 240
                                    asynchronous: true
                                    fillMode: Image.PreserveAspectCrop
                                    clip: true
                                }
                            }
                            Column {
                                x: grid ? 12 : 68
                                y: grid ? 173 : 9
                                width: parent.width - x - (grid ? 10 : 40)
                                spacing: 3
                                Caption {
                                    width: parent.width
                                    maximumLineCount: grid ? 3 : 2
                                    wrapMode: Text.Wrap
                                    text: row.title
                                    font.bold: true
                                    font.pixelSize: 15
                                }
                                Caption {
                                    width: parent.width
                                    text: row.author
                                    opacity: 0.65
                                    font.pixelSize: 13
                                }
                                Caption {
                                    width: parent.width
                                    color: lime
                                    font.pixelSize: 12
                                    text: {
                                        let r = revision;
                                        return backend.get("progress" + row.key, row.ext);
                                    }
                                }
                            }
                            MouseArea {
                                id: hit
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                ToolTip.visible: containsMouse && row.title.length > 26
                                ToolTip.delay: 500
                                ToolTip.text: row.title.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
                                onClicked: openItem(row)
                            }
                            Action {
                                anchors.right: parent.right
                                text: "⋮"
                                onClicked: menu.popup()
                                Menu {
                                    id: menu
                                    MenuItem {
                                        text: row.kind === 2 ? qsTr("Download episode") : qsTr("Find cover on Open Library")
                                        onTriggered: backend.run(row.kind === 2 ? "offline" : "cover", JSON.stringify(row), 0)
                                    }
                                    MenuItem {
                                        text: qsTr("Remove from library")
                                        onTriggered: backend.remove(row.key)
                                    }
                                }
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
                Label {
                    visible: !readingOnly && narrow
                    Layout.fillWidth: true
                    Layout.leftMargin: 14
                    Layout.rightMargin: 14
                    Layout.topMargin: 8
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                    text: book ? book.title : ""
                    font.bold: true
                }
                RowLayout {
                    visible: !readingOnly
                    Layout.fillWidth: true
                    Action {
                        text: narrow ? "←" : qsTr("← Library")
                        onClicked: back()
                    }
                    Caption {
                        Layout.fillWidth: true
                        text: !narrow && book ? book.title : ""
                        font.bold: true
                    }
                    Action {
                        text: compact ? "⤢" : "▣"
                        onClicked: present(!compact)
                    }
                    Action {
                        text: doc.image ? "−" : "A−"
                        onClicked: changeType(-2)
                    }
                    Action {
                        text: doc.image ? "+" : "A+"
                        onClicked: changeType(2)
                    }
                    Action {
                        visible: !doc.image
                        text: "Aa"
                        onClicked: {
                            preserveLine();
                            typeface = (typeface + 1) % 3;
                        }
                    }
                    Action {
                        visible: !doc.image
                        text: "↕"
                        onClicked: {
                            preserveLine();
                            leading = leading > 1.6 ? 1.2 : leading + 0.25;
                        }
                    }
                    Action {
                        text: "◐"
                        onClicked: paper = (paper + 1) % 4
                    }
                    Action {
                        text: body.selectedText.length ? "✎" : "☆"
                        onClicked: markPage()
                    }
                    Action {
                        text: "★ " + marks.length
                        onClicked: annotations.open()
                    }
                }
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
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    color: [theme.background, "#f6ead0", "#fafafa", "#181a1e"][paper]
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
                            color: [theme.foreground, "#392e20", "#222222", "#e4e4e4"][paper]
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
                RowLayout {
                    visible: !readingOnly
                    Layout.alignment: Qt.AlignHCenter
                    Action {
                        text: "←"
                        onClicked: scroll(-1)
                    }
                    Action {
                        onClicked: finder.open()
                        text: (page + 1) + "   /   " + (doc.count || "…") + (doc.chunks && view.contentHeight > view.height ? "    ·    " + Math.round(100 * view.contentY / Math.max(1, view.contentHeight - view.height)) + "%" : "")
                    }
                    Action {
                        text: "→"
                        onClicked: scroll(1)
                    }
                }
            }
            RowLayout {
                Action {
                    visible: !transfer
                    text: qsTr("Remove from queue")
                    onClicked: forgetTransfer()
                }
                visible: pending.length > 0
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
                implicitHeight: 112
                color: surface
                ColumnLayout {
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
                        Action {
                            text: player.playbackRate + "×"
                            onClicked: player.playbackRate = player.playbackRate >= 2 ? 0.75 : player.playbackRate + 0.25
                        }
                        Action {
                            text: sleepMinutes ? sleepMinutes + " min" : qsTr("Sleep")
                            onClicked: sleepMinutes = sleepMinutes >= 60 ? 0 : sleepMinutes + 15
                        }
                        Action {
                            text: "×"
                            onClicked: {
                                remember();
                                player.stop();
                                track = null;
                                sleepMinutes = 0;
                                revision++;
                            }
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
                visible: !book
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
            Caption {
                visible: !!message
                Layout.fillWidth: true
                Layout.margins: 10
                text: message
                color: lime
            }
        }
    }
}
