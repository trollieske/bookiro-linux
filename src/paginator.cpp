#include "paginator.h"

#include <QAbstractTextDocumentLayout>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QImageReader>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <functional>

namespace {

using Book = Paginator::Book;
using Style = Paginator::Style;

// Longer than this, a chapter is divided, so that no jump waits for a long one.
constexpr qsizetype longest = 120000;
// This many letters are laid out at a time.
constexpr qsizetype stretch = 6000;
constexpr int italic = 7, bold = 8;

bool isPicture(QChar c) { return c.unicode() >= 0xe000 && c.unicode() < 0xe200; }

struct Paragraph {
    qsizetype from = 0, to = 0;
    bool blank = true, picture = false, onlyPicture = false, ornament = false;
    int heading = 0;
};

// The spans are sorted by where they begin and only nest a few deep.
template <typename Visit>
void overlapping(const Book &book, qsizetype from, qsizetype to, Visit visit) {
    auto it = std::lower_bound(book.spans.begin(), book.spans.end(), from,
                               [](const Paginator::Span &span, qsizetype at) { return span.from < at; });
    for (int back = 0; it != book.spans.begin() && back < 8; ++back)
        --it;
    for (; it != book.spans.end() && it->from < to; ++it)
        if (it->to > from)
            visit(*it);
}

int chapterAt(const Book &book, qsizetype raw) {
    const auto it = std::upper_bound(book.chapters.begin(), book.chapters.end(), raw);
    return std::clamp(int(it - book.chapters.begin()) - 1, 0, int(book.chapters.size()) - 2);
}

// The line of text around a place, up to the next line feed or the chapter's end.
Paragraph paragraphAt(const Book &book, qsizetype at, qsizetype first, qsizetype last) {
    Paragraph p;
    const qsizetype before = at > first ? book.text.lastIndexOf('\n', at - 1) : -1;
    p.from = before < first ? first : before + 1;
    const qsizetype after = book.text.indexOf('\n', at);
    p.to = after < 0 || after > last ? last : after;
    qsizetype start = -1;
    bool letters = false;
    int marks = 0;
    for (qsizetype i = p.from; i < p.to; ++i) {
        const QChar c = book.text[i];
        if (c.isSpace())
            continue;
        if (start < 0)
            start = i;
        if (isPicture(c))
            p.picture = true;
        else if (c.isLetterOrNumber() || c.isSurrogate())
            letters = true;
        else
            ++marks;
        if (p.picture && (letters || marks))
            break;
        if (letters && i - start > 200)
            break;
    }
    p.blank = start < 0;
    p.onlyPicture = p.picture && !letters && !marks;
    p.ornament = !p.blank && !p.picture && !letters && marks < 12;
    if (!p.blank)
        overlapping(book, start, start + 1, [&](const Paginator::Span &span) {
            if (span.kind <= 6)
                p.heading = span.kind;
        });
    return p;
}

qreal headingScale(int level) { return level == 1 ? 1.6 : level == 2 ? 1.35 : level == 3 ? 1.15 : 1; }

// Everything about a paragraph follows from the book, not from the page it is on.
QTextBlockFormat formatOf(const Book &book, const Style &style, const Paragraph &p, bool continued, qsizetype first, qsizetype last) {
    QTextBlockFormat format;
    const qreal line = QFontMetricsF(style.font).height();
    const auto neighbour = [&](bool next) {
        const qsizetype at = next ? p.to + 1 : p.from - 1;
        return at >= first && at < last ? paragraphAt(book, at, first, last) : Paragraph();
    };
    if (p.blank) {
        const Paragraph above = neighbour(false), below = neighbour(true);
        const bool apart = above.heading || below.heading || above.onlyPicture || below.onlyPicture
            || above.ornament || below.ornament;
        const qreal height = !book.prose ? line * style.leading * 0.75 : apart ? line * 0.8 : 0;
        // Next to nothing between paragraphs, so that lines meet across the opening.
        format.setLineHeight(std::max(1 / 64.0, std::round(height)), QTextBlockFormat::FixedHeight);
        return format;
    }
    const auto text = QStringView(book.text).mid(p.from, std::min<qsizetype>(p.to - p.from, 400));
    bool strong = false;
    for (const QChar c : text)
        if ((strong = c.direction() == QChar::DirL || c.direction() == QChar::DirR || c.direction() == QChar::DirAL))
            break;
    format.setLayoutDirection((strong ? text.isRightToLeft() : book.rtl) ? Qt::RightToLeft : Qt::LeftToRight);
    const bool centered = p.onlyPicture || p.ornament || (p.heading && p.heading < 3);
    format.setAlignment(centered ? Qt::AlignHCenter : Qt::AlignLeft);
    if (p.heading) {
        format.setLineHeight(120, QTextBlockFormat::ProportionalHeight);
        // A chapter opens a little down the page.
        if (p.from == first && !continued)
            format.setTopMargin(std::round(std::min(style.height * 0.1, line * 3)));
    } else if (p.picture) {
        // In proportion to a picture's height the lines would drift apart.
        format.setLineHeight(p.onlyPicture ? 0 : line * (style.leading - 1), QTextBlockFormat::LineDistanceHeight);
    } else {
        format.setLineHeight(std::round(style.leading * 100), QTextBlockFormat::ProportionalHeight);
    }
    if (book.prose && !continued && !centered && !p.heading && !p.picture && p.from > first) {
        // A new paragraph is moved in, except the first one under a heading.
        const Paragraph gap = neighbour(false);
        if (gap.blank && gap.from > first) {
            const Paragraph above = paragraphAt(book, gap.from - 1, first, last);
            if (!above.blank && !above.heading && !above.onlyPicture && !above.ornament)
                format.setTextIndent(std::round(style.font.pixelSize() * 1.3));
        }
    }
    return format;
}

QSizeF pictureSize(const Book &book, const Style &style, int index, bool alone) {
    QSizeF size = index < book.sizes.size() ? QSizeF(book.sizes[index]) : QSizeF();
    if (size.isEmpty())
        size = QSizeF(24, 24);
    const QSizeF most(std::max(24.0, style.width - 1), std::max(24.0, style.height - QFontMetricsF(style.font).height() * (alone ? 1 : 3)));
    return size.width() > most.width() || size.height() > most.height() ? size.scaled(most, Qt::KeepAspectRatio) : size;
}

// Letters QTextCursor would make something else of. One for one, so that a
// place in the document is a place in the book.
QString plain(QString text) {
    for (QChar &c : text)
        switch (c.unicode()) {
        case '\r': c = QChar(0x200b); break;
        case 0: case '\v': case '\f': case 0x2029: case 0xfdd0: case 0xfdd1: case 0xfffc: c = ' '; break;
        }
    return text;
}

qsizetype joinsIn(const Book &book, qsizetype from, qsizetype to) {
    return std::lower_bound(book.joins.begin(), book.joins.end(), to) - std::upper_bound(book.joins.begin(), book.joins.end(), from);
}

qsizetype toShown(const Book &book, qsizetype from, qsizetype raw) {
    return raw - from + (raw > from ? joinsIn(book, from, raw + 1) : 0);
}

qsizetype toRaw(const Book &book, qsizetype from, qsizetype shown) {
    auto join = std::upper_bound(book.joins.begin(), book.joins.end(), from);
    qsizetype raw = from + shown;
    // The added space belongs to the letter after it.
    for (; join != book.joins.end() && *join < raw; ++join)
        --raw;
    return raw;
}

struct Line {
    qsizetype from, to;
    qreal top, bottom;
    int index, count;  // of the paragraph's lines
    bool blank, heading;
};

// The first line of the next page, given the first of this one. -1 asks for more.
qsizetype breakAfter(const QVector<Line> &lines, qsizetype first, qreal height, bool complete) {
    qsizetype end = first + 1;
    while (end < lines.size() && lines[end].bottom - lines[first].top <= height + 0.01)
        ++end;
    if (end == lines.size())
        return complete ? end : -1;
    const qsizetype full = end;
    // Blank lines never begin a page, so there is nothing to keep together here.
    if (lines[end].blank)
        while (end < lines.size() && lines[end].blank)
            if (++end == lines.size())
                return complete ? end : -1;
    const qsizetype next = end;
    end = lines[full].blank ? full : end;
    if (!lines[end].blank && lines[end].index > 0) {
        const Line &line = lines[end];
        // The last line of a paragraph takes one with it over the page.
        if (line.index == line.count - 1 && end - 1 > first)
            --end;
        // And its first line is not left behind alone.
        if (lines[end].index == 1 && end - 1 > first)
            --end;
    }
    // A heading stays with what it is about.
    qsizetype above = end - 1;
    while (above > first && lines[above].blank)
        --above;
    while (above > first && lines[above].heading) {
        end = above;
        --above;
        while (above > first && lines[above].blank)
            --above;
    }
    if (end <= first || (above == first && (lines[first].heading || lines[first].blank)))
        return next;
    return end == full && lines[full].blank ? next : end;
}

} // namespace

