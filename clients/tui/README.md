# krumpir-tui

A terminal UI (C++17) for the runner and the controllers: connect to a `krumpir serve`, pick a
scenario or an FMU on the runner, load it, run it and watch it; or connect to a controller over
XCP, tune it, start and stop it and plot its signals. Windows (Windows Terminal), Linux, WSL and
the Pi; the runner can be on another machine. Building: [../../BUILDING.md](../../BUILDING.md)
(part `tui`).

```
 krumpir-tui   runner 127.0.0.1:7700  * connected  | scenarios/dcmotor.toml  STOPPED
───────┬─────────────────────────────────────────────────────────────────────────────
F1 Load│F2 Monitor
───────┴─────────────────────────────────────────────────────────────────────────────
 STOPPED   t 1.000 / 1 s  steps 1000  overruns 0  step max 13.5 us   Start  Stop  Unload
╭ Variables ────────────────────────────╮╭ Plot: duty ───────────────────────────────╮
│> duty            input          0.5   ││0.5        ⢸⠉⠉⠉⠉⠉⠉⠉⠉⠉⠉ ⠉⠉⠉⠉⠉⠉⠉⠉⠉⠉⠉⠉│
│  load_torque     input       0.0002   ││           ⢸                               │
│  speed_rpm       output     2748.33   ││⣀⣀⣀⣀⣀⣀⣀⣀⣸                               │
│  current         output   0.0487813   ││0                        t 0.001 .. 1.000 s│
╰───────────────────────────────────────╯╰───────────────────────────────────────────╯
```

## Run

```sh
cd runner && <build>/runner/krumpir serve     # in the directory with scenarios/ and fmus/
<build>/clients/tui/krumpir-tui               # connects to 127.0.0.1:7700
krumpir-tui 192.168.1.20:7700                 # a runner on the Pi (serve 0.0.0.0:7700 there)
krumpir-tui 127.0.0.1:7700 192.168.1.20:7700  # several runners, a card each
krumpir-tui --repo ~/krumpir                  # where controllers/ is (default: found upwards)
```

| Key | |
|-----|-|
| F1 / F2 | Load / Monitor tab (or click the tab) |
| up / down | (the cards, both tabs) a runner or a controller |
| Tab, arrows | move between the cards, fields and lists |
| Enter | on a file: load it (as edited); in the path: open that file |
| up / down | (Load, the form) the next or previous field; space ticks a box, Enter opens a list |
| v | (Load) the form or the scenario text |
| s / x / u | (Monitor) start / stop / unload; `s` on a stopped run resets it and starts again |
| r | (Monitor) reset a stopped or faulted run: the same scenario again from t = 0 |
| up / down | (Monitor) the variable to plot |
| w, Enter | (Monitor) write a value to the selected tunable parameter, or play a signal on the selected input (`constant` is a plain value) |
| w | (Monitor, a controller) write a calibration parameter, inside its limits |
| Enter | (Load, a controller) in the address: connect; in the grid: write the changed values |
| s / x / c | (Monitor, a controller) start / stop / clear a latched trip |
| space, Enter | (Monitor, a controller) on a signal: plot it or not |
| m | (Monitor) one graph each / all in one |
| + / -, wheel | (Monitor) zoom the plot in / out in time (`=` is `+`) |
| < / > | (Monitor) pan the plot a quarter of its width; freezes it |
| f | (Monitor) freeze the plot while the run goes on / follow the newest samples again |
| 0 | (Monitor) the whole history, following |
| a / b, click / right click | (Monitor) cursor A / B on at the centre or off; a click puts it there |
| , / . | (Monitor) the last placed cursor one column left / right |
| v | (Monitor) hide or show the variables pane; the plot takes the room |
| [ / ] | (Monitor) the variables pane narrower / wider by 4 columns |
| e | (Monitor) write the plotted signals in the shown window to a CSV in the current directory |
| { / } | (Monitor, runner) move the controller signals 1 ms earlier / later on the run's t |
| Esc | close a dialog |
| F10, Ctrl+C | quit |

Both tabs have a card per target on the left: the runners (`Runner`, or `Runner 1`, `Runner 2`, ...
when several are given), then each controller of the repository (green while its link is up;
several can be connected at once). The status bar shows the runner picked last.

- **Load** (runner) lists `scenarios/*.toml` and `fmus/*.fmu` on the runner and shows the
  selected file as a form: a scenario as written, an FMU as the starter scenario `krumpir init`
  makes. One row per value, with unit and the FMU's description or what is wrong. Fields are
  checked as you type (a changed value bold, a wrong one red). **Check** asks the runner to check
  the form as loading would; **Load** loads it (unloading a run first); **Save** / **Save as**
  write the form to `scenarios/<name>.toml` (comments and layout are not kept); **Revert**,
  **Text**. Opening another file with unsaved edits asks first.
