#include "settings.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

namespace krumpir
{

using json = nlohmann::json;
namespace fs = std::filesystem;

// A controller card's entry; the address is optional. ADL finds it from json::get.
void from_json(const json &j, ControllerSettings &c)
{
  c.address = j.value("address", "");
  if (j.contains("watched")) {
    j.at("watched").get_to(c.watched);
  }
}

std::string settings_path()
{
#ifdef _WIN32
  const char *base = std::getenv("APPDATA");
  const fs::path dir = base && *base ? fs::path(base) : fs::path();
#else
  const char *xdg = std::getenv("XDG_CONFIG_HOME");
  const char *home = std::getenv("HOME");
  const fs::path dir = xdg && *xdg     ? fs::path(xdg)
                       : home && *home ? fs::path(home) / ".config"
                                       : fs::path();
#endif
  return dir.empty() ? "" : (dir / "krumpir" / "krumpir-tui.json").string();
}

Settings load_settings(const std::string &path, std::string *error)
{
  Settings s;
  error->clear();
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    return s; // the first start
  }
  const json j = json::parse(f, nullptr, false);
  if (!j.is_object()) {
    *error = path + ": not a settings file, ignored";
    return s;
  }
  std::string bad; // the fields ignored
  const auto skip = [&bad](const std::string &field) { bad += (bad.empty() ? "" : ", ") + field; };
  // Each field on its own: one of the wrong type is skipped, the rest still load. out keeps its
  // value then.
  const auto take = [&skip](const json &v, auto &out, const std::string &name) {
    try {
      out = v.get<std::decay_t<decltype(out)>>();
      return true;
    } catch (const json::exception &) {
      skip(name);
      return false;
    }
  };
  // A map by card name: each card's entry on its own too, so one bad card leaves the others.
  const auto cards = [&](const std::string &field, auto &map) {
    if (!j.contains(field)) {
      return;
    }
    if (!j[field].is_object()) {
      skip(field);
      return;
    }
    for (const auto &[card, c] : j[field].items()) {
      typename std::decay_t<decltype(map)>::mapped_type v;
      if (take(c, v, field + "." + card)) {
        map[card] = std::move(v);
      }
    }
  };
  if (j.contains("runners")) {
    take(j["runners"], s.runners, "runners");
  }
  cards("controllers", s.controllers);
  cards("checked", s.checked);
  cards("single", s.single);
  if (j.contains("layout")) {
    const json &l = j["layout"];
    if (!l.is_object()) {
      skip("layout");
    } else {
      if (l.contains("vars_shown")) {
        take(l["vars_shown"], s.layout.vars_shown, "layout.vars_shown");
      }
      // get<int> would also take 1.5 or true, so the type is checked first.
      if (l.contains("vars_width")) {
        if (l["vars_width"].is_number_integer()) {
          take(l["vars_width"], s.layout.vars_width, "layout.vars_width");
        } else {
          skip("layout.vars_width");
        }
      }
    }
  }
  if (!bad.empty()) {
    *error = path + ": ignored " + bad + " (wrong type)";
  }
  return s;
}

bool save_settings(const std::string &path, const Settings &s)
{
  json j;
  j["runners"] = s.runners;
  j["controllers"] = json::object();
  for (const auto &[card, c] : s.controllers) {
    j["controllers"][card] = {{"address", c.address}, {"watched", c.watched}};
  }
  j["checked"] = s.checked;
  j["single"] = s.single;
  j["layout"] = {{"vars_shown", s.layout.vars_shown}, {"vars_width", s.layout.vars_width}};

  std::error_code ec;
  const fs::path to(path);
  if (to.has_parent_path()) {
    fs::create_directories(to.parent_path(), ec);
  }
  const fs::path tmp = to.string() + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f << j.dump(2) << "\n";
    if (!f.flush()) {
      return false;
    }
  }
  fs::rename(tmp, to, ec); // replaces the old file in one step
  if (ec) {
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

} // namespace krumpir
