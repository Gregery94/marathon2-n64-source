/* The N64's local versus matches: the lobby (src/menu_n64.cpp) fills this in,
 * Misc/interface.cpp starts the match from it. */
#ifndef N64_VERSUS_H
#define N64_VERSUS_H

struct n64_versus_setup {
	int players;        /* 2-8 (four at controllers at most), the computer players too */
	int humans;         /* those at controllers: the first ones */
	int bot_skill;      /* N64_BOT_EASY... (n64_bots.h) */
	int ports[8];       /* controller for each player: player 1 is controller 1. 4 and up: a computer player */
	int colours[8];     /* each player's suit colour, 0-7 (the player collection's): all different, or in a team game their side's */
	int teams;          /* a team game: the players in the same colour are on the same side */
	int game_type;      /* _game_of_kill_monsters (every man for himself), _game_of_king_of_the_hill, ... (map.h) */
	int level;          /* the map's level number in the map file */
	int time_minutes;   /* 0: no time limit */
	int kill_limit;     /* 0: none */
	int motion_sensor;  /* the motion tracker works */
	int demo;           /* the menu's demo: computer players only, `humans` of them shown */
	int survival;       /* Survival: co-op 1-4 on the XBLA maps (Survival.sceA; src/survival_n64.cpp) */
};

/* the lobby; false if backed out of (src/menu_n64.cpp) */
bool n64_versus_lobby(struct n64_versus_setup *setup);
/* a demo match for the main menu left alone; false: no maps (src/menu_n64.cpp) */
bool n64_demo_setup(struct n64_versus_setup *setup);
/* the results at the end of a match, until a button is pressed (src/menu_n64.cpp) */
void n64_versus_results(void);
/* a versus match is being played (interface.cpp) */
extern bool n64_versus_active;
/* INFECTION's game_type in the setup; to the game it's _game_of_kill_monsters with n64_infection on (n64_infection.h) */
enum { N64_GAME_INFECTION = 100, N64_GAME_FAT_KID, N64_GAME_PREDATOR, N64_GAME_GUN_GAME /* n64_gun_game.h */ };
/* it's a team game (Network/network_games.cpp), and a side's score, kills and
 * deaths: its players' added up. A side is known by its suit colour */
extern bool n64_team_game;
long n64_team_ranking(short team, short *kills, short *deaths);
enum { N64_TEAM_RED = 1, N64_TEAM_BLUE = 6 };	/* (the suits' colours, in the player collection) */

#endif
