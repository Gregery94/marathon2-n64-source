// N64: Infection, a Versus game (the user's idea). Everyone starts a survivor; ten seconds in, one of them, at random,
// drops dead and comes back a zombie: fists only, but a punch kills,
// a third of the others' health (as fast as them: a third faster was too strong), and everyone's on their motion sensor wherever they are.
// Whoever a zombie kills comes back as one. It's over when there's nobody left, or at the time limit.
// Survivors can't hurt each other, nor zombies.
// INFECTION - FAT KID (the user's idea too): the first zombie is the Fat Kid: slow, wide, and nothing hurts him but a
// punch in the back; he's the Fat Kid again when he comes back. The other zombies are much faster, and any hit kills them.
// PREDATOR (the user's idea as well): everyone has one life. After the countdown one of them, two when there are
// six or more, comes back a predator: invisible, seeing with Hypervision, fast, with an alien gun that never runs out, and
// on nobody's motion sensor. Left alone for three seconds it heals, so it's one to finish off. Over when either side's gone; the survivors win at the time limit. The dead watch somebody else
// To the rest of the game it's Every Man For Himself, with this on top. Who's a zombie is their team.
#include "cseries.h"
#include "map.h"
#include "player.h"
#include "monsters.h"
#include "items.h"
#include "weapons.h"
#include "platforms.h"
#include "n64_infection.h"
#include "n64_gun_game.h"

bool n64_infection, n64_fat_kid, n64_predator;
int n64_bots_skill();	// bots_n64.cpp
extern "C" int n64_is_bot(int player);	// bots_n64.cpp
extern "C" int sdl_n64_pad_state(int port, uint32_t *buttons, int *sx, int *sy);	// sdl2-n64
extern int n64_player_port[8];	// vbl.cpp
// its health: about two bars; more against survivors who shoot better, three at most (tried between bots: they win about two in three, which the user does not mind; on Easy more)
#ifdef N64_GAME_M1	// (its survivors' guns are weaker, its arenas more closed in: about half)
static const short k_energy[] = { 80, 150, 175, 225 };
#else
static const short k_energy[] = { 150, 300, 350, 450 };
#endif
static int predator_energy() { return k_energy[MIN(3, MAX(0, n64_bots_skill()))]; }
bool ready_weapon(short player_index, short weapon_index);	// weapons.cpp
void n64_endless_alien_gun(short player_index);	// weapons.cpp
enum { PLAYERS = 8, ENERGY = 50, TWO_FROM = 6, PUNCH = 4, HEALS_AFTER = 3 * TICKS_PER_SECOND, HEALS_EVERY = 3, SHOWN = 4 * TICKS_PER_SECOND, COUNTDOWN = 10 * TICKS_PER_SECOND, HEAD_START = 2 * TICKS_PER_SECOND, LIFT_STAYS = 5 * TICKS_PER_SECOND };	// (energy: of 150. Punch: a predator's, times anyone's: the user's idea. Head start: the first zombie, just born, can't bite yet: it may be next to somebody)
static bool g_bitten[PLAYERS];	// killed by a zombie: comes back as one
static int g_lived[PLAYERS];	// ticks
static bool g_risen[PLAYERS], g_out[PLAYERS]; static short g_second, g_had[PLAYERS]; static int32 g_hurt_at[PLAYERS];	// the first zombies: back again; Predator: dead for good, and the other one
static bool g_vision[PLAYERS];	// a zombie's Hypervision is on
static short g_first, g_last; static int32 g_first_at, g_born_at, g_last_at;	// the first zombie (NONE: still counting down), when it died and was born; the last survivor, and since when
static int32 g_lift_up;	// how long Lack of Vision's lift has been at the top

