import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Servers and the folders on them. One page at a time: the servers, one to add, or a folder.
Item {
    id: hall
    property var app
    property var desk
    // Called with an address when a folder is wanted for something else than its books.
    property var choosing: null
    signal closeRequested
    property string view: desk.servers.length ? "servers" : "form"
    property var server: null
    property string url: ""
    property var entries: []
    property int other: 0
    property bool busy: false
    property string trouble: ""
    property var question: null
    property var picked: ({})
    property int turn: 0
    property bool newest: false
    property var nearby: []
    property bool searching: false
    // The size of a folder someone wants to follow, once it is known.
    property var survey: null
    readonly property int chosen: Object.keys(picked).length
    readonly property bool followed: !!server && !!desk.find(server.id)?.follow.includes(url)
    // A folder further up that is followed takes this one with it.
    readonly property bool covered: !!server && !!desk.find(server.id)?.follow.some(other => other !== url && url.startsWith(other))
    readonly property var trail: {
        const parts = url.split("/").slice(3, -1), root = desk.rootOf(url);
        const steps = [{ name: server ? server.name : "", url: root }];
        for (let i = 0; i < parts.length; ++i)
            steps.push({ name: parts[i] === "~" ? qsTr("Home folder") : nameOf(parts[i]), url: root + parts.slice(0, i + 1).join("/") + "/" });
        return steps;
    }
    readonly property var shown: {
        const words = filter.text.trim().toLowerCase();
        const rows = entries.filter(row => !words || row.name.toLowerCase().includes(words));
        return newest ? rows.slice().sort((a, b) => b.time - a.time) : rows;
    }
    readonly property var books: entries.filter(row => !row.folder)
    readonly property var missing: books.filter(row => !["here", "wait", "run"].includes(stateOf(row)))
    // When this list was made. What was fetched later is known by the desk.
    property double listed: 0
    property int surveyJob: 0
    // here, changed, look, wait, run, fail or nothing
    function stateOf(row) {
        const mark = desk.markOf(row.url);
        if (!mark || mark.state === "done")
            return mark && mark.at > listed ? "here" : row.state || "";
        return mark.state;
    }
    function aboutOf(row) {
        const mark = desk.markOf(row.url), state = stateOf(row);
        const much = row.folder ? (mark?.count ? qsTr("%1 of %2").arg(mark.done).arg(mark.count) : "") : size(row.size);
        if (state === "run")
            return [mark.share > 0 ? qsTr("Downloading, %1 %").arg(Math.floor(mark.share * 100)) : qsTr("Downloading…"), much];
        if (state === "wait")
            return [desk.paused ? qsTr("Paused") : desk.resting ? qsTr("The server doesn't answer. Trying again soon") : qsTr("Waiting"), much];
        if (state === "look")
            return [qsTr("Looking through the folder…  %1").arg("").trim()];
        if (state === "fail")
            return [mark.why || qsTr("The download failed")];
        return [much, row.time ? new Date(row.time).toLocaleDateString(Qt.locale(), Locale.ShortFormat) : "", state === "here" ? qsTr("In the library") : state === "changed" ? qsTr("Newer on the server") : ""];
    }
    function nameOf(part) {
        try {
            return decodeURIComponent(part);
        } catch (error) {
            return unescape(part);
        }
    }
    function size(bytes) {
        return bytes < 0 ? "" : Qt.locale().formattedDataSize(bytes, 1, Locale.DataSizeTraditionalFormat);
    }
    onViewChanged: Qt.callLater(settle)
    Component.onCompleted: {
        search();
        Qt.callLater(settle);
    }
    // Someone who began to type while the sheet came in is left alone.
    function arrived() {
        if (![address, user, secret, name, filter, list, shelf].some(item => item.activeFocus))
            settle();
    }
    function settle() {
        if (view === "form")
            address.forceActiveFocus();
        else if (view === "folder")
            list.forceActiveFocus();
        else
            shelf.forceActiveFocus();
    }
    function search() {
        searching = true;
        backend.run("services", "lan", 0);
    }
    function heard(found) {
        searching = false;
        nearby = found;
    }
    function start(address_) {
        server = null;
        question = null;
        trouble = "";
        address.text = address_ || "";
        user.clear();
        secret.clear();
        view = "form";
    }
    function enter(known, where) {
        server = known;
        entries = [];
        browse(where || known.at || known.url);
    }
    function browse(where) {
        const mine = ++turn;
        // Its own lines go, but the way there stays in sight.
        busy = true;
        trouble = "";
        question = null;
        survey = null;
        if (where && server.id) {
            if (where !== url)
                entries = [];
            url = where;
            view = "folder";
        }
        picked = {};
        filter.clear();
        desk.run("browse", server, { url: where || "", remember: !!server.remember }, data => {
            if (mine !== turn)
                return;
            busy = false;
            if (data.ask) {
                question = data;
                server = Object.assign({}, server, { url: data.server.url, pin: data.server.pin });
                if (data.ask === "login") {
                    trouble = data.detail ? qsTr("The username or password is wrong") : "";
                    if (view === "folder") {
                        address.text = server.url;
                        user.text = server.user;
                    }
                    secret.clear();
                    view = "form";
                    (user.text ? secret : user).forceActiveFocus();
                }
            } else if (data.trouble) {
                if (!server.id && !server.user && desk.isFile(server.url)) {
                    // The folder is closed, but the book may not be.
                    desk.grabLink(server.url);
                    closeRequested();
                    return;
                }
                trouble = app.reason(data.trouble);
            } else if (data.entries) {
                const first = !server.id;
                const known = Object.assign({ id: String(Date.now()), name: name.text.trim() || data.server.host, follow: [] }, desk.find(server.id) || {}, data.server, { at: data.url, near: data.near });
                if (server.secret && !data.remembered)
                    desk.secrets[known.id] = server.secret;
                if (first && desk.holding(data.url)?.user === known.user) {
                    // Added before. It is the same server.
                    const old = desk.holding(data.url);
                    known.id = old.id;
                    known.name = name.text.trim() || old.name;
                    known.follow = old.follow;
                    if (server.secret && !data.remembered)
                        desk.secrets[old.id] = server.secret;
                }
                desk.put(known);
                server = known;
                url = data.url;
                other = data.other;
                listed = Date.now();
                entries = data.entries;
                view = "folder";
                secret.clear();
                list.currentIndex = Math.max(0, data.picked ? data.entries.findIndex(row => row.name === data.picked) : came ? data.entries.findIndex(row => row.url === came) : 0);
                list.positionViewAtIndex(list.currentIndex, ListView.Contain);
                came = "";
            }
        });
    }
    // The folder that was left, to stand on it again one step up.
    property string came: ""
    function up() {
        if (view !== "folder" || trail.length < 2) {
            leave();
            return;
        }
        came = url;
        browse(trail[trail.length - 2].url);
    }
    function leave() {
        ++turn;
        busy = false;
        question = null;
        trouble = "";
        if (view === "servers" || !desk.servers.length)
            closeRequested();
        else
            view = "servers";
    }
    function connectNow() {
        const typed = address.text.trim();
        if (!typed)
            return;
        // The same server with another password keeps its place in the list.
        const old = server || {};
        server = Object.assign({}, old, { pin: old.url && typed.startsWith(desk.rootOf(old.url)) ? old.pin : "", url: typed, user: user.text.trim(), secret: secret.text, remember: remember.checked, mode: "", accept: "", plainlist: false });
        browse("");
    }
    function answer(yes) {
        const about = question;
        question = null;
        if (!yes) {
            leave();
            return;
        }
        server = Object.assign({}, server, { url: about.server.url, pin: about.server.pin, accept: about.ask === "key" ? about.detail : about.ask });
        browse(server.id ? url : "");
    }
    function toggle(row) {
        const now = Object.assign({}, picked);
        if (now[row.url])
            delete now[row.url];
        else
            now[row.url] = row;
        picked = now;
    }
    function use(row) {
        if (!row)
            return;
        if (row.folder)
            browse(row.url);
        else if (stateOf(row) === "here") {
            const key = desk.markOf(row.url)?.key || row.key;
            const book = backend.library.find(other => other.key === key);
            if (book) {
                closeRequested();
                app.openItem(book);
            } else
                desk.grab(server, [row]);
        } else
            // What is on its way already stays where it is.
            desk.grab(server, [row]);
    }
    function tellSize() {
        survey = {};
        const mine = turn;
        surveyJob = desk.run("survey", server, { url: url }, data => {
            if (mine !== turn || !survey)
                return;
            if (data.trouble || data.ask) {
                survey = null;
                trouble = app.reason(data.trouble || "HTTP Error 401: ");
            } else
                survey = data;
        });
    }
    function follow(all) {
        const where = url;
        survey = null;
        desk.follow(server, where, all, why => {
            trouble = why;
            if (!why && !all)
                app.notify(qsTr("New books in this folder will come by themselves"));
        });
    }
    Keys.onEscapePressed: event => {
        if (chosen)
            picked = {};
        else if (filter.text)
            filter.clear();
        else if (view === "form" && desk.servers.length || view === "folder")
            view === "folder" ? up() : leave();
        else
            event.accepted = false;
    }

    component Words: Label {
        textFormat: Text.PlainText
        elide: Text.ElideRight
        color: hall.app.ink
    }
    component Note: Words {
        color: hall.app.faint
        font.pixelSize: 13
        wrapMode: Text.Wrap
        elide: Text.ElideNone
    }
    component Mark: Text {
        font.family: hall.app.icons
        font.pixelSize: 22
        color: hall.app.faint
        textFormat: Text.PlainText
        horizontalAlignment: Text.AlignHCenter
    }
    component Press: AbstractButton {
        id: press
        property string glyph: ""
        property string tip: ""
        property bool strong: false
        implicitHeight: 44
        implicitWidth: Math.max(44, inside.implicitWidth + (text ? 30 : 20))
        hoverEnabled: true
        opacity: enabled ? 1 : 0.4
        Accessible.name: tip || text
        ToolTip.visible: !!tip && visible && hovered && !hall.app.touched
        ToolTip.delay: 500
        ToolTip.text: tip
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        background: Rectangle {
            radius: 8
            color: press.strong ? (press.hovered ? Qt.lighter(hall.app.lime, 1.12) : hall.app.lime) : press.hovered || press.down ? Qt.alpha(hall.app.ink, 0.08) : "transparent"
            border.width: press.visualFocus ? 2 : 0
            border.color: press.strong ? hall.app.ink : hall.app.lime
        }
        contentItem: Item {
            implicitWidth: inside.implicitWidth
            Row {
                id: inside
                anchors.centerIn: parent
                spacing: 8
                Mark {
                    visible: !!press.glyph
                    anchors.verticalCenter: parent.verticalCenter
                    text: press.glyph
                    font.pixelSize: 19
                    color: press.strong ? hall.app.limeInk : hall.app.ink
                }
                Words {
                    visible: !!press.text
                    anchors.verticalCenter: parent.verticalCenter
                    text: press.text
                    font.pixelSize: 14
                    font.bold: press.strong
                    color: press.strong ? hall.app.limeInk : hall.app.ink
                }
            }
        }
    }
    component Line: AbstractButton {
        id: row
        property string glyph: ""
        property string about: ""
        property bool alert: false
        default property alias more: tail.data
        signal asked(point place)
        TapHandler {
            acceptedButtons: Qt.RightButton
            // A finger has no buttons, and would always ask.
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
            onTapped: eventPoint => row.asked(eventPoint.position)
        }
        implicitHeight: 60
        hoverEnabled: true
        // The list has the keyboard, also after a click.
        focusPolicy: Qt.NoFocus
        Accessible.name: text + (about ? ", " + about : "")
        readonly property bool current: ListView.isCurrentItem && ListView.view.activeFocus
        background: Rectangle {
            radius: 8
            color: row.hovered || row.down ? Qt.alpha(hall.app.lime, 0.08) : "transparent"
            border.width: row.current || row.visualFocus ? 2 : 0
            border.color: hall.app.lime
        }
        contentItem: RowLayout {
            spacing: 12
            Mark {
                Layout.leftMargin: 8
                Layout.preferredWidth: 28
                text: row.glyph
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                Words {
                    Layout.fillWidth: true
                    text: row.text
                    font.pixelSize: 15
                    elide: Text.ElideMiddle
                }
                Words {
                    visible: !!text
                    Layout.fillWidth: true
                    text: row.about
                    font.pixelSize: 13
                    color: row.alert ? hall.app.lime : hall.app.faint
                }
            }
            RowLayout {
                id: tail
                Layout.rightMargin: 4
                spacing: 0
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 10
        // Where one is, and the way back.
        RowLayout {
            Layout.fillWidth: true
            spacing: 4
            Press {
                objectName: "serverBack"
                visible: hall.view === "folder" || hall.view === "form" && hall.desk.servers.length > 0
                glyph: hall.mirrored ? "\u{F0054}" : "\u{F004D}"
                tip: qsTr("Back")
                onClicked: hall.up()
            }
            Words {
                visible: hall.view !== "folder"
                Layout.fillWidth: true
                Layout.leftMargin: 8
                text: hall.view === "form" ? qsTr("Add a server") : qsTr("Servers")
                font.pixelSize: 22
            }
            ListView {
                id: crumbs
                visible: hall.view === "folder"
                Layout.fillWidth: true
                Layout.preferredHeight: 44
                orientation: ListView.Horizontal
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: hall.trail
                onCountChanged: Qt.callLater(positionViewAtEnd)
                delegate: Press {
                    required property var modelData
                    required property int index
                    text: (index ? "›  " : "") + modelData.name
                    enabled: index < crumbs.count - 1
                    opacity: 1
                    onClicked: hall.browse(modelData.url)
                }
            }
            Press {
                visible: hall.view === "folder"
                enabled: !hall.busy
                glyph: "\u{F0450}"
                tip: qsTr("Refresh")
                onClicked: hall.browse(hall.url)
            }
            Press {
                objectName: "serversClose"
                glyph: "\u{F0156}"
                tip: qsTr("Close")
                onClicked: hall.closeRequested()
            }
        }

        // The servers.
        ListView {
            id: shelf
            objectName: "serverList"
            visible: hall.view === "servers"
            Layout.fillWidth: true
            // The rest of the page follows right below, however few they are.
            Layout.preferredHeight: Math.min(contentHeight, hall.height * 0.55)
            clip: true
            spacing: 2
            activeFocusOnTab: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            model: hall.desk.servers
            Keys.onReturnPressed: if (currentItem) currentItem.click()
            Keys.onEnterPressed: if (currentItem) currentItem.click()
            Keys.onRightPressed: if (currentItem) currentItem.choices()
            Keys.onMenuPressed: if (currentItem) currentItem.choices()
            delegate: Line {
                id: known
                required property var modelData
                required property int index
                width: ListView.view.width
                glyph: "\u{F048B}"
                text: modelData.name
                alert: !!modelData.trouble
                about: modelData.trouble || [modelData.url.split(":")[0].toUpperCase(), modelData.user, modelData.follow.length ? qsTr("%n folders followed", "", modelData.follow.length) : ""].filter(Boolean).join("  ·  ")
                onClicked: {
                    shelf.currentIndex = index;
                    hall.enter(modelData, "");
                }
                onAsked: choices()
                function choices() {
                    const menu = serverMenu.createObject(dots, { server: known.modelData });
                    menu.closed.connect(() => menu.destroy());
                    menu.popup(dots, 0, dots.height);
                }
                Press {
                    id: dots
                    focusPolicy: Qt.NoFocus
                    glyph: "\u{F01D9}"
                    tip: qsTr("More")
                    onClicked: known.choices()
                }
            }
        }
        Press {
            objectName: "addServer"
            visible: hall.view === "servers"
            glyph: "\u{F0415}"
            text: qsTr("Add a server")
            onClicked: hall.start("")
        }
        Press {
            visible: hall.view === "servers" && hall.desk.follows
            enabled: !hall.desk.looking
            glyph: "\u{F04E6}"
            text: hall.desk.looking ? qsTr("Looking for new books…") : qsTr("Look for new books now")
            onClicked: hall.desk.look(true)
        }
        Flickable {
            visible: hall.view === "servers"
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: beside.height
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            Around {
                id: beside
                width: parent.width
            }
        }

        // One to add.
        Flickable {
            visible: hall.view === "form"
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: form.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            ColumnLayout {
                id: form
                width: parent.width - 16
                x: 8
                spacing: 12
                TextField {
                    id: address
                    objectName: "serverAddress"
                    Layout.fillWidth: true
                    Layout.topMargin: 8
                    placeholderText: qsTr("Address, such as nas.local or ftp://192.168.1.10")
                    inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoAutoUppercase
                    onAccepted: hall.connectNow()
                }
                GridLayout {
                    Layout.fillWidth: true
                    columns: width > 440 ? 2 : 1
                    columnSpacing: 12
                    rowSpacing: 12
                    TextField {
                        id: user
                        objectName: "serverUser"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        placeholderText: qsTr("Username (optional)")
                        inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                        onAccepted: hall.connectNow()
                    }
                    TextField {
                        id: secret
                        objectName: "serverSecret"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        echoMode: TextInput.Password
                        placeholderText: qsTr("Password")
                        onAccepted: hall.connectNow()
                    }
                }
                Note {
                    objectName: "serverRefused"
                    visible: !!text
                    Layout.fillWidth: true
                    text: hall.trouble
                    color: hall.app.lime
                    font.pixelSize: 14
                }
                TextField {
                    id: name
                    Layout.fillWidth: true
                    visible: !hall.server?.id
                    placeholderText: qsTr("What to call it (optional)")
                    onAccepted: hall.connectNow()
                }
                CheckBox {
                    id: remember
                    checked: true
                    text: qsTr("Keep the password in the keyring")
                }
                Note {
                    Layout.fillWidth: true
                    text: qsTr("FTP, FTPS, SFTP, SMB (Windows and NAS shares), WebDAV and folders on a web page. Without ftp:// or the like in front, Bookiro finds out which.")
                }
                Press {
                    objectName: "serverConnect"
                    strong: true
                    enabled: !hall.busy && !!address.text.trim()
                    text: hall.busy ? qsTr("Connecting…") : qsTr("Connect")
                    onClicked: hall.connectNow()
                }
                Around { Layout.fillWidth: true }
            }
        }

        // A folder.
        RowLayout {
            visible: hall.view === "folder" && !hall.question
            Layout.fillWidth: true
            spacing: 6
            TextField {
                id: filter
                objectName: "serverFilter"
                Layout.fillWidth: true
                implicitHeight: 44
                placeholderText: qsTr("Search in this folder")
                Keys.onDownPressed: list.forceActiveFocus()
            }
            Press {
                glyph: hall.newest ? "\u{F0150}" : "\u{F05BD}"
                text: hall.width < 480 ? "" : hall.newest ? qsTr("Newest first") : qsTr("By name")
                tip: qsTr("Change the order")
                onClicked: hall.newest = !hall.newest
            }
        }
        ListView {
            id: list
            objectName: "serverFolder"
            visible: hall.view === "folder" && !hall.question
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: 2
            activeFocusOnTab: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            model: hall.shown
            Keys.onReturnPressed: hall.use(hall.shown[currentIndex])
            Keys.onEnterPressed: hall.use(hall.shown[currentIndex])
            Keys.onRightPressed: if (hall.shown[currentIndex]?.folder) hall.use(hall.shown[currentIndex])
            Keys.onLeftPressed: hall.up()
            Keys.onPressed: event => {
                if (event.key === Qt.Key_Backspace) {
                    hall.up();
                    event.accepted = true;
                } else if (event.key === Qt.Key_A && event.modifiers & Qt.ControlModifier) {
                    const all = {};
                    for (const row of hall.shown)
                        all[row.url] = row;
                    hall.picked = all;
                    event.accepted = true;
                } else if (event.text > " " && event.text !== "\x7f" && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier))) {
                    // Typing searches.
                    filter.forceActiveFocus();
                    filter.insert(filter.length, event.text);
                    event.accepted = true;
                }
            }
            delegate: Line {
                id: thing
                required property var modelData
                required property int index
                readonly property bool sound: !modelData.folder && ["mp3", "m4b", "m4a", "aac", "opus", "flac", "ogg", "wav"].includes(modelData.name.split(".").pop().toLowerCase())
                readonly property string stage: hall.stateOf(modelData)
                readonly property bool coming: ["look", "wait", "run"].includes(stage)
                alert: stage === "fail" || stage === "run"
                width: ListView.view.width - 10
                glyph: modelData.folder ? "\u{F024B}" : hall.app.glyphs[sound ? 1 : 0]
                text: modelData.name
                about: hall.aboutOf(modelData).filter(Boolean).join("  ·  ")
                onClicked: {
                    list.currentIndex = index;
                    list.forceActiveFocus();
                    hall.chosen ? hall.toggle(modelData) : hall.use(modelData);
                }
                onPressAndHold: hall.toggle(modelData)
                // The current row gets the keys first, and as a button it would open.
                Keys.onSpacePressed: hall.toggle(modelData)
                Keys.onMenuPressed: choices(Qt.point(60, height / 2))
                onAsked: place => choices(place)
                Keys.onDeletePressed: if (coming) hall.desk.dropFile(modelData.url)
                function choices(place) {
                    list.currentIndex = index;
                    const menu = rowMenu.createObject(thing, { row: modelData, stage: stage });
                    menu.closed.connect(() => menu.destroy());
                    menu.popup(thing, place.x, place.y);
                }
                Rectangle {
                    parent: thing.background
                    visible: thing.stage === "run"
                    anchors { left: parent.left; right: parent.right; bottom: parent.bottom; leftMargin: 48; rightMargin: 8 }
                    height: 3
                    radius: 1.5
                    color: hall.app.line
                    Rectangle {
                        height: 3
                        radius: 1.5
                        color: hall.app.lime
                        width: parent.width * (hall.desk.markOf(thing.modelData.url)?.share || 0)
                    }
                }
                // Enter and Space on the row do the same as these.
                Press {
                    focusPolicy: Qt.NoFocus
                    objectName: "serverRowGet"
                    visible: thing.coming || !hall.choosing && !hall.chosen
                    readonly property bool here: thing.stage === "here"
                    glyph: thing.coming ? "\u{F0156}" : here ? "\u{F012C}" : thing.stage === "fail" ? "\u{F0450}" : "\u{F01DA}"
                    tip: thing.coming ? qsTr("Cancel the download") : here ? qsTr("Open") : thing.stage === "fail" ? qsTr("Try again") : thing.modelData.folder ? qsTr("Get all in this folder") : qsTr("Get")
                    onClicked: thing.coming ? hall.desk.dropFile(thing.modelData.url) : here ? hall.use(thing.modelData) : hall.desk.grab(hall.server, [thing.modelData])
                }
                CheckBox {
                    implicitWidth: 44
                    focusPolicy: Qt.NoFocus
                    visible: !hall.choosing && !hall.app.narrow || hall.chosen > 0
                    checked: !!hall.picked[thing.modelData.url]
                    Accessible.name: qsTr("Select %1").arg(thing.modelData.name)
                    onClicked: {
                        hall.toggle(thing.modelData);
                        checked = Qt.binding(() => !!hall.picked[thing.modelData.url]);
                    }
                }
            }
            BusyIndicator {
                anchors.centerIn: parent
                visible: hall.busy && !hall.entries.length
                running: visible
            }
            Note {
                visible: !hall.busy && !hall.shown.length && !hall.trouble
                anchors.centerIn: parent
                width: parent.width - 60
                horizontalAlignment: Text.AlignHCenter
                text: filter.text ? qsTr("No matches") : hall.other ? qsTr("Nothing here that Bookiro can open") : qsTr("This folder is empty")
            }
        }

        // Something only the reader can decide.
        ColumnLayout {
            visible: !!hall.question && hall.question.ask !== "login"
            Layout.fillWidth: true
            Layout.margins: 8
            spacing: 14
            Words {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pixelSize: 18
                text: hall.question?.ask === "key" ? qsTr("Is this your server?") : hall.question?.ask === "plain" ? qsTr("The password would be sent unprotected") : qsTr("The certificate of this server can't be verified")
            }
            Note {
                Layout.fillWidth: true
                font.pixelSize: 14
                text: hall.question?.ask === "key" ? qsTr("Bookiro has not met it before. Its key is shown below. From now on, only a server with this key is let in.")
                    : hall.question?.ask === "plain" ? qsTr("This server is on the internet and has no encryption, so others on the way could read your password. Use SFTP or FTPS if it offers that.")
                    : qsTr("That is usual for a server at home that made its own. On other networks, someone could be posing as your server.")
            }
            Words {
                visible: hall.question?.ask === "key"
                Layout.fillWidth: true
                text: "SHA256:" + (hall.question?.detail || "").replace(/=+$/, "")
                font.family: "monospace"
                font.pixelSize: 13
                wrapMode: Text.WrapAnywhere
                elide: Text.ElideNone
            }
            RowLayout {
                spacing: 8
                Press {
                    objectName: "serverTrust"
                    strong: true
                    text: qsTr("Connect anyway")
                    onClicked: hall.answer(true)
                }
                Press {
                    text: qsTr("Cancel")
                    onClicked: hall.answer(false)
                }
            }
            Item { Layout.fillHeight: true }
        }

        Note {
            objectName: "serverTrouble"
            visible: !!text && hall.view !== "form"
            Layout.fillWidth: true
            Layout.leftMargin: 8
            text: hall.trouble
            color: hall.app.lime
            font.pixelSize: 14
        }

        // How much a folder holds, before it is followed.
        ColumnLayout {
            visible: hall.view === "folder" && !!hall.survey
            Layout.fillWidth: true
            Layout.leftMargin: 8
            spacing: 6
            Words {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pixelSize: 15
                text: hall.survey?.surveyed === undefined ? qsTr("Looking through the folder…  %1").arg(hall.survey?.searching || "")
                    : qsTr("%n books and audio files here", "", hall.survey.surveyed) + (hall.survey.size > 0 ? "  ·  " + hall.size(hall.survey.size) : "")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Press {
                    objectName: "followNew"
                    visible: hall.survey?.surveyed !== undefined
                    strong: true
                    text: qsTr("Only what comes from now on")
                    onClicked: hall.follow(false)
                }
                Press {
                    objectName: "followAll"
                    visible: hall.survey?.surveyed > 0
                    text: qsTr("Get all of it too")
                    onClicked: hall.follow(true)
                }
                Press {
                    text: qsTr("Cancel")
                    onClicked: {
                        backend.stop("survey", String(hall.surveyJob));
                        hall.survey = null;
                    }
                }
            }
        }

        // All that is on its way, also from elsewhere.
        RowLayout {
            visible: !hall.desk.idle || hall.desk.broken > 0
            Layout.fillWidth: true
            spacing: 4
            AbstractButton {
                id: sums
                objectName: "serverDownloads"
                Layout.fillWidth: true
                implicitHeight: 48
                hoverEnabled: true
                Accessible.name: qsTr("Downloads") + ", " + hall.app.downloadWords
                Keys.onReturnPressed: click()
                Keys.onEnterPressed: click()
                onClicked: hall.app.showDownloads()
                background: Rectangle {
                    radius: 8
                    color: Qt.alpha(hall.app.lime, sums.hovered ? 0.16 : 0.09)
                    border.width: sums.visualFocus ? 2 : 0
                    border.color: hall.app.lime
                }
                contentItem: RowLayout {
                    spacing: 10
                    Mark {
                        Layout.leftMargin: 10
                        text: hall.desk.idle ? "\u{F0026}" : "\u{F01DA}"
                        font.pixelSize: 19
                        color: hall.app.lime
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 5
                        Words {
                            Layout.fillWidth: true
                            font.pixelSize: 13
                            text: hall.desk.idle ? qsTr("%n downloads failed", "", hall.desk.broken) : hall.app.downloadWords
                        }
                        Rectangle {
                            visible: !hall.desk.idle
                            Layout.fillWidth: true
                            implicitHeight: 3
                            radius: 1.5
                            color: hall.app.line
                            Rectangle {
                                height: 3
                                radius: 1.5
                                color: hall.app.lime
                                width: parent.width * hall.desk.share
                            }
                        }
                    }
                    Words {
                        Layout.rightMargin: 10
                        text: hall.width < 420 ? "›" : qsTr("Show") + "  ›"
                        font.pixelSize: 13
                    }
                }
            }
            Press {
                objectName: "serverPause"
                visible: !hall.desk.idle
                glyph: hall.desk.paused ? "\u{F040A}" : "\u{F03E4}"
                tip: hall.desk.paused ? qsTr("Resume the downloads") : qsTr("Pause the downloads")
                onClicked: hall.desk.paused ? hall.desk.resume() : hall.desk.pause()
            }
        }

        // What can be done here.
        Flow {
            visible: hall.view === "folder" && !hall.question && !hall.survey && !hall.busy && hall.server?.id !== undefined
            Layout.fillWidth: true
            spacing: 6
            Press {
                visible: !!hall.choosing
                strong: true
                text: qsTr("Use this folder")
                onClicked: {
                    hall.choosing(hall.url);
                    hall.closeRequested();
                }
            }
            Press {
                objectName: "serverGet"
                visible: !hall.choosing && (hall.chosen > 0 || hall.missing.length > 0)
                strong: true
                glyph: "\u{F01DA}"
                text: hall.chosen ? qsTr("Get %n selected", "", hall.chosen) : qsTr("Get %n here", "", hall.missing.length)
                onClicked: {
                    if (hall.chosen)
                        hall.desk.grab(hall.server, Object.values(hall.picked));
                    else
                        hall.desk.grab(hall.server, hall.missing, hall.trail[hall.trail.length - 1].name);
                    hall.picked = {};
                }
            }
            Press {
                visible: hall.chosen > 0
                text: qsTr("Clear")
                onClicked: hall.picked = {}
            }
            Press {
                objectName: "serverFollow"
                visible: !hall.choosing && !hall.chosen && !hall.covered && hall.trail.length > (hall.url.startsWith("smb") ? 1 : 0)
                glyph: hall.followed ? "\u{F012C}" : "\u{F04E6}"
                text: hall.followed ? qsTr("Following this folder") : qsTr("Follow this folder")
                tip: hall.followed ? qsTr("Stop following it. What you have stays") : qsTr("New books here come by themselves")
                onClicked: hall.followed ? hall.desk.unfollow(hall.server, hall.url) : hall.tellSize()
            }
            Note {
                visible: hall.covered && !hall.choosing && !hall.chosen
                height: 44
                verticalAlignment: Text.AlignVCenter
                text: qsTr("Followed with the folder it is in")
            }
        }
    }

    // What else is at home. A click fills in the address.
    component Around: Column {
        spacing: 2
        topPadding: 10
        Words {
            visible: hall.nearby.length > 0 || hall.searching
            leftPadding: 8
            bottomPadding: 4
            text: hall.searching && !hall.nearby.length ? qsTr("Looking for servers on your network…") : qsTr("On your network")
            font.pixelSize: 13
            color: hall.app.faint
        }
        Repeater {
            model: hall.nearby
            Line {
                required property var modelData
                width: parent.width
                focusPolicy: Qt.StrongFocus
                glyph: modelData.books ? hall.app.glyphs[0] : "\u{F06F3}"
                text: modelData.title
                about: modelData.books ? "Calibre · OPDS" : modelData.link
                Keys.onReturnPressed: click()
                onClicked: {
                    if (modelData.books) {
                        hall.closeRequested();
                        hall.app.openCatalog(modelData.link + "opds");
                        return;
                    }
                    const known = hall.desk.holding(modelData.link);
                    if (known)
                        hall.enter(known, "");
                    else {
                        hall.start(modelData.link);
                        user.forceActiveFocus();
                    }
                }
            }
        }
    }
    Component {
        id: rowMenu
        Menu {
            id: rowChoices
            objectName: "serverRowMenu"
            property var row
            property string stage
            readonly property bool coming: ["look", "wait", "run"].includes(stage)
            background: Rectangle {
                implicitWidth: 260
                color: hall.app.color
                border.color: hall.app.line
                radius: 8
            }
            component Offer: MenuItem {
                height: visible ? implicitHeight : 0
                Keys.onReturnPressed: click()
                Keys.onEnterPressed: click()
            }
            Offer {
                visible: rowChoices.row.folder || rowChoices.stage === "here"
                text: qsTr("Open")
                onTriggered: hall.use(rowChoices.row)
            }
            Offer {
                visible: !rowChoices.coming && rowChoices.stage !== "here" && !hall.choosing
                text: rowChoices.stage === "fail" ? qsTr("Try again") : rowChoices.row.folder ? qsTr("Get all in this folder") : qsTr("Get")
                onTriggered: hall.desk.grab(hall.server, [rowChoices.row])
            }
            Offer {
                visible: rowChoices.stage === "wait"
                text: qsTr("Get this first")
                onTriggered: hall.desk.hurry(hall.desk.markOf(rowChoices.row.url)?.number)
            }
            Offer {
                visible: rowChoices.coming
                text: qsTr("Cancel the download")
                onTriggered: hall.desk.dropFile(rowChoices.row.url)
            }
            Offer {
                visible: !hall.choosing
                text: hall.picked[rowChoices.row.url] ? qsTr("Don't select") : qsTr("Select")
                onTriggered: hall.toggle(rowChoices.row)
            }
        }
    }
    Component {
        id: serverMenu
        Menu {
            property var server
            background: Rectangle {
                implicitWidth: 260
                color: hall.app.color
                border.color: hall.app.line
                radius: 8
            }
            MenuItem {
                text: qsTr("Change address or password")
                onTriggered: {
                    hall.start(server.url);
                    hall.server = server;
                    user.text = server.user;
                }
            }
            MenuItem {
                visible: server.follow.length > 0
                height: visible ? implicitHeight : 0
                text: qsTr("Stop following its folders")
                onTriggered: hall.desk.put(Object.assign({}, server, { follow: [], trouble: "" }))
            }
            MenuItem {
                text: qsTr("Remove this server")
                onTriggered: {
                    hall.desk.forget(server);
                    hall.app.notify(qsTr("Removed. What you fetched stays in the library"));
                    if (!hall.desk.servers.length)
                        hall.start("");
                }
            }
        }
    }
}
