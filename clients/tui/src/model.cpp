#include "model.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace krumpir
{

namespace
{

double num(const json &j, const char *key)
{
  const auto it = j.find(key);
  return it != j.end() && it->is_number() ? it->get<double>() : 0.0;
}

std::string str(const json &j, const char *key)
{
  const auto it = j.find(key);
  return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// A CSV cell: quoted when it holds a comma, a quote or a line break, the quotes doubled.
std::string cell(const std::string &s)
{
  if (s.find_first_of(",\"\r\n") == std::string::npos) {
    return s;
  }
  std::string q = "\"";
  for (const char c : s) {
    q += c == '"' ? "\"\"" : std::string(1, c);
  }
  return q + '"';
}

void number(std::ostream &out, double v)
{
  if (std::isfinite(v)) {
    char b[32];
    std::snprintf(b, sizeof b, "%.17g", v);
    out << b;
  }
}

bool readable(const std::string &state)
{
  return state == "INITIALIZED" || state == "RUNNING" || state == "STOPPED";
}

} // namespace

double steady_s()
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A triple agrees when its offset is within its own err of the kept one, plus a margin for the
// runner's steps and pacing jitter.
void ClockFit::add(double send, double recv, double t)
{
  const double o = t - (send + recv) / 2, e = (recv - send) / 2;
  if (std::isnan(offset)) {
    offset = o;
    err = e;
    paced = true;
  } else if (paced && std::abs(o - offset) > std::max(0.01, 4 * err) + e) {
    paced = false;
  } else if (paced && e < err) {
    offset = o;
    err = e;
  }
}

bool ends_with(const std::string &s, const std::string &tail)
{
  return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

std::size_t write_csv(std::ostream &out, const std::vector<std::string> &names,
                      const std::vector<std::vector<Sample>> &series)
{
  out << 't';
  for (const auto &name : names) {
    out << ',' << cell(name);
  }
  out << '\n';
  std::vector<std::size_t> at(series.size(), 0);
  std::size_t rows = 0;
  for (;;) {
    double t = INFINITY;
    for (std::size_t k = 0; k < series.size(); k++) {
      if (at[k] < series[k].size()) {
        t = std::min(t, series[k][at[k]].t);
      }
    }
    if (t == INFINITY) {
      return rows;
    }
    number(out, t);
    for (std::size_t k = 0; k < series.size(); k++) {
      out << ',';
      if (at[k] < series[k].size() && series[k][at[k]].t == t) {
        number(out, series[k][at[k]++].v);
      }
    }
    out << '\n';
    rows++;
  }
}

std::string write_csv_file(std::mutex &mu, const std::map<std::string, std::deque<Sample>> &history,
                           const std::vector<std::string> &names, double t0, double t1,
                           const std::string &stem, const std::string &dir)
{
  const bool all = std::isnan(t0) || std::isnan(t1);
  std::vector<std::vector<Sample>> series(names.size());
  {
    std::lock_guard<std::mutex> lock(mu);
    for (std::size_t k = 0; k < names.size(); k++) {
      const auto it = history.find(names[k]);
      if (it == history.end()) {
        continue;
      }
      for (const auto &x : it->second) {
        if (all || (x.t >= t0 && x.t <= t1)) {
          series[k].push_back(x);
        }
      }
    }
  }
  return write_csv_file(names, series, stem, dir);
}

std::string write_csv_file(const std::vector<std::string> &names,
                           const std::vector<std::vector<Sample>> &series, const std::string &stem,
                           const std::string &dir)
{
  namespace fs = std::filesystem;
  double first = INFINITY, last = -INFINITY;
  for (const auto &x : series) {
    if (!x.empty()) {
      first = std::min(first, x.front().t);
      last = std::max(last, x.back().t);
    }
  }
  if (!(last >= first)) {
    return "nothing to export";
  }
  char stamp[32];
  const std::time_t now = std::time(nullptr);
  std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", std::localtime(&now));
  const std::string base = "krumpir-" + stem + "-" + stamp;
  fs::path path = fs::path(dir) / (base + ".csv");
  std::error_code ec;
  for (int n = 2; fs::exists(path, ec); n++) {
    path = fs::path(dir) / (base + "-" + std::to_string(n) + ".csv");
  }
  const fs::path abs = fs::absolute(path, ec);
  const std::string shown = (ec ? path : abs).string();
  std::ofstream f(path, std::ios::binary); // \n stays \n
  if (!f) {
    return "export failed: " + shown + ": " + std::strerror(errno);
  }
  const std::size_t rows = write_csv(f, names, series);
  f.close();
  if (!f) {
    fs::remove(path, ec);
    return "export failed: " + shown + ": write failed";
  }
  char line[96];
  std::snprintf(line, sizeof line, "exported %zu rows of %zu signals, t %g .. %g s, to ", rows,
                names.size(), first, last);
  return line + shown;
}

const std::vector<Preset> &presets()
{
  static const std::vector<Preset> p{
      {"constant", {"value"}, {""}},
      {"step", {"from", "after s", "to"}, {"", "1", ""}},
      {"ramp", {"from", "to", "over s"}, {"", "", "1"}},
      {"sine", {"offset", "amplitude", "freq Hz"}, {"", "1", "1"}},
      {"pulse", {"low", "high", "period s", "duty 0..1"}, {"", "1", "1", "0.5"}},
  };
  return p;
}

json preset(const std::string &input, std::size_t kind, const std::vector<double> &f)
{
  switch (kind) {
  case 0:
    return {{"input", input}, {"kind", "constant"}, {"value", f.at(0)}};
  case 1: // the signal starts now, so the step is `after` seconds from now
    if (!(f.at(1) > 0)) {
      return {{"input", input}, {"kind", "constant"}, {"value", f.at(2)}};
    }
    return {{"input", input},
            {"segments",
             {{{"kind", "const"}, {"value", f.at(0)}, {"duration", f.at(1)}},
              {{"kind", "const"}, {"value", f.at(2)}}}}};
  case 2: // then holds `to`
    return {{"input", input},
            {"segments",
             {{{"kind", "ramp"}, {"from", f.at(0)}, {"to", f.at(1)}, {"duration", f.at(2)}}}}};
  case 3:
    return {{"input", input},
            {"kind", "sine"},
            {"offset", f.at(0)},
            {"amplitude", f.at(1)},
            {"freq_hz", f.at(2)}};
  case 4:
    return {{"input", input},
            {"segments",
             {{{"kind", "pulse"},
               {"low", f.at(0)},
               {"high", f.at(1)},
               {"period", f.at(2)},
               {"duty", f.at(3)}}}}};
  default:
    throw std::out_of_range("no preset " + std::to_string(kind));
  }
}

Model::Model(std::function<void()> on_change, std::chrono::milliseconds period,
             std::chrono::milliseconds retry)
    : on_change_(std::move(on_change)), period_(period), retry_(retry),
      thread_([this] { worker(); })
{
}

Model::~Model()
{
  {
    std::lock_guard<std::mutex> lock(qmu_);
    quit_ = true;
  }
  cv_.notify_one();
  thread_.join();
}

void Model::post(std::function<void()> job)
{
  {
    std::lock_guard<std::mutex> lock(qmu_);
    jobs_.push_back(std::move(job));
  }
  cv_.notify_one();
}

void Model::event(const std::string &text)
{
  char stamp[16];
  const std::time_t now = std::time(nullptr);
  std::strftime(stamp, sizeof stamp, "%H:%M:%S ", std::localtime(&now)); // worker thread only
  std::lock_guard<std::mutex> lock(mu_);
  snap_.events.push_back(stamp + text);
  if (snap_.events.size() > kEvents) {
    snap_.events.pop_front();
  }
}

// Runs one step of work and turns its failure into an event: a refused request leaves the
// connection as it is, a broken link marks the model disconnected (reconnecting, when the user
// connected it).
void Model::guarded(const std::function<void()> &job)
{
  try {
    job();
  } catch (const ServiceError &e) {
    event(std::string("error: ") + e.what());
  } catch (const LinkError &e) {
    bool told;
    {
      std::lock_guard<std::mutex> lock(mu_);
      told = snap_.reconnecting;
      snap_.connected = false;
      snap_.reconnecting = want_;
    }
    if (!told) {
      tried_ = std::chrono::steady_clock::now();
      event(std::string("disconnected: ") + e.what() + (want_ ? ", reconnecting" : ""));
    }
  } catch (const json::exception &e) {
    event(std::string("bad reply: ") + e.what());
  }
}

void Model::worker()
{
  std::unique_lock<std::mutex> lock(qmu_);
  while (!quit_) {
    cv_.wait_for(lock, period_, [this] { return quit_ || !jobs_.empty(); });
    while (!jobs_.empty() && !quit_) {
      auto job = std::move(jobs_.front());
      jobs_.pop_front();
      lock.unlock();
      {
        std::lock_guard<std::mutex> g(mu_);
        snap_.busy = true;
      }
      on_change_();
      guarded(job);
      {
        std::lock_guard<std::mutex> g(mu_);
        snap_.busy = false;
      }
      lock.lock();
    }
    if (quit_) {
      break;
    }
    lock.unlock();
    if (want_ && !svc_.is_open() && std::chrono::steady_clock::now() - tried_ >= retry_) {
      guarded([this] { reconnect(); });
    }
    if (svc_.is_open()) {
      guarded([this] { poll(); });
    }
    on_change_();
    lock.lock();
  }
}

void Model::poll()
{
  const double send = steady_s();
  const json st = svc_.call("state");
  const double recv = steady_s();
  const std::string state = str(st, "state");
  std::string from;
  bool need_vars = false, read = false;
  std::vector<std::string> names;
  {
    std::lock_guard<std::mutex> lock(mu_);
    from = snap_.state;
    snap_.state = state;
    snap_.fault = str(st, "fault");
    snap_.fmu = str(st, "fmu");
    snap_.t = num(st, "t");
    snap_.step = num(st, "step");
    snap_.duration = num(st, "duration");
    snap_.steps = num(st, "steps");
    snap_.overruns = num(st, "overruns");
    snap_.late = num(st, "late");
    snap_.max_step_ns = num(st, "max_step_ns");
    snap_.max_wake_ns = num(st, "max_wake_ns");
    if (state == "RUNNING") {
      if (from != "RUNNING") {
        snap_.clock = ClockFit{};
      }
      snap_.clock.add(send, recv, snap_.t);
    }
    if (state == "IDLE") {
      snap_.vars.clear();
      snap_.history.clear();
      snap_.loaded.clear();
      snap_.clock = ClockFit{};
    }
    need_vars = state != "IDLE" && snap_.vars.empty();
    read = readable(state);
  }
  if (!from.empty() && from != state) {
    event("state " + from + " -> " + state);
    if (state == "FAULT") {
      event("fault: " + str(st, "fault"));
    }
  }
  if (state == "IDLE") {
    cap_id_ = -1;
  }
  if (need_vars) {
    fetch_vars();
  }
  if (!read) {
    return;
  }
  if (cap_id_ >= 0) {
    try {
      fetch_capture();
    } catch (const ServiceError &e) { // e.g. a restarted runner: the id is gone
      cap_id_ = -1;
      cap_from_ = 0;
      captured_.clear();
      event(std::string("capture lost, polling instead: ") + e.what());
    }
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto &v : snap_.vars) {
      names.push_back(v.name);
    }
  }
  if (names.empty()) {
    return;
  }
  const json values = svc_.call("read", {{"names", names}}).at("values");
  std::lock_guard<std::mutex> lock(mu_);
  for (auto &v : snap_.vars) {
    const auto it = values.find(v.name);
    v.value = it != values.end() && it->is_number() ? it->get<double>() : NAN;
    const bool captured =
        cap_id_ >= 0 && std::find(captured_.begin(), captured_.end(), v.name) != captured_.end();
    if (state == "RUNNING" && !captured) {
      add_sample(v.name, snap_.t, v.value);
    }
  }
}

void Model::add_sample(const std::string &name, double t, double v)
{
  auto &h = snap_.history[name];
  if (h.empty() || t > h.back().t) {
    h.push_back({t, v});
    if (h.size() > kHistory) {
      h.pop_front();
    }
  }
}

// The rows the start capture recorded since the last fetch. When it has finished with nothing
// new (the run ended, or its buffer is full on an endless run) the polled values take over.
void Model::fetch_capture()
{
  const json r = svc_.call("capture_fetch", {{"id", cap_id_}, {"from", cap_from_}});
  const json &names = r.at("names");
  const json &rows = r.at("rows");
  if (rows.empty() && str(r, "capture_state") == "FINISHED") {
    free_capture();
    return;
  }
  cap_from_ += rows.size();
  captured_ = names.get<std::vector<std::string>>();
  std::lock_guard<std::mutex> lock(mu_);
  for (const auto &row : rows) {
    const double t = row.at(0).get<double>();
    for (std::size_t k = 1; k < names.size() && k < row.size(); k++) {
      add_sample(names[k].get<std::string>(), t, row[k].is_number() ? row[k].get<double>() : NAN);
    }
  }
}

// Gives the start capture's id back for a later one. A runner without capture_free refuses;
// its reset and unload free it.
void Model::free_capture()
{
  if (cap_id_ >= 0) {
    try {
      svc_.call("capture_free", {{"id", cap_id_}});
    } catch (const ServiceError &) {
    }
  }
  cap_id_ = -1;
  cap_from_ = 0;
  captured_.clear();
}

// The Float64 variables a run is watched and steered by, inputs first, then outputs, then
// tunable parameters.
void Model::fetch_vars()
{
  const json all = svc_.call("variables").at("variables");
  std::vector<Variable> vars;
  for (const char *kind : {"input", "output", "param"}) {
    for (const auto &v : all) {
      const std::string causality = str(v, "causality");
      const bool param = causality == "parameter" && v.value("tunable", false);
      if (str(v, "type") == "Float64" && (causality == kind || (param && kind[0] == 'p'))) {
        const auto limit = [&v](const char *key) {
          const auto it = v.find(key);
          return it != v.end() && it->is_number() ? it->get<double>() : double(NAN);
        };
        Variable var{str(v, "name"), kind};
        var.min = limit("min");
        var.max = limit("max");
        vars.push_back(var);
      }
    }
  }
  std::lock_guard<std::mutex> lock(mu_);
  snap_.vars = std::move(vars);
}

// The same runner again after a lost link: the snapshot and the capture are kept (a serve
// that kept running still has it). A refused or busy attempt waits for the next one.
void Model::reconnect()
{
  tried_ = std::chrono::steady_clock::now();
  std::string address;
  {
    std::lock_guard<std::mutex> lock(mu_);
    address = snap_.address;
  }
  json files;
  try {
    svc_.connect(address);
    files = svc_.call("files");
  } catch (const LinkError &) {
    return;
  } catch (const ServiceError &e) {
    if (e.code != "busy") {
      svc_.close(); // not connected: tried again
      throw;
    }
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    snap_.connected = true;
    snap_.reconnecting = false;
    snap_.scenarios = files.at("scenarios").get<std::vector<std::string>>();
    snap_.fmus = files.at("fmus").get<std::vector<std::string>>();
  }
  event("reconnected to " + address);
}

void Model::connect(std::string address)
{
  post([this, address] {
    want_ = false;
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto events = std::move(snap_.events);
      snap_ = Snapshot{};
      snap_.address = address;
      snap_.events = std::move(events);
    }
    try {
      svc_.connect(address);
    } catch (const LinkError &e) {
      event(std::string("cannot connect to ") + e.what());
      return;
    }
    json files;
    try { // the first request: a service that serves another client says so and closes
      files = svc_.call("files");
    } catch (const ServiceError &e) {
      if (e.code != "busy") {
        throw;
      }
      event("cannot connect to " + address + ": " + e.what());
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      snap_.connected = true;
    }
    want_ = true;
    event("connected to " + address);
    std::lock_guard<std::mutex> lock(mu_);
    snap_.scenarios = files.at("scenarios").get<std::vector<std::string>>();
    snap_.fmus = files.at("fmus").get<std::vector<std::string>>();
  });
}

void Model::disconnect()
{
  post([this] {
    want_ = false;
    svc_.close();
    cap_id_ = -1;
    cap_from_ = 0;
    captured_.clear();
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto events = std::move(snap_.events);
      std::string address = std::move(snap_.address);
      snap_ = Snapshot{};
      snap_.address = std::move(address);
      snap_.events = std::move(events);
    }
    event("disconnected");
  });
}

