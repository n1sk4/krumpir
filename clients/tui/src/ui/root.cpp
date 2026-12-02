#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <vector>

#include <ftxui/component/event.hpp>

#include "ui.hpp"

namespace krumpir::ui
{

using namespace ftxui;

Color StateColor(const std::string &state)
{
  if (state == "RUNNING") {
    return Color::Green;
  }
  if (state == "FAULT") {
    return Color::Red;
  }
  if (state == "STOPPED") {
    return Color::Yellow;
  }
  if (state == "INITIALIZED") {
    return Color::Cyan;
  }
  return Color::GrayLight;
}

std::string Format(const char *fmt, ...)
{
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  return buf;
}

std::string Number(double v)
{
  if (std::isnan(v)) {
    return "nan"; // not "-nan", which printf gives for a NaN with the sign set
  }
  return std::isinf(v) ? (v < 0 ? "-inf" : "inf") : Format("%.6g", v);
}

std::string Fit(const std::string &s, int width)
{
  if (width <= 0) {
    return "";
  }
  return static_cast<int>(s.size()) > width ? s.substr(0, static_cast<std::size_t>(width) - 1) + "~"
                                            : s;
}

Element Hint(const std::string &hint)
{
  return hint.empty() ? text("") : text(" " + hint) | color(Color::Yellow);
}

Element LinkText(bool connected, bool reconnecting)
{
  return connected      ? text("  * connected") | color(Color::Green)
         : reconnecting ? text("  ~ reconnecting") | color(Color::Yellow)
                        : text("  o disconnected") | color(Color::Red);
}

void ClampSelected(int &selected, std::size_t n)
{
  selected = std::clamp(selected, 0, std::max(0, static_cast<int>(n) - 1));
}

InputOption OneLine()
{
  InputOption o;
  o.multiline = false;
  return o;
}

bool EscapeCloses(const Event &e, const std::function<void()> &close)
{
  if (e != Event::Escape) {
    return false;
  }
  close();
  return true;
}

namespace
{

Element StatusBar(const Snapshot &v)
{
  Elements e{text(" krumpir-tui ") | bold | inverted, text("  runner "),
             text(v.address.empty() ? "-" : v.address), LinkText(v.connected, v.reconnecting)};
  const std::string &what = !v.loaded.empty() ? v.loaded : v.fmu;
  if (!what.empty()) {
    e.push_back(text("  | " + what));
  }
  if (!v.state.empty()) {
    e.push_back(text("  " + v.state) | bold | color(StateColor(v.state)));
  }
  if (v.busy) {
    e.push_back(text("  ...") | dim);
  }
  return hbox(std::move(e));
}

// The targets as vertical tabs: one card each, the name green while connected.
Component Cards(const Runners &runners, const Controllers &ecus, int *selected)
{
  auto names = std::make_shared<std::vector<std::string>>();
  for (const auto &r : runners) {
    names->push_back(r.first);
  }
  for (const auto &e : ecus) {
    names->push_back(e.first);
  }
  constexpr int kWidth = 10; // ponytail: longer names are cut, the card stays narrow
  MenuOption opt = MenuOption::Vertical();
  opt.entries = names.get();
  opt.selected = selected;
  opt.focused_entry = selected; // shared by the cards of every tab
  opt.entries_option.transform = [names, runners, ecus](const EntryState &e) {
    const auto i = static_cast<std::size_t>(e.index);
    const bool up = i < runners.size()
                        ? runners[i].second->view([](const Snapshot &v) { return v.connected; })
                        : ecus[i - runners.size()].second->view(
                              [](const EcuSnapshot &v) { return v.connected; });
    return text(Fit(e.label, kWidth)) | color(up ? Color::Green : Color::GrayDark) |
           (e.active ? bold : nothing) | (e.focused ? inverted : nothing) |
           size(WIDTH, EQUAL, kWidth) | (e.active ? borderHeavy : borderLight);
  };
  return Menu(opt);
}

// A tab with the cards on the left and the picked target's page on the right. keys: letters
// typed on the cards go to the page (its shortcuts; not on pages with fields to type in).
Component WithCards(Component cards, Components pages, int *selected, bool keys)
{
  auto content = Container::Tab(pages, selected);
  auto view = Renderer(Container::Horizontal({cards, content}), [cards, content] {
    return hbox({window(text(" Targets "), cards->Render()), content->Render() | flex});
  });
  // To the page itself: a container drops events while it is not focused.
  return CatchEvent(view, [cards, pages, selected, keys](const Event &e) {
    return keys && cards->Focused() && e.is_character() &&
           pages[static_cast<std::size_t>(*selected)]->OnEvent(e);
  });
}

// The keys of each page, one per line: the key bar and the help (?) are both built from these.
// on: the pages it is handled on, a bit per tab and kind of card (Page).
struct Key {
  unsigned on;
  const char *group, *key;
  const char *bar; // in the key bar, short ("w/Enter write"); nullptr: only in the help
  const char *what;
};
constexpr unsigned kLoadRunner = 1, kLoadCtrl = 2, kMonitorRunner = 4, kMonitorCtrl = 8;
constexpr unsigned kCapturesRunner = 16, kCapturesCtrl = 32;
constexpr unsigned kLoad = kLoadRunner | kLoadCtrl, kMonitor = kMonitorRunner | kMonitorCtrl;
constexpr unsigned kCaptures = kCapturesRunner | kCapturesCtrl;
constexpr unsigned kPlots = kMonitor | kCapturesRunner; // the pages with a plot and a list pane
constexpr unsigned kAll = kLoad | kMonitor | kCaptures;
const Key kKeys[] = {
    {kLoadRunner, "load", "Enter", "Enter load",
     "on a file: load it (as edited); in the address: connect; in the path: open that file"},
    {kLoadRunner, "load", "up / down", nullptr,
     "in the form: the next or previous field; space ticks a box, Enter opens a list"},
    {kLoadRunner, "load", "v", nullptr, "on the list or the text: the form or the scenario text"},
    {kLoadRunner, "load", "PgUp / PgDn", nullptr, "scroll the form or the text (the wheel too)"},
    {kLoadCtrl, "load", "Enter", "Enter in the grid: write",
     "in the address: connect; in the grid: write the changed values"},
    {kMonitorRunner, "run", "s", "s start", "start; on a stopped run: reset it and start again"},
    {kMonitorRunner, "run", "x", "x stop", "stop the run"},
    {kMonitorRunner, "run", "r", "r reset",
     "reset a stopped or faulted run: the same scenario again from t = 0"},
    {kMonitorRunner, "run", "u", "u unload", "unload the run"},
    {kMonitorRunner, "run", "w / Enter", "w/Enter write",
     "write the selected tunable parameter, or play a signal on the selected input"},
    {kMonitorCtrl, "run", "s", "s start", "start the controller's loop"},
    {kMonitorCtrl, "run", "x", "x stop", "stop the controller's loop"},
    {kMonitorCtrl, "run", "c", "c clear trip", "clear a latched trip"},
    {kMonitorCtrl, "run", "w", "w write", "write a calibration parameter, inside its limits"},
    {kMonitorRunner, "plot", "space", "space check", "on a variable: plot it or not"},
    {kMonitorRunner, "plot", "c", "c uncheck all", "uncheck all: the selected one is plotted"},
    {kMonitorCtrl, "plot", "space / Enter", "space/Enter plot a signal",
     "on a signal: plot it or not"},
    {kCapturesRunner, "capture", "a", "a arm",
     "arm a capture: the variables, start and stop triggers, duration"},
    {kCapturesRunner, "capture", "x", "x stop",
     "stop the selected capture recording; the rows stay"},
    {kCapturesRunner, "capture", "d", "d free",
     "free the selected capture (asks while it records)"},
    {kCapturesRunner, "capture", "e", "e export",
     "write the selected capture, all of it, to a CSV in the current directory"},
    {kPlots, "plot", "m", "m one/many graphs", "one graph each / all in one"},
    {kMonitor, "plot", "e", "e export",
     "write what is plotted, in the window shown, to a CSV in the current directory"},
    {kPlots, "plot", "+ / -, wheel", nullptr, "zoom in / out in time (= is +)"},
    {kPlots, "plot", "< / >", nullptr, "pan a quarter of the width; freezes the plot"},
    {kPlots, "plot", "f", nullptr, "freeze the plot / follow the newest samples again"},
    {kPlots, "plot", "0", nullptr, "the whole history, following"},
    {kMonitor, "plot", "a / b, clicks", nullptr,
     "cursor A / B at the centre or off; a click puts A there, a right click B"},
    {kCapturesRunner, "plot", "b, clicks", nullptr,
     "cursor B at the centre or off; a click puts A there, a right click B (a arms)"},
    {kPlots, "plot", ", / .", nullptr, "the last placed cursor one column left / right"},
    {kMonitorRunner, "plot", "{ / }", "{ } trim ctrl",
     "the controller signals 1 ms earlier / later on the run's t"},
    {kMonitor, "panes", "up / down", nullptr, "on the list: the variable or signal to plot"},
    {kCapturesRunner, "panes", "up / down", nullptr, "on the list: the capture to plot"},
    {kPlots, "panes", "v", "v hide", "hide or show the list pane; the plot takes the room"},
    {kPlots, "panes", "[ / ]", "[ ] resize",
     "the list pane narrower / wider (or drag the divider)"},
    {kLoad, "tabs", "Tab, arrows", "Tab/arrows move", "move between the cards, fields and lists"},
    {kAll, "tabs", "up / down", nullptr, "on the cards: the runner or controller"},
    {kMonitor | kCaptures, "tabs", "F1", "F1 load", "the Load tab"},
    {kLoad | kCaptures, "tabs", "F2", "F2 monitor", "the Monitor tab"},
    {kLoad | kMonitor, "tabs", "F3", "F3 captures", "the Captures tab"},
    {kLoadRunner | kPlots, "tabs", "Esc", "Esc close", "close a dialog"},
    {kAll, "tabs", "?", "? help", "these keys; Esc or ? closes them"},
    {kAll, "tabs", "F10", "F10 quit", "quit (Ctrl+C too)"},
};

// The page bit of the tab shown, for a runner's card or a controller's.
unsigned Page(int tab, bool runner) { return 1u << (tab * 2 + (runner ? 0 : 1)); }

std::string KeyBar(unsigned page)
{
  std::string s;
  for (const Key &k : kKeys) {
    if ((k.on & page) && k.bar) {
      s += std::string(s.empty() ? " " : "  ") + k.bar;
    }
  }
  return s;
}

// The keys of the page grouped, one per line, the groups in the order of the table.
Element KeyHelp(unsigned page, const std::string &title)
{
  std::vector<std::string> groups;
  for (const Key &k : kKeys) {
    if ((k.on & page) && std::find(groups.begin(), groups.end(), k.group) == groups.end()) {
      groups.push_back(k.group);
    }
  }
  Elements rows;
  for (const auto &g : groups) {
    rows.push_back(text(g) | bold);
    for (const Key &k : kKeys) {
      if ((k.on & page) && k.group == g) {
        rows.push_back(text(Format("  %-14s %s", k.key, k.what)));
      }
    }
  }
  return window(text(" Keys: " + title + " "), vbox(std::move(rows)));
}

} // namespace

Component Root(Runners runners, Controllers ecus, std::vector<std::string> addresses,
               std::function<void()> quit, std::shared_ptr<Settings> settings)
{
  if (!settings) {
    settings = std::make_shared<Settings>();
  }
  struct State {
    int tab = 0;
    int target = 0; // the runners, then the controllers
    int runner = 0; // in the status bar: the runner picked last
    int focus = 1;  // the tab's content, not the tab bar
    std::vector<std::string> names{"F1 Load", "F2 Monitor", "F3 Captures"};
    bool help = false; // the keys of the page shown, over it
  };
  auto s = std::make_shared<State>();

  // One variables pane size for every Monitor page, kept in the settings.
  auto pane = std::shared_ptr<MonitorLayout>(settings, &settings->layout);
  Components load, monitor, captures;
  for (std::size_t i = 0; i < runners.size(); i++) {
    Model &m = *runners[i].second;
    std::string stem = runners[i].first; // its exports: "runner", "runner-2"
    for (char &c : stem) {
      c = c == ' ' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    m.export_stem = stem;
    load.push_back(LoadTab(m, addresses[i], [s] { s->tab = 1; }));
    monitor.push_back(MonitorTab(m, ecus, pane, settings, runners[i].first));
    captures.push_back(CapturesTab(m, pane));
  }
  for (const auto &e : ecus) {
    load.push_back(ControllerSetup(*e.second, settings, e.first));
    monitor.push_back(ControllerMonitor(*e.second, pane, settings, e.first));
    captures.push_back(CapturesNone());
  }
  // One entry per tab: the F-key, the title in s->names, the component here.
  auto tabs =
      Container::Tab({WithCards(Cards(runners, ecus, &s->target), load, &s->target, false),
                      WithCards(Cards(runners, ecus, &s->target), monitor, &s->target, true),
                      WithCards(Cards(runners, ecus, &s->target), captures, &s->target, true)},
                     &s->tab);
  auto bar = Toggle(&s->names, &s->tab);
  auto layout = Container::Vertical({bar, tabs}, &s->focus);

  auto root = Renderer(layout, [runners, s, bar, tabs] {
    const int n = static_cast<int>(runners.size());
    if (s->target < n) {
      s->runner = s->target;
    }
    return vbox({runners[static_cast<std::size_t>(s->runner)].second->view(StatusBar), separator(),
                 bar->Render(), separator(), tabs->Render() | flex, separator(),
                 text(KeyBar(Page(s->tab, s->target < n))) | dim});
  });
  auto help = Renderer([s, n = static_cast<int>(runners.size())] {
    const bool runner = s->target < n;
    // The tab's name without its F-key: "F2 Monitor" is Monitor.
    return KeyHelp(Page(s->tab, runner), s->names[static_cast<std::size_t>(s->tab)].substr(3) +
                                             (runner ? ", runner" : ", controller"));
  });
  return CatchEvent(Modal(root, help, &s->help), [s, quit, root](const Event &e) {
    if (s->help) { // the help gets the keys; Esc or ? closes it
      if (e == Event::Escape || e == Event::Character('?')) {
        s->help = false;
      } else if (e == Event::F10) {
        quit();
      }
      return true;
    }
    if (e == Event::Character('?')) { // a text box types it; anywhere else it opens the help
      s->help = !root->OnEvent(e);
      return true;
    }
    if (e == Event::F1 || e == Event::F2 || e == Event::F3) {
      s->tab = e == Event::F1 ? 0 : e == Event::F2 ? 1 : 2;
      return true;
    }
    if (e == Event::F10) {
      quit();
      return true;
    }
    return false;
  });
}

} // namespace krumpir::ui
