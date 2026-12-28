#pragma once
#include <QByteArrayList>
#include <QJsonObject>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QQuickWindow>
#include <QRectF>
#include <QTimer>
#include <QVariantMap>
#include <functional>

class QScreen;

// Where the compact window is and how big it is.
//
// It is an ordinary window, so the desktop does the moving: it can be covered, snapped
// and tiled like any other. A Wayland window can't say where it wants to be, though, so
// on Hyprland its place is asked for over Hyprland's own socket. Every failure there is
// silent and leaves the window where the desktop put it.
class Panel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QQuickWindow *window MEMBER m_window WRITE setWindow)
    // Hyprland's socket, empty elsewhere.
    Q_PROPERTY(QString socket MEMBER m_socket)
    // Within the space the bar and a titlebar leave.
    Q_PROPERTY(QRectF place READ place NOTIFY placeChanged)
    // The grip belongs in the lower corner with room to grow.
    Q_PROPERTY(bool gripLeft READ gripLeft NOTIFY placeChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    // Remembered places, one for each screen.
    Q_PROPERTY(QVariantMap places MEMBER m_places NOTIFY placesChanged)
public:
    explicit Panel(QObject *parent = nullptr);
    void setWindow(QQuickWindow *window);
    QRectF place() const { return m_place; }
    bool gripLeft() const { return m_gripLeft; }
    bool busy() const { return m_drag == Dragging; }
    Q_INVOKABLE void open();
    Q_INVOKABLE void close();
    // To the front, on the workspace in use. With toggle it is dismissed if it is there already.
    Q_INVOKABLE void front(bool toggle);
    // Points are in the window. No edges moves it.
    Q_INVOKABLE void press(QPointF point, int edges, bool finger);
    Q_INVOKABLE bool drag(QPointF point);
    Q_INVOKABLE void release();
    Q_INVOKABLE void nudge(qreal x, qreal y);
    Q_INVOKABLE void grow(qreal width, qreal height);
    Q_INVOKABLE void reset();
    static QRectF settle(QRectF place, QRectF area);
    static QRectF recall(const QVariantMap &saved, QRectF area);
    static QRectF initial(QRectF area);
signals:
    void dismissed();
    void placeChanged();
    void placesChanged();
    void busyChanged();
protected:
    bool eventFilter(QObject *object, QEvent *event) override;
private:
    enum Drag { Idle, Pressed, Dragging };
    struct Desk;
    using Then = std::function<void(const Desk &)>;
    void ask(const QByteArray &request, std::function<void(const QByteArray &)> then, bool wait = false);
    void look(Then then, bool wait = false);
    void tell(const QByteArrayList &orders);
    QByteArrayList orders(QRectF place) const;
    QByteArrayList raise() const;
    void enter(const QJsonObject &monitor, double bar);
    void show();
    void resized();
    void shown();
    void place(QRectF place);
    void put(QRectF place);
    void setDrag(Drag drag);
    void send();
    void glide(bool on);
    void remember();
    void follow();
    void rescue();
    QString key() const;
    QRectF area() const { return {QPointF(), m_area.size()}; }

    QPointer<QQuickWindow> m_window;
    QPointer<QScreen> m_screen;
    QTimer m_save;
    QVariantMap m_places;
    QString m_socket;
    QByteArray m_address;
    // Where the area is on the desktop. Places are within it.
    QRectF m_area, m_place, m_from;
    QPointF m_start;
    // The size it has when no one else has given it one.
    QSizeF m_own;
    int m_edges = 0, m_shown = 0, m_steps = 0;
    Drag m_drag = Idle;
    bool m_gripLeft = false, m_finger = false, m_lua = false, m_opening = false, m_closing = false;
    bool m_hand = false, m_snapped = false, m_sending = false, m_late = false;
};
