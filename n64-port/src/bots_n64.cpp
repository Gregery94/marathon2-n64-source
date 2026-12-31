/* Computer players in Versus (the user's wish). Each is an ordinary player: the
 * same weapons, health and speed, moved by the same action flags as a
 * controller's (n64_bot_flags, asked for by the game's step itself: the flags
 * queued ahead when the picture is slow would all be decided on one old view).
 * They see what's in front of them and not behind walls, aim at where a target
 * was a moment ago, with an error that wanders, and turn no faster than a stick
 * can. No auto-aim (weapons.cpp): tried for bullets, it changed nothing.
 *
 * Getting around: one search from the bot over the level's polygons (doors,
 * lifts and teleporters count as ways through) gives the distance to everything
 * at once; the goal with the most use for its distance is picked, about once a
 * second.
 *
 * Buttons (the user's ideas): something hanging over a lift that only a switch
 * moves is had by standing on it and hitting the switch with a grenade; a
 * switch that works a crushing floor is pressed while an enemy's on it. Both
 * are found in the map, not listed (find_buttons), and so are the shield
 * rechargers and the gaps a running jump gets over (find_jumps). */
#include "cseries.h"
#include "map.h"
#include "player.h"
#include "monsters.h"
#include "platforms.h"
#include "weapons.h"
#include "projectiles.h"
#include "items.h"
#include "media.h"
#include "lightsource.h"
#include "n64_bots.h"
#include "n64_infection.h"
#include "n64_gun_game.h"
#include <algorithm>
#include <math.h>
#include <stdlib.h>
#include <string.h>

bool ready_weapon(short player_index, short weapon_index);	// weapons.cpp
bool n64_weapon_usable(short player_index, short weapon_index);
bool n64_bot_shot_clear(short player_index, angle yaw, angle elevation, world_distance length);
int n64_bot_grenades(short player_index);
int n64_bot_grenade_ready(short player_index);
int n64_bot_fuse(short player_index);
void n64_bot_blast(short player_index);
int n64_bot_rocket_ready(short player_index);
int n64_bot_rounds_to_waste(short player_index);
int n64_bot_rifle_rounds(short player_index);
bool n64_player_is_shooting(short player_index);
bool n64_bot_reloading(short player_index);
bool n64_bot_grenade_hits(short player_index, short line_index);
bool n64_bot_grenade_would_hit(short player_index, short line_index, const world_point3d *feet, short polygon, world_distance eye, angle yaw, angle elevation);
short get_panel_class(short panel_type);	// devices.cpp

enum { PATH_MAX = 64, BLOCKED = 8, NO_ITEMS = 6, HISTORY = 16, PLAYERS = 8, BUTTONS = 16, CHARGERS = 8, JUMPS = 64, HOLDS = 16 };
enum { STEP = WORLD_ONE / 3, HEADROOM = 819, RADIUS = 256 };	// what a player can step up, needs to stand in, and their radius
enum { G_NONE, G_PATROL, G_ITEM, G_ENEMY, G_OBJECTIVE, G_BUTTON, G_CHARGE, G_CAMP, G_HOLD, G_MUSTER };

struct skill_t { int react, lag; float error; int turn, lead, slow_lead, strafe, remember; };	// ticks, ticks, angle units, units a tick, %, % (rockets, fusion bolts, flames), %, ticks
static const skill_t k_skill[4] = { { 24, 9, 10.f, 6, 0, 35, 35, 90 }, { 14, 6, 5.f, 9, 50, 75, 50, 150 }, { 7, 3, 2.5f, 12, 90, 100, 75, 240 },
	{ 1, 0, 0.f, 30, 100, 100, 90, 1000 } };	// (Rampant, the user's idea: it cheats, see cheat())

// Different characters, like Pac-Man's ghosts (the idea of someone watching the user's stream): drawn for each match, no
// two the same. They all aim and dodge as well as each other; it's what they're after that differs.
// Named after the comments over Bungie's weapon displays (game_window.cpp: "Ripley, the plasma pistol"), the user's idea; Boomer's the user's own
struct style_t {
	const char *name;
	float health, guns, chase, range;	// how much it wants health and rechargers, weapons and ammunition, and going after someone; how far off it likes to fight
	int brave, flee, remember, stalk, camp;	// goes after nobody with less health than that; with less than that health comes first even in a fight; % of the time it remembers where someone was; % of the times it follows someone unseen, and lies in wait at a recharger
	bool armed_first, roams;	// goes after nobody until it has three guns; keeps moving round the outside of the level
	bool overloads;	// charges the fusion pistol while nobody's about: for the big shot, or to blow up next to someone (the user's idea)
	short favourite; int lean;	// the gun it's named after (the user's idea): goes out of its way for it, and takes it over one that's a bit better there (k_worth, twice)
};
enum { STYLES = 6, PREDATOR = 0, ARNOLD, RIPLEY, JOHN, MAC };	// (k_style's order)
static const style_t k_style[STYLES + 1] = {
	{ "Predator", 1.f, 1.f, 1.7f, .85f, 40, 60, 170, 25, 0, false, false, false, _weapon_alien_shotgun, 6 },	// goes after people
	{ "Arnold", 1.f, 1.8f, .9f, 1.f, 50, 60, 100, 30, 30, true, false, false, _weapon_assault_rifle, 6 },	// guns first
	{ "Ripley", 1.7f, 1.f, .6f, 1.35f, 80, 90, 80, 40, 30, false, false, false, _weapon_plasma_pistol, 6 },	// stays alive
	{ "Romero", 1.3f, 1.1f, .6f, 1.2f, 50, 60, 80, 70, 100, false, false, false, _weapon_missile_launcher, 6 },	// lies in wait
	{ "Mac", 1.f, 1.f, .8f, 1.f, 40, 60, 90, 60, 0, false, true, false, _weapon_fist, 17 },	// never stands still
	{ "Boomer", 1.2f, 1.f, 1.f, 1.f, 40, 60, 100, 0, 0, false, false, true, NONE, 0 },	// explosives
	{ "Harry", 1.f, 1.f, 1.f, 1.f, 40, 60, 100, 40, 40, false, false, false, _weapon_pistol, 6 } };	// a bit of everything: the seventh, when there are that many

struct bot_t {
	int style;
	short hide;	// where he does that
	int grand;	// Boomer, once a match: 0 not yet, 1 keeping himself alive for the whole minute, 2 been
	int fuse; bool blow, bomb;	// Boomer: ticks till the held charge blows up (0: could start one, -1: can't); this one's for that; off to someone with it
	short path[PATH_MAX], path_n, path_at;
	int goal, goal_object;	// G_...; the item's object, or the player
	world_point2d goal_at; short goal_polygon;
	int think;	// ticks to the next search
	short target; int seen, unseen;	// the enemy; ticks in view, out of view
	world_point2d last_at; short last_polygon; int last_tick;	// where an enemy was last known to be
	float err_yaw, err_pitch, err_yaw_to, err_pitch_to; int err_ticks;
	int strafe, strafe_ticks, clear;	// -1 left, 1 right; the shot's free
	int lead_wall; world_point2d lead_at; int32 lead_z;	// a wall's in the way of where it would aim ahead; there
	int press_wait, wait, idle, still, dodge, dodge_dir, dead, alert, energy, no_chase;
	world_point2d still_at;
	struct { short a, b; int until; } blocked[BLOCKED]; int blocked_at;
	struct { short object; int until; } no_item[NO_ITEMS]; int no_item_at;
	int jump, jump_ticks; bool running, flew;	// the gap it's about to jump (-1: none), and how far it's got with that
	int charge_wait;
	int health[PLAYERS], saw[PLAYERS];	// what it thinks each of them has left, and what it last saw it at (-1: not in sight)
	int back, swing;	// fists: ticks of stepping back for a run at them, and of staying in and swinging where it couldn't get clear
	int under;	// ticks under a crusher that's closing
	int stalk_until, stalk_next;	// keeping an eye on someone who hasn't noticed it; not again before
	int fired, after;	// when it last pulled the trigger on someone; ticks it goes on after they're dead
	bool burning; int tide;	// in lava or goo, or about to be; how long it's waited for that to go down
	int saw_tick;	// when it last really saw or heard someone (Rampant always knows: last_tick)
	bool blasted;	// Rampant's Boomer: his free explosion's been
	int lob_long;	// ticks at that switch without a shot
	int wait_yaw;	// away from that lift
	int beside;	// waiting by a lift that's elsewhere (1), or on one (2): it can fight meanwhile
	bool rockets;	// Hard, and has one to spare for a jump
	bool stuck; int stuck_until;	// up on a lift only a switch brings down
	int meet, yield, queue; short yield_to;	// ticks up against a teammate coming the other way; of giving way to them, and to whom; of waiting for one at a recharger
	short flash_who; bool tracking; int flash_until; world_point3d flash_at;	// an invisible player it has noticed: who, still made out, how long it's worth firing at where they were, and where
	int camp, camp_until; short camp_polygon; world_point2d camp_at;	// lying in wait at a recharger: which + 1 (0: not), till when (0: no spot yet), and where
	short trail[4]; int trail_n;	// the rooms it was last in, the newest first
	struct { short polygon; int until; } deadly[8]; int deadly_at;	// where it was killed, and on the way there: rather another way for a while
	uint32 taste; int taste_until;	// 0: the shortest way; else which parts of the level it'd rather go round just now
	bool slinks;	// Predator, hurt: away from everyone till it's healed
	int hold_off, escape, run_until;	// Infection: no holding out again before; ticks left of getting off the ledge; and then running, till
	int lob_button, lob_last;	// the switch it settled on, and when it was last at it
	int cover, cover_until, cover_next, cover_look, spot_tick, out_since, out_energy; world_point2d cover_at, cover_from, spot, look_spot; float look_best;	// Romero and Ripley: 0 in the open, 1 off behind a corner, 2 there, 3 stepping out again; the nearest corner found, and when; how long they've been out, and with what health
	float rattled;	// how much what whoever it's fighting does throws its aim off
	int shot_first, shot_last, shot_until, shot_way; bool shot_seen;	// a rocket or the like coming at it: since when, last seen, stepping aside till then and which way, and whether it's noticed at all
	int facing;	// which way whoever it last knew of was looking
	bool lobbing; int lob_wait, lob_shots, lob_try;	// a grenade at a lift's switch: ticks since one was fired, how many so far, which angle's tried
};
struct button_t { short line, platform; bool lift; world_point2d at, stand, top; short stand_polygon; int32 z;
	struct { bool done; short best, pitch, place, turn, run; world_point2d spot; } lob[2]; };	// a switch; the polygon it moves; where to stand: on the lift with a clear line to it (top: when it's up, as far back as there's room), or in front of it
static button_t g_buttons[BUTTONS]; static int g_button_count;
static struct charger_t { short side, stand_polygon, power; world_point2d at, stand; } g_chargers[CHARGERS]; static int g_charger_count;	// power: 1 to 3 full shields
static struct jump_t { short from, to; world_point2d start, land; int32 high; int32 cost; short run; bool rocket; } g_jumps[JUMPS]; static int g_jump_count, g_jump_look, g_jump_edge, g_jump_try;	// (the next polygon, edge, and spot and way to look for them from) from a standing start, straight over the edge; high: the floor it's done from (a lift has to be up)
static world_point2d g_middle;	// of the level: the average of its polygons' middles (Rover)
// Infection: where survivors hold out (the user's idea): up on something with a way up that's long for whoever is
// below, and an edge to jump off when they get there after all. good: 0 to 1, less each time someone's bitten there
static struct hold_t { short polygon; world_point2d stand, out, watch; float good; } g_holds[HOLDS]; static int g_hold_count, g_hold_look, g_hold_edge;
// Infection: zombies going at someone well armed one by one were shot one by one. When a few seconds pass without a bite, three
// or more who are near meet out of sight on the way to a survivor who's dug in, and rush them together (the user's idea). Only
// those near, and for a few seconds: with everyone called in, the waiting cost more than the rush gained; and two were shot like one
enum { HUNT, GATHER, RUSH };
static struct { int state, since, bite, together; uint32 who; short prey, polygon, way[12]; int way_n, length, go; uint32 flank; world_point2d at; int survivors; struct { world_point2d at; int since; } stays[PLAYERS]; } g_pack;	// bite: the last one, or when the last rush ended; together: since when three are there; way: the rooms from there to the prey, length: how far; flank: who goes round another way, go: when the others set off
static bot_t g_nobody;	// (for a search that's nobody's)
static bot_t *g_bots;	// (only while there are any)
static int g_first, g_count, g_skill, g_views;	// (g_views: how many players have a view: the people, or in the menu's demo the first bots)
static uint32_t g_random = 1;	// (their own: the game's stays as it was)
static int32 *g_cost; static short *g_from, *g_queue; static uint8 *g_queued; static int g_polygons;	// the search's, shared
static struct way_t { int32 cost; short to; } *g_ways; static int g_ways_at, g_searched;	// what crossing each line costs (crossing()), each polygon's looked at again every second or so; when the last search was
static struct { world_point3d at[HISTORY]; } g_history[PLAYERS]; static int g_history_tick;

extern "C" int n64_is_bot(int player) { return g_count && player >= g_first && player < g_first + g_count; }
extern "C" int n64_view_count(void) { return !dynamic_world ? 0 : g_count ? MIN(dynamic_world->player_count, g_views) : dynamic_world->player_count; }
bool n64_bots_active(void) { return g_count > 0; }
// Whose view shows what this player sees: their own (a computer player's only in the menu's demo), or that of
// someone who's out in Predator and watches them; NONE: nobody's. Their pickups and hits flash there, and are heard
extern "C" int n64_demo;	// Misc/interface.cpp
short n64_seen_by(short player)
{
	if (!n64_is_bot(player) || (n64_demo && player < n64_view_count())) return player;
	if (n64_infection) for (short i = 0; i < n64_view_count(); i++) if (n64_infection_watched(i) == player) return i;
	return NONE;
}
static int chance(int n) { g_random ^= g_random << 13; g_random ^= g_random >> 17; g_random ^= g_random << 5; return (int) ((g_random >> 4) % (uint32_t) n); }	// 0..n-1

void n64_bots_end(void)
{
	free(g_bots); free(g_cost); free(g_from); free(g_queue); free(g_queued); free(g_ways);
	g_ways = nullptr; g_bots = nullptr; g_cost = nullptr; g_from = g_queue = nullptr; g_queued = nullptr;
	g_count = g_polygons = 0;
}
static int chance(int n);
void n64_bots_start(int first, int count, int skill, int views)
{
	n64_bots_end();
	if (count <= 0) return;
	g_bots = (bot_t *) calloc(count, sizeof *g_bots);
	if (!g_bots) return;
	g_first = first; g_count = count; g_views = views; g_skill = A1_PIN(skill, 0, 3);
	g_random = (machine_tick_count() * 2654435761u) | 1;
	g_history_tick = -1;
	memset(&g_pack, 0, sizeof g_pack);
	int order[STYLES + 1]; for (int i = 0; i <= STYLES; i++) order[i] = i;	// (the plain one stays last: seven at most, so no two the same)
	for (int i = STYLES - 1; i > 0; i--) std::swap(order[i], order[chance(i + 1)]);
	for (int i = 0; i < count; i++) { g_bots[i].style = order[i % (STYLES + 1)]; g_bots[i].target = NONE; g_bots[i].last_tick = -100000; g_bots[i].think = i * 7; g_bots[i].strafe = 1; g_bots[i].goal_object = NONE; g_bots[i].jump = -1; g_bots[i].flash_who = NONE; for (int k = 0; k < PLAYERS; k++) { g_bots[i].health[k] = PLAYER_MAXIMUM_SUIT_ENERGY; g_bots[i].saw[k] = -1; } }
}
const char *n64_bot_name(int bot, char *text, int len)
{
	if (!g_bots || bot < 0 || bot >= g_count) { snprintf(text, len, "CPU %d", bot + 1); return text; }
	int nth = 1;	// (more of them than characters: a second Predator)
	for (int i = 0; i < bot; i++) nth += g_bots[i].style == g_bots[bot].style;
	if (nth > 1) snprintf(text, len, "%s %d", k_style[g_bots[bot].style].name, nth); else snprintf(text, len, "%s", k_style[g_bots[bot].style].name);
	return text;
}
static float distance_of(const world_point2d &a, const world_point2d &b) { const float x = b.x - a.x, y = b.y - a.y; return sqrtf(x * x + y * y); }
static int signed_angle(int a) { a = NORMALIZE_ANGLE(a); return a >= HALF_CIRCLE ? a - FULL_CIRCLE : a; }
static world_point2d flat(const world_point3d &p) { world_point2d q = { p.x, p.y }; return q; }

// ---------- the way there

