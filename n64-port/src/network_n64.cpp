/*
 * Networking stand-ins for the N64 build (replaces Network/network_dummy.cpp,
 * whose current_game_has_balls() clashes with the real network_games.cpp).
 *
 * The game always runs with one local player. Where the real network.cpp
 * says "allowed when player_count == 1", these return true, so crosshairs,
 * the overlay map, behind view and saving work as in desktop single player.
 * Local split-screen co-op would replace this file.
 */
#include "cseries.h"
#include "map.h"
#include "network.h"
#include "network_games.h"
#include "HTTP.h"
#include <string>

void NetExit(void) {}
bool NetSync(void) { return true; }
bool NetUnSync(void) { return true; }
short NetGetLocalPlayerIndex(void) { return 0; }
short NetGetPlayerIdentifier(short) { return 0; }
short NetGetNumberOfPlayers(void) { return 1; }
void *NetGetPlayerData(short) { return NULL; }
void *NetGetGameData(void) { return NULL; }
bool NetChangeMap(struct entry_point *) { return false; }
int32 NetGetNetTime(void) { return 0; }
void display_net_game_stats(void) {}
bool network_gather(void) { return false; }
int network_join(void) { return false; }

bool NetAllowBehindview() { return true; }
bool NetAllowCrosshair() { return true; }
bool NetAllowTunnelVision() { return true; }
bool NetAllowCarnageMessages() { return true; }
bool NetAllowSavingLevel() { return true; }
bool NetAllowOverlayMap() { return true; }

std::string NetSessionIdentifier(void) { return std::string(); }
void match_starts_with_existing_players(player_start_data *, short *) {}

int32 NetGetLatency() { return NetworkStats::invalid; }
const NetworkStats &NetGetStats(int)
{
	static NetworkStats stats = { NetworkStats::invalid, NetworkStats::invalid, 0, 0 };
	return stats;
}
int32 NetGetUnconfirmedActionFlagsCount() { return 0; }
uint32 NetGetUnconfirmedActionFlag(int32) { return 0; }
void NetUpdateUnconfirmedActionFlags() {}

int32 &hub_get_minimum_send_period() { static int32 period = 0; return period; }
void hub_set_minimum_send_period(int32 period) { hub_get_minimum_send_period() = period; }

void HTTPClient::Init() {}
bool HTTPClient::Get(const std::string &) { return false; }
bool HTTPClient::Post(const std::string &, const parameter_map &) { return false; }
