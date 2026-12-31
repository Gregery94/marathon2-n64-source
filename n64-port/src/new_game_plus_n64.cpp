// N64 port: New Game + (Marathon 2): the game again, with Infinity's SMG
// (its pictures and sounds: tools/bake_smg.py). The gun lies in the middle of
// the first level's first room, and its magazines in corners and dead ends
// all through the game, away from the level's own items. It's in the main
// menu once the last level has been finished (n64_new_game_plus_open,
// sdl2-n64), and remembered in the saved game (N64_NEW_GAME_PLUS_PARAMETER).
#include "cseries.h"
#include "map.h"
#include "items.h"
#include "monsters.h"
#include "shape_descriptors.h"
#include "weapons.h"
#include "interface.h"
#include "effects.h"
#include "projectiles.h"
#include "platforms.h"
#include "lightsource.h"
#include "media.h"
#include "player.h"
#define DONT_REPEAT_DEFINITIONS	// (the structures only)
#include "monster_definitions.h"
#include "n64_new_game_plus.h"
#include "computer_interface.h"
#include <stdio.h>
#include <string.h>
#include <algorithm>

extern object_frequency_definition *monster_placement_info;	// placement.cpp
extern bool n64_versus_active;	// Misc/interface.cpp (Survival too)
extern "C" void n64_rumble(int player, int ms, int hard);	// sdl2-n64
void n64_item_stays(short object_index, bool any = false);	// items.cpp
extern bool player_in_terminal_mode(short player_index);	// computer_interface.cpp

bool n64_new_game_plus()
{
	return !n64_versus_active &&	// (in co-op too: it used to turn itself off as soon as a second player joined)
		dynamic_world->game_information.parameters[N64_NEW_GAME_PLUS_PARAMETER] != 0;
}

extern "C" int n64_new_game_plus_here(void) { return n64_new_game_plus(); }	// (n64_mirror_on, sdl2-n64)

#ifdef N64_GAME_M2
enum { GUN, MAGAZINES, GUN_LATER, MAGAZINES_LATER };	// (later: a zone for items beams it in, as the level's own that aren't there at first)
static constexpr int8 ITEM(int item) { return (int8) (10 + item); }	// any other weapon or ammunition (items.h), with the same editor
static constexpr int8 ITEM_LATER(int item) { return (int8) (60 + item); }
struct spot { int8 level, what; int16 count, polygon, x, y; };

// The gun in the middle of the first level's first room, and one more after The Big House, which
// takes every weapon away for good. The magazines were found with docs/test-tools/smg_spots.py:
// corners off the ways from the start to the terminals, that can be walked to and back from
static const spot k_spots[] = {
#include "new_game_plus_spots.h"
};

// Extra enemies, placed with the same editor: exactly these, on top of the level's own
struct enemy { int8 level; int16 type, polygon, x, y, facing; };
static const enemy k_enemies[] = {
#include "new_game_plus_enemies.h"
{ -1, 0, 0, 0, 0, 0 } };	// (so it's never empty)
bool n64_new_game_plus_placing;

// The level's own monsters moved, taken away (type -1) or of another kind (type; 0: as they are), and its
// items (type -2: there from the start, not beamed in), scenery and player starts moved, with the same editor
struct moved { int8 level; int16 object, polygon, x, y, facing, type; };
static const moved k_moves[] = {
#include "new_game_plus_moves.h"
{ -1, 0, 0, 0, 0, 0, 0 } };	// (so it's never empty)

// Doors that nobody can open by hand (a switch still does): pressed, they make a locked door's sound
struct locked { int8 level; int16 polygon; };
static const locked k_doors[] = {
#include "new_game_plus_doors.h"
{ -1, 0 } };	// (so it's never empty)

// Enemies that aren't there until the player steps near a place (when: -1 less its polygon) or closes a terminal (when: its
// text's number), then beam in and come for them. Hidden monsters from the start, so a saved game keeps who's still to come
struct ambusher { int8 level; int16 when, type, polygon, x, y; };
static const ambusher k_ambushers[] = {
#include "new_game_plus_ambushes.h"
{ -1, 0, 0, 0, 0, 0 } };	// (so it's never empty)

// How many of a kind come back while the level's played, with the same editor
struct sent { int8 level, type; int16 kept, extras; };
static const sent k_sends[] = {
#include "new_game_plus_sends.h"
{ -1, 0, 0, 0 } };	// (so it's never empty)

// For Carnage, Apply Within in the dark (the user's idea, 2026-12-25): every light down to a fifth, the terminals and
// switches still lit, and Hypervision (three minutes) all along the way, out of the goo, which also shows its invisible S'pht.
// In co-op each player can take every one of them once
enum { DARK_LEVEL = 15, PANEL_LIGHT = 1 };	// (light 1: nothing else there is lit by it)
static const struct { int16 polygon, x, y; } k_vision[] = { { 249, -3072, -9728 }, { 157, 7680, -4266 }, { 20, 1536, 4096 },
	{ 32, 12544, 1024 }, { 101, 12544, 15874 }, { 116, 13824, 25089 }, { 236, 21022, 28365 } };

// Each kind the level doesn't have itself is another set of pictures and sounds in memory: this many
// at most (every level loads with the biggest ones, in both modes; with seven, level 28 ran out)
enum { NEW_KINDS = 3 };

// (a hostile S'pht'Kr's type has N64_AGAINST_US added, here and in the editor's files)
static short kind_of(short type) { return type >= N64_AGAINST_US ? type - N64_AGAINST_US : type; }
static bool sphtkr(short type) { return type == _monster_defender_minor || type == _monster_defender_major; }
static uint32 pictures_of(short type) { return 1u << GET_COLLECTION(get_monster_definition_external(kind_of(type))->collection); }
static bool levels_own(short type)	// (as mark_all_monster_collections tells it, placement.cpp)
{
	const object_frequency_definition &p = monster_placement_info[type];
	return p.initial_count > 0 || p.minimum_count > 0 || ((p.random_count > 0 || p.random_count == NONE) && p.random_chance > 1);
}
static bool alien(short t)	// (none on the player's side, no ticks)
{
	return (t >= _monster_compiler_minor && t <= _monster_fighter_major_projectile) || t == _civilian_assimilated ||
		(t >= _monster_hummer_minor && t <= _monster_hummer_big_major) || (t >= _monster_cyborg_minor && t <= _monster_lava_yeti) ||
		t == _monster_juggernaut_minor || t == _monster_juggernaut_major;
}