static platform_data *platform_of(const polygon_data *p) { return p->type == _polygon_is_platform ? get_platform_data(p->permutation) : nullptr; }
// lava or goo over the floor: 2 now, 1 at high tide (Flight of the Toolator's whole lower floor), 0 never
// how fast each liquid's rising, world units a second (note_tides)
static int16 g_tide[32], g_tide_was[32]; static int g_tide_tick = -1;
static void note_tides()
{
	const int now = dynamic_world->tick_count;
	if (g_tide_tick >= 0 && now >= g_tide_tick && now - g_tide_tick < 10) return;
	const bool first = g_tide_tick < 0 || now < g_tide_tick || now - g_tide_tick > 20;
	g_tide_tick = now;
	for (int i = 0; i < 32 && i < (int) MediaList.size(); i++) {
		const media_data *m = SLOT_IS_USED(&MediaList[i]) ? &MediaList[i] : nullptr;
		g_tide[i] = m && !first ? (m->height - g_tide_was[i]) * 3 : 0; g_tide_was[i] = m ? m->height : 0;
	}
}
// (up to three seconds before it's there counts as there: on Giant Flaming Pit of Lava they stood in rooms it comes up in,
// three times a minute, and only made for the way out once they were burning)
static bool soon(const media_data *m, short index, int32 floor)
{
	return index >= 0 && index < 32 && g_tide[index] > 0 && m->height + 3 * g_tide[index] > floor && MAX(m->low, m->high) > floor;
}
static int burns(const polygon_data *q, int32 floor)
{
	const media_data *m = q->media_index != NONE ? get_media_data(q->media_index) : nullptr;
	if (!m || (m->type != _media_lava && m->type != _media_goo)) return 0;
	return m->height > floor || soon(m, q->media_index, floor) ? 2 : MAX(m->low, m->high) > floor ? 1 : 0;
}
// what crossing line i of polygon a costs, in world units (1024 a grid square), -1: no way. Doors and
// lifts count as they are at their best: what they're like now is seen to on the way (follow_path)
static int32 crossing(short a, int i, short *into)
{
	const polygon_data *pa = get_polygon_data(a);
	const short b = pa->adjacent_polygon_indexes[i];
	if (b == NONE) return -1;
	*into = b;
	const polygon_data *pb = get_polygon_data(b);
	const line_data *line = get_line_data(pa->line_indexes[i]);
	if (line->length < RADIUS) return -1;
	int32 a_low = pa->floor_height, a_high = a_low, a_top = pa->ceiling_height, b_low = pb->floor_height, b_top = pb->ceiling_height;
	int32 cost = (int32) distance_of(pa->center, pb->center) + 64;
	if (const platform_data *p = platform_of(pa)) { a_low = p->minimum_floor_height; a_high = p->maximum_floor_height; a_top = p->maximum_ceiling_height; }
	if (const platform_data *p = platform_of(pb)) {
		b_low = p->minimum_floor_height; b_top = p->maximum_ceiling_height;
		if (pb->floor_height - a_high > STEP || MIN(pb->ceiling_height, a_top) - MAX(pb->floor_height, a_low) < HEADROOM)
			cost += PLATFORM_CAUSES_DAMAGE(p) && !PLATFORM_IS_DOOR(p) && PLATFORM_IS_ACTIVE(p) ? 12 * WORLD_ONE : PLATFORM_IS_ACTIVE(p) || platform_is_legal_player_target(pb->permutation) ? 2 * WORLD_ONE : 8 * WORLD_ONE;	// (closed, or up: a wait)
	}
	if (b_low - a_high > STEP || MIN(a_top, b_top) - MAX(a_low, b_low) < HEADROOM) return -1;
	if (line->length < 2 * RADIUS + 8) cost += 4 * WORLD_ONE;	// (too narrow by itself: fine if the opening goes on beside it)
	if (pb->type == _polygon_is_minor_ouch || pb->type == _polygon_is_major_ouch) cost += 20 * WORLD_ONE;
	if (pb->media_index != NONE) {
		const media_data *m = get_media_data(pb->media_index);
		if (burns(pb, b_low) == 1) cost += 6 * WORLD_ONE;	// (it may well come up on the way)
		if (m && (m->height > b_low || burns(pb, b_low) == 2)) cost += m->type == _media_lava || m->type == _media_goo ? 40 * WORLD_ONE : m->height - b_low > HEADROOM ? 3 * WORLD_ONE : WORLD_ONE / 2;
	}
	return cost;
}
// a crusher on its way shut
static bool closing(short polygon)
{
	const platform_data *p = platform_of(get_polygon_data(polygon));
	return p && !PLATFORM_IS_DOOR(p) && PLATFORM_CAUSES_DAMAGE(p) && PLATFORM_IS_ACTIVE(p) && PLATFORM_IS_EXTENDING(p);
}
static void look_at_ways(int polygon)
{
	way_t *w = &g_ways[polygon * MAXIMUM_VERTICES_PER_POLYGON];
	const int n = get_polygon_data(polygon)->vertex_count;
	for (int i = 0; i < n; i++) w[i].cost = crossing(polygon, i, &w[i].to);
}
static bool roomy(short polygon, const world_point2d &p)	// is it in there, a player's radius from the edges
{
	for (int k = 0; k < 8; k++) { world_point2d q = p; translate_point2d(&q, RADIUS + 20, k * FULL_CIRCLE / 8); if (!point_in_polygon(polygon, &q)) return false; }
	return true;
}
// in front of a panel, within reach (one in a slot: before the slot)
static bool stand_before(const side_data *s, const world_point2d &panel, angle in, world_point2d *stand, short *polygon)
{
	for (int far = 700; far >= 350; far -= 70) {
		*stand = panel; translate_point2d(stand, far, in);
		world_point2d from = get_polygon_data(s->polygon_index)->center;
		*polygon = find_new_object_polygon(&from, stand, s->polygon_index);
		if (*polygon == NONE) continue;
		const polygon_data *q = get_polygon_data(*polygon); const platform_data *p = platform_of(q);
		if ((p ? p->maximum_ceiling_height - p->minimum_floor_height : q->ceiling_height - q->floor_height) >= HEADROOM) return true;
	}
	return false;
}
static void find_buttons()
{
	g_button_count = g_charger_count = 0;
	for (short i = 0; i < dynamic_world->side_count && g_button_count < BUTTONS; i++) {
		const side_data *s = get_side_data(i);
		if (!SIDE_IS_CONTROL_PANEL(s) || s->polygon_index < 0 || s->polygon_index >= dynamic_world->polygon_count) continue;
		const short kind = get_panel_class(s->control_panel_type);
		if (kind == _panel_is_shield_refuel || kind == _panel_is_double_shield_refuel || kind == _panel_is_triple_shield_refuel) {
			if (g_charger_count >= CHARGERS) continue;
			charger_t &c = g_chargers[g_charger_count];
			const line_data *l = get_line_data(s->line_index); const world_point2d &room = get_polygon_data(s->polygon_index)->center;
			const world_point2d &e0 = get_endpoint_data(l->endpoint_indexes[0])->vertex, &e1 = get_endpoint_data(l->endpoint_indexes[1])->vertex;
			c.side = i; c.power = kind == _panel_is_shield_refuel ? 1 : kind == _panel_is_double_shield_refuel ? 2 : 3;
			c.at.x = (e0.x + e1.x) / 2; c.at.y = (e0.y + e1.y) / 2;
			if (stand_before(s, c.at, arctangent(room.x - c.at.x, room.y - c.at.y), &c.stand, &c.stand_polygon)) g_charger_count++;
			continue;
		}
		if (kind != _panel_is_platform_switch) continue;
		const short moved = s->control_panel_permutation;
		if (moved < 0 || moved >= dynamic_world->polygon_count) continue;
		const platform_data *p = platform_of(get_polygon_data(moved));
		if (!p || !PLATFORM_COMES_FROM_FLOOR(p) || PLATFORM_IS_PLAYER_CONTROLLABLE(p)) continue;
		button_t b = {}; b.line = s->line_index; b.platform = moved; b.lift = p->maximum_ceiling_height - p->maximum_floor_height >= HEADROOM;
		if (b.lift ? p->maximum_floor_height - p->minimum_floor_height < WORLD_ONE : !PLATFORM_CAUSES_DAMAGE(p)) continue;
		const polygon_data *room = get_polygon_data(s->polygon_index);
		const line_data *l = get_line_data(s->line_index);
		const world_point2d &e0 = get_endpoint_data(l->endpoint_indexes[0])->vertex, &e1 = get_endpoint_data(l->endpoint_indexes[1])->vertex;
		b.at.x = (e0.x + e1.x) / 2; b.at.y = (e0.y + e1.y) / 2; b.z = (room->floor_height + room->ceiling_height) / 2;
		const angle in = arctangent(room->center.x - b.at.x, room->center.y - b.at.y);
		bool found = false;
		if (!b.lift) found = stand_before(s, b.at, in, &b.stand, &b.stand_polygon) && b.stand_polygon != moved;
		else {	// on the lift, nearest its middle, where the button and a little to both sides of it can be seen
			const world_point2d c = get_polygon_data(moved)->center; int nearest = INT32_MAX; float furthest = 0;
			for (int dy = -4; dy <= 4; dy++) for (int dx = -4; dx <= 4; dx++) {
				world_point2d q = { (world_distance) (c.x + dx * 128), (world_distance) (c.y + dy * 128) };
				if (!roomy(moved, q)) continue;
				if (distance_of(q, b.at) > furthest) { furthest = distance_of(q, b.at); b.top = q; }
				if (dx * dx + dy * dy >= nearest) continue;
				bool clear = true;
				for (int k = 1; k <= 3 && clear; k++) {
					world_point2d t = { (world_distance) (e0.x + (e1.x - e0.x) * k / 4), (world_distance) (e0.y + (e1.y - e0.y) * k / 4) };
					translate_point2d(&t, 40, in);
					clear = !line_is_obstructed(moved, &q, s->polygon_index, &t);
				}
				if (clear) { nearest = dx * dx + dy * dy; b.stand = q; b.stand_polygon = moved; found = true; }
			}
		}
		if (found) g_buttons[g_button_count++] = b;
	}
}
static const button_t *lift_button(short polygon, const world_point2d *from)	// a lift's switch, the nearest to there (NULL: any)
{
	const button_t *best = nullptr; float near = 1e9f;
	for (int i = 0; i < g_button_count; i++) if (g_buttons[i].lift && g_buttons[i].platform == polygon) { const float d = from ? distance_of(*from, g_buttons[i].at) : 0; if (d < near) { near = d; best = &g_buttons[i]; } }
	return best;
}
// How far up a grenade has to be aimed, by as much as it falls on the way: 1 more each tick, at a quarter of a square a tick
static int lob_pitch_for(const button_t &n, const world_point2d &at, int32 eye_z)
{
	const float far = MAX(distance_of(at, n.at), 64.f), high = n.z - (eye_z - 100), ticks = sqrtf(far * far + high * high) / (WORLD_ONE / 4.f);
	return signed_angle(arctangent((int32) far, (int32) (high + ticks * (ticks + 1) / 2)));
}
// From where on a lift, and how far up, a grenade gets to its button: worked out ahead, one try a step (each
// follows a whole flight), so nobody stands there looking for it. From the edge furthest from the button
// (the user's idea: straight there) nearer, till a
// spot has several angles in a row that do, and then the middle one. [0] with the lift down, [1] up: when it is.
// a player can stand at p on this lift as it is now: right up to an edge with level floor and headroom past it
// (the user's idea: the edge furthest from the switch), a radius from any wall
static bool fits(short polygon, const world_point2d &p)
{
	if (!point_in_polygon(polygon, (world_point2d *) &p)) return false;
	const int32 floor = get_polygon_data(polygon)->floor_height;
	for (int k = 0; k < 8; k++) {
		world_point2d in = p, out = p; translate_point2d(&in, 80, k * FULL_CIRCLE / 8); translate_point2d(&out, RADIUS + 20, k * FULL_CIRCLE / 8);
		if (!point_in_polygon(polygon, &in)) return false;	// (not so near that it slides off)
		if (point_in_polygon(polygon, &out)) continue;
		const short to = find_new_object_polygon((world_point2d *) &p, &out, polygon);
		if (to == NONE) return false;
		const polygon_data *q = get_polygon_data(to);
		if (platform_of(q) || abs(q->floor_height - floor) > STEP || q->ceiling_height - floor < 2 * WORLD_ONE) return false;
	}
	return true;
}
static void work_out_lobs(short me)
{
	enum { ACROSS = 17, ROUGH = 5, TURNS = 19, ENOUGH = 5 };	// (first five angles well apart: none of them, none there)
	const player_data *p = get_player_data(me);
	if (PLAYER_IS_DEAD(p)) return;
	for (int i = 0; i < g_button_count; i++) {
		button_t &n = g_buttons[i];
		if (!n.lift) continue;
		const polygon_data *q = get_polygon_data(n.platform); const platform_data *f = platform_of(q);
		const int up = q->floor_height >= f->maximum_floor_height - 8 ? 1 : 0;
		if (PLATFORM_IS_ACTIVE(f) || (!up && q->floor_height > f->minimum_floor_height + 8)) continue;
		auto &l = n.lob[up];
		if (l.done) continue;
		// the place-th furthest from the button
		static int16 order[ACROSS * ACROSS]; static world_point2d sorted_for = { 0, 0 }, sorted_at = { 0, 0 };
		auto spot = [&](int k) { world_point2d w = { (world_distance) (q->center.x + (k % ACROSS - ACROSS / 2) * 64), (world_distance) (q->center.y + (k / ACROSS - ACROSS / 2) * 64) }; return w; };
		if (sorted_for.x != n.at.x || sorted_for.y != n.at.y || sorted_at.x != q->center.x || sorted_at.y != q->center.y) {
			sorted_for = n.at; sorted_at = q->center; float d[ACROSS * ACROSS];
			for (int k = 0; k < ACROSS * ACROSS; k++) { d[k] = distance_of(spot(k), n.at); order[k] = k; }
			std::sort(order, order + ACROSS * ACROSS, [&](int16 a, int16 b) { return d[a] > d[b]; });
			return;	// (a step's work by itself)
		}
		for (int k = 0; l.place < ACROSS * ACROSS && !fits(n.platform, spot(order[l.place])); l.place++) if (++k > 12) return;
		if (l.place >= ACROSS * ACROSS) { l.done = true; continue; }
		const world_point2d w = spot(order[l.place]); const world_point3d at = { w.x, w.y, q->floor_height };
		const bool rough = l.turn < ROUGH; const int by = rough ? l.turn * 4 - 8 : l.turn - ROUGH - TURNS / 2;
		const world_distance eye = A1_PIN(p->camera_location.z - p->location.z, 500, 700);
		const int pitch = lob_pitch_for(n, w, at.z + eye) + by;
		const bool hits = abs(pitch) <= 80 && n64_bot_grenade_would_hit(me, n.line, &at, n.platform, eye, arctangent(n.at.x - at.x, n.at.y - at.y), pitch);
		if (rough) { l.turn = hits ? ROUGH : l.turn + 1; if (l.turn == ROUGH && !hits) l.turn = ROUGH + TURNS; }
		else {
			l.run = hits ? l.run + 1 : 0; l.turn++;
			if (l.run > l.best) { l.best = l.run; l.spot = w; l.pitch = by - l.run / 2; }
		}
		if (l.turn >= ROUGH + TURNS) {
			l.turn = l.run = 0;
			if (l.best >= ENOUGH || ++l.place >= ACROSS * ACROSS) l.done = true;
		}
		return;	// (one a step)
	}
}
// The same, but one there's a known shot for first (Lack of Vision's lift has two, and from the top only one can be hit)
static const button_t *lift_target(short polygon, const button_t *usual)
{
	const polygon_data *q = get_polygon_data(polygon); const platform_data *f = platform_of(q);
	const int up = f && q->floor_height > f->minimum_floor_height + WORLD_ONE / 2;
	const button_t *best = usual; int run = usual ? usual->lob[up].best : 0;
	for (int i = 0; i < g_button_count; i++) if (g_buttons[i].lift && g_buttons[i].platform == polygon && g_buttons[i].lob[up].best > run + 2) { run = g_buttons[i].lob[up].best; best = &g_buttons[i]; }
	return best;
}
static bool search_ready()	// its memory (76 bytes a polygon: 8 KB for the biggest of Marathon 2's maps), once the level's there
{
	const int n = dynamic_world->polygon_count;
	if (g_polygons == n) return true;
	free(g_cost); free(g_from); free(g_queue); free(g_queued); free(g_ways);
	g_cost = (int32 *) malloc(n * sizeof *g_cost); g_from = (short *) malloc(n * sizeof *g_from);
	g_queue = (short *) malloc(n * sizeof *g_queue); g_queued = (uint8 *) calloc(n, 2);	// (the second half: where jumps start)
	g_ways = (way_t *) malloc(n * MAXIMUM_VERTICES_PER_POLYGON * sizeof *g_ways);
	g_polygons = g_cost && g_from && g_queue && g_queued && g_ways ? n : 0;
	for (int i = 0; i < g_polygons; i++) look_at_ways(i);
	if (g_polygons) {
		float x = 0, y = 0; for (int i = 0; i < n; i++) { const world_point2d &c = get_polygon_data(i)->center; x += c.x; y += c.y; }
		g_middle = { (world_distance) (x / n), (world_distance) (y / n) };
	}
	if (g_polygons) { find_buttons(); g_jump_count = g_jump_look = g_jump_edge = g_jump_try = g_hold_count = g_hold_look = g_hold_edge = 0; }
	return g_polygons != 0;
}
// Not always the same way there (the user's question): how much further each room counts as, in half squares. Where it was
// just killed, the other side for half of a rush, and now and then whole parts of the level, so it goes round those
enum { DEAR = 1024 };	// (Versus' maps are far smaller)
static uint8 g_dear[DEAR];
static bool own_moves(short me) { return g_skill > 0 && !n64_infection && !n64_is_fat_kid(get_player_data(me)); }	// each character's own way of moving in a fight (not where a touch kills, nor on Easy)
static void prefer_ways(const bot_t &b)
{
	const int n = MIN(g_polygons, (int) DEAR), now = dynamic_world->tick_count;
	memset(g_dear, 0, sizeof g_dear);
	const int me = (int) (&b - g_bots);
	if (me < 0 || me >= g_count || b.burning || b.bomb) return;
	const bool flank = g_pack.state == RUSH && g_pack.flank >> me & 1;
	if (g_pack.state == RUSH && g_pack.who >> me & 1 && !flank) return;	// (the rest of a rush: the way they agreed on)
	if (b.style == ARNOLD && !flank) return;	// (one of them always comes straight at you: the user's idea)
	if (b.taste && !flank) for (int i = 0; i < n; i++) {	// (by blocks of four squares: room by room it evened out over the way)
		const world_point2d &c = get_polygon_data(i)->center;
		const uint32 h = (b.taste ^ (uint32) ((c.x >> 12) * 73856093) ^ (uint32) ((c.y >> 12) * 19349663)) * 2654435761u;
		g_dear[i] = (h >> 29) < 3 ? 3 : 0;
	}
	for (auto &k : b.deadly) if (k.until > now && k.polygon >= 0 && k.polygon < n && get_polygon_data(k.polygon)->type != _polygon_is_hill) g_dear[k.polygon] = 10;
	if (flank) for (int i = 0; i < g_pack.way_n; i++) g_dear[g_pack.way[i]] = 12;
	// Predator: not through where they're looking, but round to their side or back (the user's yes, 2026-12-26)
	if (b.style == PREDATOR && own_moves((short) (g_first + me)) && now - b.last_tick < 6 * TICKS_PER_SECOND && b.last_polygon >= 0) for (int i = 0; i < n; i++) {
		const world_point2d &c = get_polygon_data(i)->center; const float d = distance_of(b.last_at, c);
		if (i != b.last_polygon && d > WORLD_ONE && d < 10 * WORLD_ONE && abs(signed_angle(arctangent(c.x - b.last_at.x, c.y - b.last_at.y) - b.facing)) < 56) g_dear[i] = MAX(g_dear[i], 2);
	}
}
static bool is_blocked(const bot_t &b, short from, short to)
{
	for (auto &k : b.blocked) if (k.until > dynamic_world->tick_count && k.a == from && k.b == to) return true;
	return false;
}
static void block(bot_t &b, short from, short to, int secs = 10)	// didn't work: another way, for ten seconds
{
	auto &k = b.blocked[b.blocked_at++ % BLOCKED];
	k.a = from; k.b = to; k.until = dynamic_world->tick_count + secs * TICKS_PER_SECOND;
	b.think = 0; b.path_n = 0;
}
static void search(const bot_t &b, short start)
{
	const int n = g_polygons;
	prefer_ways(b);
	for (int i = 0; i < n; i++) g_cost[i] = INT32_MAX;
	memset(g_queued, 0, n);
	const bool slow = &b >= g_bots && &b < g_bots + PLAYERS && g_first + (&b - g_bots) < dynamic_world->player_count && n64_is_fat_kid(get_player_data((short) (g_first + (&b - g_bots))));	// (the Fat Kid can't run up to a jump)
	int head = 0, waiting = 1;
	g_queue[0] = start; g_cost[start] = 0; g_from[start] = NONE; g_queued[start] = 1;
	auto reach = [&](short from, short to, int32 cost) {
		if (is_blocked(b, from, to)) cost += 60 * WORLD_ONE;
		if (to < DEAR) cost += g_dear[to] * (WORLD_ONE / 2);
		if (cost >= g_cost[to]) return;
		g_cost[to] = cost; g_from[to] = from;
		if (!g_queued[to]) { g_queued[to] = 1; g_queue[(head + waiting++) % n] = to; }
	};
	while (waiting) {
		const short a = g_queue[head];
		head = (head + 1) % n; waiting--; g_queued[a] = 0;
		const polygon_data *pa = get_polygon_data(a);
		const int32 so_far = g_cost[a];
		if (g_queued[n + a] && !slow) for (int k = 0; k < g_jump_count; k++) if (g_jumps[k].from == a && (!g_jumps[k].rocket || b.rockets)) reach(a, g_jumps[k].to, so_far + g_jumps[k].cost);
		if (pa->type == _polygon_is_teleporter && pa->permutation >= 0 && pa->permutation < n) reach(a, pa->permutation, so_far + 3 * WORLD_ONE);
		for (int i = 0; i < pa->vertex_count; i++) {
			const way_t &w = g_ways[a * MAXIMUM_VERTICES_PER_POLYGON + i];
			if (w.cost >= 0) reach(a, w.to, so_far + w.cost);
		}
	}
}
// Running jumps. From every edge with a drop past it, the way a player would fly: a run-up as long as
// there's room for, then out in some directions, each step looked at. Kept where that gets over a gap to
// somewhere the ordinary ways don't go, or only the long way round. With a rocket (Hard; the user's idea):
// backwards, and one fired the other way at the edge. Its push, 100 units a tick, fades so slowly in the air
// that it's a third further than forwards; no other gun's makes up for how slow backwards is. 1/8 of a square a tick at full speed,
// reached at 1/100 more each tick; falling 1/400 more each tick; the edges hold a player nearly a
// radius out, and the ground on the far side does as long before its own edge
static int32 floor_at_best(const polygon_data *q) { const platform_data *p = platform_of(q); return p ? p->maximum_floor_height : q->floor_height; }
static void try_jump(short a, const world_point2d &edge, angle way, bool rocket)
{
	const polygon_data *pa = get_polygon_data(a);
	const bool lift = platform_of(pa) != nullptr;
	const int32 high = floor_at_best(pa);
	world_point2d back = edge, inside = edge; short at = a; int run = 0;
	translate_point2d(&inside, 40, NORMALIZE_ANGLE(way + HALF_CIRCLE));
	if (!point_in_polygon(a, &inside)) return;
	back = inside;
	for (int k = 128; k <= 1408; k += 128) {
		world_point2d q = edge; translate_point2d(&q, k, NORMALIZE_ANGLE(way + HALF_CIRCLE));
		const short to = find_new_object_polygon(&back, &q, at);
		if (to == NONE || (to != a && (lift || platform_of(get_polygon_data(to)) || abs(get_polygon_data(to)->floor_height - high) > 40))) break;
		back = q; at = to; run = k;
	}
	run = MIN(run - (run < 1408 ? RADIUS : 128), 1100);	// (clear of the wall behind)
	if (run < 128) return;
	if (rocket) {	// (it goes off well behind, not in its face)
		world_point2d q = edge; translate_point2d(&q, 2400, NORMALIZE_ANGLE(way + HALF_CIRCLE));
		back = inside;
		if (find_new_object_polygon(&back, &q, a) == NONE) return;
		run = MIN(run, 700);	// (backwards it's at full speed sooner)
	}
	const float speed = rocket ? MIN(sqrtf(20.48f * (run + 200)), 85.f) * .96f + 85.f : MIN(sqrtf(20.48f * (run + 200)), 128.f) * .96f, fall = static_world->environment_flags & _environment_low_gravity ? .64f : 1.28f;
	back = inside; at = a; int32 lowest = high;
	auto height = [&](int far) { const float t = MAX(far - 200, 0) / speed; return high - (int32) (fall * t * (t + 1)); };
	for (int far = 64; far < 5000; far += 64) {
		world_point2d q = edge; translate_point2d(&q, far, way);
		const short to = find_new_object_polygon(&back, &q, at);
		if (to == NONE) return;
		const polygon_data *pt = get_polygon_data(to);
		const int32 z = height(far);
		if (pt->ceiling_height - MAX(z, pt->floor_height) < HEADROOM) return;
		if (pt->floor_height >= z && to != a) {	// the ground comes up to meet it
			if (pt->floor_height - height(far - 200) > STEP - 30 || platform_of(pt) || pt->floor_height - lowest < STEP * 3 / 2) return;
			if (pt->type == _polygon_is_minor_ouch || pt->type == _polygon_is_major_ouch || pt->type == _polygon_is_teleporter) return;
			if (burns(pt, pt->floor_height)) return;
			int k = 0; while (k < g_jump_count && !(g_jumps[k].from == a && g_jumps[k].to == to && g_jumps[k].rocket == rocket)) k++;
			const int32 cost = far + (rocket ? 16 : 6) * WORLD_ONE;	// (a run-up, and the odd miss)
			if (k == JUMPS || (k < g_jump_count && g_jumps[k].cost <= cost)) return;
			jump_t &j = g_jumps[k]; if (k == g_jump_count) g_jump_count++;
			j.from = a; j.to = to; j.high = high; j.cost = cost; j.run = run; j.rocket = rocket;
			j.start = edge; translate_point2d(&j.start, run, NORMALIZE_ANGLE(way + HALF_CIRCLE));
			j.land = q; translate_point2d(&j.land, 300, way);
			return;
		}
		if (to != a) lowest = MIN(lowest, pt->floor_height);
		back = q; at = to;
	}
}
static void find_jumps()	// a few tries at a time, in a match's first half minute or so: all at once held the game up for 0.3 s
{
	enum { WAYS = 11, AT_ONCE = 6 };	// (15 degrees apart or so, up to 56 to each side)
	const int had = g_jump_count, kinds = g_skill >= 2 ? 2 : 1;	// (with a rocket too)
	short a = 0;
	for (int tried = 0; !tried && g_jump_look < g_polygons;) {
		a = g_jump_look;
		const polygon_data *pa = get_polygon_data(a);
		const platform_data *p = platform_of(pa);
		if (g_jump_edge >= pa->vertex_count || (p && (PLATFORM_IS_DOOR(p) || !PLATFORM_COMES_FROM_FLOOR(p) || PLATFORM_CAUSES_DAMAGE(p)))) { g_jump_look++; g_jump_edge = g_jump_try = 0; continue; }
		const int i = g_jump_edge;
		const short b = pa->adjacent_polygon_indexes[i];
		const world_point2d &e0 = get_endpoint_data(pa->endpoint_indexes[i])->vertex, &e1 = get_endpoint_data(pa->endpoint_indexes[(i + 1) % pa->vertex_count])->vertex;
		const float length = distance_of(e0, e1), clear = RADIUS + 44;
		// spots along it: one near each end, and between them no more than 0.7 of a square apart
		const int spots = length < 2 * RADIUS + 40 ? 0 : length < 2 * clear + 200 ? 1 : MIN(2 + (int) ((length - 2 * clear) / 720), 12);
		if (b == NONE || floor_at_best(pa) - floor_at_best(get_polygon_data(b)) < STEP * 3 / 2 || g_jump_try >= spots * WAYS * kinds) { g_jump_edge++; g_jump_try = 0; continue; }
		angle out = NORMALIZE_ANGLE(arctangent(e1.x - e0.x, e1.y - e0.y) + QUARTER_CIRCLE);
		{ world_point2d q = { (world_distance) ((e0.x + e1.x) / 2), (world_distance) ((e0.y + e1.y) / 2) }; translate_point2d(&q, 30, out); if (point_in_polygon(a, &q)) out = NORMALIZE_ANGLE(out + HALF_CIRCLE); }
		for (; tried < AT_ONCE && g_jump_try < spots * WAYS * kinds; tried++, g_jump_try++) {
			const int spot = g_jump_try / WAYS % spots;
			const float t = spots == 1 ? .5f : (clear + (length - 2 * clear) * spot / (spots - 1)) / length;
			const world_point2d edge = { (world_distance) (e0.x + (e1.x - e0.x) * t), (world_distance) (e0.y + (e1.y - e0.y) * t) };
			try_jump(a, edge, NORMALIZE_ANGLE(out + (g_jump_try % WAYS - WAYS / 2) * 16), g_jump_try >= spots * WAYS);
		}
	}
	// only those worth it
	const int all = g_jump_count; g_jump_count = had;
	if (all > had) search(g_nobody, a);
	for (int k = had; k < all; k++) if (g_cost[g_jumps[k].to] > g_jumps[k].cost + 8 * WORLD_ONE) g_jumps[g_jump_count++] = g_jumps[k];
	if (g_jump_count > had) g_queued[g_polygons + a] = 1;
}
static bool is_dry(const polygon_data *q)
{
	const media_data *m = q->media_index != NONE ? get_media_data(q->media_index) : nullptr;
	return !(m && m->height > q->floor_height) && !burns(q, q->floor_height);
}
static void find_holds()	// one edge at a time: each takes a search
{
	for (; g_hold_look < g_polygons; g_hold_look++, g_hold_edge = 0) {
		const short a = g_hold_look; const polygon_data *q = get_polygon_data(a);
		if (q->type == _polygon_is_platform || q->type == _polygon_is_teleporter || q->ceiling_height - q->floor_height < HEADROOM || !is_dry(q) || !roomy(a, q->center)) continue;
		while (g_hold_edge < q->vertex_count) {
			const int i = g_hold_edge++; const short t = q->adjacent_polygon_indexes[i];
			if (t == NONE || g_ways[a * MAXIMUM_VERTICES_PER_POLYGON + i].cost < 0) continue;
			const polygon_data *below = get_polygon_data(t);
			if (below->type == _polygon_is_platform || q->floor_height - below->floor_height < STEP * 3 / 2 || !is_dry(below)) continue;
			search(g_nobody, t);
			const float round = MIN(g_cost[a], 30 * WORLD_ONE) / (30.f * WORLD_ONE);
			if (round < .3f) return;
			int ways = 0;	// (in: each one more to watch)
			for (int k = 0; k < q->vertex_count; k++) if (const short n = q->adjacent_polygon_indexes[k]; n != NONE && q->floor_height - get_polygon_data(n)->floor_height <= STEP) ways++;
			const float good = round / (1 + .25f * MAX(ways - 1, 0));
			hold_t *h = nullptr;	// (near another: the better of the two; no room: instead of the worst)
			for (int k = 0; k < g_hold_count && !h; k++) if (distance_of(g_holds[k].stand, q->center) < 3 * WORLD_ONE) h = &g_holds[k];
			if (!h && g_hold_count < HOLDS) { h = &g_holds[g_hold_count++]; h->good = 0; }
			if (!h) { h = g_holds; for (auto &o : g_holds) if (o.good < h->good) h = &o; }
			if (good <= h->good) return;
			const world_point2d &e0 = get_endpoint_data(q->endpoint_indexes[i])->vertex, &e1 = get_endpoint_data(q->endpoint_indexes[(i + 1) % q->vertex_count])->vertex;
			h->polygon = a; h->good = good; h->stand = h->watch = q->center;
			h->out = { (world_distance) ((e0.x + e1.x) / 2), (world_distance) ((e0.y + e1.y) / 2) };
			translate_point2d(&h->out, 700, arctangent(h->out.x - q->center.x, h->out.y - q->center.y));
			if (g_cost[a] != INT32_MAX) for (short p = a; p != NONE && distance_of(h->watch, q->center) < 2 * WORLD_ONE; p = g_from[p]) h->watch = get_polygon_data(p)->center;	// (the way they'll come)
			return;
		}
	}
}
static bool holds_out(short me) { return n64_infection && g_skill > 0 && !n64_zombie(me); }
int n64_bots_skill() { return g_skill; }	// (infection_n64.cpp)
static bool in_pack(short i) { return !n64_predator && n64_zombie(i) && n64_is_bot(i); }
static bool prey(short i) { return i >= 0 && i < dynamic_world->player_count && !n64_zombie(i) && !PLAYER_IS_DEAD(get_player_data(i)); }
static bool alone(const world_point2d &at, short who)	// no other survivor within twelve squares of there
{
	for (short i = 0; i < dynamic_world->player_count; i++) if (i != who && prey(i) && distance_of(at, flat(get_player_data(i)->location)) < 12 * WORLD_ONE) return false;
	return true;
}
// where to meet: back along this zombie's way to them (the last search), the first place none of the survivors can see
static void call_pack(short me, short who)
{
	const int now = dynamic_world->tick_count;
	const short goal = get_object_data(get_player_data(who)->object_index)->polygon;
	g_pack.since = now;
	if (goal < 0 || goal >= g_polygons || g_cost[goal] == INT32_MAX) return;
	for (short p = goal; p != NONE; p = g_from[p]) {
		const polygon_data *q = get_polygon_data(p); const int32 off = g_cost[goal] - g_cost[p];
		if (off < 5 * WORLD_ONE) continue;
		if (off > 16 * WORLD_ONE) return;
		if (q->type == _polygon_is_platform || q->type == _polygon_is_teleporter || !is_dry(q) || !roomy(p, q->center)) continue;
		bool seen = false;
		for (short i = 0; i < dynamic_world->player_count && !seen; i++) if (prey(i)) {
			const player_data *o = get_player_data(i); world_point2d from = q->center, to = flat(o->location);
			seen = distance_of(from, to) < 20 * WORLD_ONE && !line_is_obstructed(p, &from, get_object_data(o->object_index)->polygon, &to);
		}
		if (seen) continue;
		uint32 near = 0; int count = 0;
		for (int i = 0; i < g_count; i++) if (in_pack(g_first + i) && !PLAYER_IS_DEAD(get_player_data(g_first + i)) && distance_of(flat(get_player_data(g_first + i)->location), q->center) < 12 * WORLD_ONE) { near |= 1u << i; count++; }
		if (count < 3) return;
		g_pack.who = near;
		g_pack.way_n = 0; g_pack.length = off;
		for (short k = g_from[goal]; k != p && k != NONE && g_pack.way_n < (int) (sizeof g_pack.way / sizeof g_pack.way[0]); k = g_from[k]) if (k < DEAR) g_pack.way[g_pack.way_n++] = k;
		g_pack.state = GATHER; g_pack.together = 0; g_pack.prey = who; g_pack.polygon = p; g_pack.at = q->center;
		for (int i = 0; i < g_count; i++) if (near >> i & 1 && g_bots[i].think > i) g_bots[i].think = i;
		return;
	}
}
static void lead_pack()	// once a step
{
	const int now = dynamic_world->tick_count, left = n64_infection_survivors();
	if (left < g_pack.survivors) g_pack.bite = now;
	g_pack.survivors = left;
	for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) {
		const world_point2d at = flat(get_player_data(i)->location); auto &k = g_pack.stays[i];
		if (!prey(i) || distance_of(at, k.at) > 1.5f * WORLD_ONE) { k.at = at; k.since = now; }
	}
	if (g_pack.state == HUNT) return;
	int all = 0, there = 0;
	for (int i = 0; i < g_count; i++) if (g_pack.who >> i & 1) {
		const player_data *p = get_player_data(g_first + i);
		if (PLAYER_IS_DEAD(p)) { g_pack.who &= ~(1u << i); continue; }
		all++; there += distance_of(flat(p->location), g_pack.at) < 2.5f * WORLD_ONE;
	}
	const int age = now - g_pack.since;
	if (g_pack.state == GATHER) {
		if (there < 3) g_pack.together = 0; else if (!g_pack.together) g_pack.together = now;
		if (all < 3 || !prey(g_pack.prey) || (age > 6 * TICKS_PER_SECOND && there < 3)) { g_pack.state = HUNT; g_pack.since = now; return; }
		// (everyone's there, or three or more have waited long enough for the rest)
		if (there < all && !(there >= 3 && now - g_pack.together > 2 * TICKS_PER_SECOND)) return;
		// every other one round another way, if there is one: from two sides. They think first, and the rest wait till they're as near
		g_pack.state = RUSH; g_pack.since = g_pack.go = now; g_pack.flank = 0;
		int nth = 0;
		for (int i = 0; i < g_count; i++) if (g_pack.who >> i & 1) { if (nth & 1) g_pack.flank |= 1u << i; nth++; }
		for (int i = 0; i < g_count; i++) if (g_pack.who >> i & 1) g_bots[i].think = g_pack.flank >> i & 1 ? 0 : 6;
	}
	else if (!all || age > 12 * TICKS_PER_SECOND || !prey(g_pack.prey)) { g_pack.state = HUNT; g_pack.since = g_pack.bite = now; }
}
static bool make_path(bot_t &b, short goal)	// from the last search
{
	b.path_n = b.path_at = 0;
	if (goal < 0 || goal >= g_polygons || g_cost[goal] == INT32_MAX) return false;
	int n = 1;
	for (short p = goal; g_from[p] != NONE && n < g_polygons; p = g_from[p]) n++;
	int i = n;
	for (short p = goal; p != NONE && i > 0; p = g_from[p]) if (--i < PATH_MAX) b.path[i] = p;	// (too long to keep: its start)
	b.path_n = MIN(n, PATH_MAX);
	return true;
}

