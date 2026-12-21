<p align="center">
  <img src="resources/teams-hdmi-output.png" alt="Teams-to-HDMIOutput-Tool" width="96">
</p>

<h1 align="center">Teams-to-HDMIOutput-Tool</h1>

<p align="center">
  Offers the HDMI outputs of a Windows PC to Microsoft Teams as video hardware outputs
  (<i>Send video to hardware</i>) – without NDI, without converters.
</p>

<p align="center">
  <a href="https://www.habster.ch/ms-teams-to-hdmi-software-tool/"><b>Article on my Homepage</b></a>
</p>

---

Microsoft Teams can play the video of a single participant on dedicated hardware outputs, normally
Blackmagic DeckLink or UltraStudio devices. Teams-to-HDMIOutput-Tool adds virtual devices that behave
like such a card: the picture appears borderless and full screen on a monitor or HDMI output of the
PC, the sound on an audio device of your choice.

## Download

Installer, release notes, the full manual (English / German) and all earlier versions:
**<https://habster.ch/Teams-to-HDMIOutput-Tool>**

This repository contains the source code only; there are no binaries here.

## Features

- **Virtual DeckLink-compatible devices** – Teams lists the HDMI outputs under *Send video to hardware*
  like Blackmagic devices.
- **Up to 8 HDMI outputs with up to 10 Teams inputs** in total.
- **Mixer per HDMI output** – several Teams inputs per output, switched by *Cut* or *Mix*
  (crossfade on the graphics card), with presets.
- **Fixed audio source per output** – the sound stays untouched by picture switches, with automatic
  fallback to another input.
- **Active Speaker via NDI (optional)** – Teams offers the active speaker only over NDI; the tool
  can add it as an extra mixer input.
- **Start / pause** per output or all at once; **Esc** pauses all outputs and brings the tool to the
  front.
- **REST API and Bitfocus Companion module** – remote control from a Stream Deck and more.
- **Resource display** – CPU, RAM and GPU use of the tool, of Teams and of the whole computer.
- **Works alongside Blackmagic Desktop Video** – real Blackmagic devices stay available in Teams.
- English and German user interface, automatic update check.

## Requirements

- Windows 10 or 11, 64 bit.
- The new Microsoft Teams app. The Teams policy for broadcast production with NDI and SDI hardware
  must be enabled for your account by the administrator. Then turn on
  *Settings › App permissions › Production capabilities* in Teams.
