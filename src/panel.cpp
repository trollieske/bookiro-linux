#include "panel.h"
#include <QCursor>
#include <QDeadlineTimer>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QScreen>
#include <cmath>

namespace {

// A quarter of a small screen, with a titlebar, is about 700x390.
const QSizeF least(340, 360);
const QSizeF usual(484, 674);
// What the window is called until it is found, so that no other is taken for it.
const QString maiden = "Bookiro compact";

bool wayland() { return QGuiApplication::platformName().startsWith("wayland"); }

QPointF point(const QJsonValue &pair) { return {pair[0].toDouble(), pair[1].toDouble()}; }

} // namespace

// What Hyprland answered.
struct Panel::Desk {
    QJsonArray monitors, clients;
    QJsonObject active;
    double bar = 0;

    QJsonObject focused() const {
        for (const QJsonValue monitor : monitors)
            if (monitor["focused"].toBool()) return monitor.toObject();
        return monitors.isEmpty() ? QJsonObject() : monitors[0].toObject();
    }
    QJsonObject monitor(const QJsonValue &id) const {
        for (const QJsonValue monitor : monitors)
            if (monitor["id"] == id) return monitor.toObject();
        return {};
    }
    QJsonObject own() const {
        for (const QJsonValue client : clients)
            if (client["pid"].toInteger() == QCoreApplication::applicationPid() && client["initialTitle"] == maiden) return client.toObject();
        return {};
    }
};

Panel::Panel(QObject *parent) : QObject(parent) {
    const auto session = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE");
    if (wayland() && !session.isEmpty())
        m_socket = QDir(qEnvironmentVariable("XDG_RUNTIME_DIR")).filePath("hypr/" + session + "/.socket.sock");
    qApp->installEventFilter(this);
    // A window from a screen that was pulled out may come beside the one that is left.
    connect(qApp, &QGuiApplication::screenRemoved, this, [this] {
        if (!m_socket.isEmpty()) QTimer::singleShot(500, this, &Panel::rescue);
    });
    m_save.setSingleShot(true);
    m_save.setInterval(300);
    connect(&m_save, &QTimer::timeout, this, [this] {
        // A desktop that snaps gives another size at once. A hand takes many small steps.
        const QSizeF size = m_window->size();
        if (m_hand || m_steps > 3) m_own = size;
        m_snapped = qAbs(size.width() - m_own.width()) > 2 || qAbs(size.height() - m_own.height()) > 2;
        m_hand = false;
        m_steps = 0;
        follow();
    });
}

void Panel::setWindow(QQuickWindow *window) {
    if (m_window == window) return;
    m_window = window;
    connect(window, &QWindow::widthChanged, this, &Panel::resized);
    connect(window, &QWindow::heightChanged, this, &Panel::resized);
    connect(window, &QWindow::activeChanged, this, &Panel::follow);
    connect(window, &QQuickWindow::frameSwapped, this, &Panel::shown, Qt::QueuedConnection);
}

bool Panel::eventFilter(QObject *object, QEvent *event) {
    // The desktop moves the window without a word. The pointer comes back to it after that.
    if (object == m_window && event->type() == QEvent::Enter) follow();
    // The last chance to see where it was left. Hidden, it does not keep the app from ending.
    if (object == qApp && event->type() == QEvent::Quit && m_window && m_window->isVisible()) {
        if (!m_socket.isEmpty()) look([this](const Desk &) { remember(); }, true);
        else if (m_save.isActive()) remember();
        m_save.stop();
        m_window->hide();
    }
    return QObject::eventFilter(object, event);
}

namespace {

// One request on a connection of its own, as Hyprland wants it. It has this long to connect
// and answer, however it divides that, and closes the connection when it has said it all.
// Anything late, cut short or longer than this counts as no answer.
constexpr int patience = 400;
constexpr qint64 longest = 4 * 1024 * 1024;

QByteArray whole(QLocalSocket *socket) {
    const bool ended = socket->isOpen() && socket->state() == QLocalSocket::UnconnectedState;
    return ended && socket->bytesAvailable() <= longest ? socket->readAll() : QByteArray();
}

} // namespace

