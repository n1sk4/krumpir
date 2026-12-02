# krumpir-tui

A terminal UI (C++17) for the runner and the controllers: connect to a `krumpir serve`, pick a
scenario or an FMU on the runner, load it, run it and watch it; or connect to a controller over
XCP, tune it, start and stop it and plot its signals. Windows (Windows Terminal), Linux, WSL and
the Pi; the runner can be on another machine. Building: [../../BUILDING.md](../../BUILDING.md)
(part `tui`).

```
 krumpir-tui   runner 127.0.0.1:7700  * connected  | scenarios/dcmotor.toml  STOPPED
───────┬──────────┬──────────────────────────────────────────────────────────────────
F1 Load│F2 Monitor│F3 Captures
───────┴──────────┴──────────────────────────────────────────────────────────────────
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
<build>/clients/tui/krumpir-tui               # the runners of last time, else 127.0.0.1:7700
krumpir-tui 192.168.1.20:7700                 # a runner on the Pi (serve 0.0.0.0:7700 there)
krumpir-tui 127.0.0.1:7700 192.168.1.20:7700  # several runners, a card each
krumpir-tui --repo ~/krumpir                  # where controllers/ is (default: found upwards)
```

| Key | Where | |
|-----|-------|-|
| Enter | Load, runner | on a file: load it (as edited); in the address: connect; in the path: open that file |
| up / down | Load, runner | in the form: the next or previous field; space ticks a box, Enter opens a list |
| `v` | Load, runner | on the list or the text: the form or the scenario text |
| PgUp / PgDn | Load, runner | scroll the form or the text (the wheel too) |
| Enter | Load, controller | in the address: connect; in the grid: write the changed values |
| `s` | Monitor, runner | start; on a stopped run: reset it and start again |
| `x` | Monitor, runner | stop the run |
| `r` | Monitor, runner | reset a stopped or faulted run: the same scenario again from t = 0 |
| `u` | Monitor, runner | unload the run |
| `w` / Enter | Monitor, runner | write the selected tunable parameter, or play a signal on the selected input |
| `s` | Monitor, controller | start the controller's loop |
| `x` | Monitor, controller | stop the controller's loop |
| `c` | Monitor, controller | clear a latched trip |
| `w` | Monitor, controller | write a calibration parameter, inside its limits |
| space | Monitor, runner | on a variable: plot it or not |
| `c` | Monitor, runner | uncheck all: the selected one is plotted |
| space / Enter | Monitor, controller | on a signal: plot it or not |
| `a` | Captures, runner | arm a capture: the variables, start and stop triggers, duration |
| `x` | Captures, runner | stop the selected capture recording; the rows stay |
| `d` | Captures, runner | free the selected capture (asks while it records) |
| `e` | Captures, runner | write the selected capture, all of it, to a CSV in the current directory |
| `m` | Monitor, Captures | one graph each / all in one |
| `e` | Monitor | write what is plotted, in the window shown, to a CSV in the current directory |
| `+` / `-`, wheel | Monitor, Captures | zoom in / out in time (`=` is `+`) |
| `<` / `>` | Monitor, Captures | pan a quarter of the width; freezes the plot |
| `f` | Monitor, Captures | freeze the plot / follow the newest samples again |
| `0` | Monitor, Captures | the whole history, following |
| `a` / `b`, clicks | Monitor | cursor A / B at the centre or off; a click puts A there, a right click B |
| `b`, clicks | Captures | the same, by click for A (`a` arms) |
| `,` / `.` | Monitor, Captures | the last placed cursor one column left / right |
| `{` / `}` | Monitor, runner | the controller signals 1 ms earlier / later on the run's t |
| up / down | Monitor | on the list: the variable or signal to plot |
| up / down | Captures | on the list: the capture to plot |
| `v` | Monitor, Captures | hide or show the list pane; the plot takes the room |
| `[` / `]` | Monitor, Captures | the list pane narrower / wider (or drag the divider) |
| Tab, arrows | Load | move between the cards, fields and lists |
| up / down | every tab | on the cards: the runner or controller |
| F1 | Monitor, Captures | the Load tab |
| F2 | Load, Captures | the Monitor tab |
| F3 | Load, Monitor | the Captures tab |
| Esc | Load (runner), Monitor, Captures | close a dialog |
| `?` | every tab | these keys; Esc or `?` closes them |
| F10 | every tab | quit (Ctrl+C too) |

`?` shows these keys for the page shown (not in a text box, which types it); the key bar has the
short ones.

Every tab has a card per target on the left: the runners (`Runner`, or `Runner 1`, `Runner 2`, ...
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
- **Captures** (runner): recordings armed by hand, besides the one the plot records from start.
  `a` picks the inputs and outputs to record (none ticked: all of them), a start trigger (a
  variable, `>` `>=` `<` `<=`, a value; empty: at once), a stop trigger (the same; empty: none)
  and a duration in s (empty: no limit). The list shows each one's id, state (`ARMED`, `RUNNING`,
  `FINISHED`), the rows held and what it records in short (`speed from speed>100 2 s`); the plot
  shows the selected one, with the same keys as on Monitor (cursor A by click: `a` arms). Rows
  are fetched while it records, up to 200 000 per variable. `x` stops it, `d` frees it in the
  runner (asking first while it still records), `e` writes all of it to
  `krumpir-<card>-capture-<id>-YYYYMMDD-HHMMSS.csv`. The runner holds up to 8 per load, the one
  of the plot included; a reset (also the one before starting a stopped run again), a new load or
  an unload frees them in the runner: those with rows stay in the list as `freed`, until `d`, and
  one the runner no longer knows (a restarted runner) is `lost`, its rows kept too.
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

A request the runner refuses is shown by its code: what it means and what to do (`not while the
run is RUNNING: stop it first`, `this variable cannot be written`, ...), then the runner's own text
in brackets. In the events pane, and in the note of the Load form.

**Settings** are remembered between starts in `krumpir-tui.json`, in `%APPDATA%\krumpir` on
Windows and `$XDG_CONFIG_HOME/krumpir` (or `~/.config/krumpir`) elsewhere: the runners'
addresses (used when none is given), each controller's address and checked signals, the checked
variables and the plot mode of each Monitor page, and the width and hiding of the list pane. It
is read at start and written on quit; a broken file is ignored (said on quit) and then replaced.
Delete it to start fresh.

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
