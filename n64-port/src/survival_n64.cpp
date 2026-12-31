// N64 port: Survival, from the versus lobby (the Xbox Live Arcade port's mode,
// as Hopper's XBLA Survival plays it on Freeverse's maps; the port has no Lua,
// so its rules are here). For one player: waves of aliens teleport in,
// round by round, until everyone is dead; damage dealt to them is the score.
//
// Round 1 starts 15 seconds in, then a new round every minute, to the last one,
// which goes on (survival_waves_*.h). Each round sets how many of each kind of alien there should be; they are
// topped up every 15 seconds, and one comes back each time one dies. Health
// powerups appear as some rounds start, somewhere no player can see.
#include "n64_cheats.h"
#include "cseries.h"
#include "map.h"
#include "monsters.h"
#define DONT_REPEAT_DEFINITIONS	// (the definitions themselves live in monsters.cpp)
#include "monster_definitions.h"
#include "player.h"
#include "items.h"
#include "interface.h"
#include "n64_survival.h"
#include <vector>

bool n64_survival_active;	// this game is Survival (interface.cpp sets it)

static int32 s_score;
static bool s_finished;
static int32 s_finished_at;	// tick everyone was dead
// per kind of alien: how many to keep (min), and to top up to every 15 s (max)
static int16 s_min[NUMBER_OF_MONSTER_TYPES], s_max[NUMBER_OF_MONSTER_TYPES];
static bool s_deployed[NUMBER_OF_MONSTER_TYPES];	// (topped up to max; removed ones keep their min of 0)

enum { TOP_UP_EVERY = 15 * TICKS_PER_SECOND, END_DELAY = 3 * TICKS_PER_SECOND };
// N64: at most this many aliens at once (the rounds' numbers come to 30 and
// more, which the N64's game logic can't keep up with; under the 20 paths there
// are for them to walk, dynamic_limits.cpp), and at most this many
// bodies lying about (each is a sprite to sort and draw): past it, the oldest
// is cleared
enum { MAX_ALIVE = 16, MAX_CORPSES = 8 };
static short s_bodies[32]; static int32 s_body_tick[32]; static int s_nbodies;	// aliens killed: their objects and when, oldest first
static std::vector<int32> s_item_seen;	// per object slot: the tick its dropped alien weapon was first seen (0: none)
void n64_survival_forget() { std::vector<int32>().swap(s_item_seen); }	// a game has ended

// the waves, from a file for each game (wave-editor.bat edits them). The aliens'
// graphics and sounds are loaded with the level
#ifdef N64_GAME_INF
#define WAVES "survival_waves_inf.h"
#else
#define WAVES "survival_waves_m2.h"
#endif
#define TIMES(first, every)
#define HEALTH(round, item)
#define WAVE(round, alien, keep, top) { round, alien, keep, top },
static const struct { int8 round; int16 type; int8 keep, top; } k_waves[] = {
#include WAVES
};
#undef WAVE
#undef HEALTH
#define WAVE(round, alien, keep, top)
#define HEALTH(round, item) { round, item },
static const struct { int8 round; int16 item; } k_health[] = {
#include WAVES
	{ 0, NONE }	// (a game without any)
};
#undef HEALTH
#undef TIMES
#define HEALTH(round, item)
#define TIMES(first, every) first, every
static const int k_times[2] = {
#include WAVES
};
#undef TIMES
#undef HEALTH
#undef WAVE
#define COUNT(a) ((int) (sizeof a / sizeof a[0]))

void n64_survival_mark_collections()
{
	if (!n64_survival_active) return;
	for (auto &w : k_waves) mark_monster_collections(w.type, true);
}
void n64_survival_load_sounds()
{
	if (!n64_survival_active) return;
	for (auto &w : k_waves) load_monster_sounds(w.type);
}

