/*
 * Lua scripting compiled out for the N64 (replaces Source_Files/Lua/).
 *
 * The Lua bindings and interpreter are about 2.5 MB of code, a third of the
 * N64's memory. The original Marathon 1, 2 and Infinity scenarios don't use
 * Lua; only optional plugins (alternative HUDs, stats) and some third-party
 * scenarios do. Every entry point the engine calls is kept here and behaves as
 * the real one does when no script is loaded.
 */
#include "cseries.h"
#include "map.h"
#include "player.h"
#include "network.h"
#include "ActionQueues.h"
#include "shape_descriptors.h"
#include "lua_script.h"
#include "lua_hud_script.h"
#include "Logging.h"
#include <map>
#include <string>

/* ---- globals other modules read ---- */
bool use_lua_compass[MAXIMUM_NUMBER_OF_NETWORK_PLAYERS];
world_point2d lua_compass_beacons[MAXIMUM_NUMBER_OF_NETWORK_PLAYERS];
short lua_compass_states[MAXIMUM_NUMBER_OF_NETWORK_PLAYERS];
bool use_lua_hud_crosshairs = false;

/* ---- loading and running ---- */
void L_Error(const char *message) { logError("Lua unavailable: %s", message); }
void LoadLuaScript(const char *, size_t, ScriptType) { logNote("Lua script ignored (Lua is not built for N64)"); }
bool RunLuaScript() { return false; }
void CloseLuaScript() {}
void ResetPassedLua() {}
void ExecuteLuaString(const std::string &) {}
void LoadSoloLua() {}
void LoadReplayNetLua() {}
void LoadAchievementsLua() {}
void InvalidateAchievements() {}
void LoadStatsLua() {}
bool CollectLuaStats(std::map<std::string, std::string> &, std::map<std::string, std::string> &) { return false; }
void ToggleLuaMute() {}
void ResetLuaMute() {}
void *L_Persistent_Table_Key() { static char key; return &key; }

/* ---- event hooks (no script → nothing to call) ---- */
void L_Call_Init(bool) {}
void L_Call_Cleanup() {}
void L_Call_Idle() {}
void L_Call_PostIdle() {}
void L_Call_Start_Refuel(short, short, short) {}
void L_Call_End_Refuel(short, short, short) {}
void L_Call_Tag_Switch(short, short, short) {}
void L_Call_Light_Switch(short, short, short) {}
void L_Call_Platform_Switch(short, short, short) {}
void L_Call_Terminal_Enter(short, short) {}
void L_Call_Terminal_Exit(short, short) {}
void L_Call_Pattern_Buffer(short, short) {}
void L_Call_Projectile_Switch(short, short) {}
void L_Call_Got_Item(short, short) {}
void L_Call_Light_Activated(short) {}
void L_Call_Platform_Activated(short) {}
void L_Call_Player_Revived(short) {}
void L_Call_Player_Killed(short, short, short, short) {}
void L_Call_Monster_Killed(short, short, short) {}
void L_Call_Monster_Damaged(short, short, int16, short, short) {}
void L_Call_Player_Damaged(short, short, short, int16, short, short) {}
void L_Call_Projectile_Detonated(short, short, short, world_point3d, uint16_t, int16_t, int16_t) {}
void L_Call_Projectile_Created(short) {}
void L_Call_Item_Created(short) {}
void L_Call_Monster_Kamikazed(short) {}
bool L_Calculate_Completion_State(short &) { return false; }   /* false: use the engine's own rule */

void L_Invalidate_Effect(short) {}
void L_Invalidate_Monster(short) {}
void L_Invalidate_Projectile(short) {}
void L_Invalidate_Object(short) {}
void L_Invalidate_Ephemera(short) {}

/* ---- state queried by the engine ---- */
bool UseLuaCameras() { return false; }
ActionQueues *GetLuaActionQueues() { return nullptr; }   /* same as desktop until a script queues input */
void MarkLuaCollections(bool) {}
void LuaTexturePaletteClear() {}
int LuaTexturePaletteSize() { return 0; }
shape_descriptor LuaTexturePaletteTexture(size_t) { return UNONE; }
short LuaTexturePaletteTextureType(size_t) { return 0; }
int LuaTexturePaletteSelected() { return -1; }
bool LuaPlayerCanWieldWeapons(short) { return true; }
int GetLuaScoringMode() { return _game_of_most_points; }
int GetLuaGameEndCondition() { return _game_normal_end_condition; }

/* ---- saved games: no Lua state to store ---- */
size_t save_lua_states() { return 0; }
void pack_lua_states(uint8 *, size_t) {}
void unpack_lua_states(uint8 *, size_t) {}

/* ---- Lua HUD (the C++ HUD is used instead) ---- */
void L_Call_HUDInit() {}
void L_Call_HUDCleanup() {}
void L_Call_HUDDraw() {}
void L_Call_HUDResize() {}
bool LoadLuaHUDScript(const char *, size_t) { return false; }
bool RunLuaHUDScript() { return false; }
bool LuaHUDRunning() { return false; }
void LoadHUDLua() {}
void CloseLuaHUDScript() {}
static std::string s_hud_path;
void SetLuaHUDScriptPath(const std::string &path) { s_hud_path = path; }
std::string GetLuaHUDScriptPath() { return s_hud_path; }
void MarkLuaHUDCollections(bool) {}