void Model::refresh_files()
{
  post([this] {
    const json files = svc_.call("files");
    std::lock_guard<std::mutex> lock(mu_);
    snap_.scenarios = files.at("scenarios").get<std::vector<std::string>>();
    snap_.fmus = files.at("fmus").get<std::vector<std::string>>();
  });
}

void Model::describe(std::string path)
{
  post([this, path] {
    json reply;
    try {
      reply = svc_.call("describe", {{ends_with(path, ".fmu") ? "fmu" : "scenario", path}});
    } catch (const ServiceError &e) {
      reply = {{"text", ""}, {"problem", e.what()}};
    }
    std::lock_guard<std::mutex> lock(mu_);
    snap_.described_path = path;
    snap_.described = std::move(reply);
    snap_.note.clear();
  });
}

void Model::note(const std::string &text, bool ok)
{
  {
    std::lock_guard<std::mutex> lock(mu_);
    snap_.note = text;
    snap_.note_ok = ok;
  }
  event(text);
}

// args: what `load` takes. A refusal is the form's note as well as an event.
void Model::do_load(const std::string &label, const json &args)
{
  setpoints_.clear(); // another scenario: start clean
  if (str(svc_.call("state"), "state") != "IDLE") {
    svc_.call("unload");
    event("unloaded the previous run");
  }
  try {
    svc_.call("load", args);
  } catch (const ServiceError &e) {
    note(std::string("not loaded: ") + e.what(), false);
    return;
  }
  cap_id_ = -1;
  {
    std::lock_guard<std::mutex> lock(mu_);
    snap_.loaded = label;
    snap_.vars.clear();
    snap_.history.clear();
    snap_.clock = ClockFit{};
  }
  note("loaded " + label, true);
}

