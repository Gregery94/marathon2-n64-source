/*
GAME_WAD.C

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

Sunday, July 3, 1994 10:45:17 PM

Routines for loading an entire game.

Sunday, September 25, 1994 5:03:54 PM  (alain)
	call recalculate_redundant_endpoint_data() upon restoring saved game since
	the redundant data isn't saved.
Sunday, November 6, 1994 5:35:34 PM
	added support for the unified platforms/doors, cleaned up some old code of mine...
Saturday, August 26, 1995 2:28:56 PM
	made portable.

Jan 30, 2000 (Loren Petrich):
	Added some typecasts
	Removed some "static" declarations that conflict with "extern"

Feb 4, 2000 (Loren Petrich):
	Changed halt() to assert(false) for better debugging

Feb 6, 2000 (Loren Petrich):
	Added loading and saving of physics models in savegames and from map files

Feb 12, 2000 (Loren Petrich):
	Added MARATHON_INFINITY_DATA_VERSION where appropriate

Feb 14, 2000 (Loren Petrich):
	Added more Pfhorte-friendly error checking to reading in of
	map-info ('Minf') chunk; allowing it to be 2 bytes shorter.

Feb 17, 2000 (Loren Petrich):
	Hides cursor after warning user about loading non-Bungie map files
	(strERRORS, warningExternalMapsFile)

Feb 19, 2000 (Loren Petrich):
	Fixed off-by-one asserts in load_***() routines;

Feb 26, 2000 (Loren Petrich):
	Added chase-cam initialization

June 15, 2000 (Loren Petrich):
	Added supprt for Chris Pruett's Pfhortran

Aug 12, 2000 (Loren Petrich):
	Using object-oriented file handler

Aug 25, 2000 (Loren Petrich):
	Cleared errors (game_errors.c/h) produced by Pfhortran
	and by checking on a scenario's image files

Aug 28, 2000 (Loren Petrich):
	Started on using new pack/unpack routines

Nov 26, 2000 (Loren Petrich):
	Movied a RunLevelScript() before some other stuff, such as entering_map(),
	so that textures to be loaded can be specified before they actually get loaded.

Feb 15, 2002 (Br'fin (Jeremy Parsons)):
	Additional save data is now applied to the Temporary file instead of the original
	(Old level preview info is now saved under Macintosh again)
*/

// This needs to do the right thing on save game, which is storing the precalculated crap.

#ifdef A1_N64
#include <malloc.h>	// malloc_trim
#endif
#include "cseries.h"
#include <errno.h>

#include <string.h>
#include <stdlib.h>

#include "map.h"
#include "monsters.h"
#include "network.h"
#include "projectiles.h"
#include "effects.h"
#include "player.h"
#include "platforms.h"
#include "flood_map.h"
#include "scenery.h"
#include "lightsource.h"
#include "media.h"
#include "weapons.h"
#include "shell.h"
#include "preferences.h"
#include "FileHandler.h"

#include "editor.h"
#include "tags.h"
#include "wad.h"
#include "game_wad.h"
#include "interface.h"
#include "game_window.h"
#include "game_errors.h"
#include "computer_interface.h" // for loading/saving terminal state.
#include "images.h"
#include "shell.h"
#include "preferences.h"
#include "SoundManager.h"
#ifdef A1_N64
extern "C" void n64_hud_level_gone(void);	// sdl2-n64
extern "C" void n64_al_trim(void);	// al-n64
#endif
#include "Plugins.h"
#include "ephemera.h"
#include "SoundsPatch.h"

// LP change: added chase-cam init and render allocation
#include "ChaseCam.h"
#include "render.h"

#include "XML_LevelScript.h"

// For packing and unpacking some of the stuff
#include "Packing.h"

#include "motion_sensor.h"	// ZZZ for reset_motion_sensor()

#include "Music.h"

// unify the save game code into one structure.

/* -------- local globals */
FileSpecifier MapFileSpec;
static bool file_is_set= false;

static vector<polygon_data> PolygonListCopy;
static vector<platform_data> PlatformListCopy;

// The following local globals are for handling games that need to be restored.
struct revert_game_info
{
	bool game_is_from_disk;
	struct game_data game_information;
	struct player_start_data player_start;
	struct entry_point entry_point;
	FileSpecifier SavedGame;
};
static struct revert_game_info revert_game_data;

/* -------- static functions */
static void scan_and_add_scenery(void);
static void complete_restoring_level(struct wad_data *wad);
static void load_redundant_map_data(short *redundant_data, size_t count);
static void allocate_map_structure_for_map(struct wad_data *wad);
static wad_data *build_export_wad(wad_header *header, int32 *length);
static struct wad_data *build_save_game_wad(struct wad_header *header, int32 *length);
#ifdef A1_N64
extern int n64_monsters_top, n64_objects_top;	// monsters.cpp, map.cpp: the last slots in use
static bool n64_write_save_game_wad(OpenedFile &file, struct wad_header *header, int32 offset, int32 *length);
#endif

#ifdef A1_N64
#include <algorithm>
#include <vector>
#ifdef A1_N64
#include "n64_survival.h"	// N64: Survival (src/survival_n64.cpp)
#include "n64_new_game_plus.h"	// N64: New Game + (src/new_game_plus_n64.cpp)
#endif
// Saved games on the N64 have to fit in 128 KB of FlashRAM, and most of a
// save is the level's unchanging geometry. So each part (tag) of the save
// that the original level also has, at the same length, is XORed with the
// level's copy: unchanged bytes become zeros, which compress to almost
// nothing. An 'N64x' tag records the level and the tags; loading XORs them
// with the level again, which restores them exactly.
#define N64_DELTA_TAG FOUR_CHARS_TO_INT('N','6','4','x')
static FileSpecifier n64_delta_map;	// the scenario a save being loaded belongs to
static short n64_delta_level = NONE;	// ...and the level in it, if the save says

// Dying restarts the current level from its start, with the health, oxygen,
// items and weapons the player had on entering it (by teleport, a new game
// or loading a save). Kept in memory: reloading a save mid-game needs a
// ~210 KB block that the fragmented heap doesn't have.
static struct {
	bool valid;
	game_data gi;
	player_start_data start;
	struct entry_point entry;
	int16 energy, oxygen;
	int16 items[NUMBER_OF_ITEMS];
	uint8 weapons[SIZEOF_player_weapon_data];
} n64_level_start;
static bool n64_restarting = false;

void n64_snapshot_level_start()	// marathon2.cpp, entering_map
{
	if (n64_restarting || dynamic_world->player_count != 1) return;
	player_data *p = get_player_data(0);
	obj_clear(n64_level_start.start);
	n64_level_start.gi = dynamic_world->game_information;
	n64_level_start.start.team = p->team;
	n64_level_start.start.identifier = p->identifier;
	n64_level_start.start.color = p->color;
	strncpy(n64_level_start.start.name, p->name, MAXIMUM_PLAYER_START_NAME_LENGTH);
	obj_clear(n64_level_start.entry);
	n64_level_start.entry.level_number = dynamic_world->current_level_number;
	strncpy(n64_level_start.entry.level_name, static_world->level_name, sizeof n64_level_start.entry.level_name - 1);
	n64_level_start.energy = p->suit_energy;
	n64_level_start.oxygen = p->suit_oxygen;
	memcpy(n64_level_start.items, p->items, sizeof n64_level_start.items);
	pack_player_weapon_data(n64_level_start.weapons, 1);
	n64_level_start.valid = true;
}

bool n64_xor_wad_with_file_level(FileSpecifier& File, short index, struct wad_data *wad,
	std::vector<uint32> *done, const std::vector<uint32> *only);	// wad.cpp
static bool n64_xor_with_level(wad_data *wad, FileSpecifier &map, short level,
	std::vector<uint32> *done, const std::vector<uint32> *only)
{
	return n64_xor_wad_with_file_level(map, level, wad, done, only);
}
#endif

#ifdef A1_N64
extern bool n64_wad_late;	// wad.cpp: (Infinity, 4 MB) the level's big parts stay in the file, read as they're used
void n64_late_read(uint32 tag, int32 from, void *to, int32 length);
// a part's records unpacked: from memory, or (no data) from the file 64 at a time
template <class F> static void n64_unpack(uint32 tag, uint8 *data, size_t count, size_t size, F unpack)
{
	if (data) { unpack(data, 0, count); return; }
	std::vector<uint8> b(std::min<size_t>(count, 64) * size);
	for (size_t at = 0; at < count; at += 64)
	{
		const size_t n = std::min<size_t>(count - at, 64);
		n64_late_read(tag, (int32) (at * size), b.data(), (int32) (n * size));
		unpack(b.data(), at, n);
	}
}
static uint32 n64_map_this[4];	// this level's own counts, in the same order
uint32 n64_map_max_count(int k);	// (below: the biggest level's counts)
extern "C" int n64_low_ram;
#endif
static void allocate_map_for_counts(size_t polygon_count, size_t side_count,
	size_t endpoint_count, size_t line_count);
static void load_points(uint8 *points, size_t count);
static void load_lines(uint8 *lines, size_t count);
static void load_sides(uint8 *sides, size_t count, short version);
static void load_polygons(uint8 *polys, size_t count, short version);
static void load_lights(uint8 *_lights, size_t count, short version);
static void load_annotations(uint8 *annotations, size_t count);
static void load_objects(uint8 *map_objects, size_t count, short version);
static void load_media(uint8 *_medias, size_t count);
static void load_map_info(uint8 *map_info);
static void load_ambient_sound_images(uint8 *data, size_t count);
static void load_random_sound_images(uint8 *data, size_t count);
static void load_terminal_data(uint8 *data, size_t length);

/* Used _ONLY_ by game_wad.c internally and precalculate.c. */
// ZZZ: hmm, no longer true, now using when resuming a network saved-game... hope that's ok?...
//static bool process_map_wad(struct wad_data *wad, bool restoring_game, short version);

/* Final three calls, must be in this order! */
static void recalculate_redundant_map(void);
static void scan_and_add_platforms(uint8 *platform_static_data, size_t count, short version);
static void complete_loading_level(short *_map_indexes, size_t map_index_count, 
	uint8 *_platform_data, size_t platform_data_count,
	uint8 *actual_platform_data, size_t actual_platform_data_count, short version);

static uint8 *unpack_directory_data(uint8 *Stream, directory_data *Objects, size_t Count);
//static uint8 *pack_directory_data(uint8 *Stream, directory_data *Objects, int Count);

/* ------------------------ Net functions */
int32 get_net_map_data_length(
	void *data) 
{
	return get_flat_data_length(data);
}

/* Note that this frees it as well */
bool process_net_map_data(
	void *data) 
{
	struct wad_header header;
	struct wad_data *wad;
	bool success= false;
	
	wad= inflate_flat_data(data, &header);
	if(wad)
	{
		success= process_map_wad(wad, false, header.data_version);
		free_wad(wad); /* Note that the flat data points into the wad. */
	}
	
	return success;
}

/* This will have to do some interesting voodoo with union wads, methinks */
void *get_map_for_net_transfer(
	struct entry_point *entry)
{
	assert(file_is_set);
	
	/* false means don't use union maps.. */
	return get_flat_data(MapFileSpec, false, entry->level_number);
}

/* ---------------------- End Net Functions ----------- */

/* This takes a cstring */
void set_map_file(FileSpecifier& File, bool loadScripts)
{
	// Do whatever parameter restoration is specified before changing the file
	if (file_is_set) RunRestorationScript();

	MapFileSpec = File;
	set_scenario_images_file(File);
	file_is_set = true;

	Plugins::instance()->set_map_checksum(get_current_map_checksum());
	
	// Only need to do this here
	if(loadScripts) LoadLevelScripts(File);

	// Don't care whether there was an error when checking on the file's scenario images
	clear_game_error();
}

/* Set to the default map.. (Only if no map doubleclicked upon on startup.. */
void set_to_default_map(
	void)
{
	FileSpecifier NewMapFile;
	
	get_default_map_spec(NewMapFile);
	set_map_file(NewMapFile);
}

/* Return true if it finds the file, and it sets the mapfile to that file. */
/* Otherwise it returns false, meaning that we need have the file sent to us. */
bool use_map_file(
	uint32 checksum)
{
	FileSpecifier File;
	bool success= false;

	if (file_is_set && get_current_map_checksum() == checksum)
	{
		success = true;
	}
	else if(find_wad_file_that_has_checksum(File, _typecode_scenario, strPATHS, checksum))
	{
		set_map_file(File);
		success= true;
	}

	return success;
}

dynamic_data get_dynamic_data_from_save(FileSpecifier& File)
{
	OpenedFile MapFile;
	dynamic_data dynamic_data_return;
#ifdef A1_N64
	obj_clear(dynamic_data_return);	// (no memory to read it: not whatever was there)
#endif

	if (open_wad_file_for_reading(File, MapFile))
	{
		wad_header header;
		if (read_wad_header(MapFile, &header))
		{
#if defined(N64_GAME_INF) || defined(N64_GAME_M2)
			n64_wad_late = n64_low_ram;	// (its big parts, up to 440 KB, aren't wanted here)
#endif
			auto wad = read_indexed_wad_from_file(MapFile, &header, 0, true);
#if defined(N64_GAME_INF) || defined(N64_GAME_M2)
			n64_wad_late = false;
#endif
			if (wad)
			{
				bool result = get_dynamic_data_from_wad(wad, &dynamic_data_return);
				assert(result);
				free_wad(wad);
			}
		}

		close_wad_file(MapFile);
	}

	return dynamic_data_return;
}

