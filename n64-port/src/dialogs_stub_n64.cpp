/*
 * The N64 build has no desktop dialog toolkit (Aleph One's sdl_dialogs.cpp and
 * sdl_widgets.cpp aren't built: Makefile.n64): its menus, Options screen and
 * pause menu are its own, and the preference, file, about and in-game dialogs
 * are compiled out where they're called. These are the few pieces of the
 * toolkit the rest of the game still uses: none of them shows anything.
 */
#include "cseries.h"
#include "sdl_dialogs.h"
#include "SoundManager.h"
#include "SoundManagerEnums.h"
#include "preferences.h"

void initialize_dialogs() {}
void shutdown_dialogs() {}
void n64_release_dialog_surface() {}	// (screen.cpp: when a level loads)
bool ingame_dialog_active() { return false; }
void ingame_dialog_poll() {}

// the dialog sounds (MML can change them: SoundManager.cpp's parse_mml_sounds)
int16 dialog_sound_definitions[] = {
	_snd_pattern_buffer,
	_snd_pattern_buffer,
	_snd_defender_hit,
	_snd_spht_door_obstructed,
	_snd_major_fusion_charged,
	_snd_computer_interface_page,
	_snd_computer_interface_page,
	_snd_hummer_attack,
	_snd_compiler_death
};
int16 *original_dialog_sound_definitions = NULL;
int number_of_dialog_sounds() { return NUMBER_OF_DIALOG_SOUNDS; }
void play_dialog_sound(int which)
{
	if (!(sound_preferences->flags & _mute_dialogs) && dialog_sound_definitions[which] != NONE)
		SoundManager::instance()->PlaySound(dialog_sound_definitions[which], 0, NONE);
}