void Paginator::fill(QTextDocument &document, const Book &book, const Style &style, qsizetype from, qsizetype to) {
    document.setUndoRedoEnabled(false);
    document.setDocumentMargin(0);
    document.setDefaultFont(style.font);
    QTextCursor cursor(&document);
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.removeSelectedText();
    const int chapter = chapterAt(book, from);
    const qsizetype first = book.chapters[chapter], last = book.chapters[chapter + 1];
    QTextCharFormat base;
    base.setFont(style.font);
    for (qsizetype at = from; at <= to;) {
        const Paragraph p = paragraphAt(book, at, first, last);
        const qsizetype end = std::min(p.to, to);
        QTextCharFormat letters = base;
        if (p.heading) {
            QFont font = style.font;
            font.setPixelSize(qRound(font.pixelSize() * headingScale(p.heading)));
            if (p.heading > 2)
                font.setBold(true);
            letters.setFont(font);
        } else if (p.blank && book.prose) {
            QFont font = style.font;
            font.setPixelSize(1);
            letters.setFont(font);
        }
        const QTextBlockFormat format = formatOf(book, style, p, at > p.from, first, last);
        if (at == from)
            cursor.setBlockFormat(format), cursor.setBlockCharFormat(letters);
        else
            cursor.insertBlock(format, letters);
        // Where the way the letters are written changes.
        QVector<qsizetype> edges{at, end};
        QVector<Span> spans;
        overlapping(book, at, end, [&](const Span &span) {
            if (span.kind != italic && span.kind != bold)
                return;
            spans << span;
            edges << std::clamp(span.from, at, end) << std::clamp(span.to, at, end);
        });
        for (auto join = std::upper_bound(book.joins.begin(), book.joins.end(), from); join != book.joins.end() && *join < to; ++join)
            if (*join >= at && *join < end)
                edges << *join;
        if (p.picture)
            for (qsizetype i = at; i < end; ++i)
                if (isPicture(book.text[i]))
                    edges << i << i + 1;
        std::sort(edges.begin(), edges.end());
        for (qsizetype i = 0; i + 1 < edges.size(); ++i) {
            const qsizetype a = edges[i], b = edges[i + 1];
            if (a == b)
                continue;
            QTextCharFormat format = letters;
            for (const Span &span : std::as_const(spans)) {
                if (span.from > a || span.to < b)
                    continue;
                if (span.kind == italic)
                    format.setFontItalic(true);
                else
                    format.setFontWeight(QFont::Bold);
            }
            if (a > from && std::binary_search(book.joins.begin(), book.joins.end(), a))
                cursor.insertText(" ", format);
            if (b == a + 1 && isPicture(book.text[a]) && book.text[a].unicode() - 0xe000 < book.images.size()) {
                const int index = book.text[a].unicode() - 0xe000;
                const QSizeF size = pictureSize(book, style, index, p.onlyPicture && p.from == first && p.to == last);
                QTextImageFormat image;
                image.setName("picture:" + QString::number(index));
                image.setWidth(size.width());
                image.setHeight(size.height());
                cursor.insertImage(image);
            } else {
                cursor.insertText(plain(book.text.mid(a, b - a)), format);
            }
        }
        at = p.to + 1;
        if (at > to || end == to)
            break;
    }
    cursor.endEditBlock();
}