#ifdef A1_N64
unsigned n64_map_ms[4];	// map step: level script, save header, reading the level, setting it up
#define N64_T0() uint64_t n64_t = machine_tick_count()
#define N64_T(i) do { uint64_t n64_now = machine_tick_count(); n64_map_ms[i] += (unsigned) (n64_now - n64_t); n64_t = n64_now; } while (0)
#endif
bool load_level_from_map(
	short level_index)
{
	OpenedFile OFile;
	struct wad_header header;
	struct wad_data *wad;
	short index_to_load;
	bool restoring_game= false;

	if(file_is_set)
	{
		/* Determine what we are trying to do.. */
		if(level_index==NONE)
		{
			restoring_game= true;
			index_to_load= 0; /* Saved games are always index 0 */
		} else {
			index_to_load= level_index;
		}
		
		OpenedFile MapFile;
#ifdef A1_N64
		N64_T0();
#endif
		if (open_wad_file_for_reading(MapFileSpec,MapFile))
		{
			/* Read the file */
			if(read_wad_header(MapFile, &header))
			{
				if(index_to_load>=0 && index_to_load<header.wad_count)
				{
                        
#if defined(N64_GAME_INF) || defined(N64_GAME_M2)
					n64_wad_late = n64_low_ram;	// (Marathon 2 too: after a few levels there wasn't always a piece big enough for a map's sides)
#endif
					wad= read_indexed_wad_from_file(MapFile, &header, index_to_load, true);
#ifdef A1_N64
					n64_wad_late = false;
					n64_delta_level = NONE;
					if (wad && restoring_game)
					{	// undo the N64 save's XOR with the original level (see n64_xor_with_level)
						size_t mlen = 0;
						uint8 *m = (uint8 *) extract_type_from_wad(wad, N64_DELTA_TAG, &mlen);
						if (m && mlen >= 2)
						{
							short level = (short) ((m[0] << 8) | m[1]);
							n64_delta_level = level;
							std::vector<uint32> tags;
							for (size_t k = 2; k + 4 <= mlen; k += 4)
								tags.push_back(((uint32) m[k] << 24) | ((uint32) m[k + 1] << 16) | ((uint32) m[k + 2] << 8) | m[k + 3]);
							if (!n64_xor_with_level(wad, n64_delta_map, level, nullptr, &tags))
							{
								free_wad(wad);
								wad = nullptr;
								set_game_error(gameError, errUnknownWadVersion);
							}
						}
					}
#endif
#ifdef A1_N64
					N64_T(2);
#endif
#ifdef A1_N64
					if (!wad && !error_pending())
						set_game_error(systemError, ENOMEM);	// out of memory: don't carry on in the old level
#endif
					if (wad)
					{
						/* Process everything... */
						process_map_wad(wad, restoring_game, header.data_version);
#ifdef A1_N64
						N64_T(3);
#endif
		
						/* Nuke our memory... */
						free_wad(wad);
					} else {
						// error code has been set...
					}
				} else {
					set_game_error(gameError, errWadIndexOutOfRange);
				}
			} else {
				// error code has been set...
			}
		
			/* Close the file.. */
			close_wad_file(MapFile);
		} else {
			// error code has been set..
		}
	} else {
		set_game_error(gameError, errMapFileNotSet);
	}

	/* ... and bail */
	return (!error_pending());
}

// keep these around for level export
static std::vector<static_platform_data> static_platforms;

extern bool ok_to_reset_scenery_solidity;

/* Hopefully this is in the correct order of initialization... */
/* This sucks, beavis. */
void complete_loading_level(
	short *_map_indexes,
	size_t map_index_count,
	uint8 *_platform_data,
	size_t platform_data_count,
	uint8 *actual_platform_data,
	size_t actual_platform_data_count,
	short version)
{
	/* Scan, add the doors, recalculate, and generally tie up all loose ends */
	/* Recalculate the redundant data.. */
	load_redundant_map_data(_map_indexes, map_index_count);

	static_platforms.clear();

	/* Add the platforms. */
	if(_platform_data || (_platform_data==NULL && actual_platform_data==NULL))
	{
		scan_and_add_platforms(_platform_data, platform_data_count, version);
	} else {
		assert(actual_platform_data);
		PlatformList.resize(actual_platform_data_count);
		unpack_platform_data(actual_platform_data,platforms,actual_platform_data_count);
		assert(actual_platform_data_count == static_cast<size_t>(static_cast<int16>(actual_platform_data_count)));
		assert(0 <= static_cast<int16>(actual_platform_data_count));
		dynamic_world->platform_count= static_cast<int16>(actual_platform_data_count);
	}

	scan_and_add_scenery();
	ok_to_reset_scenery_solidity = true;
	
	/* Gotta do this after recalculate redundant.. */
	if(version==MARATHON_ONE_DATA_VERSION)
	{
		short loop;
		
		for(loop= 0; loop<dynamic_world->side_count; ++loop)
		{
			guess_side_lightsource_indexes(loop);
			if (static_world->environment_flags&_environment_vacuum)
			{
				side_data *side= get_side_data(loop);
				if (side->flags&_side_is_control_panel)
					side->flags |= _side_is_m1_lighted_switch;
			}
		}
	}
}

/* Call with location of NULL to get the number of start locations for a */
/* given team or player */
short get_player_starting_location_and_facing(
	short team, 
	short index, 
	struct object_location *location)
{
	short ii;
	struct map_object *saved_object;
	short count= 0;
	bool done= false;
	
	saved_object= saved_objects;
	for(ii=0; !done && ii<dynamic_world->initial_objects_count; ++ii)
	{
		if(saved_object->type==_saved_player)
		{
			/* index=NONE means use any starting location */
			if(saved_object->index==team || team==NONE)
			{
				if(location && count==index)
				{
					location->p= saved_object->location;
					location->polygon_index= saved_object->polygon_index;
					location->yaw= saved_object->facing;
					location->pitch= 0;
					location->flags= saved_object->flags;
					done= true;
				}
				count++;
			}
		}
		++saved_object;
	}
	
	/* If they asked for a valid location, make sure that we gave them one */
	if(location) vassert(done, csprintf(temporary, "Tried to place: %d only %d starting pts.", index, count));
	
	return count;
}

uint32 get_current_map_checksum(
	void)
{
	// fileref file_handle;
	struct wad_header header;

	assert(file_is_set);
	OpenedFile MapFile;
	open_wad_file_for_reading(MapFileSpec, MapFile);
	assert(MapFile.IsOpen());

	/* Read the file */
	read_wad_header(MapFile, &header);
	
	/* Close the file.. */
	close_wad_file(MapFile);	
	
	return header.checksum;
}

static void create_players_for_new_game(short number_of_players, player_start_data* player_start_information)
{
	const short intended_local_player_index = game_is_networked ? NetGetLocalPlayerIndex() : 0;

	/* Initialize the players-> note there may be more than one player in a */
	/* non-network game, for playback.. */
	for (int i = 0; i < number_of_players; ++i)
	{
		new_player_flags flags = (i == intended_local_player_index ? new_player_make_local_and_current : 0);
		auto player_index = new_player(player_start_information[i].team,
			player_start_information[i].color, player_start_information[i].identifier, flags);
		assert(player_index == i);

		/* Now copy in the name of the player.. */
		assert(strlen(player_start_information[i].name) <= MAXIMUM_PLAYER_NAME_LENGTH);
		strncpy(players[i].name, player_start_information[i].name, MAXIMUM_PLAYER_NAME_LENGTH + 1);
	}
}

// ZZZ: split this out from new_game for sharing
void set_saved_game_name_to_default()
{
	revert_game_data.SavedGame.SetToSavedGamesDir();
	revert_game_data.SavedGame += getcstr(temporary, strFILENAMES, filenameDEFAULT_SAVE_GAME);
}

extern void ResetPassedLua();

bool new_game(
	short number_of_players, 
	bool network,
	struct game_data *game_information,
	struct player_start_data *player_start_information,
	struct entry_point *entry_point)
{
	assert(!network || number_of_players == NetGetNumberOfPlayers());
		
	bool success= true;

	ResetPassedLua();

	/* Make sure our code is synchronized.. */
	assert(MAXIMUM_PLAYER_START_NAME_LENGTH==MAXIMUM_PLAYER_NAME_LENGTH);

	/* Initialize the global network going flag... */
	game_is_networked= network;
	
	/* If we want to save it, this is an untitled map.. */
        set_saved_game_name_to_default();

	/* Set the random seed. */
	set_random_seed(game_information->initial_random_seed);

	/* Initialize the players to a known state. This must be done before goto_level */
	/*  because it sets dynamic_world->player_count to 0, which is crucial for when */
	/*  I try to recreate the players... */
	initialize_map_for_new_game(); // memsets dynamic_world to 0

	/* Copy the game data into the dynamic_world */
	/* ajr-this used to be done only when we successfully loaded the map. however, goto_level
	 * will place the initial monsters on a level, which calls new_monster, which relies
	 * on this information being setup properly, so we do it here instead. */
	obj_copy(dynamic_world->game_information, *game_information);

	/* Load the level */	
	assert(file_is_set);
	success= goto_level(entry_point, number_of_players, player_start_information);
	/* If we were able to load the map... */
	if(success)
	{
		if (!film_profile.network_items)
		{
			create_players_for_new_game(number_of_players, player_start_information);
		}

		/* we need to alert the function that reverts the game of the game setup so that
		 * new game can be called if the user wants to revert later.
		 */
		setup_revert_game_info(game_information, player_start_information, entry_point);
		
		// Reset the player queues (done here and in load_game)
		reset_action_queues();
		
		/* Load the collections */
		/* entering map might fail if NetSync() fails.. */
		success= entering_map(false);
		
                // ZZZ: set motion sensor to sane state - needs to come after entering_map() (which calls load_collections())
                reset_motion_sensor(current_player_index);
	}
	
	// LP change: adding chase-cam initialization
	ChaseCam_Initialize();

	return success;
}

bool get_indexed_entry_point(
	struct entry_point *entry_point, 
	short *index, 
	int32 type)
{
	short actual_index;
	
	// Open map file
	assert(file_is_set);
	OpenedFile MapFile;
	if (!open_wad_file_for_reading(MapFileSpec,MapFile))
		return false;

	// Read header
	wad_header header;
	if (!read_wad_header(MapFile, &header)) {
		close_wad_file(MapFile);
		return false;
	}
    
	bool success = false;
	if (header.application_specific_directory_data_size == SIZEOF_directory_data)
	{

		// New style wad
		void *total_directory_data= read_directory_data(MapFile, &header);

		assert(total_directory_data);
		for(actual_index= *index; actual_index<header.wad_count; ++actual_index)
		{
			uint8 *p = (uint8 *)get_indexed_directory_data(&header, actual_index, total_directory_data);
			directory_data directory;
			unpack_directory_data(p, &directory, 1);

			/* Find the flags that match.. */
			if(directory.entry_point_flags & type)
			{
				/* This one is valid! */
				entry_point->level_number= actual_index;
				strncpy(entry_point->level_name, directory.level_name, 66);
			
				*index= actual_index+1;
				success= true;
				break; /* Out of the for loop */
			}
		}
		free(total_directory_data);

	} else {

		// Old style wad, find the index
		for(actual_index= *index; !success && actual_index<header.wad_count; ++actual_index)
		{
			struct wad_data *wad;

			/* Read the file */
			wad= read_indexed_wad_from_file(MapFile, &header, actual_index, true);
			if (wad)
			{
				/* IF this has the proper type.. */
				size_t length;
				uint8 *p = (uint8 *)extract_type_from_wad(wad, MAP_INFO_TAG, &length);
				assert(length == SIZEOF_static_data);
				static_data map_info;
				unpack_static_data(p, &map_info, 1);

				// single-player Marathon 1 levels aren't always marked
				if (header.data_version == MARATHON_ONE_DATA_VERSION &&
				    map_info.entry_point_flags == 0)
					map_info.entry_point_flags = _single_player_entry_point;

				// Marathon 1 handled (then-unused) coop flag differently
				if (header.data_version == MARATHON_ONE_DATA_VERSION)
				{
					if (map_info.entry_point_flags & _single_player_entry_point)
						map_info.entry_point_flags |= _multiplayer_cooperative_entry_point;
					if (map_info.entry_point_flags & _multiplayer_carnage_entry_point)
						map_info.entry_point_flags &= ~_multiplayer_cooperative_entry_point;
				}

				if(map_info.entry_point_flags & type)
				{
					/* This one is valid! */
					entry_point->level_number= actual_index;
					assert(strlen(map_info.level_name)<LEVEL_NAME_LENGTH);
					strncpy(entry_point->level_name, map_info.level_name, 66);
		
					*index= actual_index+1;
					success= true;
				}
				
				free_wad(wad);
			}
		}
	}

	return success;
}

// Get vector of map entry points matching given type
bool get_entry_points(vector<entry_point> &vec, int32 type)
{
	vec.clear();

	// Open map file
	assert(file_is_set);
	OpenedFile MapFile;
	if (!open_wad_file_for_reading(MapFileSpec,MapFile))
		return false;

	// Read header
	wad_header header;
	if (!read_wad_header(MapFile, &header)) {
		close_wad_file(MapFile);
		return false;
	}

	bool success = false;
	if (header.application_specific_directory_data_size == SIZEOF_directory_data) {

		// New style wad, read directory data
		void *total_directory_data = read_directory_data(MapFile, &header);
		assert(total_directory_data);

		// Push matching directory entries into vector
		for (int i=0; i<header.wad_count; i++) {
			uint8 *p = (uint8 *)get_indexed_directory_data(&header, i, total_directory_data);
			directory_data directory;
			unpack_directory_data(p, &directory, 1);

			if (directory.entry_point_flags & type) {

				// This one is valid
				entry_point point;
				point.level_number = i;
				strncpy(point.level_name, directory.level_name, 66);
				vec.push_back(point);
				success = true;
			}
		}
		free(total_directory_data);

	} else {

		// Old style wad
		for (int i=0; i<header.wad_count; i++) {

			wad_data *wad = read_indexed_wad_from_file(MapFile, &header, i, true);
			if (!wad)
				continue;

			// Read map_info data
			size_t length;
			uint8 *p = (uint8 *)extract_type_from_wad(wad, MAP_INFO_TAG, &length);
			assert(length == SIZEOF_static_data);
			static_data map_info;
			unpack_static_data(p, &map_info, 1);

			// single-player Marathon 1 levels aren't always marked
			if (header.data_version == MARATHON_ONE_DATA_VERSION &&
			    map_info.entry_point_flags == 0)
				map_info.entry_point_flags = _single_player_entry_point;

			// Marathon 1 handled (then-unused) coop flag differently
			if (header.data_version == MARATHON_ONE_DATA_VERSION)
			{
				if (map_info.entry_point_flags & _single_player_entry_point)
					map_info.entry_point_flags |= _multiplayer_cooperative_entry_point;
				if (map_info.entry_point_flags & _multiplayer_carnage_entry_point)
					map_info.entry_point_flags &= ~_multiplayer_cooperative_entry_point;
			}

			if (map_info.entry_point_flags & type) {

				// This one is valid
				entry_point point;
				point.level_number = i;
				assert(strlen(map_info.level_name) < LEVEL_NAME_LENGTH);
				strncpy(point.level_name, map_info.level_name, 66);
				vec.push_back(point);
				success = true;
			}
				
			free_wad(wad);
		}
	}

	return success;
}

#ifdef A1_N64
// level select (sdl2-n64 pause menu): the scenario's single-player levels
static std::vector<entry_point> n64_levels;
static bool n64_levels_read = false;
extern "C" int n64_level_count(void)
{
	if (!n64_levels_read && file_is_set) {
		n64_levels_read = true;
		get_entry_points(n64_levels, _single_player_entry_point);
	}
	return (int) n64_levels.size();
}
extern "C" const char *n64_level_name(int i)
{
	return i >= 0 && i < (int) n64_levels.size() ? n64_levels[i].level_name : "";
}
extern "C" int n64_level_number(int i)
{
	return i >= 0 && i < (int) n64_levels.size() ? n64_levels[i].level_number : 0;
}
#endif

extern void LoadSoloLua();
extern void LoadReplayNetLua();
extern void LoadStatsLua();
extern void LoadAchievementsLua();
extern bool RunLuaScript();

/* This is called when the game level is changed somehow */
/* The only thing that has to be valid in the entry point is the level_index */

