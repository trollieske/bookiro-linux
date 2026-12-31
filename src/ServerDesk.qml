import QtQuick

// The servers someone has added, and what is under way on them. It lives on when the
// window that shows them is closed. The work itself is in servers.py.
Item {
    id: desk
    property var app
    property var servers: JSON.parse(backend.get("servers", "[]"))
    // Passwords that are not in the keyring, for as long as Bookiro runs.
    property var secrets: ({})
    // What is being fetched: the server, and what servers.py said last. Null when nothing is.
    property var now: null
    property var queue: []
    property bool looking: false
    property double looked: 0
    property int added: 0
    property int last: 0
    property var asked: ({})
    readonly property bool follows: servers.some(server => server.follow.length)
    signal fetched
    signal lookedAround

    function keep(list) {
        servers = list;
        backend.save("servers", JSON.stringify(list));
    }
    function find(id) {
        return servers.find(server => server.id === id) || null;
    }
    // The one an address is on.
    function holding(url) {
        return servers.find(server => url.startsWith(rootOf(server.url))) || null;
    }
    function rootOf(url) {
        return url.split("/").slice(0, 3).join("/") + "/";
    }
    function put(server) {
        const at = servers.findIndex(other => other.id === server.id);
        keep(at < 0 ? servers.concat([server]) : servers.map((other, i) => i === at ? server : other));
    }
    function forget(server) {
        if (now?.server.id === server.id)
            stop();
        queue = queue.filter(job => job.server.id !== server.id);
        run("forget", server, {}, () => {});
        delete secrets[server.id];
        keep(servers.filter(other => other.id !== server.id));
    }
    function given(server) {
        return { url: server.url, user: server.user, mode: server.mode, pin: server.pin, plainlist: server.plainlist, secret: secrets[server.id] || server.secret || "", accept: server.accept || "" };
    }
    function run(op, server, more, then) {
        const id = ++last;
        asked[id] = { op: op, then: then };
        backend.run(op, JSON.stringify(Object.assign({ id: id, server: given(server) }, more)), 0);
        return id;
    }
    function told(op, data) {
        const waiting = asked[data.id];
        if (!waiting)
            return;
        if (data.finished || data.checked || data.trouble || data.ask || data.entries || data.surveyed !== undefined)
            delete asked[data.id];
        waiting.then(data);
    }
    // The job ended without a word of its own.
    function failed(op, reason) {
        for (const id in asked)
            if (asked[id].op === op)
                told(op, { id: Number(id), trouble: reason });
    }

    // A book or sound with an address of its own on the web, where there may be no folder to look in.
    function isFile(url) {
        return /^https?:\/\/[^\/?#]+\/[^?#]*\.(epub|pdf|cbz|cbr|mobi|azw3?|fb2|txt|md|mp3|m4b|m4a|aac|opus|flac|ogg|wav)([?#]|$)/i.test(url);
    }
    function grabLink(url) {
        const address = encodeURI(url.replace(/#.*/, "")).replace(/%25([0-9a-f]{2})/gi, "%$1");
        let name = address.split("?")[0].split("/").pop();
        try {
            name = decodeURIComponent(name);
        } catch (error) {}
        grab({ id: "", name: address.split("/")[2], url: rootOf(address), user: "" }, [{ name: name, url: address, folder: false, size: -1, time: 0, exact: false, link: false }]);
    }
    // Fetching goes one at a time, in the order it was asked for.
    function grab(server, entries) {
        queue = queue.concat([{ server: server, entries: entries }]);
        next();
    }
    function next() {
        if (now || looking)
            return;
        if (!queue.length) {
            if (follows && Date.now() - looked > 1500000 && looked)
                look(false);
            return;
        }
        const job = queue[0];
        queue = queue.slice(1);
        added = 0;
        now = { server: job.server, name: job.entries[0].name, number: 0, count: 0, bytes: 0, total: 0, rate: 0 };
        run("grab", job.server, { entries: job.entries }, data => {
            if (data.rows) {
                added += data.added;
                fetched();
            } else if (data.finished || data.trouble || data.ask) {
                now = null;
                if (data.trouble || data.ask)
                    app.notify(job.server.name + ": " + app.reason(data.trouble || "HTTP Error 401: "));
                else if (data.failed.length)
                    app.notify(qsTr("%n files could not be fetched", "", data.failed.length));
                else
                    app.notify(added ? qsTr("%n added", "", added) : qsTr("Already in the library"));
                app.arrived(added);
                fetched();
                next();
            } else {
                now = Object.assign({}, now, data);
            }
        });
    }
    function stop() {
        backend.stop("grab");
        for (const id in asked)
            if (asked[id].op === "grab")
                delete asked[id];
        queue = [];
        now = null;
        fetched();
    }

    // Folders that are followed are looked at now and then, and what is new in them is fetched.
    function look(aloud) {
        if (looking || now)
            return;
        looking = true;
        looked = Date.now();
        added = 0;
        let left = servers.filter(server => server.follow.length), trouble = "";
        const one = () => {
            if (!left.length) {
                looking = false;
                if (added)
                    app.notify(qsTr("%n new from your servers", "", added));
                else if (aloud)
                    app.notify(trouble || qsTr("Nothing new on your servers"));
                app.arrived(added);
                lookedAround();
                fetched();
                next();
                return;
            }
            const server = left.shift();
            run("follow", server, { folders: server.follow }, data => {
                if (data.rows) {
                    added += data.added;
                    fetched();
                } else if (data.checked || data.trouble || data.ask) {
                    const why = data.trouble ? app.reason(data.trouble) : data.ask ? app.reason("HTTP Error 401: ") : "";
                    if (why)
                        trouble = server.name + ": " + why;
                    const known = find(server.id);
                    if (known)
                        put(Object.assign({}, known, { seen: why ? known.seen || 0 : Date.now(), trouble: why }));
                    one();
                }
            });
        };
        one();
    }
    function follow(server, url, all, then) {
        const start = () => {
            const known = find(server.id);
            put(Object.assign({}, known, { follow: known.follow.filter(other => other !== url).concat([url]) }));
            then("");
            if (all)
                look(false);
        };
        if (all)
            start();
        else
            run("follow", server, { folders: [url], mark: true }, data => data.checked ? start() : data.trouble || data.ask ? then(app.reason(data.trouble || "HTTP Error 401: ")) : null);
    }
    function unfollow(server, url) {
        const known = find(server.id);
        put(Object.assign({}, known, { follow: known.follow.filter(other => other !== url) }));
    }
    Timer {
        // Soon after a start, and every half hour.
        running: desk.follows
        interval: desk.looked ? 1800000 : 15000
        repeat: true
        onTriggered: desk.look(false)
    }
}
