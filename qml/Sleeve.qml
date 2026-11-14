import QtQuick
import SpunWidget

// The record's sleeve, standing behind the turntable on its edge (the hinge, y = 0 of this item).
// fold is the cosine of its angle to the deck: below 0 it leans back and only its top shows above
// the turntable (its front, the cover); at 0 it stands upright; above 0 it has fallen forward over
// the record and shows its back, with the lyrics on it. Drawn with a vertical scale only, so the
// back reads the right way round.
Item {
    id: sleeve
    property real fold: 0
    property var artwork
    property color surface: "#343438"
    property var lines: []
    property real position: 0
    property bool showLyrics: true
    width: 396; height: 396
    transform: Scale { origin.y: 0; yScale: Math.abs(sleeve.fold) < .0005 ? (sleeve.fold < 0 ? -.0005 : .0005) : sleeve.fold }

    // Its shadow on the deck as it comes down
    Rectangle {
        visible: sleeve.fold > 0
        x: 2; y: 7; width: parent.width; height: parent.height; radius: 6
        color: "#000000"; opacity: .38 * sleeve.fold
    }
    PlayerBody {
        anchors.fill: parent
        visible: sleeve.fold > 0
        part: 4; artwork: sleeve.artwork; surface: sleeve.surface
    }
    // The front, drawn upside down: the negative scale turns it back upright
    PlayerBody {
        anchors.fill: parent
        visible: sleeve.fold <= 0
        part: 3; artwork: sleeve.artwork; surface: sleeve.surface
        transform: Scale { origin.y: 198; yScale: -1 }
    }
    // Light falls off as the sleeve stands up
    Rectangle {
        anchors.fill: parent; radius: 5
        color: "#000000"; opacity: .5 * (1 - Math.min(1, Math.abs(sleeve.fold) * 1.4))
    }
    LyricsView {
        anchors.fill: parent; anchors.margins: 26
        lines: sleeve.lines
        position: sleeve.position
        opacity: sleeve.showLyrics ? Math.max(0, Math.min(1, (sleeve.fold - .55) / .4)) : 0
        visible: opacity > 0
    }
}
