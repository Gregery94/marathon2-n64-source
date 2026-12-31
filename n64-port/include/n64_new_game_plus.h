// N64 port: New Game + (src/new_game_plus_n64.cpp)
#ifndef N64_NEW_GAME_PLUS_H
#define N64_NEW_GAME_PLUS_H
enum { N64_NEW_GAME_PLUS_PARAMETER = 1 };	// game_information.parameters: only Versus's games use them
bool n64_new_game_plus();	// is this one
void n64_new_game_plus_starts(short level);
void n64_new_game_plus_moves();	// before the level's objects are placed: its own monsters' new places
short n64_new_game_plus_instead(const struct object_location *at, short type);	// the kind that's there instead (new_monster); NONE: this one
void n64_new_game_plus_items();	// the level's SMG and magazines, and its extra enemies
extern bool n64_new_game_plus_placing;	// an extra enemy's being placed: that one, not a stronger one in its place
void n64_new_game_plus_mark_collections(bool loading);	// their pictures
void n64_new_game_plus_load_sounds();	// and sounds
// The fourth level, What About Bob?, made worse (the user's ideas)
void n64_new_game_plus_tick();	// its Hunters, once the lava's sent down; the other levels' ambushes
void n64_new_game_plus_terminal(short text);	// one's being opened
bool n64_new_game_plus_all_strong();	// every alien the stronger kind
bool n64_new_game_plus_uncounted(const struct monster_data *monster);	// not one of those that have to be killed
bool n64_new_game_plus_waiting(const struct monster_data *monster);	// stays hidden for now
// Champions and the one that keeps coming back
short n64_new_game_plus_health(const struct monster_data *monster);	// how much one of them has at first
void n64_new_game_plus_hurt(short monster_index);	// one's been hit: beaten, it may get away; dead, it drops something
bool n64_new_game_plus_leaving(const struct monster_data *monster);
void n64_monster_beams_away(short monster_index);	// GameWorld/monsters.cpp
#endif