// What About Bob?, made worse (the user's ideas, 2026-12-25). Most of its BOBs are armed, and some explode: nobody can
// tell which. Its aliens are all the stronger kind. Once the switch has sent the lava down to the basement,
// Hunters wait on the way back up to the terminals. (It put the lights out too: undone, the user's wish)
enum { BOB_LEVEL = 3, BOB_FAKES = 12, BOB_ARMED = 20, LAVA_LIGHT = 12 };	// (light 12 comes on with that switch)
static const struct { int16 polygon, dx, dy, type; } k_ambush[] = {
	{ 163, 0, 0, _monster_hunter_minor }, { 367, -1300, 0, _monster_hunter_minor }, { 367, 1300, 0, _monster_hunter_minor }, { 367, 0, 1500, _monster_hunter_major },
	{ 179, -1500, 0, _monster_hunter_minor }, { 179, 1500, 0, _monster_hunter_minor }, { 217, 0, 0, _monster_hunter_major }, { 28, 0, 0, _monster_hunter_minor } };
static bool bob_level() { return dynamic_world->current_level_number == BOB_LEVEL && n64_new_game_plus(); }
static bool hunter(short type) { return type == _monster_hunter_minor || type == _monster_hunter_major; }
bool n64_new_game_plus_all_strong() { return bob_level(); }
// The level ends with 8 aliens left at most. The exploding BOBs may never come, and the Hunters can be run past:
// neither counts, so it can be finished as before
// (nor do those of an ambush that hasn't been sprung)
static const ambusher *hidden_ambusher(const monster_data *m)	// (by its place: it hasn't moved yet)
{
	if (MONSTER_IS_ACTIVE(m)) return nullptr;
	const object_data *o = get_object_data(m->object_index);
	if (!OBJECT_IS_INVISIBLE(o) || !n64_new_game_plus()) return nullptr;
	for (auto &a : k_ambushers)
		if (a.level == dynamic_world->current_level_number && a.polygon == o->polygon && a.x == o->location.x && a.y == o->location.y) return &a;
	return nullptr;
}
bool n64_new_game_plus_uncounted(const monster_data *m) { return ((m->type == _civilian_assimilated || hunter(m->type)) && bob_level()) || m->flags & _monster_n64_stalker || hidden_ambusher(m); }	// (nor the stalker)
// (the level's own triggers beam in whoever's hidden nearby: not these, before the lava)
bool n64_new_game_plus_waiting(const monster_data *m)
{
	return (hunter(m->type) && OBJECT_IS_INVISIBLE(get_object_data(m->object_index)) && bob_level() && !get_light_status(LAVA_LIGHT)) || hidden_ambusher(m);
}
static bool near_place(short polygon, const world_point3d &at)
{
	const polygon_data *p = get_polygon_data(polygon);
	return guess_distance2d((world_point2d *) &p->center, (world_point2d *) &at) < 5 * WORLD_ONE / 2 && abs(p->floor_height - at.z) < WORLD_ONE;
}
static bool anyone_near(short polygon)
{
	for (short p = 0; p < dynamic_world->player_count; p++)
		if (!PLAYER_IS_DEAD(get_player_data(p)) && near_place(polygon, get_object_data(get_player_data(p)->object_index)->location)) return true;
	return false;
}
static const player_data *nearest_player(const world_point3d &at)	// (alive; nobody: null)
{
	const player_data *best = nullptr;
	int32 best_far = 0;
	for (short p = 0; p < dynamic_world->player_count; p++) {
		const player_data *player = get_player_data(p);
		if (PLAYER_IS_DEAD(player)) continue;
		const int32 far = guess_distance2d((world_point2d *) &at, (world_point2d *) &get_object_data(player->object_index)->location);
		if (!best || far < best_far) { best = player; best_far = far; }
	}
	return best;
}
static short g_text = NONE, g_text_level;	// the terminal being read
void n64_new_game_plus_terminal(short text) { g_text = text; g_text_level = dynamic_world->current_level_number; }
static void spring_ambushes()
{
	const short level = dynamic_world->current_level_number;
	bool closed = g_text != NONE;
	for (short p = 0; p < dynamic_world->player_count; p++) if (player_in_terminal_mode(p)) closed = false;
	if (!closed && dynamic_world->tick_count % 10) return;
	const short text = closed && g_text_level == level ? g_text : NONE;
	if (closed) g_text = NONE;
	bool sprung = text != NONE;
	for (auto &a : k_ambushers) if (!sprung && a.level == level && a.when < 0) sprung = anyone_near(-1 - a.when);
	if (!sprung) return;
	for (short i = 0; i < MAXIMUM_MONSTERS_PER_MAP; i++) {
		monster_data *m = &monsters[i];
		const ambusher *a = SLOT_IS_USED(m) && !MONSTER_IS_PLAYER(m) ? hidden_ambusher(m) : nullptr;
		if (!a || !(a->when < 0 ? anyone_near(-1 - a->when) : a->when == text)) continue;
		const player_data *player = nearest_player(get_object_data(m->object_index)->location);
		if (!player) return;	// (everyone's dead: later)
		activate_monster(i);
		if (MONSTER_IS_ACTIVE(m)) change_monster_target(i, player->monster_index);
	}
}
// CHAMPIONS (the user: "surprise the hell outta me", 2026-12-27). Every start of a level picks one of its aliens, later
// in the game two or three: bigger, three times as tough, with a name and what's left of it on the screen, and
// something useful on it. Anyone of a kind the level has: no more pictures, no more monsters.
//
// THE STALKER. A Hunter nobody can quite see, on seven levels that have Hunters anyway (the same reason). It beams in
// where a player was a few seconds before, so behind them and always somewhere that can be walked to. Beaten, it gets
// away, leaving something behind, and is tougher the next time; on the last level it stays. How often it's been beaten,
// and where last, is in New Game +'s game parameter, so in the saved game
static const int8 k_stalked[] = { 5, 11, 13, 16, 18, 22, 27 };
enum { LAST_LEVEL = 27, STALKER_AT = 60 * TICKS_PER_SECOND, STALKER_WITHIN = 80 * TICKS_PER_SECOND, SAID = 4 * TICKS_PER_SECOND };
static const char *const k_stalker = "TFEAR'S HOUND";
static const char *const k_names[] = { "SKARN", "GORZH", "VESHPT", "QARR", "DRAHK", "TZEN", "UL'MEKH", "YRO", "PHLEGG", "KHAZZ", "ITH'KAA", "BRUGG", "NAR", "ZHOLT", "MURGG", "XERETH" };
static struct {
	short level = NONE;	// whose all this is (another, or an earlier step: a new level or a saved game)
	int32 tick, due, seen_until, far_since;
	short left;	// the stalker's health, if it only lost its way
	bool warned;
	struct { short polygon, x, y; int32 at; } trail[24];	// where a player was, twice a second
	int at, trails;
	short ghost = NONE, ghost_x, ghost_y;	// where it would come up now (the polygon, NONE: nowhere), the last seconds before it does
	short who[8]; int count;	// the champions and the stalker
	int32 hit[8];
	char say[48]; int32 said;
} g_b;
static int16 &plus_word() { return dynamic_world->game_information.parameters[N64_NEW_GAME_PLUS_PARAMETER]; }	// 1, how often it's been beaten (3 bits), where last (from 1)
static int beaten() { return plus_word() >> 1 & 7; }
static bool boss(const monster_data *m) { return SLOT_IS_USED(m) && m->flags & (_monster_n64_champion | _monster_n64_stalker); }
static bool dying(const monster_data *m) { return MONSTER_IS_DYING(m) != 0; }
static void say(const char *what, const char *more = "") { snprintf(g_b.say, sizeof g_b.say, "%s%s", what, more); g_b.said = dynamic_world->tick_count; }
static const char *name_of(short i) { return k_names[(i * 7 + dynamic_world->current_level_number * 5) % (int) (sizeof k_names / sizeof *k_names)]; }
static const char *kind_name(short t)
{
	return t >= _monster_sewage_yeti && t <= _monster_lava_yeti ? "F'LICKTA" : t <= _monster_compiler_major_invisible ? "S'PHT" : t <= _monster_fighter_major_projectile ? "FIGHTER" : t <= _monster_hummer_possessed ? "DRONE" :
		t <= _monster_cyborg_flame_major ? "CYBORG" : t <= _monster_enforcer_major ? "ENFORCER" : t <= _monster_hunter_major ? "HUNTER" : "TROOPER";
}
short n64_new_game_plus_health(const monster_data *m)
{
	int h = m->flags & _monster_n64_stalker ? 900 + 200 * beaten() + (dynamic_world->current_level_number == LAST_LEVEL ? 600 : 0) :
		std::min(std::max(3 * get_monster_definition_external(m->type)->vitality, 300), 1500);
	switch (dynamic_world->game_information.difficulty_level) {	// (as everyone's: activate_monster)
		case _wuss_level: h -= h >> 1; break;
		case _easy_level: h -= h >> 2; break;
		case _major_damage_level: h += h >> 2; break;
		case _total_carnage_level: h += h >> 1; break;
	}
	return (short) h;
}
bool n64_new_game_plus_leaving(const monster_data *m) { return m->flags & _monster_n64_stalker && m->flags & _monster_teleports_out_when_deactivated; }
static void pick_champions(short level)
{
	short there[MAXIMUM_MONSTERS_PER_MAP]; int n = 0, open = 0;
	for (int pass = 0; pass < 2; pass++) {	// (those that are there before those that beam in, who may never come)
		for (short i = 0; i < MAXIMUM_MONSTERS_PER_MAP; i++) {
			const monster_data *m = &monsters[i];
			if (!SLOT_IS_USED(m) || MONSTER_IS_PLAYER(m) || !alien(m->type) || m->type == _civilian_assimilated || get_monster_definition_external(m->type)->vitality > 500) continue;
			if ((OBJECT_IS_INVISIBLE(get_object_data(m->object_index)) != 0) != (pass == 1) || hidden_ambusher(m) || (hunter(m->type) && level == BOB_LEVEL)) continue;
			there[n++] = i;
		}
		if (!pass) open = n;
	}
	const char *named[3]; int k = 0;
	for (int tries = 0; k < (level < 8 ? 1 : level < 18 ? 2 : 3) && n > 0 && tries < 50; tries++) {
		const short i = there[global_random() % (open > 2 ? open : n)];
		monster_data *m = &monsters[i];
		if (std::find(named, named + k, name_of(i)) != named + k) continue;	// (nor the same one twice)
		named[k++] = name_of(i);
		m->flags |= _monster_n64_champion;
		get_object_data(m->object_index)->flags |= _object_is_enlarged;
	}
}
static bool floor_free(const world_point3d &at, short polygon)	// (something can lie there, or someone come)
{
	const polygon_data *p = get_polygon_data(polygon);
	if (p->type == _polygon_is_platform || p->type == _polygon_is_teleporter || p->type == _polygon_is_item_impassable || p->type == _polygon_is_monster_impassable) return false;
	if (p->media_index != NONE) if (const media_data *w = get_media_data(p->media_index)) if (w->height > p->floor_height + (IsMediaDangerous(w->type) ? 0 : WORLD_ONE / 2)) return false;	// (wading's all right)
	return at.z - p->floor_height < WORLD_ONE / 8;
}
static void drop(const monster_data *m, short type, int n)
{
	const object_data *o = get_object_data(m->object_index);
	world_point3d at = o->location; short polygon = o->polygon;
	const player_data *p = nearest_player(at);
	if (!floor_free(at, polygon) || (p && std::abs(get_polygon_data(polygon)->floor_height - get_object_data(p->object_index)->location.z) > WORLD_ONE)) {	// (over lava, on a lift or a ledge: by the nearest player instead)
		if (!p) return;
		at = get_object_data(p->object_index)->location; polygon = get_object_data(p->object_index)->polygon;
	}
	for (int i = 0; i < n; i++) {
		object_location loc = {};
		loc.p.x = at.x + (i % 3 - 1) * 160; loc.p.y = at.y + i / 3 * 160;
		if (!point_in_polygon(polygon, (world_point2d *) &loc.p)) { loc.p.x = at.x; loc.p.y = at.y; }
		loc.polygon_index = polygon;
		new_item(&loc, type);
	}
}
static void loot(const monster_data *m)
{
	static const struct { int8 type, n; } k[] = { { _i_smg_ammo, 4 }, { _i_energy_powerup, 1 }, { _i_shotgun_magazine, 6 }, { _i_double_energy_powerup, 1 }, { _i_smg_ammo, 4 },
		{ _i_invisibility_powerup, 1 }, { _i_assault_rifle_magazine, 3 }, { _i_invincibility_powerup, 1 } };
	auto &l = k[global_random() % (int) (sizeof k / sizeof *k)];
	drop(m, l.type, l.n);
}
void n64_new_game_plus_hurt(short i)	// (each shot: also those after its death)
{
	monster_data *m = get_monster_data(i);
	for (int k = 0; k < g_b.count; k++) if (g_b.who[k] == i) g_b.hit[k] = dynamic_world->tick_count;
	if (m->flags & _monster_n64_stalker) g_b.seen_until = dynamic_world->tick_count + 2 * TICKS_PER_SECOND;	// (hit, it can be seen for a moment)
	if (m->vitality > 0 || dying(m)) return;
	if (!(m->flags & _monster_n64_stalker)) {
		char t[40]; snprintf(t, sizeof t, "%s THE %s", name_of(i), kind_name(m->type));
		say(t, " IS DEAD");
		loot(m);
		m->flags &= ~_monster_n64_champion;	// (once)
		return;
	}
	const short level = dynamic_world->current_level_number;
	drop(m, level == LAST_LEVEL ? _i_triple_energy_powerup : _i_double_energy_powerup, 1);
	loot(m);
	plus_word() = (int16) (1 | std::min(beaten() + 1, 7) << 1 | (level + 1) << 4);
	if (level == LAST_LEVEL) { say(k_stalker, " IS DEAD"); m->flags &= ~_monster_n64_stalker; get_object_data(m->object_index)->transfer_mode = NONE; return; }	// (its body can be seen)
	say("IT GOT AWAY");
	m->vitality = 1;
	m->flags |= _monster_teleports_out_when_deactivated;	// (goes at the next step: not while it's being hit)
}
static void stalker_comes(bool look)	// (look: only where)
{
	g_b.ghost = NONE;
	const monster_definition *d = get_monster_definition_external(_monster_hunter_major);
	for (int k = 0; k < g_b.trails; k++) {	// (the latest first)
		const auto &c = g_b.trail[(g_b.at + 23 - k) % 24];
		if (dynamic_world->tick_count - c.at < 2 * TICKS_PER_SECOND) continue;
		const polygon_data *p = get_polygon_data(c.polygon);
		world_point3d at = { c.x, c.y, p->floor_height };
		const player_data *player = nearest_player(at);
		if (!player || !floor_free(at, c.polygon) || p->ceiling_height - p->floor_height < d->height + WORLD_ONE / 8) continue;
		const int32 far = guess_distance2d((world_point2d *) &at, (world_point2d *) &get_object_data(player->object_index)->location);
		if (far < 3 * WORLD_ONE || far > 14 * WORLD_ONE) continue;
		bool room = true;
		for (short i = 0; i < MAXIMUM_MONSTERS_PER_MAP && room; i++) {
			const monster_data *m = &monsters[i];
			if (SLOT_IS_USED(m)) room = guess_distance2d((world_point2d *) &at, (world_point2d *) &get_object_data(m->object_index)->location) > WORLD_ONE;
		}
		if (!room) continue;
		g_b.ghost = c.polygon; g_b.ghost_x = c.x; g_b.ghost_y = c.y;
		if (look) return;
		object_location loc = {};
		loc.p.x = c.x; loc.p.y = c.y;
		loc.polygon_index = c.polygon;
		loc.flags = _map_object_is_invisible;
		n64_new_game_plus_placing = true;
		const short i = new_monster(&loc, _monster_hunter_major);
		n64_new_game_plus_placing = false;
		if (i == NONE) return;	// (no room for one more: tried again)
		monster_data *m = get_monster_data(i);
		m->flags |= _monster_n64_stalker;
		if (g_b.left) m->vitality = g_b.left;
		activate_monster(i);
		if (!MONSTER_IS_ACTIVE(m)) { n64_monster_beams_away(i); return; }
		change_monster_target(i, player->monster_index);
		play_object_sound(m->object_index, d->activation_sound);
		g_b.left = 0; g_b.due = 0; g_b.far_since = dynamic_world->tick_count;
		g_b.seen_until = dynamic_world->tick_count + 2 * TICKS_PER_SECOND;
		if (g_b.count < 8) { g_b.who[g_b.count] = i; g_b.hit[g_b.count++] = 0; }	// (at once: the motion sensor shows it from here)
		return;
	}
}
static void bosses_tick()
{
	const int32 now = dynamic_world->tick_count; const short level = dynamic_world->current_level_number;
	if (g_b.level != level || now < g_b.tick || now > g_b.tick + 1) {	// a new level, or a saved game
		g_b = {};
		g_b.level = level;
		g_b.far_since = now;
		for (int8 l : k_stalked) if (l == level && plus_word() >> 4 != level + 1) g_b.due = now + STALKER_AT + global_random() % STALKER_WITHIN;	// (not where it's just been beaten)
	}
	g_b.tick = now;
	if (now % 10 == 0) {
		int n = 0; short who[8]; int32 hit[8];
		for (short i = 0; i < MAXIMUM_MONSTERS_PER_MAP && n < 8; i++) if (boss(&monsters[i])) {
			hit[n] = 0;
			for (int k = 0; k < g_b.count; k++) if (g_b.who[k] == i) hit[n] = g_b.hit[k];
			who[n++] = i;
			if (monsters[i].flags & _monster_n64_stalker) g_b.due = 0;	// (one's enough: it was there in the saved game)
		}
		memcpy(g_b.who, who, sizeof who); memcpy(g_b.hit, hit, sizeof hit); g_b.count = n;
	}
	for (int k = 0; k < g_b.count; k++) {
		const short i = g_b.who[k]; monster_data *m = &monsters[i];
		if (!boss(m) || !(m->flags & _monster_n64_stalker) || dying(m)) continue;
		object_data *o = get_object_data(m->object_index);
		if (OBJECT_IS_INVISIBLE(o)) continue;	// (still beaming in)
		if (n64_new_game_plus_leaving(m)) { n64_monster_beams_away(i); g_b.count = 0; return; }
		o->transfer_mode = now < g_b.seen_until ? NONE : _xfer_invisibility;
		// lost its way, or left far behind: it goes, and comes up behind them again, no healthier
		const player_data *p = nearest_player(o->location);
		if (!p || guess_distance2d((world_point2d *) &o->location, (world_point2d *) &get_object_data(p->object_index)->location) < 14 * WORLD_ONE) g_b.far_since = now;
		else if (now - g_b.far_since > 8 * TICKS_PER_SECOND) { g_b.left = m->vitality; g_b.due = now + 5 * TICKS_PER_SECOND; g_b.warned = true; n64_monster_beams_away(i); g_b.count = 0; return; }
	}
	if (!g_b.due) return;
	if (now % (TICKS_PER_SECOND / 2) == 0) {	// the trail: whoever's turn it is
		const short p = now / (TICKS_PER_SECOND / 2) % dynamic_world->player_count;
		const player_data *player = get_player_data(p);
		const object_data *o = get_object_data(player->object_index);
		if (!PLAYER_IS_DEAD(player) && !PLAYER_IS_TELEPORTING(player) && o->location.z - get_polygon_data(o->polygon)->floor_height < WORLD_ONE / 8) {
			int k = 0;	// (someone standing still, or going round in circles, doesn't push the others' spots out: nowhere was left to come from)
			while (k < g_b.trails && !(g_b.trail[k].polygon == o->polygon && guess_distance2d((world_point2d *) &g_b.trail[k].x, (world_point2d *) &o->location) < WORLD_ONE / 2)) k++;
			if (k < g_b.trails) g_b.trail[k].at = now;
			else {
				auto &c = g_b.trail[g_b.at];
				c.polygon = o->polygon; c.x = o->location.x; c.y = o->location.y; c.at = now;
				g_b.at = (g_b.at + 1) % 24; g_b.trails = std::min(g_b.trails + 1, 24);
			}
		}
	}
	for (short p = 0; p < dynamic_world->player_count; p++) {
		if (PLAYER_IS_TELEPORTING(get_player_data(p))) g_b.trails = g_b.at = 0;	// (it can't walk after them)
		if (player_in_terminal_mode(p)) g_b.due++;	// (nor while someone's reading)
	}
	if (!g_b.warned && now >= g_b.due - 6 * TICKS_PER_SECOND) {
		g_b.warned = true;
		for (short p = 0; p < dynamic_world->player_count; p++) n64_rumble(p, 400, 0);
	}
	if (g_b.warned && now % 15 == 0) stalker_comes(now < g_b.due);
}
// Where the stalker is, for the motion sensor (motion_sensor.cpp): also in the seconds before it comes, when there's
// nothing there to see yet. That's the only warning, instead of words (the user's wish)
bool n64_new_game_plus_stalker(world_point2d *at)
{
	if (!dynamic_world || !n64_new_game_plus() || g_b.level != dynamic_world->current_level_number) return false;
	for (int k = 0; k < g_b.count; k++) {
		const monster_data *m = &monsters[g_b.who[k]];
		if (!boss(m) || !(m->flags & _monster_n64_stalker) || dying(m) || n64_new_game_plus_leaving(m)) continue;
		const object_data *o = get_object_data(m->object_index);
		at->x = o->location.x; at->y = o->location.y;
		return true;
	}
	if (!g_b.due || g_b.ghost == NONE) return false;
	at->x = g_b.ghost_x; at->y = g_b.ghost_y;
	return true;
}
// What a player's view shows of it, in the line its notes are in (sdl2-n64): what's just happened and how long ago,
// and the name of the nearest of them that's after someone. 0: nothing
extern "C" int n64_new_game_plus_hud(int player, const char **words, int *age, const char **name)
{
	*words = *name = nullptr;
	if (!dynamic_world || player < 0 || player >= dynamic_world->player_count || !n64_new_game_plus() || g_b.level != dynamic_world->current_level_number) return 0;
	const int32 now = dynamic_world->tick_count;
	if (*g_b.say && now >= g_b.said && now - g_b.said < SAID) *words = g_b.say, *age = now - g_b.said;
	const world_point3d &at = get_object_data(get_player_data(player)->object_index)->location;
	int32 best = 9 * WORLD_ONE;
	static char t[40];
	for (int k = 0; k < g_b.count; k++) {
		const short i = g_b.who[k]; const monster_data *m = &monsters[i];
		if (!boss(m) || !MONSTER_IS_ACTIVE(m) || dying(m) || m->vitality <= 0 || n64_new_game_plus_leaving(m)) continue;
		const object_data *o = get_object_data(m->object_index);
		if (OBJECT_IS_INVISIBLE(o)) continue;
		const bool hit = g_b.hit[k] && now - g_b.hit[k] < 10 * TICKS_PER_SECOND;
		const int32 far = guess_distance2d((world_point2d *) &o->location, (world_point2d *) &at) / (hit ? 2 : 1);	// (the one being shot at first, and from further off)
		if (far >= best) continue;
		best = far;
		if (m->flags & _monster_n64_stalker) *name = k_stalker;
		else { snprintf(t, sizeof t, "%s THE %s", name_of(i), kind_name(m->type)); *name = t; }
	}
	return *words || *name;
}
void n64_new_game_plus_tick()	// once a step
{
	if (n64_new_game_plus()) { spring_ambushes(); bosses_tick(); }
	if (!bob_level() || !get_light_status(LAVA_LIGHT)) return;
	if (dynamic_world->tick_count % 15) return;
	for (short i = 0; i < MAXIMUM_MONSTERS_PER_MAP; i++) {
		monster_data *m = &monsters[i];
		if (!SLOT_IS_USED(m) || !hunter(m->type) || MONSTER_IS_ACTIVE(m)) continue;
		const object_data *o = get_object_data(m->object_index);
		const player_data *player = nearest_player(o->location);
		if (!player) return;
		const world_point3d &at = get_object_data(player->object_index)->location;
		if (!OBJECT_IS_INVISIBLE(o) || guess_distance2d((world_point2d *) &o->location, (world_point2d *) &at) > 9 * WORLD_ONE || abs(o->location.z - at.z) > 3 * WORLD_ONE) continue;
		activate_monster(i);	// (not while there's lava over it still: again in half a second)
		if (MONSTER_IS_ACTIVE(m)) change_monster_target(i, player->monster_index);
	}
}