// Before the level's objects are placed: no aliens or health from the map's
// own placement (Survival places them), and the aliens' behaviour as Survival
// has it.
void n64_survival_level_setup()
{
	if (!n64_survival_active) return;
	s_score = 0; s_finished = false; s_finished_at = 0; s_nbodies = 0;
	s_item_seen.clear();
	for (int t = 0; t < NUMBER_OF_MONSTER_TYPES; t++) { s_min[t] = s_max[t] = 0; s_deployed[t] = false; }

	object_frequency_definition *item_place = get_placement_info();	// items first, then monsters (placement.cpp)
	object_frequency_definition *mon_place = item_place + MAXIMUM_OBJECT_TYPES;
	for (int it = _i_energy_powerup; it <= _i_triple_energy_powerup; it++) {
		item_place[it].initial_count = item_place[it].minimum_count = 0;
		item_place[it].maximum_count = -1; item_place[it].random_count = 0; item_place[it].random_chance = 0;
	}
	for (int t = 1; t < NUMBER_OF_MONSTER_TYPES; t++) {
		mon_place[t].initial_count = mon_place[t].minimum_count = mon_place[t].maximum_count = 0;
		mon_place[t].random_count = 0; mon_place[t].random_chance = 0;
	}

	// S'pht'Kr that attack rather than wait
	for (int16 t : { (int16) _monster_defender_minor, (int16) _monster_defender_major }) {
		monster_definition *d = get_monster_definition_external(t);
		d->flags |= _monster_attacks_immediately; d->flags &= ~_monster_waits_with_clear_shot;
	}
	// no promotion or demotion: every alien stays the kind it was made
	for (int t = 0; t < NUMBER_OF_MONSTER_TYPES; t++)
		get_monster_definition_external(t)->flags &= ~(_monster_major | _monster_minor);
	// their hate on the players (and the players' allies), not each other
	const int16 haters[] = {
		_monster_defender_minor, _monster_defender_major, _civilian_assimilated, _monster_sewage_yeti, _monster_water_yeti,
		_monster_lava_yeti, _monster_mother_of_all_hunters, _monster_fighter_minor, _monster_fighter_major,
		_monster_fighter_minor_projectile, _monster_fighter_major_projectile, _monster_compiler_minor, _monster_compiler_major,
		_monster_compiler_minor_invisible, _monster_compiler_major_invisible, _monster_tiny_fighter, _monster_tiny_yeti,
		_monster_hummer_big_minor, _monster_hummer_big_major, _civilian_fusion_assimilated,
		_monster_hummer_minor, _monster_hummer_major, _monster_cyborg_minor, _monster_cyborg_major, _monster_cyborg_flame_minor,
		_monster_cyborg_flame_major, _monster_hunter_minor, _monster_hunter_major, _monster_trooper_minor, _monster_trooper_major };
	for (int i = 0; i < COUNT(haters); i++) {
		monster_definition *d = get_monster_definition_external(haters[i]);
		d->enemies = _class_player;
		if (haters[i] != _monster_defender_minor && haters[i] != _monster_defender_major && haters[i] != _civilian_assimilated && haters[i] != _civilian_fusion_assimilated)
			d->enemies |= _class_human_civilian | _class_madd | _class_possessed_hummer | _class_tick | _class_yeti;
	}
	for (int16 t : { (int16) _monster_sewage_yeti, (int16) _monster_water_yeti, (int16) _monster_lava_yeti })
		get_monster_definition_external(t)->enemies |= _class_fighter | _class_trooper | _class_hunter | _class_enforcer | _class_juggernaut;
}

// ---- the speed test (N64_SURVIVAL_SPEED_TEST)
// Player 1's start. The spot to measure: its polygon, x, y and facing, as the
// overlay shows them at "FPS" (n64_where_text): the user's laggy corner. NONE: the map's first start.
static const struct { short polygon, x, y, facing; } k_test_spot = { 61, 23296, -3841, 203 };
void n64_survival_test_start(short player_index, object_location *location)
{
	if (!N64_SURVIVAL_SPEED_TEST || !n64_survival_active || player_index != 0) return;
	if (k_test_spot.polygon == NONE) { get_player_starting_location_and_facing(NONE, 0, location); return; }
	world_point2d spot = { k_test_spot.x, k_test_spot.y };	// (another map, from the level select: its own start)
	if (k_test_spot.polygon >= dynamic_world->polygon_count || !point_in_polygon(k_test_spot.polygon, &spot)) return;
	location->p.x = k_test_spot.x; location->p.y = k_test_spot.y; location->p.z = 0;	// (on the floor)
	location->polygon_index = k_test_spot.polygon;
	location->yaw = k_test_spot.facing; location->pitch = 0; location->flags = 0;
}
// the overlay's line: player 1's polygon, x, y, facing and up/down look
extern "C" void n64_where_text(char *out, int size);
void n64_where_text(char *out, int size)
{
	*out = 0;
	if (!N64_SURVIVAL_SPEED_TEST || !n64_survival_active || !dynamic_world || dynamic_world->player_count < 1) return;
	const player_data *pl = get_player_data(0);
	snprintf(out, size, "at p%d x%d y%d f%d e%d", (int) get_object_data(pl->object_index)->polygon,
		(int) pl->location.x, (int) pl->location.y, (int) pl->facing, (int) pl->elevation);
}

