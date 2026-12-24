import QtQuick
import Quickshell
import qs.Ui
import qs.Commons

BarWidget {
    id: root
    moduleName: "io.github.trollieske.bookiro"
    implicitWidth: button.implicitWidth
    implicitHeight: button.implicitHeight
    Translations { id: strings; directory: Qt.resolvedUrl("i18n") }
    WidgetButton {
        id: button
        anchors.fill: parent
        bar: root.bar
        text: ""
        tooltipText: strings.t("open")
        onPressed: mouseButton => {
            if (mouseButton === Qt.RightButton)
                Quickshell.execDetached(["dbus-send", "--session", "--type=method_call", "--dest=org.mpris.MediaPlayer2.bookiro", "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.PlayPause"])
            else if (mouseButton === Qt.MiddleButton)
                Quickshell.execDetached(["omarchy-launch-or-focus", "^bookiro$", "--", "bookiro"])
            else
                Quickshell.execDetached(["bookiro", "--compact"])
        }
    }
}