// The level's pictures, and those of the first new kinds asked for: the replaced ones', then the extra enemies'
static uint32 pictures_for(short level)
{
	uint32 have = 0;
	for (short t = 1; t < NUMBER_OF_MONSTER_TYPES; t++) if (levels_own(t)) have |= pictures_of(t);
	int left = NEW_KINDS;
	if (level == BOB_LEVEL) { left--; have |= pictures_of(_monster_hunter_minor); }
	const auto want = [&](short t) { if (!(have & pictures_of(t)) && left > 0) { left--; have |= pictures_of(t); } };
	for (auto &m : k_moves) if (m.level == level && m.type > 0) want(m.type);
	for (auto &a : k_ambushers) if (a.level == level) want(a.type);
	for (auto &e : k_enemies) if (e.level == level) want(e.type);
	return have;
}
// One kind too many: the level's own alien nearest to it in strength (for one on the player's side: none)
static short that_fits(short type, uint32 have)
{
	if (have & pictures_of(type)) return type;
	if (sphtkr(type)) return NONE;
	const int want = get_monster_definition_external(kind_of(type))->vitality;
	int best = 0x7fffffff;
	type = NONE;
	for (short t = 1; t < NUMBER_OF_MONSTER_TYPES; t++) {
		if (!levels_own(t) || !alien(t)) continue;
		const int off = abs(get_monster_definition_external(t)->vitality - want);
		if (off < best) { best = off; type = t; }
	}
	return type;
}

