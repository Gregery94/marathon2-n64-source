// N64 port: Aleph One's plugins (XML/Plugins.cpp), none. A cartridge has no
// plugin folders to scan, so the loader, its XML parsing and its patch
// handling (55 KB of code, all of it in RAM) are left out; the game asks and
// gets "no plugins" everywhere.
#include "cseries.h"
#include "Plugins.h"

bool SoloLuaWriteAccess::is_excluded(uint32_t) const { return false; }
uint32_t SoloLuaWriteAccess::get_exclusive_flags() const
{
	return (m_flags & world) ? exclusive_mask : (m_flags & exclusive_mask);
}

bool Plugin::compatible() const { return false; }
bool Plugin::allowed() const { return false; }
bool Plugin::valid() const { return false; }
bool Plugin::get_resource(uint32_t, uint32_t, int, LoadedResource&) const { return false; }

Plugins* Plugins::instance()
{
	static Plugins *p = new Plugins();
	return p;
}
bool Plugins::disable(const boost::filesystem::path&) { return false; }
bool Plugins::enable(const boost::filesystem::path&) { return false; }
void Plugins::load_mml(bool) {}
void Plugins::load_shapes_patches(bool) {}
void Plugins::load_sounds_patches() {}
const Plugin* Plugins::find_hud_lua() { return nullptr; }
std::vector<const Plugin*> Plugins::find_solo_lua() { return {}; }
const Plugin* Plugins::find_stats_lua() { return nullptr; }
const Plugin* Plugins::find_theme() { return nullptr; }
void Plugins::enumerate() {}
bool Plugins::get_resource(uint32_t, int, LoadedResource&) { return false; }
void Plugins::set_map_checksum(uint32_t checksum) { m_map_checksum = checksum; }
void Plugins::validate() { m_validated = true; }