void Model::load(std::string path)
{
  post([this, path] {
    if (ends_with(path, ".fmu")) {
      do_load(path, {{"toml", str(svc_.call("init", {{"fmu", path}}), "toml")}});
    } else {
      do_load(path, {{"scenario", path}});
    }
  });
}

void Model::load_text(std::string label, std::string toml)
{
  post([this, label, toml] { do_load(label + " (edited)", {{"toml", toml}}); });
}

void Model::check(std::string toml)
{
  post([this, toml] {
    try {
      svc_.call("check", {{"toml", toml}});
      note("check: ok, the runner takes it", true);
    } catch (const ServiceError &e) {
      note(std::string("check: ") + e.what(), false);
    }
  });
}

void Model::save(std::string path, std::string toml, bool overwrite)
{
  post([this, path, toml, overwrite] {
    try {
      svc_.call("save", {{"path", path}, {"toml", toml}, {"overwrite", overwrite}});
    } catch (const ServiceError &e) {
      note(std::string("not saved: ") + e.what(), false);
      return;
    }
    note("saved " + path, true);
    const json files = svc_.call("files");
    std::lock_guard<std::mutex> lock(mu_);
    snap_.scenarios = files.at("scenarios").get<std::vector<std::string>>();
  });
}

void Model::start()
{
  post([this] {
    const std::string st = str(svc_.call("state"), "state");
    if (st == "STOPPED" || st == "FAULT") {
      do_reset();
    }
    free_capture();
    try { // every input and output from step 0; refused once running: then polling only
      cap_id_ = svc_.call("capture_start").at("id").get<int>();
    } catch (const ServiceError &) {
    }
    svc_.call("start");
    event("started");
  });
}

