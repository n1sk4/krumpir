#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "layout.hpp"

// What the TUI remembers between starts, in one small JSON file. No UI types here, so it can be
// tested.
namespace krumpir
{

struct ControllerSettings {
  std::string address;              // "": the A2L's
  std::vector<std::string> watched; // the signals checked; none: the card's own choice
};

struct Settings {
  std::vector<std::string> runners;                      // their addresses, a card each
  std::map<std::string, ControllerSettings> controllers; // by card name
  std::map<std::string, std::set<std::string>> checked;  // runner card name -> plotted rows
  std::map<std::string, bool> single;                    // card name -> all in one graph
  MonitorLayout layout;                                  // the pane of every Monitor page
};

// The file: krumpir-tui.json in %APPDATA%\krumpir on Windows, in $XDG_CONFIG_HOME/krumpir or
// ~/.config/krumpir elsewhere. "" when none of those is set.
std::string settings_path();

// The settings in path. A missing file gives the defaults and no error. A file that is not JSON
// gives the defaults; a field of the wrong type keeps its default and the others load. Either
// way *error says what was ignored ("" when nothing was).
Settings load_settings(const std::string &path, std::string *error);

// Writes s to path, through a temp file renamed over it, so a crash never leaves half a file.
// Creates the folder. False when it could not.
bool save_settings(const std::string &path, const Settings &s);

} // namespace krumpir
