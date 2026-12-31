/*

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

*/

/*
 *  preprocess_map_sdl.cpp - Save game routines, SDL implementation
 *
 *  Written in 2000 by Christian Bauer
 */

#ifdef A1_N64
extern "C" int sdl_n64_save_exists(void);
extern "C" int sdl_n64_save_last_result(unsigned *kb);
extern "C" int sdl_n64_save_last_error(void);
extern "C" void sdl_n64_save_lend(int i, void *p, size_t n);
#define N64_SAVE_SLOT "save:/Marathon.sgaA"
#include "SoundManager.h"
extern void PlayInterfaceButtonSound(short);
#endif
#include "cseries.h"
#include "FileHandler.h"

#include <vector>

#include "world.h"
#include "map.h"
#include "shell.h"
#include "interface.h"
#include "game_wad.h"
#include "game_errors.h"
#include "QuickSave.h"
#ifdef A1_N64
extern "C" int n64_low_ram;	// sdl2-n64: no Expansion Pak
#endif

// From shell_sdl.cpp
extern vector<DirectorySpecifier> data_search_path;


/*
 *  Get FileSpecifiers for default data files
 */

static bool get_default_spec(FileSpecifier &file, const string &name)
{
	vector<DirectorySpecifier>::const_iterator i = data_search_path.begin(), end = data_search_path.end();
	while (i != end) {
		file = *i + name;
		if (file.Exists())
			return true;
		i++;
	}
	return false;
}

static bool get_default_spec(FileSpecifier &file, int type)
{
	char name[256];
	getcstr(name, strFILENAMES, type);
	return get_default_spec(file, name);
}

bool have_default_files(void)
{
	FileSpecifier file;
	return (get_default_spec(file, filenameDEFAULT_MAP) &&
			(get_default_spec(file, filenameIMAGES) || get_default_spec(file, filenameEXTERNAL_RESOURCES)) &&
			get_default_spec(file, filenameSHAPES8));
}

void get_default_external_resources_spec(FileSpecifier& file)
{
	get_default_spec(file, filenameEXTERNAL_RESOURCES);
}	

void get_default_map_spec(FileSpecifier &file)
{
	if (!get_default_spec(file, filenameDEFAULT_MAP))
		alert_bad_extra_file();
}

void get_default_physics_spec(FileSpecifier &file)
{
	get_default_spec(file, filenamePHYSICS_MODEL);
	// don't care if it does not exist
}

void get_default_shapes_spec(FileSpecifier &file)
{
	if (!get_default_spec(file, filenameSHAPES8))
		alert_bad_extra_file();
}

void get_default_sounds_spec(FileSpecifier &file)
{
	get_default_spec(file, filenameSOUNDS8);
	// don't care if it does not exist
}

bool get_default_music_spec(FileSpecifier &file)
{
	return get_default_spec(file, filenameMUSIC);
}

bool get_default_theme_spec(FileSpecifier &file)
{
	FileSpecifier theme = "Themes";
	theme += getcstr(temporary, strFILENAMES, filenameDEFAULT_THEME);
	return get_default_spec(file, theme.GetPath());
}

/*
 *  Choose saved game for loading
 */

bool choose_saved_game_to_load(FileSpecifier &saved_game)
{
#ifdef A1_N64
	// one save slot, in FlashRAM: no file picker
	if (!sdl_n64_save_exists())
	{
		PlayInterfaceButtonSound(Sound_ButtonFailure());
		return false;
	}
	saved_game = N64_SAVE_SLOT;
	return true;
#else
	return load_quick_save_dialog(saved_game);
#endif
}


/*
 *  Save game
 */

#ifdef A1_N64
extern "C" void n64_hud_level_gone(void);	// sdl2-n64
extern "C" void n64_al_trim(void);	// al-n64
#endif
bool save_game(void)
{
#ifdef A1_N64
	{	// one save slot, in FlashRAM (replaced by each save)
		FileSpecifier slot = N64_SAVE_SLOT;
		{	// the save is built in memory first (~100-250 KB): lend it the
			// terminal's buffers, reserved for the level and idle while saving
			extern SDL_Surface *Term_Buffer;	// screen.cpp
			extern void *n64_terminal_scratch;
			extern size_t n64_terminal_scratch_size;
			extern void n64_ensure_term_buffer();
			n64_ensure_term_buffer();
			sdl_n64_save_lend(0, Term_Buffer ? Term_Buffer->pixels : NULL, Term_Buffer ? (size_t) Term_Buffer->pitch * Term_Buffer->h : 0);
			sdl_n64_save_lend(1, n64_terminal_scratch, n64_terminal_scratch_size);
			extern SDL_Surface *n64_main_surface();	// screen.cpp
			SDL_Surface *ms = n64_main_surface();
			if (n64_low_ram && ms && ms->pixels && (size_t) ms->pitch * ms->h > N64_SAVE_TAG_ROOM)
			{	// 4 MB: the screen's buffer, idle while saving (the next frame
				// redraws it): its first 80 KB packs each tag (game_wad.cpp)
				// and then compresses, the rest holds the save as it's written
				extern void n64_rdp_sync();
				n64_rdp_sync();
				uint8 *px = (uint8 *) ms->pixels;
				sdl_n64_save_lend(1, px + N64_SAVE_TAG_ROOM, (size_t) ms->pitch * ms->h - N64_SAVE_TAG_ROOM);
				sdl_n64_save_lend(2, px, N64_SAVE_TAG_ROOM);
			}
		}
		save_game_file(slot, "", "");
		{
			unsigned kb0 = 0;
			if (n64_low_ram && !sdl_n64_save_last_result(&kb0) && !kb0 && sdl_n64_save_last_error() == 3)
			{	// 4 MB, out of memory: sounds live in their own area, but one
				// that didn't fit there is in the heap. Stopped and unloaded
				// (they load again when next played), the save tries again
				SoundManager::instance()->N64Forget(); n64_al_trim();	// (StopAllSounds only asks: those playing kept their buffers)
				n64_hud_level_gone();	// the HUD's text too
				save_game_file(slot, "", "");
			}
		}
		sdl_n64_save_lend(0, NULL, 0);
		sdl_n64_save_lend(1, NULL, 0);
		sdl_n64_save_lend(2, NULL, 0);
		if (n64_low_ram) { extern void n64_release_term_buffer(); n64_release_term_buffer(); }	// (4 MB: the sprite cache it borrowed, back)
		unsigned kb = 0;
		if (sdl_n64_save_last_result(&kb))
		{
			extern short n64_save_level;	// game_wad.cpp: dying on this level goes back to the save
			n64_save_level = dynamic_world->current_level_number;
			screen_printf("Game saved (%u KB)", kb);
			return true;
		}
		if (kb)
			screen_printf("Save failed: too big (%u KB before compression)", kb);
		else
			screen_printf(sdl_n64_save_last_error() == 3 ? "Save failed: out of memory (old save kept)" : "Save failed (code %d)", sdl_n64_save_last_error());
		return false;
	}
#endif
    bool success = create_quick_save();
    if (success)
        screen_printf("Game saved");
    else
        screen_printf("Save failed");

	return success;
}


/*
 *  Store additional data in saved game file
 */

void add_finishing_touches_to_save_file(FileSpecifier &file)
{
	// The MacOS version stores an overhead thumbnail and the level name
	// in resources. Do we want to imitate this?
}
