import QtQuick

// The servers someone has added, and all that is being downloaded. It lives on when the
// windows that show them are closed. The work itself is in servers.py.
//
// What someone asks for is one line in the queue: a file, or a folder with all that is in it.
// Its files wait in one row with those of the others, and a few jobs at a time take from the front.
Item {
    id: desk
    property var app
    property var servers: JSON.parse(backend.get("servers", "[]"))
    // Passwords that are not in the keyring, for as long as Bookiro runs.
    property var secrets: ({})
    property bool looking: false
    property double looked: 0
    property int last: 0
    property var asked: ({})
    readonly property bool follows: servers.some(server => server.follow.length)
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
        for (const id of Object.keys(asks))
            if (asks[id].server.id === server.id)
                drop(Number(id));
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
    function failed(op, reason, id) {
        if (asked[id])
            told(op, { id: Number(id), trouble: reason });
    }

    // Downloads

    // What is shown: one line for each thing that was asked for. States: look, wait, run, done, fail.
    readonly property ListModel line: ListModel {}
    // The same with what isn't shown, by number.
    property var asks: ({})
    // Files that wait, in order, and the jobs that are at work, by number.
    property var waiting: []
    property var lanes: ({})
    // How each file stands, by address, for the folder it is seen in. turn tells that it has changed.
    property var marks: ({})
    property int turn: 0
    // Folders that were asked for whole, by address.
    property var folders: ({})
    property bool paused: backend.get("downloadsPaused", false) === true || backend.get("downloadsPaused", "") === "true"
    // How many jobs a server takes at once. One that refuses gets fewer.
    readonly property int most: 3
    property var widths: ({})
    // Servers that don't answer are left alone until then, longer for each time.
    property var rests: ({})
    property var tries: ({})
    // In sum
    property int active: 0
    property int behind: 0
    property int broken: 0
    property int finished: 0
    property int total: 0
    property real share: 0
    property real rate: 0
    property int added: 0
    readonly property bool idle: !active && !behind && !looksUp
    property int looksUp: 0
    readonly property bool resting: behind > 0 && !active && !paused && !looksUp

    function markOf(url) {
        if (turn < 0)
            return null;
        // A folder stands as its files do.
        const ask = asks[folders[url]];
        if (ask)
            return { state: ask.state, share: ask.size > 0 && !ask.blind ? Math.min(1, ask.bytes / ask.size) : ask.files.length ? (ask.done + ask.part) / ask.files.length : 0, key: "", why: ask.why || "", number: ask.number, done: ask.done, count: ask.files.length, at: 0 };
        return marks[url] || null;
    }
    function placeOf(id) {
        for (let i = 0; i < line.count; ++i)
            if (line.get(i).number === id)
                return i;
        return -1;
    }
    function show(id, what) {
        const at = placeOf(id);
        if (at >= 0)
            line.set(at, what);
    }
    function sum() {
        let bytes = 0, size = 0, done = 0, all = 0, fails = 0, blind = false, speed = 0, part = 0;
        for (const id in asks) {
            const ask = asks[id];
            all += ask.files.length;
            done += ask.done + ask.lost;
            fails += ask.lost + (ask.state === "fail" && !ask.files.length ? 1 : 0);
            bytes += ask.bytes;
            size += ask.size;
            part += ask.part || 0;
            blind = blind || ask.blind;
        }
        for (const id in lanes)
            speed += lanes[id].rate;
        active = Object.keys(lanes).length;
        behind = waiting.length;
        broken = fails;
        finished = done - fails;
        total = all;
        rate = speed;
        // Files that don't tell their size count as one each.
        share = blind || !size ? (all ? (done + part) / all : 0) : Math.min(1, bytes / size);
        ++turn;
        // Not put off by the next change, or it would never come while something is on its way.
        if (!persist.running)
            persist.start();
    }
    // How a line stands, from its files.
    function tally(ask) {
        ask.done = ask.lost = ask.bytes = ask.size = 0;
        ask.blind = false;
        ask.part = 0;
        let runs = 0, speed = 0, inside = "", why = "";
        for (const file of ask.files) {
            ask.size += Math.max(0, file.size);
            ask.blind = ask.blind || file.size < 0;
            if (file.state === "done") {
                ++ask.done;
                ask.bytes += Math.max(0, file.size);
            } else if (file.state === "fail") {
                ++ask.lost;
                why = file.why;
            } else {
                ask.bytes += file.bytes;
                ask.part += file.size > 0 ? Math.min(1, file.bytes / file.size) : 0;
                if (file.state === "run") {
                    ++runs;
                    speed += file.rate;
                    inside = file.row.name;
                }
            }
        }
        const over = ask.done + ask.lost === ask.files.length;
        ask.why = why;
        ask.state = !over ? (runs ? "run" : "wait") : ask.lost ? "fail" : "done";
        show(ask.number, { state: ask.state, count: ask.files.length, done: ask.done, bytes: ask.bytes, size: ask.blind ? 0 : ask.size, rate: speed, inside: inside, why: why, key: ask.files.length === 1 ? ask.files[0].key : "" });
        return over;
    }
    function mark(file, state) {
        file.state = state;
        marks[file.row.url] = { state: state, share: file.size > 0 ? Math.min(1, file.bytes / file.size) : 0, key: file.key, why: file.why, number: file.ask, at: Date.now() };
    }

    // Asked for: files and folders on a server. What is in line already is not put there twice.
    function grab(server, entries, together) {
        const files = [];
        startAfresh();
        for (const row of entries) {
            const now = markOf(row.url), state = now?.state;
            if (state === "wait" || state === "run" || state === "look")
                continue;
            if (state === "fail") {
                // It has a line already.
                retry(now.number);
                continue;
            }
            if (row.folder)
                gather(server, row);
            else
                files.push(row);
        }
        if (together && files.length > 1)
            enter(server, together, files, "");
        else
            for (const row of files)
                enter(server, row.name, [row], "");
        sum();
        feed();
    }
    // What was done before is no part of what comes now.
    function startAfresh() {
        for (let i = line.count - 1; idle && i >= 0; --i)
            if (asks[line.get(i).number].state === "done") {
                delete asks[line.get(i).number];
                line.remove(i);
            }
    }
    function enter(server, name, rows, folder) {
        const id = ++last;
        const ask = asks[id] = { number: id, server: server, name: name, folder: folder, files: [], state: "wait", done: 0, lost: 0, bytes: 0, size: 0, blind: false };
        line.append({ number: id, name: name, server: server.name, many: rows.length !== 1, state: "wait", count: rows.length, done: 0, bytes: 0, size: 0, rate: 0, inside: "", why: "", key: "" });
        fill(ask, rows);
        return ask;
    }
    function fill(ask, rows) {
        for (const row of rows) {
            const file = { ask: ask.number, server: ask.server, row: row, size: row.size, state: "wait", bytes: 0, rate: 0, key: "", why: "", tries: 0 };
            ask.files.push(file);
            waiting.push(file);
            mark(file, "wait");
        }
        tally(ask);
    }
    // A folder first has to tell what is in it.
    function gather(server, row) {
        const ask = enter(server, row.name, [], row.url);
        ask.state = "look";
        ask.row = row;
        folders[row.url] = ask.number;
        show(ask.number, { state: "look", many: true, count: 0 });
        ++looksUp;
        ask.job = run("survey", server, { url: row.url, files: true }, data => {
            if (!asks[ask.number])
                return;
            if (data.searching !== undefined) {
                show(ask.number, { count: data.searching });
                return;
            }
            --looksUp;
            ask.job = 0;
            const rows = (data.files || []).filter(file => !["wait", "run"].includes(marks[file.url]?.state));
            if (!rows.length) {
                ask.state = data.trouble || data.ask ? "fail" : "done";
                ask.why = data.trouble || data.ask ? app.reason(data.trouble || "HTTP Error 401: ") : qsTr("Nothing here that Bookiro can open");
                show(ask.number, { state: ask.state, count: 0, why: ask.why });
            } else
                fill(ask, rows);
            sum();
            feed();
        });
    }
    // An episode of a podcast. Its feed is its server.
    function episode(row) {
        if (["wait", "run"].includes(marks[row.key]?.state))
            return;
        startAfresh();
        enter({ id: "podcast " + row.feed, name: row.author, podcast: true }, row.title, [{ name: row.title, url: row.key, size: -1, episode: row }], "");
        sum();
        feed();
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

    function atWork(server) {
        return Object.values(lanes).filter(lane => lane.server.id === server.id).length;
    }
    // Gives work to the jobs there is room for.
    function feed() {
        while (!paused && Object.keys(lanes).length < most) {
            const free = server => atWork(server) < (widths[server.id] || most) && !(rests[server.id] > Date.now());
            const first = waiting.find(file => free(file.server));
            if (!first)
                break;
            // Small ones go several at a time, so that the talk before each isn't longer than the file.
            // Large ones go alone, so that several come at once.
            const same = waiting.filter(file => file.server.id === first.server.id);
            const fair = first.server.podcast ? 1 : Math.min(12, Math.ceil(same.length / (most - Object.keys(lanes).length)));
            const load = [];
            let bytes = 0;
            for (const file of same) {
                if (load.length && (load.length >= fair || file.row.size < 0 || bytes + file.row.size > 20000000))
                    break;
                load.push(file);
                bytes += Math.max(0, file.row.size);
            }
            waiting = waiting.filter(file => !load.includes(file));
            start(first.server, load);
        }
        if (Object.keys(rests).length)
            again.restart();
        sum();
        if (idle && added >= 0 && total)
            over();
    }
    function start(server, load) {
        const lane = { server: server, files: load, rate: 0, job: 0 };
        for (const file of load)
            file.rate = 0;
        mark(load[0], "run");
        tally(asks[load[0].ask]);
        if (server.podcast) {
            lane.op = "offline";
            lane.job = JSON.stringify(load[0].row.episode);
            lanes[lane.job] = lane;
            backend.run("offline", lane.job, 0);
            return;
        }
        lane.op = "grab";
        // As it is now. Its password or address may be another than when this was asked for.
        lane.job = run("grab", find(server.id) || server, { entries: load.map(file => file.row) }, data => heard(lane, data));
        lanes[lane.job] = lane;
    }
    function heard(lane, data) {
        if (lanes[lane.job] !== lane)
            return;
        if (data.rows) {
            added += data.added;
            return;
        }
        if (data.finished || data.trouble || data.ask) {
            delete lanes[lane.job];
            leave(lane, data);
            return;
        }
        const file = lane.files.find(file => file.row.url === (data.ended || data.url));
        if (!file)
            return;
        // It answers, so it is well again.
        delete tries[lane.server.id];
        if (data.ended && !data.key && data.away && atWork(lane.server) > 1) {
            // It hangs up on one while it serves the others, so this was one too many.
            widths[lane.server.id] = atWork(lane.server) - 1;
            halt(lane);
            back(lane.files);
            feed();
            return;
        }
        if (data.ended) {
            file.rate = 0;
            lane.rate = 0;
            file.key = data.key;
            if (data.key && file.size < 0 && file.bytes)
                file.size = file.bytes;
            file.why = data.why ? app.reason(data.why) : "";
            if (!data.key && data.away && ++file.tries < 3) {
                mark(file, "wait");
                waiting.push(file);
            } else
                mark(file, data.key ? "done" : "fail");
            lane.files = lane.files.filter(other => other !== file);
            if (lane.files.length)
                mark(lane.files[0], "run");
        } else {
            file.bytes = data.bytes;
            file.rate = lane.rate = data.rate;
            if (data.size > 0)
                file.size = data.size;
            mark(file, "run");
        }
        tally(asks[file.ask]);
        if (lane.files.length && lane.files[0].ask !== file.ask)
            tally(asks[lane.files[0].ask]);
        sum();
    }
    // A job is over. What it didn't get to goes back to the front, or is given up.
    function leave(lane, data) {
        const id = lane.server.id, rest = lane.files, trouble = data.trouble || (data.ask ? "HTTP Error 401: " : "");
        const others = atWork(lane.server);
        if (!rest.length) {
            feed();
            return;
        }
        if (others && (data.away || data.ask === "login")) {
            // It lets the others in, so this was one too many.
            widths[id] = others;
            back(rest);
        } else if (data.away) {
            tries[id] = (tries[id] || 0) + 1;
            if (tries[id] > 6)
                giveUp(id, rest, trouble);
            else {
                rests[id] = Date.now() + Math.min(300, 5 * Math.pow(2, tries[id])) * 1000;
                back(rest);
            }
        } else
            giveUp(trouble && !lane.server.podcast ? id : null, rest, trouble || "The connection was lost");
        feed();
    }
    function back(files) {
        waiting = files.concat(waiting);
        settle(files, "wait");
    }
    function giveUp(id, files, why) {
        if (id !== null) {
            // The same will happen to all that waits for this server.
            files = files.concat(waiting.filter(file => file.server.id === id));
            waiting = waiting.filter(file => file.server.id !== id);
            delete tries[id];
        }
        for (const file of files)
            file.why = app.reason(why);
        settle(files, "fail");
    }
    function settle(files, state) {
        const seen = new Set();
        for (const file of files) {
            file.rate = 0;
            mark(file, state);
            seen.add(file.ask);
        }
        for (const id of seen)
            if (asks[id])
                tally(asks[id]);
    }
    // Episodes are fetched by a job that knows nothing of lines and lanes.
    function episodeTold(src, data) {
        const lane = lanes[src];
        if (!lane)
            return;
        if (data.offline)
            heard(lane, { ended: lane.files[0].row.url, key: data.offline });
        else
            heard(lane, data);
        if (data.offline) {
            delete lanes[src];
            ++added;
            feed();
        }
    }
    function episodeFailed(src, reason) {
        const lane = lanes[src];
        if (!lane)
            return false;
        delete lanes[src];
        leave(lane, { trouble: reason });
        return true;
    }
    // All is over, and told once.
    function over() {
        const came = added;
        added = -1;
        app.notify(broken ? qsTr("%n downloads failed", "", broken) : qsTr("%n downloaded", "", finished));
        app.arrived(came);
    }

    // What someone does to the queue

    function halt(lane) {
        delete lanes[lane.job];
        delete asked[lane.job];
        backend.stop(lane.op, String(lane.job));
    }
    function drop(id) {
        const ask = asks[id];
        if (!ask)
            return;
        if (ask.job) {
            backend.stop("survey", String(ask.job));
            delete asked[ask.job];
            --looksUp;
        }
        for (const lane of Object.values(lanes))
            if (lane.files.some(file => file.ask === id)) {
                halt(lane);
                back(lane.files.filter(file => file.ask !== id));
            }
        waiting = waiting.filter(file => file.ask !== id);
        for (const file of ask.files)
            if (file.state !== "done")
                delete marks[file.row.url];
        delete asks[id];
        line.remove(placeOf(id));
        // Nothing to tell of what was called off.
        if (!waiting.length && !Object.keys(lanes).length && !looksUp && added <= 0)
            added = -1;
        feed();
    }
    // One file, also when it is one of many.
    function dropFile(url) {
        const mark = markOf(url), ask = mark ? asks[mark.number] : null;
        if (!ask)
            return;
        if (ask.job || ask.files.length < 2 || folders[url] === ask.number) {
            drop(ask.number);
            return;
        }
        for (const lane of Object.values(lanes))
            if (lane.files.some(file => file.row.url === url)) {
                halt(lane);
                back(lane.files.filter(file => file.row.url !== url));
            }
        waiting = waiting.filter(file => file.row.url !== url);
        ask.files = ask.files.filter(file => file.row.url !== url);
        delete marks[url];
        tally(ask);
        feed();
    }
    function retry(id) {
        const ask = asks[id];
        if (!ask)
            return;
        delete rests[ask.server.id];
        delete tries[ask.server.id];
        if (added < 0)
            added = 0;
        if (!ask.files.length && ask.row) {
            const row = ask.row, server = ask.server;
            drop(id);
            grab(server, [row]);
            return;
        }
        const lost = ask.files.filter(file => file.state === "fail");
        for (const file of lost) {
            file.tries = 0;
            file.why = "";
        }
        waiting = waiting.concat(lost);
        settle(lost, "wait");
        feed();
    }
    function retryAll() {
        for (const id of Object.keys(asks))
            if (asks[id].state === "fail")
                retry(Number(id));
    }
    // To the front of the line.
    function hurry(id) {
        const mine = waiting.filter(file => file.ask === id);
        waiting = mine.concat(waiting.filter(file => file.ask !== id));
        const at = placeOf(id);
        let to = 0;
        while (to < at && line.get(to).state !== "wait")
            ++to;
        line.move(at, to, 1);
        feed();
    }
    function pause() {
        paused = true;
        backend.save("downloadsPaused", true);
        for (const lane of Object.values(lanes)) {
            halt(lane);
            back(lane.files);
        }
        sum();
    }
    function resume() {
        paused = false;
        backend.save("downloadsPaused", false);
        rests = {};
        feed();
    }
    function clear() {
        for (let i = line.count - 1; i >= 0; --i) {
            const id = line.get(i).number;
            if (asks[id].state === "done" || asks[id].state === "fail") {
                for (const file of asks[id].files)
                    if (file.state !== "done")
                        delete marks[file.row.url];
                delete asks[id];
                line.remove(i);
            }
        }
        sum();
    }
    function stop() {
        for (const id of Object.keys(asks))
            if (!["done", "fail"].includes(asks[id].state))
                drop(Number(id));
    }

    // The queue outlives Bookiro. A folder is written as a folder, and what is here already is passed by.
    Timer {
        id: persist
        interval: 800
        onTriggered: desk.write()
    }
    property bool written: false
    property bool loaded: false
    function write() {
        if (!loaded)
            return;
        const kept = [];
        let many = 0;
        for (let i = 0; i < line.count; ++i) {
            const ask = asks[line.get(i).number];
            if (!ask || ask.state === "done")
                continue;
            const files = ask.row ? [ask.row] : ask.files.filter(file => file.state !== "done").map(file => file.row);
            many += files.length;
            if (many > 2000)
                break;
            // A server that was added is known by its number. Passwords are never here.
            kept.push({ server: find(ask.server.id) ? { id: ask.server.id } : { id: ask.server.id, name: ask.server.name, url: ask.server.url, user: "", podcast: ask.server.podcast }, name: ask.name, files: files });
        }
        if (!kept.length && !written)
            return;
        written = kept.length > 0;
        backend.save("downloads", JSON.stringify(kept));
    }
    function read() {
        if (loaded)
            return;
        let kept = [];
        try {
            kept = JSON.parse(backend.get("downloads", "[]"));
        } catch (error) {}
        loaded = true;
        written = kept.length > 0;
        for (const one of kept) {
            const server = find(one.server.id) || (one.server.url || one.server.podcast ? one.server : null);
            if (!server)
                continue;
            if (one.files.length === 1 && one.files[0].folder)
                gather(server, one.files[0]);
            else if (one.files.length)
                enter(server, one.name, one.files, "");
        }
        sum();
        if (kept.length)
            feed();
    }
    Timer {
        // Bookiro comes up first.
        running: true
        interval: 3000
        onTriggered: desk.read()
    }
    Timer {
        id: again
        interval: 1000
        onTriggered: {
            for (const id in desk.rests)
                if (desk.rests[id] <= Date.now())
                    delete desk.rests[id];
            desk.feed();
        }
    }
    onActiveChanged: if (active && added < 0)
        added = 0

    // Folders that are followed are looked at now and then, and what is new in them gets in line.
    function look(aloud) {
        if (looking)
            return;
        looking = true;
        looked = Date.now();
        let trouble = "", news = 0;
        const folders = servers.filter(server => server.follow.length);
        const one = () => {
            if (!folders.length) {
                looking = false;
                if (news)
                    app.notify(qsTr("%n new from your servers", "", news));
                else if (aloud)
                    app.notify(trouble || qsTr("Nothing new on your servers"));
                lookedAround();
                return;
            }
            const server = folders.shift();
            run("follow", server, { folders: server.follow }, data => {
                if (!data.checked && !data.trouble && !data.ask)
                    return;
                const why = data.trouble ? app.reason(data.trouble) : data.ask ? app.reason("HTTP Error 401: ") : "";
                if (why)
                    trouble = server.name + ": " + why;
                const known = find(server.id);
                if (known) {
                    put(Object.assign({}, known, { seen: why ? known.seen || 0 : Date.now(), trouble: why }));
                    const files = (data.files || []).filter(file => !marks[file.url] || marks[file.url].state === "done");
                    news += files.length;
                    if (files.length)
                        grab(known, files, known.name);
                }
                one();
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