/* Returns a short that is an OSErr... */
#ifdef A1_N64
extern uint64_t n64_load_start;	// marathon2.cpp: load timing
#endif
bool goto_level(
	struct entry_point *entry, 
	short number_of_players,
	player_start_data* player_start_information)
{
#ifdef A1_N64
	n64_load_start = machine_tick_count();
	memset(n64_map_ms, 0, sizeof n64_map_ms);
	N64_T0();
#endif
	bool success= true;
	bool new_game = player_start_information;

	if(!new_game)
	{
		/* Clear the current map */
		leaving_map();

		// ghs: hack to get new MML-specified sounds loaded
		SoundManager::instance()->UnloadAllSounds();
	}
#ifdef A1_N64
	if (n64_low_ram)
	{	// 4 MB: what's still playing goes now (leaving_map only asks it to stop: up to 60 KB
		// were held while the next level loaded), and the HUD's text. Level 28 needs it all
		SoundManager::instance()->N64Forget();
		n64_al_trim();	// (each sound buffer kept its 4 KB for the next sound: 32 KB)
		n64_hud_level_gone();
	}
#endif
#ifdef A1_N64
	// The new level is read in one ~200 KB piece, which the old level's
	// graphics (memory in small pieces by now) can leave no room for: free
	// them first (entering_map loads the new level's). Also when restarting
	// a level after dying, which starts a "new game" on it.
	unload_all_collections();
	{
		extern void n64_rdp_textures_clear();
		n64_rdp_textures_clear();
		extern void n64_level_area_release();	// shapes.cpp: (4 MB) the last level's small records, given back before the map is read
		n64_level_area_release();
	}
	if (n64_low_ram)
	{	// 4 MB: the old level's smaller lists go before the new one is read
		// (the big four keep the room set aside for the biggest level:
		// allocate_map_for_counts)
		// The sprite cache too (112 KB; loading the graphics makes it again), after a
		// terminal's buffer that may sit in it
		extern void n64_release_term_buffer(), n64_sprite_stream_free();	// screen, Rasterizer_N64.cpp
		n64_release_term_buffer(); n64_sprite_stream_free();
		vector<int16>().swap(MapIndexList);
		vector<uint8>().swap(AutomapLineList);
		vector<uint8>().swap(AutomapPolygonList);
		vector<map_annotation>().swap(MapAnnotationList);
		vector<map_object>().swap(SavedObjectList);
		vector<ambient_sound_image_data>().swap(AmbientSoundImageList);
		vector<random_sound_image_data>().swap(RandomSoundImageList);
#ifdef N64_GAME_INF
		// (Infinity: the big four too, no room is kept for the biggest level: n64_map_max_count)
		vector<endpoint_data>().swap(EndpointList);
		vector<line_data>().swap(LineList);
		vector<side_data>().swap(SideList);
		vector<polygon_data>().swap(PolygonList);
		extern void n64_vis_forget();	// RenderVisTree.cpp
		n64_vis_forget();
#endif
		malloc_trim(0);	// (what's free at the heap's end isn't counted with what it hasn't claimed yet: big blocks were refused)
	}
#endif

	// LP: doing this here because level-specific MML may specify which level-specific
	// textures to load.
	ResetLevelScript();
	if (!game_is_networked || use_map_file(((game_info*)NetGetGameData())->parent_checksum))
	{
		RunLevelScript(entry->level_number);
	}
#ifdef A1_N64
	N64_T(0);
#endif

#if !defined(DISABLE_NETWORKING)
	/* If the game is networked, then I must call the network code to do the right */
	/* thing with the map.. */
	if(game_is_networked)
	{
		/* This function, if it is a server, calls get_map_for_net_transfer, and */
		/* then calls process_map_wad on it. Non-server receives the map and then */
		/* calls process_map_wad on it. */
		success= NetChangeMap(entry);
	} 
	else 
#endif // !defined(DISABLE_NETWORKING)
	{
		/* Load it and then rock.. */
		load_level_from_map(entry->level_number);
		if(error_pending()) success= false;
	}
	
	if (success)
	{
#ifdef A1_N64
		n64_new_game_plus_starts(entry->level_number);	// (before the player's put at one)
#endif
		// Being careful to carry over errors so that Pfhortran errors can be ignored
		short SavedType, SavedError = get_game_error(&SavedType);
		if (!game_is_networked && number_of_players == 1)
		{
			LoadSoloLua();
		}
		else if (!game_is_networked)
		{
			LoadReplayNetLua();
		}
		LoadAchievementsLua();
		LoadStatsLua();

		set_game_error(SavedType,SavedError);
		
		if (!new_game)
		{
			recreate_players_for_new_level();
		}
		else if (film_profile.network_items)
		{
			create_players_for_new_game(number_of_players, player_start_information);
		}
		
		/* Load the collections */
		dynamic_world->current_level_number= entry->level_number;

		// ghs: this runs very early now
		// we want to be before place_initial_objects, and
		// before MarkLuaCollections
		RunLuaScript();

#ifdef A1_N64
		// New Game +: always first, as a new game's are. entering_map loads the pictures of the kinds
		// that are there; placed after it, those the level doesn't have itself couldn't be seen
		const bool early_objects= film_profile.early_object_initialization || n64_new_game_plus();
#else
		const bool early_objects= film_profile.early_object_initialization;
#endif
		if (early_objects)
		{
#ifdef A1_N64
			n64_survival_level_setup();	// (before the level's objects: Survival places its own)
			n64_new_game_plus_moves();
#endif
			place_initial_objects();
#ifdef A1_N64
			n64_new_game_plus_items();
#endif
			initialize_control_panels_for_level();
		}

		if (!new_game) 
		{
			
			/* entering_map might fail if netsync fails, but we will have already displayed */
			/* the error.. */
			success= entering_map(false);
		}

		if (!early_objects && success)
		{
#ifdef A1_N64
			n64_survival_level_setup();
			n64_new_game_plus_moves();
#endif
			place_initial_objects();
#ifdef A1_N64
			n64_new_game_plus_items();
#endif
			initialize_control_panels_for_level();
		}
		
	}
	
//	if(!success) alert_user(fatalError, strERRORS, badReadMap, -1);
	
	/* We be done.. */
	return success;
}

/* -------------------- Private or map editor functions */
void allocate_map_for_counts(
	size_t polygon_count, 
	size_t side_count,
	size_t endpoint_count,
	size_t line_count)
{
	//long cumulative_length= 0;
	size_t automap_line_count, automap_polygon_count, map_index_count;
	// long automap_line_length, automap_polygon_length, map_index_length;

	/* Give the map indexes a whole bunch of memory (cause we can't calculate it) */
	// map_index_length= (polygon_count*32+1024)*sizeof(int16);
	map_index_count= (polygon_count*32+1024);
	
	/* Automap lines. */
	// automap_line_length= (line_count/8+((line_count%8)?1:0))*sizeof(byte);
	automap_line_count= (line_count/8+((line_count%8)?1:0));
	
	/* Automap Polygons */
	// automap_polygon_length= (polygon_count/8+((polygon_count%8)?1:0))*sizeof(byte);
	automap_polygon_count= (polygon_count/8+((polygon_count%8)?1:0));

	// cumulative_length+= polygon_count*sizeof(struct polygon_data);
	// cumulative_length+= side_count*sizeof(struct side_data);
	// cumulative_length+= endpoint_count*sizeof(struct endpoint_data);
	// cumulative_length+= line_count*sizeof(struct line_data);
	// cumulative_length+= map_index_length;
	// cumulative_length+= automap_line_length;
	// cumulative_length+= automap_polygon_length;

	/* Okay, we now have the length.  Allocate our block.. */
	// reallocate_map_structure_memory(cumulative_length);

	/* Tell the recalculation data how big it is.. */
	// set_map_index_buffer_size(map_index_length);

	/* Setup our pointers. */
	// map_polygons= (struct polygon_data *) get_map_structure_chunk(polygon_count*sizeof(struct polygon_data));
	// map_sides= (struct side_data *) get_map_structure_chunk(side_count*sizeof(struct side_data));
	// map_endpoints= (struct endpoint_data *) get_map_structure_chunk(endpoint_count*sizeof(struct endpoint_data));
	// map_lines= (struct line_data *) get_map_structure_chunk(line_count*sizeof(struct line_data));
	// map_indexes= (short *) get_map_structure_chunk(map_index_length);
	// automap_lines= (uint8 *) get_map_structure_chunk(automap_line_length);
	// automap_polygons= (uint8 *) get_map_structure_chunk(automap_polygon_length);
	
#ifdef A1_N64
	if (n64_low_ram)
	{	// 4 MB: room for the biggest level's map (tools/map_max.py), set aside
		// on the first level and kept: later levels reuse the same blocks,
		// so a level change needs no new unbroken memory for them
		n64_map_this[0] = endpoint_count; n64_map_this[1] = line_count; n64_map_this[2] = side_count; n64_map_this[3] = polygon_count;
		EndpointList.reserve(std::max<size_t>(endpoint_count, n64_map_max_count(0)));
		LineList.reserve(std::max<size_t>(line_count, n64_map_max_count(1)));
		SideList.reserve(std::max<size_t>(side_count, n64_map_max_count(2)));
		PolygonList.reserve(std::max<size_t>(polygon_count, n64_map_max_count(3)));
		extern void n64_vis_reserve();	// RenderVisTree.cpp: the renderer's copy of the rooms, likewise
		n64_vis_reserve();
	}
#endif
	// Most of the other stuff: reallocate here
	EndpointList.resize(endpoint_count);
	LineList.resize(line_count);
	SideList.resize(side_count);
	PolygonList.resize(polygon_count);
	AutomapLineList.resize(automap_line_count);
	AutomapPolygonList.resize(automap_polygon_count);
	
	// Map indexes: start off with none of them (of course),
	// but reserve a size equal to the map index length
	MapIndexList.clear();
	MapIndexList.reserve(map_index_count);
	dynamic_world->map_index_count= 0;
	
	// Stuff that needs the max number of polygons
	allocate_render_memory();
	allocate_flood_map_memory();
}

void load_points(
	uint8 *points,
	size_t count)
{
	size_t loop;
	
	// OK to modify input-data pointer since it's called by value
	for(loop=0; loop<count; ++loop)
	{
		world_point2d& vertex = map_endpoints[loop].vertex;
		StreamToValue(points,vertex.x);
		StreamToValue(points,vertex.y);
	}
	assert(count == static_cast<size_t>(static_cast<int16>(count)));
	assert(0 <= static_cast<int16>(count));
	dynamic_world->endpoint_count= static_cast<int16>(count);
}

void load_lines(
	uint8 *lines, 
	size_t count)
{
	// assert(count>=0 && count<=MAXIMUM_LINES_PER_MAP);
#ifdef A1_N64
	n64_unpack(LINE_TAG, lines, count, SIZEOF_line_data, [](uint8 *p, size_t at, size_t n) { unpack_line_data(p, map_lines + at, n); });
#else
	unpack_line_data(lines,map_lines,count);
#endif
	assert(count == static_cast<size_t>(static_cast<int16>(count)));
	assert(0 <= static_cast<int16>(count));
	dynamic_world->line_count= static_cast<int16>(count);
}

void load_sides(
	uint8 *sides, 
	size_t count,
	short version)
{
	size_t loop;

	// assert(count>=0 && count<=MAXIMUM_SIDES_PER_MAP);

#ifdef A1_N64
	n64_unpack(SIDE_TAG, sides, count, SIZEOF_side_data, [](uint8 *p, size_t at, size_t n) { unpack_side_data(p, map_sides + at, n); });
#else
	unpack_side_data(sides,map_sides,count);
#endif

	if (version == MARATHON_ONE_DATA_VERSION)
	{
		for (loop = 0; loop < count; ++loop)
		{
			// some editors set unused flags; clear them out
			static constexpr int m1_side_flags_mask = 0x0007;
			
			map_sides[loop].transparent_texture.texture= UNONE;
			map_sides[loop].ambient_delta= 0;
			map_sides[loop].flags &= m1_side_flags_mask;
			map_sides[loop].flags |= _side_item_is_optional;
		}
	}
	else
	{
		bool editor_set_unused_flags = false;
		for (loop = 0; loop < count; ++loop)
		{
			// some editors set unused flags; clear them out
			if (map_sides[loop].flags & _reserved_side_flag)
			{
				editor_set_unused_flags = true;
				break;
			}
		}
			
		if (editor_set_unused_flags)
		{
			for (loop = 0; loop < count; ++loop)
			{
				static constexpr int m2_side_flags_mask = 0x007f;
				map_sides[loop].flags &= m2_side_flags_mask;
			}
		}
	}

	assert(count == static_cast<size_t>(static_cast<int16>(count)));
	assert(0 <= static_cast<int16>(count));
	dynamic_world->side_count= static_cast<int16>(count);
}

void load_polygons(
	uint8 *polys, 
	size_t count,
	short version)
{
	size_t loop;

	// assert(count>=0 && count<=MAXIMUM_POLYGONS_PER_MAP);
	
#ifdef A1_N64
	n64_unpack(POLYGON_TAG, polys, count, SIZEOF_polygon_data, [](uint8 *p, size_t at, size_t n) { unpack_polygon_data(p, map_polygons + at, n); });
#else
	unpack_polygon_data(polys,map_polygons,count);
#endif
	assert(count == static_cast<size_t>(static_cast<int16>(count)));
	assert(0 <= static_cast<int16>(count));
	dynamic_world->polygon_count= static_cast<int16>(count);

	/* Allow for backward compatibility! */
	switch(version)
	{
		case MARATHON_ONE_DATA_VERSION:
			for(loop= 0; loop<count; ++loop)
			{
				map_polygons[loop].media_index= NONE;
				map_polygons[loop].floor_origin.x= map_polygons[loop].floor_origin.y= 0;
				map_polygons[loop].ceiling_origin.x= map_polygons[loop].ceiling_origin.y= 0;
                
                switch (map_polygons[loop].type)
                {
                    case _polygon_is_hill:
                        map_polygons[loop].type = _polygon_is_minor_ouch;
                        break;
                    case _polygon_is_base:
                        map_polygons[loop].type = _polygon_is_major_ouch;
                        break;
                    case _polygon_is_zone_border:
                        map_polygons[loop].type = _polygon_is_glue;
                        break;
                    case _polygon_is_goal:
                        map_polygons[loop].type = _polygon_is_glue_trigger;
                        break;
                    case _polygon_is_visible_monster_trigger:
                        map_polygons[loop].type = _polygon_is_superglue;
                        break;
                    case _polygon_is_invisible_monster_trigger:
                        map_polygons[loop].type = _polygon_must_be_explored;
                        break;
                    case _polygon_is_dual_monster_trigger:
                        map_polygons[loop].type = _polygon_is_automatic_exit;
                        break;
                }

				// this is set on some m1 maps, but it's unknown what the flag
				// does. Operating on the assumption that old m1 editors didn't
				// clear out flags, just unset the flag. Otherwise the map will
				// assert out later
				map_polygons[loop].flags &= ~POLYGON_IS_DETACHED_BIT;
			}
			break;
			
		case MARATHON_TWO_DATA_VERSION:
		// LP addition:
		case MARATHON_INFINITY_DATA_VERSION:
			break;
			
		default:
			assert(false);
			break;
	}
}

