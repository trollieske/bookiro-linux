#include "hands.h"
#include <QEvent>
#include <QKeyEvent>
#include <QQuickWindow>

void Hands::itemChange(ItemChange change, const ItemChangeData &data) {
    if (change == ItemSceneChange) {
        if (stage) stage->removeEventFilter(this);
        stage = data.window;
        if (stage) stage->installEventFilter(this);
    }
    QQuickItem::itemChange(change, data);
}

bool Hands::eventFilter(QObject *object, QEvent *event) {
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::MouseButtonPress:
    case QEvent::MouseMove:
    case QEvent::Wheel:
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TabletPress:
    case QEvent::TabletMove: emit moved(); break;
    default: break;
    }
    return QQuickItem::eventFilter(object, event);
}

void EnterKey::itemChange(ItemChange change, const ItemChangeData &data) {
    if (change == ItemSceneChange) {
        if (stage) stage->removeEventFilter(this);
        stage = data.window;
        if (stage) stage->installEventFilter(this);
    }
    QQuickItem::itemChange(change, data);
}

bool EnterKey::eventFilter(QObject *, QEvent *event) {
    if (event->type() != QEvent::KeyPress || !stage) return false;
    const auto *key = static_cast<QKeyEvent *>(event);
    if (key->key() != Qt::Key_Return && key->key() != Qt::Key_Enter) return false;
    if (key->modifiers() & ~Qt::KeypadModifier) return false;
    QQuickItem *at = stage->activeFocusItem();
    if (!at || !at->isEnabled()) return false;
    // In a list it is the row the arrows have come to.
    auto *row = at->inherits("QQuickListView") ? at->property("currentItem").value<QQuickItem *>() : nullptr;
    if (row && row->isEnabled() && row->inherits("QQuickItemDelegate")) at = row;
    if (at->inherits("QQuickAbstractButton")) {
        // Held down it chooses once.
        if (!key->isAutoRepeat()) QMetaObject::invokeMethod(at, "click");
        return true;
    }
    // A closed list opens. An open one has the keyboard itself.
    auto *popup = at->inherits("QQuickComboBox") ? at->property("popup").value<QObject *>() : nullptr;
    if (!popup || popup->property("visible").toBool()) return false;
    if (!key->isAutoRepeat()) QMetaObject::invokeMethod(popup, "open");
    return true;
}