void n64_infection_start(int players, int *colours)
{
	memset(g_bitten, 0, sizeof g_bitten); memset(g_lived, 0, sizeof g_lived); memset(g_vision, 0, sizeof g_vision);
	memset(g_risen, 0, sizeof g_risen); memset(g_out, 0, sizeof g_out); g_second = NONE;
	g_last_at = g_first_at = g_born_at = g_lift_up = 0; g_last = g_first = NONE;
	// the zombies' suit isn't for survivors: whoever had it gets one nobody has (of eight players, two share one)
	for (int i = 0; i < players; i++) if (colours[i] == N64_ZOMBIE_TEAM) {
		int c = N64_ZOMBIE_TEAM + 1;
		for (int k = 1; k < PLAYERS; k++) { bool used = false; for (int q = 0; q < players; q++) used |= colours[q] == k; if (!used) { c = k; break; } }
		colours[i] = c;
	}
}
// The countdown's over: one of the living, at random. Killed by nothing (green over their view), and bitten: they come back as a zombie
static short turn_one()
{
	short who[PLAYERS]; int n = 0;
	for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) if (!PLAYER_IS_DEAD(get_player_data(i))) who[n++] = i;
	if (!n) return NONE;	// (nobody just now: the next step)
	const short player = who[(machine_tick_count() * 2654435761u >> 8) % (uint32) n];
	damage_definition d = { _damage_hunter_bolt, 0, 1000, 0, FIXED_ONE };
	damage_player(get_player_data(player)->monster_index, NONE, NONE, &d, NONE);
	if (!PLAYER_IS_DEAD(get_player_data(player))) return NONE;
	g_bitten[player] = true;
	return player;
}
static void turn_somebody()
{
	const short player = turn_one();
	if (player == NONE) return;
	if (n64_predator && dynamic_world->player_count >= TWO_FROM) g_second = turn_one();
	g_first = player; g_first_at = dynamic_world->tick_count;
}
// The first zombie comes back by itself: nobody has to wait for them to press the button
bool n64_infection_rises(short player) { return n64_infection && player != NONE && (player == g_first || player == g_second) && !g_risen[player]; }
bool n64_infection_out(short player) { return n64_infection && n64_predator && player < PLAYERS && g_out[player]; }
// Who someone who's out can watch: the living of their own side
static short g_watch[PLAYERS]; static int g_watch_held[4];
static bool can_watch(short player, short who) { return who >= 0 && who != player && who < dynamic_world->player_count && n64_zombie(who) == n64_zombie(player) && !PLAYER_IS_DEAD(get_player_data(who)); }
static short watch_from(short player, short who, int way)	// the next after `who`; NONE: nobody
{
	const int n = dynamic_world->player_count;
	for (int k = 1; k <= n; k++) if (const short i = (short) (((who + k * way) % n + n) % n); can_watch(player, i)) return i;
	return NONE;
}
short n64_infection_watched(short player)
{
	if (!n64_infection_out(player) || dynamic_world->tick_count < get_player_data(player)->ticks_at_death + 3 * TICKS_PER_SECOND) return NONE;	// (their own end first)
	if (can_watch(player, g_watch[player])) return g_watch[player];	// (the one they picked)
	const short next = watch_from(player, g_watch[player], 1);
	if (next != NONE) return g_watch[player] = next;
	for (short i = 0; i < dynamic_world->player_count; i++) if (!PLAYER_IS_DEAD(get_player_data(i))) return i;	// (nobody left on their side: it's over)
	return NONE;
}
int n64_infection_watch_choices(short player)
{
	int n = 0;
	for (short i = 0; i < dynamic_world->player_count; i++) n += can_watch(player, i);
	return n;
}
// Left and right (D-pad, C buttons or stick): the one before and the next of their side (the user's idea)
void n64_infection_watch_next(short player, int way)
{
	const short now = n64_infection_watched(player), to = now == NONE ? (short) NONE : watch_from(player, now, way);
	if (to != NONE) g_watch[player] = to;
}
void n64_infection_watch_buttons(short player)
{
	uint32_t b; int sx, sy;
	if (player >= 4 || n64_is_bot(player) || !sdl_n64_pad_state(n64_player_port[player], &b, &sx, &sy)) return;
	const int was = g_watch_held[player], far = was ? 20 : 40;	// (the stick: well over, and back before it counts again)
	const int way = b & (64 | 4096) || sx < -far ? -1 : b & (128 | 8192) || sx > far ? 1 : 0;	// (N64_PAD_DL, CL; DR, CR)
	g_watch_held[player] = way;
	if (way && way != was) n64_infection_watch_next(player, way);
}
// Lack of Vision's lift is worked by a switch on it, and stayed up: a survivor there was out of every zombie's reach
// for good (the user saw it). Here it comes down again by itself
static bool that_lift(short i)
{
	const platform_data *l = get_platform_data(i);
	return PLATFORM_COMES_FROM_FLOOR(l) && PLATFORM_IS_INITIALLY_CONTRACTED(l) && PLATFORM_DEACTIVATES_AT_EACH_LEVEL(l) && !strcmp(static_world->level_name, "Lack of Vision");
}
// ...all the way: its switch does nothing while it moves (platforms.cpp). Shot again on the way down it stopped, and once more
// and it went back up, so whoever was on it never came down (the user's find)
bool n64_infection_holds_lift(short platform) { return n64_infection && PLATFORM_IS_ACTIVE(get_platform_data(platform)) && that_lift(platform); }
static void lower_lift()
{
	for (short i = 0; i < dynamic_world->platform_count; i++) {
		if (!that_lift(i)) continue;
		platform_data *l = get_platform_data(i);
		if (PLATFORM_IS_ACTIVE(l) || !PLATFORM_IS_FULLY_EXTENDED(l)) g_lift_up = 0;
		else if (++g_lift_up >= LIFT_STAYS) { g_lift_up = 0; try_and_change_platform_state(i, true); }
	}
}
bool n64_is_fat_kid(const player_data *p) { return n64_infection && n64_fat_kid && g_born_at && g_first != NONE && p == get_player_data(g_first); }
// whoever's at `from` is behind them: in the third of a circle at their back
bool n64_at_the_back_of(const player_data *p, const world_point3d *from)
{
	return abs(NORMALIZE_ANGLE(arctangent(from->x - p->location.x, from->y - p->location.y) - p->facing) - HALF_CIRCLE) < FULL_CIRCLE / 6;
}
float n64_infection_speed(short player) { return n64_predator ? (n64_zombie(player) ? 1.15f : 1.f) : !n64_fat_kid || !n64_zombie(player) ? 1.f : n64_is_fat_kid(get_player_data(player)) ? .75f : 1.4f; }
bool n64_zombie(short player) { return n64_infection && get_player_data(player)->team == N64_ZOMBIE_TEAM; }
bool n64_infection_enemies(const player_data *a, const player_data *b) { return (a->team == N64_ZOMBIE_TEAM) != (b->team == N64_ZOMBIE_TEAM); }