// In the map's own list, before anything's placed from it: those that come later, or again, are there too.
// Not for a saved game: its list has the new places already
static bool g_starting;	// the level's own monsters are being placed
void n64_new_game_plus_moves()
{
	if (!n64_new_game_plus()) return;
	g_starting = true;
	for (auto &m : k_moves) {
		if (m.level != dynamic_world->current_level_number || m.object >= dynamic_world->initial_objects_count || m.polygon >= dynamic_world->polygon_count) continue;
		map_object &o = saved_objects[m.object];
		const bool item = o.type == _saved_item;	// (only moved, whatever it says)
		if (o.type != _saved_monster && !item) continue;
		if (item && m.type == -2) o.flags &= ~_map_object_is_invisible;
		if (!item && m.type < 0) {	// nobody's: not a place for its kind any more (each one takes any free place of its kind)
			const short was = o.index;
			o.index = _monster_marine;	// (never placed from the map)
			int left = 0;
			for (short i = 0; i < dynamic_world->initial_objects_count; i++) left += saved_objects[i].type == _saved_monster && saved_objects[i].index == was;
			object_frequency_definition &p = monster_placement_info[was];
			p.minimum_count = std::min<int>(p.minimum_count, left);
			continue;
		}
		o.location.x = m.x; o.location.y = m.y;	// (its height is from the floor, or the ceiling: as it was)
		o.polygon_index = m.polygon;
		o.facing = NORMALIZE_ANGLE(m.facing);
	}
}
// (in the lights' and sides' own records, which a saved game keeps)
static void lights_down()
{
	const auto dim = [](_fixed &f) { f /= 5; };
	for (size_t i = 0; i < MAXIMUM_LIGHTS_PER_MAP; i++) {
		light_data *l = &lights[i];
		if (i == PANEL_LIGHT || !SLOT_IS_USED(l)) continue;
		static_light_data &s = l->static_data;
		for (auto *f : { &s.primary_active, &s.secondary_active, &s.becoming_active, &s.primary_inactive, &s.secondary_inactive, &s.becoming_inactive }) { dim(f->intensity); dim(f->delta_intensity); }
		dim(l->intensity); dim(l->initial_intensity); dim(l->final_intensity);
	}
	for (short i = 0; i < dynamic_world->side_count; i++) if (SIDE_IS_CONTROL_PANEL(&map_sides[i])) map_sides[i].primary_lightsource_index = PANEL_LIGHT;
}
// Those there as soon as the map's read: the scenery, already placed from the list, and where players can start
void n64_new_game_plus_starts(short level)
{
	if (!n64_new_game_plus()) return;
	if (level == DARK_LEVEL) lights_down();
	for (auto &d : k_doors) {	// (in the platforms' own flags, which a saved game keeps)
		if (d.level != level || d.polygon >= dynamic_world->polygon_count) continue;
		const polygon_data *p = get_polygon_data(d.polygon);
		if (p->type != _polygon_is_platform) continue;
		platform_data *door = get_platform_data(p->permutation);
		SET_PLATFORM_IS_PLAYER_CONTROLLABLE(door, false);
		SET_PLATFORM_IS_MONSTER_CONTROLLABLE(door, false);
	}
	for (auto &m : k_moves) {
		if (m.level != level || m.object >= dynamic_world->initial_objects_count || m.polygon >= dynamic_world->polygon_count) continue;
		map_object &o = saved_objects[m.object];
		if (o.type != _saved_object && o.type != _saved_player) continue;
		if (o.type == _saved_object) for (short i = 0; i < MAXIMUM_OBJECTS_PER_MAP; i++) {
			const object_data *there = &ObjectList[i];
			if (!SLOT_IS_USED(there) || GET_OBJECT_OWNER(there) != _object_is_scenery || there->permutation != o.index || there->polygon != o.polygon_index ||
				there->location.x != o.location.x || there->location.y != o.location.y) continue;
			const polygon_data *to = get_polygon_data(m.polygon);
			world_point3d p = { m.x, m.y, (world_distance) ((o.flags & _map_object_hanging_from_ceiling ? to->ceiling_height : to->floor_height) + o.location.z) };
			translate_map_object(i, &p, m.polygon);
			break;
		}
		o.location.x = m.x; o.location.y = m.y;
		o.polygon_index = m.polygon;
		o.facing = NORMALIZE_ANGLE(m.facing);
	}
}
// (found by its place: a monster is told of that, not of which object it is)
static const moved *replaced(short polygon, int x, int y, short type)	// type: what the map has there, NONE for any
{
	for (auto &m : k_moves)
		if (m.type > 0 && m.level == dynamic_world->current_level_number && m.polygon == polygon && m.x == x && m.y == y &&
			m.object < dynamic_world->initial_objects_count && (type == NONE || saved_objects[m.object].index == type)) return &m;
	return nullptr;
}
// Only as the level starts: any that come back later are what the level says
short n64_new_game_plus_instead(const object_location *at, short type)
{
	if (!g_starting) return NONE;
	const moved *m = replaced(at->polygon_index, at->p.x, at->p.y, type);
	return m ? that_fits(m->type, pictures_for(m->level)) : NONE;
}