void Panel::ask(const QByteArray &request, std::function<void(const QByteArray &)> then, bool wait) {
    auto *socket = new QLocalSocket(this);
    // Full, it takes in no more.
    socket->setReadBufferSize(longest + 1);
    if (wait) {
        const QDeadlineTimer end(patience);
        socket->connectToServer(m_socket);
        if (socket->waitForConnected(patience)) {
            socket->write(request);
            while (socket->state() == QLocalSocket::ConnectedState && socket->bytesAvailable() <= longest && !end.hasExpired())
                socket->waitForReadyRead(int(end.remainingTime()));
        }
        const auto reply = whole(socket);
        delete socket;
        then(reply);
        return;
    }
    const auto done = [socket, then] {
        if (socket->property("done").toBool()) return;
        socket->setProperty("done", true);
        const auto reply = whole(socket);
        socket->deleteLater();
        then(reply);
    };
    connect(socket, &QLocalSocket::connected, socket, [socket, request] { socket->write(request); });
    connect(socket, &QLocalSocket::disconnected, this, done);
    connect(socket, &QLocalSocket::errorOccurred, this, [done](QLocalSocket::LocalSocketError error) {
        // The end of an answer is told as an error first, while the connection still counts as open.
        if (error != QLocalSocket::PeerClosedError) done();
    });
    QTimer::singleShot(patience, socket, done);
    socket->connectToServer(m_socket);
}

void Panel::look(Then then, bool wait) {
    ask("[[BATCH]]j/monitors;j/clients;j/activewindow;j/getoption plugin:hyprbars:bar_height", [this, then](const QByteArray &reply) {
        QList<QJsonDocument> parts;
        for (qsizetype from = 0; from < reply.size();) {
            auto to = reply.indexOf("\n\n\n", from);
            if (to < 0) to = reply.size();
            parts << QJsonDocument::fromJson(reply.mid(from, to - from));
            from = to + 3;
        }
        parts.resize(4);
        const Desk desk{parts[0].array(), parts[1].array(), parts[2].object(), parts[3]["int"].toDouble()};
        const auto own = desk.own();
        const auto monitor = desk.monitor(own["monitor"]);
        if (!own.isEmpty() && !monitor.isEmpty() && m_window->isVisible()) {
            m_address = own["address"].toString().toLatin1();
            enter(monitor, own["floating"].toBool() ? desk.bar : 0);
            // Filling the screen for a while is not a size of its own.
            if (own["fullscreen"].toInt() || !own["floating"].toBool()) m_snapped = true;
            if (m_drag != Dragging) put({point(own["at"]) - m_area.topLeft(), QSizeF(own["size"][0].toDouble(), own["size"][1].toDouble())});
        }
        then(desk);
    }, wait);
}

void Panel::tell(const QByteArrayList &orders) {
    if (!m_address.isEmpty()) ask("[[BATCH]]" + orders.join(';'), [](const QByteArray &) {});
}

// Hyprland's orders have one form when it is set up in Lua and another when it isn't.
QByteArrayList Panel::orders(QRectF place) const {
    const auto at = (m_area.topLeft() + place.topLeft()).toPoint();
    const auto size = place.size().toSize();
    const auto pair = [](int x, int y, const char *between) { return QByteArray::number(x) + between + QByteArray::number(y); };
    if (m_lua)
        return {"dispatch hl.dsp.window.resize({ window = 'address:" + m_address + "', x = " + pair(size.width(), size.height(), ", y = ") + " })",
                "dispatch hl.dsp.window.move({ window = 'address:" + m_address + "', x = " + pair(at.x(), at.y(), ", y = ") + " })"};
    return {"dispatch resizewindowpixel exact " + pair(size.width(), size.height(), " ") + ",address:" + m_address,
            "dispatch movewindowpixel exact " + pair(at.x(), at.y(), " ") + ",address:" + m_address};
}

QByteArrayList Panel::raise() const {
    const auto window = "address:" + m_address;
    if (m_lua) return {"dispatch hl.dsp.focus({ window = '" + window + "' })", "dispatch hl.dsp.window.alter_zorder({ window = '" + window + "', mode = 'top' })"};
    return {"dispatch focuswindow " + window, "dispatch alterzorder top," + window};
}

// The space the bar leaves on a monitor, less the titlebar a floating window gets.
void Panel::enter(const QJsonObject &monitor, double bar) {
    const auto name = monitor["name"].toString();
    for (auto *screen : QGuiApplication::screens())
        if (screen->name() == name) m_screen = screen;
    const double scale = qMax(.1, monitor["scale"].toDouble(1));
    QSizeF size(std::round(monitor["width"].toDouble() / scale), std::round(monitor["height"].toDouble() / scale));
    if (monitor["transform"].toInt() % 2) size.transpose();
    const auto taken = monitor["reserved"];
    m_area = QRectF({monitor["x"].toDouble(), monitor["y"].toDouble()}, size)
                 .adjusted(taken[0].toDouble(), taken[1].toDouble() + bar, -taken[2].toDouble(), -taken[3].toDouble());
}

