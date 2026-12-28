#pragma once
#include <QPointer>
#include <QQuickItem>

// Tells when someone does anything at all in the window it is in: a key, the
// mouse, a finger or a pen. It only looks on, and takes nothing from anyone.
class Hands : public QQuickItem {
    Q_OBJECT
public:
    bool eventFilter(QObject *object, QEvent *event) override;
signals:
    void moved();
protected:
    void itemChange(ItemChange change, const ItemChangeData &data) override;
private:
    QPointer<QQuickWindow> stage;
};

// Enter, the keypad's too, chooses the button or the row that has the keyboard, as the
// space bar does. Qt gives a button the space bar only.
class EnterKey : public QQuickItem {
    Q_OBJECT
public:
    bool eventFilter(QObject *object, QEvent *event) override;
protected:
    void itemChange(ItemChange change, const ItemChangeData &data) override;
private:
    QPointer<QQuickWindow> stage;
};