// ---------- what to go for

static bool lifts_with_buttons() { for (int i = 0; i < g_button_count; i++) if (g_buttons[i].lift) return true; return false; }
struct item_use { short item, ammo, weapon; float use; };
static const item_use k_weapons[] = {
	{ _i_magnum, _i_magnum_magazine, _weapon_pistol, 3 }, { _i_plasma_pistol, _i_plasma_magazine, _weapon_plasma_pistol, 6 },
	{ _i_assault_rifle, _i_assault_rifle_magazine, _weapon_assault_rifle, 7 }, { _i_missile_launcher, _i_missile_launcher_magazine, _weapon_missile_launcher, 8 },
	{ _i_flamethrower, _i_flamethrower_canister, _weapon_flamethrower, 5 }, { _i_alien_shotgun, NONE, _weapon_alien_shotgun, 6 },
	{ _i_shotgun, _i_shotgun_magazine, _weapon_shotgun, 7 }, { _i_smg, _i_smg_ammo, _weapon_smg, 6 } };
static bool well_armed(short player)
{
	if (n64_gun_game) return true;	// (as well as they'll ever be: nothing to go and look for)
	for (auto &w : k_weapons) if (w.weapon != _weapon_pistol && n64_weapon_usable(player, w.weapon)) return true;
	return false;
}
static int guns_of(short player) { if (n64_gun_game) return 3; int n = 0; for (auto &w : k_weapons) n += n64_weapon_usable(player, w.weapon); return n; }
static float use_of(const player_data *p, short type, bool armed)
{
	const int e = p->suit_energy;
	auto health = [&](int full) { return e >= full ? 0.f : e < 60 ? 25.f : e < 110 ? 12.f : 4.f; };
	switch (type) {
		case _i_energy_powerup: return health(PLAYER_MAXIMUM_SUIT_ENERGY);
		case _i_double_energy_powerup: return health(2 * PLAYER_MAXIMUM_SUIT_ENERGY) * 1.3f;
		case _i_triple_energy_powerup: return health(3 * PLAYER_MAXIMUM_SUIT_ENERGY) * 1.6f;
		case _i_invincibility_powerup: return 9;
		case _i_invisibility_powerup: return p->invisibility_duration ? 0 : 5;
		case _i_oxygen_powerup: return p->suit_oxygen < 3 * 60 * TICKS_PER_SECOND ? 6 : 0;
	}
	for (auto &w : k_weapons) {
		const int have = MAX(p->items[w.item], 0);
		if (type == w.item) return !have ? w.use * (armed ? 1.f : 1.8f) : have < 2 && (type == _i_magnum || type == _i_shotgun) ? 4.f : 0.f;
		if (type == w.ammo && have) { const int spare = MAX(p->items[w.ammo], 0); return spare < 4 ? w.use * (4 - spare) / 8.f : 0.f; }
	}
	if (type == _i_assault_grenade_magazine && p->items[_i_assault_rifle] > 0 && p->items[type] < 4) return lifts_with_buttons() ? 5 : 2;
	return 0;
}
static bool enemies(const player_data *a, const player_data *b) { return a != b && (n64_infection ? n64_infection_enemies(a, b) : a->team != b->team); }	// (every man for himself: no two colours are the same)
static short ball_carrier() { for (short i = 0; i < dynamic_world->player_count; i++) if (get_player_data(i)->items[BALL_ITEM_BASE + 1] > 0) return i; return NONE; }	// (network_games.cpp: SINGLE_BALL_COLOR)