- **Monitor** (runner): the run's state, time, overruns, worst step and wake-up times, the Float64
  inputs, outputs and tunable parameters, a plot of the selected one, and the events. Start arms a
  capture of the scenario's inputs and outputs, so the plot holds every step; other variables are
  sampled at 10 Hz. A filter box above the list narrows it by name. The pane and the plot share
  the room: drag the divider, or `[`, `]`, `v`.
- **Runner and controllers in one plot**: below the runner's variables, each connected
  controller's watched signals are rows too (`<card>.<signal>`, kind `ctrl`, read-only: they are
  written on the controller's page). Checked, they are plotted with the runner's variables on the
  run's `t`, from `t = 0`, while the run is paced (`rt.wait` `sleep` or `busy`); otherwise the rows
  are dim and the plot's title says why (`no run yet`, `the run is not paced`). The runner's `t`
  and the controller's samples are put on the TUI's clock, accurate to a few ms (not to a step).
  The title gives the bound (`ctrl ±1.2 ms`): half the shortest round trip of the runner's
  `state` poll; a controller's DAQ times add a little (their anchor is the earliest arrival),
  polled ones up to half their read. There is no drift correction (a crystal's ~50 ppm, a few ms
  a minute). To check it on the bench, plot one quantity seen from both sides, e.g. the duty the
  runner receives and the controller's duty, and move the controller's signals with `{` / `}`
  until they line up; the trim is shown (`trim +3 ms`) and starts at 0 for each run.
- **The plot** (runner and controllers) follows the newest samples (`LIVE`) or stays where it is
  (`FROZEN`) while they keep coming. Zoomed in, it draws every sample of the window, and y fits
  what is shown. Cursor A (solid) and B (dotted) read the nearest sample, value and its own t,
  never an interpolation; with both on, the difference (`B-A`, `dt`) for each series. Zooming
  a frozen plot keeps the cursor (or the mouse pointer) where it is on screen. The history keeps
  200 000 samples per variable on the runner (300 000 on a controller), oldest dropped, also
  while frozen; a reset or a new load starts the history again and the plot follows.
- **Export** (`e`, runner and controllers) writes what is plotted, in the window shown (`0` first
  for the whole history), at full resolution to `krumpir-<card>-YYYYMMDD-HHMMSS.csv` (a runner's
  card lowercased: `runner`, `runner-2`) in the directory the TUI was started in (`-2`, `-3`, ... rather than over a file). It is the
  history the TUI holds, so it works disconnected too, but a long fast run gives only its newest
  samples (the limit above). Columns `t,<name>,...`, one row per distinct t, numbers `%.17g`; a
  signal without a sample at that t (polled ones have their own times) is an empty cell, never
  interpolated. The event names the file, the rows and the t range. On the runner's page the
  controller signals plotted are written too, on the run's `t` as shown (trim included).
- A written value takes effect at the next step, and on an input replaces its signal. Signal
  presets: constant (value), step (from, after s, to), ramp (from, to, over s), sine (offset,
  amplitude, freq Hz), pulse (low, high, period s, duty). Outputs and fixed parameters are refused.
- **Controllers** are found by their `src/gen/ctrl_gen.json` and talk XCP on UDP with the A2L of
  their build ([../../controllers/README.md](../../controllers/README.md#xcp)); connecting checks
  the A2L's EPK against the firmware. Load: the calibration grid (unit, limits, the value read
  back; changed yellow, out of limits red) and the address. Monitor: whether the loop runs and the
  latched trip; start, stop and clear through the calibration page's request field. Signals with a
  DAQ event (all on `tick`) are measured by XCP DAQ at 1 kHz with the controller's timestamps;
  others polled every 50 ms. A controller with a HIL link also gets a card for its PC build
  ([XCP on the PC build](../../controllers/README.md#xcp-on-the-pc-build)).

A lost link (not Disconnect) is tried again every 2 s until it is back (`~ reconnecting`); what is
shown is kept, and nothing is sent again: a run started before goes on in its plot, a controller's
DAQ starts again. Disconnect stops trying; Connect starts afresh.

The controller takes one XCP master at a time, and the service one client: while the TUI is
connected, `xcpclient` and `EcuPort` cannot connect to the controller, and a script using
`tools/krumpir` is refused with the code `busy`.

## Design

The UI thread (FTXUI) posts commands and reads a snapshot; a worker thread (`src/model.*`) owns
the connection, runs the commands in order and polls every 100 ms, so the UI never waits on the
network. `src/service.*` is the blocking protocol client (a refusal is a `ServiceError` carrying the
reply's `code`, a broken link a `LinkError`); `src/a2l.*`, `src/xcp.*`, `src/ecu_model.*` the same for a controller;
`src/ui/` one component per tab. `KRUMPIR_ECU_A2L=<a2l> test_core` also checks a running controller (EPK,
a calibration write, DAQ at 1 kHz).
