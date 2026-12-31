pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import SpunWidget

// The turntable of Spun (qml/Main.qml, https://github.com/yappologistic/Spun) as a desktop widget.
// A 530×530 scene: the deck occupies the 440 px square at (45, 74).
ApplicationWindow {
    id: root
    title: "Spun Widget"
    // Shown from C++ once its desktop layer is configured
    visible: false
    color: "transparent"
    flags: Qt.Window | Qt.FramelessWindowHint
    // Set from C++: the fit to the Noctalia frame, and Shift as reported by Hyprland
    property real widgetScale: 1
    property bool shiftHeld: false
    // The widget's settings from Noctalia's widget editor (declared in the plugin's plugin.toml);
    // a missing value means the plugin's default
    property var widgetSettings: ({})
    readonly property string recordColor: widgetSettings.record_color || "cover"
    readonly property string chapterColor: widgetSettings.chapter_color || "cover"
    readonly property string progressColor: widgetSettings.progress_color || "system"
    readonly property bool swapAnimation: widgetSettings.swap_animation !== false
    Binding { target: activePlayer; property: "chaptersEnabled"; value: root.widgetSettings.chapters !== false }
    // "player" (a single name) is the setting's older form
    Binding { target: activePlayer; property: "onlyPlayers"; value: root.widgetSettings.players || (root.widgetSettings.player ? [root.widgetSettings.player] : []) }
    Binding { target: activePlayer; property: "ignoredPlayers"; value: root.widgetSettings.ignored_players || [] }
    // Colour modes: "default" = the player's own colours (Spun's built-in palette, black vinyl),
    // "system" = Noctalia's theme, "cover" = the colours of the track's cover
    readonly property color standardAccent: "#b8c4cf"
    function modeColor(mode, cover) { return mode === "cover" ? cover : mode === "system" ? root.accent : root.standardAccent }
    readonly property real uiScale: widgetScale
    // Room at the sides for the sleeve that brings the record (see-through, clicks pass)
    readonly property int padLeft: 420
    readonly property int padRight: 420
    readonly property int windowWidth: 530 + padLeft + padRight
    readonly property int windowHeight: 530
    width: Math.round(windowWidth * uiScale); height: Math.round(windowHeight * uiScale)
    onUiScaleChanged: fitOverlay()
    Component.onCompleted: { fitOverlay(); ringProgress = recordVisualProgress; noteTrack(); Qt.callLater(presentDisc) }
    // Popups share the logical scene; their overlay must use the same scale.
    function fitOverlay() {
        Overlay.overlay.transformOrigin = Item.TopLeft
        Overlay.overlay.scale = uiScale
        Overlay.overlay.x = 0; Overlay.overlay.y = 0
        Overlay.overlay.width = windowWidth; Overlay.overlay.height = windowHeight
    }
    Connections {
        target: Overlay.overlay
        function onXChanged() { if (target.x !== 0) target.x = 0 }
        function onYChanged() { if (target.y !== 0) target.y = 0 }
        function onWidthChanged() { if (target.width !== root.windowWidth) target.width = root.windowWidth }
        function onHeightChanged() { if (target.height !== root.windowHeight) target.height = root.windowHeight }
    }

    readonly property var player: activePlayer
    // The player's own body: Spun's built-in grey or the Noctalia theme's card colour
    readonly property string playerColor: widgetSettings.player_color || "system"
    readonly property color surface: playerColor === "default" ? "#262626" : theme.colors.card
    // The tint of the arm's brass follows the same choice
    readonly property color armAccent: playerColor === "default" ? standardAccent : accent
    readonly property color accent: theme.colors.accent
    readonly property bool animate: Style.motion
    // The record sits a little smaller inside the deck
    readonly property real mediumScale: .86

    // Needle geometry: music starts after a visible lead-in (92% of the radius), the needle
    // rests off the record. See Tonearm.qml.
    readonly property real needleStart: -4
    readonly property real needleRange: 30
    readonly property real needleRest: -14
    // The stylus reaches the record's edge here: from it to needleStart lies the lead-in, where a
    // dropped needle plays the track from the start
    readonly property real needleEdge: -9.3

    // YouTube chapter starts as fractions of the video (rings, needle snapping, seek labels).
    // A single "chapter" covering the whole video means the video has no chapters.
    readonly property var chapterFractions: player.duration > 0 && player.chapters.length > 1
        ? player.chapters.map(chapter => chapter.start / player.duration) : []
    function nearestChapterFraction(fraction) {
        let best = fraction, distance = 2
        for (const start of chapterFractions) if (Math.abs(start - fraction) < distance) { distance = Math.abs(start - fraction); best = start }
        return best
    }
    function chapterAt(ms) {
        if (!chapterFractions.length) return ""
        let title = ""
        for (const chapter of player.chapters) if (chapter.start <= ms) title = chapter.title
        return title
    }
    function time(ms) {
        let sec = Math.max(0, Math.floor(ms / 1000))
        return Math.floor(sec / 60).toString().padStart(2,"0") + ":" + (sec % 60).toString().padStart(2,"0")
    }

    // The player reports its position every 200 ms; while it plays the position is also taken on
    // every frame, so the ring and the arm move smoothly even on short tracks
    property real livePosition: player.position
    Connections { target: root.player; function onPositionChanged() { root.livePosition = root.player.position } }
    readonly property real progress: player.duration > 0 ? livePosition / player.duration : 0
    // Seeking by anything but the tonearm (the rim). The arm keeps its own drag apart: a shared
    // flag still held the drag for a moment after release and made the arm jump.
    readonly property bool otherSeekPreview: scrubber.scrubbing
    // What the record shows: a preview while seeking, the drop point while the needle lands
    readonly property real recordVisualProgress: {
        if (scrubber.scrubbing) return scrubber.previewFraction
        if (tonearm.previewing) return tonearm.previewProgress
        if (tonearm.landing) return tonearm.landingProgress
        return progress
    }
    // The progress ring glides back (instead of jumping) when a needle drag ends without a seek.
    // It also glides when playback jumps by more than 2 s (YouTube resuming where the video was
    // left, a seek in the player), and when a drag of the needle or the rim takes over (the ring
    // moves to the point under it); during the drag it follows the hand directly.
    // The glide closes part of the remaining distance on every frame, so a target that keeps
    // moving (playback, a dragged needle) is caught up with instead of restarting an animation.
    property real ringProgress: 0
    property real ringTarget: 0
    property bool ringGliding: false
    property string ringSource: "player"
    function easeRing() { if (animate) ringGliding = true }
    function followRing() {
        const target = recordVisualProgress
        const source = scrubber.scrubbing ? "rim" : tonearm.previewing ? "needle" : "player"
        const jump = Math.abs(target - ringProgress) * player.duration > 2000
        if (jump && (source === "player" || source !== ringSource)) easeRing()
        ringSource = source
        ringTarget = target
        if (!ringGliding) ringProgress = target
    }
    onRecordVisualProgressChanged: followRing()
    FrameAnimation {
        running: root.ringGliding
        onTriggered: {
            // About 0.45 s to settle
            root.ringProgress += (root.ringTarget - root.ringProgress) * (1 - Math.exp(-frameTime / .09))
            if (Math.abs(root.ringTarget - root.ringProgress) < .0005) { root.ringProgress = root.ringTarget; root.ringGliding = false }
        }
    }

    // Record swap: a new record (another album, a video, a track without an album) slides the old
    // record out, then comes in its sleeve; the record simply lies down on the spindle
    property real outgoingOffset: 0
    property real outgoingOpacity: 0
    property real incomingOpacity: 1
    property real outgoingAngle: 0
    property var outgoingRings: ({})
    // Chapter ring and progress colours by mode; cover colours change over smoothly when a new cover arrives
    property color ringOuter: chapterColor === "cover" ? player.ringOuter : Qt.lighter(modeColor(chapterColor), 1.45)
    property color ringInner: chapterColor === "cover" ? player.ringInner : Qt.darker(modeColor(chapterColor), 2.4)
    property color progressAccent: modeColor(progressColor, player.ringOuter)
    Behavior on progressAccent { enabled: root.animate; ColorAnimation { duration: 500 } }
    Behavior on ringOuter { enabled: root.animate; ColorAnimation { duration: 500 } }
    Behavior on ringInner { enabled: root.animate; ColorAnimation { duration: 500 } }
    readonly property bool swapRunning: animate && (discSwap.running || discFlip.running)
    // A new record comes in its sleeve (the cover, edge to edge, a little bigger than the record).
    // The sleeve moves like Spun's records do in a swap: it comes in from the right like the new
    // record (Style.hero, enterCurve), and leaves to the left like the old one (exitCurve), tilting,
    // while the record it brought stays on the platter.
    property real sleeveX: 0
    property real sleeveOpacity: 0
    property real sleeveAngle: 0
    // Big enough to cover the platter and its rim (the recess is 396 across, the sleeve 352)
    readonly property real sleeveScale: 1.16
    readonly property bool sleeveFlying: animate && discSwap.running
    // The new record shows once the sleeve that holds it covers the platter
    property bool sleeveGave: false
    function resetSwap() { sleeveX = 0; sleeveOpacity = 0; sleeveAngle = 0; sleeveGave = false; outgoingOffset = 0; outgoingOpacity = 0; incomingOpacity = 1 }
    // A new album's record waits for its cover (at most 2 s): its sleeve shows it
    property string presentedKey: ""
    property bool artWaitDone: false
    Timer { id: artWait; interval: 2000; onTriggered: { root.artWaitDone = true; root.presentDisc() } }
    function presentDisc() {
        const key = player.count ? player.albumKey : ""
        if (key !== "" && key !== presentedKey && player.artworkLoading && !artWaitDone) { if (!artWait.running) artWait.start(); return }
        artWait.stop(); artWaitDone = false; presentedKey = key
        presentation.present(player.artwork, player.count ? player.albumKey : "", animate && swapAnimation && visible && windowState.exposed)
    }
    onAnimateChanged: if (!animate) { discSwap.stop(); resetSwap(); presentation.releaseOutgoing(); discFlip.stop(); resetFlip(); flipHoldArt = false; flipPending = false; flipWait.stop() }
    Connections {
        target: root.player
        function onTrackChanged() { scrubber.cancelScrub(); trackSettle.restart() }
        function onArtworkChanged() {
            if (!trackSettle.running) {
                if (root.player.songKey === root.knownTrack && !root.player.artworkLoading) {
                    root.settledArt = root.player.artwork
                }
                Qt.callLater(root.presentDisc)
            }
            // A flip waiting for the next track's own cover: it is here
            if (root.flipPending && !root.player.artworkLoading) { flipWait.stop(); root.flipPending = false; root.flipDisc() }
        }
    }

    // Record flip: the next track from the same album (played on or switched to) turns the record
    // over. The arm goes to the rest, the record lifts off the platter, turns over to its other side
    // and lands again, then the arm returns to the groove. Lifted, the record is above the spindle.
    // A track of the album with its own cover shows it on the record's other side: the old cover
    // stays until the record is edge-on, and the flip waits for the new cover (at most 2 s).
    property real flipLift: 0
    property var flipHeldArt
    property var settledArt
    property bool flipHoldArt: false
    property bool flipPending: false
    property bool flipWaitDone: false
    Timer { id: flipWait; interval: 2000; onTriggered: { root.flipPending = false; root.flipWaitDone = true; root.flipDisc(); root.flipWaitDone = false } }
    onFlipAngleChanged: if (flipAngle >= 90) flipHoldArt = false
    property real flipAngle: 0
    readonly property bool flipping: animate && discFlip.running
    // The track on the record and its album
    property string knownTrack: ""
    property string knownAlbum: ""
    function noteTrack() {
        const track = player.count ? player.songKey : ""
        const sameAlbum = track !== "" && knownTrack !== "" && track !== knownTrack && player.albumId !== "" && player.albumId === knownAlbum
        knownTrack = track; knownAlbum = track ? player.albumId : ""
        if (sameAlbum) {
            flipHeldArt = settledArt || presentation.artwork
            flipHoldArt = true
            flipDisc()
        } else if (!player.artworkLoading) {
            settledArt = player.artwork
        }
    }
    // Browsers drop the track (or its album) for a moment between two tracks, and the widget may
    // even follow another player meanwhile, so the track is taken once it has stayed for a while
    Timer { id: trackSettle; interval: 300; onTriggered: { root.noteTrack(); root.presentDisc() } }
    function resetFlip() { flipLift = 0; flipAngle = 0 }
    function flipDisc() {
        // A record that is still being swapped in is not turned over
        if (!animate || !swapAnimation || !visible || !windowState.exposed || discSwap.running) { flipHoldArt = false; return }
        if (player.artworkLoading && !flipWaitDone) { flipPending = true; flipWait.start(); return }
        scrubber.cancelScrub(); discFlip.stop(); resetFlip()
        discFlip.start()
    }
    SequentialAnimation {
        id: discFlip
        // The record stops at once; it lifts as soon as the arm has swung off it (the swing to the
        // rest takes 900 ms, the needle leaves the record about halfway)
        PauseAnimation { duration: 500 }
        NumberAnimation { target: root; property: "flipLift"; to: 1; duration: Style.hero; easing.type: Easing.BezierSpline; easing.bezierCurve: Style.standardCurve }
        NumberAnimation { target: root; property: "flipAngle"; to: 180; duration: 800; easing.type: Easing.InOutCubic }
        NumberAnimation { target: root; property: "flipLift"; to: 0; duration: Style.hero; easing.type: Easing.BezierSpline; easing.bezierCurve: Style.standardCurve }
        onFinished: { root.resetFlip(); root.flipHoldArt = false }
    }

    // Record spin (33⅓ rpm) and the wave of the progress ring, on Qt's frame clock
    property real spinAngle: 0
    property real spinSpeed: 0
    property real wavePhase: 0
    FrameAnimation {
        running: root.animate && root.visible && windowState.exposed && (root.player.playing || root.spinSpeed > .02)
        onTriggered: {
            const dt = Math.min(.05, frameTime)
            // A record to be turned over stops almost at once; back on the platter it spins up again
            root.spinSpeed += ((root.player.playing && !root.flipping ? 200 : 0) - root.spinSpeed) * Math.min(1, dt * (root.flipping ? 16 : 2.2))
            root.spinAngle = (root.spinAngle + root.spinSpeed * dt) % 360
            if (root.player.playing) {
                root.wavePhase = (root.wavePhase + dt * 2.8) % (2 * Math.PI)
                root.livePosition = root.player.currentPosition()
            }
        }
    }

    // The 530×530 scene (the housing at (45, 74)), with see-through room at its sides for the
    // sleeve that brings a record (main.cpp: the window's mask lets clicks through there)
    Item {
        id: scene
        x: root.padLeft; width: 530; height: 530
        PlayerBody {
            x: 45; y: 74; width: 440; height: 440
            surface: root.surface
        }
        // The album sleeve that brings the new record, over everything
        PlayerBody {
            x: 45 + root.sleeveX; y: 74; width: 440; height: 440
            z: 20
            visible: root.sleeveFlying && root.sleeveOpacity > 0
            opacity: root.sleeveOpacity
            rotation: root.sleeveAngle
            scale: root.sleeveScale
            surface: root.surface; artwork: presentation.artwork; part: 2
        }
        Item {
            id: platter
            // The lifted record goes over the spindle, the lid strip and the resting arm
            z: root.flipLift > 0 ? 2 : 0
            x: 45 + 220 * (1 - root.mediumScale); y: 74 + 220 * (1 - root.mediumScale)
            // Not clipped: the old record slides out past the housing (into the room at its side)
            width: 440; height: 440
            scale: root.mediumScale
            transformOrigin: Item.TopLeft
            // Shadow is circular, so the player keeps its silhouette on any wallpaper.
            Repeater {
                model: 7
                Rectangle {
                    required property int index
                    anchors.centerIn: parent
                    anchors.verticalCenterOffset: 9
                    width: 410 + index * 3; height: width; radius: width / 2
                    color: "transparent"; border.width: 8; border.color: "#05000000"
                }
            }
            // The lifted record's shadow: it moves out and narrows with the record as it turns
            Rectangle {
                anchors.centerIn: parent
                anchors.verticalCenterOffset: 4 + 10 * root.flipLift
                width: 410; height: 410; radius: 205
                visible: root.flipLift > 0
                color: "#000000"; opacity: .3 * root.flipLift
                transform: Scale { origin.x: 205; xScale: Math.max(.03, Math.abs(Math.cos(root.flipAngle * Math.PI / 180))) }
            }
            Loader {
                anchors.centerIn: parent; width: 410; height: 410
                active: root.outgoingOpacity > 0
                visible: active
                opacity: root.outgoingOpacity
                transform: Translate { x: root.outgoingOffset }
                sourceComponent: Item {
                    Disc { anchors.fill: parent; artwork: presentation.outgoing; rotation: root.outgoingAngle; tintFromArt: root.recordColor === "cover"; tint: root.recordColor === "system" ? root.accent : "transparent" }
                    // The previous video's chapters leave with its record
                    ChapterRings {
                        anchors.fill: parent
                        visible: chapters.length > 1
                        chapters: root.outgoingRings.chapters || []
                        duration: root.outgoingRings.duration || 0
                        at: (root.outgoingRings.position || 0) + 300
                        // The previous video's cover colours, or the current mode's colours
                        outer: root.chapterColor === "cover" ? root.outgoingRings.outer || "grey" : root.ringOuter
                        inner: root.chapterColor === "cover" ? root.outgoingRings.inner || "grey" : root.ringInner
                        needleStart: root.needleStart; needleRange: root.needleRange
                    }
                    Disc { anchors.fill: parent; overlay: true }
                }
            }
            Item {
                anchors.centerIn: parent; width: 410; height: 410
                // The new record shows once the sleeve that holds it covers the platter
                opacity: root.sleeveFlying ? (root.sleeveGave ? 1 : 0) : root.incomingOpacity
                scale: 1 + .05 * root.flipLift
                // Past edge-on the other side faces up, so the turn continues from -90° and the label
                // is not mirrored
                transform: [
                    Translate { y: -6 * root.flipLift },
                    Rotation {
                        origin.x: 205; origin.y: 205
                        axis { x: 0; y: 1; z: 0 }
                        angle: root.flipAngle > 90 ? root.flipAngle - 180 : root.flipAngle
                    }
                ]
                enabled: !root.swapRunning
                Disc { anchors.fill: parent; artwork: root.flipHoldArt ? root.flipHeldArt : presentation.artwork; rotation: root.spinAngle; tintFromArt: root.recordColor === "cover"; tint: root.recordColor === "system" ? root.accent : "transparent" }
                // YouTube chapters below the lighting overlay, so the record's sheen passes over them
                // like over the label
                Loader {
                    id: chapterRings
                    anchors.fill: parent
                    active: root.chapterFractions.length > 1
                    // Chapters that are already known come with the record; ones that arrive a moment
                    // after the video changed fade in
                    opacity: 0
                    Component.onCompleted: opacity = active ? 1 : 0
                    onActiveChanged: if (active && root.animate) ringsFade.restart(); else { ringsFade.stop(); opacity = active ? 1 : 0 }
                    NumberAnimation { id: ringsFade; target: chapterRings; property: "opacity"; from: 0; to: 1; duration: 600; easing.type: Easing.InOutQuad }
                    sourceComponent: ChapterRings {
                        chapters: root.player.chapters
                        duration: root.player.duration
                        // While the needle is dragged the chapter under it is lit, otherwise the playing one.
                        // recordVisualProgress also holds the drop point until the player reports the new
                        // position, so a drop doesn't flash back to the old chapter; 300 ms of slack
                        // for players that land a little before the chapter start.
                        at: root.recordVisualProgress * duration + (tonearm.previewing ? 0 : 300)
                        fadeTime: tonearm.previewing ? 200 : 600
                        animate: root.animate
                        outer: root.ringOuter; inner: root.ringInner
                        needleStart: root.needleStart; needleRange: root.needleRange
                    }
                }
                Disc { anchors.fill: parent; overlay: true }
            }
            Connections {
                target: presentation
                function onSwapRequested() {
                    // The presenter has already installed the new outgoing image.
                    // Stop the old sequence without releasing that new image.
                    discFlip.stop(); root.resetFlip(); root.flipHoldArt = false; root.flipPending = false; flipWait.stop(); discSwap.stop(); root.resetSwap()
                    if (!root.animate || !root.visible || !windowState.exposed) { presentation.releaseOutgoing(); return }
                    scrubber.cancelScrub(); root.outgoingAngle = root.spinAngle; root.outgoingRings = root.player.previousRings
                    root.outgoingOffset = 0; root.outgoingOpacity = 1; root.incomingOpacity = 0
                    root.sleeveX = 440; root.sleeveOpacity = 0; root.sleeveAngle = 0; root.sleeveGave = false
                    discSwap.start()
                }
            }
            SequentialAnimation {
                id: discSwap
                ParallelAnimation {
                    NumberAnimation { target: root; property: "outgoingOffset"; to: -440; duration: Style.enter; easing.type: Easing.BezierSpline; easing.bezierCurve: Style.exitCurve }
                    NumberAnimation { target: root; property: "outgoingOpacity"; to: 0; duration: Style.enter }
                }
                // The sleeve comes in from the right like Spun's new record...
                ParallelAnimation {
                    NumberAnimation { target: root; property: "sleeveX"; from: 440; to: 0; duration: Style.hero; easing.type: Easing.BezierSpline; easing.bezierCurve: Style.enterCurve }
                    NumberAnimation { target: root; property: "sleeveOpacity"; from: 0; to: 1; duration: Style.enter }
                }
                // ...the record is in it; a moment on the turntable...
                ScriptAction { script: root.sleeveGave = true }
                PauseAnimation { duration: Style.enter }
                // ...and it leaves to the left like Spun's old record, tilting, the record staying
                ParallelAnimation {
                    // It fades out while still near the turntable, not far beside it
                    NumberAnimation { target: root; property: "sleeveX"; from: 0; to: -280; duration: Style.hero; easing.type: Easing.BezierSpline; easing.bezierCurve: Style.exitCurve }
                    NumberAnimation { target: root; property: "sleeveAngle"; from: 0; to: -8; duration: Style.hero; easing.type: Easing.BezierSpline; easing.bezierCurve: Style.exitCurve }
                    SequentialAnimation {
                        PauseAnimation { duration: Math.round(Style.hero * .3) }
                        NumberAnimation { target: root; property: "sleeveOpacity"; from: 1; to: 0; duration: Math.round(Style.hero * .5); easing.type: Easing.OutQuad }
                    }
                }
                onFinished: { root.resetSwap(); presentation.releaseOutgoing() }
            }
            ProgressRing {
                anchors.fill: parent
                visible: root.player.count > 0 && opacity > 0
                // The ring lies on the record's rim: it goes while the record is lifted and turned over
                opacity: 1 - root.flipLift
                progress: root.ringProgress
                phase: root.wavePhase
                amplitude: root.player.playing ? 2.8 : 0
                accent: root.progressAccent
                Behavior on amplitude { NumberAnimation { duration: Style.enter } }
            }
            // The rim: drag along it to seek (Shift for precision)
            MouseArea {
                id: scrubber
                preventStealing: true
                anchors.fill: parent
                hoverEnabled: true
                property bool scrubbing: false
                property real previewFraction: 0
                property real lastFraction: 0
                readonly property bool canSeek: !root.swapRunning && root.player.duration > 0 && root.player.canSeek
                readonly property bool showPreview: canSeek && (scrubbing || (containsMouse && onRim(mouseX,mouseY)))
                cursorShape: canSeek && onRim(mouseX,mouseY) ? Qt.PointingHandCursor : Qt.ArrowCursor
                function onRim(x,y) { const r=Math.hypot(x-220,y-220); return r > 205 && r < 224 }
                function updatePreview(x,y) {
                    let a=Math.atan2(y-220,x-220)+Math.PI/2
                    if (a < 0) a += 2*Math.PI
                    previewFraction = a/(2*Math.PI)
                }
                function dragPreview(x,y,fine) {
                    const previous=previewFraction
                    updatePreview(x,y)
                    const pointer=previewFraction
                    let delta=pointer-lastFraction
                    if(delta>.5)delta-=1;else if(delta < -.5)delta+=1
                    previewFraction=Math.max(0,Math.min(1,previous+delta*(fine? 0.1:1)))
                    lastFraction=pointer
                }
                function cancelScrub() { scrubbing = false }
                onPressed: mouse => {
                    if (!onRim(mouse.x,mouse.y) || !canSeek) { mouse.accepted=false; return }
                    updatePreview(mouse.x,mouse.y); lastFraction=previewFraction
                    if ((mouse.modifiers & Qt.ShiftModifier) || root.shiftHeld) previewFraction=root.progress
                    scrubbing=true
                }
                onPositionChanged: mouse => { if(scrubbing)dragPreview(mouse.x,mouse.y,(mouse.modifiers & Qt.ShiftModifier) || root.shiftHeld);else if(onRim(mouse.x,mouse.y))updatePreview(mouse.x,mouse.y) }
                onReleased: {
                    if (scrubbing && canSeek) root.player.seek(root.player.duration * previewFraction)
                    scrubbing=false
                }
                onCanceled: cancelScrub()
            }
        }
        // The arm, above the record and the seek ring, in platter coordinates but not clipped by it:
        // at the rest the headshell's shadow reaches past the platter's right edge
        Item {
            x: platter.x; y: platter.y; width: 470; height: 440
            scale: platter.scale; transformOrigin: Item.TopLeft
            Tonearm { id: tonearm; anchors.fill: parent; app: root }
        }
        // The lid strip and spindle above the record
        PlayerBody {
            x: 45; y: 74; width: 440; height: 440
            surface: root.surface; part: 1
        }
        // Time (and chapter) while seeking on the rim, pinned to the record's left edge at the same height
        Rectangle {
            visible: scrubber.showPreview
            z: 10
            readonly property real angle: scrubber.previewFraction * 2 * Math.PI
            readonly property point location: platter.mapToItem(scene, 220 + Math.sin(angle)*170, 220 - Math.cos(angle)*170)
            readonly property real leftEdge: { const dy = - Math.cos(angle)*170; return platter.mapToItem(scene, 220 - Math.sqrt(Math.max(0, 196*196 - dy*dy)) + 10, 0).x }
            x: leftEdge; y: location.y - height/2
            width: Math.max(58, rimText.implicitWidth + 24); height: 26; radius: 13
            color: root.surface
            Text {
                id: rimText
                anchors.centerIn: parent
                text: { const ms = root.player.duration * scrubber.previewFraction, chapter = root.chapterAt(ms); return root.time(ms) + (chapter ? " · " + chapter : "") }
                font.pixelSize: Style.caption; color: root.progressAccent
            }
        }
    }
}