Paginator::Chapter Paginator::paginate(const Book &book, const Style &style, int chapter,
                                       const std::function<bool(const Chapter &)> &soFar) {
    Chapter found;
    const qsizetype first = book.chapters[chapter], last = book.chapters[chapter + 1];
    QVector<Line> lines;
    qreal top = 0;
    qsizetype begin = 0;
    for (qsizetype at = first; at < last;) {
        // Whole paragraphs only, or their lines would break elsewhere.
        qsizetype end = at + stretch < last ? book.text.indexOf('\n', at + stretch) : last;
        if (end < 0 || end > last)
            end = last;
        QTextDocument document;
        document.setUseDesignMetrics(true);
        QTextOption option = document.defaultTextOption();
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        document.setDefaultTextOption(option);
        fill(document, book, style, at, end);
        document.setTextWidth(style.width);
        const qreal height = document.documentLayout()->documentSize().height();
        for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
            const QTextLayout *layout = block.layout();
            const qsizetype start = toRaw(book, at, block.position());
            const Paragraph p = paragraphAt(book, std::min(start, last), first, last);
            for (int i = 0; i < layout->lineCount(); ++i) {
                const QTextLine line = layout->lineAt(i);
                const qreal y = top + layout->position().y() + line.y();
                lines << Line{toRaw(book, at, block.position() + line.textStart()),
                              toRaw(book, at, block.position() + line.textStart() + line.textLength()),
                              y, y + line.height(), i, layout->lineCount(), p.blank, p.heading > 0};
            }
        }
        if (lines.size() && first == at)
            lines[0].top = 0;  // With the space above the chapter's heading.
        top += height;
        at = end + 1;
        const bool complete = at >= last;
        while (begin < lines.size() && lines[begin].blank && found.pages.isEmpty() && begin + 1 < lines.size())
            ++begin;
        while (begin < lines.size()) {
            const qsizetype next = breakAfter(lines, begin, style.height, complete);
            if (next < 0)
                break;
            qsizetype shown = next - 1;
            while (shown > begin && lines[shown].blank)
                --shown;
            found.pages << Page{lines[begin].from, lines[shown].to};
            begin = next;
        }
        found.complete = complete;
        if (soFar && !soFar(found))
            return found;
        // What is already on a page is not needed again.
        lines.remove(0, begin);
        begin = 0;
    }
    if (found.pages.isEmpty())
        found.pages << Page{first, last};
    found.complete = true;
    return found;
}

