// N64: Gun Game, a Versus game (src/gun_game_n64.cpp). The user's idea
#ifndef N64_GUN_GAME_H
#define N64_GUN_GAME_H
extern bool n64_gun_game;	// this match is one (interface.cpp)
void n64_gun_game_start();
void n64_gun_game_born(short player);	// instead of the starting items
void n64_gun_game_killed(short victim, short aggressor, short damage_type);
void n64_gun_game_tick();
int n64_gun_game_gun(short player);	// which one they're on, from 1; every one done: still the last
int n64_gun_game_guns();	// how many there are here
long n64_gun_game_ranking(short player, short kills);
#endif
