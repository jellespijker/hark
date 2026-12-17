import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import hark

ApplicationWindow {
    id: win
    width: 720
    height: 680
    minimumWidth: 480
    minimumHeight: 460
    visible: true
    title: "Hark"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property color dim: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
    readonly property color danger: theme.colors.red || "#e06c75"
    readonly property bool modelsProblem: backend.problem === Backend.ModelsMissing
                                          || backend.problem === Backend.DownloadFailed

    // Every action is a single key, so hark is usable with a switch, a
    // single-key keyboard, or a voice tool that sends keys.
    Shortcut { sequence: "?"; onActivated: help.opened ? help.close() : help.open() }
    // Q asks first while the agent works; a second Q, or Enter, quits.
    Shortcut { sequence: "Q"; onActivated: backend.working && !quitAsk.opened ? quitAsk.open() : Qt.quit() }
    Shortcut { sequence: "Space"; onActivated: backend.talk() }
    Shortcut { sequence: "Escape"; onActivated: backend.stop() }
    Shortcut { sequence: "M"; onActivated: backend.toggleMute() }
    Shortcut { sequence: "S"; onActivated: backend.toggleSpeak() }
    Shortcut { sequence: "N"; onActivated: backend.newConversation() }
    Shortcut { sequence: "W"; onActivated: backend.nextWakeWord() }
    Shortcut {
        sequence: "D"
        enabled: win.modelsProblem
        onActivated: backend.downloadModels()
    }
    Shortcut {
        sequence: "R"
        enabled: backend.problem === Backend.MicrophoneFailed
        onActivated: backend.start()
    }

    function headline() {
        switch (backend.state) {
        case Backend.Downloading: return qsTr("Downloading the wake word…")
        case Backend.Waiting: return qsTr("Say “%1”").arg(backend.wakePhrase)
        case Backend.Muted: return qsTr("The microphone is off")
        case Backend.Hearing: return qsTr("Listening…")
        case Backend.Transcribing: return qsTr("Writing down what you said…")
        case Backend.Working: return qsTr("Working on it…")
        case Backend.Speaking: return qsTr("Speaking…")
        default: return qsTr("The wake word isn't ready")
        }
    }

    function subline() {
        switch (backend.state) {
        case Backend.Waiting: return qsTr("Or press Space to talk without it")
        case Backend.Muted: return qsTr("Press M to turn it back on")
        case Backend.Hearing: return qsTr("Pause when you're done")
        case Backend.Working:
            return backend.queued > 0 ? qsTr("%n more waiting", "", backend.queued)
                                      : qsTr("Say “%1, stop” to stop").arg(backend.wakePhrase)
        case Backend.Speaking: return qsTr("Say “%1” to interrupt").arg(backend.wakePhrase)
        case Backend.NoWakeWord: return qsTr("Press Space to talk anyway")
        default: return ""
        }
    }

    function problemText() {
        switch (backend.problem) {
        case Backend.ModelsMissing:
            return qsTr("Hark needs the “%1” wake word model, about 4 MB, from openWakeWord.").arg(backend.wakePhrase)
        case Backend.DownloadFailed: return qsTr("The download failed: %1").arg(backend.problemDetail)
        case Backend.MicrophoneFailed: return qsTr("The microphone stopped: %1").arg(backend.problemDetail)
        case Backend.DictationUnsupported:
            return qsTr("Hark can't transcribe with %1. Choose Superwhisper or Voxtype as Omarchy's dictation.").arg(backend.problemDetail)
        case Backend.AgentUnsupported:
            return qsTr("Hark works with Claude Code, and the default agent is %1. Choose Claude as Omarchy's default agent.").arg(backend.problemDetail)
        case Backend.AgentMissing: return qsTr("%1 isn't installed.").arg(backend.problemDetail)
        default: return ""
        }
    }

    function noteText(note, detail) {
        switch (note) {
        case Conversation.Stopped: return qsTr("Stopped.")
        case Conversation.NewConversation: return qsTr("New conversation.")
        case Conversation.NothingHeard: return qsTr("Didn't catch that.")
        case Conversation.TranscriptionFailed: return qsTr("Couldn't write down what you said: %1").arg(detail)
        case Conversation.AgentFailed: return qsTr("The agent stopped: %1").arg(detail)
        case Conversation.SpeechFailed: return qsTr("Couldn't read the reply aloud: %1").arg(detail)
        case Conversation.Queued: return qsTr("That comes next, once this is done.")
        default: return ""
        }
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 28
            spacing: 20

            // What hark is doing, readable from across the room.
            RowLayout {
                Layout.fillWidth: true
                spacing: 24

                Item {
                    id: indicator
                    objectName: "indicator"
                    Layout.preferredWidth: 88
                    Layout.preferredHeight: 88
                    readonly property bool active: backend.state === Backend.Hearing
                    readonly property bool busy: backend.state === Backend.Working
                                                 || backend.state === Backend.Transcribing
                                                 || backend.state === Backend.Downloading
                    readonly property bool off: backend.state === Backend.Muted
                                                || backend.state === Backend.NoWakeWord

                    // The meter: grows with the voice while hark listens.
                    Rectangle {
                        anchors.centerIn: parent
                        width: parent.width * (indicator.active ? 0.7 + 0.3 * backend.level : 0.7)
                        height: width
                        radius: width / 2
                        color: "transparent"
                        border.width: 3
                        border.color: indicator.off ? win.dim : theme.accent
                        opacity: indicator.active ? 1 : 0.5
                        Behavior on width { NumberAnimation { duration: 80 } }
                    }
                    Rectangle {
                        id: core
                        anchors.centerIn: parent
                        width: parent.width * 0.5
                        height: width
                        radius: width / 2
                        color: indicator.off ? win.dim : theme.accent
                        SequentialAnimation on opacity {
                            running: indicator.busy || backend.state === Backend.Speaking
                            loops: Animation.Infinite
                            onRunningChanged: if (!running) core.opacity = 1
                            NumberAnimation { to: 0.35; duration: 700; easing.type: Easing.InOutQuad }
                            NumberAnimation { to: 1; duration: 700; easing.type: Easing.InOutQuad }
                        }
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    Label {
                        objectName: "headline"
                        Layout.fillWidth: true
                        text: win.headline()
                        font.pixelSize: 28
                        font.bold: true
                        wrapMode: Text.Wrap
                    }
                    Label {
                        objectName: "subline"
                        Layout.fillWidth: true
                        visible: text.length > 0
                        text: win.subline()
                        font.pixelSize: 17
                        color: win.dim
                        wrapMode: Text.Wrap
                    }
                }
            }

            // A problem hark can't work around, said plainly, with its fix.
            Rectangle {
                objectName: "problem"
                Layout.fillWidth: true
                visible: backend.problem !== Backend.None
                implicitHeight: problemRow.implicitHeight + 28
                radius: theme.radius
                color: Qt.rgba(win.danger.r, win.danger.g, win.danger.b, 0.12)
                border.color: win.danger

                RowLayout {
                    id: problemRow
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 16

                    Label {
                        Layout.fillWidth: true
                        text: win.problemText()
                        font.pixelSize: 16
                        wrapMode: Text.Wrap
                    }
                    Button {
                        id: fixButton
                        objectName: "fixButton"
                        visible: win.modelsProblem || backend.problem === Backend.MicrophoneFailed
                        text: win.modelsProblem ? qsTr("Download (D)") : qsTr("Try again (R)")
                        highlighted: true
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        onClicked: win.modelsProblem ? backend.downloadModels() : backend.start()
                        contentItem: Label {
                            text: fixButton.text
                            font: fixButton.font
                            color: theme.accentForeground
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
            }

            ListView {
                id: log
                objectName: "log"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 14
                model: backend.conversation
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                onCountChanged: Qt.callLater(positionViewAtEnd)

                Label {
                    anchors.centerIn: parent
                    width: parent.width - 40
                    visible: log.count === 0
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: win.dim
                    font.pixelSize: 17
                    text: qsTr("Ask for anything on your screen: “open my downloads”, “scroll down”, “reply to the last email”.")
                }

                delegate: Item {
                    id: entry
                    required property int kind
                    required property string text
                    required property int note
                    width: log.width - 12
                    implicitHeight: column.implicitHeight

                    ColumnLayout {
                        id: column
                        width: parent.width
                        spacing: 4

                        Label {
                            visible: entry.kind === Conversation.You
                            text: qsTr("You")
                            color: theme.accent
                            font.pixelSize: 14
                            font.bold: true
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: entry.kind === Conversation.You || entry.kind === Conversation.Reply
                            text: entry.text
                            font.pixelSize: 19
                            wrapMode: Text.Wrap
                            leftPadding: entry.kind === Conversation.Reply ? 14 : 0
                            // The agent's answer, marked by a bar on its leading side.
                            Rectangle {
                                visible: entry.kind === Conversation.Reply
                                width: 3
                                height: parent.height
                                color: theme.accent
                                radius: Math.min(2, theme.radius)
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: entry.kind === Conversation.Step
                            text: "›  " + entry.text
                            font.family: "monospace"
                            font.pixelSize: 13
                            color: win.dim
                            elide: Text.ElideRight
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: entry.kind === Conversation.Note
                            text: win.noteText(entry.note, entry.text)
                            font.pixelSize: 15
                            font.italic: true
                            color: win.dim
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }

            // The keys that matter most, always in view.
            Flow {
                objectName: "keys"
                Layout.fillWidth: true
                spacing: 20

                Repeater {
                    model: [
                        { keys: "Space", action: qsTr("Talk") },
                        { keys: "Esc", action: qsTr("Stop") },
                        { keys: "M", action: backend.muted ? qsTr("Microphone on") : qsTr("Microphone off") },
                        { keys: "S", action: backend.speak ? qsTr("Silent replies") : qsTr("Spoken replies") },
                        { keys: "?", action: qsTr("All shortcuts") }
                    ]
                    delegate: Row {
                        required property var modelData
                        spacing: 8
                        Label {
                            text: modelData.keys
                            color: theme.accent
                            font.bold: true
                            font.pixelSize: 15
                        }
                        Label {
                            text: modelData.action
                            color: win.dim
                            font.pixelSize: 15
                        }
                    }
                }
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 10
            // A popup is not an Item and doesn't inherit the window's
            // mirroring, so its content opts in.
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "Space", action: qsTr("Talk without the wake word") },
                    { keys: "Esc", action: qsTr("Stop listening, working, or speaking") },
                    { keys: "M", action: qsTr("Turn the microphone off or on") },
                    { keys: "S", action: qsTr("Read replies aloud, or not") },
                    { keys: "N", action: qsTr("Start a new conversation") },
                    { keys: "W", action: qsTr("Change the wake word (now “%1”)").arg(backend.wakePhrase) },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 64
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                        font.pixelSize: 16
                    }
                    Label {
                        text: modelData.action
                        font.pixelSize: 16
                    }
                }
            }
            Label {
                Layout.topMargin: 8
                Layout.maximumWidth: 460
                wrapMode: Text.Wrap
                color: win.dim
                font.pixelSize: 15
                text: qsTr("By voice: say “stop” to stop, and “new conversation” to start over.")
            }
        }
    }

    Popup {
        id: quitAsk
        objectName: "quitAsk"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        Shortcut { sequence: "Return"; enabled: quitAsk.opened; onActivated: Qt.quit() }

        ColumnLayout {
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                text: qsTr("The agent is still working. Quit anyway?")
                font.pixelSize: 18
                font.bold: true
            }
            Label {
                text: qsTr("Enter or Q quits; Escape keeps it running.")
                color: win.dim
                font.pixelSize: 15
            }
        }
    }
}