// Something over a lift that only a switch moves: 0 it can be had as it is, 1 with a grenade at the switch, -1 not (at all, or without one)
static int over_a_lift(short me, const object_data *o)
{
	if (!lift_button(o->polygon, nullptr)) return 0;
	const polygon_data *q = get_polygon_data(o->polygon); const platform_data *p = get_platform_data(q->permutation);
	const player_data *pl = get_player_data(me);
	const bool on = get_object_data(pl->object_index)->polygon == o->polygon;
	auto in_reach = [&](int32 floor) { return o->location.z <= floor + 800 && o->location.z >= floor - 700; };
	if (!in_reach(p->maximum_floor_height)) return in_reach(p->minimum_floor_height) ? 0 : -1;
	if (on && (in_reach(q->floor_height) || PLATFORM_IS_ACTIVE(p))) return 0;	// (there, or on the way up)
	// (up there without it: one to call it down; one to go up, and one to come down again)
	return n64_bot_grenades(me) + (g_bots[me - g_first].lob_wait > 0 ? 1 : 0) >= (q->floor_height > p->minimum_floor_height + WORLD_ONE / 2 ? 3 : 2) ? 1 : -1;
}
// The same for a recharger beside such a lift's top (Lack of Vision's double one); with nothing to wait for (0) it's within reach
static bool lift_is_up(short polygon) { const polygon_data *q = get_polygon_data(polygon); return q->floor_height >= platform_of(q)->maximum_floor_height - 100; }
static int charger_over_a_lift(short me, const charger_t &c)
{
	if (!lift_button(c.stand_polygon, nullptr)) return 0;
	const polygon_data *q = get_polygon_data(c.stand_polygon); const platform_data *p = platform_of(q);
	if (get_object_data(get_player_data(me)->object_index)->polygon == c.stand_polygon && (lift_is_up(c.stand_polygon) || PLATFORM_IS_ACTIVE(p))) return 0;
	return n64_bot_grenades(me) + (g_bots[me - g_first].lob_wait > 0 ? 1 : 0) >= (q->floor_height > p->minimum_floor_height + WORLD_ONE / 2 ? 3 : 2) ? 1 : -1;
}
// someone it saw or picked up a moment ago is by the button of this crusher (not Easy)
static bool at_the_button(const bot_t &b, short crusher)
{
	if (g_skill > 0 && dynamic_world->tick_count - b.last_tick < 2 * TICKS_PER_SECOND)
		for (int i = 0; i < g_button_count; i++) if (!g_buttons[i].lift && g_buttons[i].platform == crusher && distance_of(b.last_at, g_buttons[i].stand) < 2.5f * WORLD_ONE) return true;
	return false;
}
static int charger_key(int k) { return -100 - k; }	// (among the things it has given up on for a while: no_item)
// An enemy using a recharger that stands on that floor, near enough to hear it (the sound carries that far for anyone)
static short charging_on(const player_data *p, short platform)
{
	for (short i = 0; i < dynamic_world->player_count; i++) {
		const player_data *o = get_player_data(i);
		if (!enemies(p, o) || PLAYER_IS_DEAD(o) || o->control_panel_side_index == NONE || get_object_data(o->object_index)->polygon != platform) continue;
		if (distance_of(flat(p->location), flat(o->location)) < 24 * WORLD_ONE) return i;
	}
	return NONE;
}
static bool untouchable(short me, const player_data *o);
// An enemy on a lift a switch works, as far as it can tell: in view, picked up a moment ago, or heard there
// (their shots, or the lift going) (the user's idea: they're seen to first, and only then is it got on)
static short rider(short me, const bot_t &b, short lift)
{
	const player_data *p = get_player_data(me);
	if (!lift_button(lift, nullptr)) return NONE;
	for (short i = 0; i < dynamic_world->player_count; i++) {
		const player_data *o = get_player_data(i);
		if (!enemies(p, o) || PLAYER_IS_DEAD(o) || get_object_data(o->object_index)->polygon != lift) continue;
		if (i == b.target || (b.last_polygon == lift && dynamic_world->tick_count - b.last_tick < 3 * TICKS_PER_SECOND) ||
			(distance_of(flat(p->location), flat(o->location)) < 12 * WORLD_ONE && (n64_player_is_shooting(i) || PLATFORM_IS_ACTIVE(platform_of(get_polygon_data(lift)))))) return i;
	}
	return NONE;
}
static bool in_lava(const player_data *p)
{
	return burns(get_polygon_data(get_object_data(p->object_index)->polygon), p->location.z) == 2;
}
// (Marathon 2's Versus maps have no alien weapon, Infinity's do (the user): the shotgun as well, then)
static bool its_own(const style_t &style, short weapon) { return weapon == style.favourite || (style.favourite == _weapon_alien_shotgun && weapon == _weapon_shotgun); }
static bool favourite(const style_t &style, short item)	// its own gun, or rounds for it
{
	for (auto &w : k_weapons) if (its_own(style, w.weapon) && (item == w.item || item == w.ammo)) return true;
	return false;
}
static bool blasts(short item)	// what Boomer's after (the user's idea)
{
	return item == _i_missile_launcher || item == _i_missile_launcher_magazine || item == _i_assault_grenade_magazine || item == _i_plasma_pistol || item == _i_plasma_magazine;
}
static short nearest_prey(short me)
{
	const world_point2d at = flat(get_player_data(me)->location);
	short who = NONE; float least = 1e9f;
	for (short i = 0; i < dynamic_world->player_count; i++) if (prey(i)) if (const float d = distance_of(at, flat(get_player_data(i)->location)); d < least) { least = d; who = i; }
	return who;
}
static void choose_goal(short me, bot_t &b)
{
	const player_data *p = get_player_data(me);
	const object_data *body = get_object_data(p->object_index);
	const int now = dynamic_world->tick_count, game = GET_GAME_TYPE();
	b.think = 25 + chance(12);
	b.rockets = g_skill >= 2 && b.fuse <= 0 && n64_bot_rocket_ready(me) >= 0;
	search(b, body->polygon);
	const bool armed = well_armed(me);
	style_t style = k_style[b.style];
	if (b.blow) { style.health = 3.f; style.guns = 0; }
	if (n64_zombie(me)) { style.health = style.guns = 0; style.chase = 5; style.brave = -1; style.remember = 400; style.roams = style.armed_first = false; b.camp = 0; }	// (after someone, and nothing else)
	float best = 0; int goal = G_NONE, object = NONE; short polygon = NONE; world_point2d at = { 0, 0 };
	auto offer = [&](float use, int kind, int what, short poly, const world_point2d &where) {
		if (use <= 0 || poly < 0 || poly >= g_polygons || g_cost[poly] == INT32_MAX) return;
		// (nothing's worth going into lava for but things to have, and those with the health for it; where it comes and goes, not when weak)
		const polygon_data *q = get_polygon_data(poly); const int hot = burns(q, q->floor_height);
		if (hot == 2 || (hot && p->suit_energy < 60)) return;
		float worth = use / (g_cost[poly] / (float) WORLD_ONE + 4.f);
		if (kind == b.goal && what == b.goal_object) worth *= 1.3f;	// (not back and forth between two)
		if (worth > best) { best = worth; goal = kind; object = what; polygon = poly; at = where; }
	};
	const bool have_ball = game == _game_of_kill_man_with_ball && p->items[BALL_ITEM_BASE + 1] > 0;
	for (short i = 0; i < MAXIMUM_OBJECTS_PER_MAP; i++) {
		const object_data *o = &objects[i];
		if (!SLOT_IS_USED(o) || GET_OBJECT_OWNER(o) != _object_is_item || OBJECT_IS_INVISIBLE(o)) continue;
		bool skip = false;
		for (auto &k : b.no_item) if (k.object == i && k.until > now) skip = true;
		if (skip) continue;
		if (o->permutation == BALL_ITEM_BASE + 1 && game == _game_of_kill_man_with_ball) offer(60, G_OBJECTIVE, i, o->polygon, flat(o->location));
		else if (const int lift = over_a_lift(me, o); lift >= 0) {
			const bool riding = o->polygon == body->polygon && lift_button(o->polygon, nullptr);
			if (const short who = riding ? (short) NONE : rider(me, b, o->polygon); who != NONE) {	// (up there: something else till they're down)
				const player_data *e = get_player_data(who);
				if (!lift_is_up(o->polygon) && p->suit_energy > 40 && now > b.no_chase && !untouchable(me, e)) offer(30, G_ENEMY, who, o->polygon, flat(e->location));
				continue;
			}
			const short type = o->permutation;
			const float taste = type == _i_energy_powerup || type == _i_double_energy_powerup || type == _i_triple_energy_powerup ? style.health : style.overloads && blasts(type) ? 2.f : favourite(style, type) ? MAX(style.guns, 1.8f) : style.guns;
			offer(use_of(p, type, armed) * taste * (riding ? 3.f : lift ? 1.5f : 1.f), G_ITEM, i, o->polygon, flat(o->location));
		}
	}
	if (!have_ball) for (int k = 0; k < g_button_count; k++) {	// an enemy on a crushing floor, and its button not far
		const button_t &n = g_buttons[k];
		if (n.lift || body->polygon == n.platform || n.stand_polygon >= g_polygons) continue;
		if (g_cost[n.stand_polygon] < 24 * WORLD_ONE && charging_on(p, n.platform) != NONE) { offer(45, G_BUTTON, k, n.stand_polygon, n.stand); continue; }	// (heard at the recharger that's on it)
		if (b.target != NONE ? get_object_data(get_player_data(b.target)->object_index)->polygon == n.platform : b.last_polygon == n.platform && now - b.last_tick < 60)
			if (n.stand_polygon < g_polygons && g_cost[n.stand_polygon] < 6 * WORLD_ONE) offer(20, G_BUTTON, k, n.stand_polygon, n.stand);
	}
	if (!have_ball && now - b.last_tick > 60) for (int k = 0; k < g_charger_count; k++) {	// (not with someone just seen)
		const charger_t &c = g_chargers[k];
		const int full = c.power * PLAYER_MAXIMUM_SUIT_ENERGY, e = p->suit_energy;
		if (e > full - 30) continue;
		bool skip = false;
		for (auto &i : b.no_item) if (i.object == charger_key(k) && i.until > now) skip = true;
		if (skip || charger_over_a_lift(me, c) < 0 || (body->polygon != c.stand_polygon && rider(me, b, c.stand_polygon) != NONE)) continue;
		// (a double one gives twice as much as anyone starts with: worth going to unhurt)
		offer((e < 60 ? 22.f : c.power > 1 ? (e < PLAYER_MAXIMUM_SUIT_ENERGY ? 15.f : 9.f * (full - e) / PLAYER_MAXIMUM_SUIT_ENERGY) : e < 110 ? 12.f : 3.f * (full - e) / PLAYER_MAXIMUM_SUIT_ENERGY) * style.health * (b.goal == G_CHARGE && b.goal_object == k ? 2.f : 1.f), G_CHARGE, k, c.stand_polygon, c.stand);
	}
	if (game == _game_of_king_of_the_hill)
		for (short i = 0; i < g_polygons; i++) {
			const polygon_data *h = get_polygon_data(i);
			if (h->type != _polygon_is_hill) continue;
			// (on it: another part of it now and then, not standing still)
			offer((p->suit_energy < 50 ? 12.f : 40.f) * (i == body->polygon && !chance(3) ? .3f : 1.f), G_OBJECTIVE, -2 - i, i, h->center);
		}
	auto chase = [&](short who, float use) {
		const player_data *o = get_player_data(who);
		if (!PLAYER_IS_DEAD(o)) offer(use, G_ENEMY, who, get_object_data(o->object_index)->polygon, flat(o->location));
	};
	if (game == _game_of_kill_man_with_ball && !have_ball) { const short c = ball_carrier(); if (c != NONE && enemies(p, get_player_data(c))) chase(c, 50); }
	if (game == _game_of_tag && dynamic_world->game_player_index == me)
		for (short i = 0; i < dynamic_world->player_count; i++) if (enemies(p, get_player_data(i))) chase(i, 40);
	if (b.blow && !b.bomb) {	// (a room with few ways in, far from where he last knew of anyone; another once he's been found)
		if (b.hide < 0 || b.hide >= g_polygons || now - b.last_tick < 40) {
			float most = -1000; b.hide = NONE;
			for (int k = 0; k < 14; k++) {
				const short i = (short) chance(g_polygons); const polygon_data *h = get_polygon_data(i);
				if (g_cost[i] == INT32_MAX || g_cost[i] > 45 * WORLD_ONE || h->ceiling_height - h->floor_height < HEADROOM || h->type == _polygon_is_platform || h->type == _polygon_is_teleporter || burns(h, h->floor_height)) continue;
				int ways = 0; for (int v = 0; v < h->vertex_count; v++) if (h->adjacent_polygon_indexes[v] != NONE) ways++;
				const float good = MIN(distance_of(h->center, b.last_at) / WORLD_ONE, 20.f) - 5 * ways - g_cost[i] / (3.f * WORLD_ONE);
				if (good > most) { most = good; b.hide = i; }
			}
		}
		if (b.hide != NONE) offer(40, G_PATROL, NONE, b.hide, get_polygon_data(b.hide)->center);
	}
	if (b.bomb) for (short i = 0; i < dynamic_world->player_count; i++) {	// (whoever's nearest, seen or not: there's no time to look for them)
		if (i == me || !enemies(p, get_player_data(i)) || PLAYER_IS_DEAD(get_player_data(i)) || untouchable(me, get_player_data(i))) continue;
		if (const short at = get_object_data(get_player_data(i)->object_index)->polygon; at >= 0 && at < g_polygons && g_cost[at] < 30 * WORLD_ONE) chase(i, 90);
	}
	if (!have_ball && !b.blow && now > b.no_chase && now - b.last_tick < k_skill[g_skill].remember * style.remember / 100 && p->suit_energy > style.brave)
		offer((armed ? 9.f : 6.f) * (!style.armed_first ? style.chase : guns_of(me) < 3 ? .4f : 1.4f), G_ENEMY, b.target != NONE ? b.target : 100, b.last_polygon, b.last_at);
	// (not Predator, nor Mac: with everyone up on something the first zombie had nobody to catch. The user's idea)
	if (holds_out(me) && now >= b.hold_off && !style.roams && style.chase < 1.5f) for (int k = 0; k < g_hold_count; k++) {
		int others = 0;
		for (int i = 0; i < g_count; i++) others += &g_bots[i] != &b && g_bots[i].goal == G_HOLD && g_bots[i].goal_object == k;
		if (others < 3) offer((armed ? 24.f : 7.f) * g_holds[k].good, G_HOLD, k, g_holds[k].polygon, g_holds[k].stand);
	}
	if (style.roams && now - b.last_tick > 60) {	// round the outside: the furthest from the middle of a few rooms, and on there till it's reached
		if (b.goal == G_PATROL && b.path_at < b.path_n - 1 && b.goal_polygon != body->polygon) offer(25, G_PATROL, NONE, b.goal_polygon, b.goal_at);
		else {
			float far = 0; short to = NONE;
			for (int k = 0; k < 8; k++) {
				const short i = (short) chance(g_polygons); const polygon_data *h = get_polygon_data(i);
				if (g_cost[i] < 8 * WORLD_ONE || g_cost[i] > 40 * WORLD_ONE || h->ceiling_height - h->floor_height < HEADROOM || h->type == _polygon_is_platform || h->type == _polygon_is_teleporter || burns(h, h->floor_height)) continue;
				if (const float d = distance_of(h->center, g_middle); d > far) { far = d; to = i; }
			}
			if (to != NONE) offer(25, G_PATROL, NONE, to, get_polygon_data(to)->center);
		}
	}
	if (b.camp > g_charger_count || (b.camp && (p->suit_energy < PLAYER_MAXIMUM_SUIT_ENERGY || (b.camp_until && now > b.camp_until)))) b.camp = 0;
	if (b.camp && !b.camp_until) {	// a spot 1 to 7 squares off with a clear view of it, any of them
		const charger_t &c = g_chargers[b.camp - 1]; int found = 0;
		for (short i = 0; i < g_polygons; i++) {
			const polygon_data *h = get_polygon_data(i);
			if (g_cost[i] > 10 * WORLD_ONE || h->type == _polygon_is_platform || h->type == _polygon_is_teleporter || h->ceiling_height - h->floor_height < HEADROOM || !roomy(i, h->center)) continue;
			if (const media_data *m = h->media_index != NONE ? get_media_data(h->media_index) : nullptr; m && m->height > h->floor_height) continue;	// (not in any liquid)
			const float d = distance_of(h->center, c.stand);
			if (d < 1.2f * WORLD_ONE || d > 7 * WORLD_ONE) continue;
			world_point2d from = h->center, to = c.stand;
			if (!line_is_obstructed(i, &from, c.stand_polygon, &to) && !chance(++found)) { b.camp_polygon = i; b.camp_at = h->center; }
		}
		if (found) b.camp_until = now + (8 + chance(8)) * TICKS_PER_SECOND; else b.camp = 0;
	}
	if (b.camp && now - b.last_tick > 60) { best = 0; offer(1, G_CAMP, b.camp - 1, b.camp_polygon, b.camp_at); }
	if (n64_zombie(me) && g_skill > 0) {
		if (g_pack.state == HUNT && now - g_pack.bite > 4 * TICKS_PER_SECOND && now - g_pack.since > 2 * TICKS_PER_SECOND) {
			int all = 0; for (int i = 0; i < g_count; i++) all += in_pack(g_first + i);
			if (all > 2) if (const short who = nearest_prey(me); who != NONE && now - g_pack.stays[who].since > 3 * TICKS_PER_SECOND) call_pack(me, who);	// (only for someone who's dug in: whoever runs about is caught sooner without)
		}
		const bool called = g_pack.who >> (me - g_first) & 1;
		if (called && g_pack.state == GATHER) { best = 0; offer(1, G_MUSTER, 0, g_pack.polygon, g_pack.at); }
		else if (called && g_pack.state == RUSH && prey(g_pack.prey)) {
			best = 0;
			if (now < g_pack.go) { offer(1, G_MUSTER, 0, g_pack.polygon, g_pack.at); b.think = g_pack.go - now; }
			else chase(g_pack.prey, 90);
			if (const short to = get_object_data(get_player_data(g_pack.prey)->object_index)->polygon; g_pack.flank >> (me - g_first) & 1 && now - g_pack.since < 10 && to >= 0 && to < g_polygons && g_cost[to] != INT32_MAX) {
				bool same = false;
				for (short k = g_from[to]; k != NONE; k = g_from[k]) for (int i = 0; i < g_pack.way_n; i++) same |= g_pack.way[i] == k;
				if (same) g_pack.flank &= ~(1u << (me - g_first));	// (there's no other)
				else g_pack.go = MAX(g_pack.go, now + A1_PIN((g_cost[to] - g_pack.length) / (WORLD_ONE / 8), 0, 3 * TICKS_PER_SECOND));	// (1/8 of a square a tick)
			}
		}
	}
	if (b.run_until > now && (holds_out(me) || b.slinks)) {	// off its ledge: to wherever's furthest from the zombies, and on there till it's reached
		if (b.goal == G_PATROL && b.path_at < b.path_n - 1) { goal = G_PATROL; object = NONE; polygon = b.goal_polygon; at = b.goal_at; }
		else {
			float far = 0;
			for (int k = 0; k < 16; k++) {
				const short i = (short) chance(g_polygons); const polygon_data *h = get_polygon_data(i);
				if (g_cost[i] < 5 * WORLD_ONE || g_cost[i] > 30 * WORLD_ONE || h->ceiling_height - h->floor_height < HEADROOM || h->type == _polygon_is_platform || h->type == _polygon_is_teleporter || burns(h, h->floor_height)) continue;
				float nearest = 60.f * WORLD_ONE;	// (theirs to it, and to the first of the way there: not past them)
				short first = i; for (int n = 0; n < g_polygons && g_from[first] != NONE && g_cost[first] > 4 * WORLD_ONE; n++) first = g_from[first];
				const world_point2d start = get_polygon_data(first)->center;
				for (short z = 0; z < dynamic_world->player_count; z++) if (const player_data *o = get_player_data(z); n64_zombie(z) != b.slinks && !PLAYER_IS_DEAD(o)) nearest = MIN(nearest, MIN(distance_of(h->center, flat(o->location)), 2.f * distance_of(start, flat(o->location))));
				if (nearest > far) { far = nearest; goal = G_PATROL; object = NONE; polygon = i; at = h->center; }
			}
		}
	}
	if (in_lava(p)) {	// out, by the shortest way: often one of the teleporters down there
		int32 least = INT32_MAX; goal = G_NONE;
		for (short i = 0; i < g_polygons; i++) {
			const polygon_data *h = get_polygon_data(i);
			if (g_cost[i] >= least || burns(h, h->floor_height) || h->type == _polygon_is_platform || h->ceiling_height - h->floor_height < HEADROOM) continue;
			least = g_cost[i]; goal = G_PATROL; object = NONE; polygon = i; at = h->center;
		}
	}
	if (goal == G_NONE && (b.goal != G_PATROL || b.path_n == 0 || b.path_at >= b.path_n - 1)) {	// nothing to be had: somewhere else
		for (int k = 0; k < 6 && goal == G_NONE; k++) {
			const short i = (short) chance(g_polygons);
			const polygon_data *h = get_polygon_data(i);
			if (g_cost[i] < 60 * WORLD_ONE && g_cost[i] > 4 * WORLD_ONE && h->ceiling_height - h->floor_height > HEADROOM && !burns(h, h->floor_height)) { goal = G_PATROL; object = NONE; polygon = i; at = h->center; }
		}
	} else if (goal == G_NONE) { goal = G_PATROL; object = NONE; polygon = b.goal_polygon; at = b.goal_at; }
	b.goal = goal; b.goal_object = object; b.goal_polygon = polygon; b.goal_at = at;
	if (goal == G_NONE || !make_path(b, polygon)) { b.path_n = 0; b.goal = G_NONE; }
}

// ---------- each tick

