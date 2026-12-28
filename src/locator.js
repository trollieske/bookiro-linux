.pragma library

// Readium-style locators for the reflowed text. A place is the chapter file, how
// far into it, and the words found there. The words win when they are found, so
// two renderers that split pages differently still agree.

const ART = "\\ue000-\\ue1ff";

function clean(href) {
    let name = String(href || "").split("#")[0];
    try {
        name = decodeURIComponent(name);
    } catch (e) {}
    return name.replace(/^\/+/, "");
}

function sameFile(a, b) {
    a = clean(a);
    b = clean(b);
    return a === b || (!!a && !!b && (a.endsWith("/" + b) || b.endsWith("/" + a)));
}

// The run of parts that make up the chapter a part belongs to.
function section(doc, page) {
    const files = doc.hrefs || [];
    let first = page, last = page;
    while (first > 0 && files[first - 1] === files[page])
        first--;
    while (last < doc.chunks.length - 1 && files[last + 1] === files[page])
        last++;
    return { first: first, last: last, text: doc.chunks.slice(first, last + 1).join("") };
}

function length(chunks) {
    return chunks.reduce((sum, part) => sum + part.length, 0);
}

function make(doc, page, start, end) {
    if (!doc.chunks)
        return { locations: { position: page + 1, totalProgression: page / Math.max(1, doc.count) } };
    const part = section(doc, page);
    const before = length(doc.chunks.slice(part.first, page));
    const from = before + Math.max(0, start), to = before + Math.max(start, end);
    const words = {
        before: part.text.slice(Math.max(0, from - 48), from).split(new RegExp("[" + ART + "]")).pop(),
        after: part.text.slice(to, to + 80).split(new RegExp("[" + ART + "]"))[0]
    };
    if (to > from)
        words.highlight = part.text.slice(from, Math.min(to, from + 4000)).replace(new RegExp("[" + ART + "]", "g"), " ");
    const locator = {
        locations: {
            progression: from / Math.max(1, part.text.length),
            totalProgression: (length(doc.chunks.slice(0, part.first)) + from) / Math.max(1, length(doc.chunks))
        },
        text: words
    };
    if (doc.hrefs) {
        locator.href = encodeURI(doc.hrefs[page]);
        locator.type = "application/xhtml+xml";
    }
    return locator;
}

function squash(text) {
    return String(text || "").replace(new RegExp("[\\s" + ART + "]+", "g"), "");
}

// Every place the quote occurs, whatever the whitespace between its words.
function occurrences(text, quote) {
    const words = String(quote || "").trim().split(/\s+/).filter(w => w);
    if (!words.length)
        return [];
    const pattern = new RegExp(words.map(w => w.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")).join("[\\s" + ART + "]*"), "g");
    const found = [];
    for (let hit; found.length < 500 && (hit = pattern.exec(text));) {
        found.push({ start: hit.index, end: hit.index + hit[0].length });
        pattern.lastIndex = hit.index + 1;
    }
    return found;
}

// Where a locator lands in this document, or null when the chapter isn't here.
function find(doc, locator) {
    const places = locator?.locations || {};
    if (!doc.chunks)
        return places.position > 0 ? { page: Math.min(doc.count, places.position) - 1, start: 0, end: 0 } : null;
    let page = 0, guess = -1;
    if (locator?.href && doc.hrefs)
        page = doc.hrefs.findIndex(name => sameFile(name, locator.href));
    const known = page >= 0 && !(locator?.href && !doc.hrefs);
    if (known && (places.progression !== undefined || locator?.href))
        guess = places.progression || 0;
    let part;
    if (guess >= 0) {
        part = section(doc, page);
        guess *= part.text.length;
    } else {
        if (places.totalProgression === undefined)
            return null;
        part = { first: 0, last: doc.chunks.length - 1, text: doc.chunks.join("") };
        guess = places.totalProgression * part.text.length;
    }
    let from = Math.round(guess), to = from;
    const words = locator.text || {};
    const quote = words.highlight || words.after;
    let hits = occurrences(part.text, quote);
    const lead = squash(words.before).slice(-16);
    const exact = hits.filter(h => lead && squash(part.text.slice(Math.max(0, h.start - 64), h.start)).endsWith(lead));
    if (exact.length)
        hits = exact;
    if (hits.length) {
        const best = hits.reduce((a, b) => Math.abs(b.start - guess) < Math.abs(a.start - guess) ? b : a);
        from = best.start;
        to = words.highlight ? best.end : best.start;
    } else if (words.highlight) {
        to = from;
    }
    page = part.first;
    while (page < part.last && from >= doc.chunks[page].length) {
        from -= doc.chunks[page].length;
        to -= doc.chunks[page].length;
        page++;
    }
    const size = doc.chunks[page].length;
    // A highlight over the end of the part goes on into the next.
    return { page: page, start: Math.min(from, size), end: from > size ? size : to };
}

// Whether a highlight still lies on its own words, in a text that may be read
// from the file in another way than when it was made.
function fits(doc, mark) {
    const words = mark.locator?.text?.highlight;
    if (!doc.chunks || !words || !(mark.end > mark.start))
        return true;
    let text = (doc.chunks[mark.page] || "").slice(mark.start, mark.end);
    for (let page = mark.page, left = mark.end - (doc.chunks[page] || "").length; left > 0 && ++page < doc.chunks.length; left -= doc.chunks[page].length)
        text += doc.chunks[page].slice(0, left);
    return squash(text.slice(0, 4000)) === squash(words);
}