Paginator::Paginator(QObject *parent) : QObject(parent), generation(QSharedPointer<std::atomic<int>>::create(0)) {
    pool.setMaxThreadCount(std::clamp(QThread::idealThreadCount() / 2, 1, 4));
    pool.setThreadPriority(QThread::LowPriority);
    pool.setExpiryTimeout(5000);
    // The rest of the book waits until the hand is off the window's edge.
    later.setSingleShot(true);
    later.setInterval(180);
    connect(&later, &QTimer::timeout, this, &Paginator::background);
    tell.setSingleShot(true);
    tell.setInterval(30);
    connect(&tell, &QTimer::timeout, this, [this] { ++turnOfEvents; emit changed(); });
}

Paginator::~Paginator() {
    ++*generation;
    pool.clear();
    pool.waitForDone();
}

void Paginator::setBook(const QStringList &parts, const QVariantList &files, const QVariantList &styles,
                        const QStringList &images, bool prose) {
    ++*generation;
    pool.clear();
    later.stop();
    chapters.clear();
    known = 0;
    style = {};
    book.reset();
    if (!parts.isEmpty()) {
        auto made = QSharedPointer<Book>::create();
        qsizetype size = 0;
        for (const QString &part : parts)
            size += part.size();
        made->text.reserve(size);
        made->prose = prose;
        for (qsizetype i = 0; i < parts.size(); ++i) {
            const QString &part = parts[i];
            const qsizetype at = made->text.size();
            const bool opens = !i || (files.size() == parts.size() && files[i] != files[i - 1]);
            if (opens)
                made->chapters << at;
            else if (!part.isEmpty() && at > 0 && !made->text.back().isSpace() && !part[0].isSpace()) {
                // The part was cut at a space, which is gone, unless there was
                // none to cut at.
                const QString &before = parts[i - 1];
                const auto tail = QStringView(before).last(std::min<qsizetype>(before.size(), 2400));
                if (std::any_of(tail.begin(), tail.end(), [](QChar c) { return c.isSpace(); }))
                    made->joins << at;
            }
            made->parts << at;
            made->text += part;
        }
        made->parts << size;
        made->chapters << size;
        for (qsizetype i = 0; i + 1 < made->chapters.size(); ++i) {
            const qsizetype from = made->chapters[i], to = made->chapters[i + 1];
            if (to - from <= longest * 5 / 4)
                continue;
            qsizetype cut = made->text.lastIndexOf('\n', from + longest);
            if (cut <= from + longest / 2)
                cut = made->text.lastIndexOf(' ', from + longest);
            if (cut <= from + longest / 2) {
                cut = from + longest;
                if (made->text[cut].isLowSurrogate())
                    ++cut;
                --cut;
            }
            made->chapters.insert(i + 1, cut + 1);
        }
        for (const QVariant &row : styles) {
            const QVariantList span = row.toList();
            if (span.size() != 4 || span[0].toInt() < 0 || span[0].toInt() >= parts.size())
                continue;
            const qsizetype at = made->parts[span[0].toInt()];
            made->spans << Span{at + span[1].toInt(), std::min(size, qsizetype(at + span[2].toInt())), span[3].toInt()};
        }
        std::stable_sort(made->spans.begin(), made->spans.end(), [](const Span &a, const Span &b) { return a.from < b.from; });
        made->images = images;
        for (const QString &image : images) {
            const QUrl url(image);
            made->sizes << QImageReader(url.scheme() == "qrc" ? ':' + url.path() : url.toLocalFile()).size();
        }
        qsizetype right = 0, left = 0;
        for (const QChar c : QStringView(made->text).left(20000)) {
            right += c.direction() == QChar::DirL;
            left += c.direction() == QChar::DirR || c.direction() == QChar::DirAL;
        }
        made->rtl = left > right;
        book = made;
        chapters.resize(made->chapters.size() - 1);
    }
    emit bookChanged();
    ++turnOfEvents;
    emit changed();
}

