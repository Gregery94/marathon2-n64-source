/* N64: computer players in Versus (src/bots_n64.cpp). They're players like the
 * others, after them in the list (player numbers `first` and up), without a
 * controller, a view or a HUD: the game asks for their action flags once a tick. */
#ifndef N64_BOTS_H
#define N64_BOTS_H
#ifdef __cplusplus
extern "C" {
#endif
int n64_view_count(void);   /* how many views: the players at controllers (without bots, everyone) */
int n64_is_bot(int player);
#ifdef __cplusplus
}
#include <stdint.h>
enum { N64_BOT_EASY, N64_BOT_NORMAL, N64_BOT_HARD, N64_BOT_RAMPANT };
void n64_bots_start(int first, int count, int skill, int views);	// (before the level's loaded; views: how many are shown, `first` but in the menu's demo)
const char *n64_bot_name(int bot, char *text, int len);	// the first is 0: its character's (from n64_bots_start on)
void n64_bots_end(void);
bool n64_bots_active(void);
uint32_t n64_bot_flags(short player);	// once a tick (marathon2.cpp)
#endif
#endif
