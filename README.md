# Hark

Control the desktop by voice. Say the wake word, say what you want ("open my downloads", "scroll down", "reply to the last email"), and Omarchy's default agent does it on your screen and says what it did.

Hark is for anyone who finds a mouse and keyboard hard to use. It builds on what Omarchy already has:

- **Wake word**: [openWakeWord](https://github.com/dscripka/openWakeWord) models run locally with onnxruntime, on a thread of their own. Nothing leaves the machine until you have said the wake word.
- **Dictation**: your request is written down by Omarchy's dictation backend (Superwhisper or Voxtype), with the same model, language and vocabulary you dictate with.
- **Agent**: Omarchy's default agent, Claude Code, runs the request headless in one continuing session, so a follow-up ("now the second one") has its context. It works your own windows through the omarchy-computer skill (`omarchy agent computer … --foreground`), and Claude Code's auto mode checks every command it runs.
- **Voice**: the reply is read aloud by Piper, in the language you spoke. A reply that ends in a question listens for your answer, without the wake word.

Say "stop" (or "laat maar") to stop, and "new conversation" (or "nieuw gesprek") to start over. Saying the wake word while Hark speaks interrupts it.

## In the bar

Hark runs in the background with no window. Its bar widget shows what it is doing (a microphone while it waits, highlighted while it hears you, a robot while the agent works, a speaker while it answers), and Omarchy's Voice HUD shows it while you talk.

| On the widget | Action |
| --- | --- |
| Left click | Open the card: what was said and done, and the controls |
| Right click | Talk without the wake word, or stop while Hark is busy (starts Hark when it isn't running) |
| Middle click | Turn the microphone off or on |

The card has Talk/Stop, Microphone off, Silent replies, New conversation, the wake word (Hey Jarvis, Hey Mycroft, Alexa), and Quit Hark, or Start Hark while it isn't running. Locking the screen closes Hark's microphone until you unlock it.

## Commands

`hark` starts Hark in the background (the launcher entry does the same, and a second start does nothing). The rest drive the running Hark, from a terminal or a keybinding:

| Command | Action |
| --- | --- |
| `hark talk` | Listen for a request now, without the wake word |
| `hark stop` | Stop listening, the agent, and speech |
| `hark mute` | Turn the microphone off or on |
| `hark speak` | Read replies aloud, or not |
| `hark new` | Start a new conversation |
| `hark model [haiku\|sonnet\|opus\|fable]` | Print the agent's model, or switch it |
| `hark wake-word` | Change the wake word |
| `hark download` | Download the wake word model |
| `hark retry` | Open the microphone again after it stopped |
| `hark status` | Print the state as JSON |
| `hark quit` | Stop Hark |

## The agent

Claude Code works with Sonnet by default: quick enough to answer by voice, able enough to drive apps. Say "use Opus" or "gebruik Haiku", pick one in the widget's card, or run `hark model opus`; the conversation carries on under the new model. A big, self-contained part of a job (research, a long modelling run) goes to a subagent with fresh context, and its steps show indented in the HUD.

## Languages

The bar widget follows Omarchy's language (English, Danish and Dutch so far). Requests can be in any language your dictation backend understands. Each reply is spoken with a Piper voice for the language it is written in, so you can switch between Dutch and English from one sentence to the next. Dutch replies need a Dutch voice (`piper-voices-nl-nl`); Ronnie is preferred. Piper from 2023 (`piper-tts-bin`) crashes on most Dutch voices; Piper 1.9 (`piper-tts`) speaks them all.

## Models

On first start Hark offers to download the wake word model (about 4 MB) from openWakeWord's release into `~/.local/share/hark/models`. openWakeWord's pretrained wake word models are licensed CC BY-NC-SA 4.0, for non-commercial use.

## Building

```bash
bin/build
bin/test
cmake --install build --prefix ~/.local
mkdir -p ~/.config/omarchy/plugins/jellespijker.hark
cp -r ~/.local/share/hark/plugin/. ~/.config/omarchy/plugins/jellespijker.hark/
omarchy bar put jellespijker.hark --section right
```

Needs Qt 6, onnxruntime, PipeWire (`pw-record`, `pw-play`), `piper-tts` and its voices, `curl`, and Superwhisper or Voxtype.
