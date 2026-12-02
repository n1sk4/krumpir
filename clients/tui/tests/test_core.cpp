// The service client and the model against a fake `krumpir serve` in this process: framing,
// errors, timeouts, and the model's polling (state, variables, history). Runs on every platform;
// the real service is covered by runner/tests/test_serve.py.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <algorithm>
#include <asio.hpp>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>

#include "fake_server.hpp"
#include "model.hpp"
#include "service.hpp"
#include "settings.hpp"

using asio::ip::tcp;
using krumpir::json;
using namespace std::chrono_literals;

TEST_CASE("service: request, reply, refusal, closed connection")
{
  FakeServer srv([](const json &req) -> json {
    if (req["op"] == "info") {
      return {{"ok", true}, {"protocol", 1}, {"echo", req["x"]}};
    }
    return {{"ok", false}, {"error", "unknown op 'nope'"}};
  });
  krumpir::Service svc;
  svc.connect(srv.address());
  json r = svc.call("info", {{"x", 7}});
  CHECK(r["protocol"] == 1);
  CHECK(r["echo"] == 7);
  CHECK_THROWS_WITH_AS(svc.call("nope"), "unknown op 'nope'", krumpir::ServiceError);
  CHECK(svc.is_open()); // a refusal keeps the connection
  svc.close();
  CHECK_THROWS_AS(svc.call("info"), krumpir::LinkError);
}

TEST_CASE("service: a refusal's code; busy closes the link")
{
  FakeServer srv([](const json &req) -> json {
    if (req["op"] == "read") {
      return {{"ok", false}, {"code", "not_found"}, {"error", "'x' is not a variable"}};
    }
    if (req["op"] == "state") {
      return {{"ok", false}, {"error", "an older service"}};
    }
    return {{"ok", false}, {"code", "busy"}, {"error", "another client is connected"}};
  });
  krumpir::Service svc;
  svc.connect(srv.address());
  auto code = [&](const char *op) {
    try {
      svc.call(op);
    } catch (const krumpir::ServiceError &e) {
      return e.code;
    }
    return std::string("none");
  };
  CHECK(code("read") == "not_found");
  CHECK(code("state").empty());
  CHECK(svc.is_open());
  CHECK(code("info") == "busy");
  CHECK_FALSE(svc.is_open());
}

TEST_CASE("explain: every code says what it means; an unknown one gives the runner's text")
{
  using krumpir::explain;
  using krumpir::ServiceError;
  const std::pair<const char *, const char *> codes[] = {
      {"bad_request", "did not take the request"},
      {"not_found", "has no such"},
      {"not_writable", "cannot be written"},
      {"bad_scenario", "does not parse"},
      {"exists", "replace it if it exists"},
      {"limit", "over a limit"},
      {"timeout", "did not answer"},
      {"fault", "returned an error"},
      {"internal", "failed inside"},
      {"busy", "another client"},
  };
  for (const auto &[code, says] : codes) {
    const std::string line = explain(ServiceError("why", code), "LOADED");
    CHECK_MESSAGE(line.find(says) != std::string::npos, code, ": ", line);
    CHECK_MESSAGE(line.find("(why)") != std::string::npos, code, ": ", line);
  }
  CHECK(explain(ServiceError("x", "bad_state"), "RUNNING") ==
        "not while the run is RUNNING: stop it first (x)");
  CHECK(explain(ServiceError("x", "bad_state"), "IDLE").find("load a scenario first") !=
        std::string::npos);
  CHECK(explain(ServiceError("another client is connected", "busy"), "") ==
        "another client is connected: disconnect it first");
  CHECK(explain(ServiceError("as it is", "new_code"), "IDLE") == "as it is");
  CHECK(explain(ServiceError("as it is"), "IDLE") == "as it is");
}

TEST_CASE("service: a reply that never comes times out and closes")
{
  FakeServer srv([](const json &) { return json(); });
  krumpir::Service svc(100ms);
  svc.connect(srv.address());
  CHECK_THROWS_AS(svc.call("state"), krumpir::LinkError);
  CHECK_FALSE(svc.is_open());
}

