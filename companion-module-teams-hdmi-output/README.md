# Companion module for Teams-to-HDMIOutput-Tool

Bitfocus Companion module (module API 1.11, Node 22 runtime; recent Companion 3.x and 4.x) for Teams-to-HDMIOutput-Tool. It switches which Teams input
every HDMI output shows (like a video mixer, sound follows the picture), starts and pauses outputs, sets the
transition (cut / mix), sets the audio source and recalls presets. It polls the state of the tool every 500 ms, so buttons light up red
for the program input and green when Teams sends a picture.

## Requirements in the tool

*Settings › Remote control (REST API)*: switched on (default), port 8765 (default). For Companion on another
computer also tick *Allow access from other computers in the network* and preferably set an API token.

## Load the module in Companion (developer module)

1. Install the dependencies once in this folder (needs Node.js 22 and an internet connection):
   `npm install`
2. In Companion open *Settings › Advanced › Developer modules path* (in older versions: the launcher window,
   cog icon, *Developer modules path*) and choose the folder that **contains** this folder.
3. Restart Companion if needed. Add a connection "Teams HDMI Out" and enter host, port and token.

The ready package `habster-teams-hdmi-output-<version>.tgz` is in the release folder. To build it again:
`npm install`, then `npm run package`. `build.cmd` of the tool copies the newest `.tgz` of this folder into
`releases\<version>\` with every build, and the download page offers it next to the setup. Import the file in
Companion under *Modules › Import module package*.

## Without this module: Companion "Generic HTTP"

The built-in module *Generic: HTTP Requests* works as well. Use GET requests, for example:

| Button | URL |
| --- | --- |
| Output 1 shows Teams input 2 | `http://127.0.0.1:8765/api/outputs/1/program/2` |
| Start output 1 | `http://127.0.0.1:8765/api/outputs/1/start` |
| Pause all outputs | `http://127.0.0.1:8765/api/pause-all` |
| Recall preset 3 | `http://127.0.0.1:8765/api/presets/3/recall` |

With a token append `?token=...` to the URL (or send the header `X-Api-Token`). Feedback (red/green) is only
available with this module.

## REST API

| Method | Path | Body / effect |
| --- | --- | --- |
| GET | `/api/state` | all outputs with program, running, transition, audio (setting, source, fallback) and inputs (name, device number, signal) |
| POST | `/api/outputs/{id}/program` | `{"input": 2}` |
| GET / POST | `/api/outputs/{id}/program/{input}` | switch without body |
| POST / GET | `/api/outputs/{id}/start`, `/api/outputs/{id}/pause` | start / pause one output |
| POST / GET | `/api/start-all`, `/api/pause-all` | all outputs |
| POST | `/api/outputs/{id}/transition` | `{"type": "cut"}` or `{"type": "mix", "durationMs": 500}` |
| GET | `/api/ndi/sources` | NDI runtime installed, NDI sources in the network |
| GET / POST | `/api/outputs/{id}/activespeaker` | input "Active Speaker (NDI)": `{"enabled": true, "source": "", "delayMs": 80}` (empty source = Active Speaker of the tool computer) |
| POST | `/api/outputs/{id}/program/activespeaker` | show the Active Speaker input |
| POST | `/api/outputs/{id}/audio` | `{"source": "auto"}` or `{"source": 2}` (also `/audio/auto`, `/audio/2`) |
| GET | `/api/presets` | list |
| POST | `/api/presets` | `{"name": "Panel"}` saves the current program of all outputs (same name = overwrite) |
| POST / GET | `/api/presets/{id}/recall` | recall |
| DELETE | `/api/presets/{id}` | delete |

Outputs, inputs and presets are numbered from 1. Answers are JSON with `"ok": true` or `"ok": false` and
`"error"`.
