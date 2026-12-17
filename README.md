# Hark

Control the desktop by voice. Say the wake word, say what you want ("open my downloads", "scroll down", "reply to the last email"), and Omarchy's default agent does it on your screen and says what it did.

![Hark waiting for the wake word](share/screenshot.png)

Hark is for anyone who finds a mouse and keyboard hard to use. It builds on what Omarchy already has:

- **Wake word**: [openWakeWord](https://github.com/dscripka/openWakeWord) models run locally with onnxruntime, on a thread of their own. Nothing leaves the machine until you have said the wake word.
- **Dictation**: your request is written down by Omarchy's dictation backend (Superwhisper or Voxtype), with the same model, language and vocabulary you dictate with.
- **Agent**: Omarchy's default agent, Claude Code, runs the request headless in one continuing session, so a follow-up ("now the second one") has its context. It works your own windows through the omarchy-computer skill (`omarchy agent computer … --foreground`), and Claude Code's auto mode checks every command it runs.
- **Voice**: the reply is read aloud by Piper, in the language you spoke. A reply that ends in a question listens for your answer, without the wake word.

Say "stop" (or "laat maar") to stop, and "new conversation" (or "nieuw gesprek") to start over. Saying the wake word while Hark speaks interrupts it.

## Shortcuts

| Key | Action |
| --- | --- |
| Space | Talk without the wake word |
| Esc | Stop listening, working, or speaking |
| M | Turn the microphone off or on |
| S | Read replies aloud, or not |
| N | Start a new conversation |
| W | Change the wake word (Hey Jarvis, Hey Mycroft, Alexa) |
| D | Download the wake word model, when it is missing |
| R | Try the microphone again, after it stopped |
| ? | Show or hide the shortcuts |
| Q | Quit (asks first while the agent works) |

## Languages

The window follows Omarchy's language (English, Danish and Dutch so far). Requests can be in any language your dictation backend understands. Set Superwhisper's language to Automatic to mix languages. Replies are spoken with the Piper voice for the language you spoke, so Dutch replies need a Dutch voice (`piper-voices-nl-nl`).

## Models

On first start Hark offers to download the wake word model (about 4 MB) from openWakeWord's release into `~/.local/share/hark/models`. openWakeWord's pretrained wake word models are licensed CC BY-NC-SA 4.0, for non-commercial use.

## Building

```bash
bin/build
bin/test
cmake --install build --prefix ~/.local
```

Needs Qt 6, onnxruntime, PipeWire (`pw-record`, `pw-play`), `piper-tts` and its voices, `curl`, and Superwhisper or Voxtype.
