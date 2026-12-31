/*
	INTERFACE.C

	Copyright (C) 1991-2001 and beyond by Bungie Studios, Inc.
	and the "Aleph One" developers.
 
	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	This license is contained in the file "COPYING",
	which is included with this source code; it is available online at
	http://www.gnu.org/licenses/gpl.html

	Thursday, December 30, 1993 6:56:22 PM
	Mac specific code.....

	Friday, July 8, 1994 2:32:44 PM (alain)
		All old code in here is obsolete. This now has interface for the top-level
		interface (Begin Game, etc…)
	Saturday, September 10, 1994 12:45:48 AM  (alain)
		the interface gutted again. just the stuff that handles the menu though, the rest stayed
		the same.
	Thursday, June 8, 1995 2:56:16 PM (ryan)
		Pillaged, raped, & burned. (in that order)

Jan 30, 2000 (Loren Petrich):
	Added some typecasts
	Removed some "static" declarations that conflict with "extern"
	Surrounded choose_saved_game_to_load with "extern "C""

Feb. 4, 2000 (Loren Petrich):
	Changed halt() to assert(false) for better debugging

Feb. 9, 2000 (Loren Petrich):
	Changed NUMBER_OF_INTRO_SCREENS to 3
	Changed NUMBER_OF_CREDIT_SCREENS to Hamish Sinclair's favorite number
	
	Fixed multiple-clicks-necessary problem for too few screens.
	Was in next_game_state(); set game_state.phase (countdown value) to zero.
	
Feb 19, 2000 (Loren Petrich):
	Set the single-player color to the player color set in the preferences,
	for the benefit of chase-cam users.

Mar 5, 2000 (Loren Petrich):
	Added reset_screen() when starting a game, so that extravision
	will not be persistent.

May 13, 2000 (Loren Petrich):
	Added Rhys Hill's fix for problems with quitting OpenGL

Aug 12, 2000 (Loren Petrich):
	Using object-oriented file handler

Aug 24, 2000 (Loren Petrich):
	Added source selector to calculate_picture_clut(), in order to better deal with
	object-oriented file handlers

Nov 25, 2000 (Loren Petrich):
	Added support for movies that start at any level, including at the end of a game.
	Also added end-screen control.

Jan 31, 2001 (Loren Petrich):
	In pause_game(), will stop the liquid faders that are active
	
Jan 25, 2002 (Br'fin (Jeremy Parsons)):
	Disabled network and network microphone calls under Carbon

Feb 27, 2002 (Br'fin (Jeremy Parsons)):
	Renabled network calls, but not microphone calls under Carbon

May 16, 2002 (Woody Zenfell):
    Enforcing standard player behavior with regard to films and netplay
    
Jun 5, 2002 (Loren Petrich):
	Added do-nothing "case _revert_game:" in portable_process_screen_click()
	at the request of Michael Adams.
        
Feb 1, 2003 (Woody Zenfell):
        Reenabling network microphone support on all platforms, trying to share code
        and present consistent interfaces to the greatest degree practical.
        
Feb 8-12, 2003 (Woody Zenfell):
        Introducing support for generalized game startup (will enable resumption of saved-games
        as netgames, among other things).

Feb 13, 2003 (Woody Zenfell):
        We can now resume games as network games.
*/

// NEED VISIBLE FEEDBACK WHEN APPLETALK IS NOT AVAILABLE!!!

/* ZZZ: more on enforcing standard behavior...
    + Standard behavior forced when playing a network game.
    + Standard behavior forced when replaying a film.
    + Custom behavior allowed when starting or restoring a single-player game.
    + No film recorded in single-player if custom behavior != standard behavior.

    Once films and netplay properly record each player's behavior prefs,
    and the relevant code uses per-player settings, this won't be necessary.
    Try a mass-search for "player_behavior" to find the areas affected.
*/

#ifdef A1_N64
extern "C" void n64_mark(char c);	// sdl2-n64: stall finder markers
extern "C" int sdl_n64_boot_note(void);	// sdl2-n64: 0 a normal boot, 1 the menu, 2 the versus lobby
#include <malloc.h>	// memalign
extern "C" void sdl_n64_reboot(int note);	// sdl2-n64: boot again, from scratch
extern "C" int n64_old_exit;	// sdl2-n64: draw test OLD EXIT, a game always ends with that
extern "C" int sdl_n64_largest_free_kb(void), sdl_n64_heap_free_kb(void);
extern "C" void sdl_n64_new_session(void);	// sdl2-n64: input and cheats as after a boot
extern "C" void sdl_n64_exit_start(void), sdl_n64_exit_done(void);	// sdl2-n64: how long going back to the menu takes (debug menu)
extern "C" int n64_hud_on_pic;	// sdl2-n64: the picture has the HUD on it already
extern "C" int n64_redraw_once;	// sdl2-n64 debug menu: draw one more frame while paused
#define N64_MARK(c) n64_mark(c)
#include <debug.h>	// debugf
#else
#define N64_MARK(c)
#endif
#include "cseries.h" // sorry ryan, nov. 4
#ifdef A1_N64
#include "n64_bots.h"	// N64: computer players (src/bots_n64.cpp)
#endif
#include <array>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <errno.h>
#ifdef A1_N64
extern "C" void sdl_n64_fatal(const char *message);	// sdl2-n64: the error screen
#endif
#include <algorithm>
#include <sstream>

#ifdef HAVE_LIBYUV
#include <libyuv/convert.h>
#include <libyuv/scale.h>
#endif

#ifdef PERFORMANCE
#include <perf.h>

extern TP2PerfGlobals perf_globals;
#endif

#include "map.h"
#include "shell.h"
#include "interface.h"
#include "player.h"
#include "network.h"
#include "screen_drawing.h"
#include "SoundManager.h"
#include "fades.h"
#include "game_window.h"
#include "game_errors.h"
#include "Music.h"
#include "images.h"
#include "screen.h"
#include "vbl.h"
#include "preferences.h"
#include "FileHandler.h"
#include "lua_script.h" // PostIdle
#include "interface_menus.h"
#include "XML_LevelScript.h"
#include "Movie.h"
#include "QuickSave.h"
#include "Plugins.h"
#include "Statistics.h"
#include "shell_options.h"
#include "OpenALManager.h"

#ifndef A1_N64	// (show_movie: no movies on the N64)
#define PL_MPEG_IMPLEMENTATION
#include "pl_mpeg.h"
#endif

#include "sdl_dialogs.h"
#include "sdl_widgets.h"
#include "network_dialog_widgets_sdl.h"

/* Change this when marathon changes & replays are no longer valid */
enum recording_version {
	RECORDING_VERSION_UNKNOWN = 0,
	RECORDING_VERSION_MARATHON = 1,
	RECORDING_VERSION_MARATHON_2 = 2,
	RECORDING_VERSION_MARATHON_INFINITY = 3,
	RECORDING_VERSION_ALEPH_ONE_EARLY = 4,
	RECORDING_VERSION_ALEPH_ONE_PRE_NET = 5,
	RECORDING_VERSION_ALEPH_ONE_PRE_PIN = 6,
	RECORDING_VERSION_ALEPH_ONE_1_0 = 7,
	RECORDING_VERSION_ALEPH_ONE_1_1 = 8,
	RECORDING_VERSION_ALEPH_ONE_1_2 = 9,
	RECORDING_VERSION_ALEPH_ONE_1_3 = 10,
	RECORDING_VERSION_ALEPH_ONE_1_4 = 11,
	RECORDING_VERSION_ALEPH_ONE_1_7 = 12,
	RECORDING_VERSION_ALEPH_ONE_1_11 = 13,
};
const short default_recording_version = RECORDING_VERSION_ALEPH_ONE_1_11;
const short max_handled_recording= RECORDING_VERSION_ALEPH_ONE_1_11;

#include "screen_definitions.h"
#include "interface_menus.h"

// LP addition: getting OpenGL rendering stuff
#include "render.h"
#include "OGL_Render.h"
#include "OGL_Blitter.h"
#include "alephversion.h"

// To tell it to stop playing,
// and also to run the end-game script
#include "XML_LevelScript.h"

// ZZZ: should the function that uses these (join_networked_resume_game()) go elsewhere?
#include "wad.h"
#include "game_wad.h"

#include "motion_sensor.h" // for reset_motion_sensor()
#ifdef A1_N64
#include "ReplacementSounds.h"
#include "SW_Texture_Extras.h"
#include "ViewControl.h"
extern "C" void n64_al_trim(void);	// al-n64
static void n64_load_base_settings();	// (below)
static bool n64_ending_song;	// the intro's music is the ending's own
#endif

#include "lua_hud_script.h"

#include <progress.h>

using alephone::Screen;

/* ------------- enums */

/* ------------- constants */
#define DISPLAY_PICT_RESOURCE_TYPE 'PICT'
#define CLOSE_WITHOUT_WARNING_DELAY (5*TICKS_PER_SECOND)

#define NUMBER_OF_INTRO_SCREENS (3)
#define INTRO_SCREEN_DURATION (215 * MACHINE_TICKS_PER_SECOND / TICKS_PER_SECOND) // fudge to align with sound

#ifdef DEMO
#define INTRO_SCREEN_TO_START_SONG_ON (1)
#elif defined(A1_N64)
// with the Bungie splash first (src/menu_n64.cpp), the song starts on the title
extern bool n64_menu_handles(int pict);
extern bool n64_menu_draw(int pict, SDL_Surface *dst, int highlight);	// src/menu_n64.cpp
#define INTRO_SCREEN_TO_START_SONG_ON (n64_menu_handles(INTRO_SCREEN_BASE + 1) ? 1 : 0)
#define N64_SPLASH_DURATION (3 * MACHINE_TICKS_PER_SECOND)	// the Bungie splash's time on screen
#else
#define INTRO_SCREEN_TO_START_SONG_ON (0)
#endif

#define INTRO_SCREEN_BETWEEN_DEMO_BASE (INTRO_SCREEN_BASE+1) /* +1 to get past the powercomputing */
#define NUMBER_OF_INTRO_SCREENS_BETWEEN_DEMOS (1)
#define DEMO_INTRO_SCREEN_DURATION (10 * MACHINE_TICKS_PER_SECOND)

#define TICKS_UNTIL_DEMO_STARTS (30 * MACHINE_TICKS_PER_SECOND)

#define NUMBER_OF_PROLOGUE_SCREENS 0
#define PROLOGUE_DURATION (10 * MACHINE_TICKS_PER_SECOND)

#define NUMBER_OF_EPILOGUE_SCREENS 1
#define EPILOGUE_DURATION (INDEFINATE_TIME_DELAY)

#define NUMBER_OF_CREDIT_SCREENS 7
#define CREDIT_SCREEN_DURATION (15 * 60 * MACHINE_TICKS_PER_SECOND)

#define NUMBER_OF_CHAPTER_HEADINGS 0
#define CHAPTER_HEADING_DURATION (7*MACHINE_TICKS_PER_SECOND)

// For exiting the Marathon app
// #if defined(DEBUG) || !defined(DEMO)
#define NUMBER_OF_FINAL_SCREENS 0
// #else
// #define NUMBER_OF_FINAL_SCREENS 1
// #endif
#define FINAL_SCREEN_DURATION (INDEFINATE_TIME_DELAY)

/* For teleportation, end movie, etc. */
#define EPILOGUE_LEVEL_NUMBER 256

/* ------------- structures */
struct game_state {
	short state;
	short flags;
	short user;
	int32 phase;
	uint64_t last_ticks_on_idle;
	short current_screen;
	bool suppress_background_tasks;
	bool current_netgame_allows_microphone;
	short main_menu_display_count; // how many times have we shown the main menu?
	short highlighted_main_menu_item;
};

struct screen_data {
	short screen_base;
	short screen_count;
	int32 duration;
};

#ifdef A1_N64
#include "n64_versus.h"
#include "n64_names.h"
#include "n64_infection.h"
#include "n64_gun_game.h"
bool n64_versus_active;	// a local versus match is being played
bool n64_end_to_lobby;	// a versus match over: back to the lobby (Survival, which has none: the main menu)
bool n64_reopen_lobby;	// ...shell.cpp opens it once the main menu is up
static bool n64_new_game_plus_pending;	// New Game + is about to start (begin_game)
extern "C" int n64_new_game_plus_open(void);	// sdl2-n64: the game has been finished
extern "C" void n64_unlocks_save(void);
extern "C" int sdl_n64_new_game_menu(void);	// sdl2-n64: 0 the game as it is, 1 New Game +, -1 neither
extern "C" int sdl_n64_coop_ports;	// ...with whom: a bit per controller (2-4) that joined on MULTIPLAYER
bool n64_join_player(int port);	// GameWorld/player.cpp
extern "C" int sdl_n64_difficulty;	// and how hard (the preferences' is Versus's and Survival's: Normal)
static bool n64_versus_pending;	// ...is about to start (begin_game)
static n64_versus_setup n64_vs;
extern "C" int n64_demo;	// the menu's demo is being played (computer players only)
int n64_demo;
extern int n64_player_port[8];	// vbl.cpp: each player's controller
long get_player_net_ranking(short player_index, short *kills, short *deaths, bool game_is_over);	// network_games.cpp
void calculate_ranking_text(char *buffer, long ranking);
// the split screen's scores (sdl2-n64: drawn over the views)
extern "C" int n64_hud_players(void) { return n64_view_count(); }	// (their views: a computer player has none)
extern "C" int n64_hud_everyone(void) { return dynamic_world ? dynamic_world->player_count : 0; }
#include "n64_survival.h"	// N64: Survival (src/survival_n64.cpp)
#include "n64_new_game_plus.h"	// N64: New Game + (src/new_game_plus_n64.cpp)
extern bool n64_lobby_survival;	// src/menu_n64.cpp: the lobby opens as Survival's
extern "C" int n64_hud_versus(void) { return n64_versus_active && !n64_survival_active; }	// (Survival is co-op: no versus scores)
extern "C" int n64_current_level(void) { return dynamic_world ? dynamic_world->current_level_number : -1; }	// Rasterizer_N64.cpp: the level's fog colour
extern "C" const char *n64_hud_level_name(void) { return static_world ? static_world->level_name : ""; }	// sdl2-n64: the spare quarter in 3-player co-op
extern "C" int n64_hud_score(int player, int *kills, int *deaths, char *score, int len)
{
	if (!dynamic_world || player < 0 || player >= dynamic_world->player_count) return 0;
	short k = 0, d = 0;
	// (a team game: their side's)
	const long ranking = n64_team_game ? n64_team_ranking(get_player_data(player)->team, &k, &d) : get_player_net_ranking((short) player, &k, &d, false);
	*kills = k; *deaths = d;
	if (GET_GAME_TYPE() == _game_of_kill_monsters || GET_GAME_TYPE() == _game_of_cooperative_play)
		snprintf(score, len, "%d", (int) k);	// kills
	else {	// time on the hill, with the ball, as "it"...
		char t[64];
		calculate_ranking_text(t, ranking);
		snprintf(score, len, "%s", t);
	}
	return 1;
}
// Versus: a player's score is on their view only for a moment after they've defeated an opponent (the user's wish).
// Returns how many steps ago that was, and 1; 0: nothing to show. Counted from everyone's own list of who killed them: suicides and teammates aren't in it
extern "C" int n64_hud_score_due(int player)
{
	enum { SHOWN = 5 * TICKS_PER_SECOND / 2 };
	static int32 since[8], seen_at[8]; static int seen[8]; static bool due[8];
	if (!dynamic_world || player < 0 || player >= MIN(dynamic_world->player_count, 8)) return 0;
	if (n64_gun_game) return 0;	// (their new gun's name says it)
	const short team = get_player_data(player)->team;
	int kills = 0;
	for (short i = 0; i < dynamic_world->player_count; i++) {
		const player_data *p = get_player_data(i);
		if (i != player && !(n64_team_game && p->team == team)) kills += p->damage_taken[player].kills;
	}
	const int32 now = dynamic_world->tick_count;
	if (now < seen_at[player] || kills < seen[player]) { due[player] = false; seen[player] = 0; }	// (another match)
	if (kills > seen[player]) { due[player] = true; since[player] = now; }
	seen[player] = kills; seen_at[player] = now;
	if (now - since[player] >= SHOWN) due[player] = false;
	return due[player] ? now - since[player] + 1 : 0;
}
// the pause menu's list (sdl2-n64): who's in that place (0 the first), computer players too, in the results screen's
// order (in a team game the leading side's first). score: "" where the kills are the score. *side: 0 red, 1 blue, -1 no teams
extern "C" int n64_hud_standing(int place, const char **name, int *kills, int *deaths, char *score, int len, int *side)
{
	const int n = dynamic_world ? MIN(dynamic_world->player_count, 8) : 0;
	if (place < 0 || place >= n) return 0;
	struct { int player; long team, own; short kills, deaths; } rows[8], one;
	for (int i = 0; i < n; i++) {
		short k, d;
		one.player = i; one.own = get_player_net_ranking((short) i, &one.kills, &one.deaths, false);
		one.team = n64_team_game ? n64_team_ranking(get_player_data(i)->team, &k, &d) * 2 + (get_player_data(i)->team == N64_TEAM_RED) : 0;	// (level: red's together all the same)
		int at = i;
		for (; at > 0 && (rows[at - 1].team < one.team || (rows[at - 1].team == one.team && rows[at - 1].own < one.own)); at--) rows[at] = rows[at - 1];
		rows[at] = one;
	}
	const player_data *p = get_player_data(rows[place].player);
	*name = p->name; *kills = rows[place].kills; *deaths = rows[place].deaths;
	*side = !n64_team_game ? -1 : p->team == N64_TEAM_RED ? 0 : 1;
	score[0] = 0;
	if (n64_gun_game) snprintf(score, len, "%d/%d", n64_gun_game_gun((short) rows[place].player), n64_gun_game_guns());
	if (GET_GAME_TYPE() != _game_of_kill_monsters && GET_GAME_TYPE() != _game_of_cooperative_play) {
		char t[64];
		calculate_ranking_text(t, rows[place].own);
		snprintf(score, len, "%s", t);
	}
	return 1;
}
// a team game's side n (0, 1), for the spare quarter with 3 players: its name and score. 0: no teams
extern "C" int n64_hud_team(int n, const char **name, char *score, int len)
{
	if (!dynamic_world || !n64_team_game) return 0;
	const short team = n ? N64_TEAM_BLUE : N64_TEAM_RED;
	*name = n ? "BLUE" : "RED";
	for (int i = 0; i < dynamic_world->player_count; i++) {
		int k, d;
		if (get_player_data(i)->team == team) return n64_hud_score(i, &k, &d, score, len);
	}
	return 0;
}
#endif

#ifdef HAVE_STEAM

#include <steamshim_child.h>

struct steam_workshop_uploader_ui_data {
	uint64_t item_id;
	int item_type;
	int content_type;
	FileSpecifier directory_path;
	FileSpecifier thumbnail_path;
	bool is_scenarios_compatible;
};

extern steam_game_information steam_game_info;

#endif

/* -------------- constants */
struct screen_data display_screens[]= {
	{ INTRO_SCREEN_BASE, NUMBER_OF_INTRO_SCREENS, INTRO_SCREEN_DURATION },
	{ MAIN_MENU_BASE, 1, 0 },
	{ CHAPTER_SCREEN_BASE, NUMBER_OF_CHAPTER_HEADINGS, CHAPTER_HEADING_DURATION },
	{ PROLOGUE_SCREEN_BASE, NUMBER_OF_PROLOGUE_SCREENS, PROLOGUE_DURATION },
	{ EPILOGUE_SCREEN_BASE, NUMBER_OF_EPILOGUE_SCREENS, EPILOGUE_DURATION },
	{ CREDIT_SCREEN_BASE, NUMBER_OF_CREDIT_SCREENS, CREDIT_SCREEN_DURATION},
	{ INTRO_SCREEN_BETWEEN_DEMO_BASE, NUMBER_OF_INTRO_SCREENS_BETWEEN_DEMOS, DEMO_INTRO_SCREEN_DURATION },
	{ FINAL_SCREEN_BASE, NUMBER_OF_FINAL_SCREENS, FINAL_SCREEN_DURATION }
};

struct screen_data m1_display_screens[]= {
	{ 1111, 4, INTRO_SCREEN_DURATION },
	{ MAIN_MENU_BASE, 1, 0 },
	{ 10000, NUMBER_OF_CHAPTER_HEADINGS, CHAPTER_HEADING_DURATION },
	{ PROLOGUE_SCREEN_BASE, NUMBER_OF_PROLOGUE_SCREENS, PROLOGUE_DURATION },
	{ EPILOGUE_SCREEN_BASE, NUMBER_OF_EPILOGUE_SCREENS, EPILOGUE_DURATION },
	{ 1000, 1, CREDIT_SCREEN_DURATION},
	{ INTRO_SCREEN_BETWEEN_DEMO_BASE, NUMBER_OF_INTRO_SCREENS_BETWEEN_DEMOS, DEMO_INTRO_SCREEN_DURATION },
	{ FINAL_SCREEN_BASE, NUMBER_OF_FINAL_SCREENS, FINAL_SCREEN_DURATION }
};



/* -------------- local globals */
static struct game_state game_state;
static std::shared_ptr<SoundPlayer> introduction_sound = nullptr;
static FileSpecifier DraggedReplayFile;
static bool interface_fade_in_progress= false;
static short current_picture_clut_depth;
static struct color_table *animated_color_table= NULL;
static struct color_table *current_picture_clut= NULL;

/* -------------- externs */
extern short interface_bit_depth;
extern short bit_depth;
extern bool shapes_file_is_m1();

/* ----------- prototypes/PREPROCESS_MAP_MAC.C */
extern bool load_game_from_file(FileSpecifier& File, bool run_scripts);
extern bool choose_saved_game_to_load(FileSpecifier& File);