void load_lights(
	uint8 *_lights, 
	size_t count,
	short version)
{
	unsigned short loop, new_index;
	
	LightList.resize(count);
	objlist_clear(lights,count);
	// vassert(count>=0 && count<=MAXIMUM_LIGHTS_PER_MAP, csprintf(temporary, "Light count: %d vers: %d",
	//	count, version));
	
	old_light_data *OldLights;
	
	switch(version)
	{
	case MARATHON_ONE_DATA_VERSION: {
		
		// Unpack the old lights into a temporary array
		OldLights = new old_light_data[count];
		unpack_old_light_data(_lights,OldLights,count);
		
		old_light_data *OldLtPtr = OldLights;
		for(loop= 0; loop<count; ++loop, OldLtPtr++)
		{
			static_light_data TempLight;
			convert_old_light_data_to_new(&TempLight, OldLtPtr, 1);
			
			new_index = new_light(&TempLight);
			assert(new_index==loop);
		}
		delete []OldLights;
		break;			
	}
		
	case MARATHON_TWO_DATA_VERSION:
	case MARATHON_INFINITY_DATA_VERSION:
		// OK to modify the data pointer since it was passed by value
		for(loop= 0; loop<count; ++loop)
		{
			static_light_data TempLight;
			_lights = unpack_static_light_data(_lights, &TempLight, 1);
			
			new_index = new_light(&TempLight);
			assert(new_index==loop);
		}
		break;			
		
	default:
		assert(false);
		break;
	}
}

void load_annotations(
	uint8 *annotations, 
	size_t count)
{
	// assert(count>=0 && count<=MAXIMUM_ANNOTATIONS_PER_MAP);
	MapAnnotationList.resize(count);
	unpack_map_annotation(annotations,map_annotations,count);
	assert(count == static_cast<size_t>(static_cast<int16>(count)));
	assert(0 <= static_cast<int16>(count));
	dynamic_world->default_annotation_count= static_cast<int16>(count);
}

void load_objects(uint8 *map_objects, size_t count, short version)
{
	// assert(count>=0 && count<=MAXIMUM_SAVED_OBJECTS);
	SavedObjectList.resize(count);
        unpack_map_object(map_objects,saved_objects,count, version);
	assert(count == static_cast<size_t>(static_cast<int16>(count)));
	assert(0 <= static_cast<int16>(count));
	dynamic_world->initial_objects_count= static_cast<int16>(count);
}

void load_map_info(
	uint8 *map_info)
{
	unpack_static_data(map_info,static_world,1);
	static_world->ball_in_play = false;
}

void load_media(
	uint8 *_medias,
	size_t count)
{
	// struct media_data *media= _medias;
	size_t ii;
	
	MediaList.resize(count);
	objlist_clear(medias,count);
	// assert(count>=0 && count<=MAXIMUM_MEDIAS_PER_MAP);
	
	for(ii= 0; ii<count; ++ii)
	{
		media_data TempMedia;
		_medias = unpack_media_data(_medias,&TempMedia,1);
		
		size_t new_index = new_media(&TempMedia);
		assert(new_index==ii);
	}
}

void load_ambient_sound_images(
	uint8 *data,
	size_t count)
{
	// assert(count>=0 &&count<=MAXIMUM_AMBIENT_SOUND_IMAGES_PER_MAP);
	AmbientSoundImageList.resize(count);
	unpack_ambient_sound_image_data(data,ambient_sound_images,count);
	assert(count == static_cast<size_t>(static_cast<int16>(count)));
	assert(0 <= static_cast<int16>(count));
	dynamic_world->ambient_sound_image_count= static_cast<int16>(count);
}

void load_random_sound_images(
	uint8 *data,
	size_t count)
{
	// assert(count>=0 &&count<=MAXIMUM_RANDOM_SOUND_IMAGES_PER_MAP);
	RandomSoundImageList.resize(count);
	unpack_random_sound_image_data(data,random_sound_images,count);
	assert(count == static_cast<size_t>(static_cast<int16>(count)));
	assert(0 <= static_cast<int16>(count));
	dynamic_world->random_sound_image_count= static_cast<int16>(count);
}

/* Recalculate all the redundant crap- must be done before platforms/doors/etc.. */
void recalculate_redundant_map(
	void)
{
	short loop;

	for(loop=0;loop<dynamic_world->polygon_count;++loop) recalculate_redundant_polygon_data(loop);
	for(loop=0;loop<dynamic_world->line_count;++loop) recalculate_redundant_line_data(loop);
	for(loop=0;loop<dynamic_world->endpoint_count;++loop) recalculate_redundant_endpoint_data(loop);
}


#ifdef A1_N64
short n64_save_level = NONE;	// the level the saved game is on, once known (saved or loaded this session)
#endif
bool load_game_from_file(FileSpecifier& File, bool run_scripts)
{
#ifdef A1_N64
	n64_load_start = machine_tick_count();
	memset(n64_map_ms, 0, sizeof n64_map_ms);
	N64_T0();
#endif
	bool success= false;

	ResetPassedLua();
	ResetLevelScript();
#ifdef A1_N64
	N64_T(0);
#endif

	/* Setup for a revert.. */
	revert_game_data.game_is_from_disk = true;
	revert_game_data.SavedGame = File;

	uint32 parent_checksum = read_wad_file_parent_checksum(File);
	bool found_map = use_map_file(parent_checksum); /* Find the original scenario this saved game was a part of.. */

	FileSpecifier map_parent;
	if (found_map) {
		map_parent = get_map_file();
#ifdef A1_N64
		n64_delta_map = map_parent;
#endif
		auto dynamic_data = get_dynamic_data_from_save(File);
#ifdef A1_N64
		N64_T(1);
#endif
		RunLevelScript(dynamic_data.current_level_number);
#ifdef A1_N64
		N64_T(0);
#endif
	}

	/* Use the save game file.. */
	set_map_file(File, false);
	/* Load the level from the map */
	success= load_level_from_map(NONE); /* Save games are ALWAYS index NONE */
	if (success)
	{	
		if(found_map)
			set_map_file(map_parent, false);
		else
		{
			/* Tell the user they’re screwed when they try to leave this level. */
			alert_user(infoError, strERRORS, cantFindMap, 0);

			// LP addition: makes the game look normal
			hide_cursor();
		
			/* Set to the default map. */
			set_to_default_map();
		}
		
		if (run_scripts)
		{
			// LP: getting the level scripting off of the map file
			// Being careful to carry over errors so that Pfhortran errors can be ignored
			short SavedType, SavedError = get_game_error(&SavedType);
			if (!game_is_networked)
			{
				LoadSoloLua();
			}
			LoadAchievementsLua();
			LoadStatsLua();
			set_game_error(SavedType,SavedError);
		}
#ifdef A1_N64
		n64_save_level = dynamic_world->current_level_number;
		{	// saves are player 1's (one saved during co-op continues single-player)
			extern void n64_drop_extra_players();
			n64_drop_extra_players();
		}
#endif
	}

	return success;
}

void setup_revert_game_info(
	struct game_data *game_info, 
	struct player_start_data *start, 
	struct entry_point *entry)
{
	revert_game_data.game_is_from_disk = false;
	obj_copy(revert_game_data.game_information, *game_info);
	obj_copy(revert_game_data.player_start, *start);
	obj_copy(revert_game_data.entry_point, *entry);
}

#ifdef A1_N64
// back to the menu without a reboot (interface.cpp): what the next game must not inherit
extern "C" void sdl_n64_save_cache_free(void);	// save_n64.c: the saved game, unpacked
void n64_forget_game()
{
	n64_save_level = NONE;	// (a new game that dies on the saved level would go back to that save)
	n64_level_start.valid = false;
	std::vector<entry_point>().swap(n64_levels); n64_levels_read = false;	// (read from Survival's maps, perhaps)
	sdl_n64_save_cache_free();
	// the level's lists too (made anew, or on 4 MB set aside again, by allocate_map_for_counts):
	// left here, they'd sit in the middle of what the next level needs in one piece
	std::vector<endpoint_data>().swap(EndpointList);
	std::vector<line_data>().swap(LineList);
	std::vector<side_data>().swap(SideList);
	std::vector<polygon_data>().swap(PolygonList);
	std::vector<platform_data>().swap(PlatformList);
	std::vector<uint8>().swap(AutomapLineList);
	std::vector<uint8>().swap(AutomapPolygonList);
	std::vector<int16>().swap(MapIndexList);
	std::vector<map_annotation>().swap(MapAnnotationList);
	std::vector<map_object>().swap(SavedObjectList);
	std::vector<light_data>().swap(LightList);
	std::vector<media_data>().swap(MediaList);
	std::vector<ambient_sound_image_data>().swap(AmbientSoundImageList);
	std::vector<random_sound_image_data>().swap(RandomSoundImageList);
	std::vector<platform_data>().swap(PlatformListCopy);
	std::vector<static_platform_data>().swap(static_platforms);
	extern void n64_vis_forget();	// RenderVisTree.cpp: the renderer's copy of the rooms
	n64_vis_forget();
	extern void n64_render_forget(), n64_ephemera_forget(), n64_terminals_forget();	// render, ephemera, computer_interface.cpp
	n64_render_forget(); n64_ephemera_forget(); n64_terminals_forget();
	extern void n64_flood_map_forget(), n64_projectiles_forget();	// flood_map, projectiles.cpp
	n64_flood_map_forget(); n64_projectiles_forget();
	extern void n64_level_scripts_forget(), n64_survival_forget();	// XML_LevelScript.cpp, src/survival_n64.cpp
	n64_level_scripts_forget(); n64_survival_forget();
	extern void n64_map_forget(), n64_sensor_forget();	// map, motion_sensor.cpp
	n64_map_forget(); n64_sensor_forget();
	extern void n64_map_draw_forget(), n64_polygon_forget(), n64_terminal_pictures_forget(), n64_scenery_forget();	// OverheadMap_SDL, screen_drawing, computer_interface, scenery.cpp
	n64_map_draw_forget(); n64_polygon_forget(); n64_terminal_pictures_forget(); n64_scenery_forget();
}
#endif

bool revert_game(
	void)
{
	bool successful;
	
	assert(dynamic_world->player_count==1);

#ifdef A1_N64
	const short n64_level = dynamic_world->current_level_number;
#endif
	leaving_map();
	
#ifdef A1_N64
	{	// 4 MB: the level's graphics, textures and level area let go first,
		// as at a game's end (reloading the level on top of them didn't fit)
		extern void n64_release_level_buffers();	// screen.cpp
		if (n64_low_ram) n64_release_level_buffers();
	}
	bool n64_from_save = false;
	if (n64_save_level != NONE && n64_save_level == n64_level)
	{	// died on the saved game's level: back to the save
		unload_all_collections();	// room to read it (entering_map loads them again)
		FileSpecifier slot = "save:/Marathon.sgaA";
		successful = load_game_from_file(slot, true);
		if (successful)
		{
			RunLuaScript();
			successful = entering_map(true /*restoring game*/);
		}
		n64_from_save = successful;
	}
	if (n64_from_save)
		;
	else if (n64_level_start.valid)
	{	// restart this level with the stats from when it was entered
		n64_restarting = true;
		successful = new_game(1, false, &n64_level_start.gi, &n64_level_start.start, &n64_level_start.entry);
		n64_restarting = false;
		if (successful)
		{
			player_data *p = get_player_data(0);
			p->suit_energy = n64_level_start.energy;
			p->suit_oxygen = n64_level_start.oxygen;
			memcpy(p->items, n64_level_start.items, sizeof n64_level_start.items);
			unpack_player_weapon_data(n64_level_start.weapons, 1);
		}
	}
	else
#endif
	if (revert_game_data.game_is_from_disk)
	{
		/* Reload their last saved game.. */
		successful= load_game_from_file(revert_game_data.SavedGame, true);
		if (successful) 
		{
			RunLuaScript();
			
			// LP: added for loading the textures if one had died on another level;
			// this gets around WZ's moving of this line into make_restored_game_relevant()
			successful = entering_map(true /*restoring game*/);
		}
	}
	else
	{
		/* This was the totally evil line discussed above. */
		successful= new_game(1, false, &revert_game_data.game_information, &revert_game_data.player_start, 
			&revert_game_data.entry_point);
	}

	/* And rewind so that the last player is used. */
	rewind_recording();


	if(successful)
	{
		update_interface(NONE);
		ChaseCam_Reset();
		ResetFieldOfView();
		ReloadViewContext();
	}
	
	return successful;
}

bool export_level(FileSpecifier& File)
{
	struct wad_header header;
	short err = 0;
	bool success = false;
	int32 offset, wad_length;
	struct directory_entry entry;
	struct wad_data *wad;

	FileSpecifier TempFile;
	TempFile.SetTempName(File);

	/* Fill in the default wad header (we are using File instead of TempFile to get the name right in the header) */
	fill_default_wad_header(File, CURRENT_WADFILE_VERSION, MARATHON_TWO_DATA_VERSION, 1, 0, &header);

	if (create_wadfile(TempFile, _typecode_scenario))
	{
		OpenedFile SaveFile;
		if (open_wad_file_for_writing(TempFile, SaveFile))
		{
			/* Write out the new header */
			if (write_wad_header(SaveFile, &header))
			{
				offset = SIZEOF_wad_header;
				
				wad = build_export_wad(&header, &wad_length);
				if (wad)
				{
					set_indexed_directory_offset_and_length(&header, &entry, 0, offset, wad_length, 0);
					
					if (write_wad(SaveFile, &header, wad, offset))
					{
						/* Update the new header */
												offset+= wad_length;
						header.directory_offset= offset;
						if (write_wad_header(SaveFile, &header) && write_directorys(SaveFile, &header, &entry))
						{
							/* We win. */
							success= true;
						} 
					}
					
					free_wad(wad);
				}
			}

			err = SaveFile.GetError();
			calculate_and_store_wadfile_checksum(SaveFile);
			close_wad_file(SaveFile);
		}

		if (!err)
		{
			// We can't delete open files on Windows, so close
			// the current level before we overwrite it.
			bool restore_images = false;
			if (File == get_map_file())
			{
				unset_scenario_images_file();
				restore_images = true;
			}
			if (!TempFile.Rename(File))
			{
				err = 1;
			}
			if (restore_images)
			{
				set_scenario_images_file(File);
				clear_game_error();
			}
		}
	}
	
	if (err || error_pending())
	{	
		success = false;
	}


	return success;
	
}

void get_current_saved_game_name(FileSpecifier& File)
{
	File = revert_game_data.SavedGame;
}

