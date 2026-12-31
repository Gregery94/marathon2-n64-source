/* Players' names (src/names_n64.cpp): eight of them, kept with the settings, each with what it has won, killed and died
 * in Versus. A controller wears one, or none: then it's "Player 2", as ever. The user's idea */
#ifndef N64_NAMES_H
#define N64_NAMES_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { N64_NAMES = 8, N64_NAME_LEN = 8, N64_NAMES_BYTES = N64_NAMES * (N64_NAME_LEN + 6) + 4 };
struct n64_name { char name[N64_NAME_LEN + 1]; uint16_t wins, kills, deaths; uint8_t pad; };   /* name "": a free place; pad: how they play, 1 D-pad movement, 2 inverted look */
extern struct n64_name n64_names[N64_NAMES];
extern uint8_t n64_worn[4];                      /* a controller's name: its place + 1; 0: none */
extern int n64_names_changed;                    /* since they were last written to the save memory */
const char *n64_worn_name(int port);             /* 0: none */
void n64_player_label(int port, char *out, int len, const char *plain);   /* the name, or plain ("PLAYER %d") */
void n64_wear(int port, int place);              /* (-1: none); off whoever else wore it. The controller plays as that name does (none: as it did) */
void n64_wear_next(int port, const uint8_t *in); /* the next one nobody in (in[port]) has, or none */
void n64_name_plays(int port, int place);         /* that name plays as this controller does now */
void n64_name_match(int port, int won, int kills, int deaths);
void n64_name_clear(int place);
void n64_names_pack(uint8_t *out);               /* N64_NAMES_BYTES of them; all 0: no names (what older saves hold) */
void n64_names_unpack(const uint8_t *in);
void n64_names_screen(int port);                 /* src/menu_n64.cpp: pick, write, rename and erase */
void n64_settings_keep(void);                    /* sdl2-n64: written to the save memory */
#ifdef __cplusplus
}
#endif
#endif