/* ---------------------- prototypes */
static void display_credits(void);
static void draw_button(short index, bool pressed);
static void draw_powered_by_aleph_one(bool pressed);
static void handle_replay(bool last_replay);
static bool begin_game(short user, bool cheat);
static void start_game(short user, bool changing_level);
// LP: "static" removed
void handle_load_game(void);
static void handle_save_film(void);
static void finish_game(bool return_to_main_menu);
static void clean_up_after_failed_game(bool inNetgame, bool inRecording, bool inFullCleanup);
static void handle_network_game(bool gatherer);
static void next_game_screen(void);
static void handle_interface_menu_screen_click(short x, short y, bool cheatkeys_down);

static void display_introduction(void);
static void display_loading_map_error(void);
static void display_quit_screens(void);
static void	display_screen(short base_pict_id);
static void display_introduction_screen_for_demo(void);
static void display_epilogue(void);
#ifdef A1_N64
static bool n64_menu_cut;	// the menu next up is cut to (from Survival's game over), its items fading in
extern bool n64_survival_over_screen(int score);	// src/menu_n64.cpp
extern "C" int n64_survival_result(int score, int *best);	// sdl2-n64: keeps the best score
bool n64_over_best;	// the Survival game just over: a new best
static bool n64_epilogue_fresh;	// booted again for the ending (sdl_n64_reboot's note 3)
static std::optional<uint32_t> n64_chapter_slot;	// the music player's slot for chapter sounds
static int n64_first_kb;	// the biggest free block of memory as the first game after a boot loaded its level
static int n64_gone_kb;	// ...and once the last game's memory was given back (n64_game_gone)
#endif
static void display_about_dialog();

static void force_system_colors(bool fade_music);
static bool point_in_rectangle(short x, short y, screen_rectangle *rect);

static void start_interface_fade(short type, struct color_table *original_color_table);
static void update_interface_fades(void);
static void interface_fade_out(short pict_resource_number, bool fade_music);
static bool can_interface_fade_out(void);
static void transfer_to_new_level(short level_number);
static void try_and_display_chapter_screen(short level, bool interface_table_is_valid, bool text_block);

static screen_data *get_screen_data(
	short index);

/* ---------------------- code begins */

screen_data *get_screen_data(
	short index)
{
	assert(index>=0 && index<NUMBER_OF_SCREENS);
#ifdef A1_N64
	// Marathon 1 starts with our title and has our credits too, if the ROM has them
	// (src/menu_n64.cpp); its chapter screens stay its own
	if ((index == _display_intro_screens || index == _display_credits) && n64_menu_handles(MAIN_MENU_BASE))
		return display_screens+index;
#endif
	if (shapes_file_is_m1())
		return m1_display_screens+index;
	return display_screens+index;
}

void initialize_game_state(
	void)
{
	game_state.state= _display_intro_screens;
	game_state.user= _single_player;
	game_state.flags= 0;
	game_state.current_screen= 0;
	game_state.suppress_background_tasks= true;
	game_state.main_menu_display_count= 0;

	toggle_menus(false);

	if(shell_options.insecure_lua) {
	  alert_user(expand_app_variables("Insecure Lua has been manually enabled. Malicious Lua scripts can use Insecure Lua to take over your computer. Unless you specifically trust every single Lua script that will be running, you should quit $appName$ IMMEDIATELY.").c_str());
	}

#ifdef A1_N64
	// small things kept for good, otherwise made while a menu or level is loaded:
	// left in the middle of the memory it gives back (n64_game_gone)
	Movie::instance();
	SoundReplacements::instance();
	StatsManager::instance();
	SW_Texture_Extras::instance();
	set_saved_game_name_to_default();
	n64_load_base_settings();
#endif
	if (!shell_options.editor && shell_options.replay_directory.empty())
	{
#if defined(A1_N64) && defined(N64_AUTOSTART)
		// Testing aid: start a new game right away instead of the intro and
		// main menu (build with N64_AUTOSTART=0 to get the menu back).
		if (true)
		{
			game_state.state= _display_main_menu;
			game_state.current_screen= 0;
			game_state.phase= TICKS_UNTIL_DEMO_STARTS;
			game_state.last_ticks_on_idle= machine_tick_count();
			game_state.highlighted_main_menu_item= iNewGame;
			Plugins::instance()->set_mode(Plugins::kMode_Menu);
			change_screen_mode(_screentype_menu);
			do_menu_item_command(mInterface, iNewGame, false);
		}
		else
#endif
#ifdef A1_N64
		// rebooted at the end of a game (finish_game): straight to the menu,
		// or to the versus lobby
		const int n64_note = sdl_n64_boot_note();
		if (n64_note == 2) n64_reopen_lobby = true;
		if ((n64_note & 0xff) == 3)
		{	// rebooted to show the ending (display_epilogue)
			EndScreenIndex = (short) ((n64_note >> 8) & 0xfff);
			NumEndScreens = (short) ((n64_note >> 20) & 0xfff);
			n64_epilogue_fresh = true;
			display_epilogue();
		}
		else
		if ((n64_note & 0xff) == 4)
		{	// rebooted at the end of a Survival game: the score, on the menu's background, then the menu
			change_screen_mode(_screentype_menu);
			Music::instance()->RestartIntroMusic();
			n64_menu_cut = n64_survival_over_screen(n64_note >> 8);
			display_main_menu();
		}
		else
		if (shell_options.skip_intro || n64_note)
#else
		if (shell_options.skip_intro)
#endif
		{
			display_main_menu();
		}
		else
		{
			display_introduction();
		}
	}
}

void force_game_state_change(
	void)
{
	game_state.phase= 0;
}

bool player_controlling_game(
	void)
{
	bool player_in_control= false;

	if( (game_state.user==_single_player || game_state.user==_network_player) && (game_state.state==_game_in_progress || game_state.state==_switch_demo) )
	{
		player_in_control= true;
	}
	
	return player_in_control;
}

void toggle_suppression_of_background_tasks(
	void)
{
	game_state.suppress_background_tasks= !game_state.suppress_background_tasks;
}

void set_game_state(
	short new_state)
{
	short old_state= game_state.state;

	switch(old_state)
	{
		case _game_in_progress:
			switch(new_state)
			{
				case _close_game:
					finish_game(true);
					break;
					
				case _quit_game:
					finish_game(false);
					display_quit_screens();
					break;
					
				case _switch_demo:
					/* Because Alain's code calls us at interrupt level 1, */
					/*  we must defer processing of this message until idle */
					game_state.state= _switch_demo;
					game_state.phase= 0;
					break;
					
				case _revert_game:
					/* Because reverting a game in the middle of the update_world loop sounds */
					/*  sketchy, this is not done until idle time.. */
					game_state.state= new_state;
					game_state.phase= 0;
					break;

				case _change_level:
					game_state.state= new_state;
					game_state.phase= 0;
					break;
					
				default: 
					assert(false);
					break;
			}
			break;

		default:
			game_state.state= new_state;
			break;
	}
}

short get_game_state(
	void)
{
	return game_state.state;
}

bool current_netgame_allows_microphone()
{
	return game_state.current_netgame_allows_microphone;
}

bool suppress_background_events(
	void)
{
	return game_state.suppress_background_tasks;
}

short get_game_controller(
	void)
{
	return game_state.user;
}

void set_change_level_destination(
	short level_number)
{
	assert(game_state.state== _change_level);
	game_state.current_screen= level_number;
}

static short get_difficulty_level(void)
{
	return player_preferences->difficulty_level;
}


// ----- ZZZ start support for generalized game startup -----
// (should this be split out (with some other game startup code) to a new file?)

// In this scheme, a "start" corresponds to a player available at the moment, who will
// participate in the game we're starting up.  In general when this code talks about a
// 'player', it is referring to an already-existing player in the game world (which should
// already be restored or initialized fairly well before these routines are used).
// Generalized game startup will match starts to existing players, set leftover players
// as "zombies" so they exist but just stand there, and create new players to correspond
// with any remaining starts.  As such it can handle both resume-game (some players already
// exist) and new-game (dynamic_world->player_count == 0) operations.

static void construct_single_player_start(player_start_data* outStartArray, short* outStartCount)
{
        if(outStartCount != NULL)
        {
                *outStartCount = 1;
        }

        outStartArray[0].team = player_preferences->color;
        outStartArray[0].color = player_preferences->color;
        outStartArray[0].identifier = 0;
#ifdef A1_N64
        n64_player_label(0, outStartArray[0].name, MAXIMUM_PLAYER_START_NAME_LENGTH + 1, "Player %d");	// (as the others who join; the preferences' is Aleph One's own "Bob User", on every death in co-op)
#else
        strncpy(outStartArray[0].name, player_preferences->name, MAXIMUM_PLAYER_START_NAME_LENGTH+1);
#endif
				
        set_player_start_doesnt_auto_switch_weapons_status(&outStartArray[0], dont_switch_to_new_weapon());
}

// This should be safe to use whether starting or resuming, and whether single- or multiplayer.
static void synchronize_players_with_starts(const player_start_data* inStartArray, short inStartCount, short inLocalPlayerIndex)
{
        assert(inLocalPlayerIndex >= 0 && inLocalPlayerIndex < inStartCount);
        
        // s will walk through all the starts
        int s = 0;
        
        // First we process existing players
        for( ; s < dynamic_world->player_count; s++)
        {
                player_data* thePlayer = get_player_data(s);

                if(inStartArray[s].identifier == NONE)
                {
                        // No start (live player) to go with this player (stored player)
                        SET_PLAYER_ZOMBIE_STATUS(thePlayer, true);
                }
                else
                {
                        // Update player's appearance to match the start
                        thePlayer->team = inStartArray[s].team;
                        thePlayer->color = inStartArray[s].color;
                        thePlayer->identifier = player_identifier_value(inStartArray[s].identifier);
                        strncpy(thePlayer->name, inStartArray[s].name, MAXIMUM_PLAYER_NAME_LENGTH+1);

                        SET_PLAYER_DOESNT_AUTO_SWITCH_WEAPONS_STATUS(thePlayer,
                            player_identifier_doesnt_auto_switch_weapons(inStartArray[s].identifier));

                        // Make sure if player was saved as zombie, they're not now.
                        SET_PLAYER_ZOMBIE_STATUS(thePlayer, false);
                }
        }
        
        // Designate the local player if they already exist
        if (inLocalPlayerIndex < s)
        {
            set_local_player_index(inLocalPlayerIndex);
            set_current_player_index(inLocalPlayerIndex);
        }
        
        // If there are any starts left, we need new players for them
        for( ; s < inStartCount; s++)
        {
                new_player_flags flags = (s == inLocalPlayerIndex ? new_player_make_local_and_current : 0);
                int theIndex = new_player(inStartArray[s].team, inStartArray[s].color, inStartArray[s].identifier, flags);
                assert(theIndex == s);
                player_data* thePlayer = get_player_data(theIndex);
                strncpy(thePlayer->name, inStartArray[s].name, MAXIMUM_PLAYER_NAME_LENGTH+1);
        }
}

static short find_start_for_identifier(const player_start_data* inStartArray, short inStartCount, short _inIdentifier)
{
        short inIdentifier= player_identifier_value(_inIdentifier);
        short s;
        for(s = 0; s < inStartCount; s++)
        {
                if(player_identifier_value(inStartArray[s].identifier) == inIdentifier)
                {
                        break;
                }
        }
        
        return (s == inStartCount) ? NONE : s;
}

// The single-player machine, gatherer, and joiners all will use this routine.  It should take most of its
// cues from the "extras" that load_game_from_file() does.
static bool make_restored_game_relevant(bool inNetgame, const player_start_data* inStartArray, short inStartCount)
{
        RunLuaScript();
        game_is_networked = inNetgame;
        
        // set_random_seed() needs to happen before synchronize_players_with_starts()
        // since the latter calls new_player() which almost certainly uses global_random().
        // Note we always take the random seed directly from the dynamic_world, no need to screw around
        // with copying it from game_information or the like.
        set_random_seed(dynamic_world->random_seed);
        
        short theLocalPlayerIndex;
        
#if !defined(DISABLE_NETWORKING)
        // Much of the code in this if()...else is very similar to code in begin_game(), should probably try to share.
        if(inNetgame)
        {
                game_info *network_game_info= (game_info *)NetGetGameData();
                
                dynamic_world->game_information.game_time_remaining= network_game_info->time_limit;
                dynamic_world->game_information.kill_limit= network_game_info->kill_limit;
                dynamic_world->game_information.game_type= network_game_info->net_game_type;
                dynamic_world->game_information.game_options= network_game_info->game_options;
                dynamic_world->game_information.initial_random_seed= network_game_info->initial_random_seed;
                dynamic_world->game_information.difficulty_level= network_game_info->difficulty_level;
                dynamic_world->game_information.cheat_flags= network_game_info->cheat_flags;

                // ZZZ: until players specify their behavior modifiers over the network,
                // to avoid out-of-sync we must force them all the same.
                standardize_player_behavior_modifiers();
                
                theLocalPlayerIndex = NetGetLocalPlayerIndex();
        }
        else
#endif // !defined(DISABLE_NETWORKING)
        {
#ifndef A1_N64	// (chosen when the game was started, and saved with it)
                dynamic_world->game_information.difficulty_level= get_difficulty_level();
#endif
                restore_custom_player_behavior_modifiers();
                theLocalPlayerIndex = find_start_for_identifier(inStartArray, inStartCount, 0);
        }
        
        assert(theLocalPlayerIndex != NONE);

        synchronize_players_with_starts(inStartArray, inStartCount, theLocalPlayerIndex);
        
        bool success = entering_map(true /*restoring game*/);

        reset_motion_sensor(theLocalPlayerIndex);

        if(!success) clean_up_after_failed_game(inNetgame, false /*recording*/, true /*full cleanup*/);

        return success;
}

bool load_saved_game_from_flat_data(byte* saved_flat_data)
{
	if (!saved_flat_data) return false;

	wad_header theWadHeader;
	wad_data* theWad;

	theWad = inflate_flat_data(saved_flat_data, &theWadHeader);
	if (!theWad)
	{
		free(saved_flat_data);
		return false;
	}

	dynamic_data dynamic_data_wad;
	bool result = get_dynamic_data_from_wad(theWad, &dynamic_data_wad);
	assert(result);

	Plugins::instance()->set_mode(dynamic_data_wad.player_count > 1 ? Plugins::kMode_Net : Plugins::kMode_Solo);

	ResetLevelScript();
	uint32 theParentChecksum = theWadHeader.parent_checksum;

	bool found_map = use_map_file(theParentChecksum);
	if (found_map) RunLevelScript(dynamic_data_wad.current_level_number);

	bool success = process_map_wad(theWad, true /* resuming */, theWadHeader.data_version);
	free_wad(theWad); /* Note that the flat data points into the wad. */
	// ZZZ: maybe this is what the Bungie comment meant, but apparently
	// free_wad() somehow (voodoo) frees theSavedGameFlatData as well.

	// try to locate the Map file for the saved-game, so that (1) we have a crack
	// at continuing the game if the original gatherer disappears, and (2) we can
	// save the game on our own machine and continue it properly (as part of a bigger scenario) later.
	if (found_map)
	{
		// LP: getting the level scripting off of the map file
		// Being careful to carry over errors so that Pfhortran errors can be ignored
		short SavedType, SavedError = get_game_error(&SavedType);
		LoadAchievementsLua();
		LoadStatsLua();
		set_game_error(SavedType, SavedError);
	}
	else
	{
		/* Tell the user they’re screwed when they try to leave this level. */
		// ZZZ: should really issue a different warning since the ramifications are different
		alert_user(infoError, strERRORS, cantFindMap, 0);

		// LP addition: makes the game look normal
		hide_cursor();

		/* Set to the default map. */
		set_to_default_map();

		LoadAchievementsLua();
		LoadStatsLua();
	}

	if (!game_is_networked)
	{
		if (dynamic_world->player_count == 1)
			LoadSoloLua();
		else
			LoadReplayNetLua();
	}

	return success;
}

// ZZZ end generalized game startup support -----

#if !defined(DISABLE_NETWORKING)
// ZZZ: this will get called (eventually) shortly after NetUpdateJoinState() returns netStartingResumeGame
bool join_networked_resume_game()
{
    player_start_data theStarts[MAXIMUM_NUMBER_OF_PLAYERS];
    short theStartCount;

    // Get the saved-game data
    byte* theSavedGameFlatData = NetReceiveGameData(false /* do_physics */);
    auto saved_wad_length = theSavedGameFlatData ? get_flat_data_length(theSavedGameFlatData) : 0;
	std::vector<byte> saved_wad_data(theSavedGameFlatData, theSavedGameFlatData + saved_wad_length);

    bool success = load_saved_game_from_flat_data(theSavedGameFlatData);
    if(success)
    {
        Crosshairs_SetActive(player_preferences->crosshairs_active);
        LoadHUDLua();
        RunLuaHUDScript();
                        
        // set the revert-game info to defaults (for full-auto saving on the local machine)
        set_saved_game_name_to_default();
                        
        construct_multiplayer_starts(theStarts, &theStartCount);
        success = make_restored_game_relevant(true /* multiplayer */, theStarts, theStartCount);
    }

    if(success)
    {
        set_recording_header_data(theStartCount, dynamic_world->current_level_number, ((game_info*)NetGetGameData())->parent_checksum,
            default_recording_version, theStarts, &dynamic_world->game_information);

        set_recording_saved_wad_data(saved_wad_data);
        start_recording();

        start_game(_network_player, false /*changing level?*/);
    }
        
    return success;
}
#endif // !defined(DISABLE_NETWORKING)

extern bool load_and_start_game(FileSpecifier& File);

#ifdef A1_N64
// the original game's own rules (Aleph One's "classic" solo gameplay, the one
// it replays Bungie's films with): its quirks and bugs as they were, in a new
// game and a continued one alike. Marathon 1 has no profile of its own (Aleph
// One plays it by its M1 settings).
static void n64_original_rules()
{
#if defined(N64_GAME_M2)
	load_film_profile(FILM_PROFILE_MARATHON_2);
#elif defined(N64_GAME_INF)
	load_film_profile(FILM_PROFILE_MARATHON_INFINITY);
#else
	load_film_profile(FILM_PROFILE_DEFAULT);
#endif
	// ...except the terminals, which keep Aleph One's handling (line
	// counting, word wrap, paging past full-width pictures): the port's
	// terminal layout is built and checked on it
	film_profile.calculate_terminal_lines_correctly = true;
	film_profile.better_terminal_word_wrap = true;
	film_profile.page_up_past_full_width_term_pict = true;
}
#endif

// ZZZ: changes to use generalized game startup support
// This will be used only on the machine that picked "Continue Saved Game".
bool load_and_start_game(FileSpecifier& File)
{
	bool success;

	hide_cursor();
	if (can_interface_fade_out()) 
	{
		interface_fade_out(MAIN_MENU_BASE, true);
	}
#ifdef A1_N64
	{	// the menu's buffers and pictures (~1.2 MB) aren't needed any more, and
		// the saved game is read (whole) before entering_map frees them
		extern void n64_release_menu_buffers();
		n64_release_menu_buffers();
	}
	n64_original_rules();	// (before anything of the game is made)
#endif

	initialize_map_for_new_game();
	auto pluginMode = saved_game_was_networked(File) == 1 ? Plugins::kMode_Net : Plugins::kMode_Solo;
	Plugins::instance()->set_mode(pluginMode);
	success= load_game_from_file(File, false);

	if (!success)
	{
		/* Reset the system colors, since the screen clut is all black.. */
		force_system_colors(false);
		show_cursor(); // JTP: Was hidden by force system colors
		display_loading_map_error();
	}

	bool userWantsMultiplayer;	
	size_t theResult = UNONE;

	if (success)
	{
		theResult = should_restore_game_networked(File);
	}

	if (theResult == UNONE)
	{
		// cancelled
		success = false;
	}
	else
	{
		userWantsMultiplayer = (theResult != 0);
	}

	if (success)
	{
		game_state.user = userWantsMultiplayer ? _network_player : _single_player;
#ifdef A1_N64	// (a second copy of the save in one piece, 200 to 600 KB, only sent to other players)
		auto theSavedGameFlatData = std::unique_ptr<byte, decltype(&free)>(userWantsMultiplayer ? (byte*)get_flat_data(File, false /* union wad? */, 0 /* level # */) : nullptr, free);
#else
		auto theSavedGameFlatData = std::unique_ptr<byte, decltype(&free)>((byte*)get_flat_data(File, false /* union wad? */, 0 /* level # */), free);
#endif
		int theSavedGameFlatDataLength = theSavedGameFlatData ? get_flat_data_length(theSavedGameFlatData.get()) : 0;
#ifdef A1_N64
		success = theSavedGameFlatDataLength > 0 || !userWantsMultiplayer;
#else
		success = theSavedGameFlatDataLength > 0;
#endif

#if !defined(DISABLE_NETWORKING)
		if (userWantsMultiplayer)
		{
			if (success)
			{
				set_game_state(_displaying_network_game_dialogs);

				//we don't know at this point if we are going to use a remote hub but this must be set if we do
				NetSetResumedGameWadForRemoteHub(theSavedGameFlatData.get(), theSavedGameFlatDataLength);

				bool use_remote_hub;
				success = network_gather(true /*resuming*/, use_remote_hub);
				if (success && use_remote_hub) return join_networked_resume_game();
			}
		}
#endif // !defined(DISABLE_NETWORKING)

		if (success)
		{
			Crosshairs_SetActive(player_preferences->crosshairs_active);
			LoadHUDLua();
			RunLuaHUDScript();

			// load the scripts we put off before
			short SavedType, SavedError = get_game_error(&SavedType);
			if (!userWantsMultiplayer)
			{
				LoadSoloLua();
			}
			LoadAchievementsLua();
			LoadStatsLua();
			set_game_error(SavedType, SavedError);

			player_start_data theStarts[MAXIMUM_NUMBER_OF_PLAYERS];
			short theNumberOfStarts;

#if !defined(DISABLE_NETWORKING)
			if (userWantsMultiplayer)
			{
				construct_multiplayer_starts(theStarts, &theNumberOfStarts);
			}
			else
#endif // !defined(DISABLE_NETWORKING)
			{
				construct_single_player_start(theStarts, &theNumberOfStarts);
			}

			match_starts_with_existing_players(theStarts, &theNumberOfStarts);

#if !defined(DISABLE_NETWORKING)
			if (userWantsMultiplayer)
			{
				NetSetupTopologyFromStarts(theStarts, theNumberOfStarts);
				success = NetStart();
				if (success)
				{
					OSErr theError = NetDistributeGameDataToAllPlayers(theSavedGameFlatData.get(), theSavedGameFlatDataLength, false /* do_physics? */);
					if (theError != noErr)
					{
						success = false;
					}
				}
			}
#endif // !defined(DISABLE_NETWORKING)

			if (success)
			{
				success = make_restored_game_relevant(userWantsMultiplayer, theStarts, theNumberOfStarts);

				if (success)
				{
					set_recording_header_data(theNumberOfStarts, dynamic_world->current_level_number, userWantsMultiplayer ? ((game_info*)NetGetGameData())->parent_checksum : get_current_map_checksum(),
						default_recording_version, theStarts, &dynamic_world->game_information);

#ifndef A1_N64	// films aren't used on the N64: two more ~200 KB copies of the save that don't fit
					std::vector<byte> saved_wad_data(theSavedGameFlatData.get(), theSavedGameFlatData.get() + theSavedGameFlatDataLength);
					set_recording_saved_wad_data(saved_wad_data);
#endif
					start_recording();
					
					start_game(game_state.user, false);
				}
			}
		}
	}
        
	if (!success) {
		/* We failed.  Balance the cursor */
		/* Should this also force the system colors or something? */
		show_cursor();
	}

	return success;
}