/* The current mapfile should be set to the save game file... */
bool save_game_file(FileSpecifier& File, const std::string& metadata, const std::string& imagedata)
{
	struct wad_header header;
	short err = 0;
	bool success= false;
	int32 offset, wad_length;
	struct directory_entry entries[2];
	struct wad_data *wad, *meta_wad;

	clear_game_error();

	/* Save off the random seed. */
	dynamic_world->random_seed= get_random_seed();

	/* Setup to revert the game properly */
	revert_game_data.game_is_from_disk= true;
	revert_game_data.SavedGame = File;

	// LP: add a file here; use temporary file for a safe save.
	// Write into the temporary file first
	FileSpecifier TempFile;
	TempFile.SetTempName(File);
	
	/* Fill in the default wad header (we are using File instead of TempFile to get the name right in the header) */
	fill_default_wad_header(File, CURRENT_WADFILE_VERSION, EDITOR_MAP_VERSION, 2, 0, &header);
		
	/* Assume that we confirmed on save as... */
	if (create_wadfile(TempFile,_typecode_savegame))
	{
		OpenedFile SaveFile;
		if(open_wad_file_for_writing(TempFile,SaveFile))
		{
			/* Write out the new header */
			if (write_wad_header(SaveFile, &header))
			{
				offset= SIZEOF_wad_header;
		
#ifdef A1_N64
				// written tag by tag (see n64_write_save_game_wad); the empty
				// wad only keeps the code below as it was
				wad= n64_write_save_game_wad(SaveFile, &header, offset, &wad_length) ? create_empty_wad() : NULL;
#else
				wad= build_save_game_wad(&header, &wad_length);
#endif
				if (wad)
				{
					/* Set the entry data.. */
					set_indexed_directory_offset_and_length(&header, 
						entries, 0, offset, wad_length, 0);
					
					/* Save it.. */
#ifdef A1_N64
					if (true)	// already written
#else
					if (write_wad(SaveFile, &header, wad, offset))
#endif
					{
						/* Update the new header */
						offset+= wad_length;
						header.directory_offset= offset;
						header.parent_checksum= read_wad_file_checksum(MapFileSpec);
						
						/* Create metadata wad */
						meta_wad = build_meta_game_wad(metadata, imagedata, &header, &wad_length);
						if (meta_wad)
						{
							set_indexed_directory_offset_and_length(&header,
								entries, 1, offset, wad_length, SAVE_GAME_METADATA_INDEX);
							
							if (write_wad(SaveFile, &header, meta_wad, offset))
							{
								offset+= wad_length;
								header.directory_offset= offset;
						
								if (write_wad_header(SaveFile, &header) && write_directorys(SaveFile, &header, entries))
								{
									/* We win. */
									success= true;
								}
							}
							
							free_wad(meta_wad);
						}
					}

					free_wad(wad);
				}
			}

			err = SaveFile.GetError();
			close_wad_file(SaveFile);
		}
		
		if (!err)
		{
			if (!TempFile.Rename(File))
			{
				err = 1;
			}
		}
	}
	
	if(err || error_pending())
	{
		if(!err) err= get_game_error(NULL);
		alert_user(infoError, strERRORS, fileError, err);
		clear_game_error();
		success= false;
	}
	
	return success;
}

/* -------- static functions */
static void scan_and_add_platforms(
	uint8 *platform_static_data,
	size_t count,
	short version)
{
	struct polygon_data *polygon;
	short loop;

	PlatformList.resize(count);
	objlist_clear(platforms,count);

	static_platforms.resize(count);
	unpack_static_platform_data(platform_static_data, static_platforms.data(), count, version);

	polygon= map_polygons;
	for(loop=0; loop<dynamic_world->polygon_count; ++loop)
	{
		if (polygon->type==_polygon_is_platform)
		{
			/* Search and find the extra data.  If it is not there, use the permutation for */
			/* backwards compatibility! */

			size_t platform_static_data_index;
			for(platform_static_data_index = 0; platform_static_data_index<count; ++platform_static_data_index)
			{
				if (static_platforms[platform_static_data_index].polygon_index == loop)
				{
					new_platform(&static_platforms[platform_static_data_index], loop);
					break;
				}
			}
			
			/* DIdn't find it- use a standard platform */
			if(platform_static_data_index==count)
			{
				polygon->permutation= 1;
				new_platform(get_defaults_for_platform_type(polygon->permutation), loop);
			}	
		}
		++polygon;
	}
}


extern void unpack_lua_states(uint8*, size_t);

/* Load a level from a wad-> mainly used by the net stuff. */
#ifdef A1_N64
// All Roads Lead To Sol: two rooms' ceilings have the sky's picture but aren't
// marked as sky, a mistake in the map (the original drew scrambled pixels).
// Each joins a room the same but for its ceiling: they get that one's texture
static void n64_fix_sky_ceilings()
{
	if (strncmp(static_world->level_name, "All Roads Lead To Sol", 21)) return;
	auto sky = [](shape_descriptor d) {
		const short c = GET_COLLECTION(GET_DESCRIPTOR_COLLECTION(d));
		return c >= _collection_landscape1 && c <= _collection_landscape4;
	};
	for (short i = 0; i < dynamic_world->polygon_count; i++) {
		polygon_data *p = &map_polygons[i];
		if (p->ceiling_transfer_mode != _xfer_normal || p->ceiling_texture == UNONE || !sky(p->ceiling_texture)) continue;
		for (int k = 0; k < p->vertex_count; k++) {
			const short a = p->adjacent_polygon_indexes[k];
			if (a < 0 || a >= dynamic_world->polygon_count) continue;
			const polygon_data *q = &map_polygons[a];
			if (q->ceiling_height != p->ceiling_height || q->floor_height != p->floor_height ||
				q->ceiling_texture == UNONE || sky(q->ceiling_texture)) continue;
			p->ceiling_texture = q->ceiling_texture;
			break;
		}
	}
}
#endif

bool process_map_wad(
	struct wad_data *wad, 
	bool restoring_game,
	short version)
{
	size_t data_length;
	uint8 *data;
	size_t count;
	bool is_preprocessed_map= false;

	assert(version==MARATHON_INFINITY_DATA_VERSION || version==MARATHON_TWO_DATA_VERSION || version==MARATHON_ONE_DATA_VERSION);

	/* zero everything so no slots are used */	
	initialize_map_for_new_level();

	/* Calculate the length (for reallocate map) */
	allocate_map_structure_for_map(wad);

	/* Extract points */
	data= (uint8 *)extract_type_from_wad(wad, POINT_TAG, &data_length);
	count= data_length/SIZEOF_world_point2d;
	assert(data_length == count*SIZEOF_world_point2d);
	
	if(count)
	{
		load_points(data, count);
	} else {
         
		data= (uint8 *)extract_type_from_wad(wad, ENDPOINT_DATA_TAG, &data_length);
		count= data_length/SIZEOF_endpoint_data;
		assert(data_length == count*SIZEOF_endpoint_data);
		// assert(count>=0 && count<MAXIMUM_ENDPOINTS_PER_MAP);

		/* Slam! */
#ifdef A1_N64
		n64_unpack(ENDPOINT_DATA_TAG, data, count, SIZEOF_endpoint_data, [](uint8 *p, size_t at, size_t n) { unpack_endpoint_data(p, map_endpoints + at, n); });
#else
		unpack_endpoint_data(data,map_endpoints,count);
#endif
		assert(count == static_cast<size_t>(static_cast<int16>(count)));
		assert(0 <= static_cast<int16>(count));
		dynamic_world->endpoint_count= static_cast<int16>(count);

		if (version > MARATHON_ONE_DATA_VERSION)
			is_preprocessed_map= true;
	}

	/* Extract lines */
	data= (uint8 *)extract_type_from_wad(wad, LINE_TAG, &data_length);
	count = data_length/SIZEOF_line_data;
	assert(data_length == count*SIZEOF_line_data);
	load_lines(data, count);

	/* Order is important! */
	data= (uint8 *)extract_type_from_wad(wad, SIDE_TAG, &data_length);
	count = data_length/SIZEOF_side_data;
	assert(data_length == count*SIZEOF_side_data);
	load_sides(data, count, version);

	/* Extract polygons */
	data= (uint8 *)extract_type_from_wad(wad, POLYGON_TAG, &data_length);
	count = data_length/SIZEOF_polygon_data;
	assert(data_length == count*SIZEOF_polygon_data);
	load_polygons(data, count, version);
	
	/* Extract the lightsources */
	if(restoring_game)
	{
		// Slurp them in
		data= (uint8 *)extract_type_from_wad(wad, LIGHTSOURCE_TAG, &data_length);
		count = data_length/SIZEOF_light_data;
		assert(data_length == count*SIZEOF_light_data);
		LightList.resize(count);
		unpack_light_data(data,lights,count);
	}
	else
	{
		/* When you are restoring a game, the actual light structure is set. */
		data= (uint8 *)extract_type_from_wad(wad, LIGHTSOURCE_TAG, &data_length);
		if(version==MARATHON_ONE_DATA_VERSION) 
		{
			/* We have an old style light */
			count= data_length/SIZEOF_old_light_data;
			assert(count*SIZEOF_old_light_data==data_length);
			load_lights(data, count, version);
		} else {
			count= data_length/SIZEOF_static_light_data;
			assert(count*SIZEOF_static_light_data==data_length);
			load_lights(data, count, version);
		}

		//	HACK!!!!!!!!!!!!!!! vulcan doesn’t NONE .first_object field after adding scenery
		{
			for (count= 0; count<static_cast<size_t>(dynamic_world->polygon_count); ++count)
			{
				map_polygons[count].first_object= NONE;
			}
		}
	}

	/* Extract the annotations */
	data= (uint8 *)extract_type_from_wad(wad, ANNOTATION_TAG, &data_length);
	count = data_length/SIZEOF_map_annotation;
	assert(data_length == count*SIZEOF_map_annotation);
	load_annotations(data, count);

	/* Extract the objects */
	data= (uint8 *)extract_type_from_wad(wad, OBJECT_TAG, &data_length);
	count = data_length/SIZEOF_map_object;
	assert(data_length == count*static_cast<size_t>(SIZEOF_map_object));
	load_objects(data, count, version);

	/* Extract the map info data */
	data= (uint8 *)extract_type_from_wad(wad, MAP_INFO_TAG, &data_length);
	// LP change: made this more Pfhorte-friendly
	assert(static_cast<size_t>(SIZEOF_static_data)==data_length 
		|| static_cast<size_t>(SIZEOF_static_data-2)==data_length);
	load_map_info(data);
#ifdef A1_N64
	n64_fix_sky_ceilings();
#endif
    if (version == MARATHON_ONE_DATA_VERSION)
    {
        if (static_world->mission_flags & _mission_exploration)
        {
            static_world->mission_flags &= ~_mission_exploration;
            static_world->mission_flags |= _mission_exploration_m1;
        }
        if (static_world->mission_flags & _mission_rescue)
        {
            static_world->mission_flags &= ~_mission_rescue;
            static_world->mission_flags |= _mission_rescue_m1;
        }
        if (static_world->mission_flags & _mission_repair)
        {
            static_world->mission_flags &= ~_mission_repair;
            static_world->mission_flags |= _mission_repair_m1;
        }
        if (static_world->environment_flags & _environment_rebellion)
        {
            static_world->environment_flags &= ~_environment_rebellion;
            static_world->environment_flags |= _environment_rebellion_m1;
        }
        static_world->environment_flags |= _environment_glue_m1|_environment_ouch_m1|_environment_song_index_m1|_environment_terminals_stop_time|_environment_activation_ranges|_environment_m1_weapons;
        
    }

    if (static_world->environment_flags & _environment_song_index_m1) {
	    Music::instance()->SetClassicLevelMusic(static_world->song_index);
    }

	/* Extract the game difficulty info.. */
	data= (uint8 *)extract_type_from_wad(wad, ITEM_PLACEMENT_STRUCTURE_TAG, &data_length);
	// In case of an absent placement chunk...
	if (data_length == 0)
	{
		data = new uint8[2*MAXIMUM_OBJECT_TYPES*SIZEOF_object_frequency_definition];
		memset(data,0,2*MAXIMUM_OBJECT_TYPES*SIZEOF_object_frequency_definition);
	}
	else
		assert(data_length == 2*MAXIMUM_OBJECT_TYPES*SIZEOF_object_frequency_definition);
	load_placement_data(data + MAXIMUM_OBJECT_TYPES*SIZEOF_object_frequency_definition, data);
	if (data_length == 0)
		delete []data;
	
	/* Extract the terminal data. */
	data= (uint8 *)extract_type_from_wad(wad, TERMINAL_DATA_TAG, &data_length);
#ifdef N64_GAME_INF
	// 4 MB: a terminal's text is read from the level when it's opened, so a save's own
	// copy won't do: one read before has its text decoded in it, and may be shorter
	std::vector<uint8> n64_level_terminals;
	int32 n64_whole = 0;
	if (n64_low_ram && restoring_game && n64_delta_level != NONE
		&& n64_read_level_tag(n64_delta_map, n64_delta_level, TERMINAL_DATA_TAG, 0, nullptr, 0, &n64_whole))
	{
		if (n64_whole != (int32) data_length)
		{
			n64_level_terminals.resize(n64_whole);
			data = n64_level_terminals.data();
			data_length = n64_whole;
		}
		if (n64_whole && !n64_read_level_tag(n64_delta_map, n64_delta_level, TERMINAL_DATA_TAG, 0, data, n64_whole))
			data_length = 0;	// (the cartridge didn't answer: no terminals rather than half ones)
	}
#endif
	load_terminal_data(data, data_length);

	/* Extract the media definitions */
	if(restoring_game)
	{
		// Slurp it in
		data= (uint8 *)extract_type_from_wad(wad, MEDIA_TAG, &data_length);
		count= data_length/SIZEOF_media_data;
		assert(count*SIZEOF_media_data==data_length);
		MediaList.resize(count);
		unpack_media_data(data,medias,count);
	}
	else
	{
		data= (uint8 *)extract_type_from_wad(wad, MEDIA_TAG, &data_length);
		count= data_length/SIZEOF_media_data;
		assert(count*SIZEOF_media_data==data_length);
		load_media(data, count);
	}

	/* Extract the ambient sound images */
	data= (uint8 *)extract_type_from_wad(wad, AMBIENT_SOUND_TAG, &data_length);
	count = data_length/SIZEOF_ambient_sound_image_data;
	assert(data_length == count*SIZEOF_ambient_sound_image_data);
	load_ambient_sound_images(data, count);
	load_ambient_sound_images(data, data_length/SIZEOF_ambient_sound_image_data);

	/* Extract the random sound images */
	data= (uint8 *)extract_type_from_wad(wad, RANDOM_SOUND_TAG, &data_length);
	count = data_length/SIZEOF_random_sound_image_data;
	assert(data_length == count*SIZEOF_random_sound_image_data);
	load_random_sound_images(data, count);

	/* Extract embedded shapes */
	data= (uint8 *)extract_type_from_wad(wad, SHAPE_PATCH_TAG, &data_length);
	set_shapes_patch_data(data, data_length);

	/* Extract embedded sounds */
	data= (uint8 *)extract_type_from_wad(wad, SOUND_PATCH_TAG, &data_length);
	set_sounds_patch_data(data, data_length);

	/* Extract MMLS */
	data= (uint8 *)extract_type_from_wad(wad, MMLS_TAG, &data_length);
	SetMMLS(data, data_length);

	/* Extract LUAS */
	data= (uint8 *)extract_type_from_wad(wad, LUAS_TAG, &data_length);
	SetLUAS(data, data_length);

	/* Extract saved Lua state */
	data =(uint8 *)extract_type_from_wad(wad, LUA_STATE_TAG, &data_length);
	unpack_lua_states(data, data_length);

	// LP addition: load the physics-model chunks (all fixed-size)
	bool PhysicsModelLoaded = false;
	
	data= (uint8 *)extract_type_from_wad(wad, MONSTER_PHYSICS_TAG, &data_length);
	count = data_length/SIZEOF_monster_definition;
	assert(count*SIZEOF_monster_definition == data_length);
	assert(count <= NUMBER_OF_MONSTER_TYPES);
	if (data_length > 0)
	{
		if (!PhysicsModelLoaded) init_physics_wad_data();
		PhysicsModelLoaded = true;
		unpack_monster_definition(data,count);
	}
	
	data= (uint8 *)extract_type_from_wad(wad, EFFECTS_PHYSICS_TAG, &data_length);
	count = data_length/SIZEOF_effect_definition;
	assert(count*SIZEOF_effect_definition == data_length);
	assert(count <= NUMBER_OF_EFFECT_TYPES);
	if (data_length > 0)
	{
		if (!PhysicsModelLoaded) init_physics_wad_data();
		PhysicsModelLoaded = true;
		unpack_effect_definition(data,count);
	}
	
	data= (uint8 *)extract_type_from_wad(wad, PROJECTILE_PHYSICS_TAG, &data_length);
	count = data_length/SIZEOF_projectile_definition;
	assert(count*SIZEOF_projectile_definition == data_length);
	assert(count <= NUMBER_OF_PROJECTILE_TYPES);
	if (data_length > 0)
	{
		if (!PhysicsModelLoaded) init_physics_wad_data();
		PhysicsModelLoaded = true;
		unpack_projectile_definition(data,count);
	}
	
	data= (uint8 *)extract_type_from_wad(wad, PHYSICS_PHYSICS_TAG, &data_length);
	count = data_length/SIZEOF_physics_constants;
	assert(count*SIZEOF_physics_constants == data_length);
	assert(count <= get_number_of_physics_models());
	if (data_length > 0)
	{
		if (!PhysicsModelLoaded) init_physics_wad_data();
		PhysicsModelLoaded = true;
		unpack_physics_constants(data,count);
	}
	
	data= (uint8 *)extract_type_from_wad(wad, WEAPONS_PHYSICS_TAG, &data_length);
	count = data_length/SIZEOF_weapon_definition;
	assert(count*SIZEOF_weapon_definition == data_length);
	assert(count <= get_number_of_weapon_types());
	if (data_length > 0)
	{
		if (!PhysicsModelLoaded) init_physics_wad_data();
		PhysicsModelLoaded = true;
		unpack_weapon_definition(data,count);
	}
	
	// ghs: always reload the physics model if there isn't one merged
	if (!PhysicsModelLoaded && !game_is_networked)
		import_definition_structures();
	
	RunScriptChunks();

	init_ephemera(dynamic_world->polygon_count);

#ifndef A1_N64	// (only for exporting the map, build_export_wad: never done on the N64. 46 KB)
	PolygonListCopy = PolygonList; // must be done before polygons heights are modified below
#endif

	/* If we are restoring the game, then we need to add the dynamic data */
	if(restoring_game)
	{
		// Slurp it all in...
		data= (uint8 *)extract_type_from_wad(wad, MAP_INDEXES_TAG, &data_length);
		count= data_length/sizeof(short);
		assert(count*int32(sizeof(short))==data_length);
		MapIndexList.resize(count);
#ifdef A1_N64
		n64_unpack(MAP_INDEXES_TAG, data, count, sizeof(short), [](uint8 *p, size_t at, size_t n) { StreamToList(p, map_indexes + at, n); });
#else
		StreamToList(data,map_indexes,count);
#endif
		
		bool result = get_player_data_from_wad(wad);
		assert(result);
		
		result = get_dynamic_data_from_wad(wad, dynamic_world);
		assert(result);
		
		data= (uint8 *)extract_type_from_wad(wad, OBJECT_STRUCTURE_TAG, &data_length);
		count= data_length/SIZEOF_object_data;
		assert(count*SIZEOF_object_data==data_length);
		vassert(count <= MAXIMUM_OBJECTS_PER_MAP,
			csprintf(temporary,"Number of map objects %zu > limit %u",count,MAXIMUM_OBJECTS_PER_MAP));
		unpack_object_data(data,objects,count);
		
		// Unpacking is E-Z here...
		data= (uint8 *)extract_type_from_wad(wad, AUTOMAP_LINES, &data_length);
		memcpy(automap_lines,data,data_length);
		data= (uint8 *)extract_type_from_wad(wad, AUTOMAP_POLYGONS, &data_length);
		memcpy(automap_polygons,data,data_length);

		data= (uint8 *)extract_type_from_wad(wad, MONSTERS_STRUCTURE_TAG, &data_length);
		count= data_length/SIZEOF_monster_data;
		assert(count*SIZEOF_monster_data==data_length);
		vassert(count <= MAXIMUM_MONSTERS_PER_MAP,
			csprintf(temporary,"Number of monsters %zu > limit %u",count,MAXIMUM_MONSTERS_PER_MAP));
		unpack_monster_data(data,monsters,count);
#ifdef A1_N64	// (before entering_map does it: a co-op save drops its extra players first, and aliens pick new targets)
		n64_monsters_top= n64_objects_top= 32767;
#endif

		data= (uint8 *)extract_type_from_wad(wad, EFFECTS_STRUCTURE_TAG, &data_length);
		count= data_length/SIZEOF_effect_data;
		assert(count*SIZEOF_effect_data==data_length);
		vassert(count <= MAXIMUM_EFFECTS_PER_MAP,
			csprintf(temporary,"Number of effects %zu > limit %u",count,MAXIMUM_EFFECTS_PER_MAP));
		unpack_effect_data(data,EffectList.data(),count);

		data= (uint8 *)extract_type_from_wad(wad, PROJECTILES_STRUCTURE_TAG, &data_length);
		count= data_length/SIZEOF_projectile_data;
		assert(count*SIZEOF_projectile_data==data_length);
		vassert(count <= MAXIMUM_PROJECTILES_PER_MAP,
			csprintf(temporary,"Number of projectiles %zu > limit %u",count,MAXIMUM_PROJECTILES_PER_MAP));
		unpack_projectile_data(data,projectiles,count);
		
		data= (uint8 *)extract_type_from_wad(wad, PLATFORM_STRUCTURE_TAG, &data_length);
		count= data_length/SIZEOF_platform_data;
		assert(count*SIZEOF_platform_data==data_length);
		PlatformList.resize(count);
		unpack_platform_data(data,platforms,count);
		
		data= (uint8 *)extract_type_from_wad(wad, WEAPON_STATE_TAG, &data_length);
		count= data_length/SIZEOF_player_weapon_data;
		assert(count*SIZEOF_player_weapon_data==data_length);
		unpack_player_weapon_data(data,count);
		
		data= (uint8 *)extract_type_from_wad(wad, TERMINAL_STATE_TAG, &data_length);
		count= data_length/SIZEOF_player_terminal_data;
		assert(count*SIZEOF_player_terminal_data==data_length);
		unpack_player_terminal_data(data,count);
		
		complete_restoring_level(wad);
	} else {
		uint8 *map_index_data;
		size_t map_index_count;
		uint8 *platform_structures;
		size_t platform_structure_count;

		if(version==MARATHON_ONE_DATA_VERSION)
		{
			/* Force precalculation */
			map_index_data= NULL;
			map_index_count= 0; 
		} else {
			map_index_data= (uint8 *)extract_type_from_wad(wad, MAP_INDEXES_TAG, &data_length);
			map_index_count= data_length/sizeof(short);
			assert(map_index_count*sizeof(short)==data_length);
		}

		assert((is_preprocessed_map && map_index_count) || (!is_preprocessed_map && !map_index_count));

		data= (uint8 *)extract_type_from_wad(wad, PLATFORM_STATIC_DATA_TAG, &data_length);
		count= data_length/SIZEOF_static_platform_data;
		assert(count*SIZEOF_static_platform_data==data_length);
		
		platform_structures= (uint8 *)extract_type_from_wad(wad, PLATFORM_STRUCTURE_TAG, &data_length);
		platform_structure_count= data_length/SIZEOF_platform_data;
		assert(platform_structure_count*SIZEOF_platform_data==data_length);
		
		complete_loading_level((short *) map_index_data, map_index_count,
			data, count, platform_structures,
			platform_structure_count, version);

	}

#ifdef A1_N64	// (these two only for exporting the map, as PolygonListCopy above: up to 19 KB)
	std::vector<static_platform_data>().swap(static_platforms);
#else
	PlatformListCopy = PlatformList;
#endif

	/* ... and bail */
	return true;
}