void Paginator::layout(const QFont &font, qreal leading, qreal width, qreal height, int sides, double at) {
    if (!book)
        return;
    const Style wanted{font, leading, std::floor(std::max(40.0, width)), std::floor(std::max(60.0, height))};
    this->sides = std::max(1, sides);
    place = qBound(qsizetype(0), qsizetype(at), book->text.size());
    const int chapter = chapterOf(place);
    if (!(wanted == style)) {
        ++*generation;
        pool.clear();
        style = wanted;
        chapters.fill({}, chapters.size());
        known = 0;
        later.start();
    }
    if (chapters[chapter].complete)
        tell.start(0);
    else
        start(chapter, place, 3);
    for (int near : {chapter + 1, chapter - 1})
        if (near >= 0 && near < chapters.size() && !chapters[near].complete)
            start(near, -1, 2);
}

void Paginator::start(int chapter, qsizetype until, int priority) {
    const int mine = *generation;
    pool.start([this, book = book, style = style, chapter, until, mine, generation = generation] {
        if (*generation != mine)
            return;
        bool early = until < 0;
        const auto post = [&](const Chapter &found) {
            QMetaObject::invokeMethod(this, [this, chapter, found, mine] {
                if (*this->generation == mine)
                    take(chapter, found);
            }, Qt::QueuedConnection);
        };
        const Chapter found = paginate(*book, style, chapter, [&](const Chapter &soFar) {
            // Show the page as soon as it and the next opening are settled.
            if (!early && !soFar.complete && soFar.pages.size() > 4 && soFar.pages[soFar.pages.size() - 4].from > until) {
                early = true;
                post(soFar);
            }
            return *generation == mine;
        });
        if (*generation == mine)
            post(found);
    }, priority);
}

