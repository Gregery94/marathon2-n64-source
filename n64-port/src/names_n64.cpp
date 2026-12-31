/* Players' names and their records (n64_names.h) */
#include "n64_names.h"
#include <stdio.h>
#include <initializer_list>
#include <string.h>

n64_name n64_names[N64_NAMES];
uint8_t n64_worn[4];
int n64_names_changed;
extern "C" int n64_dpad_move, n64_look_inverted;	// sdl2-n64: a bit per controller

const char *n64_worn_name(int port)
{
	if (port < 0 || port > 3 || !n64_worn[port] || n64_worn[port] > N64_NAMES) return nullptr;
	const char *const s = n64_names[n64_worn[port] - 1].name;
	return *s ? s : nullptr;
}
void n64_player_label(int port, char *out, int len, const char *plain)
{
	const char *const s = n64_worn_name(port);
	if (s) snprintf(out, len, "%s", s); else snprintf(out, len, plain, port + 1);
}
void n64_name_plays(int port, int place)
{
	n64_names[place].pad = (uint8_t) ((n64_dpad_move >> port & 1) | (n64_look_inverted >> port & 1) << 1);
}
static void keep_pads()	// what's been changed since, by those with a name
{
	for (int p = 0; p < 4; p++) if (n64_worn_name(p)) n64_name_plays(p, n64_worn[p] - 1);
}
void n64_wear(int port, int place)
{
	if (port < 0 || port > 3) return;
	keep_pads();
	n64_names_changed = 1;
	for (auto &w : n64_worn) if (place >= 0 && w == place + 1) w = 0;
	n64_worn[port] = (uint8_t) (place + 1);
	if (place < 0) return;
	const int bit = 1 << port, pad = n64_names[place].pad;
	n64_dpad_move = pad & 1 ? n64_dpad_move | bit : n64_dpad_move & ~bit;
	n64_look_inverted = pad & 2 ? n64_look_inverted | bit : n64_look_inverted & ~bit;
}
void n64_wear_next(int port, const uint8_t *in)
{
	for (int k = n64_worn[port]; k < N64_NAMES; k++) {	// (from the one after its own; past the last: none)
		if (!n64_names[k].name[0]) continue;
		bool taken = false;
		for (int p = 0; p < 4; p++) taken = taken || (p != port && in[p] && n64_worn[p] == k + 1);
		if (taken) continue;
		n64_wear(port, k);
		return;
	}
	n64_wear(port, -1);
}
static void add(uint16_t &to, int n) { const int v = to + (n > 0 ? n : 0); to = (uint16_t) (v > 9999 ? 9999 : v); }	// (four figures: the screen's room)
void n64_name_match(int port, int won, int kills, int deaths)
{
	if (!n64_worn_name(port)) return;
	n64_name &n = n64_names[n64_worn[port] - 1];
	add(n.wins, won); add(n.kills, kills); add(n.deaths, deaths);
}
void n64_name_clear(int place)
{
	n64_names_changed = 1;
	memset(&n64_names[place], 0, sizeof n64_names[place]);
	for (auto &w : n64_worn) if (w == place + 1) w = 0;
}
void n64_names_pack(uint8_t *out)
{
	keep_pads();
	for (auto &n : n64_names) {
		memcpy(out, n.name, N64_NAME_LEN); out += N64_NAME_LEN;
		for (const uint16_t v : { n.wins, n.kills, n.deaths }) { *out++ = v >> 8; *out++ = v & 255; }
	}
	*out++ = n64_worn[0] << 4 | n64_worn[1]; *out++ = n64_worn[2] << 4 | n64_worn[3];
	out[0] = out[1] = 0;
	for (int i = 0; i < N64_NAMES; i++) out[i / 4] |= (n64_names[i].pad & 3) << i % 4 * 2;
}
void n64_names_unpack(const uint8_t *in)
{
	for (auto &n : n64_names) {
		for (int i = 0; i < N64_NAME_LEN; i++) n.name[i] = in[i] >= ' ' && in[i] <= 'Z' ? (char) in[i] : 0;	// (never what can't be drawn)
		n.name[N64_NAME_LEN] = 0; in += N64_NAME_LEN;
		for (uint16_t *v : { &n.wins, &n.kills, &n.deaths }) { *v = (uint16_t) (in[0] << 8 | in[1]); if (*v > 9999) *v = 9999; in += 2; }
	}
	n64_worn[0] = in[0] >> 4; n64_worn[1] = in[0] & 15; n64_worn[2] = in[1] >> 4; n64_worn[3] = in[1] & 15;
	for (int p = 0; p < 4; p++) if (!n64_worn_name(p)) n64_worn[p] = 0;
	for (int i = 0; i < N64_NAMES; i++) n64_names[i].pad = in[2 + i / 4] >> i % 4 * 2 & 3;
}
