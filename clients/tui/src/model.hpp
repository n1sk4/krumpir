#pragma once

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

#include "service.hpp"

namespace krumpir
{

struct Variable {
  std::string name;
  std::string kind; // "input", "output" or "param" (tunable parameter)
  double value = NAN;
  double min = NAN, max = NAN; // limits for a written value; NaN: the service gave none
};

struct Sample {
  double t, v;
};

// A sample after the last one of h; the oldest goes past cap.
void append(std::deque<Sample> &h, double t, double v, std::size_t cap);

// Seconds on the steady clock: the time both models' snapshots share.
double steady_s();

// The runner's t against the steady clock, from (send, recv, t) triples: t was read between send
// and recv. The triple with the shortest round trip gives offset = t - (send + recv) / 2 and
// err = (recv - send) / 2, so runner t = steady s + offset, within err. Paced while every triple
// agrees with it; one that does not (t runs faster or slower than the clock) ends that for good.
// ponytail: no drift correction (crystal ~50 ppm, a few ms a minute); a slope fit if it shows.
struct ClockFit {
  double offset = NAN, err = NAN;
  bool paced = false;
  void add(double send, double recv, double t);
};

// A capture the user armed (Model::arm): its triggers as sent, and the rows fetched so far.
struct Capture {
  int id;
  std::vector<std::string> vars; // as sent; [] (all of them) until the first fetch names them
  json start, stop;              // {var, op, value}, null: at once / none
  double duration;               // s, 0: no limit
  std::string
      state; // ARMED, RUNNING, FINISHED; "lost" or "freed" (a reset): the runner has it no more
  std::size_t rows_held = 0; // rows fetched so far (history drops the oldest past kHistory)
  std::map<std::string, std::deque<Sample>> history; // per variable, as Snapshot::history
};

// text, stamped with the time of day, after events (guarded by mu); the oldest goes past max.
// Worker thread only (std::localtime).
void push_event(std::mutex &mu, std::deque<std::string> &events, const std::string &text,
                std::size_t max);

// The commands the UI posts to a model's worker thread, run by it in order.
class JobQueue
{
public:
  void post(std::function<void()> job);
  void quit(); // the worker stops after the job it runs
  bool quitting();
  // Waits up to `wait` for a job, then runs the queued ones in order, each by run(job) with busy
  // (guarded by mu) set meanwhile. False once quit.
  bool drain(std::chrono::milliseconds wait, std::mutex &mu, bool &busy,
             const std::function<void(const std::function<void()> &)> &run);

private:
  std::mutex mu_; // guards jobs_ and quit_
  std::condition_variable cv_;
  std::deque<std::function<void()>> jobs_;
  bool quit_ = false;
};

// What the UI shows. Written by the model's worker, read under Model::view.
struct Snapshot {
  std::string address;
  bool connected = false;
  bool reconnecting = false; // the link was lost: tried again every `retry` until Disconnect
  bool busy = false;         // a command is on its way
  std::vector<std::string> scenarios, fmus;
  // The runner's `describe` reply for described_path (a scenario, or an FMU's starter)
  std::string described_path;
  json described;
  // The last check, save or load of the form: what the runner said ("" none yet)
  std::string note;
  bool note_ok = false;

  // The service's session ("" until the first reply)
  std::string state, fault, fmu;
  double t = 0, step = 0, duration = 0; // duration 0: runs until stopped
  double steps = 0, overruns = 0, max_step_ns = 0, max_wake_ns = 0;
  double late = 0;    // steps the uart controller did not answer in time
  std::string loaded; // what this client loaded ("" when it found the run already loaded)
  ClockFit clock;     // fitted while RUNNING, fresh for each run, kept once it stops

  std::vector<Variable> vars; // inputs, outputs, tunable parameters
  // Per variable. Inputs and outputs come from a capture armed at start (every step, also for
  // unpaced runs); parameters, and runs started elsewhere, from the polled values.
  std::map<std::string, std::deque<Sample>> history;
  std::vector<Capture> captures;  // armed by the user, oldest first
  std::deque<std::string> events; // oldest first
};

// The runner as the UI sees it. A worker thread owns the connection: it runs the commands the UI
// posts, in order, and polls the session every `period` (state, then the variables). The UI never
// waits on the network; it reads the snapshot and is told when it changed. A lost link is tried
// again every `retry`, keeping what is shown; nothing is sent again.
class Model
{
public:
  static constexpr std::size_t kHistory = 200000; // samples per variable, oldest dropped
  static constexpr std::size_t kEvents = 200;

  explicit Model(std::function<void()> on_change,
                 std::chrono::milliseconds period = std::chrono::milliseconds(100),
                 std::chrono::milliseconds retry = std::chrono::seconds(2));
  ~Model();
  Model(const Model &) = delete;
  Model &operator=(const Model &) = delete;

  template <class F> auto view(F &&f) const
  {
    std::lock_guard<std::mutex> lock(mu_);
    return f(static_cast<const Snapshot &>(snap_));
  }