extern bool handle_open_replay(FileSpecifier& File);

bool handle_open_replay(FileSpecifier& File)
{
	DraggedReplayFile = File;
	
	bool success;
	
	force_system_colors(true);
	success= begin_game(_replay_from_file, false);
	if(!success) display_main_menu();
	return success;
}

bool handle_edit_map()
{
	bool success;

	force_system_colors(true);
	success = begin_game(_single_player, false);
	if (!success) display_main_menu();
	return success;
}

// Called from within update_world..
bool check_level_change(
	void)
{
	bool level_changed= false;

	if(game_state.state==_change_level)
	{
		transfer_to_new_level(game_state.current_screen);
		level_changed= true;
	}
	
	return level_changed;
}

#ifdef A1_N64
extern "C" int sdl_n64_paused;	// sdl2-n64: L toggles the debug overlay while paused
extern "C" int sdl_n64_terminal_open;	// sdl2-n64 (screen.cpp sets it: player 1 reading a terminal)
extern bool player_in_terminal_mode(short player_index);	// computer_interface.cpp
extern "C" int sdl_n64_pad_state(int port, uint32_t *buttons, int *sx, int *sy);	// sdl2-n64: the credits' scroll speed
extern SDL_Surface *draw_surface;	// screen_drawing.cpp: the port drawn into
extern "C" int sdl_n64_credits_open;	// sdl2-n64: no menu presses from the stick while the credits scroll
// (nor, back on the menu, until the stick, held to speed them up, has been let go)
static __attribute__((noinline)) void n64_credits_open_now()
{
	if (game_state.state == _display_credits) { sdl_n64_credits_open = 1; return; }
	if (!sdl_n64_credits_open) return;
	uint32_t buttons; int sx = 0, sy = 0;
	sdl_n64_pad_state(0, &buttons, &sx, &sy);
	if (game_state.state != _display_main_menu || (sy < 25 && sy > -25)) sdl_n64_credits_open = 0;
}
#endif
void pause_game(
	void)
{
#ifdef A1_N64
	if (n64_demo) return;	// (START ends it: shell.cpp)
	sdl_n64_paused = 1;
#endif
	set_keyboard_controller_status(false);
	show_cursor();
	if (!game_is_networked && OpenALManager::Get()) OpenALManager::Get()->Pause(true);
}

void resume_game(
	void)
{
#ifdef A1_N64
	sdl_n64_paused = 0;
	extern int n64_pads_resumed;	// vbl.cpp
	n64_pads_resumed = 0xF;
#endif
	hide_cursor();
#ifdef HAVE_OPENGL
	if (OGL_IsActive())
		OGL_Blitter::BoundScreen(true);
#endif
	validate_world_window();
	set_keyboard_controller_status(true);
	if (OpenALManager::Get()) OpenALManager::Get()->Pause(false);
}

#ifdef A1_N64	// (no dialog toolkit on the N64: Makefile.n64)
void show_quit_without_saving(std::function<void()> accept_callback) { accept_callback(); }
#else
void show_quit_without_saving(std::function<void()> accept_callback)
{
	auto d = std::make_unique<dialog>();
	vertical_placer *placer = new vertical_placer;
	placer->dual_add (new w_static_text("Are you sure you wish to"), *d);
	placer->dual_add (new w_static_text("cancel the game in progress?"), *d);
	placer->add (new w_spacer(), true);
	
	horizontal_placer *button_placer = new horizontal_placer;
	w_button *default_button = new w_button("YES", [=](void* d) {
		dialog_ok(d);
		accept_callback();
	}, d.get());
	button_placer->dual_add (default_button, *d);
	button_placer->dual_add (new w_button("NO", dialog_cancel, d.get()), *d);
	d->activate_widget(default_button);
	placer->add(button_placer, true);
	d->set_widget_placer(placer);

	ingame_dialog_push(std::move(d));
}
#endif

#ifdef A1_N64	// (no dialog toolkit on the N64: Makefile.n64)
void show_ingame_menu() {}
#else
void show_ingame_menu()
{
	auto d = std::make_unique<dialog>();
	vertical_placer* placer = new vertical_placer;
	w_button* resume_button = new w_button("RETURN TO GAME", [](void* p) { dialog_cancel(p); }, d.get());
	placer->dual_add(resume_button, *d);

	placer->add(new w_spacer{static_cast<uint16_t>(get_theme_space(BUTTON_WIDGET, BUTTON_HEIGHT)/2)}, true);

	w_button* graphics_button = new w_button("GRAPHICS", [](void*) { graphics_dialog_ingame(); });
	placer->dual_add(graphics_button, *d);


	w_button* controls_button = new w_button("CONTROLS", [](void*) { controls_dialog(true); });
	placer->dual_add(controls_button, *d);

	w_button* sound_button = new w_button("SOUND", [](void*) { sound_dialog(true); });
	placer->dual_add(sound_button, *d);

	const auto quit_callback = [](void* d)
	{
		if (PLAYER_IS_DEAD(local_player) ||
			dynamic_world->tick_count - local_player->ticks_at_last_successful_save < CLOSE_WITHOUT_WARNING_DELAY)
		{
			dialog_ok(d);
			set_game_state(_close_game);
		}
		else
		{
			show_quit_without_saving([=]() {
				dialog_ok(d);
				set_game_state(_close_game);
			});
		}
	};
	
	placer->add(new w_spacer{static_cast<uint16_t>(get_theme_space(BUTTON_WIDGET, BUTTON_HEIGHT)/2)}, true);

	w_button* quit_button = new w_button("EXIT GAME", quit_callback, d.get());
	placer->dual_add(quit_button, *d);
	
	const auto desktop_callback = [](void* d)
	{
		dialog_ok(d);
		set_game_state(_quit_game);
	};
	
	w_button* desktop_button = new w_button("QUIT TO DESKTOP", desktop_callback, d.get());
	placer->dual_add(desktop_button, *d);
	
	d->set_widget_placer(placer);
	ingame_dialog_push(std::move(d));
}
#endif

void draw_menu_button_for_command(
	short index)
{
	short rectangle_index= index-1+START_OF_MENU_INTERFACE_RECTS;

	assert(get_game_state()==_display_main_menu);
	
	/* Draw it initially depressed.. */
	draw_button(rectangle_index, true);
	draw_intro_screen();
	sleep_for_machine_ticks(MACHINE_TICKS_PER_SECOND / 12);
	draw_button(rectangle_index, false);
	draw_intro_screen();
}

void update_interface_display(
	void)
{
	struct screen_data *data;

	data= get_screen_data(game_state.state);
	
	/* Use this to avoid the fade.. */
	draw_full_screen_pict_resource_from_images(data->screen_base+game_state.current_screen);

	if (game_state.state == _display_main_menu)
	{
		if (game_state.highlighted_main_menu_item >= 0)
		{
			draw_button(game_state.highlighted_main_menu_item + START_OF_MENU_INTERFACE_RECTS - 1, true);
		}
		draw_powered_by_aleph_one(game_state.highlighted_main_menu_item == iAbout);
	}

	draw_intro_screen();
}

extern bool first_frame_rendered;
float last_heartbeat_fraction = -1.f;
bool is_network_pregame = false;

#ifdef A1_N64
// a button or the stick, on any controller
bool n64_pads_touched()
{
	for (int i = 0; i < 4; i++)
	{
		uint32_t b; int x, y;
		if (sdl_n64_pad_state(i, &b, &x, &y) && (b || abs(x) > 30 || abs(y) > 30)) return true;
	}
	return false;
}
// The main menu left alone until its song has played through (Marathon 2's is 94
// seconds; the user's wish): a match between computer players
// (src/menu_n64.cpp), until something's pressed or a minute is over (shell.cpp)
static void n64_demo_when_idle(uint64_t time)
{
	const uint64_t wait = 95 * MACHINE_TICKS_PER_SECOND;
	static uint64_t since, last;
	if (time - last > MACHINE_TICKS_PER_SECOND || n64_pads_touched()) since = time;	// (a gap: just come to the menu, from a game or one of its own screens)
	last = time;
	if (time - since < wait || !n64_demo_setup(&n64_vs)) return;
	debugf("demo: level %d, %d shown\n", n64_vs.level, n64_vs.humans);
	n64_versus_pending = true;
	n64_demo = 1;
	begin_game(_single_player, false);
	n64_versus_pending = false;
	n64_vs.demo = 0;	// (Survival's setup keeps what it doesn't set)
	if (get_game_state() != _game_in_progress) n64_versus_active = n64_demo = 0;	// it didn't start
	since = last = machine_tick_count();	// (whatever came of it, the whole wait again: never one try after another)
}
#endif

bool idle_game_state(uint64_t time)
{
	auto machine_ticks_elapsed = time - game_state.last_ticks_on_idle;
#ifdef A1_N64
	if (game_state.state == _display_main_menu && interface_fade_finished())
	{	// the main menu's background turns (src/menu_n64.cpp): a frame each time the screen's ready for one
		extern bool n64_menu_spin_live();
#define n64_menu_spin_showing n64_menu_spin_live
		extern void n64_menu_spin_frame(int highlight);
		extern int n64_main_menu_highlight();
		static uint64_t last_spin;
		if (n64_menu_spin_showing() && time - last_spin >= 12) { last_spin = time; n64_menu_spin_frame(n64_main_menu_highlight()); }
#undef n64_menu_spin_showing
		n64_demo_when_idle(time);
	}
	n64_credits_open_now();
	if (game_state.state == _display_credits)
	{	// the N64's credits scroll up the screen (src/menu_n64.cpp), from the start of
		// the fade-in; after it, drawn by the RDP a frame at a time. The stick speeds them up or runs them back. Once they've gone,
		// back to the main menu (a button press still leaves early)
		extern bool n64_menu_handles(int pict);
		extern bool n64_menu_credits_tick(SDL_Surface *dst, int dt_ms, int stick_y, bool fading);
		static uint64_t last_scroll;
		const bool fading = !interface_fade_finished();	// the fade draws the screen: they scroll in its buffer
		if (n64_menu_handles(CREDIT_SCREEN_BASE) && time - last_scroll >= 15)	// (each frame waits for the screen)
		{
			const int dt = (int) std::min<uint64_t>(time - last_scroll, 100);
			last_scroll = time;
			uint32_t buttons; int sx = 0, sy = 0;
			sdl_n64_pad_state(0, &buttons, &sx, &sy);
			_set_port_to_intro();
			const bool more = n64_menu_credits_tick(draw_surface, dt, sy, fading);	// else drawn straight to the screen
			_restore_port();
			if (!more) game_state.phase = 0;	// next screen: none, so the main menu
		}
	}
#endif

	if(machine_ticks_elapsed || game_state.phase==0)
	{
		if(game_state.phase != INDEFINATE_TIME_DELAY)
		{
			game_state.phase-= machine_ticks_elapsed;
		}
		
		/* Note that we still go through this if we have an indefinate phase.. */
		if(game_state.phase<=0)
		{
			switch(get_game_state())
			{
				case _display_quit_screens:
				case _display_intro_screens:
				case _display_prologue:
				case _display_epilogue:
				case _display_credits:
#ifdef A1_N64
					// the credits are drawn straight to the screen after their fade-in
					// (src/menu_n64.cpp), so the menu buffer still holds them as they were
					// then (the top of the list, near the bottom); the fade out to the
					// main menu starts from that buffer: bring it up to date first
					// (the credits only: the intro screens and others share this case)
					extern bool n64_menu_spin_showing_any();
					if (get_game_state() == _display_credits && n64_menu_handles(CREDIT_SCREEN_BASE) && !n64_menu_spin_showing_any()) {	// (turning: a cut to the menu, no fade)
						_set_port_to_intro();
						n64_menu_draw(CREDIT_SCREEN_BASE, draw_surface, -1);
						_restore_port();
					}
#endif
					next_game_screen();
					break;

				case _display_intro_screens_for_demo:
				case _display_main_menu:
					/* Start the demo.. */
					if(!environment_preferences->auto_play_demos ||
					   !begin_game(_demo, false))
					{
						/* This means that there was not a valid demo to play */
						game_state.phase= TICKS_UNTIL_DEMO_STARTS;
					}
					break;

				case _close_game:
					display_main_menu();
					break;

				case _switch_demo:
					/* This is deferred to the idle task because it */
					/*  occurs at interrupt time.. */
					switch(game_state.user)
					{
						case _replay:
							finish_game(true);
							break;
							
						case _demo:
							finish_game(false);
							display_introduction_screen_for_demo();
							break;
							
						default: 
							assert(false);
							break;
					}
					break;
				
				case _display_chapter_heading:
					dprintf("Chapter heading...");
					break;

				case _quit_game:
					/* About to quit, but can still hit this through order of ops.. */
					break;

				case _revert_game:
					/* Reverting while in the update loop sounds sketchy.. */
					if(revert_game())
					{
						game_state.state= _game_in_progress;
						game_state.phase = 15 * MACHINE_TICKS_PER_SECOND;
						game_state.last_ticks_on_idle= machine_tick_count();
						SoundManager::instance()->UpdateListener();
						update_interface(NONE);
					} else {
#ifdef A1_N64
						{	// (as when a level won't load: the error screen, with the memory report, not a silent trip to the menu)
							short type = 0, err = error_pending() ? get_game_error(&type) : 0;
							static char msg[128];
							snprintf(msg, sizeof msg, "Couldn't go back after dying (error type %d, code %d%s).",
								type, err, (type == systemError && err == ENOMEM) ? ": out of memory" : "");
							sdl_n64_fatal(msg);
						}
#endif
						/* Give them the error... */
						display_loading_map_error();
						
						/* And finish their current game.. */
						finish_game(true);
					}
					break;
					
				case _begin_display_of_epilogue:
					display_epilogue();
					break;

				case _game_in_progress:
					game_state.phase = 15 * MACHINE_TICKS_PER_SECOND;
					//game_state.last_ticks_on_idle= machine_tick_count();
					break;

				case _change_level:
				case _displaying_network_game_dialogs:
					break;
					
				default:
					assert(false);
					break;
			}
		}
		game_state.last_ticks_on_idle= machine_tick_count();
	}

	/* if we’re not paused and there’s something to draw (i.e., anything different from
		last time), render a frame */
	if(game_state.state==_game_in_progress)
	{
		// ZZZ change: update_world() whether or not get_keyboard_controller_status() is true
		// This way we won't fill up queues and stall netgames if one player switches out for a bit.
		N64_MARK('W');
		std::pair<bool, int16> theUpdateResult= update_world();
		N64_MARK('w');
		short ticks_elapsed= theUpdateResult.second;
		bool redraw = false;

		if (get_keyboard_controller_status())
		{
			// ZZZ: I don't know for sure that render_screen works best with the number of _real_
			// ticks elapsed rather than the number of (potentially predictive) ticks elapsed.
			// This is a guess.
			auto heartbeat_fraction = get_heartbeat_fraction();
			if (theUpdateResult.first || (last_heartbeat_fraction != -1 && last_heartbeat_fraction != heartbeat_fraction)) {
				last_heartbeat_fraction = heartbeat_fraction;
				N64_MARK('V');
				render_screen(ticks_elapsed);
				N64_MARK('v');
				first_frame_rendered = ticks_elapsed > 0;
				is_network_pregame = false;
			}
			else
				redraw = game_is_networked && is_network_pregame;
		}
		else
			redraw = !ingame_dialog_active();

		if (redraw)
		{
			static uint64_t last_redraw = 0;
			if (current_player && machine_tick_count() > last_redraw + MACHINE_TICKS_PER_SECOND / 30)
			{
				last_redraw = machine_tick_count();
#ifdef A1_N64
				// paused: nothing in the view changes, so it isn't drawn again;
				// the last frame is shown with the pause menu on top (sdl2-n64)
				// (any player's terminal, not only player 1's: render_screen puts its page behind the pause menu)
				// (debug menu: one more draw while paused, to compare ways of drawing the same frame)
				if (sdl_n64_paused && n64_redraw_once && !sdl_n64_terminal_open && !player_in_terminal_mode(current_player_index))
				{
					n64_redraw_once = 0;
					n64_hud_on_pic = 0;	// (a clean picture: it needs its HUD again)
					render_screen(0);
				}
				else
				if (sdl_n64_paused && !sdl_n64_terminal_open && !player_in_terminal_mode(current_player_index))
				{
					extern void n64_rdp_sync();
					n64_rdp_sync();	// (the last frame finished)
					MainScreenUpdateRect(0, 0, 0, 0);
				}
				else
#endif
				render_screen(ticks_elapsed);
				if (ticks_elapsed) is_network_pregame = false;
			}
		}
		
		return theUpdateResult.first;
	} else {
		/* Update the fade ins, etc.. */
		update_interface_fades();
		return false;
	}
}

void set_game_focus_lost()
{
	switch (game_state.state)
	{
		case _display_main_menu:
		case _display_intro_screens_for_demo:
			game_state.phase = INDEFINATE_TIME_DELAY;
			break;
	}
}

void set_game_focus_gained()
{
	switch (game_state.state)
	{
		case _display_main_menu:
			game_state.phase = TICKS_UNTIL_DEMO_STARTS;
			break;
		case _display_intro_screens_for_demo:
			game_state.phase = DEMO_INTRO_SCREEN_DURATION;
			break;
	}
}

extern SDL_Surface *draw_surface;	// from screen_drawing.cpp
//void draw_intro_screen(void);		// from screen.cpp

static SDL_Surface *powered_by_alephone_surface[] = {nullptr, nullptr};
#ifndef A1_N64	// the N64 doesn't show it (draw_powered_by_aleph_one), so the images stay out of the ROM
#include "powered_by_alephone.h"
#include "powered_by_alephone_h.h"
#endif

extern void set_about_alephone_rect(int width, int height);

static void draw_powered_by_aleph_one(bool pressed)
{
#ifdef A1_N64
	(void) pressed;	// not on the N64's menu: Aleph One is credited in the credits (src/menu_n64.cpp)
#else
	if (!powered_by_alephone_surface[0])
	{
		SDL_RWops *rw = SDL_RWFromConstMem(powered_by_alephone_bmp, sizeof(powered_by_alephone_bmp));
		powered_by_alephone_surface[0] = SDL_LoadBMP_RW(rw, 0);
		SDL_RWclose(rw);
		if (!powered_by_alephone_surface[0]) return;	// e.g. no BMP loader (N64)

		set_about_alephone_rect(powered_by_alephone_surface[0]->w, powered_by_alephone_surface[0]->h);

		rw = SDL_RWFromConstMem(powered_by_alephone_h_bmp, sizeof(powered_by_alephone_h_bmp));
		powered_by_alephone_surface[1] = SDL_LoadBMP_RW(rw, 0);
		SDL_RWclose(rw);
	}

	auto i = pressed ? 1 : 0;
	if (!powered_by_alephone_surface[i]) return;

	SDL_Rect rect;
	rect.x = 640 - powered_by_alephone_surface[i]->w;
	rect.y = 480 - powered_by_alephone_surface[i]->h;
	rect.w = powered_by_alephone_surface[i]->w;
	rect.h = powered_by_alephone_surface[i]->h;

	_set_port_to_intro();
	SDL_BlitSurface(powered_by_alephone_surface[i], NULL, draw_surface, &rect);
	_restore_port();
#endif
}

void display_main_menu(
	void)
{
#ifdef A1_N64
	const bool n64_from_credits = game_state.state == _display_credits;	// (back from the credits: CREDITS stays lit)
#endif
	game_state.state= _display_main_menu;
	game_state.current_screen= 0;
	game_state.phase= TICKS_UNTIL_DEMO_STARTS;
	game_state.last_ticks_on_idle= machine_tick_count();
	game_state.user= _single_player;
	game_state.flags= 0;
#ifdef A1_N64	// controller-only: start with "Begin New Game" highlighted so A starts a game
	game_state.highlighted_main_menu_item= n64_from_credits ? iCredits : iNewGame;
#else
	game_state.highlighted_main_menu_item= -1;
#endif
	
	Plugins::instance()->set_mode(Plugins::kMode_Menu);
	change_screen_mode(_screentype_menu);
	N64_MARK('M');
	display_screen(MAIN_MENU_BASE);
	N64_MARK('m');
#ifdef A1_N64
	// the menu isn't redrawn periodically on the N64 (shell.cpp): draw the
	// highlighted button into the picture now, so the fade-in shows it
	if (game_state.highlighted_main_menu_item >= 0)
		draw_button(game_state.highlighted_main_menu_item + START_OF_MENU_INTERFACE_RECTS - 1, true);
#endif
	
	/* Start up the song! */
	if(!Music::instance()->Playing() && game_state.main_menu_display_count==0)
	{
		Music::instance()->RestartIntroMusic();
	}

	draw_powered_by_aleph_one(false);
#ifdef A1_N64
	sdl_n64_exit_done();
#endif

	game_state.main_menu_display_count++;
}


