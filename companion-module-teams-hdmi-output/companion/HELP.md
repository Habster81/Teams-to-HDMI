## Teams-to-HDMIOutput-Tool

Controls the mixer of Teams-to-HDMIOutput-Tool: every HDMI output of the tool can offer several
"Send video to hardware" outputs to Microsoft Teams (at most 10 in total). With this module you choose
which of these Teams inputs an HDMI output shows; the sound follows the picture.

**Configuration**

- *Host*: the computer that runs the tool (`127.0.0.1` when Companion runs on the same computer).
- *Port*: as in the tool under *Settings › Remote control (REST API)* (default 8765).
- *API token*: only if a token is set in the tool.

For access from another computer, switch on *Allow access from other computers in the network* in the tool.

**Actions**: switch program (output + input), start / pause an output, start all / pause all,
transition cut or mix, audio source (automatic or a fixed input), Active Speaker (NDI) on program and its settings, recall / save preset.

**Feedbacks**: program input active (red), Teams input has a signal (green), output running.

**Variables** (with the name of the connection in front, e.g. `$(teamshdmi:output_1_program)`):
`output_1_program`, `output_1_program_name`, `output_1_running`, `output_1_input_2_name` and so on, plus `connected`.

**Presets**: ready-made buttons for each output and input (after the first connection).