void Paginator::take(int chapter, const Chapter &found) {
    if (chapter >= chapters.size() || chapters[chapter].complete)
        return;
    chapters[chapter] = found;
    known += found.complete;
    // The page someone waits for at once, the count now and then.
    if (chapter == chapterOf(place)) {
        ++turnOfEvents;
        emit changed();
    } else if (!tell.isActive() || known == chapters.size())
        tell.start(known == chapters.size() ? 0 : 30);
}

void Paginator::background() {
    // Nearest first, since that is where the next turn goes.
    const int here = chapterOf(place);
    for (int away = 2; away < chapters.size(); ++away)
        for (int chapter : {here + away, here - away})
            if (chapter >= 0 && chapter < chapters.size() && !chapters[chapter].complete)
                start(chapter, -1, 0);
}

int Paginator::chapterOf(qsizetype raw) const { return chapterAt(*book, raw); }

bool Paginator::valid(int leaf) const {
    return book && leaf >= 0 && leaf / chapterSpan < chapters.size()
        && leaf % chapterSpan < chapters[leaf / chapterSpan].pages.size();
}

bool Paginator::has(int leaf) const { return valid(leaf); }

double Paginator::raw(int part, double letter) const {
    if (!book)
        return 0;
    part = std::clamp(part, 0, int(book->parts.size()) - 2);
    return std::clamp(double(book->parts[part]) + letter, 0.0, double(book->text.size()));
}

int Paginator::part(double raw) const {
    if (!book)
        return 0;
    const auto it = std::upper_bound(book->parts.begin(), book->parts.end(), qsizetype(raw));
    return std::clamp(int(it - book->parts.begin()) - 1, 0, int(book->parts.size()) - 2);
}

int Paginator::letter(double raw) const { return book ? int(raw - book->parts[part(raw)]) : 0; }

int Paginator::leafAt(double raw) const {
    if (!book)
        return -1;
    const int chapter = chapterOf(qsizetype(raw));
    const auto &pages = chapters[chapter].pages;
    if (pages.isEmpty())
        return -1;
    const auto it = std::upper_bound(pages.begin(), pages.end(), qsizetype(raw), [](qsizetype at, const Page &page) { return at < page.from; });
    // Not laid out as far as this yet.
    if (it == pages.end() && !chapters[chapter].complete)
        return -1;
    return chapter * chapterSpan + std::max(0, int(it - pages.begin()) - 1);
}

int Paginator::leafNow(double raw) {
    if (!book || style.width <= 0)
        return -1;
    const int leaf = leafAt(raw), chapter = chapterOf(qsizetype(raw));
    if (leaf >= 0)
        return leaf;
    take(chapter, paginate(*book, style, chapter, {}));
    return leafAt(raw);
}