// Kludge for Carbon/Classic -- when exiting a main-menu dialog box, redisplay 
#ifdef A1_N64
extern "C" void sdl_n64_preferences(void);	// sdl2-n64
extern "C" void sdl_n64_cheats_menu(void);
#endif
static void ForceRepaintMenuDisplay()
{
}


void do_menu_item_command(
	short menu_id,
	short menu_item,
	bool cheat)
{
	switch(menu_id)
	{
            
		case mGame:
			switch(menu_item)
			{
				case iPause:
					switch(game_state.user)
					{
						case _single_player:
						case _replay:
							if (get_keyboard_controller_status())
							{
								pause_game();
							}
							else
							{	
								resume_game();
							}
							break;
						
						case _demo:
							finish_game(true);
							break;
							
						case _network_player:
							break;
							
						default:
							assert(false);
							break;
					}
					break;

				case iSave:
					switch(game_state.user)
					{
						case _single_player:
#if 0
							save_game();
							validate_world_window();
#endif
							break;
						
						case _demo:
						case _replay:
							finish_game(true);
							break;
							
						case _network_player:
							break;
							
						default:
							assert(false);
							break;
					}
					break;
					
				case iRevert:
					/* Not implemented.. */
					break;
					
				case iCloseGame:
				case iQuitGame:
					{
						bool really_wants_to_quit= false;
					
						switch(game_state.user)
						{
							case _single_player:
								if(PLAYER_IS_DEAD(local_player) || 
								   dynamic_world->tick_count-local_player->ticks_at_last_successful_save<CLOSE_WITHOUT_WARNING_DELAY || shell_options.output.size())
								{
									really_wants_to_quit= true;
								} else {
									show_quit_without_saving([]() { set_game_state(_close_game); });
								}
								break;
							
							case _demo:
							case _replay:
							case _network_player:
								really_wants_to_quit= true;
								break;
								
							default:
								assert(false);
								break;
						}
	
						if(really_wants_to_quit)
						{
							// Rhys Hill fix for crash when quitting OpenGL
// 							if (!OGL_IsActive())
//								render_screen(0); /* Get rid of hole.. */
							set_game_state(_close_game);
						}
					}
					break;
					
				case iGameMenu:
					switch (game_state.user)
					{
					case _single_player:
					case _network_player:
						show_ingame_menu();
						break;
					case _demo:
					case _replay:
						set_game_state(_close_game);
						break;
					default:
						assert(false);
						break;
					}
					break;
				default:
					assert(false);
					break;
			}
			break;
			
		case mInterface:
			switch(menu_item)
			{
				case iNewGame:
#ifdef A1_N64
					{	// which one, once New Game + is earned, alone or with others, and how hard, on a screen of its own
						const int which = sdl_n64_new_game_menu();
						if (which < 0)
						{
							draw_intro_screen();	// the menu again
							game_state.phase= TICKS_UNTIL_DEMO_STARTS;
							game_state.last_ticks_on_idle= machine_tick_count();
							break;
						}
						paint_window_black();	// (it has faded to black: the main menu doesn't flash back)
						n64_new_game_plus_pending = which == 1;
					}
#endif
					begin_game(_single_player, cheat);
#ifdef A1_N64
					n64_new_game_plus_pending = false;
#endif
					ForceRepaintMenuDisplay();
					break;
				case iPlaySingletonLevel:
					begin_game(_single_player,2);
					break;

				case iJoinGame:
#ifndef A1_N64
					handle_network_game(false);
					break;
#endif
				case iGatherGame:
#ifdef A1_N64
					// Versus: the lobby (players join, game type, map, limits), then the match;
					// Survival (the N64's iJoinGame item): the same lobby, set to Survival's maps
					n64_lobby_survival = menu_item == iJoinGame;
					if (n64_versus_lobby(&n64_vs))
					{
						if (!n64_lobby_survival) paint_window_black();	// (the lobby has faded to black: no menu flashes back. Survival has no lobby: the menu is still up, and fades out as for a new game)
						n64_versus_pending = true;
						begin_game(_single_player, false);
						n64_versus_pending = false;
						if (get_game_state() != _game_in_progress) n64_versus_active = false;	// it didn't start
					}
					else
					{	// backed out: the menu straight back (no fade), still on VERSUS / SURVIVAL
						n64_unlocks_save();	// (a name changed with R there: else only kept once a match had been played)
						game_state.phase= TICKS_UNTIL_DEMO_STARTS;
						game_state.last_ticks_on_idle= machine_tick_count();
						update_interface_display();	// (the lobby drew over the menu)
					}
#else
					handle_network_game(true);
#endif
					break;
					
				case iLoadGame:
					handle_load_game();
					break;
		
#ifdef A1_N64
				case iCheats:
					sdl_n64_cheats_menu();
					draw_intro_screen();	// the menu again
					game_state.phase= TICKS_UNTIL_DEMO_STARTS;
					game_state.last_ticks_on_idle= machine_tick_count();
					break;
#else
				case iReplayLastFilm:
#endif
				case iReplaySavedFilm:
					handle_replay(menu_item==iReplayLastFilm);
					break;
					
				case iCredits:
					display_credits();
					break;
					
				case iPreferences:
#ifdef A1_N64
					{	// one option, stereo or mono, on a screen of its own
						sdl_n64_preferences();
						draw_intro_screen();	// the menu again
					}
#else
					do_preferences();
#endif
					game_state.phase= TICKS_UNTIL_DEMO_STARTS;
					game_state.last_ticks_on_idle= machine_tick_count();
					ForceRepaintMenuDisplay();
					break;
					
				case iCenterButton:
					SoundManager::instance()->PlaySound(Sound_Center_Button(), 0, NONE);
					break;
					
				case iSaveLastFilm:
					handle_save_film();
					break;
		
				case iQuit:
					display_quit_screens();
					break;
				case iAbout:
					display_about_dialog();
					game_state.phase= TICKS_UNTIL_DEMO_STARTS;
					game_state.last_ticks_on_idle= machine_tick_count();
					break;
		
				default:
					assert(false);
					break;
			}
			break;

		default:
			assert(false);
			break;
	}
}

void portable_process_screen_click(
	short x,
	short y,
	bool cheatkeys_down)
{
	switch(get_game_state())
	{
		case _game_in_progress:
		case _begin_display_of_epilogue:
		case _change_level:
		case _displaying_network_game_dialogs:
		case _quit_game:
		case _close_game:
		case _switch_demo:
		case _revert_game:
			break;

		case _display_intro_screens_for_demo:
			/* Get out of user mode. */
			display_main_menu();
			break;

		case _display_quit_screens:
		case _display_intro_screens:
		case _display_chapter_heading:
		case _display_prologue:
		case _display_epilogue:
		case _display_credits:
			/* Force the state change next time through.. */
			force_game_state_change();
			break;

		case _display_main_menu:
			handle_interface_menu_screen_click(x, y, cheatkeys_down);
			break;
		
		default:
			assert(false);
			break;
	}
}

#ifdef A1_N64	// the N64's menu (src/menu_n64.cpp): New Game, Continue, Versus, Survival, Options, Cheats, Credits
std::array<int, iAbout> menu_item_order = {
	iNewGame,
	iLoadGame,
	iGatherGame,
	iJoinGame,	// (Survival)
	iPreferences,
	iCheats,
	iCredits,
	-1, -1, -1, -1, -1,
};
int n64_main_menu_highlight()	// images.cpp: which item the menu shows lit
{
	return game_state.state == _display_main_menu ? game_state.highlighted_main_menu_item : -1;
}
#else
std::array<int, iAbout> menu_item_order = {
	iNewGame,
	iLoadGame,
	iGatherGame,
	iJoinGame,
	iReplaySavedFilm,
	iReplayLastFilm,
	iSaveLastFilm,
	iPreferences,
	iQuit,
	iCredits,
	iAbout,
	-1,
	-1
};
#endif

#ifdef A1_N64
// menu sounds (also the versus lobby's, src/menu_n64.cpp): Marathon's
// terminal sounds, a page for moving, the logon for choosing
void n64_menu_sound(short sound) { SoundManager::instance()->PlaySound(sound, NULL, NONE); }
// D-pad left 7 times during the boot screens or in the main menu, with no other button between:
// all the Cheats and New Game + are unlocked. (shell.cpp, at each button: true, it's been dealt
// with, so it doesn't skip the screen as other buttons do, or move the menu's choice)
extern "C" int n64_cheats_unlocked;	// sdl2-n64
extern "C" void n64_level_finished(int level, int seconds);
bool n64_level_picked;	// the pause menu's level select, not a level finished (shell.cpp)
bool n64_in_boot_screens() { return game_state.state == _display_intro_screens; }
bool n64_boot_code_press(bool left)
{
	static int presses;
	if (!left || (!n64_in_boot_screens() && game_state.state != _display_main_menu)) { presses = 0; return false; }
	if (++presses >= 7 && !n64_cheats_unlocked) { n64_cheats_unlocked = 1; n64_menu_sound(_snd_switch_on); }
	return true;
}
#endif
void process_main_menu_highlight_advance(bool reverse)
{
	if (get_game_state() != _display_main_menu)
		return;
	
	int old_button = game_state.highlighted_main_menu_item;

	const auto last_index = []() {
		return std::distance(std::find_if(menu_item_order.rbegin(),
										  menu_item_order.rend(),
										  [](int i) { return i != -1; }),
							 menu_item_order.rend()) - 1;
	};

	if (game_state.highlighted_main_menu_item == -1)
	{
		if (reverse)
		{
			game_state.highlighted_main_menu_item = menu_item_order[0];
		}
		else
		{
			game_state.highlighted_main_menu_item = menu_item_order[last_index()];
		}
	}

	do
	{
		auto index = -1;
		for (auto i = 0; i < menu_item_order.size(); ++i)
		{
			if (menu_item_order[i] == game_state.highlighted_main_menu_item)
			{
				index = i;
				break;
			}
		}

		if (reverse)
		{
			--index;
			if (index < 0)
			{
				index = last_index();
			}
		}
		else
		{
			++index;
			if (menu_item_order[index] == -1)
			{
				index = 0;
			}
		}
			
		game_state.highlighted_main_menu_item = menu_item_order[index];
	}
	while (!enabled_item(game_state.highlighted_main_menu_item));
	
	if (old_button != -1)
		draw_button(old_button + START_OF_MENU_INTERFACE_RECTS - 1, false);
	draw_button(game_state.highlighted_main_menu_item + START_OF_MENU_INTERFACE_RECTS - 1, true);
#ifdef A1_N64
	if (game_state.highlighted_main_menu_item != old_button) n64_menu_sound(_snd_computer_interface_page);
	draw_intro_screen();	// the menu isn't redrawn periodically on the N64 (shell.cpp): show it now
#endif
}

void process_main_menu_highlight_select(bool cheatkeys_down)
{
	if (get_game_state() != _display_main_menu)
		return;
	if (game_state.highlighted_main_menu_item == -1)
		return;
	if (!enabled_item(game_state.highlighted_main_menu_item))
		return;
#ifdef A1_N64
	n64_menu_sound(_snd_computer_interface_logon);
#endif
	do_menu_item_command(mInterface, game_state.highlighted_main_menu_item, cheatkeys_down);
	
}

#ifdef A1_N64
extern "C" int sdl_n64_save_exists(void);	// src/save_n64.c: is there a saved game in FlashRAM
#endif
#ifdef A1_N64
extern "C" int n64_low_ram;	// sdl2-n64: no Expansion Pak
#include <errno.h>
extern "C" void sdl_n64_fatal(const char *message);
#endif
#ifdef A1_N64
bool n64_survival_there();	// src/menu_n64.cpp
#endif
bool enabled_item(
	short item)
{
	bool enabled= true;

#ifdef A1_N64
	// the N64's menu has five items (src/menu_n64.cpp); Multiplayer is two-player co-op
	switch(item)
	{
		case iLoadGame:	// Continue: only with a saved game (it's shown greyed out without one, and skipped)
			return sdl_n64_save_exists() != 0;
		case iGatherGame:	// Versus: with 4 MB too (its sprites stream, the players' too)
			return true;
		case iJoinGame:	// (Survival: with its maps in the ROM)
			return n64_survival_there();	// (4 MB too: only its own map's size set aside, fewer paths: game_wad.cpp, dynamic_limits.cpp)
		case iCheats:	// (always: it shows which are locked)
		case iNewGame:
		case iPreferences:
		case iCredits:
			return true;
		default:
			return false;
	}
#endif

	switch(item)
	{
		case iNewGame:
		case iLoadGame:
		case iPlaySingletonLevel:
		case iPreferences:
		case iReplaySavedFilm:
		case iCredits:
		case iQuit:
		case iAbout:
		case iCenterButton:
			break;
			
		case iReplayLastFilm:
		case iSaveLastFilm:
			enabled= has_recording_file();
			break;

		case iGatherGame:
		case iJoinGame:
			enabled= networking_available();
			break;
			
		default:
			assert(false);
			break;
	}
	
	return enabled;
}

void paint_window_black(
	void)
{
#ifdef A1_N64
	extern void n64_menu_title_gone();	// src/menu_n64.cpp
	n64_menu_title_gone();	// (faded out: else the title came back, bright, when the colours did)
#endif
	_set_port_to_screen_window();
	clear_screen(true);
	_restore_port();
	
#ifdef A1_N64
	// the menus' 640x480 picture buffer (600 KB) is given to the level during
	// play: if it's gone there's nothing to blank, and recreating it mid-game
	// (restarting a level after dying) ran out of memory
	extern SDL_Surface *Intro_Buffer;	// screen.cpp
	if (!Intro_Buffer) return;
#endif
	_set_port_to_intro();
	SDL_FillRect(draw_surface, NULL, SDL_MapRGB(draw_surface->format, 0, 0, 0));
	_restore_port();
}

static LoadedResource SoundRsrc;

/* --------------------- static code */

#ifdef A1_N64
extern "C" int sdl_n64_start_held(void);	// sdl2-n64: Start button on controller 1 is down
#endif

static void display_introduction(
	void)
{
	struct screen_data *screen_data= get_screen_data(_display_intro_screens);
#ifdef A1_N64
	{	// decode the menu and intro pictures now, before the music starts:
		// the menu's highlighted-button picture first (drawn every time the
		// highlight moves), then the menu, then the intro screens
		extern void n64_preload_pictures(const int *ids, int n, int keep_free_kb);
		const int ids[] = { MAIN_MENU_BASE + 1, MAIN_MENU_BASE, INTRO_SCREEN_BASE, INTRO_SCREEN_BASE + 1, INTRO_SCREEN_BASE + 2 };
		n64_preload_pictures(ids, (int) (sizeof ids / sizeof ids[0]), 1024);
	}
	if (sdl_n64_start_held()) {	// hold Start at boot: straight to the main menu
		display_main_menu();
		return;
	}
#endif

	paint_window_black();
	game_state.state= _display_intro_screens;
	game_state.current_screen= 0;
	if (screen_data->screen_count)
	{
		if (game_state.state==_display_intro_screens && game_state.current_screen==INTRO_SCREEN_TO_START_SONG_ON)
		{
			Music::instance()->RestartIntroMusic();
		}

		game_state.phase= screen_data->duration;
#ifdef A1_N64
		if (INTRO_SCREEN_TO_START_SONG_ON == 1) game_state.phase = N64_SPLASH_DURATION;	// the Bungie splash
#endif
		game_state.last_ticks_on_idle= machine_tick_count();
		display_screen(screen_data->screen_base);

		if (introduction_sound) {
			introduction_sound->AskStop();
			introduction_sound.reset();
		}
		SoundRsrc.Unload();
		if (get_sound_resource_from_images(screen_data->screen_base, SoundRsrc))
		{
			SoundParameters parameters;
			introduction_sound = SoundManager::instance()->PlaySound(SoundRsrc, parameters);
		}
	}
	else
	{
		display_main_menu();
	}
}

static void display_introduction_screen_for_demo(	
	void)
{
	struct screen_data *screen_data= get_screen_data(_display_intro_screens_for_demo);

	game_state.state= _display_intro_screens_for_demo;
	game_state.current_screen= 0;
	if(screen_data->screen_count)
	{
		game_state.phase= screen_data->duration;
		game_state.last_ticks_on_idle= machine_tick_count();
		display_screen(screen_data->screen_base);
	} else {
		display_main_menu();
	}
}

#ifdef A1_N64
static void n64_game_gone(bool to_menu);	// (below)
#endif
static void display_epilogue(
	void)
{
#ifdef A1_N64
	// The ending's pictures need more memory in one piece than a game leaves
	// unless all of it goes, as when going back to the menu. (Draw test OLD
	// EXIT: boot again first. The note carries which pictures: the level's
	// script set them, a fresh boot wouldn't know.)
	if (!n64_epilogue_fresh && !n64_old_exit) n64_game_gone(false);
	else if (!n64_epilogue_fresh && EndScreenIndex >= 0 && EndScreenIndex < 4096 && NumEndScreens >= 0 && NumEndScreens < 4096)
		sdl_n64_reboot(3 | ((int) EndScreenIndex << 8) | ((int) NumEndScreens << 20));
	n64_epilogue_fresh = false;
	sdl_n64_exit_done();	// (the time to get here; not the time spent reading the ending)
#endif
	LoadEpilogueMusic();
#ifdef A1_N64
	extern std::string EndScreenMusic;	// XML_LevelScript.cpp
	n64_ending_song = !EndScreenMusic.empty();
#endif
	Music::instance()->RestartIntroMusic();
	
	{
		auto ticks= machine_tick_count();
		
		do
		{
			Music::instance()->Idle();
		}
		while (machine_tick_count()-ticks<10);
	}

	game_state.state= _display_epilogue;
	game_state.phase= 0;
	game_state.current_screen= 0;
	game_state.last_ticks_on_idle= machine_tick_count();
	
	hide_cursor();
	// Setting of the end-screen parameters has been moved to XML_LevelScript.cpp
	int end_offset = EndScreenIndex;
	int end_count = NumEndScreens;
	if (shapes_file_is_m1()) // should check map, but this is easier
	{
		// ignore M2 defaults set in LoadLevelScripts()
		end_offset = 100;
		end_count = 2;
	}
	for (int i=0; i<end_count; i++)
		try_and_display_chapter_screen(end_offset+i, true, true);
	show_cursor();
}

class w_authors_list : public w_string_list
{
public:
	w_authors_list(const vector<string>& items, dialog* d) :
		w_string_list(items, d, 0) {}

	void item_selected(void) { }
};

#ifdef HAVE_STEAM

static item_upload_data steam_workshop_prepare_upload(steam_workshop_uploader_ui_data& data)
{
	item_upload_data workshop_item;

	if (steam_game_info.support_workshop_item_scenario && !data.is_scenarios_compatible)
	{
		const auto scenario_name = Scenario::instance()->GetName();

		if (scenario_name.empty())
		{
			throw std::runtime_error("The scenario for this item couldn't be deduced");
		}

		workshop_item.required_scenario = scenario_name;
	}

	workshop_item.id = data.item_id;
	workshop_item.item_type = static_cast<ItemType>(data.item_type);
	workshop_item.content_type = static_cast<ContentType>(data.content_type);
	workshop_item.directory_path = data.directory_path.GetPath();
	workshop_item.thumbnail_path = data.thumbnail_path.GetPath();
	return workshop_item;
}

static const STEAMSHIM_Event* steam_workshop_upload_result()
{
	const STEAMSHIM_Event* result = nullptr;
	bool end_of_upload = false;
	int progress_value = 0, upload_status = 0;

	std::unordered_map<int, int> upload_messages =
	{
		{STEAM_EItemUpdateStatus::k_EItemUpdateStatusPreparingConfig, _uploading_steam_workshop_prepare},
		{STEAM_EItemUpdateStatus::k_EItemUpdateStatusPreparingContent, _uploading_steam_workshop_prepare},
		{STEAM_EItemUpdateStatus::k_EItemUpdateStatusUploadingContent, _uploading_steam_workshop_upload},
		{STEAM_EItemUpdateStatus::k_EItemUpdateStatusUploadingPreviewFile, _uploading_steam_workshop_upload},
		{STEAM_EItemUpdateStatus::k_EItemUpdateStatusCommittingChanges, _uploading_steam_workshop_upload}
	};

	open_progress_dialog(_uploading_steam_workshop_default, true);

	while (STEAMSHIM_alive() && !end_of_upload)
	{
		progress_dialog_event();

		result = STEAMSHIM_pump();

		if (result)
		{
			switch (result->type)
			{
			case SHIMEVENT_WORKSHOP_UPLOAD_PROGRESS:
				if (upload_status != result->okay)
				{
					upload_status = result->okay;
					auto message_id = upload_messages.find(upload_status);
					set_progress_dialog_message(message_id != upload_messages.end() ? message_id->second : _uploading_steam_workshop_default);
				}
				progress_value = result->ivalue;
				break;
			case SHIMEVENT_WORKSHOP_UPLOAD_RESULT:
				progress_value = 100;
				end_of_upload = true;
				break;
			default:
				break;
			}
		}

		draw_progress_bar(progress_value, 100);
	}

	close_progress_dialog();
	return result;
}

