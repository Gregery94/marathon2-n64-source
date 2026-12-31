// N64 port: the main menu's Cheats (n64_cheats_draw in src/menu_n64.cpp draws
// them; sdl_n64_cheats_menu in sdl2-n64 reads the pad and changes them; they're off again when the console is switched on)
#ifndef N64_CHEATS_H
#define N64_CHEATS_H
enum {	// one bit each, in the menu's order: as they're earned, then the two earned otherwise
	N64_CHEAT_MIRROR = 1, N64_CHEAT_GRAVITY = 2, N64_CHEAT_TURBO = 4, N64_CHEAT_SENSOR = 8, N64_CHEAT_DUAL = 16,
	N64_CHEAT_ONE_PUNCH = 32, N64_CHEAT_WEAPONS = 64, N64_CHEAT_INVISIBLE = 128, N64_CHEAT_GOD = 256,
	N64_CHEAT_FAST_PUNCH = 512, N64_CHEAT_AMMO = 1024,
	N64_CHEAT_COUNT = 11
};
// Otherwise they're earned, for good (saved with Options): in Marathon 2 by reading its secret
// terminals (k_secret_terminals, sdl_n64.c), in the others one for every N64_CHEAT_LEVELS levels
// finished; Unlimited Ammo by a score in Survival, and Fast Punch by finishing the first level in
// so many seconds of play (Tooncinator's film in tests/replays takes 75) (sdl2-n64: n64_cheats_open)
enum { N64_CHEAT_LEVELS = 2, N64_CHEAT_SCORE = 10000, N64_CHEAT_SECONDS = 90 };
#ifdef __cplusplus
extern "C" void n64_level_finished(int level, int seconds);	// (seconds: played since the game began)
extern "C" void n64_survival_scored(void);	// N64_CHEAT_SCORE reached
extern "C" void n64_unlocks_save(void);	// (the Survival one, once the game's over: writing it takes a moment)
extern "C" int n64_cheats;	// as set in the menu
extern "C" int n64_cheats_unlocked;	// all of them, by D-pad left 7 times during the boot screens or in the main menu (n64_boot_code_press, Misc/interface.cpp); until switched off or reset
extern bool n64_versus_active;	// Misc/interface.cpp (Survival too)
// for every player, in single player and co-op, and those on this list in Versus too (the user's idea). Not
// there: God Mode and Invisibility, that would spoil a match, and Turbo Enemies, with no aliens about. Some
// kinds of match leave out a few more (src/cheats_n64.cpp). Survival is always played without them, but for
// Mirror Mode (n64_mirror_on, sdl2-n64: New Game + always has it). Nothing is kept per player
enum { N64_CHEATS_VERSUS = N64_CHEAT_MIRROR | N64_CHEAT_GRAVITY | N64_CHEAT_SENSOR | N64_CHEAT_DUAL | N64_CHEAT_ONE_PUNCH | N64_CHEAT_WEAPONS | N64_CHEAT_FAST_PUNCH | N64_CHEAT_AMMO };
bool n64_cheat_in_versus(int cheat);
static inline bool n64_cheat_on(int cheat) { return (n64_cheats & cheat) && (!n64_versus_active || n64_cheat_in_versus(cheat)); }
#else
extern int n64_cheats, n64_cheats_unlocked;
#endif
#endif
