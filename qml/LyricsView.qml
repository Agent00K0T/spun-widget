import QtQuick

// The lyrics on the back of the sleeve, like Libra Music's player: the line being sung stays at the
// top, its words light up as they are sung, the next lines wait below, dimmer. In a break of 3 s
// or more three dots fill up until the next line.
Item {
    id: view
    property var lines: []
    property real position: 0
    property color color: "white"
    property int fontSize: 22
    clip: true

    // The line sung last (its start passed); -1 before the first
    readonly property int current: {
        let i = -1
        for (let k = 0; k < lines.length; ++k) { if (lines[k].start <= position) i = k; else break }
        return i
    }
    readonly property real breakFrom: current < 0 ? 0 : lines[current].end
    readonly property bool inBreak: {
        const next = lines[current + 1]
        return !!next && position >= breakFrom && next.start - breakFrom >= 3000
    }
    readonly property real breakProgress: inBreak ? Math.max(0, Math.min(1, (position - breakFrom) / (lines[current + 1].start - breakFrom))) : 0
    readonly property int focusLine: inBreak ? current + 1 : Math.max(0, current)
    readonly property real topPad: 30

    Item {
        id: content
        width: parent.width; height: column.height
        y: view.topPad - (repeater.count > view.focusLine && repeater.itemAt(view.focusLine) ? repeater.itemAt(view.focusLine).y : 0)
        Behavior on y { NumberAnimation { duration: 450; easing.type: Easing.OutCubic } }
        Column {
            id: column
            width: parent.width
            spacing: 14
            Repeater {
                id: repeater
                model: view.lines
                delegate: Flow {
                    id: lineItem
                    required property var modelData
                    required property int index
                    width: column.width
                    spacing: 7
                    // -1 sung, 0 singing, 1 to come
                    readonly property int phase: index < view.current ? -1 : index > view.current ? 1 : (view.position > modelData.end + 400 ? -1 : 0)
                    opacity: index < view.focusLine ? 0 : index === view.focusLine ? 1 : Math.max(.15, .6 - .12 * (index - view.focusLine - 1))
                    Behavior on opacity { NumberAnimation { duration: 350 } }
                    Repeater {
                        model: lineItem.modelData.words
                        delegate: Item {
                            id: wordItem
                            required property var modelData
                            width: dim.implicitWidth; height: dim.implicitHeight
                            readonly property real lit: lineItem.phase < 0 ? 1 : lineItem.phase > 0 ? 0
                                : Math.max(0, Math.min(1, (view.position - modelData.start) / Math.max(1, modelData.end - modelData.start)))
                            // A sung word rises a little, like in the player
                            transform: Translate { y: lineItem.phase === 0 ? -2 * wordItem.lit : 0 }
                            Text {
                                id: dim
                                text: wordItem.modelData.text
                                color: view.color; opacity: .38
                                font.pixelSize: view.fontSize; font.weight: Font.DemiBold
                            }
                            Item {
                                width: parent.width * wordItem.lit; height: parent.height
                                clip: true
                                visible: wordItem.lit > 0
                                Text {
                                    text: wordItem.modelData.text
                                    color: view.color
                                    font: dim.font
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // The break: three dots fill one after another, the last one breathing
    Row {
        y: view.topPad - 24
        spacing: 9
        opacity: view.inBreak ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 250 } }
        Repeater {
            model: 3
            Rectangle {
                required property int index
                readonly property real on: Math.max(0, Math.min(1, view.breakProgress * 3 - index))
                width: 8; height: 8; radius: 4
                color: view.color
                opacity: .25 + .75 * on
                scale: .8 + .35 * on * (on < 1 ? 1 : .85 + .15 * Math.sin(view.position / 160))
            }
        }
    }
}