static void steam_workshop_upload_item_callback(void* arg)
{
	auto params = reinterpret_cast<std::pair<steam_workshop_uploader_ui_data*, dialog*>*>(arg);
	auto item = params->first;
	auto dialog = params->second;

	if (!item->item_id && (!item->directory_path.IsDir() || !item->directory_path.Exists()))
	{
		alert_user("The item directory is not valid.");
		return;
	}

	item_upload_data steam_upload_data;

	try
	{
		steam_upload_data = steam_workshop_prepare_upload(*item);
	}
	catch (std::exception& ex)
	{
		alert_user(ex.what());
		return;
	}

	STEAMSHIM_uploadWorkshopItem(steam_upload_data);
	auto result = steam_workshop_upload_result();

	if (result && result->type == SHIMEVENT_WORKSHOP_UPLOAD_RESULT)
	{
		if (result->okay)
		{
			std::string message = "Your item was correctly uploaded on Steam.";
			message += result->needs_to_accept_workshop_agreement ? " However, your item will remain hidden until you accept the Steam workshop legal agreement." : "";
			alert_user(message.c_str(), infoNoError);
			dialog->quit(0);
		}
		else
		{
			std::string error_code = std::to_string(result->ivalue);
			std::string message = "Your item couldn't be uploaded on Steam. Steam error code was: " + error_code;
			alert_user(message.c_str());
		}
	}
	else
		alert_user("Something went wrong while uploading to Steam. Restart the game and try again.");
}

static item_owned_query_result steam_get_owned_items(const std::string& scenario_name)
{
	open_progress_dialog(_loading);

	STEAMSHIM_queryWorkshopItemOwned(scenario_name);

	const STEAMSHIM_Event* result = nullptr;
	while (STEAMSHIM_alive())
	{
		progress_dialog_event();

		result = STEAMSHIM_pump();

		if (result && result->type == SHIMEVENT_WORKSHOP_QUERY_ITEM_OWNED_RESULT)
		{
			break;
		}
	}

	close_progress_dialog();
	return result ? result->items_owned : item_owned_query_result { 0 };
}

static void display_steam_workshop_uploader_dialog(void* arg)
{
	force_system_colors(false);

	const auto scenario_name = Scenario::instance()->GetName();

	auto item_list = steam_get_owned_items(scenario_name);
	std::vector<std::string> item_labels;

	item_owned_query_result::item new_item;
	new_item.id = 0;
	new_item.title = "New Item";
	new_item.item_type = ItemType::Plugin;
	new_item.content_type = ContentType::Graphics;
	new_item.is_scenarios_compatible = true;
	item_list.items.insert(item_list.items.begin(), new_item);

	if (item_list.result_code != 1)
	{
		std::string error_code = std::to_string(item_list.result_code);
		std::string message = "Your workshop items couldn't be retrieved from Steam. Steam error code was: " + error_code;
		alert_user(message.c_str());
	}

	for (const auto& item : item_list.items)
	{
		auto label = item.title.size() > 28 ? item.title.substr(0, 25) + "..." : item.title;
		item_labels.push_back(label);
	}

	steam_workshop_uploader_ui_data ui_data;
	ui_data.item_type = static_cast<int>(new_item.item_type);
	ui_data.content_type = static_cast<int>(new_item.content_type);
	ui_data.is_scenarios_compatible = new_item.is_scenarios_compatible;
	ui_data.item_id = new_item.id;

	dialog d;

	auto placer = new vertical_placer;

	placer->dual_add(new w_title("STEAM WORKSHOP UPLOADER"), d);
	placer->add(new w_spacer, true);

	auto table = new table_placer(2, get_theme_space(ITEM_WIDGET), true);
	table->col_flags(0, placeable::kAlignRight);

	auto items_popup = new w_select_popup();
	items_popup->set_labels(item_labels);
	items_popup->set_selection(0);
	table->dual_add(items_popup->label("Upload For"), d);
	table->dual_add(items_popup, d);

	auto get_content_types_tags = [&](ItemType item_type) -> std::vector<std::string>
	{
		static const std::vector<std::string> content_types_tags[] = {
			{ },
			{ "Graphics", "HUD", "Music", "Script", "Theme" },
			{ "Solo & Net", "Solo Only", "Net Only" }
		};

		switch (item_type)
		{
			case ItemType::Scenario:
				return content_types_tags[0];
			case ItemType::Plugin:
				return content_types_tags[1];
			default:
				return content_types_tags[2];
		}
	};

	std::vector<std::string> item_types = { "Plugin", "Map", "Physics", "Script", "Sounds", "Shapes" };

	if (steam_game_info.support_workshop_item_scenario)
	{
		item_types.insert(item_types.begin(), "Scenario");
	}

	auto item_types_popup = new w_select_popup();
	item_types_popup->set_labels(item_types);
	item_types_popup->set_selection(steam_game_info.support_workshop_item_scenario ? static_cast<int>(new_item.item_type) : static_cast<int>(new_item.item_type) - 1);

	table->dual_add(item_types_popup->label("Item Type"), d);
	table->dual_add(item_types_popup, d);

	auto content_types_popup = new w_select_popup();
	content_types_popup->set_labels(get_content_types_tags(new_item.item_type));
	content_types_popup->set_selection(0);

	table->dual_add(content_types_popup->label("Content Type"), d);
	table->dual_add(content_types_popup, d);

	char label[64];
	snprintf(label, 64, "%s Only", Scenario::instance()->GetName().c_str());
	auto custom_scenarios_label = new w_label(label);
	auto custom_scenarios = new w_toggle(false);
	custom_scenarios->associate_label(custom_scenarios_label);
	custom_scenarios->visible(steam_game_info.support_workshop_item_scenario);
	custom_scenarios_label->visible(steam_game_info.support_workshop_item_scenario);

	table->dual_add(custom_scenarios_label, d);
	table->dual_add(custom_scenarios, d);

	if (steam_game_info.support_workshop_item_scenario)
	{
		table->add_row(new w_spacer(), true);
	}

	auto thumbnail_path = new w_file_chooser("Choose Preview Image", _typecode_unknown);
	table->dual_add(thumbnail_path->label("Preview Image"), d);
	table->dual_add(thumbnail_path, d);

	auto directory_path = new w_directory_chooser();
	table->dual_add(directory_path->label("Item Directory"), d);
	table->dual_add(directory_path, d);

	placer->add(table, true);

	placer->add(new w_spacer, true);

	placer->dual_add(new w_hyperlink("https://steamcommunity.com/sharedfiles/workshoplegalagreement",
		"By submitting this item, you agree to the workshop terms of service"), d);

	placer->add(new w_spacer, true);

	auto button_placer = new horizontal_placer;

	auto callback_params = std::make_pair<steam_workshop_uploader_ui_data*, dialog*>(&ui_data, &d);
	button_placer->dual_add(new w_button("UPLOAD", steam_workshop_upload_item_callback, &callback_params), d);
	button_placer->dual_add(new w_button("RETURN", dialog_cancel, &d), d);

	placer->add(button_placer, true);

	d.set_widget_placer(placer);

	auto can_update_content_type = [&]() -> bool
	{
		switch (static_cast<ItemType>(ui_data.item_type))
		{
			case ItemType::Plugin:
				return !ui_data.item_id;
			case ItemType::Map:
			case ItemType::Script:
				return true;
			default:
				return false;
		}
	};

	auto update_content_type_value = [&]()
	{
		int start_enum_index;
		switch (static_cast<ItemType>(ui_data.item_type))
		{
			case ItemType::Scenario:
				start_enum_index = static_cast<int>(ContentType::START_SCENARIO);
				break;
			case ItemType::Plugin:
				start_enum_index = static_cast<int>(ContentType::START_PLUGIN);
				break;
			default:
				start_enum_index = static_cast<int>(ContentType::START_OTHER);
				break;
		}

		ui_data.content_type = start_enum_index + std::max(content_types_popup->get_selection(), 0);
	};

	auto get_selection_for_content_type = [&]() -> int
	{
		switch (static_cast<ItemType>(ui_data.item_type))
		{
			case ItemType::Scenario:
				return ui_data.content_type - static_cast<int>(ContentType::START_SCENARIO);
			case ItemType::Plugin:
				return ui_data.content_type - static_cast<int>(ContentType::START_PLUGIN);
			default:
				return ui_data.content_type - static_cast<int>(ContentType::START_OTHER);
		}
	};

	auto update_common_widgets = [&]()
	{
		bool is_scenario = static_cast<ItemType>(ui_data.item_type) == ItemType::Scenario;
		custom_scenarios->set_enabled(!is_scenario);
		custom_scenarios->set_selection(!ui_data.is_scenarios_compatible);

		content_types_popup->set_labels(get_content_types_tags(static_cast<ItemType>(ui_data.item_type)));
		content_types_popup->set_enabled(can_update_content_type());
	};

	items_popup->set_popup_callback([&](void*)
	{
		auto item_index = items_popup->get_selection();
		auto& item = item_list.items.at(item_index);

		ui_data.item_id = item.id;
		ui_data.item_type = static_cast<int>(item.item_type);
		ui_data.content_type = static_cast<int>(item.content_type);
		ui_data.directory_path = "";
		ui_data.thumbnail_path = "";
		ui_data.is_scenarios_compatible = item.is_scenarios_compatible;

		item_types_popup->set_selection(steam_game_info.support_workshop_item_scenario ? ui_data.item_type : ui_data.item_type - 1);
		item_types_popup->set_enabled(!ui_data.item_id);

		directory_path->set_directory(ui_data.directory_path);
		thumbnail_path->set_file(ui_data.thumbnail_path);

		update_common_widgets();
		content_types_popup->set_selection(get_selection_for_content_type());

	}, nullptr);

	item_types_popup->set_popup_callback([&](void*)
	{
		ui_data.item_type = steam_game_info.support_workshop_item_scenario ? item_types_popup->get_selection() : item_types_popup->get_selection() + 1;
		update_common_widgets();
		content_types_popup->set_selection(0);
		update_content_type_value();

	}, nullptr);

	content_types_popup->set_popup_callback([&](void*)
	{
		update_content_type_value();

	}, nullptr);

	custom_scenarios->set_selection_changed_callback([&](void*)
	{
		ui_data.is_scenarios_compatible = !custom_scenarios->get_selection();
	});

	directory_path->set_callback([&]()
	{
		ui_data.directory_path = directory_path->get_directory().GetPath();
	});

	thumbnail_path->set_callback([&]()
	{
		ui_data.thumbnail_path = thumbnail_path->get_file().GetPath();
	});

	clear_screen();

	d.run();
}

#endif

#ifdef A1_N64	// (no dialog toolkit on the N64: Makefile.n64)
static void display_about_dialog() {}
#else
static void display_about_dialog()
{
	force_system_colors(false);

	dialog d;

	tab_placer* tabs = new tab_placer();

	vertical_placer* placer = new vertical_placer;
	std::vector<std::string> labels;
	labels.push_back("ABOUT");
	labels.push_back("AUTHORS");
	w_tab *tab_w = new w_tab(labels, tabs);
	
	placer->dual_add(new w_title("ALEPH ONE"), d);
	placer->add(new w_spacer, true);

	placer->dual_add(tab_w, d);
	placer->add(new w_spacer, true);

	vertical_placer* about_placer = new vertical_placer;
	
	if (strcmp(get_application_name().c_str(), "Aleph One") != 0)
	{
		about_placer->dual_add(new w_static_text(expand_app_variables("$appName$ is powered by").c_str()), d);
	}
#ifdef HAVE_STEAM
	about_placer->dual_add(new w_static_text(expand_app_variables("Aleph One $appVersion$ Steam ($appDate$)").c_str()), d);
#else
	about_placer->dual_add(new w_static_text(expand_app_variables("Aleph One $appVersion$ ($appDate$)").c_str()), d);
#endif

	about_placer->add(new w_spacer, true);

	about_placer->dual_add(new w_hyperlink(A1_HOMEPAGE_URL), d);

	about_placer->add(new w_spacer(2 * get_theme_space(SPACER_WIDGET)), true);
	
	about_placer->dual_add(new w_static_text(expand_app_variables("Aleph One is free software with ABSOLUTELY NO WARRANTY.").c_str()), d);
	about_placer->dual_add(new w_static_text("You are welcome to redistribute it under certain conditions."), d);
	about_placer->dual_add(new w_hyperlink("http://www.gnu.org/licenses/gpl-3.0.html"), d);

	about_placer->add(new w_spacer, true);

	about_placer->dual_add(new w_static_text("This license does not apply to game content."), d);

	about_placer->add(new w_spacer, true);

	about_placer->dual_add(new w_static_text(expand_app_variables("Scenario loaded: $scenarioName$ $scenarioVersion$").c_str()), d);

#ifdef HAVE_STEAM
	about_placer->add(new w_spacer, true);
	about_placer->dual_add(new w_button("STEAM WORKSHOP UPLOADER", display_steam_workshop_uploader_dialog, &d), d);
#endif

	vertical_placer *authors_placer = new vertical_placer();
	
	authors_placer->dual_add(new w_static_text("Aleph One is based on the source code for Marathon 2 and"), d);
	authors_placer->dual_add(new w_static_text("Marathon Infinity, which was developed by Bungie software."), d);
	authors_placer->add(new w_spacer, true);
	
	authors_placer->dual_add(new w_static_text("The enhancements and extensions to Marathon 2 and Marathon"), d);
	authors_placer->dual_add(new w_static_text("Infinity that constitute Aleph One have been made by:"), d);

	authors_placer->add(new w_spacer, true);

	std::vector<std::string> authors;
	authors.push_back("Joey Adams");
	authors.push_back("Michael Adams (mdmkolbe)");
	authors.push_back("Falko Axmann");
	authors.push_back("Christian Bauer");
	authors.push_back("Mike Benonis");
	authors.push_back("Steven Bytnar");
	authors.push_back("Glen Ditchfield");
	authors.push_back("Will Dyson");
	authors.push_back("Carl Gherardi");
	authors.push_back("Thomas Herzog");
	authors.push_back("Chris Hallock (LidMop)");
	authors.push_back(utf8_to_mac_roman("Benoît Hauquier (Kolfering)"));
	authors.push_back("Peter Hessler");
	authors.push_back("Matthew Hielscher");
	authors.push_back("Rhys Hill");
	authors.push_back("Alan Jenkins");
	authors.push_back("Solra Bizna");
	authors.push_back("Jeremy, the MSVC guy");
	authors.push_back("Mark Levin");
	authors.push_back("Bo Lindbergh");
	authors.push_back("Chris Lovell");
	authors.push_back("Jesse Luehrs");
	authors.push_back("Marshall (darealshinji)");
	authors.push_back("Derek Moeller");
	authors.push_back("Jeremiah Morris");
	authors.push_back("Sam Morris");
	authors.push_back("Benoit Nadeau (Benad)");
	authors.push_back("Mihai Parparita");
	authors.push_back("Jeremy Parsons (brefin)");
	authors.push_back("Eric Peterson");
	authors.push_back("Loren Petrich");
	authors.push_back("Ian Pitcher");
	authors.push_back("Chris Pruett");
	authors.push_back("Matthew Reda");
	authors.push_back("Ian Rickard");
	authors.push_back("Etienne Samson (tiennou)");
	authors.push_back("Catherine Seppanen");
	authors.push_back("Gregory Smith (treellama)");
	authors.push_back("Scott Smith (pickle136)");
	authors.push_back("Wolfgang Sourdeau");
	authors.push_back("Peter Stirling");
	authors.push_back("Alexander Strange (mrvacbob)");
	authors.push_back("Alexei Svitkine");
	authors.push_back("Ben Thompson");
	authors.push_back("TrajansRow");
	authors.push_back("Clemens Unterkofler (hogdotmac)");
	authors.push_back("James Willson");
	authors.push_back("Woody Zenfell III");

	w_authors_list *authors_w = new w_authors_list(authors, &d);
	authors_placer->dual_add(authors_w, d);

	tabs->add(about_placer, true);
	tabs->add(authors_placer, true);

	placer->add(tabs, true);
	
	placer->add(new w_spacer, true);

	placer->dual_add(new w_button("OK", dialog_ok, &d), d);
	
	d.set_widget_placer(placer);

	clear_screen();

	d.run();

	display_main_menu();
}
#endif

static void display_credits(
	void)
{
	if (NUMBER_OF_CREDIT_SCREENS)
	{
		struct screen_data *screen_data= get_screen_data(_display_credits);
		
		game_state.state= _display_credits;
		game_state.current_screen= 0;
#ifdef A1_N64
		extern void n64_menu_credits_reset();	// src/menu_n64.cpp: the credits scroll
		n64_menu_credits_reset();
#endif
		game_state.user= _single_player;
		game_state.flags= 0;

		game_state.phase= screen_data->duration;
		game_state.last_ticks_on_idle= machine_tick_count();
		display_screen(screen_data->screen_base);
	}
}

static void display_quit_screens(
	void)
{
	struct screen_data *screen_data= get_screen_data(_display_quit_screens);

	if(screen_data->screen_count)
	{
		game_state.state= _display_quit_screens;
		game_state.current_screen= 0;
		game_state.user= _single_player;
		game_state.flags= 0;
		game_state.phase= screen_data->duration;
		game_state.last_ticks_on_idle= machine_tick_count();
		
		display_screen(screen_data->screen_base);
	} else {
		StatsManager::instance()->Finish();
		/* No screens. */
		game_state.state= _quit_game;
		game_state.phase= 0;
	}
}

#ifdef A1_N64
// A terminal's being opened (computer_interface.cpp): Marathon 2's secret ones earn cheats
// (not in films)
extern "C" void n64_terminal_read(int level, int text);	// sdl2-n64
void n64_terminal_opened(short text)
{
	if (game_state.user == _single_player && !n64_versus_active) n64_terminal_read(dynamic_world->current_level_number, text);
	n64_new_game_plus_terminal(text);
}
// exit_screen, and the level being left counts as finished: cheats are earned by that (not in
// films). Apart from transfer_to_new_level, which ends up in busy code laid out by size
static __attribute__((noinline)) void n64_leave_level()
{
	exit_screen();
	if (!n64_level_picked && game_state.user == _single_player && !n64_versus_active) n64_level_finished(dynamic_world->current_level_number, dynamic_world->tick_count / TICKS_PER_SECOND);
	n64_unlocks_save();	// (one that couldn't be saved when it was earned)
	n64_level_picked = false;
}
#endif
static void transfer_to_new_level(
	short level_number)
{
	struct entry_point entry;
	bool success= true;
	
	entry.level_number= level_number;

#if !defined(DISABLE_NETWORKING)
	/* Only can transfer if NetUnSync returns true */
	if(game_is_networked) 
	{
		if(NetUnSync()) 
		{
			success= true;
		} else {
			set_game_error(gameError, errUnsyncOnLevelChange);
			success= false;
		}
	}
#endif // !defined(DISABLE_NETWORKING)

	if(success)
	{
		stop_fade();
		set_fade_effect(NONE);
//		if(OGL_IsActive())
		{
#ifdef A1_N64
			n64_leave_level();
#else
			exit_screen();
#endif
			// Enter_screen will be called again in start_game
		}
		set_keyboard_controller_status(false);
		FindLevelMovie(entry.level_number);
		show_movie(entry.level_number);

		// if this is the EPILOGUE_LEVEL_NUMBER, then it is time to get
		// out of here already (as we've just played the epilogue movie,
		// we can move on to the _display_epilogue game state)
		if (level_number == (shapes_file_is_m1() ? 100 : EPILOGUE_LEVEL_NUMBER)) {
			finish_game(false);
			show_cursor(); // for some reason, cursor stays hidden otherwise

			if (shell_options.replay_directory.empty()) {
				set_game_state(_begin_display_of_epilogue);
			}

			force_game_state_change();
			return;
		}

		if (!game_is_networked) try_and_display_chapter_screen(level_number, true, false);
		success= goto_level(&entry, dynamic_world->player_count, nullptr);
		set_keyboard_controller_status(true);
	}
	
	if(success)
	{
		start_game(game_state.user, true);
	} else {
#ifdef A1_N64
		{	// (as when a game won't start: the error screen, with the memory report)
			short type = 0, err = error_pending() ? get_game_error(&type) : 0;
			static char msg[128];
			snprintf(msg, sizeof msg, "The next level couldn't be loaded (error type %d, code %d%s).",
				type, err, (type == systemError && err == ENOMEM) ? ": out of memory" : "");
			sdl_n64_fatal(msg);
		}
#endif
		display_loading_map_error();
		finish_game(true);
	}
}

/* The port is set.. */
static void draw_button(
	short index, 
	bool pressed)
{
	if (index == _about_alephone_rect)
	{
		draw_powered_by_aleph_one(pressed);
		return;
	}

	screen_rectangle *screen_rect= get_interface_rectangle(index);
	short pict_resource_number= MAIN_MENU_BASE + pressed;

	set_drawing_clip_rectangle(screen_rect->top, screen_rect->left, screen_rect->bottom, screen_rect->right);
	
	/* Use this to avoid the fade.. */
	draw_full_screen_pict_resource_from_images(pict_resource_number);

	set_drawing_clip_rectangle(SHRT_MIN, SHRT_MIN, SHRT_MAX, SHRT_MAX);
}
					
static void handle_replay( /* This is gross. */
	bool last_replay)
{
	bool success;
	
	if(!last_replay) force_system_colors(true);
	success= begin_game(_replay, !last_replay);
	if(!success) display_main_menu();
}

extern bool is_saved_game_replay();