struct wish { bool move, press, stand; int angle; float slow; bool back, fire; };	// which way to go, or to stand still (not turning either: a teleporter wants that)
static void follow_path(short me, bot_t &b, wish &w)
{
	const player_data *p = get_player_data(me);
	const short here = get_object_data(p->object_index)->polygon;
	const world_point2d at = flat(p->location);
	if (b.path_n <= 0) return;
	int i = -1;
	for (int k = b.path_at; k < b.path_n; k++) if (b.path[k] == here) { i = k; break; }
	if (i < 0) { if (b.think > 4) b.think = 4; i = b.path_at; }	// (off it, a corner cut or a fall: on towards it, a new one soon)
	else b.path_at = i;
	auto go = [&](const world_point2d &to) { w.angle = arctangent(to.x - at.x, to.y - at.y); w.move = true; };
	if (i >= b.path_n - 1) {	// the last: right to it
		const float d = distance_of(at, b.goal_at);
		if (d > (b.goal == G_MUSTER ? 1100 : 150)) go(b.goal_at);
		else {
			if (b.goal == G_ITEM && !(lift_button(here, nullptr) && PLATFORM_IS_ACTIVE(platform_of(get_polygon_data(here)))) && ++b.wait > TICKS_PER_SECOND) {	// (there, and it can't be picked up)
				auto &k = b.no_item[b.no_item_at++ % NO_ITEMS];
				k.object = b.goal_object; k.until = dynamic_world->tick_count + 20 * TICKS_PER_SECOND;
				b.wait = 0; b.think = 0;
			}
			if (b.goal != G_ITEM && b.goal != G_CAMP && b.goal != G_HOLD && b.goal != G_MUSTER && b.think > 5) b.think = 5;
		}
		return;
	}
	const short next = b.path[i + 1];
	const polygon_data *pa = get_polygon_data(b.path[i]), *pb = get_polygon_data(next);
	int edge = -1; int32 longest = -1;
	for (int k = 0; k < pa->vertex_count; k++) if (pa->adjacent_polygon_indexes[k] == next) { const int32 l = get_line_data(pa->line_indexes[k])->length; if (l > longest) { longest = l; edge = k; } }
	if (edge < 0) for (int k = 0; k < g_jump_count; k++) if (g_jumps[k].from == b.path[i] && g_jumps[k].to == next && (!g_jumps[k].rocket || b.rockets)) {
		if (here == b.path[i]) { b.jump = k; b.jump_ticks = 0; b.running = b.flew = false; } else go(pa->center);
		return;
	}
	if (edge < 0) {	// a teleporter: to its middle, and quite still
		if (distance_of(at, pa->center) > 300 && here == b.path[i]) go(pa->center); else w.stand = true;
		if (++b.wait > 5 * TICKS_PER_SECOND) { b.wait = 0; block(b, b.path[i], next); }
		return;
	}
	// a point on the line between them: the nearest to the way straight on, clear of its ends by a player's radius
	const world_point2d e0 = get_endpoint_data(pa->endpoint_indexes[edge])->vertex, e1 = get_endpoint_data(pa->endpoint_indexes[(edge + 1) % pa->vertex_count])->vertex;
	const world_point2d far = i + 2 < b.path_n ? pb->center : b.goal_at;
	const float lx = e1.x - e0.x, ly = e1.y - e0.y, len = MAX(sqrtf(lx * lx + ly * ly), 1.f), dx = far.x - at.x, dy = far.y - at.y, cross = dx * ly - dy * lx;
	float t = fabsf(cross) > 1.f ? ((e0.x - at.x) * dy - (e0.y - at.y) * dx) / cross : .5f;	// (where at->far cuts it)
	const float edge_room = MIN((RADIUS + 60) / len, .5f);
	t = A1_PIN(t, edge_room, 1.f - edge_room);
	const float to_line = fabsf((at.x - e0.x) * ly - (at.y - e0.y) * lx) / len;
	// a little past it, on the other side
	float nx = -ly / len, ny = lx / len;
	if ((pb->center.x - e0.x) * nx + (pb->center.y - e0.y) * ny < 0) { nx = -nx; ny = -ny; }
	world_point2d to;
	for (int k = 0; k < 5; k++, t += (.5f - t) * .3f) {	// (in a sharp corner that's in the wall: nearer the middle)
		to.x = (world_distance) A1_PIN(e0.x + lx * t + nx * 160, -32000.f, 32000.f); to.y = (world_distance) A1_PIN(e0.y + ly * t + ny * 160, -32000.f, 32000.f);
		world_point2d deep = { (world_distance) A1_PIN(to.x + nx * 100, -32000.f, 32000.f), (world_distance) A1_PIN(to.y + ny * 100, -32000.f, 32000.f) };
		if (point_in_polygon(next, &deep)) break;
	}
	const int32 step = pb->floor_height - MAX(pa->floor_height, p->location.z), room = MIN(pa->ceiling_height, pb->ceiling_height) - MAX(pa->floor_height, pb->floor_height);
	if (step > STEP || room < HEADROOM) {	// shut, or the lift's elsewhere
		const platform_data *door = platform_of(pb);
		b.still = 0;
		// (a lift that's up: three seconds, unless it's on its way down. The user saw them stand there for eight, against the wall
		// and with their backs to whoever was shooting)
		const bool lift_up = door && !PLATFORM_IS_DOOR(door) && step > STEP;
		const bool coming = lift_up && PLATFORM_IS_MOVING(door) && !PLATFORM_IS_EXTENDING(door);
		if (++b.wait > (lift_up && !coming ? 3 : 8) * TICKS_PER_SECOND) { b.wait = 0; block(b, b.path[i], next); return; }
		if (lift_up) b.beside = 1, b.wait_yaw = arctangent(at.x - to.x, at.y - to.y);
		if (lift_up && (PLATFORM_IS_ACTIVE(door) || !platform_is_legal_player_target(pb->permutation)) && here == b.path[i]) {	// a step back from it, to see it and the room
			if (to_line < 1100) {
				const int back = arctangent(at.x - to.x, at.y - to.y);
				world_point2d behind = at; translate_point2d(&behind, 500, back);
				const short poly = find_new_object_polygon((world_point2d *) &at, &behind, here);
				if (poly != NONE && abs(get_polygon_data(poly)->floor_height - p->location.z) <= STEP && burns(get_polygon_data(poly), get_polygon_data(poly)->floor_height) != 2) { w.move = true; w.angle = back; }
			}
			else if (to_line > 1800) go(to);
			return;
		}
		if (door && platform_is_legal_player_target(pb->permutation)) {
			if (to_line > 330) go(to);
			else w.angle = arctangent(to.x - at.x, to.y - at.y);
			const int off = abs(signed_angle(w.angle - p->facing));
			// (one press, not while it's moving: that turns it round)
			if (b.press_wait <= 0 && !PLATFORM_IS_MOVING(door) && off < 40 && to_line < 900) { w.press = true; b.press_wait = 20; }
			w.slow = 1;
		}
		else if (const platform_data *lift = platform_of(pa); !door && lift) {
			b.beside = 2;
			const bool idle = here == b.path[i] && !PLATFORM_IS_ACTIVE(lift);
			int off = -1;
			if (idle && b.wait > 20 && PLATFORM_IS_PLAYER_CONTROLLABLE(lift))	// (it starts when it's stepped on: off it, and on again)
				for (int k = 0; k < pa->vertex_count && off < 0; k++) if (const short q = pa->adjacent_polygon_indexes[k]; q != NONE) {
					const polygon_data *pq = get_polygon_data(q);
					if (!platform_of(pq) && abs(pq->floor_height - pa->floor_height) <= STEP - 50 && pq->ceiling_height - MAX(pq->floor_height, pa->floor_height) >= HEADROOM) off = q;
				}
			if (off >= 0) go(get_polygon_data(off)->center);
			else if (distance_of(at, pa->center) > 250) go(pa->center);	// (riding it)
			if (idle && lift_button(here, nullptr) && pa->floor_height > lift->minimum_floor_height + WORLD_ONE && dynamic_world->tick_count >= b.stuck_until) b.stuck = true;
		}
		else if (to_line > 700) go(to);
		return;
	}
	b.wait = 0;
	go(to);
}
// Done on a lift and it isn't going up: off it as soon as there's room to walk out, whatever the drop (falling doesn't
// hurt). The user saw one ride Lack of Vision's all the way down first
static bool step_off(const bot_t &b, const player_data *p, short here, const platform_data *lift)
{
	if ((PLATFORM_IS_MOVING(lift) && PLATFORM_IS_EXTENDING(lift)) || b.path_at + 1 >= b.path_n || b.path[b.path_at] != here) return false;
	const polygon_data *pa = get_polygon_data(here), *pb = get_polygon_data(b.path[b.path_at + 1]);
	return pb->floor_height - MAX(pa->floor_height, p->location.z) <= STEP && MIN(pa->ceiling_height, pb->ceiling_height) - MAX(pa->floor_height, pb->floor_height) >= HEADROOM;
}
// Teammates going opposite ways ran into each other and stayed there (the user's find): each keeps to its right, so they
// pass; where there's no room for two, the one with the higher number backs off till the other's through
static void past_teammates(short me, bot_t &b, wish &w)
{
	const player_data *p = get_player_data(me);
	const world_point2d at = flat(p->location);
	const short here = get_object_data(p->object_index)->polygon;
	const int now = dynamic_world->tick_count;
	auto near_by = [&](const player_data *o, float reach) { return !PLAYER_IS_DEAD(o) && abs(o->location.z - p->location.z) < WORLD_ONE * 4 / 5 && distance_of(at, flat(o->location)) < reach; };
	auto free_way = [&](int way, int far) {
		world_point2d ahead = at; translate_point2d(&ahead, far, NORMALIZE_ANGLE(way));
		const short poly = find_new_object_polygon((world_point2d *) &at, &ahead, here);
		if (poly == NONE) return false;
		const polygon_data *q = get_polygon_data(poly);
		return poly == here || (abs(q->floor_height - p->location.z) <= STEP && q->ceiling_height - q->floor_height >= HEADROOM && burns(q, q->floor_height) != 2);
	};
	if (b.yield > 0) {
		b.yield--;
		const player_data *o = get_player_data(b.yield_to);
		if (!near_by(o, 1.6f * WORLD_ONE)) b.yield = 0;
		else {
			const int away = arctangent(at.x - o->location.x, at.y - o->location.y);
			static const int16 k_turn[] = { 128, -128, 90, -90, 0, 45, -45 };	// (aside if there's room there, or back)
			for (int k = 0; k < 7; k++) if (free_way(away + k_turn[k], 600)) { w.move = true; w.angle = NORMALIZE_ANGLE(away + k_turn[k]); break; }
			b.still = 0; b.dodge = 0; b.still_at = at;
			return;
		}
	}
	// a teammate's at the recharger it's going to, or nearer to it: waits a step off, and after eight seconds goes elsewhere
	if (b.goal == G_CHARGE && distance_of(at, b.goal_at) < 1200) for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) {
		const player_data *o = get_player_data(i);
		if (i == me || enemies(p, o) || !near_by(o, 1.6f * WORLD_ONE) || distance_of(flat(o->location), b.goal_at) > MIN(500.f, distance_of(at, b.goal_at))) continue;
		b.still = b.meet = b.dodge = 0; b.still_at = at;
		if (++b.queue > 8 * TICKS_PER_SECOND) {
			auto &k = b.no_item[b.no_item_at++ % NO_ITEMS]; k.object = charger_key(b.goal_object); k.until = now + 12 * TICKS_PER_SECOND;
			b.queue = 0; b.think = 0; b.goal = G_NONE; b.path_n = 0;
		}
		const int away = arctangent(at.x - o->location.x, at.y - o->location.y);
		w.move = distance_of(at, flat(o->location)) < 750 && free_way(away, 400);
		w.angle = w.move ? away : NORMALIZE_ANGLE(w.angle);
		return;
	}
	b.queue = 0;
	struct { int to, clear; } mates[PLAYERS]; int n = 0; bool ahead = false;
	short who = NONE; float nearest = 640; const int want = signed_angle(w.angle); const angle way = NORMALIZE_ANGLE(want);
	for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) {
		const player_data *o = get_player_data(i);
		if (i == me || enemies(p, o) || !near_by(o, 1.5f * WORLD_ONE)) continue;
		const float d = distance_of(at, flat(o->location));
		// (going the same way, and not slowly: behind them is fine)
		const world_point3d &was = g_history[i].at[(now - 4 + HISTORY) % HISTORY];
		if (d > 470 && ((o->location.x - was.x) * cosine_table[way] + (o->location.y - was.y) * sine_table[way]) / TRIG_MAGNITUDE > 150) continue;
		// how far off straight at them it has to go to clear them. Touching, a step that brings the two any nearer
		// doesn't happen at all (legal_player_move): so sideways and a little back
		mates[n].to = arctangent(o->location.x - at.x, o->location.y - at.y);
		mates[n].clear = d < 470 ? 150 : d < 640 ? 100 : (int) (38000.f / d) + 10;
		if (abs(signed_angle(mates[n].to - want)) < mates[n].clear) { ahead = true; if (d < nearest) { nearest = d; who = i; } }
		n++;
	}
	if (who != NONE) b.meet++; else if (b.meet) b.meet--;
	if (!ahead) return;
	if (b.meet > 20) {
		b.meet = 0;
		// (not to one who's only standing there: round them, or another way, as with anything else)
		const bool person = !n64_is_bot(who);
		if (who != NONE && (person || (me > who && g_bots[who - g_first].meet > 5))) {
			b.yield = 60; b.yield_to = who;
			if (person && b.path_at + 1 < b.path_n) block(b, b.path[b.path_at], b.path[b.path_at + 1]);	// (they may stay there)
			return;
		}
	}
	// the way nearest to its own that clears them all, sooner to the right than to the left
	int best = 1000, turn = 0;
	for (int k = -240; k <= 240; k += 16) {
		const int cost = k < 0 ? 60 - k : k;
		if (cost >= best) continue;
		bool good = true;
		for (int i = 0; i < n && good; i++) good = abs(signed_angle(mates[i].to - want - k)) >= mates[i].clear;
		if (good && free_way(want + k, 450)) { best = cost; turn = k; }
	}
	if (best < 1000) { w.angle = NORMALIZE_ANGLE(want + turn); b.dodge = 0; }
}
// A running jump: to the start of the run-up, round to face it, and straight on till it lands. True while that goes on
static bool jump_gap(short me, bot_t &b, wish &w)
{
	if (b.jump < 0 || b.jump >= g_jump_count) return false;
	const jump_t &j = g_jumps[b.jump];
	const player_data *p = get_player_data(me);
	const world_point2d at = flat(p->location);
	const short here = get_object_data(p->object_index)->polygon;
	const bool in_air = p->variables.position.z > p->variables.floor_height + WORLD_TO_FIXED(20);
	w.press = false; w.slow = 1; b.wait = 0; b.jump_ticks++;
	const int ready = j.rocket ? n64_bot_rocket_ready(me) : 1;
	if (j.rocket && !b.running && ready < 0) { b.jump = -1; b.think = 0; return false; }	// (used it on someone)
	if (j.rocket && !b.running && get_player_desired_weapon(me) != _weapon_missile_launcher) ready_weapon(me, _weapon_missile_launcher);
	if (!b.running) {
		if (b.jump_ticks > 8 * TICKS_PER_SECOND || p->location.z < j.high - WORLD_ONE / 2 - (platform_of(get_polygon_data(j.from)) ? 8 * WORLD_ONE : 0)) { const jump_t was = j; b.jump = -1; block(b, was.from, was.to); return false; }	// (fallen off, or it never comes up)
		for (short i = g_first; i < me; i++) {	// (one at a time, from the other side too: a teammate with a lower number goes first)
			const player_data *o = get_player_data(i); const bot_t &q = g_bots[i - g_first];
			if (enemies(p, o) || PLAYER_IS_DEAD(o) || q.jump < 0 || q.jump >= g_jump_count || abs(o->location.z - p->location.z) > WORLD_ONE) continue;
			const float far = distance_of(at, flat(o->location));
			if (far > WORLD_ONE * 5 / 4) continue;
			w.angle = arctangent(at.x - o->location.x, at.y - o->location.y);
			world_point2d back = at; translate_point2d(&back, 400, w.angle);
			const short poly = far < 900 ? find_new_object_polygon((world_point2d *) &at, &back, here) : (short) NONE;
			w.move = poly != NONE && abs(get_polygon_data(poly)->floor_height - p->location.z) <= STEP;
			return true;
		}
		if (distance_of(at, j.start) > 120) { w.move = true; w.angle = arctangent(j.start.x - at.x, j.start.y - at.y); return true; }
		w.move = false; w.back = j.rocket; w.angle = arctangent(j.land.x - at.x, j.land.y - at.y);
		if (ready > 0 && abs(signed_angle(w.angle + (w.back ? HALF_CIRCLE : 0) - p->facing)) <= 3 && p->location.z > j.high - 40) { b.running = true; b.jump_ticks = 0; }
		return true;
	}
	if (in_air) b.flew = true;
	if (here == j.to && !in_air) { b.jump = -1; b.think = 0; b.path_n = 0; return false; }
	// (missed: down, and too low to be on its way up onto the far side)
	const bool in = b.flew && in_lava(p);
	if (in || (b.flew && !in_air && here != j.from && p->location.z < get_polygon_data(j.to)->floor_height - STEP - 20) || b.jump_ticks > 75) {
		g_jumps[b.jump].cost += (in ? 30 : 8) * WORLD_ONE;	// (and everyone's warier of that one for the rest of the match)
		const jump_t was = j; b.jump = -1; block(b, was.from, was.to); return false;
	}
	w.move = true; w.back = j.rocket; w.angle = arctangent(j.land.x - at.x, j.land.y - at.y);
	// (the edge holds it for nearly another radius: the last moment on the ground, where a push fades four times as fast)
	w.fire = j.rocket && !in_air && !b.flew && distance_of(at, j.start) > j.run - 40 && distance_of(at, j.start) < j.run + 250;
	return true;
}
// At a shield recharger: up to it, one press, and then quite still (moving or turning stops it) till it's full
static bool recharge(short me, bot_t &b, wish &w)
{
	if (b.goal != G_CHARGE || b.goal_object < 0 || b.goal_object >= g_charger_count) { b.charge_wait = 0; return false; }
	const charger_t &c = g_chargers[b.goal_object];
	const player_data *p = get_player_data(me);
	const world_point2d at = flat(p->location);
	if (distance_of(at, c.stand) > 200) return false;
	if (lift_button(c.stand_polygon, nullptr) && (get_object_data(p->object_index)->polygon != c.stand_polygon || !lift_is_up(c.stand_polygon))) return false;	// (not up there yet: shoot_button)
	// full, with a good gun or twice anyone's health: now and then it waits for the next one who wants it (the user's idea)
	if (p->suit_energy >= c.power * PLAYER_MAXIMUM_SUIT_ENERGY && g_skill > 0 && !lift_button(c.stand_polygon, nullptr) && (c.power > 1 || well_armed(me)) && chance(100) < k_style[b.style].camp) { b.camp = b.goal_object + 1; b.camp_until = 0; }
	if (p->suit_energy >= c.power * PLAYER_MAXIMUM_SUIT_ENERGY || b.charge_wait > 5 * TICKS_PER_SECOND) { b.charge_wait = 0; b.think = 0; b.goal = G_NONE; b.path_n = 0; return false; }
	if (at_the_button(b, c.stand_polygon)) {	// (not staying under it for that)
		auto &k = b.no_item[b.no_item_at++ % NO_ITEMS]; k.object = charger_key(b.goal_object); k.until = dynamic_world->tick_count + 8 * TICKS_PER_SECOND;
		b.charge_wait = 0; b.think = 0; b.goal = G_NONE; b.path_n = 0; return false;
	}
	b.wait = 0; w.move = false; w.slow = 1;
	if (p->control_panel_side_index == c.side) { b.charge_wait = 0; b.think = MAX(b.think, 10); w.stand = true; return true; }
	b.charge_wait++;
	w.angle = arctangent(c.at.x - at.x, c.at.y - at.y);
	const int off = signed_angle(w.angle - p->facing);
	if (abs(off) > 6) return true;
	w.stand = true;	// (stopped first)
	if (b.press_wait <= 0 && !p->variables.velocity && !p->variables.perpendicular_velocity) { w.press = true; b.press_wait = 20; }
	return true;
}
// The grenade at the lift's switch: true while that's being done, with where to go and look
static bool shoot_button(short me, bot_t &b, wish &w, int *yaw, int *pitch, bool *fire)
{
	const player_data *p = get_player_data(me);
	const world_point2d at = flat(p->location);
	const short here = get_object_data(p->object_index)->polygon;
	const button_t *n = nullptr;
	if (b.stuck) {	// down through the gap below the ceiling round it, at the button furthest away
		float most = 0;
		for (int i = 0; i < g_button_count; i++) if (g_buttons[i].lift && g_buttons[i].platform == here && distance_of(g_buttons[i].at, get_polygon_data(here)->center) > most + 64) { most = distance_of(g_buttons[i].at, get_polygon_data(here)->center); n = &g_buttons[i]; }
		n = lift_target(here, n);
		if (!n || (n64_bot_grenades(me) < 1 && !b.lob_wait)) { b.lob_wait = b.lob_shots = 0; return false; }
	} else {
		const bool charge = b.goal == G_CHARGE && b.goal_object >= 0 && b.goal_object < g_charger_count;
		if ((!charge && (b.goal != G_ITEM || b.goal_object < 0 || !SLOT_IS_USED(&objects[b.goal_object]))) || b.goal_polygon < 0) return false;
		n = lift_button(b.goal_polygon, &at); if (n) n = lift_target(b.goal_polygon, n);
		if (!n || (charge ? charger_over_a_lift(me, g_chargers[b.goal_object]) : over_a_lift(me, &objects[b.goal_object])) != 1) { b.lob_wait = b.lob_shots = 0; return false; }
	}
	const polygon_data *lift = get_polygon_data(n->platform);
	const platform_data *platform = platform_of(lift);
	if (PLATFORM_IS_ACTIVE(platform)) { b.lob_wait = 0; return false; }	// (on its way)
	const bool on = here == n->platform, up = lift->floor_height > platform->minimum_floor_height + WORLD_ONE / 2;
	if (!on && !(up && b.path_at + 2 >= b.path_n)) return false;	// (there first; by the lift, and it's up: called down from there)
	// (one of a lift's two, and it stays at that: walking to the far side of one brings it nearer to the other)
	const int now = dynamic_world->tick_count;
	if (on && b.lob_last > 0 && now >= b.lob_last && now - b.lob_last < 60 && b.lob_button < g_button_count && g_buttons[b.lob_button].platform == n->platform) n = lift_target(n->platform, &g_buttons[b.lob_button]);
	b.lob_button = (int) (n - g_buttons); b.lob_last = now;
	const auto &known = n->lob[up]; const bool knows = on && known.best > 0;	// (work_out_lobs)
	const world_point2d &stand = knows ? known.spot : b.stuck ? n->top : n->stand;
	b.wait = 0;
	if (b.lob_wait > 0) b.lob_long = 0;
	if (b.lob_wait > 0 && --b.lob_wait > 0) { w.move = false; w.press = false; w.slow = 1; w.angle = p->facing; *yaw = p->facing; *pitch = signed_angle(p->elevation); return true; }	// (it's flying)
	if (b.lob_shots >= 3 || b.lob_try > 90) {	// not from here
		if (b.stuck) { b.stuck_until = dynamic_world->tick_count + 5 * TICKS_PER_SECOND; b.lob_shots = b.lob_try = b.lob_wait = 0; return false; }
		auto &k = b.no_item[b.no_item_at++ % NO_ITEMS]; k.object = b.goal == G_CHARGE ? charger_key(b.goal_object) : b.goal_object; k.until = dynamic_world->tick_count + 20 * TICKS_PER_SECOND;
		b.lob_shots = b.lob_try = b.lob_wait = 0; b.think = 0; b.goal = G_NONE; b.path_n = 0; return false;
	}
	w.press = false; w.slow = 1;
	w.move = on && distance_of(at, stand) > (b.lob_try ? 110 : 64);
	if (w.move) w.angle = arctangent(stand.x - at.x, stand.y - at.y);
	// (it can't look that steeply, or the like: one stood there for half a minute)
	if (w.move) b.lob_long = 0; else if (++b.lob_long > 6 * TICKS_PER_SECOND) b.lob_long = 0, b.lob_try = 91;
	if (get_player_desired_weapon(me) != _weapon_assault_rifle) ready_weapon(me, _weapon_assault_rifle);
	static const int8 k_off[] = { 0, 2, -2, 4, -4, 7, -7, 10, -10 };
	*yaw = arctangent(n->at.x - at.x, n->at.y - at.y);
	*pitch = lob_pitch_for(*n, at, p->camera_location.z) + (knows ? known.pitch : 0) + k_off[(b.lob_try / 10) % 9];
	const int ready = n64_bot_grenade_ready(me);
	if (ready < 0) { *fire = dynamic_world->tick_count % 8 < 2; if (b.lob_try <= 90) b.lob_try = 0; return true; }	// (loads it on the way)
	if (w.move) { b.lob_try = 0; return true; }
	if (b.lob_try > 90) return true;
	if (!ready || p->variables.velocity || p->variables.perpendicular_velocity) return true;	// (the gun's still coming up; or still sliding: it would go off to one side)
	if (abs(signed_angle(*yaw - p->facing)) <= 1 && abs(*pitch - signed_angle(p->elevation)) <= 1) {
		b.lob_try++;
		if (n64_bot_grenade_hits(me, n->line)) { *fire = true; b.lob_wait = 45; b.lob_shots++; b.lob_try = 0; }
	}
	return true;
}
// A crushing floor's button, once it's there: held at the ready while they're on it, pressed each time it's down
static bool press_button(short me, bot_t &b, wish &w)
{
	if (b.goal != G_BUTTON || b.goal_object < 0 || b.goal_object >= g_button_count) return false;
	const button_t &n = g_buttons[b.goal_object];
	const player_data *p = get_player_data(me);
	const world_point2d at = flat(p->location);
	if (distance_of(at, n.at) > 1100 || distance_of(at, n.stand) > 420) return false;	// (still walking)
	bool on_it = charging_on(p, n.platform) != NONE;	// (heard, seen or on the motion sensor; it's looking at the button now)
	for (short i = 0; i < dynamic_world->player_count && !on_it; i++) {
		const player_data *o = get_player_data(i);
		if (enemies(p, o) && !PLAYER_IS_DEAD(o) && get_object_data(o->object_index)->polygon == n.platform && distance_of(at, flat(o->location)) < 8 * WORLD_ONE) on_it = true;
	}
	if (on_it) b.last_tick = dynamic_world->tick_count, b.last_polygon = n.platform;
	else if (dynamic_world->tick_count - b.last_tick > 60) { b.think = 0; b.goal = G_NONE; b.path_n = 0; return false; }
	else on_it = b.last_polygon == n.platform;	// (stopped a moment ago by the floor itself: again)
	w.move = distance_of(at, n.stand) > 160; w.angle = w.move ? arctangent(n.stand.x - at.x, n.stand.y - at.y) : arctangent(n.at.x - at.x, n.at.y - at.y);
	w.slow = 1; b.wait = 0;
	if (on_it && !w.move && b.press_wait <= 0 && !PLATFORM_IS_ACTIVE(platform_of(get_polygon_data(n.platform))) && abs(signed_angle(w.angle - p->facing)) < 16) { w.press = true; b.press_wait = MAX(6 - 2 * g_skill, 2); }
	return true;
}
static void note_enemy(bot_t &b, short who)
{
	const player_data *o = get_player_data(who);
	b.last_at = flat(o->location); b.last_polygon = get_object_data(o->object_index)->polygon; b.last_tick = b.saw_tick = dynamic_world->tick_count;
	b.facing = o->facing;
}
static bool in_sight(const player_data *p, const player_data *o)
{
	world_point2d a = flat(p->location), c = flat(o->location);
	return !line_is_obstructed(get_object_data(p->object_index)->polygon, &a, get_object_data(o->object_index)->polygon, &c);
}
// How much each enemy has left, as a player would guess it: from the hits it sees them take. Out of sight
// they may have found a recharger, so back up in about 40 seconds; after a death it's a new one
static void guess_health(bot_t &b, short seen)
{
	for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) {
		const player_data *o = get_player_data(i);
		if (PLAYER_IS_DEAD(o)) { b.health[i] = PLAYER_MAXIMUM_SUIT_ENERGY; b.saw[i] = -1; }
		else if (i == seen) {
			if (b.saw[i] > o->suit_energy) b.health[i] = MAX(b.health[i] - (b.saw[i] - o->suit_energy), 5);
			b.saw[i] = o->suit_energy;
		} else {
			b.saw[i] = -1;
			if (dynamic_world->tick_count % 8 == 0 && b.health[i] < PLAYER_MAXIMUM_SUIT_ENERGY) b.health[i]++;
		}
	}
}
// Only fusion bolts hurt the invincible (the user's idea): without any, they're kept away from till it's nearly over
// (nor does anything hurt the Fat Kid but a punch in the back: from there he isn't. Easy doesn't think of it)
static bool untouchable(short me, const player_data *o) { if (n64_is_fat_kid(o)) return !g_skill || !n64_at_the_back_of(o, &get_player_data(me)->location); return o->invincibility_duration > TICKS_PER_SECOND && !n64_weapon_usable(me, _weapon_plasma_pistol); }
// The alien gun's second trigger shoots to the left and right in turn, 22 degrees off (weapons.cpp, angular_variance): is
// a survivor standing there? (all the time it was no use between bots: 16 of 28 matches won, 21 of 30 without it)
static bool beside_aim(short me)
{
	const player_data *const p = get_player_data(me);
	for (short i = 0; i < dynamic_world->player_count; i++) if (prey(i)) {
		const player_data *const o = get_player_data(i);
		const float d = distance_of(flat(p->location), flat(o->location));
		const int off = abs(signed_angle(arctangent(o->location.x - p->location.x, o->location.y - p->location.y) - p->facing));
		if (d < 12 * WORLD_ONE && abs(off - 32) < (int) (RADIUS * 81.5f / MAX(d, 100.f)) + 4 && in_sight(p, o)) return true;
	}
	return false;
}
// The nearest spot out of an enemy's sight that's a straight walk away, and back: one direction of sixteen a step
static void find_cover(bot_t &b, const player_data *p, short here, const player_data *o)
{
	const int now = dynamic_world->tick_count, k = b.cover_look++ & 15;
	if (k == 0) b.look_best = 1e9f;
	const world_point2d at = flat(p->location); world_point2d them = flat(o->location);
	const short there = get_object_data(o->object_index)->polygon;
	const angle way = NORMALIZE_ANGLE(k * FULL_CIRCLE / 16);
	int hid = 0;
	for (int far = 450; far <= 2250 && far < b.look_best; far += 300) {
		world_point2d q = at; translate_point2d(&q, far, way);
		const short poly = find_new_object_polygon((world_point2d *) &at, &q, here);
		if (poly == NONE) break;
		const polygon_data *r = get_polygon_data(poly);
		if (abs(r->floor_height - p->location.z) > STEP || r->ceiling_height - r->floor_height < HEADROOM || r->type == _polygon_is_platform || r->type == _polygon_is_teleporter || burns(r, r->floor_height)) break;
		if (!line_is_obstructed(poly, &q, there, &them)) { hid = 0; continue; }
		if (++hid == 3 || far >= 2250) { if (hid > 1) b.look_best = far, b.look_spot = q; break; }	// (well round the corner: just behind it, one step of theirs and they saw him again)
	}
	if (k == 15 && b.look_best < 1e8f) { b.spot = b.look_spot; b.spot_tick = now; }
}
static void look(short me, bot_t &b)	// for enemies, every third tick
{
	const player_data *p = get_player_data(me);
	short best = NONE; float best_d = 1e9f;
	for (short i = 0; i < dynamic_world->player_count; i++) {
		const player_data *o = get_player_data(i);
		if (!enemies(p, o) || PLAYER_IS_DEAD(o)) continue;
		const float d = distance_of(flat(p->location), flat(o->location));
		if (d > 30 * WORLD_ONE) continue;
		const bool hidden = o->invisibility_duration > 0 && d > 2.5f * WORLD_ONE && (g_skill < 3 || n64_predator);
		const int now = dynamic_world->tick_count;
		const bool noticed = b.flash_who == i && now < b.flash_until, shot = hidden && g_skill > 0 && n64_player_is_shooting(i);	// (Easy doesn't think of it)
		const int off = abs(signed_angle(arctangent(o->location.x - p->location.x, o->location.y - p->location.y) - p->facing));
		// (once noticed, someone invisible can be made out by their shimmer for as long as they're in plain view and not far off: the user's idea)
		const bool sees = (!hidden || shot || (noticed && d < 10.f * WORLD_ONE)) && (off < (b.alert || g_skill == 3 || (g_skill == 2 && d < 2 * WORLD_ONE && n64_is_fat_kid(p)) ? 256 : 110)) && in_sight(p, o);
		if (!sees) {	// (the motion sensor, as everyone's: moving, and in its range)
			// (the invisible aren't on it)
			if (!(GET_GAME_OPTIONS() & _motion_sensor_does_not_work) && d < 8 * WORLD_ONE && !o->invisibility_duration && !n64_is_fat_kid(o) && b.target == NONE && (o->variables.velocity || o->variables.perpendicular_velocity)) note_enemy(b, i);
			if (hidden && noticed && best == NONE && b.target == i) { best = i; best_d = 1e8f; b.tracking = false; }	// (still at where they were last made out; anyone in plain view first)
			continue;
		}
		if (o->invisibility_duration > 0 && g_skill > 0) {	// noticed: up close, or by a shot out of nowhere in front (the user's idea; from afar only where it came from)
			b.flash_who = i; b.flash_at = o->location; b.flash_until = now + TICKS_PER_SECOND * 3 / 2; b.tracking = d < 10.f * WORLD_ONE;
		}
		else if (b.flash_who == i) b.flash_until = 0;
		float worth = i == b.target ? d * .6f : d;	// (stays on one)
		// (the user's idea: whoever it thinks is nearly done for counts as up to half as far, whoever's over full as further)
		if (g_skill > 0) worth *= b.health[i] <= PLAYER_MAXIMUM_SUIT_ENERGY ? .5f + .5f * b.health[i] / PLAYER_MAXIMUM_SUIT_ENERGY : 1.f + .1f * (b.health[i] / PLAYER_MAXIMUM_SUIT_ENERGY);
		if (b.style == PREDATOR && own_moves(me)) worth *= (b.health[i] < 80 ? .5f : 1.f) * (abs(signed_angle(arctangent(p->location.x - o->location.x, p->location.y - o->location.y) - o->facing)) > 64 ? .6f : 1.f);	// (the weak, and whoever's busy with another)
		if (untouchable(me, o)) worth *= 8.f;	// (anyone else first)
		if (GET_GAME_TYPE() == _game_of_kill_man_with_ball && o->items[BALL_ITEM_BASE + 1] > 0) worth *= .3f;
		if (worth < best_d) { best_d = worth; best = i; }
	}
	if (best != NONE) { if (best != b.target) b.seen = 0; b.target = best; b.unseen = 0; if (best_d < 1e8f) note_enemy(b, best); }
	else if (b.target != NONE && (b.unseen += 3) > 12) { b.target = NONE; b.seen = 0; }
}
// What each gun's good for at up to 2, up to 7 and over 7 squares: by enum
// (tried, 2026-12-25: the pistol first at a distance and the fusion pistol only close by, as 1500 kills between bots
// had it: no better, 240 kills to 261 deaths against 250 to 267)
static const uint8 k_worth[][3] = { { 2, 0, 0 }, { 4, 4, 5 }, { 5, 7, 6 }, { 8, 8, 4 }, { 0, 9, 9 }, { 10, 1, 0 }, { 7, 7, 6 }, { 10, 6, 1 }, { 0, 0, 0 }, { 8, 6, 3 } };
// Worth running in at them: the better gun close by of what it can see they hold, and enough health for it (the
// user's idea). Not with rockets, that burst in its own face
static bool outguns(short me, short who, int guess)
{
	const short mine = get_player_desired_weapon(me), theirs = get_player_desired_weapon(who);
	if (g_skill == 0 || mine < 0 || mine > 9 || theirs < 0 || theirs > 9 || mine == _weapon_missile_launcher || mine == _weapon_fist || theirs == _weapon_ball) return false;
	if (mine == _weapon_assault_rifle && !n64_bot_rifle_rounds(me)) return false;
	const int e = get_player_data(me)->suit_energy;
	auto near = [](short w) { return MAX(k_worth[w][0], k_worth[w][1]); };
	return e >= PLAYER_MAXIMUM_SUIT_ENERGY / 2 && guess <= e + 40 && near(mine) >= near(theirs) + 3;
}
// How far to keep from what someone's holding, 0: as near as you like (the user's idea; not Easy). What only
// works close up is kept out of reach of: a shotgun's spread, flames, fists. Not with something like it in hand,
// that has to go in anyway
static float stand_off(short me, short who)
{
	if (n64_infection && !n64_predator && n64_zombie(who)) return get_player_desired_weapon(me) == _weapon_shotgun ? 3000.f : 5000.f;	// (a punch kills)
	if (g_skill == 0) return 0;
	const short mine = get_player_desired_weapon(me), theirs = get_player_desired_weapon(who);
	if (mine == _weapon_fist || mine == _weapon_flamethrower || mine == _weapon_shotgun) return 0;
	return theirs == _weapon_shotgun ? 5500.f : theirs == _weapon_flamethrower ? 5000.f : theirs == _weapon_fist ? 3500.f : 0;
}
// Who beats whom (the user's yes, 2026-12-26): Ripley Mac, Mac Romero, Romero Arnold, Arnold Ripley. Out of how each aims and moves,
// that a player can learn, not out of more damage. How far off each aims, and how much of someone's way to the side it allows for
// Mac is always weaving, Arnold never steps aside. Romero can't follow someone who weaves or is right on top of him (Arnold
// stops at three squares), and hits whoever comes straight at him; Ripley's the other way round. rattled: 0 to 1, how much what they're doing gets to him (b.rattled eases towards it)
enum { WEAVES = 45, RATTLE = 14 };	// units a tick to the side
static float rattled(const bot_t &b, float aside, float d)
{
	return b.style == JOHN ? aside > WEAVES || d < 2 * WORLD_ONE : b.style == RIPLEY ? aside < WEAVES : 0.f;
}
static float aim_off(short me, const bot_t &b, float d)
{
	if (!own_moves(me)) return 1.f;
	switch (b.style) {
		case RIPLEY: case JOHN: return .3f + RATTLE * MAX(b.rattled - .2f, 0.f);
		case MAC: return d < 2.5f * WORLD_ONE ? 1.4f : 2.5f;	// (close up)
		case PREDATOR: return 1.2f;	// (better at picking off someone who's hurt or busy: look)
		case STYLES: return 2.6f;	// (Harry: the easy one)
	}
	return 1.f;
}
// what flies slowly enough to step out of the way of: whoever faces it never stands still
static bool dodgeable(short who)	// someone with a gun whose shots can be stepped out of the way of
{
	const short theirs = get_player_desired_weapon(who);
	return g_skill > 0 && (theirs == _weapon_missile_launcher || theirs == _weapon_plasma_pistol || theirs == _weapon_alien_shotgun);
}
// What's slow enough to step out of the way of, and coming at it: rockets, grenades, fusion bolts and the alien gun's
// shots (the user's idea, 2026-12-26; bullets are there at once). Only what it could see: in front of it, no wall between. Not
// where the shot's going now but how near it'll come, both going on as they are: one aimed ahead of someone running's no
// danger to them where they are. True: this one'll hit or go off next to it; how many ticks till then, and the side with more room
static bool shot_coming(short me, const bot_t &b, int *ticks, int *way)
{
	const player_data *p = get_player_data(me);
	const world_point2d at = flat(p->location);
	const world_point3d &was = g_history[me].at[(dynamic_world->tick_count - 1 + HISTORY) % HISTORY];
	float mx = at.x - was.x, my = at.y - was.y;
	if (fabsf(mx) + fabsf(my) > 400.f) mx = my = 0;	// (teleported)
	float soonest = 40.f;	// (ticks: ten squares off for a rocket)
	for (int i = 0; i < MAXIMUM_PROJECTILES_PER_MAP; i++) {
		const projectile_data *q = &projectiles[i];
		if (!SLOT_IS_USED(q) || q->owner_index == p->monster_index) continue;
		float speed;	// (projectile_definitions.h)
		switch (q->type) {
			case _projectile_rocket: case _projectile_grenade: case _projectile_alien_weapon: case _projectile_fusion_bolt_minor: speed = 256.f; break;
			case _projectile_fusion_bolt_major: speed = 341.f; break;
			default: continue;
		}
		const object_data *o = get_object_data(q->object_index);
		const angle facing = NORMALIZE_ANGLE(o->facing), up = NORMALIZE_ANGLE(q->elevation);
		const float dx = cosine_table[facing] / (float) TRIG_MAGNITUDE, dy = sine_table[facing] / (float) TRIG_MAGNITUDE;
		const float level = speed * cosine_table[up] / TRIG_MAGNITUDE, x = at.x - o->location.x, y = at.y - o->location.y;
		if (level < 60.f) continue;	// (straight up or down)
		const float vx = dx * level - mx, vy = dy * level - my, v2 = vx * vx + vy * vy;	// (as it sees it coming)
		if (v2 < 100.f) continue;
		const float t = (x * vx + y * vy) / v2;	// ticks to the nearest it gets
		if (t < 2.f || t >= soonest) continue;
		if (fabsf(x - vx * t) + fabsf(y - vy * t) > (q->type == _projectile_alien_weapon ? 450.f : 800.f)) continue;	// (goes by: that one has to touch, the others burst)
		if (q->type != _projectile_grenade) {	// (over its head, or well under it; a grenade falls)
			const float z = o->location.z + speed * sine_table[up] / TRIG_MAGNITUDE * t - p->location.z;
			if (z < -700.f || z > 1120.f) continue;
		}
		const world_point2d from = flat(o->location);
		if (abs(signed_angle(arctangent(from.x - at.x, from.y - at.y) - p->facing)) > (b.alert || g_skill == 3 ? 256 : 110)) continue;
		world_point2d a = at, c = from;
		if (line_is_obstructed(get_object_data(p->object_index)->polygon, &a, o->polygon, &c)) continue;
		soonest = t; *ticks = (int) t;
		// which side: whichever it gets further from the shot's line on by then. (physics_models.h, running: a step aside gains 10 units a
		// tick each tick, to 79, and stops twice as fast: two thirds of a square in the first 14 ticks)
		const float side = -dy * x + dx * y, going = -dy * mx + dx * my;	// (along facing + a quarter)
		auto gets_to = [&](float dir) { float v = going, at_then = side; for (int k = (int) t; k > 0; k--) { v += dir * (v * dir < 0 ? 20.f : fabsf(v) < 79.f ? 10.f : 0.f); at_then += v; } return at_then * dir; };
		const float left = gets_to(-1.f), right = gets_to(1.f);
		*way = NORMALIZE_ANGLE(facing + (right > left + 20.f || (right > left - 20.f && (me + dynamic_world->tick_count / 30) & 1) ? QUARTER_CIRCLE : -QUARTER_CIRCLE));
	}
	return soonest < 40.f;
}
static bool guns_held(short me) { for (auto &w : k_weapons) if (n64_weapon_usable(me, w.weapon)) return true; return false; }
static void choose_weapon(short me, float d, bool fusion, bool last_stand)
{
	const int band = d < 2 * WORLD_ONE ? 0 : d < 7 * WORLD_ONE ? 1 : 2;
	const short now = get_player_desired_weapon(me);
	if (now == _weapon_ball) return;
	const style_t &style = k_style[g_bots[me - g_first].style];
	const bool boomer = style.overloads && g_skill > 0;
	int best = -1; short pick = NONE;
	for (short w = 0; w < 10; w++) {
		if (w == _weapon_ball || !n64_weapon_usable(me, w)) continue;
		if (n64_gun_game && w == _weapon_fist && d > 1.2f * WORLD_ONE && guns_held(me)) continue;	// (its one gun, however bad from here; close enough, a punch sets them back)
		// (only grenades left in the rifle: for the middle distance. The last one's for the way off a lift. The user saw
		// them keep pulling the empty trigger: it counts as having ammo while there are grenades)
		const bool dry = w == _weapon_assault_rifle && !n64_bot_rifle_rounds(me);
		const bool kept = dry && n64_bot_grenades(me) < 2 && lift_button(get_object_data(get_player_data(me)->object_index)->polygon, nullptr);
		static const uint8 k_dry[] = { 0, 6, 1 };
		const int worth = (kept ? 0 : dry ? (last_stand ? 8 : k_dry[band]) : k_worth[w][band]) * 2 + (w == now ? 3 : 0) + (fusion && w == _weapon_plasma_pistol ? 100 : 0) + (last_stand && w == _weapon_missile_launcher ? 50 : 0) +
			(boomer && d > 1.2f * WORLD_ONE ? (w == _weapon_missile_launcher ? 12 : w == _weapon_plasma_pistol ? 4 : w == _weapon_assault_rifle && n64_bot_grenades(me) > 0 ? 6 : 0) : 0) +	// (what bursts, even where it hurts him too)
			(its_own(style, w) && !dry && k_worth[w][band] && (w != _weapon_fist || (d < WORLD_ONE && (!own_moves(me) || (g_bots[me - g_first].target != NONE && g_bots[me - g_first].health[g_bots[me - g_first].target] <= 55)) && GET_GAME_TYPE() != _game_of_king_of_the_hill)) ? style.lean : 0);	// (not a rocket in its own face; a fist only within reach: from two squares off Mac lost twice as often as he won, and against one other he died 31 times with them out for 6 punched: only when one at a run finishes them; and not on the hill, where someone's always within reach and the rest shoot: 54 of his 71 deaths there were with his fists up)
		if (worth > best) { best = worth; pick = w; }
	}
	if (pick != NONE && pick != now) ready_weapon(me, pick);
}

