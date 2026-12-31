// N64 port: Aleph One's frame interpolation (GameWorld/interpolated_world.cpp)
// smooths movement between game ticks above 30 fps. The N64 runs at 30 at
// most, where the original returns before doing anything, so this keeps the
// same behaviour without its 33 KB of code (all of it in RAM).
#include "cseries.h"
#include "interpolated_world.h"

bool world_is_interpolated = false;
int movie_export_phase;

void init_interpolated_world() { world_is_interpolated = false; }
void enter_interpolated_world() {}
void exit_interpolated_world() {}
void update_interpolated_world(float) {}
void interpolate_world_view(float) {}
void track_contrail_interpolation(int16_t, int16_t) {}
bool get_interpolated_weapon_display_information(short*, weapon_display_information*) { return false; }
float get_heartbeat_fraction() { return 1.f; }
