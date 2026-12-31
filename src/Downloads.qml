import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// All that is on its way here, from servers, podcasts and torrents, and what became of it.
Item {
    id: pile
    property var app
    property var desk
    signal closeRequested
    readonly property bool bare: !desk.line.count && !app.pending.length
    implicitHeight: column.implicitHeight
    function settle() {
        list.forceActiveFocus();
    }
    function size(bytes) {
        return Qt.locale().formattedDataSize(bytes, 1, Locale.DataSizeTraditionalFormat);
    }
    // What a line does when it is chosen.
    function use(row) {
        if (row.state === "fail")
            desk.retry(row.number);
        else if (row.state === "done") {
            const book = row.key ? backend.library.find(other => other.key === row.key || other.kind === 2 && pile.app.kept(other) === row.key) : null;
            if (book) {
                closeRequested();
                pile.app.openFetched(book);
            }
        } else if (row.state === "wait")
            desk.hurry(row.number);
    }

    component Words: Label {
        textFormat: Text.PlainText
        elide: Text.ElideRight
        color: pile.app.ink
    }
    component Press: AbstractButton {
        id: press
        property string glyph: ""
        property string tip: ""
        // A click leaves the keyboard with the list.
        focusPolicy: Qt.TabFocus
        implicitHeight: 44
        implicitWidth: Math.max(44, inside.implicitWidth + 20)
        hoverEnabled: true
        opacity: enabled ? 1 : 0.4
        Accessible.name: tip || text
        ToolTip.visible: !!tip && visible && hovered && !pile.app.touched
        ToolTip.delay: 500
        ToolTip.text: tip
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        background: Rectangle {
            radius: 8
            color: press.hovered || press.down ? Qt.alpha(pile.app.ink, 0.08) : "transparent"
            border.width: press.visualFocus ? 2 : 0
            border.color: pile.app.lime
        }
        contentItem: Item {
            implicitWidth: inside.implicitWidth
            Row {
                id: inside
                anchors.centerIn: parent
                spacing: 8
                Text {
                    visible: !!press.glyph
                    anchors.verticalCenter: parent.verticalCenter
                    text: press.glyph
                    textFormat: Text.PlainText
                    font.family: pile.app.icons
                    font.pixelSize: 19
                    color: pile.app.ink
                }
                Words {
                    visible: !!press.text
                    anchors.verticalCenter: parent.verticalCenter
                    text: press.text
                    font.pixelSize: 14
                }
            }
        }
    }
    component Bar: Rectangle {
        id: bar
        property real share: 0
        implicitHeight: 4
        radius: 2
        color: pile.app.line
        Rectangle {
            height: parent.height
            radius: 2
            color: pile.app.lime
            width: parent.width * bar.share
        }
    }

    ColumnLayout {
        id: column
        anchors.fill: parent
        spacing: 8
        RowLayout {
            Layout.fillWidth: true
            spacing: 2
            Words {
                Layout.fillWidth: true
                Layout.leftMargin: 6
                text: qsTr("Downloads")
                font.pixelSize: 22
            }
            Press {
                objectName: "downloadsPause"
                visible: !pile.desk.idle
                glyph: pile.desk.paused ? "\u{F040A}" : "\u{F03E4}"
                text: pile.width < 420 ? "" : pile.desk.paused ? qsTr("Resume") : qsTr("Pause")
                tip: pile.desk.paused ? qsTr("Resume the downloads") : qsTr("Pause the downloads")
                onClicked: pile.desk.paused ? pile.desk.resume() : pile.desk.pause()
            }
            Press {
                objectName: "downloadsClose"
                glyph: "\u{F0156}"
                tip: qsTr("Close")
                onClicked: pile.closeRequested()
            }
        }
        ColumnLayout {
            visible: !pile.desk.idle
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            spacing: 7
            Words {
                objectName: "downloadsSum"
                Layout.fillWidth: true
                text: pile.app.downloadWords
                font.pixelSize: 13
                color: pile.app.faint
            }
            Bar {
                Layout.fillWidth: true
                share: pile.desk.share
            }
        }
        ListView {
            id: list
            objectName: "downloadList"
            visible: count > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: contentHeight
            Layout.minimumHeight: Math.min(contentHeight, 90)
            clip: true
            spacing: 2
            activeFocusOnTab: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            model: pile.desk.line
            Keys.onReturnPressed: if (currentItem) currentItem.click()
            Keys.onEnterPressed: if (currentItem) currentItem.click()
            Keys.onDeletePressed: if (currentItem) pile.desk.drop(currentItem.number)
            delegate: AbstractButton {
                id: row
                required property int index
                required property int number
                required property string name
                required property string server
                required property bool many
                // Hides the state a button has of its own.
                required property var model
                readonly property string stage: model.state
                readonly property real share: model.size > 0 ? Math.min(1, model.bytes / model.size) : model.count > 1 ? model.done / model.count : 0
                readonly property bool current: ListView.isCurrentItem && ListView.view.activeFocus
                readonly property string about: {
                    const m = model;
                    const files = many && m.count > 1 ? qsTr("%1 of %2").arg(m.done).arg(m.count) : "";
                    if (stage === "look")
                        return qsTr("Looking through the folder…  %1").arg(m.count || "");
                    if (stage === "fail")
                        return [files, m.why].filter(Boolean).join("  ·  ");
                    if (stage === "done")
                        return [m.why || qsTr("Downloaded"), many && m.count > 1 ? qsTr("%n files", "", m.count) : "", m.size > 0 ? pile.size(m.size) : ""].filter(Boolean).join("  ·  ");
                    const got = m.size > 0 ? (m.bytes > 0 ? pile.size(m.bytes) + " / " : "") + pile.size(m.size) : m.bytes > 0 ? pile.size(m.bytes) : "";
                    if (stage === "wait")
                        return [pile.desk.paused ? qsTr("Paused") : pile.desk.resting ? qsTr("The server doesn't answer. Trying again soon") : qsTr("Waiting"), files, got].filter(Boolean).join("  ·  ");
                    return [files, got, m.rate > 0 ? pile.size(m.rate) + "/s" : ""].filter(Boolean).join("  ·  ") || qsTr("Starting…");
                }
                width: ListView.view.width
                implicitHeight: 64
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                text: name
                Accessible.name: name + ", " + about
                onClicked: {
                    list.currentIndex = index;
                    pile.use(model);
                }
                background: Rectangle {
                    radius: 8
                    color: row.hovered || row.down ? Qt.alpha(pile.app.lime, 0.08) : "transparent"
                    border.width: row.current ? 2 : 0
                    border.color: pile.app.lime
                }
                contentItem: RowLayout {
                    spacing: 10
                    Text {
                        Layout.leftMargin: 8
                        Layout.preferredWidth: 26
                        horizontalAlignment: Text.AlignHCenter
                        text: ({ look: "\u{F024B}", wait: "\u{F0150}", run: "\u{F01DA}", done: "\u{F012C}", fail: "\u{F0026}" })[row.stage] || ""
                        textFormat: Text.PlainText
                        font.family: pile.app.icons
                        font.pixelSize: 21
                        color: row.stage === "run" || row.stage === "fail" ? pile.app.lime : pile.app.faint
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 3
                        Words {
                            Layout.fillWidth: true
                            text: row.name
                            font.pixelSize: 15
                            elide: Text.ElideMiddle
                        }
                        Words {
                            Layout.fillWidth: true
                            text: row.about
                            font.pixelSize: 13
                            color: row.stage === "fail" ? pile.app.lime : pile.app.faint
                        }
                        Bar {
                            visible: row.stage === "run" && row.share > 0
                            Layout.fillWidth: true
                            share: row.share
                        }
                    }
                    Press {
                        visible: row.stage === "fail"
                        focusPolicy: Qt.NoFocus
                        glyph: "\u{F0450}"
                        tip: qsTr("Try again")
                        onClicked: pile.desk.retry(row.number)
                    }
                    Press {
                        visible: row.stage === "wait" && pile.desk.turn >= 0 && pile.desk.waiting[0]?.ask !== row.number
                        focusPolicy: Qt.NoFocus
                        glyph: "\u{F005D}"
                        tip: qsTr("Get this first")
                        onClicked: pile.desk.hurry(row.number)
                    }
                    Press {
                        focusPolicy: Qt.NoFocus
                        glyph: "\u{F0156}"
                        tip: row.stage === "done" || row.stage === "fail" ? qsTr("Remove from the list") : qsTr("Cancel")
                        onClicked: pile.desk.drop(row.number)
                    }
                }
            }
        }
        Flow {
            Layout.fillWidth: true
            visible: pile.desk.line.count > 0 && (pile.desk.broken > 0 || pile.desk.finished > 0)
            spacing: 4
            Press {
                objectName: "downloadsRetry"
                visible: pile.desk.broken > 1
                glyph: "\u{F0450}"
                text: qsTr("Try all again")
                onClicked: pile.desk.retryAll()
            }
            Press {
                objectName: "downloadsClear"
                glyph: "\u{F00E2}"
                text: qsTr("Clear finished")
                onClicked: pile.desk.clear()
            }
        }
        // Torrents have a queue of their own, and are started by hand.
        ColumnLayout {
            visible: pile.app.pending.length > 0
            Layout.fillWidth: true
            Layout.leftMargin: 6
            spacing: 2
            Words {
                Layout.fillWidth: true
                Layout.topMargin: 6
                text: "BitTorrent" + (pile.app.transfer ? "  ·  " + pile.app.transfer : "")
                font.pixelSize: 14
                font.bold: true
            }
            Repeater {
                model: pile.app.pending
                Words {
                    required property string modelData
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    verticalAlignment: Text.AlignVCenter
                    text: modelData.startsWith("magnet:") ? "Magnet · " + modelData.slice(20, 40) : modelData.split("/").pop()
                }
            }
            Row {
                spacing: 4
                Press {
                    text: pile.app.transfer ? qsTr("Pause") : qsTr("Resume")
                    onClicked: pile.app.transfer ? backend.stopTransfer() : pile.app.runNext()
                }
                Press {
                    objectName: "dropTransfer"
                    visible: !pile.app.transfer
                    text: qsTr("Remove from queue")
                    onClicked: pile.app.forgetTransfer()
                }
            }
        }
        ColumnLayout {
            visible: pile.bare
            Layout.fillWidth: true
            Layout.margins: 6
            spacing: 14
            Words {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                color: pile.app.faint
                text: qsTr("Nothing is being downloaded. Choose several books at once if you like. They are fetched side by side, and you can go on reading meanwhile.")
            }
            Press {
                objectName: "downloadsServers"
                glyph: "\u{F048B}"
                text: qsTr("Browse a server")
                onClicked: {
                    pile.closeRequested();
                    pile.app.browseServer("");
                }
            }
        }
        Item {
            visible: !list.visible
            Layout.fillHeight: true
        }
    }
}