// RAMPANT: knows where everybody is, never runs out of ammunition and heals 6 a second, up to one full bar
// (that it reacts at once, never misses by itself, sees behind it and sees the invisible is in k_skill and look)
static void know_where(short me, bot_t &b, const player_data *p)	// the nearest of the others
{
	if (b.target != NONE) return;
	short who = NONE; float near = 1e9f;
	for (short i = 0; i < dynamic_world->player_count; i++) {
		const player_data *o = get_player_data(i);
		if (!enemies(p, o) || PLAYER_IS_DEAD(o)) continue;
		const float d = distance_of(flat(p->location), flat(o->location));
		if (d < near) { near = d; who = i; }
	}
	if (who != NONE) { const int saw = b.saw_tick; note_enemy(b, who); b.saw_tick = saw; }
}
static void cheat(short me, bot_t &b, player_data *p)
{
	const int now = dynamic_world->tick_count;
	if (now % 5 == 0 && p->suit_energy < PLAYER_MAXIMUM_SUIT_ENERGY) p->suit_energy++;
	if ((now + me) % 15) return;
	static const struct { int8 gun, rounds; } k_feed[] = { { _i_magnum, _i_magnum_magazine }, { _i_plasma_pistol, _i_plasma_magazine }, { _i_assault_rifle, _i_assault_rifle_magazine },
		{ _i_assault_rifle, _i_assault_grenade_magazine }, { _i_missile_launcher, _i_missile_launcher_magazine }, { _i_flamethrower, _i_flamethrower_canister },
		{ _i_shotgun, _i_shotgun_magazine }, { _i_smg, _i_smg_ammo } };
	if (!n64_zombie(me))	// (Predator: two rockets and no more)
	for (auto &f : k_feed) if (p->items[f.gun] > 0 && p->items[f.rounds] < 2) p->items[f.rounds] = 2;
	know_where(me, b, p);
	// (Boomer gets the pistol for his free explosion, if he hasn't found one in the first half minute)
	if (k_style[b.style].overloads && !b.blasted && !n64_zombie(me) && now > 30 * TICKS_PER_SECOND && p->items[_i_plasma_pistol] <= 0 && !n64_gun_game) p->items[_i_plasma_pistol] = 1;
}

