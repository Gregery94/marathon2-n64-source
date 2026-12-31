// N64: Gun Game, a Versus game (the user's idea). Everyone starts with the best gun, as much ammunition as they can carry,
// and nothing else but their fists; each kill swaps it for the next one down. The last is fists alone: a kill with
// those wins. Whoever's killed with fists, whatever the other one's gun is, goes back a gun.
// No guns or ammunition on the map, and nobody runs out: with no spare left they're given it all again, or a slow
// match would leave everyone punching. To the rest of the game it's Every Man For Himself, with this on top.
#include "cseries.h"
#include "map.h"
#include "player.h"
#include "monsters.h"
#include "items.h"
#include "weapons.h"
#include "n64_gun_game.h"

bool n64_gun_game;
bool n64_gun_works_here(short weapon);	// weapons.cpp: these four
void n64_only_gun(short player_index, short weapon, bool two);
void n64_keep_gun_fed(short player_index, short weapon);
bool n64_gun_is_up(short player_index, short weapon);
bool ready_weapon(short player_index, short weapon_index);
enum { PLAYERS = 8, SHOWN = 5 * TICKS_PER_SECOND / 2 };
// best to worst. (Two magnums, not then one: a pair can't lose one of its guns while they're up)
static const struct { short weapon; bool two; const char *name, *brief; } k_guns[] = {
	{ _weapon_missile_launcher, false, "ROCKET LAUNCHER", "ROCKETS" },
	{ _weapon_alien_shotgun, false, "ALIEN GUN", "ALIEN GUN" },
#ifndef N64_GAME_M1	// (it has none)
	{ _weapon_shotgun, true, "TWO SHOTGUNS", "SHOTGUNS" },
#endif
	{ _weapon_assault_rifle, false, "ASSAULT RIFLE", "RIFLE" },
	{ _weapon_plasma_pistol, false, "FUSION PISTOL", "F. PISTOL" },
	{ _weapon_flamethrower, false, "FLAMETHROWER", "FLAMER" },
	{ _weapon_pistol, true, "TWO MAGNUMS", "MAGNUMS" },
	{ _weapon_fist, false, "FISTS", "FISTS" } };
static int g_done[PLAYERS];	// guns they've finished with
static short g_has[PLAYERS];	// the one they were last given; NONE: not since they were born
static bool g_raise[PLAYERS], g_punched[PLAYERS], g_back[PLAYERS];	// it isn't in their hands yet; they've been set back; and are told so, with the gun they're given next
static int32 g_said[PLAYERS], g_won_at; static short g_winner;

// the ones that work here (no air: only some do)
static int guns_here(const int *&which)
{
	static int list[sizeof k_guns / sizeof k_guns[0]]; int n = 0;
	for (int i = 0; i < (int) (sizeof k_guns / sizeof k_guns[0]); i++) if (k_guns[i].weapon == _weapon_fist || n64_gun_works_here(k_guns[i].weapon)) list[n++] = i;
	which = list;
	return n;
}
int n64_gun_game_guns() { const int *w; return guns_here(w); }
int n64_gun_game_gun(short player) { return player < 0 || player >= PLAYERS ? 1 : MIN(g_done[player] + 1, n64_gun_game_guns()); }
static int gun_of(short player) { const int *w; const int n = guns_here(w); return w[MIN(g_done[player], n - 1)]; }

void n64_gun_game_start()
{
	for (int i = 0; i < PLAYERS; i++) { g_done[i] = 0; g_has[i] = NONE; g_raise[i] = g_punched[i] = g_back[i] = false; g_said[i] = -SHOWN; }
	g_winner = NONE; g_won_at = 0;
}
static void give(short player)
{
	const auto &g = k_guns[gun_of(player)];
	n64_only_gun(player, g.weapon, g.two);
	g_back[player] = g_punched[player]; g_punched[player] = false;
	g_has[player] = g.weapon; g_raise[player] = true; g_said[player] = dynamic_world->tick_count;
}
void n64_gun_game_born(short player)
{
	get_player_data(player)->items[_i_knife] = 2;	// (a fist each)
	process_new_item_for_reloading(player, _i_knife);
	if (player < PLAYERS) give(player);
}
void n64_gun_game_killed(short victim, short aggressor, short damage_type)
{
	if (g_winner != NONE || aggressor == NONE || aggressor == victim || aggressor >= PLAYERS || victim >= PLAYERS) return;
	const bool fists = damage_type == _damage_fist;
	if (fists && g_done[victim] > 0) { g_done[victim]--; g_punched[victim] = true; }
	// (a rocket still on its way when they got to the last one doesn't win)
	const bool last = g_done[aggressor] >= n64_gun_game_guns() - 1;
	if (last && !fists) return;
	g_done[aggressor]++; g_punched[aggressor] = false;
	if (last) { g_winner = aggressor; g_won_at = dynamic_world->tick_count; }
}
void n64_gun_game_tick()
{
	if (!n64_gun_game) return;
	for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) {
		if (PLAYER_IS_DEAD(get_player_data(i))) { g_raise[i] = false; continue; }
		// (not as they kill: the gun it's taken from is in the middle of its shot)
		if (k_guns[gun_of(i)].weapon != g_has[i]) give(i);
		const short w = g_has[i];
		n64_keep_gun_fed(i, w);
		// (the gun going down, empty, picks the fists for them)
		if (g_raise[i]) { if (n64_gun_is_up(i, w)) g_raise[i] = false; else ready_weapon(i, w); }
	}
	// won: two seconds to see it, as at a kill limit
	if (g_winner != NONE && dynamic_world->game_information.game_time_remaining > 2 * TICKS_PER_SECOND) dynamic_world->game_information.game_time_remaining = 2 * TICKS_PER_SECOND;
}
long n64_gun_game_ranking(short player, short kills) { return player < PLAYERS ? g_done[player] * 1000L + MIN((int) kills, 999) : 0; }	// (as far down: who's killed more)
// sdl2-n64: what to say on their view, on one line or two (*second), and how many steps ago; null: nothing
extern "C" const char *n64_gun_game_note(int player, int full, const char **second, int *age)
{
	static char a[40], b[40];
	*second = nullptr;
	if (!n64_gun_game || !dynamic_world || player < 0 || player >= MIN(dynamic_world->player_count, PLAYERS)) return nullptr;
	const int32 now = dynamic_world->tick_count;
	if (g_winner != NONE) {
		*age = 0;
		if (g_winner == player) return "YOU WIN";
		snprintf(a, sizeof a, full ? "%s WINS" : "%s", get_player_data(g_winner)->name);
		for (char *c = a; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
		if (!full) *second = "WINS";
		return a;
	}
	if (PLAYER_IS_DEAD(get_player_data(player)) || now - g_said[player] < 0 || now - g_said[player] >= SHOWN) return nullptr;
	*age = now - g_said[player];
	const auto &g = k_guns[gun_of(player)];
	snprintf(b, sizeof b, "%s %d/%d", full ? g.name : g.brief, n64_gun_game_gun(player), n64_gun_game_guns());
	if (!g_back[player]) return b;
	*second = b;
	return full ? "SET BACK A GUN" : "SET BACK";
}
