import QtQuick
import SpunWidget

// The record's sleeve (the album sleeve of the record swap, PlayerBody part 2), in housing
// coordinates (440×440 at the housing's place). Its back is the cover darkened, not mirrored; the
// lyrics lie on it.
Item {
    id: sleeve
    property var artwork
    property color surface: "#343438"
    // 0: the front (the cover), 1: the back with the lyrics
    property real back: 0
    property var lines: []
    property real position: 0
    property string waiting: ""
    width: 440; height: 440

    PlayerBody {
        anchors.fill: parent
        part: 2; artwork: sleeve.artwork; surface: sleeve.surface
    }
    // The cover inside the sleeve's frame (playerbody.cpp: r(44,44,352,352), cover = r - 5)
    Item {
        x: 49; y: 49; width: 342; height: 342
        visible: sleeve.back > 0
        Rectangle { anchors.fill: parent; color: "#08080a"; opacity: .84 * sleeve.back }
        LyricsView {
            anchors.fill: parent; anchors.margins: 22
            lines: sleeve.lines
            position: sleeve.position
            opacity: Math.max(0, Math.min(1, (sleeve.back - .6) / .4))
            visible: opacity > 0 && sleeve.lines.length > 0
        }
        Text {
            anchors.centerIn: parent
            width: parent.width - 44
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            visible: sleeve.lines.length === 0 && sleeve.waiting !== ""
            opacity: .7 * Math.max(0, Math.min(1, (sleeve.back - .6) / .4))
            text: sleeve.waiting
            color: "white"; font.pixelSize: 20; font.weight: Font.DemiBold
        }
    }
}