// The level keeps so many of some kinds alive: the replaced ones don't count, or it would send others at once
static void fewer_kept(short level)
{
	short gone[NUMBER_OF_MONSTER_TYPES] = {};
	for (auto &m : k_moves) if (m.type > 0 && m.level == level && m.object < dynamic_world->initial_objects_count && saved_objects[m.object].type == _saved_monster) gone[saved_objects[m.object].index]++;
	for (short t = 1; t < NUMBER_OF_MONSTER_TYPES; t++) if (gone[t]) {
		object_frequency_definition &p = monster_placement_info[t];
		p.minimum_count = std::min<int>(p.minimum_count, std::max(0, p.initial_count - gone[t]));
	}
}

// Then what's set by hand. In the level's own table, which a saved game keeps
static void send_back(short level)
{
	fewer_kept(level);
	for (auto &s : k_sends) if (s.level == level) {
		object_frequency_definition &p = monster_placement_info[s.type];
		if (!p.maximum_count) p.maximum_count = std::max<int>(1, p.initial_count);	// (0: extras never came)
		p.maximum_count = std::max(p.maximum_count, s.kept);
		p.minimum_count = s.kept;
		p.random_count = dynamic_world->random_monsters_left[s.type] = s.extras;
		if (s.extras && p.random_chance <= 1) p.random_chance = 65535 * 15 / 100;	// (as most levels' that have them)
	}
}