TEST_CASE("service: nobody listening")
{
  std::string address;
  {
    asio::io_context io;
    tcp::acceptor a(io, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
    address = "127.0.0.1:" + std::to_string(a.local_endpoint().port());
  } // closed again: the port is free
  krumpir::Service svc(1s);
  CHECK_THROWS_AS(svc.connect(address), krumpir::LinkError);
}

// A session that loads, runs (t grows by 0.1 per state request), and reads x = 2 t. With
// `capture`, x is also recorded by a capture (every "step"), u is not.
static void watch(bool capture)
{
  std::string state = "IDLE";
  double t = 0;
  json rows = json::array();
  FakeServer srv([&](const json &req) -> json {
    const std::string op = req["op"];
    json ok = {{"ok", true}};
    if (op == "files") {
      ok["scenarios"] = {"scenarios/a.toml"};
      ok["fmus"] = {"fmus/a.fmu"};
    } else if (op == "state") {
      if (state == "RUNNING") {
        t += 0.1;
        rows.push_back({t - 0.05, -1.0}); // two capture rows per poll
        rows.push_back({t, -1.0});
      }
      ok["state"] = state;
      ok["fault"] = "";
      if (state != "IDLE") {
        ok["t"] = t;
        ok["step"] = 0.001;
      }
    } else if (op == "load") {
      CHECK(req["scenario"] == "scenarios/a.toml");
      state = "INITIALIZED";
    } else if (op == "start") {
      state = "RUNNING";
    } else if (op == "reset") {
      CHECK((state == "STOPPED" || state == "FAULT"));
      state = "INITIALIZED";
      t = 0;
      ok["summary"] = {{"steps", 42}};
    } else if (op == "capture_start" && capture) {
      ok["id"] = 0;
    } else if (op == "capture_fetch") {
      const std::size_t from = req["from"];
      ok["capture_state"] = "RUNNING";
      ok["names"] = {"t", "x"};
      ok["rows"] = json(rows.begin() + static_cast<std::ptrdiff_t>(from), rows.end());
    } else if (op == "variables") {
      ok["variables"] = {
          {{"name", "x"},
           {"type", "Float64"},
           {"causality", "output"},
           {"tunable", false},
           {"min", -1.5},
           {"max", nullptr}},
          {{"name", "p"}, {"type", "Float64"}, {"causality", "parameter"}, {"tunable", true}},
          {{"name", "k"}, {"type", "Float64"}, {"causality", "parameter"}, {"tunable", false}},
          {{"name", "u"}, {"type", "Float64"}, {"causality", "input"}, {"tunable", false}},
          {{"name", "n"}, {"type", "Int32"}, {"causality", "input"}, {"tunable", false}}};
    } else if (op == "read") {
      ok["values"] = json::object();
      for (const auto &n : req["names"]) {
        ok["values"][n.get<std::string>()] = n == "x" ? 2 * t : 1.0;
      }
    } else {
      return {{"ok", false}, {"error", "unexpected " + op}};
    }
    return ok;
  });

  std::atomic<int> changes{0};
  krumpir::Model m([&] { changes++; }, 10ms);
  auto until = [&](const std::function<bool(const krumpir::Snapshot &)> &cond) {
    for (int i = 0; i < 300; i++) {
      if (m.view(cond)) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  };

  m.connect(srv.address());
  REQUIRE(until([](const krumpir::Snapshot &v) { return v.connected && !v.fmus.empty(); }));
  m.load("scenarios/a.toml");
  m.start();
  REQUIRE(until([](const krumpir::Snapshot &v) {
    const auto it = v.history.find("x");
    return it != v.history.end() && it->second.size() >= 3;
  }));
  m.view([&](const krumpir::Snapshot &v) {
    REQUIRE(v.vars.size() == 3); // u, x, p: Float64 inputs, outputs, tunable parameters
    CHECK(v.vars[0].name == "u");
    CHECK(v.vars[1].name == "x");
    CHECK(v.vars[1].min == -1.5);
    CHECK(std::isnan(v.vars[1].max)); // null: no limit
    CHECK(std::isnan(v.vars[0].min)); // absent: no limit
    CHECK(v.vars[2].kind == "param");
    const auto &h = v.history.at("x");
    for (std::size_t i = 1; i < h.size(); i++) {
      CHECK(h[i].t > h[i - 1].t);                                    // one sample per new time
      CHECK(h[i].v == doctest::Approx(capture ? -1.0 : 2 * h[i].t)); // capture rows, or polled
    }
    CHECK(v.history.at("u").size() >= 1); // not in the capture: polled either way
    CHECK(v.loaded == "scenarios/a.toml");
    bool loaded = false, running = false;
    for (const auto &e : v.events) {
      loaded |= e.find("loaded scenarios/a.toml") != std::string::npos;
      running |= e.find("-> RUNNING") != std::string::npos;
    }
    CHECK(loaded);
    CHECK(running);
    return 0;
  });
  CHECK(changes > 0);
}

TEST_CASE("model: disconnect closes the link and clears what was shown")
{
  FakeServer srv([](const json &) -> json {
    return {{"ok", true},
            {"state", "IDLE"},
            {"fault", ""},
            {"scenarios", {"scenarios/a.toml"}},
            {"fmus", json::array()}};
  });
  krumpir::Model m([] {}, 10ms);
  auto until = [&](const std::function<bool(const krumpir::Snapshot &)> &cond) {
    for (int i = 0; i < 300; i++) {
      if (m.view(cond)) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  };
  m.connect(srv.address());
  REQUIRE(until([](const krumpir::Snapshot &v) { return v.connected && !v.scenarios.empty(); }));
  m.disconnect();
  REQUIRE(until([](const krumpir::Snapshot &v) { return !v.connected; }));
  m.view([&](const krumpir::Snapshot &v) {
    CHECK(v.scenarios.empty());
    CHECK(v.address == srv.address()); // kept, to connect again
    CHECK(v.events.back().find("disconnected") != std::string::npos);
    return 0;
  });
}

TEST_CASE("model: a service busy with another client says so")
{
  FakeServer srv([](const json &) -> json {
    return {{"ok", false}, {"code", "busy"}, {"error", "another client is connected"}};
  });
  krumpir::Model m([] {}, 10ms);
  m.connect(srv.address());
  bool told = false;
  for (int i = 0; i < 300 && !told; i++) {
    std::this_thread::sleep_for(10ms);
    told = m.view([](const krumpir::Snapshot &v) {
      return !v.events.empty() && v.events.back().find("cannot connect to") != std::string::npos &&
             v.events.back().find("another client is connected") != std::string::npos;
    });
  }
  CHECK(told);
  CHECK_FALSE(m.view([](const krumpir::Snapshot &v) { return v.connected; }));
}

TEST_CASE("model: a second start frees the first capture; a refusal of that is ignored")
{
  std::vector<json> seen;
  std::mutex mu;
  std::string state = "INITIALIZED";
  int next_id = 0;
  FakeServer srv([&](const json &req) -> json {
    std::lock_guard<std::mutex> lock(mu);
    seen.push_back(req);
    const std::string op = req["op"];
    json ok = {{"ok", true},
               {"fault", ""},
               {"scenarios", json::array()},
               {"fmus", json::array()},
               {"variables", json::array()},
               {"values", json::object()}};
    if (op == "start") {
      if (state != "INITIALIZED") {
        return {{"ok", false}, {"code", "bad_state"}, {"error", "cannot start in " + state}};
      }
      state = "RUNNING";
    } else if (op == "capture_start") {
      ok["id"] = next_id++;
    } else if (op == "capture_fetch") {
      ok["capture_state"] = "RUNNING";
      ok["names"] = {"t"};
      ok["rows"] = json::array();
    } else if (op == "capture_free") {
      return {{"ok", false}, {"error", "unknown op 'capture_free'"}}; // an older runner
    }
    ok["state"] = state;
    return ok;
  });
  auto starts = [&] {
    std::lock_guard<std::mutex> lock(mu);
    return std::count_if(seen.begin(), seen.end(),
                         [](const json &r) { return r["op"] == "start"; });
  };
  {
    krumpir::Model m([] {}, 10ms);
    m.connect(srv.address());
    m.start();
    m.start();
    for (int i = 0; i < 300 && starts() < 2; i++) {
      std::this_thread::sleep_for(10ms);
    }
  }
  std::lock_guard<std::mutex> lock(mu);
  std::vector<std::string> ops;
  for (const auto &r : seen) {
    const std::string op = r["op"];
    if (op == "capture_start" || op == "capture_free" || op == "start") {
      ops.push_back(op);
    }
    if (op == "capture_free") {
      CHECK(r["id"] == 0);
    }
  }
  CHECK(ops == std::vector<std::string>{"capture_start", "start", "capture_free", "capture_start",
                                        "start"});
}

// Capture 3 holds three rows and is fetched two at a time: two pages, the second FINISHED, one
// more fetch and no more. Capture 4 the runner forgets after one row. The third is refused.
TEST_CASE("model: armed captures are fetched in pages until finished, freed, or lost")
{
  std::mutex mu;
  std::vector<json> seen;
  int next_id = 3, fetches3 = 0;
  bool forgot4 = false;
  const json rows3 = {{0.1, 1.0}, {0.2, 2.0}, {0.3, 3.0}};
  FakeServer srv([&](const json &req) -> json {
    std::lock_guard<std::mutex> lock(mu);
    seen.push_back(req);
    const std::string op = req["op"];
    json ok = {{"ok", true},
               {"state", "RUNNING"},
               {"fault", ""},
               {"t", 1.0},
               {"scenarios", json::array()},
               {"fmus", json::array()},
               {"variables", json::array()}};
    if (op == "capture_start") {
      if (next_id == 5) {
        return {{"ok", false}, {"code", "limit"}, {"error", "too many captures"}};
      }
      ok["id"] = next_id++;
    } else if (op == "capture_fetch" && req["id"] == 3) {
      fetches3++;
      const std::size_t from = req["from"], to = std::min<std::size_t>(from + 2, 3);
      ok["names"] = {"t", "x"};
      ok["rows"] = json(rows3.begin() + static_cast<std::ptrdiff_t>(from),
                        rows3.begin() + static_cast<std::ptrdiff_t>(to));
      ok["capture_state"] = to == 3 ? "FINISHED" : "RUNNING";
    } else if (op == "capture_fetch") {
      if (forgot4) {
        return {{"ok", false}, {"code", "not_found"}, {"error", "no capture 4"}};
      }
      forgot4 = true;
      ok["names"] = {"t", "x", "y"};
      ok["rows"] = {{0.5, 5.0, 6.0}};
      ok["capture_state"] = "RUNNING";
    } else if (op == "reset") {
      ok["summary"] = {{"steps", 10}};
    }
    return ok;
  });
  krumpir::Model m([] {}, 10ms);
  auto until = [&](const std::function<bool(const krumpir::Snapshot &)> &cond) {
    for (int i = 0; i < 300; i++) {
      if (m.view(cond)) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  };
  auto find = [](const krumpir::Snapshot &v, int id) -> const krumpir::Capture * {
    for (const auto &c : v.captures) {
      if (c.id == id) {
        return &c;
      }
    }
    return nullptr;
  };
  const json trigger = {{"var", "x"}, {"op", ">"}, {"value", 1}};
  m.connect(srv.address());
  m.arm({"x"}, trigger, nullptr, 2.0);
  REQUIRE(until([&](const krumpir::Snapshot &v) {
    const auto *c = find(v, 3);
    return c && c->state == "FINISHED";
  }));
  std::this_thread::sleep_for(100ms); // polls that must not fetch it again
  m.view([&](const krumpir::Snapshot &v) {
    const auto &c = *find(v, 3);
    CHECK(c.rows_held == 3);
    CHECK(c.vars == std::vector<std::string>{"x"});
    CHECK(c.start == trigger);
    CHECK(c.stop.is_null());
    REQUIRE(c.history.count("x") == 1);
    const auto &x = c.history.at("x");
    REQUIRE(x.size() == 3);
    CHECK(x.back().t == 0.3);
    CHECK(x.back().v == 3.0);
    CHECK(v.history.empty()); // not the live plot's
    return 0;
  });
  {
    std::lock_guard<std::mutex> lock(mu);
    CHECK(fetches3 == 3);
    const auto armed = std::find_if(seen.begin(), seen.end(),
                                    [](const json &r) { return r["op"] == "capture_start"; });
    REQUIRE(armed != seen.end());
    CHECK((*armed)["vars"] == json{"x"});
    CHECK((*armed)["start"] == trigger);
    CHECK((*armed)["duration"] == 2.0);
    CHECK_FALSE(armed->contains("stop"));
  }
  m.free_capture(0, 3);
  m.arm({}, nullptr, nullptr, 0);
  REQUIRE(until([&](const krumpir::Snapshot &v) {
    const auto *c = find(v, 4);
    return !find(v, 3) && c && c->state == "lost";
  }));
  m.arm({}, nullptr, nullptr, 0);
  REQUIRE(until([](const krumpir::Snapshot &v) {
    return std::any_of(v.events.begin(), v.events.end(), [](const std::string &e) {
      return e.find("capture not armed") != std::string::npos &&
             e.find("counts as one") != std::string::npos;
    });
  }));
  m.view([&](const krumpir::Snapshot &v) {
    CHECK(v.captures.size() == 1);
    const auto &c = *find(v, 4);
    CHECK(c.vars == std::vector<std::string>{"x", "y"}); // named by the first fetch
    CHECK(c.history.at("y").at(0).v == 6.0);             // the rows of a lost one are kept
    return 0;
  });
  m.reset(); // the runner frees them all: one with rows stays, "freed"
  REQUIRE(until([&](const krumpir::Snapshot &v) {
    const auto *c = find(v, 4);
    return c && c->state == "freed";
  }));
  m.view([&](const krumpir::Snapshot &v) {
    CHECK(v.captures.size() == 1);
    CHECK(find(v, 4)->rows_held == 1);
    return 0;
  });
  std::lock_guard<std::mutex> lock(mu);
  CHECK(std::count_if(seen.begin(), seen.end(), [](const json &r) {
          return r["op"] == "capture_free" && r["id"] == 3;
        }) == 1);
}

TEST_CASE("clock fit: the shortest round trip gives the offset; t running ahead is not paced")
{
  krumpir::ClockFit c;
  CHECK(std::isnan(c.offset));
  CHECK_FALSE(c.paced);
  // t = clock + 100, read somewhere in each call; round trips 3, 1, 4, 0.5 (the shortest), 2 ms
  const double rtt[] = {0.003, 0.001, 0.004, 0.0005, 0.002}, at[] = {0.2, 0.9, 0.5, 0.1, 0.7};
  for (int k = 0; k < 5; k++) {
    const double send = 10.0 + k;
    c.add(send, send + rtt[k], send + at[k] * rtt[k] + 100);
  }
  CHECK(c.paced);
  CHECK(c.err == doctest::Approx(0.00025));
  CHECK(std::abs(c.offset - 100) <= c.err + 1e-9);
  const double kept = c.offset;
  c.add(20.0, 20.1, 20.0 + 100); // a longer round trip, within its own err: kept, still paced
  CHECK(c.offset == kept);
  CHECK(c.err == doctest::Approx(0.00025));
  CHECK(c.paced);

  krumpir::ClockFit fast; // t runs twice as fast as the clock
  for (int k = 0; k < 20; k++) {
    const double send = 0.1 * k;
    fast.add(send, send + 0.001, 2 * (send + 0.0005));
  }
  CHECK_FALSE(fast.paced);
  CHECK(fast.offset == doctest::Approx(0.0005)); // the first one, kept
}

// A run whose t is the steady clock + 100, stopped, then run again at + 200.
TEST_CASE("model: a paced run's t against the steady clock, fresh for each run")
{
  std::mutex mu;
  std::string state = "RUNNING";
  double offset = 100;
  FakeServer srv([&](const json &req) -> json {
    std::lock_guard<std::mutex> lock(mu);
    json ok = {{"ok", true},
               {"fault", ""},
               {"scenarios", json::array()},
               {"fmus", json::array()},
               {"variables", json::array()},
               {"values", json::object()}};
    if (req["op"] == "state") {
      ok["t"] = krumpir::steady_s() + offset;
    }
    ok["state"] = state;
    return ok;
  });
  krumpir::Model m([] {}, 10ms);
  auto until = [&](const std::function<bool(const krumpir::Snapshot &)> &cond) {
    for (int i = 0; i < 300; i++) {
      if (m.view(cond)) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  };
  auto fits = [](const krumpir::ClockFit &c, double offset) {
    return c.paced && std::abs(c.offset - offset) <= c.err + 0.05;
  };
  m.connect(srv.address());
  REQUIRE(until([](const krumpir::Snapshot &v) { return v.state == "RUNNING"; }));
  std::this_thread::sleep_for(200ms); // more triples
  CHECK(m.view([&](const krumpir::Snapshot &v) { return fits(v.clock, 100); }));
  {
    std::lock_guard<std::mutex> lock(mu);
    state = "STOPPED";
  }
  REQUIRE(until([](const krumpir::Snapshot &v) { return v.state == "STOPPED"; }));
  CHECK(m.view([&](const krumpir::Snapshot &v) { return fits(v.clock, 100); })); // kept
  {
    std::lock_guard<std::mutex> lock(mu);
    state = "RUNNING";
    offset = 200;
  }
  REQUIRE(until([](const krumpir::Snapshot &v) { return v.state == "RUNNING"; }));
  std::this_thread::sleep_for(200ms);
  CHECK(m.view([&](const krumpir::Snapshot &v) { return fits(v.clock, 200); }));
}

TEST_CASE("presets: every kind builds the stimulus the service takes")
{
  using krumpir::preset;
  REQUIRE(krumpir::presets().size() == 5);
  for (std::size_t k = 0; k < krumpir::presets().size(); k++) {
    const auto &p = krumpir::presets()[k];
    CHECK(p.fields.size() == p.defaults.size());
    CHECK(preset("u", k, std::vector<double>(p.fields.size(), 1.0))["input"] == "u");
  }
  CHECK(preset("u", 0, {2}) == json{{"input", "u"}, {"kind", "constant"}, {"value", 2.0}});
  json step = preset("u", 1, {0.1, 0.5, 0.8}); // from 0.1, after 0.5 s to 0.8
  CHECK(step["segments"][0] == json{{"kind", "const"}, {"value", 0.1}, {"duration", 0.5}});
  CHECK(step["segments"][1] == json{{"kind", "const"}, {"value", 0.8}});
  CHECK(preset("u", 1, {0.1, 0, 0.8})["kind"] == "constant"); // no delay: at once
  CHECK(preset("u", 2, {0, 1, 2})["segments"][0]["duration"] == 2.0);
  CHECK(preset("u", 3, {0, 1, 5})["freq_hz"] == 5.0);
  CHECK(preset("u", 4, {0, 1, 0.1, 0.25})["segments"][0]["duty"] == 0.25);
  CHECK_THROWS(preset("u", 5, {}));
  CHECK_THROWS(preset("u", 1, {1})); // too few numbers
}

TEST_CASE("model: write and signal send what the service expects")
{
  std::vector<json> seen;
  std::mutex mu;
  FakeServer srv([&](const json &req) -> json {
    std::lock_guard<std::mutex> lock(mu);
    seen.push_back(req);
    json ok = {{"ok", true}, {"state", "IDLE"}, {"fault", ""}};
    ok["scenarios"] = json::array();
    ok["fmus"] = json::array();
    return ok;
  });
  auto got_signal = [&] {
    std::lock_guard<std::mutex> lock(mu);
    return std::any_of(seen.begin(), seen.end(), [](const json &r) { return r["op"] == "signal"; });
  };
  {
    krumpir::Model m([] {}, 10ms);
    m.connect(srv.address());
    m.write("duty", 0.25);
    m.signal(krumpir::preset("duty", 0, {0.5}));
    for (int i = 0; i < 300 && !got_signal(); i++) {
      std::this_thread::sleep_for(10ms);
    }
  }
  std::lock_guard<std::mutex> lock(mu);
  bool wrote = false, signalled = false;
  for (const auto &r : seen) {
    wrote |= r["op"] == "write" && r["values"] == json{{"duty", 0.25}};
    signalled |= r["op"] == "signal" && r["stimulus"]["kind"] == "constant";
  }
  CHECK(wrote);
  CHECK(signalled);
}

TEST_CASE("model: start on a stopped run resets it first")
{
  std::vector<std::string> ops;
  std::mutex mu;
  std::string state = "STOPPED";
  FakeServer srv([&](const json &req) -> json {
    std::lock_guard<std::mutex> lock(mu);
    const std::string op = req["op"];
    ops.push_back(op);
    json ok = {{"ok", true},
               {"fault", ""},
               {"scenarios", json::array()},
               {"fmus", json::array()},
               {"variables", json::array()},
               {"values", json::object()}};
    if (op == "reset") {
      if (state != "STOPPED") {
        return {{"ok", false}, {"error", "cannot reset in state " + state}};
      }
      state = "INITIALIZED";
      ok["summary"] = {{"steps", 7}};
    } else if (op == "start") {
      state = "RUNNING";
    } else if (op == "capture_start") {
      ok["id"] = 0;
    } else if (op == "capture_fetch") {
      ok["capture_state"] = "RUNNING";
      ok["names"] = {"t"};
      ok["rows"] = json::array();
    }
    ok["state"] = state;
    return ok;
  });
  auto has = [&](const char *op) {
    std::lock_guard<std::mutex> lock(mu);
    return std::find(ops.begin(), ops.end(), op) != ops.end();
  };
  {
    krumpir::Model m([] {}, 10ms);
    m.connect(srv.address());
    m.start();
    for (int i = 0; i < 300 && !has("start"); i++) {
      std::this_thread::sleep_for(10ms);
    }
    CHECK(m.view([](const krumpir::Snapshot &v) {
      return std::any_of(v.events.begin(), v.events.end(), [](const std::string &e) {
        return e.find("reset: the run of 7 steps") != std::string::npos;
      });
    }));
  }
  std::lock_guard<std::mutex> lock(mu);
  const auto reset = std::find(ops.begin(), ops.end(), "reset");
  const auto start = std::find(ops.begin(), ops.end(), "start");
  REQUIRE(reset != ops.end());
  CHECK(reset < start);
}

TEST_CASE("model: connect, load, run, watch by polling") { watch(false); }
TEST_CASE("model: connect, load, run, watch by capture") { watch(true); }

// A running session with a capture (x, rows of -1; polled x = 2 t) whose connection is dropped.
// After the drop, `busy` attempts are refused as busy; `restarted`: the capture is gone, as on a
// runner that was started again.
static void lost_link(int busy, bool restarted)
{
  std::mutex mu;
  std::vector<json> seen;
  std::string state = "INITIALIZED";
  double t = 0;
  json rows = json::array();
  std::size_t fetched = 0, seen_at_drop = 0, from_after = 0, fetched_before = 0;
  int connections = 0; // each starts with `files`
  bool dropped = false, fetched_after = false;
  const int refusals = busy;
  FakeServer srv([&](const json &req) -> json {
    std::lock_guard<std::mutex> lock(mu);
    seen.push_back(req);
    const std::string op = req["op"];
    json ok = {{"ok", true}, {"fault", ""}, {"scenarios", json::array()}, {"fmus", json::array()}};
    if (op == "files") {
      dropped = ++connections > 1;
    }
    if (op == "files" && dropped && busy > 0) {
      busy--;
      return {{"ok", false}, {"code", "busy"}, {"error", "another client is connected"}};
    } else if (op == "state") {
      if (state == "RUNNING") {
        t += 0.1;
        rows.push_back({t, -1.0});
      }
      ok["state"] = state;
      ok["t"] = t;
      ok["step"] = 0.001;
    } else if (op == "start") {
      state = "RUNNING";
    } else if (op == "capture_start") {
      ok["id"] = 0;
    } else if (op == "capture_fetch") {
      if (dropped && restarted) {
        return {{"ok", false}, {"code", "not_found"}, {"error", "no capture 0"}};
      }
      const std::size_t from = req["from"];
      if (dropped && !fetched_after) {
        fetched_after = true;
        from_after = from;
        fetched_before = fetched;
      }
      ok["capture_state"] = "RUNNING";
      ok["names"] = {"t", "x"};
      ok["rows"] = json(rows.begin() + static_cast<std::ptrdiff_t>(from), rows.end());
      fetched = rows.size();
    } else if (op == "variables") {
      ok["variables"] = {{{"name", "x"}, {"type", "Float64"}, {"causality", "output"}},
                         {{"name", "u"}, {"type", "Float64"}, {"causality", "input"}}};
    } else if (op == "read") {
      ok["values"] = {{"x", 2 * t}, {"u", 0.5}};
    }
    return ok;
  });

  krumpir::Model m([] {}, 10ms, 50ms);
  auto until = [&](const std::function<bool(const krumpir::Snapshot &)> &cond) {
    for (int i = 0; i < 300; i++) {
      if (m.view(cond)) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  };
  auto x_size = [](const krumpir::Snapshot &v) {
    const auto it = v.history.find("x");
    return it == v.history.end() ? std::size_t(0) : it->second.size();
  };
  auto has = [](const krumpir::Snapshot &v, const char *what) {
    return std::count_if(v.events.begin(), v.events.end(), [what](const std::string &e) {
      return e.find(what) != std::string::npos;
    });
  };

  m.connect(srv.address());
  REQUIRE(until([](const krumpir::Snapshot &v) { return v.connected; }));
  m.write("u", 0.5); // a setpoint: replayed after a reset, never after a reconnect
  m.start();
  REQUIRE(until([&](const krumpir::Snapshot &v) { return x_size(v) >= 4; }));
  std::size_t before;
  const double first =
      m.view([](const krumpir::Snapshot &v) { return v.history.at("x").front().t; });
  {
    std::lock_guard<std::mutex> lock(mu);
    before = m.view(x_size);
    seen_at_drop = seen.size();
    srv.drop = true;
  }
  REQUIRE(until([&](const krumpir::Snapshot &v) { return has(v, "reconnected to") == 1; }));
  REQUIRE(until([&](const krumpir::Snapshot &v) { return x_size(v) > before + 2; }));
  m.view([&](const krumpir::Snapshot &v) {
    CHECK(v.connected);
    CHECK_FALSE(v.reconnecting);
    CHECK(v.state == "RUNNING");
    CHECK(has(v, "disconnected: ") == 1);
    CHECK(has(v, ", reconnecting") == 1);
    CHECK(has(v, "cannot connect") == 0);
    const auto &h = v.history.at("x");
    CHECK(h.front().t == first); // the history is kept
    for (std::size_t i = 1; i < h.size(); i++) {
      CHECK(h[i].t > h[i - 1].t);
    }
    CHECK(h.back().v == doctest::Approx(restarted ? 2 * h.back().t : -1.0));
    CHECK(has(v, "capture lost") == (restarted ? 1 : 0));
    return 0;
  });
  CHECK(srv.accepted >= 2 + refusals);
  std::lock_guard<std::mutex> lock(mu);
  CHECK(busy == 0);
  if (!restarted) {
    CHECK(fetched_after);
    CHECK(from_after == fetched_before); // where it left off: no rows twice, none missed
  }
  for (std::size_t i = seen_at_drop; i < seen.size(); i++) {
    const std::string op = seen[i]["op"];
    CHECK(op != "start");
    CHECK(op != "write");
    CHECK(op != "signal");
    CHECK(op != "capture_start");
    CHECK(op != "load");
  }
}

TEST_CASE("model: a lost link is tried again; the capture goes on, nothing is sent again")
{
  lost_link(0, false);
}
TEST_CASE("model: a reconnect refused as busy is tried again") { lost_link(3, false); }
TEST_CASE("model: after a reconnect a capture the runner forgot is dropped, polling goes on")
{
  lost_link(0, true);
}

TEST_CASE("model: after Disconnect a lost link is not tried again")
{
  FakeServer srv([](const json &) -> json {
    return {{"ok", true},
            {"state", "IDLE"},
            {"fault", ""},
            {"scenarios", json::array()},
            {"fmus", json::array()}};
  });
  krumpir::Model m([] {}, 10ms, 20ms);
  m.connect(srv.address());
  for (int i = 0; i < 300 && !m.view([](const krumpir::Snapshot &v) { return v.connected; }); i++) {
    std::this_thread::sleep_for(10ms);
  }
  m.disconnect();
  std::this_thread::sleep_for(300ms);
  CHECK(srv.accepted == 1);
  m.view([](const krumpir::Snapshot &v) {
    CHECK_FALSE(v.connected);
    CHECK_FALSE(v.reconnecting);
    return 0;
  });
}

TEST_CASE("csv: series merged by t, empty cells, quoted names, exact numbers")
{
  using krumpir::Sample;
  std::ostringstream out;
  const std::vector<std::vector<Sample>> series{
      {{0, 1}, {0.5, NAN}, {1, 0.1}},
      {{0.25, 2}, {1, INFINITY}, {2, -3}},
  };
  CHECK(krumpir::write_csv(out, {"a", "b,\"x\""}, series) == 5);
  CHECK(out.str() == "t,a,\"b,\"\"x\"\"\"\n"
                     "0,1,\n"
                     "0.25,,2\n"
                     "0.5,,\n"
                     "1,0.10000000000000001,\n"
                     "2,,-3\n");

  std::ostringstream one;
  const double v = 1.0 / 3, t = 0.1 + 0.2;
  CHECK(krumpir::write_csv(one, {"v"}, {{{t, v}}}) == 1);
  const std::string row = one.str().substr(one.str().find('\n') + 1);
  char *end;
  CHECK(std::strtod(row.c_str(), &end) == t);
  CHECK(std::strtod(end + 1, nullptr) == v);

  std::ostringstream none;
  CHECK(krumpir::write_csv(none, {}, {}) == 0);
  CHECK(none.str() == "t\n");
}

TEST_CASE("csv: the window of a history to a file, never written over")
{
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "krumpir_test_csv";
  fs::remove_all(dir);
  fs::create_directories(dir);
  std::mutex mu;
  std::map<std::string, std::deque<krumpir::Sample>> h;
  for (int i = 0; i < 10; i++) { // exact in binary: the times compare equal
    h["x"].push_back({i * 0.25, double(i)});
    if (i % 2 == 0) {
      h["y"].push_back({i * 0.25 + 0.125, -double(i)});
    }
  }
  const auto file = [](const std::string &event) {
    const auto at = event.rfind(" to ");
    return at == std::string::npos ? std::string() : event.substr(at + 4);
  };
  const auto read = [](const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
  };

  const std::string e1 = krumpir::write_csv_file(mu, h, {"x", "y"}, 0.5, 1, "runner", dir.string());
  CHECK(e1.rfind("exported 4 rows of 2 signals, t 0.5 .. 1 s, to ", 0) == 0);
  const std::string p1 = file(e1);
  CHECK(fs::path(p1).is_absolute());
  CHECK(fs::path(p1).filename().string().rfind("krumpir-runner-", 0) == 0);
  const std::string want = "t,x,y\n0.5,2,\n0.625,,-2\n0.75,3,\n1,4,\n";
  CHECK(read(p1) == want);
  const std::string e2 = krumpir::write_csv_file(mu, h, {"x"}, NAN, NAN, "runner", dir.string());
  CHECK(e2.rfind("exported 10 rows of 1 signals, t 0 .. 2.25 s, to ", 0) == 0);
  const std::string p2 = file(e2);
  const std::string p3 =
      file(krumpir::write_csv_file(mu, h, {"x"}, NAN, NAN, "runner", dir.string()));
  CHECK(p2 != p1);
  CHECK(p3 != p1);
  CHECK(p3 != p2);
  // Two of the three share a second: the later one got the next free name
  const auto suffixed = [](const std::string &p) { return krumpir::ends_with(p, "-2.csv"); };
  CHECK((suffixed(p2) || suffixed(p3)));
  CHECK(read(p1) == want); // the first file is as it was

  CHECK(krumpir::write_csv_file(mu, h, {"x"}, 5, 6, "runner", dir.string()) == "nothing to export");
  CHECK(krumpir::write_csv_file(mu, h, {"z"}, NAN, NAN, "runner", dir.string()) ==
        "nothing to export");
  const std::string bad =
      krumpir::write_csv_file(mu, h, {"x"}, NAN, NAN, "runner", (dir / "missing").string());
  CHECK(bad.rfind("export failed: ", 0) == 0);
  int n = 0;
  for (const auto &f : fs::directory_iterator(dir)) {
    n += f.path().extension() == ".csv";
  }
  CHECK(n == 3);
  fs::remove_all(dir);
}

TEST_CASE("model: export needs no link; nothing plotted writes nothing")
{
  krumpir::Model m([] {}, 10ms);
  m.export_csv({"x"}, NAN, NAN);
  bool told = false;
  for (int i = 0; i < 300 && !told; i++) {
    std::this_thread::sleep_for(10ms);
    told = m.view([](const krumpir::Snapshot &v) {
      return !v.events.empty() && v.events.back().find("nothing to export") != std::string::npos;
    });
  }
  CHECK(told);
}

TEST_CASE("csv: series copied already to a file")
{
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "krumpir_test_csv_series";
  fs::remove_all(dir);
  fs::create_directories(dir);
  const std::vector<std::vector<krumpir::Sample>> series{{{0, 1}, {0.5, 2}}, {{0.25, -1}}};
  const std::string e = krumpir::write_csv_file({"x", "Motor.y"}, series, "runner", dir.string());
  CHECK(e.rfind("exported 3 rows of 2 signals, t 0 .. 0.5 s, to ", 0) == 0);
  const std::string path = e.substr(e.rfind(" to ") + 4);
  CHECK(fs::path(path).filename().string().rfind("krumpir-runner-", 0) == 0);
  {
    std::ifstream f(path, std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(f), {}) ==
          "t,x,Motor.y\n0,1,\n0.25,,-1\n0.5,2,\n");
  }
  CHECK(krumpir::write_csv_file({"x"}, {{}}, "runner", dir.string()) == "nothing to export");
  fs::remove_all(dir);
}

TEST_CASE("settings: saved and loaded again; a broken file or a wrong field loads what it can")
{
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "krumpir_test_settings";
  fs::remove_all(dir);
  const std::string path = (dir / "krumpir" / "krumpir-tui.json").string();
  std::string error = "x";

  // Missing: the defaults, and no error
  krumpir::Settings d = krumpir::load_settings(path, &error);
  CHECK(error.empty());
  CHECK(d.runners.empty());
  CHECK(d.layout.vars_shown);

  krumpir::Settings s;
  s.runners = {"127.0.0.1:7700", "pi:7700"};
  s.controllers["Motor"] = {"10.0.0.5:5555", {"speed", "current"}};
  s.checked["Runner 1"] = {"x", "Motor.speed"};
  s.single["Runner 1"] = true;
  s.layout = {false, 40};
  REQUIRE(krumpir::save_settings(path, s)); // makes the folder
  CHECK_FALSE(fs::exists(path + ".tmp"));
  krumpir::Settings r = krumpir::load_settings(path, &error);
  CHECK(error.empty());
  CHECK(r.runners == s.runners);
  CHECK(r.controllers["Motor"].address == "10.0.0.5:5555");
  CHECK(r.controllers["Motor"].watched == s.controllers["Motor"].watched);
  CHECK(r.checked == s.checked);
  CHECK(r.single == s.single);
  CHECK_FALSE(r.layout.vars_shown);
  CHECK(r.layout.vars_width == 40);

  const auto write = [&path](const std::string &text) {
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
  };
  write("{\"runners\": [\"a:1\"");
  r = krumpir::load_settings(path, &error);
  CHECK(error.find("not a settings file") != std::string::npos);
  CHECK(r.runners.empty());

  write(R"({"runners": "a:1", "single": {"Runner": 1, "Motor": true}, "future": 3,
            "layout": {"vars_width": 60, "vars_shown": "no"}, "checked": {"Runner": ["y"]}})");
  r = krumpir::load_settings(path, &error);
  CHECK(error.find("runners") != std::string::npos);
  CHECK(error.find("single.Runner") != std::string::npos);
  CHECK(error.find("layout.vars_shown") != std::string::npos);
  CHECK(error.find("future") == std::string::npos); // unknown keys are not an error
  CHECK(r.runners.empty());
  CHECK(r.single == std::map<std::string, bool>{{"Motor", true}});
  CHECK(r.layout.vars_width == 60);
  CHECK(r.layout.vars_shown);
  CHECK(r.checked["Runner"] == std::set<std::string>{"y"});
  fs::remove_all(dir);
}
