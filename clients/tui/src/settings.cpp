#include "settings.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

namespace krumpir
{

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace
{

// j as a list of strings; false (and out untouched) when it is something else.
bool Strings(const json &j, std::vector<std::string> *out)
{
  if (!j.is_array()) {
    return false;
  }
  std::vector<std::string> v;
  for (const auto &x : j) {
    if (!x.is_string()) {
      return false;
    }
    v.push_back(x.get<std::string>());
  }
  *out = std::move(v);
  return true;
}

} // namespace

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
  // Each field on its own: one of the wrong type is skipped, the rest still load.
  if (j.contains("runners") && !Strings(j["runners"], &s.runners)) {
    skip("runners");
  }
  if (j.contains("controllers")) {
    if (!j["controllers"].is_object()) {
      skip("controllers");
    } else {
      for (const auto &[card, c] : j["controllers"].items()) {
        ControllerSettings cs;
        const bool ok = c.is_object() && (!c.contains("address") || c["address"].is_string()) &&
                        (!c.contains("watched") || Strings(c["watched"], &cs.watched));
        if (!ok) {
          skip("controllers." + card);
          continue;
        }
        cs.address = c.value("address", "");
        s.controllers[card] = cs;
      }
    }
  }
  if (j.contains("checked")) {
    if (!j["checked"].is_object()) {
      skip("checked");
    } else {
      for (const auto &[card, c] : j["checked"].items()) {
        std::vector<std::string> names;
        if (!Strings(c, &names)) {
          skip("checked." + card);
          continue;
        }
        s.checked[card] = {names.begin(), names.end()};
      }
    }
  }
  if (j.contains("single")) {
    if (!j["single"].is_object()) {
      skip("single");
    } else {
      for (const auto &[card, b] : j["single"].items()) {
        if (!b.is_boolean()) {
          skip("single." + card);
          continue;
        }
        s.single[card] = b.get<bool>();
      }
    }
  }
  if (j.contains("layout")) {
    const json &l = j["layout"];
    if (!l.is_object()) {
      skip("layout");
    } else {
      if (l.contains("vars_shown") && !l["vars_shown"].is_boolean()) {
        skip("layout.vars_shown");
      } else {
        s.layout.vars_shown = l.value("vars_shown", s.layout.vars_shown);
      }
      if (l.contains("vars_width") && !l["vars_width"].is_number_integer()) {
        skip("layout.vars_width");
      } else {
        s.layout.vars_width = l.value("vars_width", s.layout.vars_width);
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
  j["checked"] = json::object();
  for (const auto &[card, names] : s.checked) {
    j["checked"][card] = names;
  }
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