uint32_t n64_bot_flags(short me)
{
	if (!n64_is_bot(me) || !search_ready()) return 0;
	bot_t &b = g_bots[me - g_first];
	const skill_t &skill = k_skill[g_skill];
	player_data *p = get_player_data(me);
	const int now = dynamic_world->tick_count;
	if (g_history_tick != now) {	// where everyone was, for the aim's delay
		g_history_tick = now;
		note_tides();
		if (n64_infection) lead_pack();
		for (int k = 0; k < 4; k++) look_at_ways(g_ways_at++ % g_polygons);	// (doors and liquids as they are now)
		for (short i = 0; i < dynamic_world->player_count && i < PLAYERS; i++) g_history[i].at[now % HISTORY] = get_player_data(i)->location;
		work_out_lobs(me);
	}
	if (PLAYER_IS_DEAD(p)) {
		if (b.goal == G_HOLD && b.goal_object < g_hold_count && now > 12 * TICKS_PER_SECOND) g_holds[b.goal_object].good *= .75f;	// (not such a good one. Not whoever the countdown picked)
		if (b.trail_n) for (int i = 0; i < b.trail_n; i++) { auto &k = b.deadly[b.deadly_at++ % 8]; k.polygon = b.trail[i]; k.until = now + 25 * TICKS_PER_SECOND; }
		b.trail_n = b.taste_until = 0;
		b.cover = b.cover_next = b.out_since = 0; b.spot_tick = -1000;
		b.shot_until = 0; b.shot_last = -100;
		b.escape = b.hold_off = b.run_until = 0; b.slinks = false;
		b.jump = -1; b.target = NONE; b.path_n = 0; b.goal = G_NONE; b.think = 0; b.seen = b.wait = b.alert = b.idle = b.camp = b.after = 0; b.energy = 0; b.last_tick = -100000;
		if (!PLAYER_IS_TOTALLY_DEAD(p)) { b.dead = 0; return 0; }
		return ++b.dead > 40 && b.dead % 8 == 0 ? _action_trigger_state : 0;
	}
	b.dead = 0;
	if (PLAYER_IS_TELEPORTING(p)) { b.path_n = 0; b.think = 0; b.wait = 0; b.jump = -1; return 0; }
	if (p->suit_energy < b.energy) b.alert = TICKS_PER_SECOND, b.stalk_until = 0, b.cover = b.cover == 2 ? 0 : b.cover;	// hurt: looks round
	b.energy = p->suit_energy;
	if (b.alert) b.alert--;
	const bool zombie = n64_zombie(me);
	if (g_skill == 3) cheat(me, b, p);
	else if (zombie && (now + me) % 15 == 0) know_where(me, b, p);	// (Infection: their motion sensor shows everyone)
	if (const bool hurt = n64_predator_hurt(me, b.slinks); hurt || b.slinks) {
		if (hurt != b.slinks) { b.think = 0; b.goal = G_NONE; b.path_n = 0; }
		b.slinks = hurt; b.run_until = hurt ? now + 2 : 0;
	}
	if (zombie && !n64_predator) for (auto &h : b.health) h = 1;	// (one punch: no backing off for another run)
	if (b.press_wait > 0) b.press_wait--;
	const world_point2d at = flat(p->location);
	const short here = get_object_data(p->object_index)->polygon;
	const bool has_ball = GET_GAME_TYPE() == _game_of_kill_man_with_ball && p->items[BALL_ITEM_BASE + 1] > 0;
	{ const bool in = in_lava(p); if (in && !b.burning) b.think = 0; b.burning = in; }
	if (!b.trail_n || b.trail[0] != here) { memmove(b.trail + 1, b.trail, sizeof b.trail - sizeof b.trail[0]); b.trail[0] = here; b.trail_n = MIN(b.trail_n + 1, 4); }
	if (now >= b.taste_until) { b.taste_until = now + (15 + chance(10)) * TICKS_PER_SECOND; b.taste = chance(zombie ? 2 : 3) ? 0 : (uint32) chance(30000) + 1; }	// (each life, and every so often)

	if ((now + me) % 3 == 0) look(me, b);
	const player_data *enemy = b.target != NONE ? get_player_data(b.target) : nullptr;
	// (nobody sees at once that someone's dead: it goes on firing there, a short burst, or a shot or two more from what fires
	// slowly; never the same twice. The user's idea; a quarter of a second, as it was, didn't show. Not rockets)
	if (enemy && PLAYER_IS_DEAD(enemy) && now - b.fired < 12 && !b.after) {
		const short w = get_player_desired_weapon(me);
		const bool slow = w == _weapon_pistol || w == _weapon_shotgun || w == _weapon_plasma_pistol;
		if (w != _weapon_missile_launcher) b.after = slow ? 12 + chance(24) : 9 + chance(13);
	}
	if (enemy && PLAYER_IS_DEAD(enemy)) { enemy = nullptr; b.target = NONE; }
	const bool guessing = enemy && b.flash_who == b.target && !b.tracking && now < b.flash_until;	// (invisible: at where they were last made out)
	const world_point3d seen_at = !enemy ? p->location : guessing ? b.flash_at : enemy->location;
	const float d = enemy ? distance_of(at, flat(seen_at)) : 0;
	if (enemy) b.seen++;
	guess_health(b, enemy && !b.unseen ? b.target : (short) NONE);
	int lob_yaw = 0, lob_pitch = 0; bool lob_fire = false;
	// Boomer: walks about with the fusion pistol charged, and lets go at the first one he sees (the user's idea)
	// Once a match he means the real, whole minute (the user's idea): keeps away from everyone, sees to his health, and goes
	// for someone for the last twelve seconds. Nearly dead first, it's a shot like the others
	// (the others charge it too while they look for someone, but only to let go at them: the user's idea)
	const bool overloads = k_style[b.style].overloads;
	b.fuse = g_skill > 0 && !has_ball ? n64_bot_fuse(me) : -1;
	if (b.grand == 1 && (b.fuse <= 0 || p->suit_energy < 25)) { b.grand = 2; b.blow = false; }
	if (b.fuse <= 0) b.blow = false;
	const bool was_bomb = b.bomb; b.bomb = b.blow && b.fuse <= 12 * TICKS_PER_SECOND;
	const bool hiding = b.blow && !b.bomb;
	if (b.bomb && !was_bomb) b.think = 0;
	const bool shun = enemy && (hiding || untouchable(me, enemy));
	const bool fat = enemy && !zombie && n64_is_fat_kid(enemy), sneaks = fat && !shun;	// (behind the Fat Kid: fists out and at him)
	if (sneaks) b.health[b.target] = 1;
	// nearly dead with someone close: a rocket or grenade even in its own face, to take them along (the user's idea; not Easy)
	const bool weak = enemy && g_skill > 0 && !shun && p->suit_energy < 30 && d < 4 * WORLD_ONE;
	// The same against a shotgun close up, that wins there anyway (the user's idea too), with the gun for it already out and unless they're nearly done
	const bool last_stand = weak || (enemy && g_skill > 0 && !shun && d < 2.3f * WORLD_ONE && b.health[b.target] > 40 && get_player_desired_weapon(b.target) == _weapon_shotgun);
	// Predator: with one survivor to deal with and no other near, in at them for the punch (the user's idea: at a run it kills)
	const bool pounces = enemy && zombie && n64_predator && !guessing && !shun && d < 6 * WORLD_ONE && alone(at, b.target);
	if (pounces || (sneaks && d < 6 * WORLD_ONE)) { if ((now + me) % 5 == 0 && get_player_desired_weapon(me) != _weapon_fist) ready_weapon(me, _weapon_fist); }
	else if ((now + me * 5) % 15 == 0 && !b.lobbing && b.fuse <= 0 && !(b.jump >= 0 && b.jump < g_jump_count && g_jumps[b.jump].rocket)) choose_weapon(me, enemy ? d : 4.f * WORLD_ONE, enemy ? enemy->invincibility_duration > 0 : (k_style[b.style].overloads && g_skill > 0) || (b.cover == 2 && b.style == RIPLEY), weak || (last_stand && get_player_desired_weapon(me) == _weapon_missile_launcher));
	if (shun) { b.no_chase = now + 4 * TICKS_PER_SECOND; if (b.goal == G_ENEMY) { b.think = 0; b.goal = G_NONE; b.path_n = 0; } }
	// Now and then someone who's looking the other way, out of reach of their motion sensor, isn't shot at but
	// watched and followed for a few seconds (the user's idea); hurt, seen or too close, it's a fight
	bool stalking = false;
	if (enemy && g_skill > 0 && !zombie && !shun && !b.alert && !has_ball && !guessing && d > 8.3f * WORLD_ONE && d < 20 * WORLD_ONE &&
		abs(signed_angle(arctangent(at.x - enemy->location.x, at.y - enemy->location.y) - enemy->facing)) > (now < b.stalk_until ? 36 : 80)) {
		if (now >= b.stalk_next) { b.stalk_next = now + 15 * TICKS_PER_SECOND; if (chance(100) < k_style[b.style].stalk) b.stalk_until = now + (4 + chance(4)) * TICKS_PER_SECOND; }
		stalking = now < b.stalk_until;
	}
	else if (enemy) b.stalk_until = 0;
	if (stalking) b.idle = 0;
	if (b.idle == 240) { b.no_chase = now + 6 * TICKS_PER_SECOND; b.think = 0; b.goal = G_NONE; b.path_n = 0; }	// (still none after eight seconds: something else for a while)
	if (g_polygons && g_jump_look < g_polygons && now & 1 && g_searched != now) { g_searched = now; find_jumps(); }	// (the step's search)
	// where it last knew of someone, and there's nobody: enough of that (they stood there till they'd forgotten, up to eight seconds)
	if (!enemy && b.goal == G_ENEMY && b.last_polygon >= 0 && now - b.last_tick > TICKS_PER_SECOND / 2 && distance_of(at, b.last_at) < 1000 && abs(get_polygon_data(b.last_polygon)->floor_height - p->location.z) < WORLD_ONE)
		b.last_tick = -100000, b.think = 0, b.goal = G_NONE, b.path_n = 0;
	if (n64_infection && g_polygons && g_hold_look < g_polygons && (now & 3) == 2 && g_searched != now) { g_searched = now; find_holds(); }
	if (b.jump < 0 && --b.think <= 0 && g_searched != now) { g_searched = now; choose_goal(me, b); }	// (one search a step: two or three at once were seen to take 8 ms)

	wish w = { false, false, false, 0, 0 };
	const int waited = b.wait;
	b.stuck = false; b.beside = 0;
	if (b.jump < 0) follow_path(me, b, w);
	if (enemy && b.clear && !b.running) b.jump = -1;	// (not with someone to shoot at, unless it's already off)
	const bool jumping = jump_gap(me, b, w);
	if (b.wait == waited) b.wait = 0;	// (no longer at a door, a lift or a teleporter)
	b.lobbing = !jumping && b.fuse <= 0 && !(enemy && b.clear) && shoot_button(me, b, w, &lob_yaw, &lob_pitch, &lob_fire);	// (someone to shoot at comes first)
	const bool pressing = jumping || (!b.lobbing && (press_button(me, b, w) || (!(enemy && b.clear) && recharge(me, b, w))));	// (its eyes on what it's doing)
	if (!enemy || b.clear) b.idle = 0; else b.idle++;	// in sight, but no shot at them: on along the path, not standing there looking
	const short weapon = get_player_desired_weapon(me);
	const bool dry = weapon == _weapon_assault_rifle && !n64_bot_rifle_rounds(me);	// (its grenades, then)
	auto open_way = [&](int way) {	// not into a wall, off a ledge or into lava
		world_point2d ahead = at; translate_point2d(&ahead, 700, NORMALIZE_ANGLE(way));
		const short poly = find_new_object_polygon((world_point2d *) &at, &ahead, here);
		if (poly == NONE) return false;
		if (poly == here) return true;
		const polygon_data *q = get_polygon_data(poly);
		return abs(q->floor_height - p->location.z) <= WORLD_ONE / 2 && q->ceiling_height - q->floor_height >= HEADROOM && burns(q, q->floor_height) != 2;
	};
	if (!enemy || weapon != _weapon_fist) b.back = b.swing = 0;
	// fighting: keeps the weapon's distance, stepping from side to side; what it's after comes first if that matters more
	// On a lift a switch works, while it moves: to its middle, looking out of each open side in turn, or to
	// where it last knew of someone (the user's idea)
	int out_yaw = -1, out_pitch = 0;
	if (platform_data *f = platform_of(get_polygon_data(here)); f && !jumping && !b.burning && PLATFORM_IS_ACTIVE(f) && lift_button(here, nullptr) && !step_off(b, p, here, f)) {
		const polygon_data *q = get_polygon_data(here);
		w = wish(); b.wait = 0;
		if (distance_of(at, q->center) > 90) { w.move = true; w.angle = arctangent(q->center.x - at.x, q->center.y - at.y); }
		int sides = 0;
		for (int i = 0; i < q->vertex_count; i++) if (q->adjacent_polygon_indexes[i] != NONE) sides++;
		int pick = sides ? now / 35 % sides : 0;
		world_point2d there = q->center; int32 low = q->floor_height;
		if (now - b.last_tick < 5 * TICKS_PER_SECOND && b.last_polygon >= 0 && b.last_polygon != here) { there = b.last_at; low = get_polygon_data(b.last_polygon)->floor_height; }
		else for (int i = 0; i < q->vertex_count; i++) if (const short to = q->adjacent_polygon_indexes[i]; to != NONE && pick-- == 0) {
			const world_point2d &e0 = get_endpoint_data(q->endpoint_indexes[i])->vertex, &e1 = get_endpoint_data(q->endpoint_indexes[(i + 1) % q->vertex_count])->vertex;
			there.x = (e0.x + e1.x) / 2; there.y = (e0.y + e1.y) / 2; low = get_polygon_data(to)->floor_height;
			translate_point2d(&there, 4 * WORLD_ONE, arctangent(there.x - q->center.x, there.y - q->center.y));
		}
		if (sides) { out_yaw = arctangent(there.x - at.x, there.y - at.y); out_pitch = A1_PIN(signed_angle(arctangent((int32) MAX(distance_of(at, there), 512.f), low - p->location.z)), -50, 20); }
	}
	const bool moves = own_moves(me) && !has_ball;	// (each its own way of moving in a fight: the user's yes, 2026-12-26)
	const bool taken = (b.goal == G_ITEM || b.goal == G_CHARGE) && b.goal_polygon >= 0 && rider(me, b, b.goal_polygon) != NONE;
	if (taken && here != b.goal_polygon && b.think > 1) b.think = 1;
	const bool busy = b.burning || (b.goal == G_MUSTER && d > 4 * WORLD_ONE) || b.run_until > now || b.lobbing || pressing || b.goal == G_OBJECTIVE || has_ball || (b.goal == G_ITEM && !taken && (p->suit_energy < k_style[b.style].flee || (b.goal_polygon >= 0 && distance_of(at, b.goal_at) < 3 * WORLD_ONE)));
	const bool errand = b.goal == G_ITEM && !b.burning && b.run_until <= now && !b.lobbing && !pressing && !has_ball && (b.goal_polygon < 0 || distance_of(at, b.goal_at) >= 1.5f * WORLD_ONE);	// (something it wants, but not at arm's length: that can wait)
	// Romero shoots from a corner: out, a few shots, and back behind it to load. Ripley, once she's losing, goes round one, charges
	// the fusion pistol there, and lets go at whoever comes after her
	if (moves && !shun && !stalking && (b.style == JOHN || b.style == RIPLEY)) {
		const bool ripley = b.style == RIPLEY, loading = n64_bot_reloading(me);
		if ((busy && !errand) || jumping || w.stand || b.under) b.cover = 0;
		else if (!b.cover) {
			if (!enemy || guessing || !in_sight(p, enemy)) { if (!enemy) b.out_since = 0; }
			else {
				find_cover(b, p, here, enemy);
				if (!b.out_since) b.out_since = now, b.out_energy = p->suit_energy;
				const int lost = b.out_energy - p->suit_energy;
				const bool enough = ripley ? p->suit_energy < 80 && p->suit_energy < b.health[b.target] : loading || lost > 30 || now - b.out_since > 75;
				if (enough && weapon != _weapon_fist && !last_stand && d > 1.5f * WORLD_ONE && now >= b.cover_next && now - b.spot_tick < 20) { b.cover = 1; b.cover_at = b.spot; b.cover_from = at; b.cover_until = now + 2 * TICKS_PER_SECOND; }
			}
		}
		else if (b.cover == 1) {
			const bool seen = enemy && in_sight(p, enemy);
			if (seen) find_cover(b, p, here, enemy);
			if (seen && distance_of(at, b.cover_at) < 300 && now - b.spot_tick < 4 && now < b.cover_until) b.cover_at = b.spot, b.cover_from = at;	// (they've moved meanwhile: further round)
			else if (distance_of(at, b.cover_at) < 130 && !seen) { b.cover = 2; b.cover_until = now + (ripley ? 5 * TICKS_PER_SECOND : 15 + chance(30)); }
			else if (now > b.cover_until) b.cover = 0, b.cover_next = now + 3 * TICKS_PER_SECOND;
		}
		else if (enemy && b.seen > 3 && !b.unseen && in_sight(p, enemy)) b.cover = b.out_since = 0, b.cover_next = now + (ripley ? 5 : 1) * TICKS_PER_SECOND;	// (they've come round it, or he has)
		else if (b.cover == 2) {
			if (now > b.cover_until && !(loading && now < b.cover_until + 2 * TICKS_PER_SECOND)) {
				if (ripley) { b.cover = 0; b.cover_next = now + 5 * TICKS_PER_SECOND; b.no_chase = now + 6 * TICKS_PER_SECOND; b.think = 0; }	// (nobody came: off for some health)
				else b.cover = 3, b.cover_until = now + 45;
			}
		}
		else if (now > b.cover_until || distance_of(at, b.cover_from) < 170) b.cover = b.out_since = 0, b.cover_next = now + TICKS_PER_SECOND;
	}
	else b.cover = 0;
	// holding out: stays put and shoots; off the edge once a zombie's 4 squares off, or with nothing left to fire, and then
	// away. (They run as fast as it does: it needs the start. Off at 2.5 squares 3 in 10 were bitten within 5 s, at 1.3 6 in 10,
	// at 4 2 in 10)
	const hold_t *hold = b.goal == G_HOLD && b.goal_object < g_hold_count && here == g_holds[b.goal_object].polygon && holds_out(me) ? &g_holds[b.goal_object] : nullptr;
	if (hold && !b.escape) {
		bool go = weapon == _weapon_fist;
		if (!n64_predator)	// (they don't see one coming)
		for (short i = 0; i < dynamic_world->player_count; i++) if (const player_data *o = get_player_data(i); n64_zombie(i) && !PLAYER_IS_DEAD(o) && o->location.z > p->location.z - WORLD_ONE / 2 && distance_of(at, flat(o->location)) < 4 * WORLD_ONE) go = true;
		if (go) b.escape = 2 * TICKS_PER_SECOND;
	}
	if (b.escape > 0 && (!hold || --b.escape == 0)) { b.escape = 0; b.hold_off = now + 6 * TICKS_PER_SECOND; b.run_until = now + 4 * TICKS_PER_SECOND; b.goal = G_NONE; b.think = 0; b.path_n = 0; hold = nullptr; }
	if (hold) {
		const world_point2d &to = b.escape ? hold->out : hold->stand;
		w = wish(); b.wait = 0;
		if (distance_of(at, to) > 180) { w.move = true; w.angle = arctangent(to.x - at.x, to.y - at.y); }
	}
	else if (shun) {	// away from them, whichever way there's floor; far enough off it goes about its business
		if (d < 7 * WORLD_ONE && !b.lobbing && !jumping) {
			const int away = arctangent(at.x - seen_at.x, at.y - seen_at.y);
			static const int16 k_turn[] = { 0, 48, -48, 96, -96, 128, -128 };
			for (int k = 0; k < 7; k++) {
				const int to = NORMALIZE_ANGLE(away + k_turn[k] * (b.strafe < 0 ? -1 : 1));
				world_point2d ahead = at; translate_point2d(&ahead, 900, to);
				const short poly = find_new_object_polygon((world_point2d *) &at, &ahead, here);
				if (poly == NONE) continue;
				const polygon_data *q = get_polygon_data(poly);
				if (abs(q->floor_height - p->location.z) > WORLD_ONE / 2 || q->ceiling_height - q->floor_height < HEADROOM) continue;
				if (burns(q, q->floor_height) == 2) continue;
				w = wish(); w.move = true; w.angle = to; b.wait = 0; break;
			}
		}
	}
	else if (b.cover) {
		const world_point2d &to = b.cover == 3 ? b.cover_from : b.cover_at;
		w = wish(); b.wait = 0;
		if (distance_of(at, to) > (b.cover == 2 ? 200 : 110)) { w.move = true; w.angle = arctangent(to.x - at.x, to.y - at.y); }
	}
	else if (stalking && !busy && !jumping && !w.stand) { if (d < 12 * WORLD_ONE) w = wish(); }	// (further off: after them, by the path)
	else if (enemy && (!busy || (errand && moves && b.clear && (b.style == ARNOLD || b.style == MAC))) && !w.stand && (b.wait == 0 || b.beside == 1 || (b.wait >= 15 && b.beside != 2)) && b.idle < 60) {
		const float off_them = guessing || last_stand || sneaks ? 0 : stand_off(me, b.target);	// (not seen, no telling what they've got)
		const bool pushes = moves && b.style == ARNOLD && !dry && (weapon == _weapon_assault_rifle || weapon == _weapon_pistol || weapon == _weapon_smg) && d < 9 * WORLD_ONE;	// (Arnold: straight at them, firing, hardly a step aside)
		const bool rushes = moves && b.style == MAC && weapon != _weapon_missile_launcher && !dry && d < 7 * WORLD_ONE;	// (Mac: right up to them)
		const float close = b.bomb || (overloads && g_skill == 3 && b.fuse > 0 && !b.blasted) ? 300 : off_them && !rushes ? off_them : weapon == _weapon_fist ? 500 : weapon == _weapon_flamethrower ? 1300 : weapon == _weapon_shotgun ? 1500 : weapon == _weapon_missile_launcher ? (k_style[b.style].overloads ? 2500 : 4500) : rushes ? 700 : pushes ? 2800 : outguns(me, b.target, b.health[b.target]) ? 1300 : 3500 * k_style[b.style].range * (p->suit_energy < k_style[b.style].flee && k_style[b.style].flee > 60 ? 1.7f : 1.f);	// (Survivor: backs off once hurt)
		const int straight = arctangent(seen_at.x - at.x, seen_at.y - at.y);
		if (--b.strafe_ticks <= 0) { b.strafe_ticks = 12 + chance(30); b.strafe = chance(100) < (pushes ? 0 : rushes ? 100 : skill.strafe) || (!pushes && !guessing && dodgeable(b.target)) ? (chance(2) ? 1 : -1) : 0; }
		// Fists: a punch does 50 to 59 at a full run and 6 or 7 standing (the user's idea): after each go back
		// for another run, unless they look nearly finished: then it stays in and keeps swinging
		if (weapon != _weapon_fist || g_skill == 0 || b.health[b.target] <= 25) b.back = 0;
		else if (b.back > 0) { if (d > 1750) b.back = 0; else if (--b.back == 0) b.swing = 30; }	// (it's 12 ticks to a stop from a full run, before any of it is backwards)
		else if (d < 620 && b.swing <= 0) b.back = 50;
		if (b.back > 0) {
			w.move = true; w.angle = straight + HALF_CIRCLE - b.strafe * 40;
			world_point2d behind = at; translate_point2d(&behind, 500, NORMALIZE_ANGLE(w.angle));
			const short poly = find_new_object_polygon((world_point2d *) &at, &behind, here);
			if (poly == NONE || abs(get_polygon_data(poly)->floor_height - p->location.z) > WORLD_ONE / 2) { b.back = 0; b.swing = 30; w.angle = straight; }	// (no room)
		}
		// Predator: someone who's looking elsewhere, busy with another: round to their back, and in
		else if (const int round = signed_angle(arctangent(at.x - seen_at.x, at.y - seen_at.y) - enemy->facing); moves && b.style == PREDATOR && !guessing && !off_them && !b.alert && abs(round) > 64 && d > 2.2f * WORLD_ONE && d < 12 * WORLD_ONE && weapon != _weapon_missile_launcher && open_way(straight - SGN(round) * (abs(round) > 100 ? 10 : 48))) {
			w.move = true; w.angle = straight - SGN(round) * (abs(round) > 100 ? 10 : 48);
		}
		else if (d > close * 1.4f) {	// nearer: by the path if it goes there, a little to the side
			if (!w.move) { w.move = true; w.angle = straight; }
			// (Mac weaves on the way in, and straightens out for the punch)
			if (const int side = (now / 18 + me) & 1 ? 60 : -60; rushes && b.clear && d > 1.2f * WORLD_ONE && (open_way(straight + side) || open_way(straight - side))) w.angle = straight + (open_way(straight + side) ? side : -side);
			else if (pushes && b.clear && open_way(straight)) w.angle = straight;	// (Arnold: not by the path)
			else if (b.strafe && !(w.angle - straight)) w.angle += b.strafe * 64;
		} else {
			w.move = b.strafe != 0 || d < close * .6f;
			w.angle = d < close * .6f ? straight + HALF_CIRCLE - b.strafe * 64 : straight + b.strafe * QUARTER_CIRCLE;
			if (w.move && !open_way(w.angle)) { b.strafe = -b.strafe; w.move = false; }
		}
		if (b.think > 12 && b.goal != G_ENEMY) b.think = 12;
	}
	// a rocket or the like it can see coming: out of its way till it's gone by, whatever else it was doing. It takes a moment to
	// see it, and not everyone always does (skill); Harry never (the easy one), nor on Easy, nor the Fat Kid, whom nothing hurts
	if (g_skill > 0 && b.style != STYLES && !n64_is_fat_kid(p) && !jumping && !pressing && !b.lobbing && !b.burning && !w.stand && b.cover != 1 && b.cover != 2) {
		int ticks = 0, way = 0;
		if (now >= b.shot_until && shot_coming(me, b, &ticks, &way)) {
			if (now - b.shot_last > 15 || now < b.shot_last) b.shot_first = now, b.shot_seen = chance(100) < skill.strafe;
			b.shot_last = now;
			// (sooner if it's looking at someone with a gun like that: it's been waiting for it)
			if (b.shot_seen && now - b.shot_first >= (enemy && !guessing && b.seen > skill.react && dodgeable(b.target) ? skill.react / 4 : skill.react / 2) + 1) {
				if (!open_way(way)) way = NORMALIZE_ANGLE(way + HALF_CIRCLE);
				if (open_way(way)) b.shot_way = way, b.shot_until = now + MIN(ticks, 20) + 2;
			}
		}
		if (now < b.shot_until && b.shot_until - now < 30) {
			if (open_way(b.shot_way)) { w = wish(); w.move = true; w.angle = b.shot_way; b.wait = 0; b.back = 0; }
			else b.shot_until = 0;
		}
	}
	// out from under a crusher (the user's idea): the nearest way off it, whatever else it was doing
	// (16th Parallel's is down in 7 ticks: only from near its edge)
	const int hurry = g_skill >= 2 ? 2 : g_skill ? 5 : 12;
	const bool trap = !closing(here) && at_the_button(b, here);
	if (trap) b.no_chase = MAX(b.no_chase, now + 2 * TICKS_PER_SECOND);
	if (!closing(here) && !trap) b.under = 0;
	else if (++b.under > hurry) {
		const polygon_data *q = get_polygon_data(here); float best = 1e9f;
		for (int i = 0; i < q->vertex_count; i++) {
			const short to = q->adjacent_polygon_indexes[i];
			if (to == NONE || g_ways[here * MAXIMUM_VERTICES_PER_POLYGON + i].cost < 0) continue;
			const polygon_data *t = get_polygon_data(to);
			if (t->floor_height - q->floor_height > STEP || t->ceiling_height - t->floor_height < HEADROOM) continue;
			const world_point2d &e0 = get_endpoint_data(q->endpoint_indexes[i])->vertex, &e1 = get_endpoint_data(q->endpoint_indexes[(i + 1) % q->vertex_count])->vertex;
			world_point2d out = { (world_distance) ((e0.x + e1.x) / 2), (world_distance) ((e0.y + e1.y) / 2) };
			const float far = distance_of(at, out) + (closing(to) ? 4 * WORLD_ONE : 0);
			if (far >= best) continue;
			best = far; if (b.under == hurry + 1) b.goal = G_NONE, b.think = 0, b.path_n = 0;
			w = wish(); w.move = true; b.wait = 0; b.jump = -1; b.dodge = 0;
			translate_point2d(&out, 400, arctangent(out.x - q->center.x, out.y - q->center.y));
			w.angle = arctangent(out.x - at.x, out.y - at.y);
		}
	}
	if (w.move && !w.press && !w.stand && b.wait == 0 && !jumping && !pressing && !b.burning && !b.under && !(enemy && b.clear)) past_teammates(me, b, w);
	// no step into a room with lava in it, or where it's about to be: wait at the edge for it to go down, ten seconds
	// at most, or go another way (but where it's always there and the only way, that's the way)
	// (looked for further ahead the faster it's going: from a full run it slides on for most of a square)
	const int slide = 450 + MIN(abs(p->variables.velocity >> 6) + abs(p->variables.perpendicular_velocity >> 6), 160) * 5;
	auto lava_at = [&](int way) -> short {
		for (int k = 1; k <= 3; k++) {	// (on the way there too: across the corner of a pit)
			world_point2d ahead = at; translate_point2d(&ahead, slide * k / 3, NORMALIZE_ANGLE(way));
			const short poly = find_new_object_polygon((world_point2d *) &at, &ahead, here);
			if (poly == NONE) break;
			if (poly != here && burns(get_polygon_data(poly), get_polygon_data(poly)->floor_height) == 2) return poly;
		}
		return NONE;
	};
	if (w.move && !jumping && !b.burning) {
		short poly = lava_at(w.angle);
		// only the straight way's over it, along a brink (Giant Flaming Pit's walkways: they stood there till they gave
		// up): a little to one side, if that's clear and it isn't what they're about to step into
		if (poly != NONE && !(b.path_at + 1 < b.path_n && poly == b.path[b.path_at + 1])) {
			static const int16 k_turn[] = { 14, -14, 32, -32, 56, -56, 84, -84 };
			for (int turn : k_turn) if (lava_at(w.angle + turn) == NONE) { w.angle = NORMALIZE_ANGLE(w.angle + turn); poly = NONE; break; }
		}
		const polygon_data *q = poly != NONE ? get_polygon_data(poly) : nullptr;
		if (q) {
			const media_data *m = get_media_data(q->media_index);
			bool way = false;
			if (MIN(m->low, m->high) > q->floor_height) for (int k = b.path_at; k < b.path_n; k++) way |= b.path[k] == poly;
			if (!way) {
				w.move = false;
				if (++b.tide > 3 * TICKS_PER_SECOND) {	// (ten, and then for the same thing again: on Giant Flaming Pit of Lava they stood at one edge half the time)
					b.tide = 0;
					if (b.goal == G_ITEM) { auto &k = b.no_item[b.no_item_at++ % NO_ITEMS]; k.object = b.goal_object; k.until = now + 20 * TICKS_PER_SECOND; }
					block(b, here, poly, 20);
				}
			}
		} else if (b.tide) b.tide--;
	}
	// and where it's really going, not where it means to: round a corner at a run, or pushed, it slides on (12 ticks to a
	// stop), off a ledge into it. Then against that, and only as much as is left over the way it wants
	if (!jumping && !b.burning) {
		const world_point3d &was = g_history[me].at[(now - 1 + HISTORY) % HISTORY];
		const float vx = at.x - was.x, vy = at.y - was.y, fast = sqrtf(vx * vx + vy * vy);
		if (fast > 25.f && fast < 300.f) for (int k = 1; k <= 3; k++) {
			world_point2d out = { (world_distance) A1_PIN(at.x + vx * 2.3f * k, -32000.f, 32000.f), (world_distance) A1_PIN(at.y + vy * 2.3f * k, -32000.f, 32000.f) };
			const short poly = find_new_object_polygon((world_point2d *) &at, &out, here);
			if (poly == NONE) break;
			if (poly == here || burns(get_polygon_data(poly), get_polygon_data(poly)->floor_height) != 2) continue;
			const angle to = NORMALIZE_ANGLE(w.angle); const float want = w.move ? 1.f / TRIG_MAGNITUDE : 0.f;
			w.angle = arctangent((int32) ((cosine_table[to] * want - vx / fast * 1.5f) * 1024), (int32) ((sine_table[to] * want - vy / fast * 1.5f) * 1024));
			w.move = true; break;
		}
	}
	// not getting anywhere: to one side, then another way
	if (jumping) { b.still = 0; b.dodge = 0; b.still_at = at; }
	else if (w.move && !w.press && b.wait == 0) {
		if (distance_of(at, b.still_at) > 220) { b.still_at = at; b.still = 0; }
		else if (++b.still == 25) { b.dodge = 10; b.dodge_dir = chance(2) ? 1 : -1; }
		else if (b.still == 45) { b.dodge = 12; b.dodge_dir = -b.dodge_dir; }
		else if (b.still > 70) {
			b.still = 0;
			if (b.path_at + 1 < b.path_n) block(b, b.path[b.path_at], b.path[b.path_at + 1]);
			else if (b.goal == G_ITEM) { auto &k = b.no_item[b.no_item_at++ % NO_ITEMS]; k.object = b.goal_object; k.until = now + 20 * TICKS_PER_SECOND; b.think = 0; }
			else { b.think = 0; b.goal = G_NONE; b.path_n = 0; }
		}
	} else if (!w.move) { b.still = 0; b.still_at = at; }
	if (b.dodge > 0) { b.dodge--; if (w.move && (b.burning || lava_at(w.angle + b.dodge_dir * (QUARTER_CIRCLE + 40)) == NONE)) w.angle += b.dodge_dir * (QUARTER_CIRCLE + 40); }

	uint32 flags = 0;
	if (w.stand) return SET_ABSOLUTE_YAW(0, MAXIMUM_ABSOLUTE_YAW / 2) | _absolute_yaw_mode | (w.press ? _action_trigger_state : 0);	// (still: 0 a tick)

	// where to look
	int yaw = p->facing, pitch = 0; bool aiming = false;
	int turn = 12;	// (finding its way: as fast as a stick goes)
	if (b.lobbing) { yaw = lob_yaw; pitch = lob_pitch; }
	else if (w.back) yaw = NORMALIZE_ANGLE(w.angle + HALF_CIRCLE);
	else if (enemy && !shun && !pressing && !(w.press || (b.wait && b.wait < 15 && !b.alert && !b.beside))) {	// (half a second to get a door open, then whoever's there)
		aiming = b.seen > skill.react / 2;
		const world_point3d &then = g_history[b.target].at[(now - skill.lag + 64 * HISTORY) % HISTORY], &before = g_history[b.target].at[(now - skill.lag - 4 + 64 * HISTORY) % HISTORY];
		float x = then.x, y = then.y, z = seen_at.z;
		// (the user saw rockets pass under someone going up on a lift: that way too, as far as the lift goes)
		const platform_data *under = platform_of(get_polygon_data(get_object_data(enemy->object_index)->polygon));
		const float vz = under && PLATFORM_IS_ACTIVE(under) && !guessing && abs(then.z - before.z) < WORLD_ONE ? (then.z - before.z) / 4.f : 0.f;
		auto height_in = [&](float ticks) { return vz ? A1_PIN(then.z + vz * ticks, (float) MIN(under->minimum_floor_height, then.z), (float) MAX(under->maximum_floor_height, then.z)) : (float) seen_at.z; };
		const bool fresh = b.seen > skill.lag + 4 && !guessing;
		if (!fresh) { x = seen_at.x; y = seen_at.y; }
		else {
			// (what the shots fly a tick, projectile_definitions.h; the fusion pistol's charged one's faster)
			const float speed = b.fuse > 0 ? 341.f : dry || weapon == _weapon_missile_launcher || weapon == _weapon_plasma_pistol || weapon == _weapon_alien_shotgun ? 256.f : weapon == _weapon_flamethrower ? 341.f : 1024.f;
			const bool slow_shot = speed < 1024.f; const float lead = (slow_shot ? skill.slow_lead : skill.lead) / 100.f;
			const float vx = (then.x - before.x) / 4.f, vy = (then.y - before.y) / 4.f;
			if (fabsf(vx) < 300 && fabsf(vy) < 300) {	// (else: teleported)
				float ahead = (skill.lag + d / speed) * lead;
				if (slow_shot) {	// how long it flies to where they'll be, not to where they are; nobody keeps going one way for longer than 1.5 s
					const float dx = then.x + vx * ahead - at.x, dy = then.y + vy * ahead - at.y, dz = height_in(ahead) - p->location.z;
					ahead = (skill.lag + MIN(sqrtf(dx * dx + dy * dy + dz * dz) / speed, 45.f)) * lead;
					b.lead_at.x = (world_distance) A1_PIN(then.x + vx * ahead, -32000.f, 32000.f); b.lead_at.y = (world_distance) A1_PIN(then.y + vy * ahead, -32000.f, 32000.f);
					if (b.lead_wall) ahead = skill.lag * lead;	// (they can't get that far, nor the shot)
				} else b.lead_wall = 0;
				x += vx * ahead; y += vy * ahead; z = height_in(ahead);
			}
			else b.lead_wall = 0, b.lead_at = *(const world_point2d *) &seen_at;
		}
		if (--b.err_ticks <= 0) {	// (an invisible enemy: a guess, as the aliens' is)
			const float error = g_skill == 3 ? 0.f : enemy->invisibility_duration ? skill.error * 2.f + 12.f : g_skill >= 2 && weapon == _weapon_pistol ? 1.f : skill.error;
			b.err_ticks = 8 + chance(16); b.err_yaw_to = error * (chance(201) - 100) / 100.f; b.err_pitch_to = error * .5f * (chance(201) - 100) / 100.f;
		}
		b.err_yaw += (b.err_yaw_to - b.err_yaw) * .15f; b.err_pitch += (b.err_pitch_to - b.err_pitch) * .15f;
		if (fresh) {
			const float aside = fabsf((then.x - before.x) * (float) (seen_at.y - at.y) - (then.y - before.y) * (float) (seen_at.x - at.x)) / (4.f * MAX(d, 1.f));
			b.rattled += (rattled(b, aside, d) - b.rattled) * .12f;
		}
		const float off_by = aim_off(me, b, d);
		yaw = arctangent((int32) x - at.x, (int32) y - at.y) + (int) lroundf(b.err_yaw * off_by);
		const int aim_z = (dry || weapon == _weapon_missile_launcher) && z <= p->location.z + 200 ? 150 : 480;	// (a rocket: at the feet)
		b.lead_z = (int32) z;
		pitch = signed_angle(arctangent((int32) MAX(d, 64.f), (int32) z + aim_z - p->camera_location.z + (dry ? (int32) (d / 256.f * (d / 256.f + 1) / 2) : 0))) + (int) lroundf(b.err_pitch * off_by);	// (a grenade falls on the way: lob_pitch_for)
		turn = skill.turn;
	}
	else if (b.cover >= 2) { const world_point2d &to = b.cover == 2 ? b.cover_from : b.last_at; yaw = arctangent(to.x - at.x, to.y - at.y); }	// (the corner they'd come round; where they were)
	else if (!shun && b.alert && b.last_tick > now - 60) yaw = arctangent(b.last_at.x - at.x, b.last_at.y - at.y);
	else if (b.goal == G_CAMP && b.camp && !w.move) yaw = arctangent(g_chargers[b.camp - 1].stand.x - at.x, g_chargers[b.camp - 1].stand.y - at.y);
	else if (hold && !w.move) { static const int16 k_round[] = { 0, 0, 70, 0, 0, -70, 0, 200 }; yaw = arctangent(hold->watch.x - at.x, hold->watch.y - at.y) + k_round[now / 25 & 7]; turn = 10; }	// (where they come up, and a look round)
	else if (out_yaw >= 0) yaw = out_yaw, pitch = out_pitch, turn = 9;
	else if (b.after > 0) pitch = signed_angle(p->elevation);
	else if (b.beside == 1 && !w.move) { static const int16 k_round[] = { 0, 70, 0, -70 }; yaw = b.wait_yaw + k_round[now / 25 & 3]; turn = 7; }	// (its back to the lift, a look to each side)
	else if (w.move || w.press || w.slow) yaw = w.angle;
	const int off = signed_angle(yaw - p->facing), off_pitch = A1_PIN(pitch, -80, 80) - signed_angle(p->elevation);
	auto eased = [](int off, int most) { const int s = (off * 2 + (off > 0 ? 4 : -4)) / 5; return A1_PIN(off ? (s ? s : SGN(off)) : 0, -most, most); };
	flags = SET_ABSOLUTE_YAW(flags, (uint32) (eased(off, turn) + MAXIMUM_ABSOLUTE_YAW / 2)) | _absolute_yaw_mode;
	flags = SET_ABSOLUTE_PITCH(flags, (uint32) (eased(off_pitch, 7) + MAXIMUM_ABSOLUTE_PITCH / 2)) | _absolute_pitch_mode;

	// the feet: eight ways, whichever way it's looking
	if (w.move) {
		const int way = signed_angle(w.angle - p->facing), side = abs(way);
		if (side < 96) flags |= _moving_forward; else if (side > 160) flags |= _moving_backward;
		if (side > 32 && side < 224 && !(jumping && b.running)) flags |= way > 0 ? _sidestepping_right : _sidestepping_left;
	}
	if (!(p->variables.flags & _HEAD_BELOW_MEDIA_BIT)) flags |= _run_dont_walk;
	else if (b.path_n <= b.path_at + 1 || get_polygon_data(b.path[b.path_at + 1])->floor_height > p->location.z - 200) flags |= _run_dont_walk;	// (under water that's swimming up)
	if (w.press) flags |= _action_trigger_state;
	if (lob_fire) flags |= _right_trigger_state;
	if (w.fire) flags |= _left_trigger_state;
	if (enemy || w.press || w.back || b.lobbing || weapon == _weapon_missile_launcher) b.after = 0;
	else if (b.after > 0) { b.after--; flags |= _left_trigger_state; }
	// nobody about for four seconds: the last few shots into thin air, for a full magazine in the next fight (the user's idea; not Easy)
	if (!enemy && !b.lobbing && !w.back && !w.press && g_skill > 0 && now - b.last_tick > 4 * TICKS_PER_SECOND && !b.alert) {
		const int waste = n64_bot_rounds_to_waste(me);
		if (waste & 1) flags |= _left_trigger_state;
		if (waste & 2) flags |= _right_trigger_state;
	}

	bool let_go = false;
	// firing: once it's had time to react, is on it, and nothing's in the way
	// (Arnold's slow to notice anyone: Romero has the first shots. Harry's a bit slow too. Romero hardly dares to shoot at someone who weaves)
	const int react = skill.react + (!moves ? 0 : b.style == ARNOLD ? 18 : b.style == STYLES ? 10 : 0);
	// (and Mac keeps his fire till he's near: Ripley has her calm shots at him on the way, Romero misses most of his)
	const bool hesitates = moves && ((b.style == JOHN && b.rattled > .4f && (now + me) % 40 < 30) || (b.style == MAC && d > 2.3f * WORLD_ONE && b.fuse <= 0 && weapon != _weapon_missile_launcher));
	if (enemy && aiming && !hesitates && !(fat && weapon != _weapon_fist) && b.seen > react && !has_ball && weapon != _weapon_ball && !w.back && !stalking) {
		if (b.swing > 0) b.swing--;
		// (a punch lands as it's thrown, with the speed of that moment: so not before it's running, if it means to)
		const bool slow = weapon == _weapon_fist && g_skill > 0 && b.swing <= 0 && b.health[b.target] > 25 && (p->variables.velocity >> 6) < 80;
		const float reach = weapon == _weapon_fist ? 900.f : weapon == _weapon_flamethrower ? 2800.f : weapon == _weapon_shotgun ? 9000.f : 30.f * WORLD_ONE;
		const int width = (int) (RADIUS * 81.5f / MAX(d, 100.f)) + 4 + (int) skill.error;	// (how wide the target looks, in angle units)
		// (a pistol on Hard: one shot at a time, so it waits till each is on them, up and down too)
		const bool steady = g_skill < 2 || weapon != _weapon_pistol || (abs(off) <= RADIUS * 50.f / MAX(d, 100.f) + 1 && abs(off_pitch) <= RADIUS * 90.f / MAX(d, 100.f) + 1);
		// (a rocket or a fusion bolt: up and down too, whoever fires it. They went off as soon as it had turned to someone
		// on a lift, still looking level, and into the wall below them)
		const bool level = (!dry && weapon != _weapon_missile_launcher && weapon != _weapon_plasma_pistol) || abs(off_pitch) <= RADIUS * 90.f / MAX(d, 100.f) + 3;
		if ((now + me) % 3 == 0 || b.seen == skill.react + 1)
		{	// (nor steeper than anyone can look, 30 degrees: from below at one up on Lack of Vision's lift, all of it went into the lift)
			const int up = signed_angle(arctangent((int32) MAX(d, 64.f), seen_at.z + 480 - p->camera_location.z));
			b.clear = abs(up) <= QUARTER_CIRCLE / 3 + 4 && n64_bot_shot_clear(me, NORMALIZE_ANGLE(arctangent(seen_at.x - at.x, seen_at.y - at.y)),
				NORMALIZE_ANGLE(up), (world_distance) MIN(d, 30000.f));
			if (b.clear && !guessing && b.seen > skill.lag + 4 && (dry || weapon == _weapon_missile_launcher || weapon == _weapon_plasma_pistol || weapon == _weapon_alien_shotgun || weapon == _weapon_flamethrower))
				b.lead_wall = !n64_bot_shot_clear(me, NORMALIZE_ANGLE(arctangent(b.lead_at.x - at.x, b.lead_at.y - at.y)), arctangent((int32) MAX(distance_of(at, b.lead_at), 64.f), b.lead_z + 480 - p->camera_location.z), (world_distance) MIN(distance_of(at, b.lead_at), 30000.f));
		}
		// what bursts (1.5 squares round it for a rocket, less for a grenade) not close by, nor into the corner next to it
		// (Boomer doesn't mind some of it himself: the user's idea)
		const float room = (k_style[b.style].overloads ? 1.1f : 2.3f) * WORLD_ONE;
		auto safe = [&]() { return last_stand || (d >= room && n64_bot_shot_clear(me, p->facing, p->elevation, (world_distance) room)); };
		if (dry) {	// (one at a time; with none in the gun a press loads it)
			const int ready = n64_bot_grenade_ready(me);
			if (ready < 0 ? now % 8 < 2 && n64_bot_grenades(me) > 0 : ready > 0 && b.clear && level && d < 7 * WORLD_ONE && abs(off) < width && safe()) { flags |= _right_trigger_state; b.fired = now; }
		}
		else if (b.fuse > 0) {	// (the big shot, two squares round it: let go once it's charged and on them)
			if (!b.bomb && !(overloads && g_skill == 3 && !b.blasted && d < 7 * WORLD_ONE) && b.clear && level && b.fuse <= 60 * TICKS_PER_SECOND && abs(off) < width && (safe() || p->suit_energy > 75 || !overloads)) { let_go = true; b.fired = now; }
		}
		else if (b.clear && steady && level && d < reach && abs(off) < width && !b.back && !slow && (weapon != _weapon_missile_launcher || safe())) {
			flags |= _left_trigger_state; b.fired = now;
			if (weapon == _weapon_fist && g_skill > 0 && b.swing <= 0 && b.health[b.target] > 25) b.back = 50;
			const bool two = weapon == _weapon_fist || ((weapon == _weapon_pistol && p->items[_i_magnum] > 1) || (weapon == _weapon_shotgun && p->items[_i_shotgun] > 1));
			if (two && g_skill > 0) flags |= _right_trigger_state;	// (two guns, or two fists)
			if (weapon == _weapon_alien_shotgun && g_skill > 0 && (d < 740 || (zombie && beside_aim(me)))) flags |= _right_trigger_state;	// (point blank its side shots hit too; Predator's, that never runs out: for the one next to them as well)
			if (weapon == _weapon_assault_rifle && g_skill > 0 && d < 6 * WORLD_ONE && (last_stand || (now / 20 + me) % (k_style[b.style].overloads ? 2 : 5) == 0) && safe()) flags |= _right_trigger_state;	// (a grenade now and then)
		}
	} else b.clear = 0;
	if (b.fuse == 0 && !enemy && (!b.alert || b.cover == 2) && !jumping && !b.lobbing && !w.press && !(p->variables.flags & _HEAD_BELOW_MEDIA_BIT) && (b.cover == 2 || now - b.saw_tick > (overloads ? 60 : 15))) {
		flags = (flags & ~_left_trigger_state) | _right_trigger_state;
		if (overloads && g_skill < 3 && b.grand == 0 && now > 30 * TICKS_PER_SECOND && p->suit_energy >= 100 && now - b.last_tick > 3 * TICKS_PER_SECOND) b.grand = 1, b.blow = true, b.hide = NONE, b.think = 0;
	}
	else if (b.fuse > 0) {
		// (on Rampant, once a match: up it goes next to whoever he's got to, and he walks away from it. The user's idea)
		if (overloads && g_skill == 3 && !b.blasted && enemy && b.fuse <= 60 * TICKS_PER_SECOND && d < 1.6f * WORLD_ONE && abs(enemy->location.z - p->location.z) < WORLD_ONE && !untouchable(me, enemy)) { b.blasted = true; n64_bot_blast(me); return flags & ~(_left_trigger_state | _right_trigger_state); }
		if (b.fuse <= 5) {	// (nobody near enough: into the air with it)
			let_go = true;
			if (b.bomb) for (short i = 0; i < dynamic_world->player_count; i++) {
				const player_data *o = get_player_data(i);
				if (i != me && enemies(p, o) && !PLAYER_IS_DEAD(o) && !untouchable(me, o) && distance_of(at, flat(o->location)) < 3 * WORLD_ONE && abs(o->location.z - p->location.z) < 2 * WORLD_ONE) let_go = false;
			}
		}
		flags &= ~(_left_trigger_state | _right_trigger_state);
		if (!let_go) flags |= _right_trigger_state;
	}
	return flags;
}