int Paginator::step(int leaf, int direction, bool wait) {
    if (!valid(leaf))
        return -1;
    int chapter = leaf / chapterSpan;
    const int opening = leaf % chapterSpan / sides * sides, next = opening + direction * sides;
    if (next >= 0) {
        if (next >= chapters[chapter].pages.size() && !chapters[chapter].complete && !wait)
            return -1;
        if (next >= chapters[chapter].pages.size() && !chapters[chapter].complete)
            leafNow(double(book->chapters[chapter + 1]) - 1);
        if (next < chapters[chapter].pages.size())
            return chapter * chapterSpan + next;
    }
    chapter += direction;
    if (chapter < 0 || chapter >= chapters.size())
        return -1;
    if (!wait && !chapters[chapter].complete)
        return -1;
    if (direction > 0)
        return leafNow(double(book->chapters[chapter]));
    if (!chapters[chapter].complete)
        take(chapter, paginate(*book, style, chapter, {}));
    const int count = int(chapters[chapter].pages.size());
    return chapter * chapterSpan + (count - 1) / sides * sides;
}

double Paginator::from(int leaf) const { return valid(leaf) ? chapters[leaf / chapterSpan].pages[leaf % chapterSpan].from : 0; }
double Paginator::to(int leaf) const { return valid(leaf) ? chapters[leaf / chapterSpan].pages[leaf % chapterSpan].to : 0; }
double Paginator::chapterFrom(int leaf) const { return valid(leaf) ? book->chapters[leaf / chapterSpan] : 0; }
double Paginator::chapterTo(int leaf) const { return valid(leaf) ? book->chapters[leaf / chapterSpan + 1] : 0; }

// A chapter begins on a new opening, so with two pages its number is even.
int Paginator::number(int leaf) const {
    if (!book || leaf < 0)
        return 0;
    double pages = 0, letters = 0, guessed = 0;
    for (int i = 0; i < leaf / chapterSpan; ++i) {
        const qsizetype size = book->chapters[i + 1] - book->chapters[i];
        if (chapters[i].complete) {
            pages += (chapters[i].pages.size() + sides - 1) / sides * sides;
            letters += size;
        } else
            guessed += size;
    }
    if (guessed > 0) {
        const double here = chapters[leaf / chapterSpan].pages.size() > 1
            ? (chapters[leaf / chapterSpan].pages.last().to - book->chapters[leaf / chapterSpan]) / double(chapters[leaf / chapterSpan].pages.size()) : 1200;
        pages += guessed / (letters > 20000 ? letters / pages : here);
    }
    return int(pages) / sides * sides + leaf % chapterSpan + 1;
}

int Paginator::leafWith(int number) const {
    int before = 0;
    for (int i = 0; i < chapters.size() && chapters[i].complete && number > 0; ++i) {
        const int pages = int(chapters[i].pages.size()), taken = (pages + sides - 1) / sides * sides;
        // The blank page after a chapter has a number, but it isn't printed.
        if (pages && number <= before + taken)
            return i * chapterSpan + std::min(number - before, pages) - 1;
        before += taken;
    }
    return -1;
}

int Paginator::total() const {
    if (!book)
        return 0;
    double pages = 0, letters = 0;
    for (int i = 0; i < chapters.size(); ++i)
        if (chapters[i].complete) {
            pages += (chapters[i].pages.size() + sides - 1) / sides * sides;
            letters += book->chapters[i + 1] - book->chapters[i];
        }
    return counted() ? int(pages) : letters > 0 ? int(pages * book->text.size() / letters) : 0;
}