void Model::stop()
{
  post([this] { event("stop: " + str(svc_.call("stop"), "state")); });
}

void Model::write(std::string name, double value)
{
  post([this, name, value] {
    svc_.call("write", {{"values", {{name, value}}}});
    setpoints_[name] = {false, value};
    char line[160];
    std::snprintf(line, sizeof line, "%s = %.6g", name.c_str(), value);
    event(line);
  });
}

void Model::signal(json stimulus)
{
  post([this, stimulus] {
    svc_.call("signal", {{"stimulus", stimulus}});
    setpoints_[stimulus["input"].get<std::string>()] = {true, stimulus};
    json what = stimulus;
    what.erase("input");
    event(stimulus["input"].get<std::string>() + ": " + what.dump());
  });
}

void Model::export_csv(std::vector<std::string> names, double t0, double t1)
{
  post([this, names, t0, t1, stem = export_stem] {
    event(write_csv_file(mu_, snap_.history, names, t0, t1, stem, ""));
  });
}

void Model::export_csv(std::vector<std::string> names, std::vector<std::vector<Sample>> series)
{
  post([this, names, series, stem = export_stem] {
    event(write_csv_file(names, series, stem, ""));
  });
}

void Model::do_reset()
{
  const json s = svc_.call("reset").at("summary");
  cap_id_ = -1;
  {
    std::lock_guard<std::mutex> lock(mu_);
    snap_.history.clear();
    snap_.clock = ClockFit{};
  }
  char line[160];
  std::snprintf(line, sizeof line, "reset: the run of %.0f steps ended, again from t = 0",
                num(s, "steps"));
  event(line);
  for (const auto &[name, sp] : setpoints_) { // keep what was set: the run starts with it again
    try {
      if (sp.first) {
        svc_.call("signal", {{"stimulus", sp.second}});
      } else {
        svc_.call("write", {{"values", {{name, sp.second}}}});
      }
    } catch (const ServiceError &e) {
      event("not kept: " + name + ": " + e.what());
    }
  }
}

void Model::reset()
{
  post([this] { do_reset(); });
}

void Model::unload()
{
  post([this] {
    const json s = svc_.call("unload").at("summary");
    setpoints_.clear();
    if (str(s, "state") == "IDLE") {
      event("nothing to unload");
      return;
    }
    char line[160];
    std::snprintf(line, sizeof line, "unloaded: %.0f steps, %.0f overruns, step max %.0f us",
                  num(s, "steps"), num(s, "overruns"), num(s, "max_step_ns") / 1e3);
    event(line);
  });
}

} // namespace krumpir
