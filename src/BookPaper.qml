import QtQuick

// The surface of a page: its colour, the shade towards the spine, the slight
// rise beside it and the tooth of the paper. One pass, drawn once.
Item {
    id: sheet
    property color paper: "#fafafa"
    // -1 lies to the left of the spine, 1 to the right. 0 is a loose sheet.
    property int side: 1
    // Outside it the paper is see-through, in a picture of the page as well.
    property real corner: 5
    readonly property real bright: 0.299 * paper.r + 0.587 * paper.g + 0.114 * paper.b

    function lit(share) {
        const d = share * width, g = Math.max(9, Math.min(46, width * 0.075));
        const far = Math.max(0, Math.min(1, (share - 0.55) / 0.45));
        const times = 1 - (0.55 - 0.21 * bright) * Math.exp(-d / (g * 0.42)) - 0.014 * far * far * (3 - 2 * far);
        const plus = (0.020 - 0.012 * bright) * Math.exp(-Math.pow((d - 1.7 * g) / (1.15 * g), 2));
        return Qt.rgba(paper.r * Math.pow(times, 0.86) + plus, paper.g * times + plus, paper.b * Math.pow(times, 1.18) + plus, 1);
    }
    // For the software renderer, and should the shader not load.
    Loader {
        anchors.fill: parent
        active: surface.status !== Loader.Ready || surface.item.status === ShaderEffect.Error
        sourceComponent: sheet.side ? shaded : flat
    }
    Component {
        id: flat
        Rectangle { color: sheet.paper }
    }
    Component {
        id: shaded
        Rectangle {
            rotation: sheet.side < 0 ? 180 : 0
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0; color: sheet.lit(0) }
                GradientStop { position: 0.015; color: sheet.lit(0.015) }
                GradientStop { position: 0.03; color: sheet.lit(0.03) }
                GradientStop { position: 0.055; color: sheet.lit(0.055) }
                GradientStop { position: 0.09; color: sheet.lit(0.09) }
                GradientStop { position: 0.14; color: sheet.lit(0.14) }
                GradientStop { position: 0.22; color: sheet.lit(0.22) }
                GradientStop { position: 0.55; color: sheet.lit(0.55) }
                GradientStop { position: 1; color: sheet.lit(1) }
            }
        }
    }
    Loader {
        id: surface
        anchors.fill: parent
        active: sheet.GraphicsInfo.api > GraphicsInfo.OpenVG
        sourceComponent: ShaderEffect {
            blending: sheet.side !== 0 && sheet.corner > 0
            property real side: sheet.side
            property real dpr: Screen.devicePixelRatio
            property real corner: sheet.corner
            property size size: Qt.size(width, height)
            property color paper: sheet.paper
            fragmentShader: "qrc:/Bookiro/shaders/paper.frag.qsb"
        }
    }
}