// ZZZ: some modifications to use generalized game-startup
static bool begin_game(
	short user,
	bool cheat)
{
	struct entry_point entry;
	struct player_start_data starts[MAXIMUM_NUMBER_OF_PLAYERS];
	struct game_data game_information;
	short number_of_players;
	bool success= true;
	bool is_networked= false;
	bool clean_up_on_failure= true;
	bool record_game= false;
	short record_game_version = default_recording_version;
	uint32 parent_checksum = 0;

	clear_game_error();
	objlist_clear(starts, MAXIMUM_NUMBER_OF_PLAYERS);

	game_state.user = user;
	
	switch(user)
	{
		case _network_player:
#if !defined(DISABLE_NETWORKING)
			{
				game_info *network_game_info= (game_info *)NetGetGameData();

				construct_multiplayer_starts(starts, &number_of_players);

				game_information.game_time_remaining= network_game_info->time_limit;
				game_information.kill_limit= network_game_info->kill_limit;
				game_information.game_type= network_game_info->net_game_type;
				game_information.game_options= network_game_info->game_options;
				game_information.initial_random_seed= network_game_info->initial_random_seed;
				game_information.difficulty_level= network_game_info->difficulty_level;
				parent_checksum = network_game_info->parent_checksum;
				entry.level_number = network_game_info->level_number;
				entry.level_name[0] = 0;
	
				game_information.cheat_flags = network_game_info->cheat_flags;
				std::fill_n(game_information.parameters, 2, 0);

				is_networked= true;
				record_game= true;
				// ZZZ: until players specify their behavior modifiers over the network,
				// to avoid out-of-sync we must force them all the same.
				standardize_player_behavior_modifiers();

				load_film_profile(FILM_PROFILE_DEFAULT);
			}
#endif // !defined(DISABLE_NETWORKING)
			break;

		case _replay_from_file:
		case _replay:
		case _demo:
			switch(user)
			{
				case _replay:
					{
						FileSpecifier ReplayFile;
						show_cursor(); // JTP: Hidden one way or another :p
						
						bool prompt_to_export = false;
#ifndef MAC_APP_STORE
						
						SDL_Keymod m = SDL_GetModState();
#if defined(__APPLE__) && defined(__MACH__)
						if (m & KMOD_ALT) prompt_to_export = true;
#else
						if ((m & KMOD_ALT) || (m & KMOD_GUI)) prompt_to_export = true;
#endif
#endif
						
						success= find_replay_to_use(cheat, ReplayFile);
						if(success)
						{
							if(!get_map_file().Exists())
							{
								set_game_error(systemError, ENOENT);
								display_loading_map_error();
								success= false;
							}
							else
							{
								success= setup_for_replay_from_file(ReplayFile, get_current_map_checksum(), prompt_to_export);

								hide_cursor();
							}
						}
					} 
					break;
					
				case _demo:
					success = setup_replay_from_random_resource();
					break;

				case _replay_from_file:
					success= setup_for_replay_from_file(DraggedReplayFile, get_current_map_checksum());
					user= _replay;
					break;
					
				default:
					assert(false);
					break;
			}
			
			if(success)
			{
				uint32 unused1;
				short recording_version;
			
				get_recording_header_data(&number_of_players, 
					&entry.level_number, &unused1, &recording_version,
					starts, &game_information);

				if(recording_version > max_handled_recording)
				{
					stop_replay();
					alert_user(infoError, strERRORS, replayVersionTooNew, 0);
					success= false;
				}
				else
				{
					switch (recording_version)
					{
					case RECORDING_VERSION_MARATHON_2:
						load_film_profile(FILM_PROFILE_MARATHON_2);
						break;
					case RECORDING_VERSION_MARATHON_INFINITY:
						load_film_profile(FILM_PROFILE_MARATHON_INFINITY);
						break;
					case RECORDING_VERSION_ALEPH_ONE_1_0:
						load_film_profile(FILM_PROFILE_ALEPH_ONE_1_0);
						break;
					case RECORDING_VERSION_ALEPH_ONE_1_1:
						load_film_profile(FILM_PROFILE_ALEPH_ONE_1_1);
						break;
					case RECORDING_VERSION_ALEPH_ONE_1_2:
						load_film_profile(FILM_PROFILE_ALEPH_ONE_1_2);
						break;
					case RECORDING_VERSION_ALEPH_ONE_1_3:
						load_film_profile(FILM_PROFILE_ALEPH_ONE_1_3);
						break;
					case RECORDING_VERSION_ALEPH_ONE_1_4:
						load_film_profile(FILM_PROFILE_ALEPH_ONE_1_4);
						break;
					case RECORDING_VERSION_ALEPH_ONE_1_7:
						load_film_profile(FILM_PROFILE_ALEPH_ONE_1_7);
						break;
					case RECORDING_VERSION_ALEPH_ONE_1_11:
						load_film_profile(FILM_PROFILE_DEFAULT);
						break;
					default:
						load_film_profile(environment_preferences->film_profile);
						break;
					}

					entry.level_name[0] = 0;
					game_information.game_options |= _overhead_map_is_omniscient;
					record_game= false;
					// ZZZ: until films store behavior modifiers, we must require
					// that they record and playback only with standard modifiers.
					standardize_player_behavior_modifiers();
				}
			}
			break;
			
		case _single_player:
			if(cheat)
			{
				entry.level_number= get_level_number_from_user();
				if(entry.level_number==NONE) success= false; /* Cancelled */
			} else {
				entry.level_number= 0;
			}
	
			// ZZZ: let the user use his behavior modifiers in single-player.
			restore_custom_player_behavior_modifiers();
			
			entry.level_name[0] = 0;
			starts[0].identifier = 0;
                        //AS: make things clearer
                        memset(entry.level_name,0,66);

                        construct_single_player_start(starts, &number_of_players);

			game_information.game_time_remaining= INT32_MAX;
			game_information.kill_limit = 0;
			game_information.game_type= _game_of_kill_monsters;
			game_information.game_options= _burn_items_on_death|_ammo_replenishes|_weapons_replenish|_monsters_replenish;
			game_information.initial_random_seed= machine_tick_count();
			game_information.difficulty_level= get_difficulty_level();
			std::fill_n(game_information.parameters, 2, 0);
#ifdef A1_N64
			// (in the saved game with the rest, so CONTINUE goes on with it: src/new_game_plus_n64.cpp)
			game_information.parameters[N64_NEW_GAME_PLUS_PARAMETER] = n64_new_game_plus_pending && !n64_versus_pending;
			if (!n64_versus_pending) game_information.difficulty_level = sdl_n64_difficulty;
			n64_versus_active = false;
			n64_bots_end();
			n64_survival_active = false;
			n64_team_game = n64_infection = n64_gun_game = false;
			if (n64_versus_pending)
			{	// a local versus match, as set up in the lobby: 2-8 players, up to four at controllers
				// (Survival: 1-4, co-op, on its own maps: src/survival_n64.cpp)
				n64_survival_active = n64_vs.survival != 0;
				if (n64_survival_active)
				{	// its maps are in their own file, beside the game's
					FileSpecifier sv;
					get_default_map_spec(sv);
					DirectorySpecifier dir;
					sv.ToDirectory(dir);
					sv = dir + "Survival.sceA";
					if (sv.Exists()) set_map_file(sv);
				}
				number_of_players = n64_survival_active ? 1 : (short) std::max(2, std::min(n64_vs.players, 8));	// (Survival: one player)
				n64_fat_kid = n64_vs.game_type == N64_GAME_FAT_KID; n64_predator = n64_vs.game_type == N64_GAME_PREDATOR; n64_infection = n64_fat_kid || n64_predator || n64_vs.game_type == N64_GAME_INFECTION;
				if (n64_infection) { n64_vs.game_type = _game_of_kill_monsters; n64_vs.kill_limit = n64_vs.teams = 0; n64_infection_start(number_of_players, n64_vs.colours); }
				n64_gun_game = n64_vs.game_type == N64_GAME_GUN_GAME;
				if (n64_gun_game) { n64_vs.game_type = _game_of_kill_monsters; n64_vs.kill_limit = n64_vs.teams = 0; n64_gun_game_start(); }
				for (short i = 0; i < number_of_players; i++)
				{
					// (the team too: it's what the legs, the bodies and the map's arrow are coloured
					// by, and no two players in the lobby can have the same colour, unless it's a
					// team game: then the colour is their side's)
					starts[i].team = n64_vs.game_type == _game_of_cooperative_play ? 0 : n64_vs.colours[i];
					starts[i].color = n64_vs.colours[i];
					starts[i].identifier = i;
					if (n64_vs.ports[i] >= 4) snprintf(starts[i].name, MAXIMUM_PLAYER_START_NAME_LENGTH + 1, "CPU %d", n64_vs.ports[i] - 3);
					else
					n64_player_label(n64_vs.ports[i], starts[i].name, MAXIMUM_PLAYER_START_NAME_LENGTH + 1, "Player %d");	// (by controller, as the lobby)
					set_player_start_doesnt_auto_switch_weapons_status(&starts[i], dont_switch_to_new_weapon());
					n64_player_port[i] = n64_vs.ports[i];
				}
				if (!n64_survival_active) {
					const short first = n64_vs.demo ? 0 : n64_vs.humans;	// (the demo: those shown too)
					n64_bots_start(first, number_of_players - first, n64_vs.bot_skill, n64_vs.humans);
					for (short i = first; i < number_of_players; i++) n64_bot_name(i - first, starts[i].name, MAXIMUM_PLAYER_START_NAME_LENGTH + 1);	// (the user's idea)
				}
				entry.level_number = n64_vs.level;
				memset(entry.level_name, 0, 66);
				game_information.game_type = n64_vs.game_type;
				game_information.game_time_remaining = n64_vs.time_minutes > 0 ? n64_vs.time_minutes * 60 * TICKS_PER_SECOND : INT32_MAX;
				game_information.kill_limit = n64_vs.kill_limit;
				game_information.game_options = _multiplayer_game | _ammo_replenishes | _weapons_replenish | _specials_replenish |
					_burn_items_on_death | (n64_vs.motion_sensor ? 0 : _motion_sensor_does_not_work) | (n64_vs.kill_limit > 0 ? _game_has_kill_limit : 0);
				if (n64_survival_active)
				{	// no time or kill limit: it lasts until everyone is dead; Survival places the aliens itself
					game_information.game_time_remaining = INT32_MAX;
					game_information.kill_limit = 0;
					game_information.game_options = (number_of_players > 1 ? _multiplayer_game : 0) | _ammo_replenishes | _weapons_replenish |
						_specials_replenish | _burn_items_on_death | (n64_vs.motion_sensor ? 0 : _motion_sensor_does_not_work);
				}
				record_game = false;
				load_film_profile(FILM_PROFILE_DEFAULT);
				n64_versus_active = true;
				n64_team_game = n64_vs.teams && !n64_survival_active;
				break;
			}
#endif
				
                        // ZZZ: until film files store player behavior flags, we must require
                        // that all films recorded be made with standard behavior.
			record_game= is_player_behavior_standard();

#ifdef A1_N64
			n64_original_rules();
#if defined(N64_GAME_M2)
			record_game_version = RECORDING_VERSION_MARATHON_2;
#elif defined(N64_GAME_INF)
			record_game_version = RECORDING_VERSION_MARATHON_INFINITY;
#endif
			if (false)
#endif
			switch (player_preferences->solo_profile)
			{
				case _solo_profile_aleph_one:
					load_film_profile(FILM_PROFILE_DEFAULT);
					break;
				case _solo_profile_marathon_2:
					load_film_profile(FILM_PROFILE_MARATHON_2);
					record_game_version = RECORDING_VERSION_MARATHON_2;
					break;
				case _solo_profile_marathon_infinity:
					load_film_profile(FILM_PROFILE_MARATHON_INFINITY);
					record_game_version = RECORDING_VERSION_MARATHON_INFINITY;
					break;
			}
			
            break;
			
		default:
			assert(false);
			break;
	}

	if(success)
	{
		if(record_game)
		{
			if(!get_map_file().Exists())
			{
				set_game_error(systemError, ENOENT);
				display_loading_map_error();
				success= false;
			}
			else
			{
				set_recording_header_data(number_of_players, entry.level_number, (user == _network_player) ? parent_checksum : get_current_map_checksum(), 
					record_game_version, starts, &game_information);
				start_recording();
			}
		}
	}
	if(success)
	{
		hide_cursor();
		/* This has already been done to get to gather/join */
		if(can_interface_fade_out()) 
		{
			interface_fade_out(MAIN_MENU_BASE, true);
		}

		/* Try to display the first chapter screen.. */
#ifdef A1_N64
		if (!n64_versus_active)	// (multiplayer maps have no chapter screens)
#endif
		if (user != _network_player && user != _demo && !is_saved_game_replay())
		{
			FindLevelMovie(entry.level_number);
			show_movie(entry.level_number);
			try_and_display_chapter_screen(entry.level_number, false, false);
		}

		Plugins::instance()->set_mode(number_of_players > 1 ? Plugins::kMode_Net : Plugins::kMode_Solo);
		Crosshairs_SetActive(player_preferences->crosshairs_active);
		LoadHUDLua();
		RunLuaHUDScript();
		
#ifdef A1_N64
		{	// the menu's buffers (450 KB) go before the map is read, not after
			// (entering_map): on 4 MB the map didn't fit beside them
			extern void n64_release_menu_buffers();
			n64_release_menu_buffers();
		}
#endif
		success = is_saved_game_replay() ? make_restored_game_relevant(false, starts, number_of_players) :
			new_game(number_of_players, is_networked, &game_information, starts, &entry);

#ifdef A1_N64
		{	// those who joined on NEW GAME's MULTIPLAYER, before the first picture (it's split from the start), as
			// if they had dropped in: later Start presses still can
			const int ports = sdl_n64_coop_ports;
			sdl_n64_coop_ports = 0;
			for (int port = 1; success && user == _single_player && !n64_versus_active && port < 4; port++)
				if (ports >> port & 1) n64_join_player(port);
		}
#endif
		if(success)
		{
			start_game(user, false);
		} else {
#ifdef A1_N64
			// (the desktop shows a message box here, which the N64's menu doesn't:
			// the game just went back to the menu. The error screen instead, with
			// what memory was in use: most often the level didn't fit)
			{
				short type = 0, err = error_pending() ? get_game_error(&type) : 0;
				static char msg[128];
				snprintf(msg, sizeof msg, "The level couldn't be started (error type %d, code %d%s).",
					type, err, (type == systemError && err == ENOMEM) ? ": out of memory" : "");
				sdl_n64_fatal(msg);
			}
#endif
			clean_up_after_failed_game(user == _network_player, record_game, clean_up_on_failure);
		}
	} else {
		/* This means that some weird replay problem happened: */
		/*  1) User cancelled */
		/*  2) Demos not present */
		/*  3) Error... */
		/* Either way, we eat them.. */
	}
	
	return success;
}

static void start_game(
	short user,
	bool changing_level)
{
	/* Change our menus.. */
	toggle_menus(true);
	
	// LP change: reset screen so that extravision will not be persistent
	reset_screen();
	
	enter_screen();
	if (!changing_level)
		L_Call_HUDInit();
	
	// LP: this is in case we are starting underneath a liquid
	if (!OGL_IsActive() || !(TEST_FLAG(Get_OGL_ConfigureData().Flags,OGL_Flag_Fader)))
	{
		set_fade_effect(NONE);
		SetFadeEffectDelay(TICKS_PER_SECOND/2);
	}

	// Screen should already be black! 
	validate_world_window();
	
	draw_interface();

#ifdef PERFORMANCE	
	PerfControl(perf_globals, true);
#endif

	// ZZZ: If it's a netgame, we want prediction; else no.
	set_prediction_wanted(user == _network_player);

	game_state.state= _game_in_progress;
	game_state.current_screen= 0;
	game_state.phase = MACHINE_TICKS_PER_SECOND;
	game_state.last_ticks_on_idle= machine_tick_count();
	game_state.user= user;
	game_state.flags= 0;

	assert((!changing_level&&!get_keyboard_controller_status()) || (changing_level && get_keyboard_controller_status()));
	if(!changing_level)
	{
		set_keyboard_controller_status(true);
	}

	SoundManager::instance()->UpdateListener();
}

// LP: "static" removed
void handle_load_game(
	void)
{
	FileSpecifier FileToLoad;
	bool success= false;

	force_system_colors(false);
	show_cursor(); // JTP: Was hidden by force system colors
	if(choose_saved_game_to_load(FileToLoad))
	{
		if(load_and_start_game(FileToLoad))
                {
			success= true;
		}
	}

	if(!success)
	{
		hide_cursor(); // JTP: Will be shown when fade stops
		display_main_menu();
	}
}

extern bool current_net_game_has_scores();

#ifdef A1_N64
// load_environment_from_preferences for the end of a game: only what a game changes.
// Its sound file, opened again, left hundreds of small blocks all over the
// memory the level had just given back
static void n64_restore_environment()
{
	FileSpecifier file;
	if (n64_survival_active)
	{	// (its maps are in their own file)
		file = environment_preferences->map_file;
		if (!file.Exists()) get_default_map_spec(file);
		set_map_file(file);
	}
	file = environment_preferences->physics_file;	// (a level can have its own)
	if (!file.Exists()) get_default_physics_spec(file);
	extern void set_physics_file(FileSpecifier& File);	// import_definitions.cpp
	set_physics_file(file);
	import_definition_structures();
}

// a game's about to load its level, the menu's memory given back (screen.cpp, n64_release_menu_buffers)
void n64_note_level_memory()
{
	if (n64_first_kb) return;
	n64_first_kb = sdl_n64_largest_free_kb();
	debugf("first game: largest free block %d KB; %d KB free\n", n64_first_kb, sdl_n64_heap_free_kb());
}

// The settings every level starts from, as ResetLevelScript loads them (with the
// on-screen font): their small backups and tables, made at boot and kept, rather
// than made between a level's pieces
static void n64_load_base_settings()
{
	ResetLevelScript();
	GetOnScreenFont();
	extern void n64_map_fonts_init();	// overhead_map.cpp
	n64_map_fonts_init();
}

// The end of a game, its level gone: every bit of memory it used given back, but for
// what's kept for good, and everything a boot would reset set back by hand
static void n64_game_gone(bool to_menu)
{
	extern void n64_rdp_textures_clear();	// Rasterizer_N64.cpp (8 MB: n64_release_level_buffers leaves them)
	n64_rdp_textures_clear();
	extern void n64_rdp_forget(), n64_forget_wall_index(), n64_view_forget();	// Rasterizer_N64, shapes, screen.cpp
	n64_rdp_forget(); n64_forget_wall_index(); n64_view_forget();
	extern void n64_menu_fonts_forget();	// src/menu_n64.cpp (the scores, the chapter screens)
	n64_menu_fonts_forget();
	SoundManager::instance()->N64Forget();
	n64_al_trim();
	n64_chapter_slot.reset();	// (leaving_map took the music player's extra slots away)
	if (n64_ending_song)
	{	// the menu's music opened again: the ending had its own
		n64_ending_song = false;
		extern bool get_default_music_spec(FileSpecifier &file);	// preprocess_map_sdl.cpp
		FileSpecifier song;
		if (get_default_music_spec(song)) Music::instance()->SetupIntroMusic(song);
	}
	sdl_n64_new_session();
	extern void n64_forget_game();	// game_wad.cpp
	n64_forget_game();
#ifndef N64_GAME_M2
	extern void n64_menu_reserve();	// src/menu_n64.cpp
#ifdef N64_GAME_M1
	if (to_menu && n64_low_ram)
	{	// 4 MB: no two pieces of 150 KB for the menu's pictures (after about one game in eight): boot again, from
		// empty memory, straight to the menu, as Marathon 2 does
		void *a = memalign(16, 320 * 240 * 2), *b = a ? memalign(16, 320 * 240 * 2) : nullptr;
		const bool fits = b != nullptr;
		free(b); free(a);
		if (!fits) { n64_unlocks_save(); debugf("exit: memory in pieces, booting again\n"); sdl_n64_reboot(n64_reopen_lobby ? 2 : 1); }
	}
#endif
	if (to_menu) n64_menu_reserve();	// (the ending needs that memory for its own pictures)
#endif
	n64_restore_environment();	// (once the level's memory is free: what it opens isn't left in the middle)
	extern void n64_set_terminal_layout(bool hires);	// screen_drawing.cpp
	n64_set_terminal_layout(false);	// (8 MB, a terminal read: its bigger fonts stayed, in the middle)
	n64_gone_kb = sdl_n64_largest_free_kb();
	debugf("exit: largest free block %d KB, %d for the first game; %d KB free\n", n64_gone_kb, n64_first_kb, sdl_n64_heap_free_kb());
	if (interface_fade_in_progress)
	{	// (the menu's fade-in, cut off by the lobby opening: stopped again now, without the picture's colours, it crashed)
		interface_fade_in_progress = false;
		delete animated_color_table;
	}
	extern short n64_pending_level;	// marathon2.cpp
	n64_pending_level = NONE;
	n64_level_picked = false;
	n64_unlocks_save();
	for (int i = 0; i < 4; i++) n64_player_port[i] = i;
	n64_survival_active = false;
	extern bool n64_autoaim_off[4];	// weapons.cpp
	for (bool &off : n64_autoaim_off) off = false;
	load_film_profile(FILM_PROFILE_DEFAULT);
	game_state.main_menu_display_count = 0;	// (the menu's music starts again)
	extern void n64_menu_reload();	// src/menu_n64.cpp
	n64_menu_reload();
}
#endif

