#pragma once
#include <QFont>
#include <QObject>
#include <QQuickTextDocument>
#include <QSharedPointer>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>
#include <QVariantList>
#include <QVector>

#include <atomic>
#include <functional>

class QTextDocument;

// Divides a book into pages. The text arrives in parts of a few thousand letters
// that may end in the middle of a sentence, so the parts of one chapter are joined
// again and flow from page to page. A place is a letter counted from the start of
// the book ("raw"), or a part and a letter in it, which is what is saved. Pages
// follow from the type and the size of the paper, and are never saved.
//
// The same function fills the document that is measured and the one that is
// shown, so a line can't break differently on the page than when it was counted.
class Paginator : public QObject {
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    Q_PROPERTY(bool counted READ counted NOTIFY changed)
    Q_PROPERTY(int total READ total NOTIFY changed)
    // Changes whenever the pages are other pages than before.
    Q_PROPERTY(int edition READ edition NOTIFY changed)
    Q_PROPERTY(double measure READ measure NOTIFY changed)
    Q_PROPERTY(bool rtl READ rtl NOTIFY bookChanged)
public:
    // One chapter's pages are numbered from 0. Page p of chapter s is the leaf
    // s * chapterSpan + p, and -1 is no page at all.
    static constexpr int chapterSpan = 1 << 16;

    struct Span { qsizetype from, to; int kind; };
    struct Book {
        QString text;
        QVector<qsizetype> parts;     // where each part begins, and the end
        QVector<qsizetype> chapters;  // the same for chapters
        QVector<qsizetype> joins;     // a space was lost here between two parts
        QVector<Span> spans;
        QStringList images;
        QVector<QSize> sizes;
        bool prose = false;           // paragraphs are known, from HTML
        bool rtl = false;
    };
    struct Style {
        QFont font;
        qreal leading = 1.45;
        qreal width = 0, height = 0;
        bool operator==(const Style &o) const {
            return font == o.font && leading == o.leading && width == o.width && height == o.height;
        }
    };
    struct Page { qsizetype from, to; };  // what is shown, without blank lines at the ends
    struct Chapter { QVector<Page> pages; bool complete = false; };

    explicit Paginator(QObject *parent = nullptr);
    ~Paginator() override;

    int edition() const { return *generation; }
    double measure() const { return style.width; }
    int revision() const { return turnOfEvents; }
    bool counted() const { return book && known == chapters.size(); }
    int total() const;
    bool rtl() const { return book && book->rtl; }

    // files tells which chapter each part is from, styles are [part, from, to, kind]
    // with kind 1-6 for a heading, 7 for italic and 8 for bold.
    Q_INVOKABLE void setBook(const QStringList &parts, const QVariantList &files, const QVariantList &styles,
                             const QStringList &images, bool prose);
    // The place that is laid out first. Everything is counted anew, off this thread.
    Q_INVOKABLE void layout(const QFont &font, qreal leading, qreal width, qreal height, int sides, double at);

    Q_INVOKABLE double raw(int part, double letter) const;
    Q_INVOKABLE int part(double raw) const;
    Q_INVOKABLE int letter(double raw) const;

    // The leaf with this letter, or -1 until it is laid out.
    Q_INVOKABLE int leafAt(double raw) const;
    // Lays out the letter's chapter now if it hasn't been.
    Q_INVOKABLE int leafNow(double raw);
    // The first leaf of the opening after or before this one, -1 past the covers.
    // Without waiting it is also -1 while that chapter is being laid out.
    Q_INVOKABLE int step(int leaf, int direction, bool wait = true);
    Q_INVOKABLE bool has(int leaf) const;
    Q_INVOKABLE double from(int leaf) const;
    Q_INVOKABLE double to(int leaf) const;
    // Where the chapter of this leaf begins and ends.
    Q_INVOKABLE double chapterFrom(int leaf) const;
    Q_INVOKABLE double chapterTo(int leaf) const;
    // Counted from 1. An estimate until every chapter before it is counted.
    Q_INVOKABLE int number(int leaf) const;
    // The leaf with this number, or -1 until every chapter before it is counted.
    Q_INVOKABLE int leafWith(int number) const;

    // Puts a leaf's text into a TextEdit. Returns the pictures on it.
    Q_INVOKABLE QVariantList show(QQuickTextDocument *into, int leaf) const;
    Q_INVOKABLE double rawAt(int leaf, int shown) const;
    Q_INVOKABLE int shownAt(int leaf, double raw) const;
    // Rectangles behind a stretch of text.
    Q_INVOKABLE QVariantList rects(QQuickTextDocument *in, int leaf, double from, double to) const;

    static Chapter paginate(const Book &book, const Style &style, int chapter, const std::function<bool(const Chapter &)> &soFar);
    static void fill(QTextDocument &document, const Book &book, const Style &style, qsizetype from, qsizetype to);

signals:
    void bookChanged();
    void changed();

private:
    void start(int chapter, qsizetype until, int priority);
    void take(int chapter, const Chapter &found);
    void background();
    int chapterOf(qsizetype raw) const;
    bool valid(int leaf) const;
    QSharedPointer<const Book> book;
    Style style;
    int sides = 1;
    QVector<Chapter> chapters;
    int known = 0, turnOfEvents = 0;
    qsizetype place = 0;
    QSharedPointer<std::atomic<int>> generation;
    QThreadPool pool;
    QTimer later, tell;
};