QRectF Panel::initial(QRectF area) {
    const QSizeF size(qMin(usual.width(), area.width() - 24), qMin(usual.height(), area.height() - 64));
    return settle({QPointF(area.width() - size.width() - 10, 8), size}, area);
}

// Whole, within the screen, and no smaller than it can be used.
QRectF Panel::settle(QRectF place, QRectF area) {
    const qreal width = std::round(qBound(qMin(least.width(), area.width()), place.width(), area.width()));
    const qreal height = std::round(qBound(qMin(least.height(), area.height()), place.height(), area.height()));
    return {std::round(qBound(0.0, place.x(), area.width() - width)), std::round(qBound(0.0, place.y(), area.height() - height)), width, height};
}

QRectF Panel::recall(const QVariantMap &saved, QRectF area) {
    QRectF place(saved["x"].toDouble(), saved["y"].toDouble(), saved["width"].toDouble(), saved["height"].toDouble());
    const qreal width = saved["areaWidth"].toDouble(), height = saved["areaHeight"].toDouble();
    for (const auto value : {place.x(), place.y(), place.width(), place.height(), width, height})
        if (!std::isfinite(value)) return initial(area);
    if (place.width() < 1 || place.height() < 1 || width < 1 || height < 1) return initial(area);
    // The screen has changed its size or scale. Stay by the edges it was near.
    if (place.center().x() > width / 2) place.translate(area.width() - width, 0);
    if (place.center().y() > height / 2) place.translate(0, area.height() - height);
    return settle(place, area);
}

QString Panel::key() const {
    if (!m_screen) return {};
    // Connectors are renamed when a dock is plugged in, a serial number stays.
    const auto serial = m_screen->serialNumber();
    return serial.isEmpty() ? m_screen->name() : m_screen->manufacturer() + ' ' + m_screen->model() + ' ' + serial;
}

void Panel::open() {
    m_closing = false;
    if (!m_window || m_window->isVisible() || m_opening) return;
    m_screen = wayland() ? nullptr : QGuiApplication::screenAt(QCursor::pos());
    if (!m_screen) m_screen = QGuiApplication::primaryScreen();
    if (!m_screen) return;
    m_area = m_screen->availableGeometry();
    if (m_socket.isEmpty()) {
        show();
        return;
    }
    m_opening = true;
    look([this](const Desk &desk) {
        if (desk.monitors.isEmpty()) {
            show();
            return;
        }
        enter(desk.focused(), desk.bar);
        const auto place = recall(m_places.value(key()).toMap(), area()).translated(m_area.topLeft()).toRect();
        // Told beforehand, Hyprland opens the window in its place. It is told again each
        // time, as it forgets when it reads its setup again.
        const auto rule = QString("eval hl.window_rule({ name = 'bookiro-compact', match = { class = '^bookiro$', initial_title = '^%1$' }, "
                                  "float = true, size = '%2 %3', move = '%4 %5' })")
                              .arg(maiden).arg(place.width()).arg(place.height());
        const auto monitor = desk.focused();
        ask(rule.arg(place.x() - monitor["x"].toInt()).arg(place.y() - monitor["y"].toInt()).toUtf8(), [this](const QByteArray &reply) {
            m_lua = reply.startsWith("ok");
            show();
        });
    });
}

void Panel::show() {
    const bool late = std::exchange(m_opening, false) && m_closing;
    m_closing = false;
    if (late || !m_screen || m_window->isVisible()) return;
    m_shown = 0;
    m_address.clear();
    m_window->setScreen(m_screen);
    put(recall(m_places.value(key()).toMap(), area()));
    m_own = m_place.size();
    m_snapped = m_hand = false;
    const QSize size = m_place.size().toSize();
    m_window->setMinimumSize(least.toSize());
    if (wayland()) {
        // A tiling desktop floats a window that comes in one size only.
        m_window->setMinimumSize(size);
        m_window->setMaximumSize(size);
        m_window->resize(size);
    } else {
        m_window->setGeometry(m_place.translated(m_area.topLeft()).toRect());
    }
    if (!m_socket.isEmpty()) m_window->setTitle(maiden);
    m_window->show();
}