// the same for the figures sent to the PC, in any game: level, tick, players, player 1's place, aliens (awake/all)
extern "C" void n64_usb_where(char *out, int size);
void n64_usb_where(char *out, int size)
{
	*out = 0;
	if (!dynamic_world || dynamic_world->player_count < 1) return;
	const player_data *pl = get_player_data(0);
	int all = 0, awake = 0;
	for (short i = 0; i < MAXIMUM_MONSTERS_PER_MAP; i++) {
		const monster_data *m = &monsters[i];
		if (!SLOT_IS_USED(m) || MONSTER_IS_PLAYER(m)) continue;
		all++; if (MONSTER_IS_ACTIVE(m)) awake++;
	}
	snprintf(out, size, "L%d t%d n%d p%d x%d y%d f%d e%d al%d/%d", (int) dynamic_world->current_level_number, (int) dynamic_world->tick_count,
		(int) dynamic_world->player_count, (int) get_object_data(pl->object_index)->polygon,
		(int) pl->location.x, (int) pl->location.y, (int) pl->facing, (int) pl->elevation, awake, all);
}

// ---- placing things
static bool polygon_has_object_kind(const polygon_data *p, int kind_mask)
{
	for (short o = p->first_object; o != NONE; ) {
		object_data *obj = get_object_data(o);
		if (kind_mask & (1 << GET_OBJECT_OWNER(obj))) return true;
		o = obj->next_object;
	}
	return false;
}
static bool place_ok_for_monster(short pi, short type)
{
	polygon_data *p = get_polygon_data(pi);
	if (p->type == _polygon_is_monster_impassable || p->type == _polygon_is_platform || p->type == _polygon_is_teleporter) return false;
	const monster_definition *d = get_monster_definition_external(type);
	if (p->area < (int32) d->radius * d->radius * 4) return false;	// too small
	if (d->height > p->ceiling_height - p->floor_height) return false;
	return !polygon_has_object_kind(p, (1 << _object_is_monster) | (1 << _object_is_projectile) | (1 << _object_is_effect));
}
// walking polygon to polygon from a player towards a point: blocked by a solid line?
static bool line_blocked(short from_poly, world_point2d from, world_point2d to, short dest_poly)
{
	short pi = from_poly;
	for (int guard = 0; guard < 256; guard++) {
		if (pi == dest_poly) return false;
		const short li = find_line_crossed_leaving_polygon(pi, &from, &to);
		if (li == NONE) return true;
		line_data *l = get_line_data(li);
		if (LINE_IS_SOLID(l)) return true;
		pi = l->clockwise_polygon_owner == pi ? l->counterclockwise_polygon_owner : l->clockwise_polygon_owner;
		if (pi == NONE) return true;
	}
	return true;
}
static bool seen_by_a_player(short pi)
{
	const polygon_data *p = get_polygon_data(pi);
	for (short i = 0; i < dynamic_world->player_count; i++) {
		player_data *pl = get_player_data(i);
		if (PLAYER_IS_DEAD(pl)) continue;
		object_data *o = get_object_data(pl->object_index);
		world_point2d from = { o->location.x, o->location.y };
		if (!line_blocked(o->polygon, from, p->center, pi)) return true;
	}
	return false;
}
static void place_monster(short type)
{
	if (N64_SURVIVAL_SPEED_TEST > 1) return;	// (an empty map, the same each time)
	if (dynamic_world->polygon_count <= 0) return;
	for (int tries = 0; tries < 10; tries++) {
		const short pi = (short) (global_random() % dynamic_world->polygon_count);
		if (!place_ok_for_monster(pi, type)) continue;
		const polygon_data *p = get_polygon_data(pi);
		object_location loc = {};
		loc.p.x = p->center.x; loc.p.y = p->center.y; loc.p.z = 0;	// (on the floor)
		loc.polygon_index = pi;
		const short mi = new_monster(&loc, type);
		if (mi == NONE) return;
		monster_data *m = get_monster_data(mi);
		SET_OBJECT_INVISIBILITY(get_object_data(m->object_index), true);	// so it teleports in
		activate_monster(mi);
		return;
	}
}
static void place_powerup(short item_type)
{
	if (dynamic_world->polygon_count <= 0) return;
	for (int tries = 0; tries < 10; tries++) {
		const short pi = (short) (global_random() % dynamic_world->polygon_count);
		polygon_data *p = get_polygon_data(pi);
		if (p->type == _polygon_is_item_impassable || p->type == _polygon_is_monster_impassable ||
			p->type == _polygon_is_platform || p->type == _polygon_is_teleporter) continue;
		if (polygon_has_object_kind(p, 1 << _object_is_item)) continue;
		if (seen_by_a_player(pi)) continue;
		object_location loc = {};
		loc.p.x = p->center.x; loc.p.y = p->center.y; loc.p.z = 0;
		loc.polygon_index = pi;
		new_item(&loc, item_type);
		return;
	}
}
static int count_alive(short type)
{
	int n = 0;
	for (short i = 0; i < MAXIMUM_MONSTERS_PER_MAP; i++) {	// (the list itself: get_monster_data stops the game on an empty slot)
		const monster_data *m = &MonsterList[i];
		if (SLOT_IS_USED(m) && m->type == type) n++;
	}
	return n;
}
static int count_aliens()
{
	int n = 0;
	for (short i = 0; i < MAXIMUM_MONSTERS_PER_MAP; i++) {
		const monster_data *m = &MonsterList[i];
		if (SLOT_IS_USED(m) && !MONSTER_IS_PLAYER(m)) n++;
	}
	return n;
}
// bodies over the limit: removed, oldest first. An alien still dying waits its
// turn in the list without holding up the ones after it (one that never became
// a body stopped all clearing, and they piled up); one whose object is gone,
// or has gone to something else since, leaves the list
static void clear_bodies()
{
	int n = 0, bodies = 0;
	for (int i = 0; i < s_nbodies; i++) {
		const short o = s_bodies[i];
		if (o < 0 || o >= (short) ObjectList.size()) continue;
		const object_data *obj = &ObjectList[o];
		if (!SLOT_IS_USED(obj)) continue;
		bool again = false;	// (the same object further on: a later alien's)
		for (int k = i + 1; k < s_nbodies; k++) if (s_bodies[k] == o) again = true;
		if (again) continue;
		const bool body = GET_OBJECT_OWNER(obj) == _object_is_garbage;	// (turn_object_to_shit)
		if (!body) {
			if (GET_OBJECT_OWNER(obj) != _object_is_monster || obj->permutation < 0 || obj->permutation >= MAXIMUM_MONSTERS_PER_MAP) continue;
			const monster_data *m = &MonsterList[obj->permutation];
			if (!SLOT_IS_USED(m) || m->object_index != o || !MONSTER_IS_DYING(m)) continue;
		}
		bodies += body;
		s_bodies[n] = o; s_body_tick[n] = s_body_tick[i]; n++;
	}
	s_nbodies = n;
	for (int i = 0; i < s_nbodies && bodies > MAX_CORPSES; ) {
		if (GET_OBJECT_OWNER(&ObjectList[s_bodies[i]]) != _object_is_garbage) { i++; continue; }
		remove_map_object(s_bodies[i]);	// (the map's count of bodies: n64_survival_tick)
		bodies--; s_nbodies--;
		memmove(s_bodies + i, s_bodies + i + 1, (s_nbodies - i) * sizeof s_bodies[0]);
		memmove(s_body_tick + i, s_body_tick + i + 1, (s_nbodies - i) * sizeof s_body_tick[0]);
	}
}
// dropped alien weapons (the Pfhor's, left where they fell): cleared a minute
// after they're first seen on the floor
enum { ITEM_LIFE = 60 * TICKS_PER_SECOND };
static void clear_dropped_weapons()
{
	const int32 now = dynamic_world->tick_count;
	if (s_item_seen.size() != ObjectList.size()) s_item_seen.assign(ObjectList.size(), 0);
	for (size_t i = 0; i < ObjectList.size(); i++) {
		object_data *o = &ObjectList[i];
		if (!SLOT_IS_USED(o) || GET_OBJECT_OWNER(o) != _object_is_item || o->permutation != _i_alien_shotgun || OBJECT_IS_INVISIBLE(o)) {
			s_item_seen[i] = 0; continue;
		}
		if (!s_item_seen[i]) { s_item_seen[i] = now ? now : 1; continue; }
		if (now - s_item_seen[i] >= ITEM_LIFE) {
			remove_map_object((short) i);
			object_was_just_destroyed(_object_is_item, _i_alien_shotgun);
			s_item_seen[i] = 0;
		}
	}
}
static void top_up()
{
	for (int t = 1; t < NUMBER_OF_MONSTER_TYPES; t++) {
		if (s_min[t] <= 0) continue;
		const int want = s_deployed[t] ? s_max[t] : s_min[t];
		for (int k = count_alive(t); k < want && count_aliens() < MAX_ALIVE; k++) place_monster(t);
	}
}
// a round starts: what's kept up from now on, only what its own lines say
static void launch_round(int r)
{
	for (int t = 0; t < NUMBER_OF_MONSTER_TYPES; t++) { s_min[t] = 0; s_deployed[t] = false; }
	for (auto &w : k_waves)
		if (w.round == r) { s_min[w.type] = w.keep; s_max[w.type] = w.top; s_deployed[w.type] = true; }
	for (auto &h : k_health) if (h.round == r) place_powerup(h.item);
}