- A monitor or HDMI output set to *Extend* in the Windows display settings.
- Optional, only for the *Active Speaker (NDI)* input: the
  [NDI Runtime](http://ndi.link/NDIRedistV6) or the free [NDI Tools](https://ndi.video/tools/), which
  include the runtime.
- Optional, only for control with Companion / Stream Deck:
  [Bitfocus Companion](https://bitfocus.io/companion).

## Quick start

1. Download the installer from <https://habster.ch/Teams-to-HDMIOutput-Tool> and run it.
2. Quit Microsoft Teams completely (also in the notification area) and start it again.
3. Start Teams-to-HDMIOutput-Tool, choose the number of HDMI outputs, and per output the monitor,
   the audio device and the scaling. Click *Start output*.
4. In the meeting click **…** (*More options*) at a participant › **Send video to hardware**, choose
   the device (e.g. *HDMI Out 1*), the **Resolution** and click **Start**.

<p align="center">
  <img src="web/Teams-to-HDMIOutput-Tool/manual/main_en.png" alt="Main window" width="720"><br>
  <sub>Main window with the outputs and their status.</sub>
</p>

<p align="center">
  <img src="web/Teams-to-HDMIOutput-Tool/manual/teams_send_hardware.png" alt="Send video to hardware" width="560"><br>
  <sub>Teams: <i>More options › Send video to hardware</i> with three inputs of one HDMI output.</sub>
</p>

## Known limitations

These come from Teams itself, not from the tool:

- **Portrait video:** Teams crops portrait video (e.g. a smartphone held upright) to 16:9 before
  sending it to a hardware output. Hold the phone horizontally, or use the *Active Speaker (NDI)*
  input, which keeps the original format.
- **Audio:** Teams sends the same meeting mix to every hardware output. The isolated audio per
  stream only applies to NDI. The tool therefore plays the sound of one fixed input per output.
- **Resolution:** Teams sends to hardware outputs in 720p by default; choose 1080p under
  *Resolution* for a sharper picture.

## Remote control (REST API)

Enabled by default on port 8765, only from this computer (network access and an API token can be
turned on in the settings). Outputs, inputs and presets count from 1.

| Method | Path | Action |
|---|---|---|
| GET | `/api/state` | all outputs with program, inputs, signal, audio source |
| GET / POST | `/api/outputs/1/program/2` | output 1 shows input 2 (`/program/activespeaker` for the NDI input) |
| POST | `/api/outputs/1/start`, `/pause`, `/api/start-all`, `/api/pause-all` | start / pause outputs |
| POST | `/api/outputs/1/transition` | `{"type": "mix", "durationMs": 500}` or `{"type": "cut"}` |
| POST | `/api/outputs/1/audio` | `{"source": "auto"}` or `{"source": 2}` |
| GET / POST | `/api/outputs/1/activespeaker` | `{"enabled": true, "source": "", "delayMs": 80}` |
| GET / POST | `/api/presets`, `/api/presets/3/recall` | list, save and recall presets |

The Bitfocus Companion module is in
[`companion-module-teams-hdmi-output/`](companion-module-teams-hdmi-output/); the packaged module is
part of every release on the [project page](https://habster.ch/Teams-to-HDMIOutput-Tool).

## Building from source

Needs Qt 6 (MinGW kit, or msvc2022_64 with Visual Studio Build Tools 2022), CMake, Ninja and
Inno Setup 7. Run `build.cmd`; the installer, release notes and `latest.json` end up in
`releases\<version>\`. Details, project structure and developer notes (German):
[docs/BUILDING.md](docs/BUILDING.md).

## License

Teams-to-HDMIOutput-Tool is **freeware**, Copyright (c) 2026 Reto Haberthür. In short:

- free to use, also professionally and in commercial organizations;
- free to redistribute, complete and unmodified, with the copyright notice and license;
- no sale or paid licensing, no modification, reverse engineering, derivative versions or
  rebranding without prior written permission;
- provided "as is", without warranty.

The full text is in [LICENSE.txt](LICENSE.txt). Third-party components (Qt, DeckLink interface
definitions, NDI SDK headers) are listed in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).

Microsoft Teams is a trademark of Microsoft. Blackmagic Design, DeckLink and UltraStudio are
trademarks of Blackmagic Design Pty. Ltd. NDI® is a registered trademark of Vizrt NDI AB. Bitfocus
Companion is a product of Bitfocus. This tool is not affiliated with Microsoft, Blackmagic Design,
Vizrt or Bitfocus.

## Support

If the tool is useful to you, you can support its development – see the
[project page](https://www.habster.ch/ms-teams-to-hdmi-software-tool/).

---

## Deutsch

**Teams-to-HDMIOutput-Tool** stellt die HDMI-Ausgänge eines Windows-PCs in Microsoft Teams als
Video-Hardware-Ausgänge bereit (*Video an Hardware senden*), so wie sonst Blackmagic-DeckLink- oder
UltraStudio-Geräte – ohne NDI, ohne Konverter.

- **Download, Handbuch (deutsch) und Versionsarchiv:**
  <https://habster.ch/Teams-to-HDMIOutput-Tool>
- **Funktionen:** bis 8 HDMI-Ausgänge mit zusammen bis zu 10 Teams-Eingängen, Mischer pro Ausgang
  (Schnitt/Mix, Presets), feste Tonquelle pro Ausgang, optional der Active Speaker über NDI,
  Start/Pause und Esc, REST API und Bitfocus-Companion-Modul, Ressourcenanzeige, läuft parallel zu
  Blackmagic Desktop Video, Deutsch/Englisch, Update-Prüfung.
- **Voraussetzungen:** Windows 10/11 64 Bit, die neue Teams-App mit freigeschalteter Richtlinie für
  Broadcast-Produktion (NDI/SDI-Hardware) und eingeschalteten *Produktionsfunktionen*. Optional die
  [NDI Runtime](http://ndi.link/NDIRedistV6) oder die [NDI Tools](https://ndi.video/tools/) (nur für
  den Active Speaker) und [Bitfocus Companion](https://bitfocus.io/companion) (nur für die Steuerung
  per Companion).
- **Einschränkungen von Teams:** Hochkant-Video wird von Teams auf 16:9 zugeschnitten; alle
  Hardware-Ausgänge bekommen denselben Meeting-Ton (isolierter Ton pro Stream gilt nur für NDI);
  Teams sendet standardmässig in 720p.
- **Selbst bauen:** siehe [docs/BUILDING.md](docs/BUILDING.md).
- **Lizenz:** Freeware, © 2026 Reto Haberthür – kostenlos nutzen und unverändert weitergeben, kein
  Verkauf, keine Änderungen ohne Erlaubnis. Vollständiger Text: [LICENSE.txt](LICENSE.txt).