void Panel::shown() {
    if (m_shown == 2 || !m_window || ++m_shown < 2) return;
    m_window->setMinimumSize(least.toSize());
    m_window->setMaximumSize({16777215, 16777215});
    if (m_socket.isEmpty()) return;
    m_window->setTitle("Bookiro");
    const QRectF meant = m_place;
    look([this, meant](const Desk &desk) {
        const auto own = desk.own();
        if (own.isEmpty()) return;
        QByteArrayList orders;
        if (m_place != meant) orders = this->orders(meant);
        // Omarchy tiles the windows its floating workspaces floated when that ends.
        // This one floats on its own account.
        if (m_lua) orders << "dispatch hl.dsp.window.tag({ window = 'address:" + m_address + "', tag = '-omarchy-mode-floated' })";
        // One that was started from the bar may be shown behind the window in use.
        if (own["address"] != desk.active["address"]) orders += raise();
        if (!orders.isEmpty()) tell(orders);
        put(meant);
    });
}

void Panel::close() {
    m_closing = m_opening;
    if (!m_window || !m_window->isVisible() || m_closing) return;
    const bool changed = m_save.isActive();
    m_save.stop();
    if (m_socket.isEmpty()) {
        if (changed) remember();
        m_window->hide();
        return;
    }
    m_closing = true;
    look([this](const Desk &) {
        if (!std::exchange(m_closing, false)) return;
        remember();
        m_window->hide();
    });
}

void Panel::front(bool toggle) {
    if (m_socket.isEmpty()) {
        if (toggle) emit dismissed();
        else m_window->requestActivate();
        return;
    }
    look([this, toggle](const Desk &desk) {
        const auto own = desk.own(), monitor = desk.focused();
        const auto there = monitor["activeWorkspace"];
        // Hyprland is asked, as a click on the bar may have taken the keyboard. Then no window
        // is active, and the one in use before that counts.
        const bool active = desk.active.isEmpty() ? own["focusHistoryID"].toInt(1) == 0 : own["address"] == desk.active["address"];
        if (own.isEmpty() || (active && own["workspace"]["id"] == there["id"])) {
            if (toggle) emit dismissed();
            return;
        }
        QByteArrayList orders;
        const auto window = "address:" + m_address;
        if (own["workspace"]["id"] != there["id"]) {
            const auto id = there["id"].toInteger();
            const auto name = id > 0 ? QByteArray::number(id) : "name:" + there["name"].toString().toUtf8();
            orders << (m_lua ? "dispatch hl.dsp.window.move({ window = '" + window + "', workspace = '" + name + "', follow = false })"
                             : "dispatch movetoworkspacesilent " + name + ',' + window);
        }
        if (own["monitor"] != monitor["id"]) {
            enter(monitor, desk.bar);
            orders += this->orders(recall(m_places.value(key()).toMap(), area()));
        }
        tell(orders + raise());
    });
}

// Someone has resized the window: a hand by its edges, or the desktop.
void Panel::resized() {
    if (!m_window->isVisible() || m_shown < 2) return;
    if (m_socket.isEmpty() && m_window->visibility() != QWindow::Windowed) return;
    put({m_place.topLeft(), QSizeF(m_window->size())});
    ++m_steps;
    m_save.start();
}

// Sees where it is now.
void Panel::follow() {
    if (!m_window || !m_window->isVisible() || m_shown < 2 || m_drag == Dragging || m_closing || m_save.isActive()) return;
    if (!m_socket.isEmpty()) {
        look([this](const Desk &) { remember(); });
        return;
    }
    if (!wayland()) put({m_window->position() - m_area.topLeft(), m_place.size()});
    remember();
}

void Panel::rescue() {
    if (!m_window || !m_window->isVisible() || m_shown < 2 || busy() || m_closing) return;
    look([this](const Desk &desk) {
        if (desk.own().isEmpty() || area().contains(m_place)) return;
        place(recall(m_places.value(key()).toMap(), area()));
    });
}

void Panel::setDrag(Drag drag) {
    const bool was = busy();
    m_drag = drag;
    if (was != busy()) emit busyChanged();
}

void Panel::put(QRectF place) {
    // The grip stays under the finger until it lets go.
    const bool left = m_drag == Dragging ? m_gripLeft : place.center().x() > m_area.width() / 2;
    if (m_place == place && m_gripLeft == left) return;
    m_place = place;
    m_gripLeft = left;
    emit placeChanged();
}

// Moves what is on the screen as well.
void Panel::place(QRectF place) {
    m_hand = true;
    m_snapped = false;
    m_own = place.size();
    put(place);
    if (!m_socket.isEmpty()) tell(orders(place));
    else if (wayland()) m_window->resize(place.size().toSize());
    else m_window->setGeometry(place.translated(m_area.topLeft()).toRect());
}