  void connect(std::string address);
  void disconnect(); // closes the link and clears what was shown; a run goes on in the runner
  void refresh_files();
  void describe(std::string path); // a .toml, or an .fmu as its `init` starter scenario
  void load(std::string path);     // a .toml as it is, an .fmu as its `init` starter scenario
  void load_text(std::string label, std::string toml); // an edited scenario; label: its file
  void check(std::string toml);                        // against the FMU, without loading
  void save(std::string path, std::string toml, bool overwrite); // scenarios/<name>.toml
  void start(); // on a STOPPED or FAULT run: resets first, so it runs again from t = 0
  void stop();
  void reset(); // STOPPED or FAULT -> INITIALIZED: the same scenario again
  void unload();
  void write(std::string name, double value); // an input (replaces its signal) or a tunable param
  void signal(json stimulus);                 // one io.stimulus entry, see preset()
  // A capture of vars ([]: every input and output) between the triggers ({var, op, value}, null:
  // at once / none), for at most duration s (0: no limit). Polled until it has finished; a reset
  // or unload frees it in the runner: it stays in the list as "freed" while it holds rows.
  void arm(std::vector<std::string> vars, json start, json stop, double duration);
  void stop_capture(int id); // ends the recording; the rows stay
  // Gives snapshot captures[index] back to the runner and drops it from the list; id: its id, so
  // nothing is freed when the list changed in between.
  void free_capture(std::size_t index, int id);
  // Series copied already (series[k] is names[k]'s, sorted by t) to a CSV in the current
  // directory; the event says where. Needs no link. stem: the start of the file name, "":
  // export_stem.
  void export_csv(std::vector<std::string> names, std::vector<std::vector<Sample>> series,
                  std::string stem = "");
  std::string export_stem = "runner"; // the start of an export's file name; set before exporting

private:
  void worker();
  void guarded(const std::function<void()> &job);
  void reconnect(); // worker thread
  void poll();
  void fetch_vars();
  void fetch_start_capture();
  void free_start_capture();   // worker thread
  void forget_start_capture(); // without freeing it in the runner; worker thread
  void fetch_captures();       // the user's, worker thread
  std::size_t drop_captures(); // the runner freed them (reset, unload); worker thread
  void do_reset();             // worker thread
  void event(const std::string &text) { push_event(mu_, snap_.events, text, kEvents); }
  void clear_snapshot(std::string address);    // a fresh one, the events kept; caller holds mu_
  void set_files(const json &files);           // the runner's `files` reply; caller holds mu_
  void note(const std::string &text, bool ok); // the form's note and an event (takes the lock)
  void do_load(const std::string &label, const json &args); // worker thread
  std::string why(const ServiceError &e) const;             // explain() in the shown state

  Service svc_;
  std::map<std::string, std::pair<bool, json>>
      setpoints_;                     // per name: (is a signal, its value or
                                      // stimulus); replayed after a reset (worker thread only)
  int cap_id_ = -1;                   // the capture armed at start, -1: none (worker thread only)
  std::size_t cap_from_ = 0;          // rows of it fetched so far
  std::vector<std::string> captured_; // its variables; the others are polled
  bool want_ = false; // connected by the user: a lost link is tried again (worker thread only)
  std::chrono::steady_clock::time_point tried_; // the last loss or attempt
  std::function<void()> on_change_;
  std::chrono::milliseconds period_, retry_;

  mutable std::mutex mu_; // guards snap_
  Snapshot snap_;

  JobQueue jobs_;
  std::thread thread_; // last: starts after everything above exists
};

bool ends_with(const std::string &s, const std::string &tail);

// A refusal as one line: what its code means and what to do, then the runner's own text in
// brackets when it adds to that. state: the session's state when it was refused (for bad_state).
// A service that sends no code, or one this client does not know, gives the runner's text as it is.
std::string explain(const ServiceError &e, const std::string &state);

// The series as CSV: `t,<name>,...`, one row per distinct t of any of them, ascending; a series
// without a sample at that t, or a NaN or inf value, is an empty cell (never interpolated).
// Numbers %.17g, \n line ends. series[k] is names[k]'s, sorted by t. Returns the rows written.
std::size_t write_csv(std::ostream &out, const std::vector<std::string> &names,
                      const std::vector<std::vector<Sample>> &series);
// The samples of names in history with t in [t0, t1] (NaN: all), copied under mu, written to
// dir/krumpir-<stem>-YYYYMMDD-HHMMSS.csv (dir "": the current directory); a file that exists is
// never written over: -2, -3, ... Returns the event text. Worker thread (std::localtime).
std::string write_csv_file(std::mutex &mu, const std::map<std::string, std::deque<Sample>> &history,
                           const std::vector<std::string> &names, double t0, double t1,
                           const std::string &stem, const std::string &dir);
// The same for series copied already (series[k] is names[k]'s, sorted by t). Worker thread.
std::string write_csv_file(const std::vector<std::string> &names,
                           const std::vector<std::vector<Sample>> &series, const std::string &stem,
                           const std::string &dir);

// Signal presets for an input, as the `signal` op takes them. Each has up to four numbers, in
// the order of its `fields` (the UI's labels and defaults).
struct Preset {
  const char *name;
  std::vector<const char *> fields;
  std::vector<const char *> defaults; // "" = the input's current value
};
const std::vector<Preset> &presets();
// The stimulus for presets()[kind] with numbers f (same order as its fields), starting now.
json preset(const std::string &input, std::size_t kind, const std::vector<double> &f);

} // namespace krumpir