bool n64_infection_born(short player)
{
	player_data *p = get_player_data(player);
	if (player < PLAYERS && g_bitten[player]) { g_bitten[player] = false; p->team = p->color = N64_ZOMBIE_TEAM; g_risen[player] = true; if (player == g_first && !g_born_at) g_born_at = dynamic_world->tick_count; }
	if (p->team != N64_ZOMBIE_TEAM) return false;
	p->items[_i_knife] = 2;	// (a fist each, and up with them)
	process_new_item_for_reloading(player, _i_knife);
	if (n64_predator) {
		p->items[_i_alien_shotgun] = 1;
		process_new_item_for_reloading(player, _i_alien_shotgun);
		p->items[_i_missile_launcher] = 1;	// (the user's idea: the two rockets in it, and no more: it can't pick any up)
		process_new_item_for_reloading(player, _i_missile_launcher);
		ready_weapon(player, _weapon_alien_shotgun);
		p->suit_energy = predator_energy(); g_vision[player] = true;
		return true;
	}
	p->suit_energy = n64_is_fat_kid(p) ? PLAYER_MAXIMUM_SUIT_ENERGY : ENERGY;
	return true;
}
// a shotgun and a few shells for each survivor (the user's idea). Marathon 1 has no shotgun; Predator's survivors find theirs
void n64_infection_armed(short player)
{
#ifndef N64_GAME_M1
	enum { SPARE_PAIRS = 3 };	// (two shells each, and two in the gun)
	if (n64_predator) return;
	player_data *const p = get_player_data(player);
	p->items[_i_shotgun_magazine] = SPARE_PAIRS;
	p->items[_i_shotgun] = 1;
	process_new_item_for_reloading(player, _i_shotgun);
	ready_weapon(player, _weapon_shotgun);	// (in hand: with the pistol on its way up it wouldn't be)
#endif
}
int n64_infection_damage(short victim, short aggressor, int amount, short type)
{
	if (n64_predator && n64_zombie(victim) && n64_bots_skill() > 2) amount = (amount * 2 + 2) / 3;	// (they hardly ever miss, and three bars is all it can have)
	player_data *const v = get_player_data(victim);
	if (n64_is_fat_kid(v)) {	// (lava and crushers don't either)
		if (aggressor == NONE || type != _damage_fist || n64_zombie(aggressor) || !n64_at_the_back_of(v, &get_player_data(aggressor)->location)) return -1;
		return v->suit_energy + 1;
	}
	if (aggressor == NONE || aggressor == victim) return amount;
	if (n64_zombie(victim) == n64_zombie(aggressor) || dynamic_world->tick_count < g_born_at + HEAD_START) return -1;
	if (n64_predator && n64_zombie(aggressor) && type == _damage_fist) return amount * PUNCH;
	return !n64_predator && (n64_zombie(aggressor) || n64_fat_kid) ? MAX(amount, v->suit_energy + 1) : amount;
}
void n64_infection_killed(short victim, short aggressor)
{
	if (n64_predator) { if (victim < PLAYERS && g_first != NONE) g_out[victim] = true; return; }	// (before the countdown's over it doesn't count)
	if (victim < PLAYERS && aggressor != NONE && aggressor != victim && n64_zombie(aggressor) && !n64_zombie(victim)) g_bitten[victim] = true;
}
int n64_infection_survivors()
{
	int n = 0;
	for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) n += !n64_zombie(i) && !g_bitten[i] && !g_out[i];
	return n;
}
int n64_predators_left()
{
	int n = 0;
	for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) n += (n64_zombie(i) || g_bitten[i]) && !g_out[i];
	return n;
}
// No power-ups (the user's wish), but oxygen stays where there's no air: without it everyone suffocates in the end
bool n64_infection_leaves_out(short item)
{
	if (n64_gun_game && (get_item_kind(item) == _weapon || get_item_kind(item) == _ammunition)) return true;	// (Gun Game gives them out itself)
	return n64_infection && get_item_kind(item) == _powerup && !(item == _i_oxygen_powerup && static_world->environment_flags & _environment_vacuum);
}
int n64_infection_vision(short player)
{
	if (player >= PLAYERS || !n64_zombie(player)) return -1;
	g_vision[player] = !g_vision[player];
	get_player_data(player)->infravision_duration = g_vision[player] ? TICKS_PER_SECOND : 0;
	return g_vision[player];
}
void n64_infection_tick()
{
	if (!n64_infection) return;
	if (g_first == NONE && dynamic_world->tick_count >= COUNTDOWN) turn_somebody();
	lower_lift();
	int left = 0; short last = NONE;
	for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) {
		player_data *p = get_player_data(i);
		if (n64_predator && g_out[i]) continue;
		if (n64_zombie(i) && n64_predator) {
			if (PLAYER_IS_DEAD(p)) continue;
			g_lived[i]++;
			p->suit_energy = MIN(p->suit_energy, predator_energy());
			if (p->suit_energy < g_had[i]) g_hurt_at[i] = dynamic_world->tick_count;
			else if (p->suit_energy < predator_energy() && dynamic_world->tick_count - g_hurt_at[i] > HEALS_AFTER && dynamic_world->tick_count % HEALS_EVERY == 0) p->suit_energy++;
			g_had[i] = p->suit_energy;
			p->invisibility_duration = 20 * TICKS_PER_SECOND;	// (less than ten and it flickers)
			if (g_vision[i]) p->infravision_duration = TICKS_PER_SECOND;
			n64_endless_alien_gun(i);
		}
		else if (n64_zombie(i)) {
			if (p->suit_energy > ENERGY && !n64_is_fat_kid(p)) p->suit_energy = ENERGY;	// (rechargers don't help)
			if (g_vision[i]) p->infravision_duration = TICKS_PER_SECOND;	// (it counts down, and dying clears it)
		}
		else if (!g_bitten[i]) { left++; last = i; if (!PLAYER_IS_DEAD(p)) g_lived[i]++; }
	}
	if (left == 1 && g_last == NONE && g_first != NONE && dynamic_world->player_count > 2) { g_last = last; g_last_at = dynamic_world->tick_count; }
	// nobody: two seconds to see it, as at a kill limit
	if ((!left || (n64_predator && g_first != NONE && !n64_predators_left())) && dynamic_world->game_information.game_time_remaining > 2 * TICKS_PER_SECOND) dynamic_world->game_information.game_time_remaining = 2 * TICKS_PER_SECOND;
}
int n64_infection_lived(short player) { return player < PLAYERS ? g_lived[player] / TICKS_PER_SECOND : 0; }
int n64_infection_note(short player, int *age)
{
	const int32 now = dynamic_world->tick_count;
	if (g_first == NONE) { *age = 0; return 10 + (COUNTDOWN - now + TICKS_PER_SECOND - 1) / TICKS_PER_SECOND; }
	if (now - g_first_at < SHOWN) { *age = now - g_first_at; return (player == g_first || player == g_second ? 4 : 5) + (n64_fat_kid ? 3 : 0); }
	if (g_last == player && now - g_last_at < SHOWN) { *age = now - g_last_at; return 6; }
	return 0;
}

bool n64_predator_hurt(short player, bool still) { return n64_predator && n64_zombie(player) && get_player_data(player)->suit_energy < (still ? predator_energy() * 3 / 4 : predator_energy() * 2 / 5); }	// (time to get away; and for how long)
extern "C" int n64_infection_predators() { return !n64_predator ? 0 : g_second != NONE ? 2 : 1; }	// sdl2-n64: which words
