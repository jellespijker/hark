// Hark in the bar: a microphone that shows what Hark is doing, and a card
// with what was said and the controls. Hark itself runs in the background
// (`hark`); this widget talks to it over its socket in $XDG_RUNTIME_DIR/hark.
//
// Left click opens the card, right click talks (or stops, while Hark is
// busy), middle click turns the microphone off or on.
import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui

BarWidget {
  id: root
  moduleName: "jellespijker.hark"
  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  readonly property string socketPath: (Quickshell.env("XDG_RUNTIME_DIR") || "/tmp") + "/hark/hark.sock"

  // What Hark last said about itself; empty while it isn't running.
  property var hark: ({})
  readonly property bool running: link.connected && hark.state !== undefined
  readonly property string phase: running ? String(hark.state) : "off"
  readonly property bool busy: phase === "hearing" || phase === "transcribing" || phase === "working" || phase === "speaking"
  readonly property string wakePhrase: String(hark.wakePhrase || "Hey Jarvis")
  readonly property var entries: Array.isArray(hark.entries) ? hark.entries.slice(-6) : []

  property bool popupOpen: false
  function close() { popupOpen = false }

  Translations { id: strings; directory: Qt.resolvedUrl("i18n") }

  function send(command) {
    if (link.connected) {
      link.write(command + "\n")
      link.flush()
    }
  }

  function apply(line) {
    // Only state lines are JSON objects; "ok" answers to commands are not.
    if (line.length === 0 || line.charAt(0) !== "{") return
    try {
      var next = JSON.parse(line)
      if (next && typeof next === "object" && !Array.isArray(next)) root.hark = next
    } catch (e) {
    }
  }

  function start() {
    Quickshell.execDetached(["hark"])
    retry.interval = 300
    retry.restart()
  }

  function headline() {
    switch (root.phase) {
    case "off": return strings.t("off")
    case "downloading": return strings.t("downloading")
    case "waiting": return strings.t("waiting").arg(root.wakePhrase)
    case "muted": return strings.t("muted")
    case "hearing": return strings.t("hearing")
    case "transcribing": return strings.t("transcribing")
    case "working": return strings.t("working")
    case "speaking": return strings.t("speaking")
    default: return strings.t("noWakeWord")
    }
  }

  function subline() {
    switch (root.phase) {
    case "off": return strings.t("offHint")
    case "waiting": return strings.t("waitingHint")
    case "hearing": return strings.t("hearingHint")
    case "working":
      return Number(root.hark.queued) > 0
        ? strings.tn("queued", Number(root.hark.queued)).arg(Commons.I18n.formatNumber(Number(root.hark.queued)))
        : strings.t("workingHint").arg(root.wakePhrase)
    case "speaking": return strings.t("speakingHint").arg(root.wakePhrase)
    default: return ""
    }
  }

  function problemText() {
    var detail = String(root.hark.problemDetail || "")
    switch (String(root.hark.problem || "")) {
    case "modelsMissing": return strings.t("problem.modelsMissing").arg(root.wakePhrase)
    case "downloadFailed": return strings.t("problem.downloadFailed").arg(detail)
    case "microphoneFailed": return strings.t("problem.microphoneFailed").arg(detail)
    case "dictationUnsupported": return strings.t("problem.dictationUnsupported").arg(detail)
    case "agentUnsupported": return strings.t("problem.agentUnsupported").arg(detail)
    case "agentMissing": return strings.t("problem.agentMissing").arg(detail)
    default: return ""
    }
  }

  function noteText(note, detail) {
    switch (note) {
    case "stopped": return strings.t("note.stopped")
    case "newConversation": return strings.t("note.newConversation")
    case "nothingHeard": return strings.t("note.nothingHeard")
    case "transcriptionFailed": return strings.t("note.transcriptionFailed").arg(detail)
    case "agentFailed": return strings.t("note.agentFailed").arg(detail)
    case "speechFailed": return strings.t("note.speechFailed").arg(detail)
    case "queued": return strings.t("note.queued")
    case "modelChanged": return strings.t("note.modelChanged").arg(strings.t("model." + detail))
    default: return ""
    }
  }

  // The socket pushes every change, so nothing here polls Hark. While Hark
  // isn't running there is nothing to be told by, so the widget looks for it
  // every few seconds; a connect to a missing socket costs nothing.
  Socket {
    id: link
    path: root.socketPath
    connected: true
    parser: SplitParser { onRead: function(line) { root.apply(line) } }
    onConnectedChanged: {
      if (connected) {
        write("subscribe\n")
        if (root.bar && root.bar.sessionLocked) write("lock\n")
        flush()
      } else {
        root.hark = ({})
        retry.interval = 4000
        retry.restart()
      }
    }
  }

  Timer {
    id: retry
    interval: 4000
    repeat: true
    running: !link.connected
    onTriggered: {
      link.connected = true
      interval = 4000
    }
  }

  // Locking the screen closes Hark's microphone, so speech in the room can't
  // drive a desktop no one is at.
  Connections {
    target: root.bar
    ignoreUnknownSignals: true
    function onSessionLockedChanged() { root.send(root.bar.sessionLocked ? "lock" : "unlock") }
  }

  BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    text: root.phase === "off" || root.phase === "muted" ? "󰍭"
      : root.phase === "working" ? "󰚩"
      : root.phase === "speaking" ? "󰕾"
      : "󰍬"
    active: root.phase === "hearing" || root.phase === "working" || String(root.hark.problem || "") !== ""
    opacity: root.phase === "off" ? 0.5 : 1
    tooltipText: root.headline()
    onPressed: function(mouseButton) {
      if (mouseButton === Qt.RightButton) {
        if (!root.running) root.start()
        else root.send(root.busy ? "stop" : "talk")
      } else if (mouseButton === Qt.MiddleButton) {
        root.send("mute")
      } else {
        root.popupOpen = !root.popupOpen
      }
    }
  }

  PopupCard {
    id: popup
    anchorItem: root
    bar: root.bar
    owner: root
    open: root.popupOpen
    contentWidth: popup.fittedContentWidth(Style.space(340))
    contentHeight: popup.fittedContentHeight(column.implicitHeight)

    Column {
      id: column
      width: parent.width
      spacing: Style.space(8)

      Text {
        width: parent.width
        textFormat: Text.PlainText
        text: root.headline()
        color: Commons.Color.popups.text
        font.family: Style.font.family
        font.pixelSize: Style.font.subtitle
        font.bold: true
        wrapMode: Text.Wrap
      }
      Text {
        width: parent.width
        visible: text !== ""
        textFormat: Text.PlainText
        text: root.subline()
        color: Commons.Color.muted
        font.family: Style.font.family
        font.pixelSize: Style.font.body
        wrapMode: Text.Wrap
      }

      // A problem Hark can't work around, with its fix.
      Text {
        width: parent.width
        visible: text !== ""
        textFormat: Text.PlainText
        text: root.problemText()
        color: Commons.Color.urgent
        font.family: Style.font.family
        font.pixelSize: Style.font.body
        wrapMode: Text.Wrap
      }
      Button {
        visible: root.hark.problem === "modelsMissing" || root.hark.problem === "downloadFailed"
        text: strings.t("download")
        bordered: true
        onClicked: root.send("download")
      }
      Button {
        visible: root.hark.problem === "microphoneFailed"
        text: strings.t("retry")
        bordered: true
        onClicked: root.send("retry")
      }

      // The latest of the conversation. Every text is shown as plain text:
      // it is speech, the agent's words, and commands it ran.
      Repeater {
        model: root.entries
        delegate: Text {
          required property var modelData
          width: column.width
          textFormat: Text.PlainText
          readonly property string kind: String(modelData.kind || "")
          text: kind === "you" ? strings.t("you").arg(String(modelData.text || ""))
            : kind === "step" ? "›  " + String(modelData.text || "")
            : kind === "note" ? root.noteText(String(modelData.note || ""), String(modelData.text || ""))
            : String(modelData.text || "")
          color: kind === "step" || kind === "note" || kind === "narration" ? Commons.Color.muted : Commons.Color.popups.text
          font.family: kind === "step" ? "monospace" : Style.font.family
          font.pixelSize: kind === "step" ? Style.font.bodySmall : Style.font.body
          font.italic: kind === "note"
          font.bold: kind === "reply"
          wrapMode: kind === "step" ? Text.NoWrap : Text.Wrap
          elide: kind === "step" ? Text.ElideRight : Text.ElideNone
          maximumLineCount: kind === "step" ? 1 : 6
        }
      }

      // The agent's model: quickest first, the current one selected.
      Flow {
        width: parent.width
        spacing: Style.space(6)
        visible: root.running

        Text {
          height: modelRepeater.count > 0 ? modelRepeater.itemAt(0).height : implicitHeight
          verticalAlignment: Text.AlignVCenter
          textFormat: Text.PlainText
          text: strings.t("model")
          color: Commons.Color.muted
          font.family: Style.font.family
          font.pixelSize: Style.font.body
        }
        Repeater {
          id: modelRepeater
          model: ["haiku", "sonnet", "opus", "fable"]
          Button {
            required property string modelData
            text: strings.t("model." + modelData)
            selected: String(root.hark.model || "") === modelData
            bordered: true
            onClicked: root.send("model " + modelData)
          }
        }
      }

      Flow {
        width: parent.width
        spacing: Style.space(6)
        visible: root.running

        Button {
          text: root.busy ? strings.t("stop") : strings.t("talk")
          iconText: root.busy ? "󰓛" : "󰍬"
          bordered: true
          onClicked: root.send(root.busy ? "stop" : "talk")
        }
        Button {
          text: root.hark.muted ? strings.t("unmute") : strings.t("mute")
          iconText: root.hark.muted ? "󰍬" : "󰍭"
          bordered: true
          onClicked: root.send("mute")
        }
        Button {
          text: root.hark.speak ? strings.t("silent") : strings.t("spoken")
          iconText: "󰕾"
          bordered: true
          onClicked: root.send("speak")
        }
        Button {
          text: strings.t("new")
          bordered: true
          onClicked: root.send("new")
        }
        Button {
          text: strings.t("wakeWord").arg(root.wakePhrase)
          bordered: true
          onClicked: root.send("wake-word")
        }
        Button {
          text: strings.t("quit")
          bordered: true
          onClicked: root.send("quit")
        }
      }

      Button {
        visible: !root.running
        text: strings.t("start")
        iconText: "󰍬"
        bordered: true
        onClicked: root.start()
      }
    }
  }
}