// once a game tick (marathon2.cpp's update_world)
void n64_survival_tick()
{
	if (!n64_survival_active) return;
	const int32 t = dynamic_world->tick_count;
	if (!s_finished) {
		bool anyone = false;	// alive
		for (short i = 0; i < dynamic_world->player_count; i++) if (!PLAYER_IS_DEAD(get_player_data(i))) anyone = true;
		if (!anyone) { s_finished = true; s_finished_at = t; return; }
		const int first = k_times[0] * TICKS_PER_SECOND, every = k_times[1] * TICKS_PER_SECOND;
		if (t == first) launch_round(1);
		else if (t > first && t % every == 0 && t / every + 1 <= k_waves[COUNT(k_waves) - 1].round) launch_round(t / every + 1);	// (in order in the file)
		if (t % TOP_UP_EVERY == 1) top_up();
		if (t % TICKS_PER_SECOND == 0) {
			clear_bodies(); clear_dropped_weapons();
			// the map's count of bodies, from the bodies there are: it crept up over
			// a long game (90 counted, a dozen there), and at its limit with none
			// on the map the search for one to remove never ends
			short n = 0;
			for (size_t i = 0; i < ObjectList.size(); i++) if (SLOT_IS_USED(&ObjectList[i]) && GET_OBJECT_OWNER(&ObjectList[i]) == _object_is_garbage) n++;
			dynamic_world->garbage_object_count = n;
		}
	}
}
// an alien hurt by a player: the damage counts (only what it had left, at the kill)
void n64_survival_monster_damaged(short monster_index, short aggressor_index, int damage)
{
	if (!n64_survival_active || s_finished || aggressor_index == NONE) return;
	monster_data *m = get_monster_data(monster_index);
	if (MONSTER_IS_PLAYER(m)) return;
	if (!MONSTER_IS_PLAYER(get_monster_data(aggressor_index))) return;
	int amt = damage;
	if (m->vitality < 0) amt += m->vitality;
	if (amt > 0 && (s_score += amt) >= N64_CHEAT_SCORE) n64_survival_scored();	// (Unlimited Ammo is theirs)
}
// one killed: another of its kind on the way, if that kind is still kept up
void n64_survival_monster_killed(short monster_index)
{
	if (!n64_survival_active || s_finished) return;
	monster_data *m = get_monster_data(monster_index);
	if (MONSTER_IS_PLAYER(m)) return;
	const short type = m->type;
	if (s_nbodies < (int) (sizeof s_bodies / sizeof s_bodies[0])) {	// (cleared later)
		s_bodies[s_nbodies] = m->object_index; s_body_tick[s_nbodies] = dynamic_world->tick_count; s_nbodies++;
	}
	if (type > 0 && type < NUMBER_OF_MONSTER_TYPES && s_min[type] > 0 && count_alive(type) - 1 < s_min[type] &&
		count_aliens() - 1 < MAX_ALIVE) place_monster(type);
}
// players stay dead (no respawning); the game ends a moment after the last one falls
bool n64_survival_blocks_revive() { return n64_survival_active; }
bool n64_survival_over()
{
	return n64_survival_active && s_finished && dynamic_world->tick_count - s_finished_at >= END_DELAY;
}

// for the game over screen (menu_n64.cpp); nothing of it is shown while playing
int n64_survival_score() { return s_score; }
