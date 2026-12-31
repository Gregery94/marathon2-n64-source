// N64 port: Survival (src/survival_n64.cpp)
#ifndef N64_SURVIVAL_H
#define N64_SURVIVAL_H
extern bool n64_survival_active;
// speed test (temporary, for measuring on console): 1: Survival always on Sonic
// Electronic Ball Breakers; 2: no aliens come in either. 0 for the normal game.
enum { N64_SURVIVAL_SPEED_TEST = 0 };
// speed test: where player 1 starts, so that measurements are of the same view every
// time (does nothing when N64_SURVIVAL_SPEED_TEST is 0)
struct object_location;
void n64_survival_test_start(short player_index, struct object_location *location);
void n64_survival_mark_collections();
void n64_survival_load_sounds();
void n64_survival_level_setup();
void n64_survival_tick();
void n64_survival_monster_damaged(short monster_index, short aggressor_index, int damage);
void n64_survival_monster_killed(short monster_index);
bool n64_survival_blocks_revive();
bool n64_survival_over();
int n64_survival_score();
#endif