// A half of the screen that another program gave it is not the size to come back to.
void Panel::remember() {
    if (!m_screen || m_snapped || m_place.isEmpty()) return;
    const QVariantMap place{{"x", m_place.x()}, {"y", m_place.y()}, {"width", m_place.width()}, {"height", m_place.height()},
                            {"areaWidth", m_area.width()}, {"areaHeight", m_area.height()}};
    if (m_places.value(key()).toMap() == place) return;
    m_places[key()] = place;
    emit placesChanged();
}

void Panel::press(QPointF point, int edges, bool finger) {
    if (!m_window) return;
    m_edges = edges;
    m_start = point;
    // Hyprland moves a window by a button that is held, and a finger holds none.
    m_finger = finger && !m_socket.isEmpty();
    m_from = {};
    setDrag(Pressed);
    if (m_finger) look([this](const Desk &) { m_from = m_place; });
}

// True once the window is on its way.
bool Panel::drag(QPointF point) {
    const auto by = point - m_start;
    if (m_drag == Idle || (m_drag == Pressed && by.manhattanLength() < 6)) return false;
    if (!m_finger) {
        setDrag(Idle);
        m_hand = m_edges;
        if (m_edges) m_window->startSystemResize(Qt::Edges(m_edges));
        else m_window->startSystemMove();
        return true;
    }
    if (m_from.isEmpty()) return false;
    if (m_drag == Pressed) {
        setDrag(Dragging);
        glide(false);
    }
    // Hyprland counts a finger from where the window was when it came down.
    const QRectF area = this->area();
    QRectF place = m_from;
    if (m_edges & Qt::LeftEdge) place.setLeft(qMax(0.0, qMin(place.left() + by.x(), place.right() - least.width())));
    if (m_edges & Qt::RightEdge) place.setRight(qMin(area.width(), qMax(place.right() + by.x(), place.left() + least.width())));
    if (m_edges & Qt::TopEdge) place.setTop(qMax(0.0, qMin(place.top() + by.y(), place.bottom() - least.height())));
    if (m_edges & Qt::BottomEdge) place.setBottom(qMin(area.height(), qMax(place.bottom() + by.y(), place.top() + least.height())));
    if (!m_edges) place.translate(by);
    place = settle(place, area);
    if (m_edges) {
        m_own = place.size();
        m_hand = true;
        m_snapped = false;
    }
    put(place);
    send();
    return true;
}

// One order at a time, and always the newest place.
void Panel::send() {
    m_late = m_sending;
    if (m_sending) return;
    m_sending = true;
    ask("[[BATCH]]" + orders(m_place).join(';'), [this](const QByteArray &) {
        m_sending = false;
        if (m_late) send();
        else if (m_drag != Dragging) glide(true);
    });
}

// Hyprland lets a window glide to a new place, too slowly for one held by a finger.
void Panel::glide(bool on) {
    const QByteArray still = on ? "0" : "1";
    tell({m_lua ? "dispatch hl.dsp.window.set_prop({ window = 'address:" + m_address + "', prop = 'no_anim', value = '" + still + "' })"
                : "dispatch setprop address:" + m_address + " no_anim " + still});
}

void Panel::release() {
    const bool moved = busy();
    setDrag(Idle);
    if (!moved) return;
    if (!m_sending) glide(true);
    remember();
}

void Panel::nudge(qreal x, qreal y) {
    const auto go = [=, this] {
        place(settle(m_place.translated(x, y), area()));
        remember();
    };
    if (m_socket.isEmpty()) go();
    else look([go](const Desk &) { go(); });
}

// Grows away from the nearest side, so a panel by the right edge stays there.
void Panel::grow(qreal width, qreal height) {
    const auto go = [=, this] {
        const QRectF area = this->area();
        const QSizeF size(qBound(qMin(least.width(), area.width()), m_place.width() + width, area.width()),
                          qBound(qMin(least.height(), area.height()), m_place.height() + height, area.height()));
        const qreal x = m_gripLeft ? m_place.right() - size.width() : m_place.x();
        place(settle({QPointF(x, m_place.y()), size}, area));
        remember();
    };
    if (m_socket.isEmpty()) go();
    else look([go](const Desk &) { go(); });
}

void Panel::reset() {
    setDrag(Idle);
    const auto go = [this] {
        place(initial(area()));
        remember();
    };
    if (m_socket.isEmpty()) go();
    else look([go](const Desk &) { go(); });
}