static void place_ambush()
{
	n64_new_game_plus_placing = true;
	for (auto &a : k_ambush) {
		object_location loc = {};
		const world_point2d c = get_polygon_data(a.polygon)->center;
		loc.p.x = c.x + a.dx; loc.p.y = c.y + a.dy;
		if (!point_in_polygon(a.polygon, (world_point2d *) &loc.p)) { loc.p.x = c.x; loc.p.y = c.y; }
		loc.polygon_index = a.polygon;
		loc.flags = _map_object_is_invisible;
		new_monster(&loc, a.type);
	}
	n64_new_game_plus_placing = false;
}
static void place_enemies(short level)
{
	const uint32 have = pictures_for(level);
	n64_new_game_plus_placing = true;
	for (auto &e : k_enemies) if (e.level == level && e.polygon < dynamic_world->polygon_count) {
		const short type = that_fits(e.type, have);
		if (type == NONE) continue;
		object_location loc = {};
		loc.p.x = e.x; loc.p.y = e.y;
		loc.polygon_index = e.polygon;
		loc.yaw = NORMALIZE_ANGLE(e.facing);
		new_monster(&loc, type);
	}
	for (auto &a : k_ambushers) if (a.level == level && a.polygon < dynamic_world->polygon_count) {
		const short type = that_fits(a.type, have);
		if (type == NONE) continue;
		object_location loc = {};
		loc.p.x = a.x; loc.p.y = a.y;
		loc.polygon_index = a.polygon;
		loc.flags = _map_object_is_invisible;
		new_monster(&loc, type);
	}
	n64_new_game_plus_placing = false;
}
// The level loads what its own placement says: also what's there of ours, in a saved game too
template <typename F> static void each_kind(F f)
{
	if (!n64_new_game_plus()) return;
	bool done[NUMBER_OF_MONSTER_TYPES] = {};
	for (auto &m : MonsterList)
		if (SLOT_IS_USED(&m) && (alien(m.type) || sphtkr(m.type)) && !levels_own(m.type) && !done[m.type]) { done[m.type] = true; f(m.type); }
	// (a saved game may have only their bodies left: those need the pictures too)
	uint32 lying = 0;
	for (auto &o : ObjectList) if (SLOT_IS_USED(&o)) lying |= 1u << GET_COLLECTION(GET_DESCRIPTOR_COLLECTION(o.shape));
	const auto body = [&](short level, short type) {
		type = kind_of(type);
		if (type > 0 && level == dynamic_world->current_level_number && !levels_own(type) && !done[type] &&
			(lying >> GET_COLLECTION(get_monster_definition_external(type)->collection) & 1)) { done[type] = true; f(type); }
	};
	for (auto &m : k_moves) body(m.level, m.type);
	for (auto &e : k_enemies) body(e.level, e.type);
	for (auto &a : k_ambushers) body(a.level, a.type);
	// (and the stalker's, still to come, on a level whose own Hunters aren't in its list)
	for (int8 l : k_stalked) if (l == dynamic_world->current_level_number && !levels_own(_monster_hunter_major) && !done[_monster_hunter_major]) { done[_monster_hunter_major] = true; f(_monster_hunter_major); }
}
void n64_new_game_plus_mark_collections(bool loading) { each_kind([=](short t) { mark_monster_collections(t, loading); }); }
void n64_new_game_plus_load_sounds() { each_kind([](short t) { load_monster_sounds(t); }); }

