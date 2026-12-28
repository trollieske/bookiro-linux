import QtQuick
import QtQuick.Controls.Material
import Bookiro

// The introduction on the graphics chip, in a window that is never shown:
//   tests/gpu/run tests/gpu/welcome.qml --size 1100x780 --length 9000 --shot 500,1500,2000,4600,5200
//   and --do "400:sheet.index = 2" for another scene
Item {
    id: scene
    Material.theme: main.Material.theme
    Material.accent: main.Material.accent
    Material.foreground: main.Material.foreground
    Material.background: main.Material.background
    property alias main: main
    property var sheet: null
    Main {
        id: main
        visible: false
        motion: 1
        muteForTest: true
    }
    Rectangle { anchors.fill: parent; color: main.color }
    Component.onCompleted: {
        const made = Qt.createComponent("qrc:/Bookiro/Welcome.qml");
        sheet = made.createObject(scene, { app: main, parent: scene });
        sheet.Material.theme = Qt.binding(() => main.Material.theme);
        sheet.Material.foreground = Qt.binding(() => main.Material.foreground);
        sheet.open();
    }
}