static void finish_game(
	bool return_to_main_menu)
{
	set_keyboard_controller_status(false);

#ifdef PERFORMANCE	
	PerfControl(perf_globals, false);
#endif
	/* Note that we have to deal with the switch demo state later because */
	/* Alain's code calls us at interrupt level 1. (so we defer it) */
	assert(game_state.state==_game_in_progress || game_state.state==_switch_demo || game_state.state==_revert_game || game_state.state==_change_level || game_state.state==_begin_display_of_epilogue);
	toggle_menus(false);
#ifdef A1_N64
	int n64_over_score = -1;
	if (n64_versus_active && n64_survival_active)	// (END GAME too, which has no results screen)
	{
		int best;
		n64_over_best = n64_survival_result(n64_survival_score(), &best) & 1;
	}
	if (n64_versus_active)
	{	// the end of a versus match: the scores, then the lobby again
		// (END GAME from the pause menu: no scores, straight there)
		// (Survival: its score, once back at the menu; none after END GAME)
		if (!n64_end_to_lobby && !n64_demo) { if (n64_survival_active) n64_over_score = n64_survival_score(); else { n64_versus_results(); n64_end_to_lobby = true; } }
		n64_versus_active = n64_infection = n64_gun_game = false;
		n64_bots_end();
		for (int i = 0; i < 4; i++) n64_player_port[i] = i;
		if (n64_demo) n64_demo = n64_end_to_lobby = 0;	// (no scores, and to the menu it came from)
	}
#endif

#ifdef A1_N64
	sdl_n64_exit_start();
#endif
	stop_fade();
#ifdef A1_N64
	paint_window_black();	// at once: the last frame, HUD and all, stayed up while the music faded
#endif
	set_fade_effect(NONE);
	L_Call_HUDCleanup();
	exit_screen();

	/* Stop the replay */
	switch(game_state.user)
	{
		case _single_player:
		case _network_player:
			stop_recording();
			break;
			
		case _demo:
		case _replay:
			stop_replay();
			break;

		default:
			vhalt(csprintf(temporary, "What is user %d?", game_state.user));
			break;
	}
	Movie::instance()->StopRecording();

	if (shell_options.editor && shell_options.output.size())
	{
		L_Call_Cleanup();
		FileSpecifier file(shell_options.output);
		if (export_level(file))
		{
			exit(0);
		}
		else
		{
			exit(-1);
		}
	}

	/* Fade out! (Pray) */ // should be interface_color_table for valkyrie, but doesn't work.
	Music::instance()->ClearLevelPlaylist();
	Music::instance()->Fade(0, MACHINE_TICKS_PER_SECOND / 2, MusicPlayer::FadeType::Sinusoidal);
	full_fade(_cinematic_fade_out, interface_color_table);
	paint_window_black();
	full_fade(_end_cinematic_fade_out, interface_color_table);

	show_cursor();

	leaving_map();
	CloseLuaHUDScript();
	
	/* Get as much memory back as we can. */
	unload_all_collections();
	SoundManager::instance()->UnloadAllSounds();
#ifdef A1_N64
	{ extern void n64_release_level_buffers(); n64_release_level_buffers(); }	// (screen.cpp)
#endif
	
#if !defined(DISABLE_NETWORKING)
	if (game_state.user==_network_player)
	{
		NetUnSync(); // gracefully exit from the game

		/* Don't update the screen, etc.. */
		game_state.state= _displaying_network_game_dialogs;

		change_screen_mode(_screentype_menu);
		force_system_colors(false);
		display_net_game_stats();
		exit_networking();
	} 
	else
#endif // !defined(DISABLE_NETWORKING)

	if (game_state.user == _replay)
	{
		if (!shell_options.replay_directory.empty())
		{
			game_state.state = _quit_game;
			return_to_main_menu = false;
		}
		else if (!(dynamic_world->game_information.game_type == _game_of_kill_monsters && dynamic_world->player_count == 1))
		{
			game_state.state = _displaying_network_game_dialogs;

			force_system_colors(false);
			display_net_game_stats();
		}
	}
	
	set_local_player_index(NONE);
	set_current_player_index(NONE);
	
#ifdef A1_N64
	if (!n64_old_exit)
	{	// (going back to the menu, n64_game_gone does it)
		if (!return_to_main_menu || game_state.user != _single_player) n64_restore_environment();
	}
	else
#endif
	load_environment_from_preferences();
	if ((game_state.user == _replay && shell_options.replay_directory.empty()) || game_state.user == _demo)
	{
		Plugins::instance()->set_mode(Plugins::kMode_Menu);
	}
#ifdef A1_N64
	if (n64_end_to_lobby) { n64_end_to_lobby = false; n64_reopen_lobby = return_to_main_menu && !n64_survival_active; }	// (Survival has no lobby: reopening it started another game)
	// back to the menu: straight there. (Draw test OLD EXIT: by booting again,
	// from scratch, as every exit used to; the note says where to go)
	if (return_to_main_menu && game_state.user == _single_player)
	{
		if (!n64_old_exit)
		{
			n64_game_gone(true);
#ifdef N64_GAME_M2
			// 4 MB: something small left in the middle, now and then, and the menu's two
			// pictures (150 KB each) wouldn't both fit: boot again, from empty memory.
			// (416 KB or more in one piece as a rule; 320 was too few once)
			// (and its turning background, 229 KB, before them: with 472 KB in one piece the
			// menu still stopped for want of the last picture. So: whether all three fit)
			bool fits = !n64_low_ram || n64_gone_kb >= 400;
			if (n64_low_ram && fits)
			{
				void *a = memalign(16, 232 * 1024), *b = a ? memalign(16, 320 * 240 * 2) : nullptr, *c = b ? memalign(16, 320 * 240 * 2) : nullptr;
				fits = c != nullptr;
				free(c); free(b); free(a);
			}
			if (!fits)
			{
				debugf("exit: memory in pieces, booting again\n");
				if (n64_over_score >= 0) sdl_n64_reboot(4 | std::min(n64_over_score, 0x7FFFFF) << 8);
				sdl_n64_reboot(n64_reopen_lobby ? 2 : 1);
			}
#endif
			if (n64_over_score >= 0)
			{	// (as initialize_game_state does after a reboot)
				change_screen_mode(_screentype_menu);
				Music::instance()->RestartIntroMusic();
				sdl_n64_exit_done();
				n64_menu_cut = n64_survival_over_screen(n64_over_score);
			}
			display_main_menu();
			return;
		}
		if (n64_over_score >= 0) sdl_n64_reboot(4 | std::min(n64_over_score, 0x7FFFFF) << 8);
		sdl_n64_reboot(n64_reopen_lobby ? 2 : 1);
	}
#endif
	if (return_to_main_menu) display_main_menu();
}

static void clean_up_after_failed_game(bool inNetgame, bool inRecording, bool inFullCleanup)
{
        /* Stop recording.. */
        if(inRecording)
        {
                stop_recording();
        }
        
        set_local_player_index(NONE);
        set_current_player_index(NONE);

        /* Show the cursor here on failure. */
        show_cursor();
        
        /* The only time we don't clean up is on the replays.. */
        if(inFullCleanup)
        {
                if (inNetgame)
                {
#if !defined(DISABLE_NETWORKING)
                        exit_networking();
#endif // !defined(DISABLE_NETWORKING)
                } else {
/* NOTE: The network code is now responsible for displaying its own errors!!!! */
                        /* Give them the error... */
                        display_loading_map_error();
                }

                /* Display the main menu on failure.... */
                display_main_menu();
        }
        set_game_error(systemError, errNone);
}

static void handle_network_game(
	bool gatherer)
{
#if !defined(DISABLE_NETWORKING)
	bool successful_gather = false;
	bool joined_resume_game = false;

	force_system_colors(true);

	/* Don't update the screen, etc.. */
	game_state.state= _displaying_network_game_dialogs;
	game_state.user = _network_player;
	
	if(gatherer)
	{
		bool use_remote_hub;
		successful_gather= network_gather(false, use_remote_hub);
		if (successful_gather && !use_remote_hub) successful_gather = NetStart();
	} else {
		int theNetworkJoinResult= network_join();
		if (theNetworkJoinResult == kNetworkJoinedNewGame || theNetworkJoinResult == kNetworkJoinedResumeGame) successful_gather= true;
		if (theNetworkJoinResult == kNetworkJoinedResumeGame) joined_resume_game= true;
	}
	
	if (successful_gather)
	{
		if (joined_resume_game)
		{
			initialize_map_for_new_game();
			if (join_networked_resume_game() == false) 
				clean_up_after_failed_game(true /*netgame*/, false /*recording*/, true /*full cleanup*/);
		}
		else
		{
			begin_game(_network_player, false);
		}
	} else {
		/* We must restore the colors on cancel. */
		display_main_menu();
	}
#else // !defined(DISABLE_NETWORKING)
	alert_user(infoError, strERRORS, networkNotSupportedForDemo, 0);
#endif // !defined(DISABLE_NETWORKING)
}

static void handle_save_film(
	void)
{
	force_system_colors(false);
	show_cursor(); // JTP: Hidden by force_system_colors
	move_replay();
	hide_cursor(); // JTP: Will be shown by display_main_menu
	display_main_menu();
}

static void next_game_screen(
	void)
{
	struct screen_data *data= get_screen_data(game_state.state);

	N64_MARK('N');
	stop_interface_fade();
	if(++game_state.current_screen>=data->screen_count)
	{
		switch(game_state.state)
		{
			case _display_main_menu:
				/* Whoops.  didn't get it. */
				alert_out_of_memory();
				break;
				
			case _display_quit_screens:
				StatsManager::instance()->Finish();

				/* Fade out.. */
				interface_fade_out(data->screen_base+game_state.current_screen, true);
				game_state.state= _quit_game;
				break;
				
			default:
				display_main_menu();
				break;
		}
	} else {
		if(game_state.state==_display_intro_screens && 
			game_state.current_screen==INTRO_SCREEN_TO_START_SONG_ON)
		{
			Music::instance()->RestartIntroMusic();
			N64_MARK('R');
		}
		// LP addition: check to see if a picture exists before drawing it.
		// Otherwise, set the countdown value to zero.
		short pict_resource_number= data->screen_base+game_state.current_screen;
		if (images_picture_exists(pict_resource_number))
		{
			game_state.phase= data->duration;
			game_state.last_ticks_on_idle= machine_tick_count();
			display_screen(data->screen_base);
			if (game_state.state == _display_intro_screens)
			{
				if (introduction_sound) {
					introduction_sound->AskStop();
					introduction_sound.reset();
				}
				SoundRsrc.Unload();
				if (get_sound_resource_from_images(pict_resource_number, SoundRsrc))
				{
					_fixed pitch = (shapes_file_is_m1() && game_state.state==_display_intro_screens) ? _m1_high_frequency : _normal_frequency;
					SoundParameters parameters;
					parameters.pitch = pitch * 1.f / _normal_frequency;
					introduction_sound = SoundManager::instance()->PlaySound(SoundRsrc, parameters);
				}
			}
		}
		else
		{
			game_state.phase= 0;
			game_state.last_ticks_on_idle= machine_tick_count();
		}
	}
}

static void display_loading_map_error(	
	void)
{
	short error, type;
	
	/* Give them the error... */
	error= get_game_error(&type);
	if(type==gameError)
	{
		short string_id;
		
		switch(error)
		{
			case errServerDied:
				string_id= serverQuitInCooperativeNetGame;
				break;
			case errUnsyncOnLevelChange:
				string_id= unableToGracefullyChangeLevelsNet;
				break;
			
			case errMapFileNotSet:
			case errIndexOutOfRange:
			case errTooManyOpenFiles:
			case errUnknownWadVersion:
			case errWadIndexOutOfRange:
			default:
				string_id= badReadMapGameError;
				break;
		}
		alert_user(infoError, strERRORS, string_id, error);
	} else {
		alert_user(infoError, strERRORS, badReadMapSystemError, error);
	}
	set_game_error(systemError, errNone);
}

// LG: now specifies whether music should be cut or not
static void force_system_colors(
	bool fade_music)
{
	if(can_interface_fade_out())
	{
		interface_fade_out(MAIN_MENU_BASE, fade_music);
	}

	if(interface_bit_depth==8)
	{
		struct color_table *system_colors= build_8bit_system_color_table();

		assert_world_color_table(system_colors, (struct color_table *) NULL);

		delete system_colors;
	}
}

static void display_screen(
	short base_pict_id)
{
	short pict_resource_number= base_pict_id+game_state.current_screen;
	static bool picture_drawn= false;
	
	if (images_picture_exists(pict_resource_number))
	{
		N64_MARK('S');
		stop_interface_fade();

#ifdef A1_N64
		// into and out of the credits: a cut, no fades (src/menu_n64.cpp draws both screens)
		static short n64_last_pict = NONE;
		extern bool n64_menu_handles(int pict);
		const bool n64_cut = n64_menu_handles(pict_resource_number) &&
			(pict_resource_number == CREDIT_SCREEN_BASE || ((n64_menu_cut || n64_last_pict == CREDIT_SCREEN_BASE) && (pict_resource_number == 1100 || pict_resource_number == 1101)));
		n64_last_pict = pict_resource_number;
		if (n64_cut && current_picture_clut)
		{
			delete current_picture_clut;
			current_picture_clut = NULL;
		}
		else
#endif
		if(current_picture_clut)
		{
			interface_fade_out(pict_resource_number, false);
		}
		N64_MARK('O');

		assert(!current_picture_clut);
		current_picture_clut= calculate_picture_clut(CLUTSource_Images,pict_resource_number);
		current_picture_clut_depth= interface_bit_depth;

#ifdef A1_N64
		if (current_picture_clut && n64_cut)
		{	// (a cut: drawn straight, the colours as they are; the credits then scroll from the first frame)
			if (n64_menu_cut) animate_screen_clut(current_picture_clut, false);	// (just booted: no fade has set them yet, all black)
			n64_menu_cut = false;
			extern bool n64_menu_still_wanted;
			n64_menu_still_wanted = false;	// (no fade: no still copy of a turning screen)
			extern void n64_menu_items_fade_in();
			if (pict_resource_number != CREDIT_SCREEN_BASE) n64_menu_items_fade_in();	// (the menu's items fade in round the title and logo the credits ended on)
			draw_full_screen_pict_resource_from_images(pict_resource_number);
			n64_menu_still_wanted = true;
			if (pict_resource_number != CREDIT_SCREEN_BASE) draw_intro_screen();
			picture_drawn= true;
		}
		else
#endif
		if(current_picture_clut)
		{
			/* slam the entire clut to black, now. */
			if (interface_bit_depth==8) 
			{
				assert_world_color_table(current_picture_clut, (struct color_table *) NULL);
			}

			full_fade(_start_cinematic_fade_in, current_picture_clut);
			N64_MARK('K');

			draw_full_screen_pict_resource_from_images(pict_resource_number);
			N64_MARK('P');
			draw_intro_screen();
			N64_MARK('D');
			picture_drawn= true;

			assert(current_picture_clut);	
			start_interface_fade(_long_cinematic_fade_in, current_picture_clut);
			N64_MARK('F');
#ifdef A1_N64
			if (sdl_n64_start_held())	// hold Start: skip the fade-in
				stop_interface_fade();
#endif
		}
	}
	
	if(!picture_drawn)
	{
dprintf("Didn't draw: %d;g", pict_resource_number);
		/* Go for the next one.. */
		next_game_screen();
	}
}

static bool point_in_rectangle(
	short x,
	short y,
	screen_rectangle *rect)
{
	bool in_rectangle= false;

	if(x>=rect->left && x<rect->right && y>=rect->top && y<rect->bottom)
	{
		in_rectangle= true;
	}

	return in_rectangle;
}

static void handle_interface_menu_screen_click(
	short x,
	short y,
	bool cheatkeys_down)
{
	short index;
	screen_rectangle *screen_rect;
	short xoffset = 0, yoffset = 0;

	/* find it.. */
	for(index= START_OF_MENU_INTERFACE_RECTS; index<END_OF_MENU_INTERFACE_RECTS; ++index)
	{
		screen_rect= get_interface_rectangle(index);
		if (point_in_rectangle(x - xoffset, y - yoffset, screen_rect))
			break;
	}
	
	/* we found one.. */
	if(index!=END_OF_MENU_INTERFACE_RECTS)
	{
		if(enabled_item(index-START_OF_MENU_INTERFACE_RECTS+1))
		{
			bool last_state= true;

			stop_interface_fade();

			screen_rect= get_interface_rectangle(index);

			/* Draw it initially depressed.. */
			draw_button(index, last_state);
			draw_intro_screen();
		
			bool mouse_down = true;
			while (mouse_down)
			{
				int mx = x, my = y;
				bool mouse_changed = false;
				
				SDL_Event e;
				if (SDL_PollEvent(&e))
				{
					switch (e.type)
					{
						case SDL_MOUSEBUTTONUP:
							mx = e.button.x;
							my = e.button.y;
							mouse_changed = true;
							mouse_down = false;
							break;
						case SDL_MOUSEMOTION:
							mx = e.motion.x;
							my = e.motion.y;
							mouse_changed = true;
							break;
					}
				}
				else
				{
					SDL_Delay(10);
				}
				if (mouse_changed)
				{
					alephone::Screen::instance()->window_to_screen(mx, my);
					bool state = point_in_rectangle(mx - xoffset, my - yoffset, screen_rect);
					if (state != last_state)
					{
						draw_button(index, state);
						draw_intro_screen();
						last_state = state;
					}
				}
				else
				{
					static uint64_t last_redraw = 0;
					if (machine_tick_count() > last_redraw + TICKS_PER_SECOND / 30)
					{
						draw_intro_screen();
						last_redraw = machine_tick_count();
					}
				}
			}

			/* Draw it unpressed.. */
			draw_button(index, false);
			draw_intro_screen();
			
			if(last_state)
			{
				do_menu_item_command(mInterface, index-START_OF_MENU_INTERFACE_RECTS+1, cheatkeys_down);
			}	
		}
	}
}

/* Note that this is modal. This sucks... */
#ifdef A1_N64
// ---- chapter screens (N64) ----
// tools/bake_chapters.py makes rom:/Chapters.n64 (pictures at 44% size, 8-bit
// with their own colours) and Chapter<id>.wav (their sounds). A picture goes
// into the terminal's buffer, which exists for the whole level (tall ones are
// read a screenful at a time as they scroll), and its sound streams like
// music: no memory is needed for either.
extern "C" void sdl_n64_show_ci8(const uint8_t *pix, int stride, int w, int h, const uint16_t *pal, int level);
// the ending, on 8 MB: at 640x480, its picture read whole (it has the memory to
// itself: display_epilogue frees the game first)
#include <malloc.h>	// memalign
extern "C" int sdl_n64_big_screen(void);
extern "C" void sdl_n64_show_big_ci8(const uint8_t *pix, int stride, int w, int h, const uint16_t *pal, int level);
extern "C" void sdl_n64_menu_screen_done(void);
extern "C" void data_cache_hit_writeback(volatile const void *, unsigned long);
extern SDL_Surface *Term_Buffer;	// screen.cpp
extern void n64_ensure_term_buffer();
extern void n64_release_menu_buffers();	// screen.cpp