// More than one lie side by side, 150 apart: the nearest free places round the spot that are in its
// polygon, those towards its middle first (tools/map_pictures/smg_editor.py shows them the same way)
static void place(const spot &s, short type, bool later)
{
	const world_point2d &c = get_polygon_data(s.polygon)->center;
	uint32 used = 0;
	object_location loc = {};	// (on the floor: its height is from there)
	loc.polygon_index = s.polygon;
	if (later) loc.flags = _map_object_is_invisible;
	for (int n = 0; n < s.count; n++) {
		int best = -1, best_far = 0; int32 best_in = 0;
		loc.p.x = s.x; loc.p.y = s.y;	// (no room for it: on the first one)
		for (int k = 0; k < 25; k++) {
			const int dx = k % 5 - 2, dy = k / 5 - 2, far = dx * dx + dy * dy;
			const int32 in = dx * (c.x - s.x) + dy * (c.y - s.y);
			if (used >> k & 1 || (best >= 0 && (far > best_far || (far == best_far && in <= best_in)))) continue;
			world_point2d at = { (world_distance) (s.x + dx * 150), (world_distance) (s.y + dy * 150) };
			if (far && !point_in_polygon(s.polygon, &at)) continue;
			best = k; best_far = far; best_in = in;
			loc.p.x = at.x; loc.p.y = at.y;
		}
		if (best >= 0) used |= 1u << best;
		const short item = new_item(&loc, type);
		if (item != NONE) n64_item_stays(item);	// (co-op: a weapon's there for each of them)
	}
}