bool get_dynamic_data_from_wad(wad_data* wad, dynamic_data* dest)
{
	size_t data_length;
	uint8* data = (uint8*)extract_type_from_wad(wad, DYNAMIC_STRUCTURE_TAG, &data_length);
	return data && data_length == SIZEOF_dynamic_data ? (bool)unpack_dynamic_data(data, dest, 1) : false;
}

bool get_player_data_from_wad(wad_data* wad)
{
	size_t data_length;
	auto data = (uint8*)extract_type_from_wad(wad, PLAYER_STRUCTURE_TAG, &data_length);
	auto count = data_length / SIZEOF_player_data;
	bool success = count * SIZEOF_player_data == data_length ? (bool)unpack_player_data(data, players, count) : false;
	if (success) team_damage_from_player_data();
	return success;
}

static void allocate_map_structure_for_map(
	struct wad_data *wad)
{
	size_t data_length;
	size_t line_count, polygon_count, side_count, endpoint_count;

	/* Extract points */
	extract_type_from_wad(wad, POINT_TAG, &data_length);
	endpoint_count= data_length/SIZEOF_world_point2d;
	if(endpoint_count*SIZEOF_world_point2d!=data_length) alert_corrupted_map(0x7074); // 'pt'
	
	if(!endpoint_count)
	{
		extract_type_from_wad(wad, ENDPOINT_DATA_TAG, &data_length);
		endpoint_count= data_length/SIZEOF_endpoint_data;
		if(endpoint_count*SIZEOF_endpoint_data!=data_length) alert_corrupted_map(0x6570); // 'ep'
	}

	/* Extract lines */
	extract_type_from_wad(wad, LINE_TAG, &data_length);
	line_count= data_length/SIZEOF_line_data;
	if(line_count*SIZEOF_line_data!=data_length) alert_corrupted_map(0x6c69); // 'li'

	/* Sides.. */
	extract_type_from_wad(wad, SIDE_TAG, &data_length);
	side_count= data_length/SIZEOF_side_data;
	if(side_count*SIZEOF_side_data!=data_length) alert_corrupted_map(0x7369); // 'si'

	/* Extract polygons */
	extract_type_from_wad(wad, POLYGON_TAG, &data_length);
	polygon_count= data_length/SIZEOF_polygon_data;
	if(polygon_count*SIZEOF_polygon_data!=data_length) alert_corrupted_map(0x7369); // 'si'

	allocate_map_for_counts(polygon_count, side_count, endpoint_count, line_count);
}

/* Note that we assume the redundant data has already been recalculated... */
static void load_redundant_map_data(
	short *redundant_data,
	size_t count)
{
#ifdef A1_N64
	if (redundant_data || count)	// (no data: still in the file, n64_unpack)
#else
	if (redundant_data)
#endif
	{
		// assert(redundant_data && map_indexes);
		uint8 *Stream = (uint8 *)redundant_data;
		MapIndexList.resize(count);
#ifdef A1_N64
		n64_unpack(MAP_INDEXES_TAG, Stream, count, sizeof(short), [](uint8 *p, size_t at, size_t n) { StreamToList(p, map_indexes + at, n); });
#else
		StreamToList(Stream,map_indexes,count);
#endif
		assert(count == static_cast<size_t>(static_cast<int16>(count)));
		assert(0 <= static_cast<int16>(count));
		dynamic_world->map_index_count= static_cast<int16>(count);
	}
	else
	{
		recalculate_redundant_map();
		precalculate_map_indexes();
	}
}

void load_terminal_data(
	uint8 *data, 
	size_t length)
{
	/* I would really like it if I could get these into computer_interface.c statically */
	unpack_map_terminal_data(data,length);
}

static void scan_and_add_scenery(
	void)
{
	short ii;
	struct map_object *saved_object;
	
	saved_object= saved_objects;
	for(ii=0; ii<dynamic_world->initial_objects_count; ++ii)
	{
		if (saved_object->type==_saved_object)
		{
			struct object_location location;
			
			location.p= saved_object->location;
			location.flags= saved_object->flags;
			location.yaw= saved_object->facing;
			location.polygon_index= saved_object->polygon_index;
			new_scenery(&location, saved_object->index);
		}
		
		++saved_object;
	} 
}

struct save_game_data 
{
	uint32 tag;
	short unit_size;
	bool loaded_by_level;
};

#define NUMBER_OF_EXPORT_ARRAYS (sizeof(export_data)/sizeof(struct save_game_data))
save_game_data export_data[]=
{
	{ POINT_TAG, SIZEOF_world_point2d, true },
	{ LINE_TAG, SIZEOF_line_data, true },
	{ POLYGON_TAG, SIZEOF_polygon_data, true },
	{ SIDE_TAG, SIZEOF_side_data, true },
	{ LIGHTSOURCE_TAG, SIZEOF_static_light_data, true, },
	{ ANNOTATION_TAG, SIZEOF_map_annotation, true },
	{ OBJECT_TAG, SIZEOF_map_object, true },
	{ MAP_INFO_TAG, SIZEOF_static_data, true },
	{ ITEM_PLACEMENT_STRUCTURE_TAG, SIZEOF_object_frequency_definition, true },
	{ PLATFORM_STATIC_DATA_TAG, SIZEOF_static_platform_data, true },
	{ TERMINAL_DATA_TAG, sizeof(byte), true },
	{ MEDIA_TAG, SIZEOF_media_data, true }, // false },
	{ AMBIENT_SOUND_TAG, SIZEOF_ambient_sound_image_data, true },
	{ RANDOM_SOUND_TAG, SIZEOF_random_sound_image_data, true },
	{ SHAPE_PATCH_TAG, sizeof(byte), true },
	{ SOUND_PATCH_TAG, sizeof(byte), true },
//	{ PLATFORM_STRUCTURE_TAG, SIZEOF_platform_data, true },
};