static void n64_chapter_screen(int id, bool text_block)
{
	SDL_RWops *f = SDL_RWFromFile("rom:/Chapters.n64", "rb");
	if (!f) return;
	auto be16 = [](const uint8 *p) { return (uint32) ((p[0] << 8) | p[1]); };
	auto be32 = [](const uint8 *p) { return ((uint32) p[0] << 24) | ((uint32) p[1] << 16) | ((uint32) p[2] << 8) | p[3]; };
	uint8 h[6];
	int w = 0, ht = 0, flags = 0;
	uint32 pal_off = 0, pix_off = 0, big_off = 0;
	int big_w = 0, big_h = 0;
	if (SDL_RWread(f, h, 1, 6) == 6 && !memcmp(h, "N6CH", 4)) {
		const int n = (int) be16(h + 4);
		for (int i = 0; i < n; i++) {
			uint8 e[24];
			if (SDL_RWread(f, e, 1, 24) != 24) break;
			if ((int) be16(e) == id) {
				w = (int) be16(e + 2); ht = (int) be16(e + 4); flags = (int) be16(e + 6);
				pal_off = be32(e + 8); pix_off = be32(e + 12);
				big_off = be32(e + 16); big_w = (int) be16(e + 20); big_h = (int) be16(e + 22);
				break;
			}
		}
	}
	alignas(16) static uint16_t pal[256];
	uint8 pb[512];
	if (!w || !ht || SDL_RWseek(f, pal_off, RW_SEEK_SET) < 0 || SDL_RWread(f, pb, 1, 512) != 512) { SDL_RWclose(f); return; }
	for (int k = 0; k < 256; k++) pal[k] = (uint16_t) be16(pb + 2 * k);

	// the area pictures are shown in: 88% of the 320x240 screen, centred
	// (tools/bake_chapters.py shrinks them to match), so text near their
	// edges stays inside what the TV shows; bigger ones scroll within it
	uint8 *big = nullptr;
	if (big_off && !n64_low_ram && (big = (uint8 *) memalign(16, (size_t) big_w * big_h))) {
		const size_t bytes = (size_t) big_w * big_h;
		size_t got = 0;
		SDL_RWseek(f, big_off, RW_SEEK_SET);
		while (got < bytes) {	// (in pieces: the music plays on)
			const size_t n = std::min(bytes - got, (size_t) 65536);
			if (SDL_RWread(f, big + got, 1, n) != n) break;
			got += n;
			Music::instance()->Idle();
		}
		if (got == bytes && sdl_n64_big_screen()) {
			data_cache_hit_writeback(big, (unsigned long) bytes);
			data_cache_hit_writeback(pal, sizeof pal);
			w = big_w; ht = big_h;
		} else { free(big); big = nullptr; sdl_n64_menu_screen_done(); }
	}
	const int W = big ? big_w : 282, H = big ? big_w * 3 / 4 : 212;	// (the big one: as wide as it was made, black round it)
	// 8 MB, before a game's first level: the menu, faded out, still has its pictures and
	// 640x480 screen, and after a few games what's free beside them can be all small
	// pieces: the terminal's buffer didn't fit and the game stopped. So they go now, not
	// just after this (new game). (Later levels: that buffer's there, and they're long gone)
	// (4 MB too: the console stopped there, 66 KB wanted, 415 KB free in small pieces, after a
	// few games and the Cheats screen, while two menu pictures, 300 KB, were still held)
	if (!big && !Term_Buffer) n64_release_menu_buffers();
	if (!big) n64_ensure_term_buffer();
	uint8 *buf = big ? big : Term_Buffer ? (uint8 *) Term_Buffer->pixels : nullptr;
	const size_t cap = Term_Buffer ? (size_t) Term_Buffer->pitch * Term_Buffer->h : 0;
	const bool whole = big || (size_t) w * ht <= cap;                         // fits: read once
	const bool stream = !whole && w <= W && (size_t) w * H <= cap;    // tall: a screenful at a time
	if (!buf || (!whole && !stream)) { SDL_RWclose(f); return; }
	if (whole && !big) {
		SDL_RWseek(f, pix_off, RW_SEEK_SET);
		if (SDL_RWread(f, buf, 1, (size_t) w * ht) != (size_t) w * ht) { SDL_RWclose(f); return; }
	}

	// the sound, streamed from rom:/Chapter<id>.wav by the music player
	Music::Slot *slot = nullptr;
	if (flags & 1) {
		char name[32];
		snprintf(name, sizeof name, "Chapter%d.wav", id);
		FileSpecifier fs;
		if (fs.SetNameWithPath(name)) {
			// (a level change takes the music player's extra slots away: a slot from
			// an earlier chapter is gone, and every chapter after the first was silent)
			if (n64_chapter_slot && !Music::instance()->GetSlot(*n64_chapter_slot)) n64_chapter_slot.reset();
			if (!n64_chapter_slot) {
				MusicParameters mp;
				mp.volume = 1.f; mp.loop = false;
				n64_chapter_slot = Music::instance()->Add(mp, &fs);
				slot = n64_chapter_slot ? Music::instance()->GetSlot(*n64_chapter_slot) : nullptr;
			} else if ((slot = Music::instance()->GetSlot(*n64_chapter_slot))) {
				slot->Close();
				if (!slot->Open(&fs)) slot = nullptr;
			}
			if (slot) slot->Play();
		}
	}

	const int vw = std::min(w, W), vh = std::min(ht, H);
	const int max_sx = std::max(w - W, 0), max_sy = std::max(ht - H, 0);
	int loaded_sy = -1;
	auto frame = [&](int sx, int sy, int level) {
		const uint8 *p;
		if (whole)
			p = buf + (size_t) sy * w + sx;
		else {
			if (sy != loaded_sy) {
				SDL_RWseek(f, pix_off + (uint32) sy * w, RW_SEEK_SET);
				SDL_RWread(f, buf, 1, (size_t) w * vh);
				loaded_sy = sy;
			}
			p = buf + sx;
		}
		if (big) sdl_n64_show_big_ci8(p, w, vw, vh, pal, level);
		else sdl_n64_show_ci8(p, w, vw, vh, pal, level);
		Music::instance()->Idle();
	};
	auto pressed = []() {
		SDL_Event e;
		bool any = false;
		while (SDL_PollEvent(&e))
			if (e.type == SDL_CONTROLLERBUTTONDOWN || e.type == SDL_KEYDOWN || e.type == SDL_MOUSEBUTTONDOWN) any = true;
		return any;
	};
	SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);

	// fade in (1 s), scroll if it's bigger than the screen (as the original:
	// 20 pixels a second at full size, half that for text), then wait for a
	// button (10 s at most, or for ever for text), and fade out (0.5 s)
	const uint64_t t0 = machine_tick_count();
	for (uint64_t now; (now = machine_tick_count()) - t0 < MACHINE_TICKS_PER_SECOND; )
		frame(0, 0, (int) ((now - t0) * 256 / MACHINE_TICKS_PER_SECOND));
	int sx = 0, sy = 0;
	bool skip = false;
	if (max_sx || max_sy) {
		const uint64_t s0 = machine_tick_count();
		const uint32 per_px = (uint32) (text_block ? 4 : 2) * (MACHINE_TICKS_PER_SECOND / 20) / (big ? 2 : 1);   // half-size pixels (full-size ones at 640x480)
		while (!skip) {
			const int d = (int) ((machine_tick_count() - s0) / per_px);
			sx = std::min(d, max_sx); sy = std::min(d, max_sy);
			frame(sx, sy, 256);
			if ((!max_sx || sx == max_sx) && (!max_sy || sy == max_sy)) break;
			skip = pressed();
		}
	}
	if (!skip) {
		const uint64_t w0 = machine_tick_count();
		while (text_block || machine_tick_count() - w0 < 10 * MACHINE_TICKS_PER_SECOND) {
			frame(sx, sy, 256);
			if (pressed()) break;
		}
	}
	const uint64_t f0 = machine_tick_count();
	if (slot) slot->Fade(0, MACHINE_TICKS_PER_SECOND / 2, MusicPlayer::FadeType::Linear);
	for (uint64_t now; (now = machine_tick_count()) - f0 < MACHINE_TICKS_PER_SECOND / 2; )
		frame(sx, sy, 256 - (int) ((now - f0) * 512 / MACHINE_TICKS_PER_SECOND));
	frame(sx, sy, 0);
	if (slot) slot->Close();
	SDL_RWclose(f);
	free(big);
}
#endif

static void try_and_display_chapter_screen(
	short level,
	bool interface_table_is_valid,
	bool text_block)
{
	if (Movie::instance()->IsRecording() || !shell_options.replay_directory.empty())
		return;
#ifdef A1_N64
	{	// the menus' full-size picture buffers belong to the level once a game
		// starts, so chapter screens are made at build time and shown from
		// the terminal's buffer instead (n64_chapter_screen)
		const short pict = get_screen_data(_display_chapter_heading)->screen_base + level;
		const short existing_state = game_state.state;
		game_state.state = _display_chapter_heading;
		Music::instance()->StopInGameMusic();
		SoundManager::instance()->StopAllSounds();
		n64_chapter_screen(pict, text_block);
		if (n64_low_ram) { extern void n64_release_term_buffer(); n64_release_term_buffer(); }	// (4 MB: its buffer given back before the level loads)
		game_state.state = existing_state;
		return;
	}
#endif
	
	short pict_resource_number = get_screen_data(_display_chapter_heading)->screen_base + level;
	/* If the picture exists... */
	if (scenario_picture_exists(pict_resource_number))
	{
		short existing_state= game_state.state;
		game_state.state= _display_chapter_heading;

		Music::instance()->StopInGameMusic();
		SoundManager::instance()->StopAllSounds();
		
		/* This will NOT work if the initial level entered has a chapter screen, which is why */
		/*  we perform this check. (The interface_color_table is not valid...) */
		if(interface_table_is_valid)
		{
			full_fade(_cinematic_fade_out, interface_color_table);
			paint_window_black();
		}

		change_screen_mode(_screentype_chapter);
		
		/* Fade the screen to black.. */
		assert(!current_picture_clut);
		current_picture_clut= calculate_picture_clut(CLUTSource_Scenario,pict_resource_number);
		current_picture_clut_depth= interface_bit_depth;
		
		if (current_picture_clut)
		{
			LoadedResource SoundRsrc;

			/* slam the entire clut to black, now. */
			if (interface_bit_depth==8) 
			{
				assert_world_color_table(current_picture_clut, (struct color_table *) NULL);
			}
			full_fade(_start_cinematic_fade_in, current_picture_clut);

			/* Draw the picture */
			draw_full_screen_pict_resource_from_scenario(pict_resource_number);
			draw_intro_screen();

			std::shared_ptr<SoundPlayer> soundPlayer;
			if (get_sound_resource_from_scenario(pict_resource_number,SoundRsrc))
			{
				_fixed pitch = (shapes_file_is_m1() && level == 101) ? _m1_high_frequency : _normal_frequency;
				SoundParameters parameters;
				parameters.pitch = pitch * 1.f / _normal_frequency;
				soundPlayer = SoundManager::instance()->PlaySound(SoundRsrc, parameters);
			}
			
			/* Fade in.... */
			assert(current_picture_clut);	
			full_fade(_long_cinematic_fade_in, current_picture_clut);
			
			scroll_full_screen_pict_resource_from_scenario(pict_resource_number, text_block);

			wait_for_click_or_keypress(text_block ? -1 : 10*MACHINE_TICKS_PER_SECOND);
			
			/* Fade out! (Pray) */
			interface_fade_out(pict_resource_number, false);
			
			if (soundPlayer) soundPlayer->AskStop();
		}
		game_state.state= existing_state;
	}
}

/* ------------ interface fade code */
/* Be aware that we could try to change bit depths before a fade is completed. */
static void start_interface_fade(
	short type,
	struct color_table *original_color_table)
{
	hide_cursor();
	assert(!interface_fade_in_progress);
	animated_color_table= new color_table;
	obj_copy(*animated_color_table, *original_color_table);

	if(animated_color_table)
	{
		interface_fade_in_progress= true;

		explicit_start_fade(type, original_color_table, animated_color_table);
	}
}

static void update_interface_fades(
	void)
{
	bool still_fading= false;
	
	if(interface_fade_in_progress)
	{
		N64_MARK('u');
		still_fading= update_fades();
		if(!still_fading)
		{
			stop_interface_fade();
		}
	}
}

void stop_interface_fade(
	void)
{
	if(interface_fade_in_progress)
	{
		stop_fade();
		interface_fade_in_progress= false;
		
		assert(animated_color_table);
		delete animated_color_table;

		if (interface_bit_depth==8) 
		{
			assert_world_color_table(current_picture_clut, (struct color_table *) NULL);
		}

		if(game_state.state==_display_main_menu)
		{
			/* This isn't a showcursor because of balancing problems (first time through..) */
			show_cursor();
		}
	}
}

/* Called right before we start a game.. */
void interface_fade_out(
	short pict_resource_number,
	bool fade_music)
{
	assert(current_picture_clut);
	if(current_picture_clut)
	{
		/* We have to check this because they could go into preferences and change on us, */
		/*  the evil swine. */
		if(current_picture_clut_depth != interface_bit_depth)
		{
			delete current_picture_clut;
			current_picture_clut= calculate_picture_clut(CLUTSource_Images,pict_resource_number);
			current_picture_clut_depth= interface_bit_depth;
		}
		
		hide_cursor();

		if(fade_music) 
			Music::instance()->Fade(0, MACHINE_TICKS_PER_SECOND/2, MusicPlayer::FadeType::Sinusoidal);

#ifdef A1_N64
		extern void n64_menu_spin_leaving(bool on);
		n64_menu_spin_leaving(true);	// (the menu's frames: the fade's only; after it, no full-bright frame of it flashing up)
#endif
		full_fade(_cinematic_fade_out, current_picture_clut);
		
		if(fade_music) 
		{
#ifdef A1_N64
			// Music::Idle() does nothing while the sound system is paused, so
			// this wait could spin forever; the fade itself takes 0.5 s.
			uint64_t give_up_at = machine_tick_count() + MACHINE_TICKS_PER_SECOND * 3 / 2;
			while(Music::instance()->Playing() && machine_tick_count() < give_up_at)
			{
				Music::instance()->Idle();
				SDL_PumpEvents();	// keeps audio and the watchdog going
			}
#else
			while(Music::instance()->Playing()) 
				Music::instance()->Idle();
#endif

			/* and give up the memory */
			Music::instance()->Pause();
		}

		paint_window_black();
		full_fade(_end_cinematic_fade_out, current_picture_clut);

		/* Hopefully we can do this here.. */
		delete current_picture_clut;
		current_picture_clut= NULL;
	}
}

static bool can_interface_fade_out(
	void)
{
	return (current_picture_clut==NULL) ? false : true;
}

bool interface_fade_finished(
	void)
{
	return fade_finished();
}


void do_preferences(void)
{
	struct screen_mode_data mode = graphics_preferences->screen_mode;

	force_system_colors(false);
	handle_preferences();

	if (mode.bit_depth != graphics_preferences->screen_mode.bit_depth) {
		paint_window_black();
		Screen::instance()->Initialize(&graphics_preferences->screen_mode);

		/* Re fade in, so that we get the proper colortable loaded.. */
		display_main_menu();
	} else if (memcmp(&mode, &graphics_preferences->screen_mode, sizeof(struct screen_mode_data)))
		change_screen_mode(&graphics_preferences->screen_mode, false);
}


/*
 *  Toggle system hotkeys
 */

void toggle_menus(bool game_started)
{
	// nothing to do
}


/*
 *  Update game window
 */

void update_game_window(void)
{
	switch(get_game_state()) {
		case _game_in_progress:
			update_screen_window();
			break;
			
		case _display_quit_screens:
		case _display_intro_screens_for_demo:
		case _display_intro_screens:
		case _display_chapter_heading:
		case _display_prologue:
		case _display_epilogue:
		case _display_credits:
		case _display_main_menu:
			update_interface_display();
			break;
			
		default:
			break;
	}
}


/*
 *  Exit networking
 */

void exit_networking(void)
{
#if !defined(DISABLE_NETWORKING)
	NetExit();
#endif // !defined(DISABLE_NETWORKING)
}


/*
 *  Show movie
 */

#ifdef A1_N64
// No movies on the N64 (no movie files in the ROM): pl_mpeg, the MPEG-1
// decoder Aleph One plays them with, left out (~27 KB of code, RAM on the N64)
void show_movie(short) {}
#else
static void audio_samples_decoder_callback(plm_t* mpeg, plm_samples_t* samples, void* userdata)
{
	auto& [mutex, audio_buffer] = *static_cast<std::tuple<SDL_mutex*, std::deque<float>*>*>(userdata);

	if (SDL_LockMutex(mutex) == 0)
	{
		audio_buffer->insert(audio_buffer->end(), samples->interleaved, samples->interleaved + samples->count * 2); //always work on stereo in interleaved mode
		SDL_UnlockMutex(mutex);
	}
}

static int audio_player_callback(uint8_t* data, uint32_t length, void* userdata)
{
	auto& [mutex, audio_buffer] = *static_cast<std::tuple<SDL_mutex*, std::deque<float>*>*>(userdata);

	if (audio_buffer->size() && SDL_LockMutex(mutex) == 0)
	{
		const auto samples_length = std::min(audio_buffer->size(), (size_t)length / sizeof(float));
		auto data_out = reinterpret_cast<float*>(data);

		for (auto i = 0; i < samples_length; i++) 
			data_out[i] = (*audio_buffer)[i];

		audio_buffer->erase(audio_buffer->begin(), audio_buffer->begin() + samples_length);
		SDL_UnlockMutex(mutex);
		return samples_length * sizeof(float);
	}

	return 0;
}

static void video_frame_decoder_callback(plm_t* mpeg, plm_frame_t* frame, void* userdata) 
{
	auto& [dimensions, surface, buffer, out_new_frame] = *static_cast<std::tuple<SDL_Rect, SDL_Surface*, std::vector<uint8>*, bool*>*>(userdata);

#ifdef HAVE_LIBYUV
	libyuv::I420Scale(frame->y.data, frame->y.width, frame->cb.data, frame->cb.width, frame->cr.data, frame->cr.width, frame->width, frame->height,
		buffer[0].data(), dimensions.w, buffer[1].data(), dimensions.w / 2, buffer[2].data(), dimensions.w / 2, dimensions.w, dimensions.h, libyuv::FilterMode::kFilterNone);

	if (PlatformIsLittleEndian())
		libyuv::I420ToABGR(buffer[0].data(), dimensions.w, buffer[1].data(), dimensions.w / 2, buffer[2].data(), dimensions.w / 2, (uint8_t*)surface->pixels, surface->pitch, dimensions.w, dimensions.h);
	else
		libyuv::I420ToRGBA(buffer[0].data(), dimensions.w, buffer[1].data(), dimensions.w / 2, buffer[2].data(), dimensions.w / 2, (uint8_t*)surface->pixels, surface->pitch, dimensions.w, dimensions.h);
#else
	plm_frame_to_rgba(frame, (uint8_t*)surface->pixels, surface->pitch);
#endif

	(*out_new_frame) = true;
}

void show_movie(short index)
{
	if (Movie::instance()->IsRecording() || !shell_options.replay_directory.empty())
		return;
	
	float PlaybackSize = 0;
	
	FileSpecifier IntroMovie;
	FileSpecifier *File = GetLevelMovie(PlaybackSize);

	if (!File && index == 0)
	{
		if (IntroMovie.SetNameWithPath(getcstr(temporary, strFILENAMES, filenameMOVIE)))
			File = &IntroMovie;
	}

	if (!File) return;

	change_screen_mode(_screentype_chapter);

	SoundManager::Pause pauseSoundManager;

	auto plm_context = plm_create_with_filename(File->GetPath());
	if (!plm_context) return;

#ifdef HAVE_LIBYUV
	SDL_Rect dst_rect = { 0, 0, 640, 480 };
#else
	SDL_Rect dst_rect = { 0, 0, plm_context->video_decoder->width, plm_context->video_decoder->height };
#endif

	auto vframe = PlatformIsLittleEndian() ? 
		SDL_CreateRGBSurface(SDL_SWSURFACE, dst_rect.w, dst_rect.h, 32, 0x000000ff, 0x0000ff00, 0x00ff0000, 0) :
		SDL_CreateRGBSurface(SDL_SWSURFACE, dst_rect.w, dst_rect.h, 32, 0xff000000, 0x00ff0000, 0x0000ff00, 0);

	if (!vframe)
	{
		plm_destroy(plm_context);
		return;
	}

	bool got_new_frame = false;
	std::vector<uint8> frame_buffers[3];
	frame_buffers[0].resize(dst_rect.w * dst_rect.h);
	frame_buffers[1].resize(dst_rect.w * dst_rect.h / 2);
	frame_buffers[2].resize(dst_rect.w * dst_rect.h / 2);

	auto callback_video_userdata = std::make_tuple(dst_rect, vframe, frame_buffers, &got_new_frame);
	plm_set_video_decode_callback(plm_context, video_frame_decoder_callback, &callback_video_userdata);

	SDL_mutex* audio_mutex = nullptr;
	std::deque<float> shared_audio_buffer;
	std::tuple<SDL_mutex*, std::deque<float>*> callback_audio_userdata;
	bool audio_playback = OpenALManager::Get();

	if (audio_playback)
	{
		if (plm_get_num_audio_streams(plm_context) == 0)
		{
			plm_probe(plm_context, 5000 * 1024); //on some video formats like VCDs, number of audio streams is not present in header
			audio_playback = plm_get_num_audio_streams(plm_context) > 0;
		}

		if (audio_playback)
		{
			audio_mutex = SDL_CreateMutex();
			callback_audio_userdata = std::make_tuple(audio_mutex, &shared_audio_buffer);
			plm_set_audio_lead_time(plm_context, 0.1); // we don't set as (sample size / sample rate) as recommended but set a fixed value to give a little bit more time to be sure audio does not underrun
			plm_set_audio_decode_callback(plm_context, audio_samples_decoder_callback, &callback_audio_userdata);
		}
	}

	plm_set_audio_enabled(plm_context, audio_playback);

#ifdef HAVE_OPENGL
	if (OGL_IsActive())
		OGL_ClearScreen();

	OGL_Blitter show_movie_blitter;
#endif

	if (audio_playback) OpenALManager::Get()->Start();

	bool done = false;
	auto last_rendered_time = machine_tick_count();
	std::shared_ptr<StreamPlayer> movie_audio_player;
	const auto framerate = plm_get_framerate(plm_context);

	while (!done)
	{
		SDL_Event event;
		while (SDL_PollEvent(&event))
		{
			switch (event.type) {
			case SDL_KEYDOWN:
			case SDL_MOUSEBUTTONDOWN:
			case SDL_CONTROLLERBUTTONDOWN:
				done = true;
				break;
			default:
				break;
			}
		}

		auto current_time = machine_tick_count();
		auto elapsed_time = current_time - last_rendered_time;
		last_rendered_time = current_time;
		plm_decode(plm_context, std::min(elapsed_time / 1000.0, 1.0 / framerate));
			
		if (audio_playback && (!movie_audio_player || !movie_audio_player->IsActive()))
		{
			movie_audio_player = OpenALManager::Get()->PlayStream(audio_player_callback, plm_get_samplerate(plm_context), true, AudioFormat::_32_float, &callback_audio_userdata);
		}

		if (got_new_frame)
		{
#ifdef HAVE_OPENGL
			if (OGL_IsActive())
			{
				OGL_Blitter::BoundScreen();
				show_movie_blitter.Load(*(vframe));
				show_movie_blitter.Draw(dst_rect);
				show_movie_blitter.Unload();
				MainScreenSwap();
			}
			else
#endif
			{
				SDL_BlitSurface(vframe, 0, MainScreenSurface(), &dst_rect);
				MainScreenUpdateRects(1, &dst_rect);
			}

			got_new_frame = false;
		}
		else if (plm_has_ended(plm_context))
			done = true;
		else
			sleep_for_machine_ticks(1);
	}

	if (audio_playback)
	{
		while (movie_audio_player && movie_audio_player->IsActive()) {
			sleep_for_machine_ticks(MACHINE_TICKS_PER_SECOND / 100);
		}

		OpenALManager::Get()->Stop();
		SDL_DestroyMutex(audio_mutex);
	}

	SDL_FreeSurface(vframe);
	plm_destroy(plm_context);
}

#endif


size_t should_restore_game_networked(FileSpecifier& file)
{
	// We return -1 (NONE) for "cancel", 0 for "not networked", and 1 for "networked".
#ifdef A1_N64
	return 0;	// single-player only: no "Resume as" dialog
#endif
	size_t theResult = saved_game_was_networked(file);
	if (theResult != UNONE)
		return theResult;
	
        dialog d;

	vertical_placer *placer = new vertical_placer;
	placer->dual_add(new w_title("RESUME GAME"), d);
	placer->add(new w_spacer, true);

	horizontal_placer *resume_as_placer = new horizontal_placer;
        w_toggle* theRestoreAsNetgameToggle = new w_toggle(dynamic_world->player_count > 1, 0);
        theRestoreAsNetgameToggle->set_labels_stringset(kSingleOrNetworkStringSetID);
	resume_as_placer->dual_add(theRestoreAsNetgameToggle->label("Resume as"), d);
	resume_as_placer->dual_add(theRestoreAsNetgameToggle, d);

	placer->add(resume_as_placer, true);
	
	placer->add(new w_spacer(), true);
	placer->add(new w_spacer(), true);

	horizontal_placer *button_placer = new horizontal_placer;
	button_placer->dual_add(new w_button("RESUME", dialog_ok, &d), d);
	button_placer->dual_add(new w_button("CANCEL", dialog_cancel, &d), d);

	placer->add(button_placer, true);


	d.set_widget_placer(placer);

        if(d.run() == 0)
        {
                theResult = theRestoreAsNetgameToggle->get_selection();
        }
        else
        {
                theResult = UNONE;
        }

        return theResult;
}
