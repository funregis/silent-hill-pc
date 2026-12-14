// The weather zone family (bind_weather.cpp): sh.weather.* reads the zones of the loaded map and keeps what a script
// switches in the zone's event flags, through the game's flag functions.

#include "framework/sh_test.h"

#include "engine/script/script_host.h"
#include "engine/world/weather_zones.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace zw = sh::world;
using sh::script::Host;
using sh::script::HostConfig;

// The game's flags as the test keeps them: a number for every zone flag of "mymod:yard".
std::vector<std::string> g_names;
std::map<int, int> g_values;

int flag_number(const char* name) {
    for (std::size_t i = 0; i < g_names.size(); ++i)
        if (g_names[i] == name) return 100 + static_cast<int>(i);
    return -1;
}
int flag_get(int id) { return g_values[id]; }
void flag_set(int id, int value) { g_values[id] = value; }

}  // namespace

SH_TEST(script_weather_family_switches_zones_through_flags) {
    const fs::path root = fs::path(SH_PROJECT_ROOT) / ".tmp" / "script" / "weather_family";
    fs::remove_all(root);
    fs::create_directories(root / "scripts");
    std::ofstream(root / "scripts" / "game.lua", std::ios::binary) << R"(
function on_boot()
  local w = sh.weather
  sh.log("zones " .. table.concat(w.zones(), ","))
  local z = w.zone("mymod:yard")
  sh.log("yard " .. z.name .. " " .. z.kind .. " " .. tostring(z.enabled) .. " " .. z.area[3])
  sh.log("none " .. tostring(w.zone("mymod:nothing")) .. " " .. tostring(w.zone_enabled("mymod:nothing")))
  sh.log("at " .. tostring(w.zone_at(4096, 0, 4096)) .. " " .. tostring(w.zone_at(40960000, 0, 0)))
  sh.log("off " .. tostring(w.zone_set_enabled("mymod:yard", false)) .. " " .. tostring(w.zone_enabled("mymod:yard"))
         .. " " .. tostring(w.zone_at(4096, 0, 4096)))
  sh.log("on " .. tostring(w.zone_set_enabled("mymod:yard", true)) .. " " .. tostring(w.zone_enabled("mymod:yard")))
  sh.log("kind " .. tostring(w.zone_set_kind("mymod:yard", "none")) .. " " .. w.zone("mymod:yard").kind)
  local ok, err = w.zone_set_kind("mymod:yard", "fog")
  sh.log("fog " .. tostring(ok) .. " " .. tostring(err ~= nil))
  ok, err = w.zone_set_enabled("mymod:nothing", true)
  sh.log("missing " .. tostring(ok) .. " " .. tostring(err ~= nil))
  ok, err = w.zone_set_enabled("base_zone", false)
  sh.log("flagless " .. tostring(ok) .. " " .. tostring(err ~= nil))
  if pcall(w.zone_set_enabled, "mymod:yard", 1) then sh.log("BAD type") end
  sh.log("done")
end
)";
    const auto zones = zw::parse_weather_zones(R"({"zones": [
        {"id": "mymod:yard", "area": [0, 0, 20, 20], "kind": "snow"}, {"id": "base_zone", "area": [50, 50, 60, 60]}]})");
    SH_CHECK(static_cast<bool>(zones));
    if (!zones) return;
    zw::weather_zones().set(zones.value());
    g_names.clear();
    g_values.clear();
    for (const char* state : zw::kZoneFlagStates) g_names.push_back(zw::zone_flag("mymod:yard", state));

    std::vector<std::string> lines;
    HostConfig c;
    c.gamedata_dir = root;
    c.log = [&lines](int, const std::string& m) { lines.push_back(m); };
    c.game.flag_number = flag_number;
    c.game.flag_get = flag_get;
    c.game.flag_set = flag_set;
    {
        Host host(c);
        SH_CHECK(host.load().value());
        host.on_boot();
    }
    std::string all;
    for (const auto& l : lines) all += l + "\n";
    SH_CHECK(all.find("done") != std::string::npos);
    SH_CHECK(all.find("BAD") == std::string::npos);
    SH_CHECK(all.find("zones mymod:yard,base_zone") != std::string::npos);
    SH_CHECK(all.find("yard mymod:yard snow true 81920") != std::string::npos);
    SH_CHECK(all.find("none nil nil") != std::string::npos);
    SH_CHECK(all.find("at mymod:yard nil") != std::string::npos);
    SH_CHECK(all.find("off true false nil") != std::string::npos);
    SH_CHECK(all.find("on true true") != std::string::npos);
    SH_CHECK(all.find("kind true none") != std::string::npos);
    SH_CHECK(all.find("fog nil true") != std::string::npos);
    SH_CHECK(all.find("missing nil true") != std::string::npos);
    SH_CHECK(all.find("flagless nil true") != std::string::npos);
    // What stays is in the flags: on again (no "off"), and the kind the script gave.
    SH_CHECK(g_values[flag_number("mymod:weather_yard_off")] == 0);
    SH_CHECK(g_values[flag_number("mymod:weather_yard_none")] == 1);
    SH_CHECK(g_values[flag_number("mymod:weather_yard_snow")] == 0);
    zw::weather_zones().set({});
    fs::remove_all(root);
}