// Where a level has both BOBs and exploding ones, who's who is shuffled, anew each time the level is
// started: as many of each, in the same places. They're all alike but for their colours, and none is
// awake yet, so the type and the picture's colours are all there is to change. Where every alien has to
// be killed, those that beam in later stay as they are: an exploding one might never come
static void shuffle_bobs()
{
	const bool all_must_die = (static_world->mission_flags & _mission_extermination) != 0;
	short who[MAXIMUM_MONSTERS_PER_MAP];
	int n = 0;
	for (short i = 0; i < MAXIMUM_MONSTERS_PER_MAP; i++) {
		const monster_data *m = &monsters[i];
		if (!SLOT_IS_USED(m) || m->type < _civilian_crew || m->type > _civilian_assimilated) continue;
		const object_data *o = get_object_data(m->object_index);
		if (all_must_die && !bob_level() && OBJECT_IS_INVISIBLE(o)) continue;	// (all of What About Bob?'s come later)
		if (replaced(o->polygon, o->location.x, o->location.y, NONE)) continue;	// (put there by hand: that one, there)
		who[n++] = i;
	}
	if (bob_level()) for (int i = n - 1; i > 0; i--) std::swap(who[i], who[global_random() % (i + 1)]);	// (some of every job stay)
	if (bob_level()) for (int i = 0; i < n; i++) {
		short &type = monsters[who[i]].type;
		dynamic_world->current_monster_count[type]--;
		if (i < BOB_FAKES) type = _civilian_assimilated; else if (i < BOB_FAKES + BOB_ARMED) type = _civilian_security;
		dynamic_world->current_monster_count[type]++;
	}
	for (int i = n - 1; i > 0; i--) std::swap(monsters[who[i]].type, monsters[who[global_random() % (i + 1)]].type);
	for (int i = 0; i < n; i++) {
		object_data *o = get_object_data(monsters[who[i]].object_index);
		o->shape = BUILD_DESCRIPTOR(BUILD_COLLECTION(_collection_civilian, monsters[who[i]].type - _civilian_crew), GET_DESCRIPTOR_SHAPE(o->shape));
	}
}

// Once the level's own objects are in place; not for a saved game, which has these among its objects
void n64_new_game_plus_items()
{
	g_starting = false;
	if (!n64_new_game_plus()) return;
	shuffle_bobs();
	const short level = dynamic_world->current_level_number;
	for (auto &s : k_spots) if (s.level == level && s.polygon < dynamic_world->polygon_count) {
		if (s.what >= ITEM_LATER(0)) place(s, s.what - ITEM_LATER(0), true);
		else if (s.what >= ITEM(0)) place(s, s.what - ITEM(0), false);
		else place(s, s.what == GUN || s.what == GUN_LATER ? _i_smg : _i_smg_ammo, s.what >= GUN_LATER);
	}
	if (level == DARK_LEVEL) for (auto &v : k_vision) {
		object_location loc = {};
		loc.p.x = v.x; loc.p.y = v.y;
		loc.polygon_index = v.polygon;
		const short item = new_item(&loc, _i_infravision_powerup);
		if (item != NONE) n64_item_stays(item, true);
	}
	if (level == BOB_LEVEL) place_ambush();
	place_enemies(level);
	pick_champions(level);
	send_back(level);
}
#else
bool n64_new_game_plus_placing;
void n64_new_game_plus_starts(short) {}
void n64_new_game_plus_moves() {}
short n64_new_game_plus_instead(const object_location *, short) { return NONE; }
void n64_new_game_plus_items() {}
void n64_new_game_plus_tick() {}
void n64_new_game_plus_terminal(short) {}
bool n64_new_game_plus_all_strong() { return false; }
bool n64_new_game_plus_uncounted(const monster_data *) { return false; }
bool n64_new_game_plus_waiting(const monster_data *) { return false; }
short n64_new_game_plus_health(const monster_data *m) { return m->vitality; }
void n64_new_game_plus_hurt(short) {}
bool n64_new_game_plus_leaving(const monster_data *) { return false; }
extern "C" int n64_new_game_plus_hud(int, const char **, int *, const char **) { return 0; }
bool n64_new_game_plus_stalker(world_point2d *) { return false; }
void n64_new_game_plus_mark_collections(bool) {}
void n64_new_game_plus_load_sounds() {}
#endif