#define NUMBER_OF_SAVE_ARRAYS (sizeof(save_data)/sizeof(struct save_game_data))
struct save_game_data save_data[]=
{
	{ ENDPOINT_DATA_TAG, SIZEOF_endpoint_data, true },
	{ LINE_TAG, SIZEOF_line_data, true },
	{ SIDE_TAG, SIZEOF_side_data, true },
	{ POLYGON_TAG, SIZEOF_polygon_data, true },
	{ LIGHTSOURCE_TAG, SIZEOF_light_data, true }, // false },
	{ ANNOTATION_TAG, SIZEOF_map_annotation, true },
	{ OBJECT_TAG, SIZEOF_map_object, true },
	{ MAP_INFO_TAG, SIZEOF_static_data, true },
	{ ITEM_PLACEMENT_STRUCTURE_TAG, SIZEOF_object_frequency_definition, true },
	{ MEDIA_TAG, SIZEOF_media_data, true }, // false },
	{ AMBIENT_SOUND_TAG, SIZEOF_ambient_sound_image_data, true },
	{ RANDOM_SOUND_TAG, SIZEOF_random_sound_image_data, true },
	{ TERMINAL_DATA_TAG, sizeof(byte), true },
	
	// LP addition: handling of physics models
	{ MONSTER_PHYSICS_TAG, SIZEOF_monster_definition, true},
	{ EFFECTS_PHYSICS_TAG, SIZEOF_effect_definition, true},
	{ PROJECTILE_PHYSICS_TAG, SIZEOF_projectile_definition, true},
	{ PHYSICS_PHYSICS_TAG, SIZEOF_physics_constants, true},
	{ WEAPONS_PHYSICS_TAG, SIZEOF_weapon_definition, true},

	// GHS: save the new embedded shapes
	{ SHAPE_PATCH_TAG, sizeof(byte), true },
	{ SOUND_PATCH_TAG, sizeof(byte), true },

	{ MMLS_TAG, sizeof(byte), true },
	{ LUAS_TAG, sizeof(byte), true },

	{ MAP_INDEXES_TAG, sizeof(short), true }, // false },
	{ PLAYER_STRUCTURE_TAG, SIZEOF_player_data, true }, // false },
	{ DYNAMIC_STRUCTURE_TAG, SIZEOF_dynamic_data, true }, // false },
	{ OBJECT_STRUCTURE_TAG, SIZEOF_object_data, true }, // false },
	{ AUTOMAP_LINES, sizeof(byte), true }, // false },
	{ AUTOMAP_POLYGONS, sizeof(byte), true }, // false },
	{ MONSTERS_STRUCTURE_TAG, SIZEOF_monster_data, true }, // false },
	{ EFFECTS_STRUCTURE_TAG, SIZEOF_effect_data, true }, // false },
	{ PROJECTILES_STRUCTURE_TAG, SIZEOF_projectile_data, true }, // false },
	{ PLATFORM_STRUCTURE_TAG, SIZEOF_platform_data, true }, // false },
	{ WEAPON_STATE_TAG, SIZEOF_player_weapon_data, true }, // false },
	{ TERMINAL_STATE_TAG, SIZEOF_player_terminal_data, true }, // false }

	{ LUA_STATE_TAG, sizeof(byte), true },
};

static uint8 *export_tag_to_global_array_and_size(
	uint32 tag,
	size_t *size
	)
{
	uint8 *array = NULL;
	size_t unit_size = 0;
	size_t count = 0;
	unsigned index;

	for (index=0; index<NUMBER_OF_EXPORT_ARRAYS; ++index)
	{
		if(export_data[index].tag==tag)
		{
			unit_size= export_data[index].unit_size;
			break;
		}
	}
	assert(index != NUMBER_OF_EXPORT_ARRAYS);

	switch (tag)
	{
	case POINT_TAG:
		count = dynamic_world->endpoint_count;
		break;

	case LIGHTSOURCE_TAG:
		count = dynamic_world->light_count;
		break;

	case PLATFORM_STATIC_DATA_TAG:
		count = dynamic_world->platform_count;
		break;

	case POLYGON_TAG:
		count = dynamic_world->polygon_count;
		break;

	default:
		assert(false);
		break;
	}

	// Allocate a temporary packed-data chunk;
	// indicate if there is nothing to be written
	*size= count*unit_size;
	if (*size > 0)
		array = new byte[*size];
	else
		return NULL;

	objlist_clear(array, *size);
	
	// An OK-to-alter version of that array pointer
	uint8 *temp_array = array;

	switch (tag)
	{
	case POINT_TAG:
		for (size_t loop = 0; loop < count; ++loop)
		{
			world_point2d& vertex = map_endpoints[loop].vertex;
			ValueToStream(temp_array, vertex.x);
			ValueToStream(temp_array, vertex.y);
		}
		break;

	case LIGHTSOURCE_TAG:
		for (size_t loop = 0; loop < count; ++loop)
		{
			temp_array = pack_static_light_data(temp_array, &lights[loop].static_data, 1);
		}
		break;

	case PLATFORM_STATIC_DATA_TAG:
		if (static_platforms.size() == count)
		{
			// export them directly as they came in
			pack_static_platform_data(array, &static_platforms[0], count);
		}
		else
		{
			for (size_t loop = 0; loop < count; ++loop)
			{
				// ghs: this belongs somewhere else
				static_platform_data platform;
				obj_clear(platform);
				platform.type = platforms[loop].type;
				platform.speed = platforms[loop].speed;
				platform.delay = platforms[loop].delay;
				if (PLATFORM_GOES_BOTH_WAYS(&platforms[loop]))
				{
					platform.maximum_height = platforms[loop].maximum_ceiling_height;
					platform.minimum_height = platforms[loop].minimum_floor_height;
				}
				else if (PLATFORM_COMES_FROM_FLOOR(&platforms[loop]))
				{
					platform.maximum_height = platforms[loop].maximum_floor_height;
					platform.minimum_height = platforms[loop].minimum_floor_height;
				}
				else
				{
					platform.maximum_height = platforms[loop].maximum_ceiling_height;
					platform.minimum_height = platforms[loop].minimum_floor_height;
				}
				platform.static_flags = platforms[loop].static_flags;
				platform.polygon_index = platforms[loop].polygon_index;
				platform.tag = platforms[loop].tag;

				temp_array = pack_static_platform_data(temp_array, &platform, 1);
			}
		}
		break;

	case POLYGON_TAG:
		for (size_t loop = 0; loop < count; ++loop)
		{
			// Forge visual mode crashes if we don't do this
			polygon_data polygon = PolygonList[loop];
			polygon.first_object = NONE;
			temp_array = pack_polygon_data(temp_array, &polygon, 1);
		}
		break;

	default:
		assert(false);
		break;
	}

	return array;
}

extern size_t save_lua_states();
extern void pack_lua_states(uint8*, size_t);
		

/* the sizes are the sizes to save in the file, be aware! */
#ifdef A1_N64
// 4 MB, while a game is saved: each tag's packed copy (up to ~75 KB, the
// sides) goes into the screen's 150 KB buffer, idle then (the next frame
// redraws it all), not into one unbroken block of a heap in small pieces.
// One tag at a time: each is written out and dropped before the next.
static bool n64_save_scratch_on = false;
static uint8 *n64_save_scratch_take(size_t n)
{
	if (!n64_save_scratch_on) return NULL;
	extern void n64_rdp_sync();	// Rasterizer_N64.cpp: the RDP done with the buffer (last frame's copy)
	n64_rdp_sync();
	extern SDL_Surface *n64_main_surface();	// screen.cpp
	SDL_Surface *ms = n64_main_surface();
	if (!ms || !ms->pixels || n > (size_t) N64_SAVE_TAG_ROOM || n > (size_t) ms->pitch * ms->h) return NULL;	// (the rest holds the save: preprocess_map_sdl.cpp)
	return (uint8 *) ms->pixels;
}
static bool n64_save_scratch_is(const uint8 *p)
{
	extern SDL_Surface *n64_main_surface();
	SDL_Surface *ms = n64_main_surface();
	return p && ms && p == (const uint8 *) ms->pixels;
}
#endif
static uint8 *tag_to_global_array_and_size(
	uint32 tag, 
	size_t *size
	)
{
	uint8 *array= NULL;
	size_t unit_size = 0;
	size_t count = 0;
	unsigned index;
	
	for (index=0; index<NUMBER_OF_SAVE_ARRAYS; ++index)
	{
		if(save_data[index].tag==tag)
		{
			unit_size= save_data[index].unit_size;
			break;
		}
	}
	assert(index != NUMBER_OF_SAVE_ARRAYS);
	
	// LP: had fixed off-by-one error in medias saving,
	// and had added physics-model saving
	
	switch (tag)
	{
		case ENDPOINT_DATA_TAG:
			count= dynamic_world->endpoint_count;
			break;
		case LINE_TAG:
			count= dynamic_world->line_count;
			break;
		case SIDE_TAG:
			count= dynamic_world->side_count;
			break;
		case POLYGON_TAG:
			count= dynamic_world->polygon_count;
			break;
		case LIGHTSOURCE_TAG:
			count= dynamic_world->light_count;
			break;
		case ANNOTATION_TAG:
			count= dynamic_world->default_annotation_count;
			break;
		case OBJECT_TAG:
			count= dynamic_world->initial_objects_count;
			break;
		case MAP_INFO_TAG:
			count= 1;
			break;
		case PLAYER_STRUCTURE_TAG:
			count= dynamic_world->player_count;
			break;
		case DYNAMIC_STRUCTURE_TAG:
			count= 1;
			break;
		case OBJECT_STRUCTURE_TAG:
			count= dynamic_world->object_count;
			break;
		case MAP_INDEXES_TAG:
			count= static_cast<unsigned short>(dynamic_world->map_index_count);
			break;
		case AUTOMAP_LINES:
			count= (dynamic_world->line_count/8+((dynamic_world->line_count%8)?1:0)); 
			break;
		case AUTOMAP_POLYGONS:
			count= (dynamic_world->polygon_count/8+((dynamic_world->polygon_count%8)?1:0));
			break;
		case MONSTERS_STRUCTURE_TAG:
			count= dynamic_world->monster_count;
			break;
		case EFFECTS_STRUCTURE_TAG:
			count= dynamic_world->effect_count;
			break;
		case PROJECTILES_STRUCTURE_TAG:
			count= dynamic_world->projectile_count;
			break;
		case MEDIA_TAG:
			count= count_number_of_medias_used();
			break;
		case ITEM_PLACEMENT_STRUCTURE_TAG:
			count= 2*MAXIMUM_OBJECT_TYPES;
			break;
		case PLATFORM_STRUCTURE_TAG:
			count= dynamic_world->platform_count;
			break;
		case AMBIENT_SOUND_TAG:
			count= dynamic_world->ambient_sound_image_count;
			break;
		case RANDOM_SOUND_TAG:
			count= dynamic_world->random_sound_image_count;
			break;
		case TERMINAL_DATA_TAG:
			count= calculate_packed_terminal_data_length();
			break;
		case WEAPON_STATE_TAG:
			count= dynamic_world->player_count;
			break;
		case TERMINAL_STATE_TAG:
			count= dynamic_world->player_count;
			break;
		case MONSTER_PHYSICS_TAG:
			count= NUMBER_OF_MONSTER_TYPES;
			break;
		case EFFECTS_PHYSICS_TAG:
			count= NUMBER_OF_EFFECT_TYPES;
			break;
		case PROJECTILE_PHYSICS_TAG:
			count= NUMBER_OF_PROJECTILE_TYPES;
			break;
		case PHYSICS_PHYSICS_TAG:
			count= get_number_of_physics_models();
			break;
		case WEAPONS_PHYSICS_TAG:
			count= get_number_of_weapon_types();
			break;
		case SHAPE_PATCH_TAG:
			get_shapes_patch_data(count);
			break;
		case SOUND_PATCH_TAG:
			get_sounds_patch_data(count);
			break;
	    case MMLS_TAG:
			GetMMLS(count);
			break;
	    case LUAS_TAG:
			GetLUAS(count);
			break;
		case LUA_STATE_TAG:
			count= save_lua_states();
			break;
		default:
			assert(false);
			break;
	}
	
	// Allocate a temporary packed-data chunk;
	// indicate if there is nothing to be written
	*size= count*unit_size;
	if (*size > 0)
#ifdef A1_N64
	{
		array = n64_save_scratch_take(*size);
		if (!array) array = new byte[*size];
	}
#else
		array = new byte[*size];
#endif
	else
		return NULL;

	objlist_clear(array, *size);
	
	// An OK-to-alter version of that array pointer
	uint8 *temp_array = array;
	
	switch (tag)
	{
		case ENDPOINT_DATA_TAG:
			pack_endpoint_data(array,map_endpoints,count);
			break;
		case LINE_TAG:
			pack_line_data(array,map_lines,count);
			break;
		case SIDE_TAG:
			pack_side_data(array,map_sides,count);
			break;
		case POLYGON_TAG:
			pack_polygon_data(array,map_polygons,count);
			break;
		case LIGHTSOURCE_TAG:
			pack_light_data(array,lights,count);
			break;
		case ANNOTATION_TAG:
			pack_map_annotation(array,map_annotations,count);
			break;
		case OBJECT_TAG:
			pack_map_object(array,saved_objects,count);
			break;
		case MAP_INFO_TAG:
			pack_static_data(array,static_world,count);
			break;
		case PLAYER_STRUCTURE_TAG:
			pack_player_data(array,players,count);
			break;
		case DYNAMIC_STRUCTURE_TAG:
			pack_dynamic_data(array,dynamic_world,count);
			break;
		case OBJECT_STRUCTURE_TAG:
			pack_object_data(array,objects,count);
			break;
		case MAP_INDEXES_TAG:
			ListToStream(temp_array,map_indexes,count); // E-Z packing here...
			break;
		case AUTOMAP_LINES:
			memcpy(array,automap_lines,*size);
			break;
		case AUTOMAP_POLYGONS:
			memcpy(array,automap_polygons,*size);
			break;
		case MONSTERS_STRUCTURE_TAG:
			pack_monster_data(array,monsters,count);
			break;
		case EFFECTS_STRUCTURE_TAG:
			pack_effect_data(array,EffectList.data(),count);
			break;
		case PROJECTILES_STRUCTURE_TAG:
			pack_projectile_data(array,projectiles,count);
			break;
		case MEDIA_TAG:
			pack_media_data(array,medias,count);
			break;
		case ITEM_PLACEMENT_STRUCTURE_TAG:
			pack_object_frequency_definition(array,get_placement_info(),count);
			break;
		case PLATFORM_STRUCTURE_TAG:
			pack_platform_data(array,platforms,count);
			break;
		case AMBIENT_SOUND_TAG:
			pack_ambient_sound_image_data(array,ambient_sound_images,count);
			break;
		case RANDOM_SOUND_TAG:
			pack_random_sound_image_data(array,random_sound_images,count);
			break;
		case TERMINAL_DATA_TAG:
			pack_map_terminal_data(array,count);
			break;
		case WEAPON_STATE_TAG:
			pack_player_weapon_data(array,count);
			break;
		case TERMINAL_STATE_TAG:
			pack_player_terminal_data(array,count);
			break;
		case MONSTER_PHYSICS_TAG:
			pack_monster_definition(array,count);
			break;
		case EFFECTS_PHYSICS_TAG:
			pack_effect_definition(array,count);
			break;
		case PROJECTILE_PHYSICS_TAG:
			pack_projectile_definition(array,count);
			break;
		case PHYSICS_PHYSICS_TAG:
			pack_physics_constants(array,count);
			break;
		case WEAPONS_PHYSICS_TAG:
			pack_weapon_definition(array,count);
			break;
		case SHAPE_PATCH_TAG:
			memcpy(array, get_shapes_patch_data(count), count);
			break;
		case SOUND_PATCH_TAG:
			memcpy(array, get_sounds_patch_data(count), count);
			break;
		case MMLS_TAG:
			memcpy(array, GetMMLS(count), count);
			break;
		case LUAS_TAG:
			memcpy(array, GetLUAS(count), count);
			break;
		case LUA_STATE_TAG:
			pack_lua_states(array, count);
			break;
		default:
			assert(false);
			break;
	}
	
	return array;
}