QVariantList Paginator::show(QQuickTextDocument *into, int leaf) const {
    QVariantList pictures;
    if (!into || !into->textDocument())
        return pictures;
    QTextDocument &document = *into->textDocument();
    if (!valid(leaf)) {
        document.clear();
        return pictures;
    }
    const Page page = chapters[leaf / chapterSpan].pages[leaf % chapterSpan];
    // The pictures are drawn over their places, decoded off this thread.
    static const QImage nothing = [] { QImage image(1, 1, QImage::Format_ARGB32_Premultiplied); image.fill(Qt::transparent); return image; }();
    for (qsizetype i = page.from; i < page.to; ++i)
        if (isPicture(book->text[i]))
            document.addResource(QTextDocument::ImageResource, QUrl("picture:" + QString::number(book->text[i].unicode() - 0xe000)), nothing);
    fill(document, *book, style, page.from, page.to);
    document.setTextWidth(style.width);
    document.documentLayout()->documentSize();
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment piece = it.fragment();
            if (!piece.charFormat().isImageFormat())
                continue;
            const QTextImageFormat image = piece.charFormat().toImageFormat();
            for (int i = 0; i < piece.length(); ++i) {
                const int at = piece.position() - block.position() + i;
                const QTextLine line = block.layout()->lineForTextPosition(at);
                const qreal x = std::min(line.cursorToX(at), line.cursorToX(at + 1));
                const QPointF corner = block.layout()->position() + QPointF(x, line.y() + line.ascent() - image.height());
                pictures << QVariantMap{{"source", book->images.value(image.name().mid(8).toInt())},
                                        {"at", QRectF(corner, QSizeF(image.width(), image.height()))}};
            }
        }
    return pictures;
}

double Paginator::rawAt(int leaf, int shown) const {
    if (!valid(leaf))
        return 0;
    const Page page = chapters[leaf / chapterSpan].pages[leaf % chapterSpan];
    return std::clamp(toRaw(*book, page.from, shown), page.from, page.to);
}

int Paginator::shownAt(int leaf, double raw) const {
    if (!valid(leaf))
        return 0;
    const Page page = chapters[leaf / chapterSpan].pages[leaf % chapterSpan];
    return int(toShown(*book, page.from, std::clamp(qsizetype(raw), page.from, page.to)));
}

QVariantList Paginator::rects(QQuickTextDocument *in, int leaf, double from, double to) const {
    QVariantList found;
    if (!in || !in->textDocument() || !valid(leaf))
        return found;
    const int a = shownAt(leaf, from), b = shownAt(leaf, to);
    const QTextDocument &document = *in->textDocument();
    for (QTextBlock block = document.findBlock(a); a < b && block.isValid() && block.position() < b; block = block.next()) {
        const QTextLayout *layout = block.layout();
        for (int i = 0; i < layout->lineCount(); ++i) {
            const QTextLine line = layout->lineAt(i);
            const int start = std::max(a - block.position(), line.textStart());
            const int end = std::min(b - block.position(), line.textStart() + line.textLength());
            if (start >= end)
                continue;
            // By what is drawn: with both writing directions on a line, a stretch
            // of text can be in several places.
            QVector<QRectF> pieces;
            for (const QGlyphRun &run : line.glyphRuns(start, end - start)) {
                const auto places = run.positions();
                const auto advances = run.rawFont().advancesForGlyphIndexes(run.glyphIndexes());
                qreal left = 1e9, right = -1e9;
                for (qsizetype g = 0; g < places.size(); ++g) {
                    left = std::min(left, places[g].x());
                    right = std::max(right, places[g].x() + advances.value(g).x());
                }
                if (right > left)
                    pieces << QRectF(left, line.y(), right - left, line.height());
            }
            std::sort(pieces.begin(), pieces.end(), [](const QRectF &x, const QRectF &y) { return x.left() < y.left(); });
            QRectF whole;
            for (const QRectF &piece : std::as_const(pieces)) {
                if (!whole.isNull() && piece.left() > whole.right() + 1.5) {
                    found << whole.translated(layout->position());
                    whole = piece;
                } else
                    whole = whole.isNull() ? piece : whole.united(piece);
            }
            if (!whole.isNull())
                found << whole.translated(layout->position());
        }
    }
    return found;
}
