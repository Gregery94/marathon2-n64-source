// N64: Infection, a Versus game (src/infection_n64.cpp). The user's idea
#ifndef N64_INFECTION_H
#define N64_INFECTION_H
#include <stdint.h>
struct player_data; struct world_point3d;
extern bool n64_infection;	// this match is one (interface.cpp)
extern bool n64_fat_kid;	// and it's INFECTION - FAT KID
extern bool n64_predator;	// or PREDATOR
enum { N64_ZOMBIE_TEAM = 0 };	// the zombies' suit: the first of the player collection's (slate), in colours of its own (Rasterizer_N64.cpp). No survivor wears it
void n64_infection_start(int players, int *colours);	// before the match: everyone's suit
bool n64_zombie(short player);
bool n64_infection_enemies(const player_data *a, const player_data *b);
bool n64_infection_born(short player);	// starting items: true: none for a zombie
void n64_infection_armed(short player);	// a survivor's own, after everyone's starting items
int n64_infection_damage(short victim, short aggressor, int amount, short type);	// what it does instead; -1: nothing
void n64_infection_killed(short victim, short aggressor);
void n64_infection_tick();
bool n64_infection_leaves_out(short item);	// the power-ups: not on the map
int n64_infection_vision(short player);	// L: a zombie's Hypervision on or off (1, 0); -1: not a zombie
int n64_infection_lived(short player);	// seconds as a survivor
int n64_infection_survivors();
int n64_predators_left();
bool n64_predator_hurt(short player, bool still);	// too hurt to fight on; still: not healed enough yet
extern "C" int n64_infection_predators();	// how many there were; 0: not Predator
bool n64_infection_out(short player);	// Predator: one life, and it's over
int n64_infection_watch_choices(short player);	// how many there are to watch
void n64_infection_watch_buttons(short player);	// ...and which: left and right
short n64_infection_watched(short player);	// whose view someone who's out sees; NONE: their own
bool n64_is_fat_kid(const player_data *p);
bool n64_at_the_back_of(const player_data *p, const world_point3d *from);	// (where a punch kills him)
float n64_infection_speed(short player);	// times everyone's
bool n64_infection_holds_lift(short platform);	// its switch does nothing just now
bool n64_infection_rises(short player);	// the first zombie, dead: back without the button
int n64_infection_note(short player, int *age);	// what to say on their view: 0 nothing, 4 the first zombie, 5 everyone else then, 6 the last one left, 7 and 8: 4 and 5 for the Fat Kid, 10 and up: the countdown, that many seconds more than 10
#endif
