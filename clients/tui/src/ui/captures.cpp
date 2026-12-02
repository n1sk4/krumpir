#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <ftxui/component/event.hpp>

#include "split.hpp"
#include "ui.hpp"

namespace krumpir::ui
{

using namespace ftxui;

namespace
{

const std::vector<std::string> kOps{">", ">=", "<", "<="};

// A trigger as the list shows it: "speed>100"; "" for none.
std::string Trigger(const json &t)
{
  if (!t.is_object()) {
    return "";
  }
  return t.value("var", "") + t.value("op", "") + Number(t.value("value", NAN));
}

// What a capture records and when, in one line: "x,y from speed>100 to t>=5 2 s".
std::string What(const Capture &c)
{
  std::string s;
  for (const auto &v : c.vars) {
    s += (s.empty() ? "" : ",") + v;
  }
  if (s.empty()) {
    s = "all";
  }
  if (!c.start.is_null()) {
    s += " from " + Trigger(c.start);
  }
  if (!c.stop.is_null()) {
    s += " to " + Trigger(c.stop);
  }
  if (c.duration > 0) {
    s += " " + Number(c.duration) + " s";
  }
  return s;
}

// The variable, op and value of a start or stop trigger in the arm dialog.
struct TriggerForm {
  std::string var, value;
  int op = 0;
  int var_cursor = 0, value_cursor = 0;
};

} // namespace

Component CapturesTab(Model &m, std::shared_ptr<MonitorLayout> lay)
{
  struct State {
    std::vector<std::string> rows;
    int selected = 0;
    int id = -1;       // the selected capture, as last rendered; -1: none
    std::string state; // its state
    int plotted = -1;  // the capture the plot's view is for: a new one starts it afresh
    bool single = false;
    PlotState plot;
    std::string hint;

    // The arm dialog
    bool show_arm = false;
    std::vector<std::string> names; // the inputs and outputs, as it opened
    std::vector<bool> ticked;
    std::vector<std::string> var_rows;
    int var = 0, arm_row = 0;
    TriggerForm start, stop;
    std::string duration, error;
    int duration_cursor = 0;

    bool ask_free = false; // d on one that still records
  };
  auto s = std::make_shared<State>();

  auto open_arm = [&m, s] {
    s->names.clear();
    m.view([&](const Snapshot &v) {
      for (const auto &x : v.vars) {
        if (x.kind != "param") {
          s->names.push_back(x.name);
        }
      }
      return 0;
    });
    if (s->names.empty()) {
      s->hint = "nothing loaded: load a scenario on F1 first";
      return;
    }
    s->ticked.assign(s->names.size(), false);
    s->var = 0;
    s->arm_row = 0;
    s->error.clear();
    s->show_arm = true;
  };
  // The trigger of f as the runner takes it, or why it is refused ("" with *out set).
  auto trigger = [s](const TriggerForm &f, const char *which, json *out) -> std::string {
    *out = nullptr;
    if (f.var.empty()) {
      return "";
    }
    if (std::find(s->names.begin(), s->names.end(), f.var) == s->names.end()) {
      return std::string(which) + ": " + f.var + " is not an input or output";
    }
    double v;
    if (!ParseNumber(f.value, &v)) {
      return std::string(which) + ": the value is not a number";
    }
    *out = {{"var", f.var}, {"op", kOps[static_cast<std::size_t>(f.op)]}, {"value", v}};
    return "";
  };
  auto apply_arm = [&m, s, trigger] {
    json start, stop;
    std::string why = trigger(s->start, "start", &start);
    if (why.empty()) {
      why = trigger(s->stop, "stop", &stop);
    }
    double duration = 0;
    if (why.empty() && !s->duration.empty() &&
        !(ParseNumber(s->duration, &duration) && duration > 0)) {
      why = "duration: a number of seconds above 0, or empty";
    }
    if (!why.empty()) {
      s->error = why;
      return;
    }
    std::vector<std::string> vars;
    for (std::size_t i = 0; i < s->names.size(); i++) {
      if (s->ticked[i]) {
        vars.push_back(s->names[i]);
      }
    }
    m.arm(vars, start, stop, duration);
    s->show_arm = false;
  };
  auto do_free = [&m, s] {
    m.free_capture(static_cast<std::size_t>(s->selected), s->id);
    s->ask_free = false;
  };
  auto close = [s] { s->show_arm = s->ask_free = false; };
  // The whole capture, at full resolution, to krumpir-<runner>-capture-<id>-....csv.
  auto export_selected = [&m, s] {
    std::vector<std::string> names;
    std::vector<std::vector<Sample>> series;
    m.view([&](const Snapshot &v) {
      const auto at = static_cast<std::size_t>(s->selected);
      if (at < v.captures.size() && v.captures[at].id == s->id) {
        for (const auto &[name, h] : v.captures[at].history) {
          names.push_back(name);
          series.emplace_back(h.begin(), h.end());
        }
      }
      return 0;
    });
    if (names.empty()) {
      s->hint = "nothing recorded yet";
      return;
    }
    m.export_csv(std::move(names), std::move(series),
                 m.export_stem + "-capture-" + std::to_string(s->id));
  };

  // The page: the list on the left, the plot of the selected one, the events
  MenuOption menu = MenuOption::Vertical();
  menu.entries = &s->rows;
  menu.selected = &s->selected;
  auto list = Menu(menu);
  auto pane = Renderer(list, [s, list] {
    return window(text(" Captures (a: arm) "),
                  vbox({text(Format("  %3s %-8s %7s %s", "id", "state", "rows", "what")) | dim,
                        list->Render() | vscroll_indicator | frame | flex}));
  });
  auto split = std::make_shared<PaneSplit>(lay, pane);
  auto layout = Container::Vertical({split->component()}, split->focus());
  auto view = Renderer(layout, [=, &m] {
    split->frame();
    const int nw = split->name_width(21); // id, state and rows
    PlotData data;
    Element events;
    m.view([&](const Snapshot &v) {
      s->rows.clear();
      for (const auto &c : v.captures) {
        s->rows.push_back(Format("%3d %-8s %7s %s", c.id, c.state.c_str(),
                                 std::to_string(c.rows_held).c_str(), Fit(What(c), nw).c_str()));
      }
      s->selected = std::clamp(s->selected, 0, std::max(0, static_cast<int>(s->rows.size()) - 1));
      const Capture *c =
          v.captures.empty() ? nullptr : &v.captures[static_cast<std::size_t>(s->selected)];
      s->id = c ? c->id : -1;
      s->state = c ? c->state : "";
      if (s->plotted != s->selected) { // another capture, another time range
        s->plot.view = PlotView{};
        s->plotted = s->selected;
      }
      if (c) {
        data = Gather(c->history, c->vars, s->plot);
      }
      events = EventsPane(v.events);
      return 0;
    });
    return vbox({
        s->hint.empty() ? text("") : text(" " + s->hint) | color(Color::Yellow),
        split->render(PlotPane(data, s->plot, s->single)),
        events | size(HEIGHT, EQUAL, kEventsRows),
    });
  });

  // Arm dialog: the variables to record (none ticked: all), the triggers, the duration
  MenuOption pick = MenuOption::Vertical();
  pick.entries = &s->var_rows;
  pick.selected = &s->var;
  auto vars = Menu(pick);
  const InputOption one_line = OneLine();
  MenuOption toggle = MenuOption::Toggle();
  toggle.entries = &kOps;
  Components rows{vars};
  auto trigger_row = [&](TriggerForm &f) {
    auto var_opt = one_line;
    var_opt.cursor_position = &f.var_cursor;
    auto value_opt = one_line;
    value_opt.cursor_position = &f.value_cursor;
    value_opt.on_enter = apply_arm;
    auto ops = toggle;
    ops.selected = &f.op;
    return Container::Horizontal(
        {Input(&f.var, "variable", var_opt), Menu(ops), Input(&f.value, "value", value_opt)});
  };
  auto start_row = trigger_row(s->start), stop_row = trigger_row(s->stop);
  auto duration_opt = one_line;
  duration_opt.cursor_position = &s->duration_cursor;
  duration_opt.on_enter = apply_arm;
  auto duration = Input(&s->duration, "none", duration_opt);
  auto arm_buttons = Container::Horizontal({Button("Arm", apply_arm, ButtonOption::Ascii()),
                                            Button("Cancel", close, ButtonOption::Ascii())});
  auto arm_dialog = Renderer(
      Container::Vertical({vars, start_row, stop_row, duration, arm_buttons}, &s->arm_row), [=] {
        s->var_rows.clear();
        for (std::size_t i = 0; i < s->names.size(); i++) {
          s->var_rows.push_back((s->ticked[i] ? "[x] " : "[ ] ") + s->names[i]);
        }
        const auto box = [](const Component &c, int w) {
          return c->Render() | underlined | size(WIDTH, EQUAL, w);
        };
        const auto form = [&](const char *label, const Component &row, const char *empty) {
          return hbox({text(Format("%-9s", label)), box(row->ChildAt(0), 16), text(" "),
                       row->ChildAt(1)->Render(), text(" "), box(row->ChildAt(2), 10),
                       text(std::string("  empty: ") + empty) | dim});
        };
        return window(text(" Arm a capture "),
                      vbox({text("record (space ticks; none ticked: every input and output)") | dim,
                            vars->Render() | vscroll_indicator | frame | size(HEIGHT, LESS_THAN, 8),
                            text(""), form("start", start_row, "at once"),
                            form("stop", stop_row, "none"),
                            hbox({text("duration "), box(duration, 10), text(" s")}),
                            text(s->error) | color(Color::Red),
                            text("variables are names of inputs or outputs") | dim,
                            arm_buttons->Render() | align_right})) |
               size(WIDTH, GREATER_THAN, kWideDialogWidth);
      });

  // Free dialog: only for one that still records
  auto free_buttons = Container::Horizontal({Button("Free", do_free, ButtonOption::Ascii()),
                                             Button("Cancel", close, ButtonOption::Ascii())});
  auto free_dialog = Renderer(free_buttons, [=] {
    return window(text(" Free capture " + std::to_string(s->id) + " "),
                  vbox({text("it is still recording: its rows go with it"),
                        free_buttons->Render() | align_right})) |
           size(WIDTH, GREATER_THAN, kDialogWidth);
  });

  auto with_dialogs = Modal(Modal(view, arm_dialog, &s->show_arm), free_dialog, &s->ask_free);
  return CatchEvent(with_dialogs, [=, &m](const Event &e) {
    if (s->show_arm || s->ask_free) { // the dialog gets the keys
      if (s->show_arm && vars->Focused() && (e == Event::Character(' ') || e == Event::Return)) {
        const auto i = static_cast<std::size_t>(s->var);
        if (i < s->ticked.size()) {
          s->ticked[i] = !s->ticked[i];
        }
        return true;
      }
      return EscapeCloses(e, close);
    }
    if (e.is_mouse()) {
      return PlotKeys(e, s->plot);
    }
    if (e.is_character()) {
      s->hint.clear();
    }
    if (e == Event::Character('a')) { // before the plot's keys: cursor A is a click here
      open_arm();
      return true;
    }
    if (split->on_key(e) || PlotKeys(e, s->plot)) {
      return true;
    }
    const bool records = s->state == "ARMED" || s->state == "RUNNING";
    if (e == Event::Character('x') || e == Event::Character('d') || e == Event::Character('e')) {
      if (s->id < 0) {
        s->hint = "no capture: a arms one";
        return true;
      }
    }
    if (e == Event::Character('x')) {
      if (records) {
        m.stop_capture(s->id);
      } else {
        s->hint = "capture " + std::to_string(s->id) + " is " + s->state + ": nothing to stop";
      }
    } else if (e == Event::Character('d')) {
      if (records) {
        s->ask_free = true;
      } else {
        do_free();
      }
    } else if (e == Event::Character('e')) {
      export_selected();
    } else if (e == Event::Character('m')) {
      s->single = !s->single;
    } else {
      return false;
    }
    return true;
  });
}

Component CapturesNone()
{
  return Renderer(
      [] { return text(" captures are a runner feature: pick a runner's card") | dim; });
}

} // namespace krumpir::ui