static wad_data *build_export_wad(wad_header *header, int32 *length)
{
	struct wad_data *wad= NULL;
	uint8 *array_to_slam;
	size_t size;

	wad= create_empty_wad();
	if(wad)
	{
		recalculate_map_counts();

		// try to divine initial platform/polygon states
		vector<platform_data> SavedPlatforms = PlatformList;
		vector<polygon_data> SavedPolygons = PolygonList;
		vector<line_data> SavedLines = LineList;
		vector<side_data> SavedSides = SideList;

		for (size_t loop = 0; loop < PlatformList.size(); ++loop)
		{
			platform_data* platform = &PlatformList[loop];
			platform_data* original_platform = &PlatformListCopy[loop];

			if (PLATFORM_COMES_FROM_CEILING(platform))
			{
				auto new_ceiling_height = PLATFORM_IS_INITIALLY_EXTENDED(platform) ? platform->minimum_ceiling_height : platform->maximum_ceiling_height;
				adjust_platform_sides(platform, platform->ceiling_height, new_ceiling_height);
			}

			platform->floor_height = original_platform->floor_height;
			platform->ceiling_height = original_platform->ceiling_height;
			platform->maximum_ceiling_height = original_platform->maximum_ceiling_height;
			platform->minimum_ceiling_height = original_platform->minimum_ceiling_height;
			platform->maximum_floor_height = original_platform->maximum_floor_height;
			platform->minimum_floor_height = original_platform->minimum_floor_height;

			PolygonList[platform->polygon_index].floor_height = PolygonListCopy[platform->polygon_index].floor_height;
			PolygonList[platform->polygon_index].ceiling_height = PolygonListCopy[platform->polygon_index].ceiling_height;
		}

		for (size_t loop = 0; loop < LineList.size(); ++loop)
		{
			line_data *line = &LineList[loop];
			if (LINE_IS_VARIABLE_ELEVATION(line))
			{
				SET_LINE_VARIABLE_ELEVATION(line, false);
				SET_LINE_SOLIDITY(line, false);
				SET_LINE_TRANSPARENCY(line, true);
			}
		}

		for(unsigned loop= 0; loop<NUMBER_OF_EXPORT_ARRAYS; ++loop)
		{
			/* If there is a conversion function, let it handle it */
			switch (export_data[loop].tag)
			{
			case POINT_TAG:
			case LIGHTSOURCE_TAG:
			case PLATFORM_STATIC_DATA_TAG:
			case POLYGON_TAG:
				array_to_slam= export_tag_to_global_array_and_size(export_data[loop].tag, &size);
				break;
			default:
				array_to_slam= tag_to_global_array_and_size(export_data[loop].tag, &size);
			}
	
			/* Add it to the wad.. */
			if(size)
			{
				wad= append_data_to_wad(wad, export_data[loop].tag, array_to_slam, size, 0);
				delete []array_to_slam;
			}
		}

		PlatformList = SavedPlatforms;
		PolygonList = SavedPolygons;
		LineList = SavedLines;
		SideList = SavedSides;

		if(wad) *length= calculate_wad_length(header, wad);
	}
	
	return wad;
}

/* Build the wad, with all the crap */
#ifdef A1_N64
// The saved game's level data, written to the file one tag at a time: each is
// packed, XORed with the same tag of the original level (most of a level is
// unchanged, so this is mostly zeros and compresses to little), written, and
// freed before the next. Building the whole wad first needed ~250 KB, more
// than a big level leaves free. The same result as build_save_game_wad.
//
// Infinity on 4 MB: its big tags are up to 190 KB, more than there's room for
// in one piece: 64 records at a time. False: not one of those.
#ifdef N64_GAME_INF
extern int n64_terminal_bytes();	// computer_interface.cpp
static bool n64_save_in_pieces(N64WadWriter &w, uint32 tag, bool &ok, bool &xored)
{
	int count, size;
	switch (tag)
	{
		case ENDPOINT_DATA_TAG: count = dynamic_world->endpoint_count; size = SIZEOF_endpoint_data; break;
		case LINE_TAG: count = dynamic_world->line_count; size = SIZEOF_line_data; break;
		case SIDE_TAG: count = dynamic_world->side_count; size = SIZEOF_side_data; break;
		case POLYGON_TAG: count = dynamic_world->polygon_count; size = SIZEOF_polygon_data; break;
		case MAP_INDEXES_TAG: count = static_cast<unsigned short>(dynamic_world->map_index_count); size = sizeof(short); break;
		case TERMINAL_DATA_TAG:	// (the level's own, not all in memory: computer_interface.cpp)
			if (!(count = n64_terminal_bytes())) return false;
			size = 1; break;
		default: return false;
	}
	if (!count) return true;
	static uint8 b[64 * SIZEOF_polygon_data];	// (the largest record)
	ok = n64_wad_writer_tag(w, tag, count * size, false, &xored);
	for (int at = 0, n64_n = tag == TERMINAL_DATA_TAG ? (int) sizeof b : 64; ok && at < count; at += n64_n)
	{
		const int n = std::min(count - at, n64_n);
		memset(b, 0, sizeof b);
		switch (tag)
		{
			case ENDPOINT_DATA_TAG: pack_endpoint_data(b, map_endpoints + at, n); break;
			case LINE_TAG: pack_line_data(b, map_lines + at, n); break;
			case SIDE_TAG: pack_side_data(b, map_sides + at, n); break;
			case POLYGON_TAG: pack_polygon_data(b, map_polygons + at, n); break;
			case TERMINAL_DATA_TAG: ok = n64_read_level_tag(MapFileSpec, dynamic_world->current_level_number, tag, at, b, n); break;
			default: { uint8 *p = b; ListToStream(p, map_indexes + at, n); }
		}
		ok = ok && n64_wad_writer_piece(w, b, n * size);
	}
	return true;
}
#endif
static bool n64_write_save_game_wad(OpenedFile &file, struct wad_header *header, int32 offset, int32 *length)
{
	n64_save_scratch_on = n64_low_ram;	// 4 MB: each tag packed in the screen's buffer (n64_save_scratch_take)
	N64WadWriter w;
	bool ok = n64_wad_writer_begin(w, file, header, offset, &MapFileSpec, dynamic_world->current_level_number);
	recalculate_map_counts();
	std::vector<uint32> done;
	for (unsigned loop = 0; ok && loop < NUMBER_OF_SAVE_ARRAYS; ++loop)
	{
		size_t size;
#ifdef N64_GAME_INF
		bool xored_late = false;
		if (n64_low_ram && n64_save_in_pieces(w, save_data[loop].tag, ok, xored_late))
		{
			if (xored_late) done.push_back((uint32) save_data[loop].tag);
			continue;
		}
#endif
		uint8 *array_to_slam = tag_to_global_array_and_size(save_data[loop].tag, &size);
		if (size)
		{
			bool xored = false;
			ok = n64_wad_writer_add(w, save_data[loop].tag, array_to_slam, (int32) size, false, &xored);
			if (xored) done.push_back((uint32) save_data[loop].tag);
		}
		if (!n64_save_scratch_is(array_to_slam)) delete [] array_to_slam;
	}
	n64_save_scratch_on = false;
	// last: which tags are XORed, and with which level (load_level_from_map undoes it)
	std::vector<uint8> m;
	const short level = dynamic_world->current_level_number;
	m.push_back((uint8) (level >> 8)); m.push_back((uint8) level);
	for (uint32 t : done) { m.push_back(t >> 24); m.push_back(t >> 16); m.push_back(t >> 8); m.push_back(t); }
	if (ok) ok = n64_wad_writer_add(w, N64_DELTA_TAG, m.data(), (int32) m.size(), true, nullptr);
	*length = w.rel;
	n64_wad_writer_end(w);
	return ok;
}
#endif

static struct wad_data *build_save_game_wad(
	struct wad_header *header, 
	int32 *length)
{
	struct wad_data *wad= NULL;
	uint8 *array_to_slam;
	size_t size;

	wad= create_empty_wad();
	if(wad)
	{
		recalculate_map_counts();
		for(unsigned loop= 0; loop<NUMBER_OF_SAVE_ARRAYS; ++loop)
		{
			/* If there is a conversion function, let it handle it */
			array_to_slam= tag_to_global_array_and_size(save_data[loop].tag, &size);
	
			/* Add it to the wad.. */
			if(size)
			{
				wad= append_data_to_wad(wad, save_data[loop].tag, array_to_slam, size, 0);
				delete []array_to_slam;
			}
		}
#ifdef A1_N64
		if (wad)
		{
			std::vector<uint32> done;
			if (n64_xor_with_level(wad, MapFileSpec, dynamic_world->current_level_number, &done, nullptr) && !done.empty())
			{
				std::vector<uint8> m;
				short level = dynamic_world->current_level_number;
				m.push_back((uint8) (level >> 8)); m.push_back((uint8) level);
				for (uint32 t : done) { m.push_back(t >> 24); m.push_back(t >> 16); m.push_back(t >> 8); m.push_back(t); }
				wad = append_data_to_wad(wad, N64_DELTA_TAG, m.data(), m.size(), 0);
			}
		}
#endif
		if(wad) *length= calculate_wad_length(header, wad);
	}
	
	return wad;
}

/* Build save game wad holding metadata and preview image */
struct wad_data *build_meta_game_wad(
	const std::string& metadata,
	const std::string& imagedata,
	struct wad_header *header,
	int32 *length)
{
	struct wad_data *wad= NULL;
	
	wad= create_empty_wad();
	if(wad)
	{
		size_t size = metadata.length();
		if (size)
		{
			wad= append_data_to_wad(wad, SAVE_META_TAG, metadata.c_str(), size, 0);
		}

		size_t imgsize = imagedata.length();
		if (imgsize)
		{
			wad= append_data_to_wad(wad, SAVE_IMG_TAG, imagedata.c_str(), imgsize, 0);
		}
		if(wad) *length= calculate_wad_length(header, wad);
	}
	
	return wad;
}

/* Load and slam all of the arrays */
static void complete_restoring_level(
	struct wad_data *wad)
{
	ok_to_reset_scenery_solidity = false;
	/* Loading games needs this done. */
	reset_action_queues();
}


/* CP Addition: get_map_file returns a pointer to the current map file */
FileSpecifier& get_map_file()
{
	return MapFileSpec;
}

void level_has_embedded_physics_lua(int Level, bool& HasPhysics, bool& HasLua)
{
	// load the wad file and look for chunks !!??
	wad_header header;
	wad_data* wad;
	OpenedFile MapFile;
	if (open_wad_file_for_reading(get_map_file(), MapFile))
	{
		if (read_wad_header(MapFile, &header))
		{
			wad = read_indexed_wad_from_file(MapFile, &header, Level, true);
			if (wad)
			{
				size_t data_length;
				extract_type_from_wad(wad, PHYSICS_PHYSICS_TAG, &data_length);
				HasPhysics = data_length > 0;

				extract_type_from_wad(wad, LUAS_TAG, &data_length);
				HasLua = data_length > 0;
				free_wad(wad);
			}
		}
		close_wad_file(MapFile);
	}
}


/*
 *  Unpacking/packing functions
 */

static uint8 *unpack_directory_data(uint8 *Stream, directory_data *Objects, size_t Count)
{
	uint8* S = Stream;
	directory_data* ObjPtr = Objects;

	for (size_t k = 0; k < Count; k++, ObjPtr++)
	{
		StreamToValue(S,ObjPtr->mission_flags);
		StreamToValue(S,ObjPtr->environment_flags);
		StreamToValue(S,ObjPtr->entry_point_flags);
		StreamToBytes(S,ObjPtr->level_name,LEVEL_NAME_LENGTH);
	}

	assert((S - Stream) == SIZEOF_directory_data);
	return S;
}

// ZZZ: gnu cc swears this is currently unused, and I don't see any sneaky #includes that might need it...
#ifdef A1_N64
extern "C" int n64_low_ram;	// sdl2-n64: no Expansion Pak
#include <SDL2/SDL.h>
// the biggest level's counts (tools/map_max.py): 0 endpoints, 1 lines,
// 2 sides, 3 polygons; 0 when the ROM has none
uint32 n64_map_max_count(int k)
{
	// (Survival: one map a game, all much smaller than the campaign's biggest:
	// set aside for that one, its aliens' tables didn't fit)
	if (n64_survival_active) return k >= 0 && k < 4 ? n64_map_this[k] : 0;
#ifdef N64_GAME_INF
	// (Infinity's biggest level is 5 times its smallest, and room for it leaves too little for the
	// graphics: each level's own, its lists given back when it's left, goto_level)
	if (n64_low_ram) return k >= 0 && k < 4 ? n64_map_this[k] : 0;
#endif
	static bool tried = false;
	static uint32 most[4];
	if (!tried)
	{
		tried = true;
		SDL_RWops *f = SDL_RWFromFile("rom:/MapMax.n64", "rb");
		uint8 b[20];
		if (f && SDL_RWread(f, b, 1, 20) == 20 && !memcmp(b, "N6MX", 4))
			for (int i = 0; i < 4; i++)
				most[i] = ((uint32) b[4 + 4 * i] << 24) | ((uint32) b[5 + 4 * i] << 16) | ((uint32) b[6 + 4 * i] << 8) | b[7 + 4 * i];
		if (f) SDL_RWclose(f);
	}
	return k >= 0 && k < 4 ? most[k] : 0;
}
#endif
/*
static uint8 *pack_directory_data(uint8 *Stream, directory_data *Objects, int Count)
{
	uint8* S = Stream;
	directory_data* ObjPtr = Objects;

	for (int k = 0; k < Count; k++, ObjPtr++)
	{
		ValueToStream(S,ObjPtr->mission_flags);
		ValueToStream(S,ObjPtr->environment_flags);
		ValueToStream(S,ObjPtr->entry_point_flags);
		BytesToStream(S,ObjPtr->level_name,LEVEL_NAME_LENGTH);
	}

	assert((S - Stream) == SIZEOF_directory_data);
	return S;
}
*/
