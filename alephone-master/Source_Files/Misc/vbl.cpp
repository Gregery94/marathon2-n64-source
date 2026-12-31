/*
VBL.C

	Copyright (C) 1991-2001 and beyond by Bungie Studios, Inc.
	and the "Aleph One" developers.
 
	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	This license is contained in the file "COPYING",
	which is included with this source code; it is available online at
	http://www.gnu.org/licenses/gpl.html

Friday, August 21, 1992 7:06:54 PM

Tuesday, November 17, 1992 3:53:29 PM
	the new task of the vbl controller is only to move the player.  this is necessary for
	good control of the game.  everything else (doors, monsters, projectiles, etc) will
	be moved immediately before the next frame is drawn, based on delta-time values.
	collisions (including the player with walls) will also be handled at this time.
Thursday, November 19, 1992 1:27:23 AM
	the enumeration 'turning_head' had to be changed to '_turn_not_rotate' to make this
	file compile.  go figure.
Wednesday, December 2, 1992 2:31:05 PM
	the world doesn’t change while the mouse button is pressed.
Friday, January 15, 1993 11:19:11 AM
	the world doesn’t change after 14 ticks have passed without a screen refresh.
Friday, January 22, 1993 3:06:32 PM
	world_ticks was never being initialized to zero.  hmmm.
Saturday, March 6, 1993 12:23:48 PM
	at exit, we remove our vbl task.
Sunday, May 16, 1993 4:07:47 PM
	finally recoding everything
Monday, August 16, 1993 10:22:17 AM
	#ifdef CHARLES added.
Saturday, August 21, 1993 12:35:29 PM
	from pathways VBL_CONTROLLER.C.
Sunday, May 22, 1994 8:51:15 PM
	all the world physics has been moved into PHYSICS.C; all we do now is maintain and
	distribute a circular queue of keyboard flags (we're the keyboard_controller, not the
	movement_controller).
Thursday, June 2, 1994 12:55:52 PM
	gee, now we don’t even maintain the queue we just send our actions to PLAYER.C.
Tuesday, July 5, 1994 9:27:49 PM
	nuked most of the shit in here. changed the vbl task to a time
	manager task. the only functions from the old vbl.c that remain are precalculate_key_information()
	and parse_keymap().
Thursday, July 7, 1994 11:59:32 AM
	Added recording/replaying
Wednesday, August 10, 1994 2:44:57 PM
	added caching system for FSRead.
Friday, January 13, 1995 11:38:51 AM  (Jason')
	fixed the 'a' key getting blacklisted.

Jan 30, 2000 (Loren Petrich)
	Did some typecasts

Jul 7, 2000 (Loren Petrich)
	Added Ben Thompson's ISp-support changes

Aug 12, 2000 (Loren Petrich):
	Using object-oriented file handler

Aug 26, 2000 (Loren Petrich):
	Created alternative to SetLength(): delete a file, then re-create it.
	This should be more stdio-friendly.

Feb 20, 2002 (Woody Zenfell):
    Uses GetRealActionQueues()->enqueueActionFlags() rather than queue_action_flags().
*/

#include "cseries.h"
#ifdef A1_N64
#include "n64_bots.h"	// N64: computer players (src/bots_n64.cpp)
#endif
#include <string.h>
#include <stdlib.h>

#include <boost/algorithm/string/predicate.hpp>

#include "map.h"
#include "interface.h"
#include "shell.h"
#include "preferences.h"
#include "Logging.h"
#include "mouse.h"
#include "player.h"
#include "key_definitions.h"
#include "tags.h"
#include "vbl.h"
#include "FileHandler.h"
#include "Packing.h"
#include "ActionQueues.h"
#include "computer_interface.h"
#include "Console.h"
#include "joystick.h"
#include "Movie.h"
#include "InfoTree.h"

/* ---------- constants */

#define RECORD_CHUNK_SIZE            (MAXIMUM_QUEUE_SIZE/2)
#define END_OF_RECORDING_INDICATOR  (RECORD_CHUNK_SIZE+1)
#define MAXIMUM_TIME_DIFFERENCE     15 // allowed between heartbeat_count and dynamic_world->tick_count
#define MAXIMUM_NET_QUEUE_SIZE       8
#define DISK_CACHE_SIZE             ((sizeof(int16)+sizeof(uint32))*100)
#define MAXIMUM_REPLAY_SPEED         5
#define MINIMUM_REPLAY_SPEED        -5

/* ---------- macros */

#define INCREMENT_QUEUE_COUNTER(c) { (c)++; if ((c)>=MAXIMUM_QUEUE_SIZE) (c) = 0; }

// LP: fake portable-files stuff
inline short memory_error() {return 0;}

/* ---------- structures */
#include "vbl_definitions.h"

/* ---------- globals */

static int32 heartbeat_count;
static bool input_task_active;
static timer_task_proc input_task;

// LP: defined this here so it will work properly
static FileSpecifier FilmFileSpec;
static OpenedFile FilmFile;

struct replay_private_data replay;

#ifdef DEBUG
ActionQueue *get_player_recording_queue(
	short player_index)
{
	assert(replay.recording_queues);
	assert(player_index>=0 && player_index<MAXIMUM_NUMBER_OF_PLAYERS);
	
	return (replay.recording_queues+player_index);
}
#endif

/* ---------- private prototypes */
static void remove_input_controller(void);
static void save_recording_queue_chunk(short player_index);
static void read_recording_queue_chunks(void);
static short pull_flags_from_recording(short count);
// LP modifications for object-oriented file handling; returns a test for end-of-file
static bool vblFSRead(OpenedFile& File, int32 *count, void *dest, bool& HitEOF);
static void record_action_flags(short player_identifier, const uint32 *action_flags, short count);
static short get_recording_queue_size(short which_queue);

static uint8 *unpack_recording_header(uint8 *Stream, recording_header *Objects, size_t Count);
static uint8 *pack_recording_header(uint8 *Stream, recording_header *Objects, size_t Count);
static uint8* unpack_recording_extension_header(uint8* Stream, recording_extension_header* Objects, size_t Count);
static uint8* pack_recording_extension_header(uint8* Stream, recording_extension_header* Objects, size_t Count);
static bool handle_replay_extension();

// #define DEBUG_REPLAY

#ifdef DEBUG_REPLAY
static void open_stream_file(void);
static void debug_stream_of_flags(uint32 action_flag, short player_index);
static void close_stream_file(void);
#endif

/* ---------- code */
void initialize_keyboard_controller(
	void)
{
	ActionQueue *queue;
	short player_index;
	
//	vassert(NUMBER_OF_KEYS == NUMBER_OF_STANDARD_KEY_DEFINITIONS,
//		csprintf(temporary, "NUMBER_OF_KEYS == %d, NUMBER_OF_KEY_DEFS = %d. Not Equal!", NUMBER_OF_KEYS, NUMBER_OF_STANDARD_KEY_DEFINITIONS));
	
	// get globals initialized
	heartbeat_count= 0;
	input_task_active= false;
	obj_clear(replay);

	input_task= install_timer_task(TICKS_PER_SECOND, input_controller);
	assert(input_task);
	
	atexit(remove_input_controller);
	
	/* Allocate the recording queues */	
	replay.recording_queues = new ActionQueue[MAXIMUM_NUMBER_OF_PLAYERS];
	
	/* Allocate the individual ones */
	for (player_index= 0; player_index<MAXIMUM_NUMBER_OF_PLAYERS; player_index++)
	{
		queue= get_player_recording_queue(player_index);
		queue->read_index= queue->write_index = 0;
#if defined(A1_N64) && defined(N64_GAME_INF)
		// (never more than 4 players here; Infinity's biggest levels need the 8 KB on 4 MB)
		queue->buffer= player_index < 4 ? new uint32[MAXIMUM_QUEUE_SIZE] : get_player_recording_queue(0)->buffer;
#else
		queue->buffer= new uint32[MAXIMUM_QUEUE_SIZE];
#endif
	}
	enter_mouse(0);
}

void set_keyboard_controller_status(
	bool active)
{
	input_task_active= active;

	// flush events when changing game state
	SDL_PumpEvents();
	SDL_FlushEvents(SDL_KEYDOWN, SDL_KEYUP);
	SDL_FlushEvents(SDL_MOUSEMOTION, SDL_MOUSEWHEEL);
	SDL_FlushEvents(SDL_CONTROLLERAXISMOTION, SDL_CONTROLLERBUTTONUP);

	// We enable/disable mouse control here
	if (active) {
		enter_mouse(input_preferences->input_device);
                enter_joystick();
        } else {
		exit_mouse(input_preferences->input_device);
                exit_joystick();
        }
	
	/******************************************************************************************/
}

bool get_keyboard_controller_status(
	void)
{
	return input_task_active;
}

int32 get_heartbeat_count(
	void)
{
	return heartbeat_count;
}

void sync_heartbeat_count(
	void)
{
	heartbeat_count= dynamic_world->tick_count;
}

void increment_replay_speed(
	void)
{
	if (replay.replay_speed < MAXIMUM_REPLAY_SPEED) replay.replay_speed++;
}

void decrement_replay_speed(
	void)
{
	if (replay.replay_speed > MINIMUM_REPLAY_SPEED) replay.replay_speed--;
}

void set_replay_speed(short speed)
{
	replay.replay_speed = speed;
}

int get_replay_speed()
{
	return replay.replay_speed;
}

bool game_is_being_replayed()
{
	return replay.game_is_being_replayed;
}

bool is_saved_game_replay()
{
	return game_is_being_replayed() && 
		replay.extension_header.extension_type == recording_extension_type::saved_game_wad;
}

void increment_heartbeat_count(int value)
{
	heartbeat_count+=value;
}

bool has_recording_file(void)
{
	FileSpecifier File;
	return get_recording_filedesc(File);
}

bool first_frame_rendered = true;

/* Called by the time manager task in vbl_macintosh.c */
#ifdef A1_N64
// Co-op: player 2's action flags for one tick, from controller 2, laid out
// like player 1's (sdl2-n64): stick turns (same curve) and moves, C-left/right
// sidestep, R fires, Z alternate fire, A action, B tap/hold next/previous
// weapon, C-up/down look (accelerating), D-left glance (closes the map if open), D-right map, A held
// swims (player.cpp), L auto-aim on/off. Always runs, swims only with A.
extern "C" int sdl_n64_pad_state(int port, uint32_t *buttons, int *sx, int *sy);
extern "C" float sdl_n64_turn_curve(int v);
extern "C" float sdl_n64_stick_look(int port);
enum { P2_A = 1, P2_B = 2, P2_Z = 4, P2_DU = 16, P2_DD = 32, P2_DL = 64, P2_DR = 128, P2_L = 256, P2_R = 512,
       P2_CU = 1024, P2_CD = 2048, P2_CL = 4096, P2_CR = 8192 };
// Which controller drives each player: the lowest controller first,
// in co-op (n64_join_player) and in versus (interface.cpp)
int n64_player_port[8] = { 0, 1, 2, 3 };	// (computer players: 4 and up)
// L: auto-aim off/on for that player, in single player and co-op (versus
// keeps it on for everyone)
extern bool n64_autoaim_off[4];	// weapons.cpp
extern "C" int n64_autoaim_toggle_req;	// sdl2-n64: player 1 pressed L
extern "C" void sdl_n64_autoaim_note(int player, int on);	// sdl2-n64: says so in that player's view
extern "C" int n64_player_of_port(int port)	// who a controller drives (-1: nobody yet)
{
	for (int i = 0; dynamic_world && i < dynamic_world->player_count && i < 4; i++) if (n64_player_port[i] == port) return i;
	return -1;
}
extern "C" int n64_port_in_terminal(int port)	// is the player it drives reading one
{
	const int player = n64_player_of_port(port);
	return player >= 0 && player_in_terminal_mode(player);
}
int n64_pads_resumed = 0;	// a bit per controller: the game was paused since it was last read (interface.cpp)
#include "n64_infection.h"
static void n64_toggle_autoaim(int player)
{
	if (n64_infection)
	{	// Infection: L is a zombie's Hypervision (the user's idea: Versus has no auto-aim switch)
		const int on = n64_infection_vision(player);
		if (on >= 0) sdl_n64_autoaim_note(player, 2 + on);
		return;
	}
	if ((GET_GAME_OPTIONS() & _multiplayer_game) && GET_GAME_TYPE() != _game_of_cooperative_play) return;
	n64_autoaim_off[player] = !n64_autoaim_off[player];
	sdl_n64_autoaim_note(player, !n64_autoaim_off[player]);
}
extern "C" int n64_map_see_through;	// sdl2-n64: a bit per player
void n64_map_zoom(short player, int by);	// screen.cpp
// action flags for player `player` (1-3) from its controller, with that
// player's own held-button state
static uint32 n64_player_action_flags(int player)
{
	uint32_t b; int sx, sy;
	if (player < 1 || player > 3 || n64_player_port[player] > 3 || !sdl_n64_pad_state(n64_player_port[player], &b, &sx, &sy)) return 0;
	struct pad_state { uint32_t prev; int b_ticks, b_used, look_ticks, look_dir, next_pulse, prev_pulse; uint32 term_last; bool in_term, map_held; };
	static pad_state states[4];
	const int port = n64_player_port[player];
	pad_state &st = states[port];	// (by controller: a player's number changes when one before them drops out)
	if (n64_pads_resumed >> port & 1)
	{	// what's held from the pause menu isn't a new press (its A opened doors)
		n64_pads_resumed &= ~(1 << port);
		st.prev = b; st.b_used = 1; st.in_term = false;	// (nor in a terminal: it takes what's held as it opens)
	}
	// in a terminal: its keys, as player 1's (computer_interface.cpp's
	// terminal_keys): A next, B leave, D-pad or stick up/down page; each
	// press counts once, and whatever is held on the way in doesn't
	if (player_in_terminal_mode(player))
	{
		enum { T_ABORT = _action_trigger_state, T_PAGE_DOWN = _turning_right, T_PAGE_UP = _turning_left, T_NEXT = _left_trigger_state };
		uint32 raw = 0;
		if (b & P2_A) raw |= T_NEXT;
		if (b & P2_B) raw |= T_ABORT;
		if ((b & P2_DU) || sy > 40) raw |= T_PAGE_UP;
		if ((b & P2_DD) || sy < -40) raw |= T_PAGE_DOWN;
		if (!st.in_term) { st.in_term = true; st.term_last = raw; }
		const uint32 flags = raw & ~st.term_last;
		st.term_last = raw;
		st.prev = b;
		return flags;
	}
	if (st.in_term) { st.in_term = false; st.b_ticks = 0; st.b_used = 1; }	// B that left the terminal isn't a weapon switch
	uint32_t &prev = st.prev;
	int &b_ticks = st.b_ticks, &b_used = st.b_used, &look_ticks = st.look_ticks, &look_dir = st.look_dir,
		&next_pulse = st.next_pulse, &prev_pulse = st.prev_pulse;
	uint32 flags = 0;
	{	// run on land; under water the same flag is swimming: A held
		const bool under = (get_player_data(player)->variables.flags & _HEAD_BELOW_MEDIA_BIT) != 0;
		if (!under || (b & P2_A)) flags |= _run_dont_walk;
	}
	if (sy > 8) flags |= _moving_forward;
	else if (sy < -8) flags |= _moving_backward;
	if (b & P2_CL) flags |= _sidestepping_left;
	if (b & P2_CR) flags |= _sidestepping_right;
	if (b & P2_R) flags |= _left_trigger_state;	// R fires (the primary trigger), Z the alternate fire
	if (b & P2_Z) flags |= _right_trigger_state;
	if ((b & P2_A) && !(prev & P2_A)) flags |= _action_trigger_state;	// once per press, as player 1's (latched)
	// The D-pad and the map, just as player 1's (sdl_n64.c; the user's wish): closed, any press opens it,
	// and does nothing else until it's let go; open, left or right changes to its lines over the game,
	// then closes it; up and down zoom
	{
		enum { ANY = P2_DU | P2_DD | P2_DL | P2_DR };
		const bool map_open = PLAYER_HAS_MAP_OPEN(get_player_data(player));
		const uint32_t press = b & ~prev & ANY;
		if (!(b & ANY)) st.map_held = false;
		if (!map_open) {
			n64_map_see_through &= ~(1 << player);	// (it opens as the full map each time)
			if (press && !st.map_held) { st.map_held = true; flags |= _toggle_map; }
		}
		else if (press && !st.map_held) {
			if (!(press & (P2_DL | P2_DR))) n64_map_zoom(player, press & P2_DU ? 1 : -1);
			else if (n64_map_see_through >> player & 1) { st.map_held = true; flags |= _toggle_map; }
			else n64_map_see_through |= 1 << player;
		}
	}
	if ((b & P2_L) && !(prev & P2_L)) n64_toggle_autoaim(player);
	// B: tap = next weapon, held a third of a second = previous. One tick each: these flags
	// go straight to the game, which switches once for every tick it sees one (player 1's are
	// latched in parse_keymap). At 3 ticks a player with three weapons came back to the same one
	if (b & P2_B) {
		if (!(prev & P2_B)) { b_ticks = 0; b_used = 0; }
		// B with the map open: closes it (and isn't a weapon switch)
		if (PLAYER_HAS_MAP_OPEN(get_player_data(player))) {
			if (!(prev & P2_B)) flags |= _toggle_map;
			b_used = 1;
		}
		if (++b_ticks >= 10 && !b_used) { b_used = 1; prev_pulse = 1; }
	} else if (prev & P2_B) {
		if (!b_used) next_pulse = 1;
	}
	if (next_pulse > 0) { flags |= _cycle_weapons_forward; next_pulse--; }
	if (prev_pulse > 0) { flags |= _cycle_weapons_backward; prev_pulse--; }
	// turning and looking: angle changes, as process_joystick_axes makes them
	const float turn = sdl_n64_turn_curve(sx);
	const int dir = (b & P2_CU) ? 1 : (b & P2_CD) ? -1 : 0;	// (up is positive here; C-up looks up, as player 1's)
	if (dir != look_dir) { look_dir = dir; look_ticks = 0; }
	float look = 0;
	if (dir) {
		float t = (float) look_ticks++ / 15.f;	// full speed after half a second (30 ticks/s)
		if (t > 1.f) t = 1.f;
		look = dir * (0.10f + 0.90f * t * t);
	}
	else look = sdl_n64_stick_look(port);	// (D-PAD MOVEMENT: the stick looks)
	constexpr float angle_per_norm = 768/63.f;
	const fixed_angle dyaw = static_cast<fixed_angle>(turn * angle_per_norm * FIXED_ONE);
	const fixed_angle dpitch = static_cast<fixed_angle>(look * angle_per_norm * FIXED_ONE);
	// encoded as process_aim_input does, but for this player (that one keeps
	// player 1's leftover fractions of a turn, and reads player 1's motion)
	const physics_variables &phys = get_player_data(player)->variables;
	auto encode = [](fixed_angle theta, int bits) -> uint32 {
		const angle bias = (1 << bits) / 2, limit = bias / 2;
		angle a = theta ? SGN(theta) * std::max<angle>(1, std::abs(theta / FIXED_ONE)) : 0;
		a = A1_PIN(a, -limit, limit);
		return (uint32) ((a + bias) & ((1 << bits) - 1));
	};
	if (!(flags & _override_absolute_yaw) && (dyaw || phys.angular_velocity))
		flags = SET_ABSOLUTE_YAW(flags, encode(dyaw, ABSOLUTE_YAW_BITS)) | _absolute_yaw_mode;
	if (!(flags & _override_absolute_pitch) && !(phys.flags & _RECENTERING_BIT) &&
		(dpitch || phys.vertical_angular_velocity || dont_auto_recenter()))
		flags = SET_ABSOLUTE_PITCH(flags, encode(dpitch, ABSOLUTE_PITCH_BITS)) | _absolute_pitch_mode;
	prev = b;
	return flags;
}
#endif

bool input_controller(
	void)
{
	if (input_task_active || Movie::instance()->IsRecording())
	{
		if((heartbeat_count-dynamic_world->tick_count) < ((first_frame_rendered || game_is_networked) ? MAXIMUM_TIME_DIFFERENCE : 1))
		{
			if (game_is_networked) // input from network
			{
				; // all handled elsewhere now. (in network.c)
			}
			else if (replay.game_is_being_replayed) // input from recorded game file
			{
				static short phase= 0; /* When this gets to 0, update the world */

				/* Minimum replay speed is a pause. */
				if(replay.replay_speed != MINIMUM_REPLAY_SPEED)
				{
					if (replay.replay_speed > 0 || (--phase<=0))
					{
						short flag_count= MAX(replay.replay_speed, 1);
						flag_count = pull_flags_from_recording(flag_count);
					
						if (!flag_count) // oops. silly me.
						{
							if (replay.have_read_last_chunk)
							{
								assert(get_game_state()==_game_in_progress || get_game_state()==_switch_demo);
								set_game_state(_switch_demo);
							}
						}
						else
						{	
							/* Increment the heartbeat.. */
							heartbeat_count+= flag_count;
						}
	
						/* Reset the phase-> doesn't matter if the replay speed is positive */					
						/* +1 so that replay_speed 0 is different from replay_speed 1 */
						phase= -(replay.replay_speed) + 1;
					}
				}
			}
			else // then getting input from the keyboard/mouse
			{
				uint32 action_flags= parse_keymap();
#ifdef A1_N64
				if (n64_autoaim_toggle_req) { n64_autoaim_toggle_req = 0; n64_toggle_autoaim(0); }
#endif
				
				process_action_flags(local_player_index, &action_flags, 1);
#ifdef A1_N64
				// co-op: every player needs flags each tick; player 2's come
				// straight from controller 2
				for (int p = 1; p < dynamic_world->player_count; p++)
				{	// the other players (co-op, versus): their own controllers
					uint32 flags_p = n64_is_bot(p) ? 0 : n64_player_action_flags(p);	// (a computer player's: marathon2.cpp)
					GetRealActionQueues()->enqueueActionFlags(p, &flags_p, 1);
				}
#endif
				heartbeat_count++; // ba-doom
			}
		} else {
// dprintf("Out of phase.. (%d);g", heartbeat_count - dynamic_world->tick_count);
		}
	}
	
	return true; // tells the time manager library to reschedule this task
}

void process_action_flags(
	short player_identifier, 
	const uint32 *action_flags, 
	short count)
{
	if (replay.game_is_being_recorded)
	{
		record_action_flags(player_identifier, action_flags, count);
	}
	
	GetRealActionQueues()->enqueueActionFlags(player_identifier, action_flags, count);
}

static void record_action_flags(
	short player_identifier, 
	const uint32 *action_flags, 
	short count)
{
	short index;
	ActionQueue  *queue;
	
	queue= get_player_recording_queue(player_identifier);
	assert(queue && queue->write_index >= 0 && queue->write_index < MAXIMUM_QUEUE_SIZE);
	for (index= 0; index<count; index++)
	{
		*(queue->buffer + queue->write_index) = *action_flags++;
		INCREMENT_QUEUE_COUNTER(queue->write_index);
		if (queue->write_index == queue->read_index)
		{
			dprintf("blew recording queue for player %d", player_identifier);
		}
	}
}

/*********************************************************************************************
 *
 * Function: save_recording_queue_chunk
 * Purpose:  saves one chunk of the queue to the recording file, using run-length encoding.
 *
 *********************************************************************************************/
void save_recording_queue_chunk(
	short player_index)
{
	uint8 *location;
	uint32 last_flag, count, flag = 0;
	int16 i, run_count, num_flags_saved, max_flags;
	static uint8 *buffer= NULL;
	ActionQueue *queue;
	
	// The data format is (run length (int16)) + (action flag (uint32))
	int DataSize = sizeof(int16) + sizeof(uint32);
	
	if (buffer == NULL)
		buffer = new byte[RECORD_CHUNK_SIZE * DataSize];
	
	location= buffer;
	count= 0; // keeps track of how many bytes we'll save.
	last_flag= (uint32)NONE;

	queue= get_player_recording_queue(player_index);
	
	// don't want to save too much stuff
	max_flags= MIN(RECORD_CHUNK_SIZE, get_recording_queue_size(player_index)); 

	// save what's in the queue
	run_count= num_flags_saved= 0;
	for (i = 0; i<max_flags; i++)
	{
		flag = queue->buffer[queue->read_index];
		INCREMENT_QUEUE_COUNTER(queue->read_index);
		
		if (i && flag != last_flag)
		{
			ValueToStream(location,run_count);
			ValueToStream(location,last_flag);
			count += DataSize;
			num_flags_saved += run_count;
			run_count = 1;
		}
		else
		{
			run_count++;
		}
		last_flag = flag;
	}
	
	// now save the final run
	ValueToStream(location,run_count);
	ValueToStream(location,last_flag);
	count += DataSize;
	num_flags_saved += run_count;
	
	if (max_flags<RECORD_CHUNK_SIZE)
	{
		short end_indicator = END_OF_RECORDING_INDICATOR;
		ValueToStream(location,end_indicator);
		int32 end_flag = 0;
		ValueToStream(location,end_flag);
		count += DataSize;
		num_flags_saved += RECORD_CHUNK_SIZE-max_flags;
	}
	
	FilmFile.Write(count,buffer);
	replay.header.length+= count;
		
	vwarn(num_flags_saved == RECORD_CHUNK_SIZE,
		csprintf(temporary, "bad recording: %d flags, max=%d, count = %u;dm #%p #%u", num_flags_saved, max_flags,
			count, buffer, count));
}

/*********************************************************************************************
 *
 * Function: pull_flags_from_recording
 * Purpose:  remove one flag from each queue from the recording buffer.
 * Returns:  number of flags actually pulled
 *
 *********************************************************************************************/
static short pull_flags_from_recording(
	short count)
{
	short true_count = count;
	for (short player_index = 0; player_index < dynamic_world->player_count; player_index++)
	{
		ActionQueue* queue = get_player_recording_queue(player_index);
		for (short index = 0; index < count; index++)
		{
			if (get_recording_queue_size(player_index) != 0)
			{
#ifdef DEBUG_REPLAY
				debug_stream_of_flags(*(queue->buffer + queue->read_index), player_index);
#endif
				GetRealActionQueues()->enqueueActionFlags(player_index, queue->buffer + queue->read_index, 1);
				INCREMENT_QUEUE_COUNTER(queue->read_index);
			}
			else {
				true_count = index;
				break;
			}
		}
	}
	
	return true_count;
}

static short get_recording_queue_size(
	short which_queue)
{
	short size;
	ActionQueue *queue= get_player_recording_queue(which_queue);

	/* Note that this is a circular queue */
	size= queue->write_index-queue->read_index;
	if(size<0) size+= MAXIMUM_QUEUE_SIZE;
	
	return size;
}

void set_recording_header_data(
	short number_of_players, 
	short level_number, 
	uint32 map_checksum,
	short version, 
	struct player_start_data *starts, 
	struct game_data *game_information)
{
	assert(!replay.valid);
	obj_clear(replay.header);
	replay.header.num_players= number_of_players;
	replay.header.level_number= level_number;
	replay.header.map_checksum= map_checksum;
	replay.header.version= version;
	objlist_copy(replay.header.starts, starts, MAXIMUM_NUMBER_OF_PLAYERS);
	obj_copy(replay.header.game_information, *game_information);
	// Use the packed size here!!!
	replay.header.length= SIZEOF_recording_header;
}

void get_recording_header_data(
	short *number_of_players, 
	short *level_number, 
	uint32 *map_checksum,
	short *version, 
	struct player_start_data *starts, 
	struct game_data *game_information)
{
	assert(replay.valid);
	*number_of_players= replay.header.num_players;
	*level_number= replay.header.level_number;
	*map_checksum= replay.header.map_checksum;
	*version= replay.header.version;
	objlist_copy(starts, replay.header.starts, MAXIMUM_NUMBER_OF_PLAYERS);
	obj_copy(*game_information, replay.header.game_information);
}

extern int movie_export_phase;
extern bool load_saved_game_from_flat_data(byte* saved_flat_data);

bool setup_for_replay_from_file(
	FileSpecifier& File,
	uint32 map_checksum,
	bool prompt_to_export)
{
#ifdef A1_N64
	return false;	// no films on the N64
#endif
	bool successful= false;

	(void)(map_checksum);
	
	FilmFileSpec = File;
	if (FilmFileSpec.Open(FilmFile))
	{
		replay.valid= true;
		replay.have_read_last_chunk = false;
		replay.game_is_being_replayed = true;
		assert(!replay.resource_data);
		replay.resource_data= NULL;
		replay.resource_data_size= 0l;
		replay.film_resource_offset= NONE;
		movie_export_phase = 0;
		
		byte Header[SIZEOF_recording_header];
		FilmFile.Read(SIZEOF_recording_header,Header);
		unpack_recording_header(Header,&replay.header,1);
		replay.header.game_information.cheat_flags = _allow_crosshair | _allow_tunnel_vision | _allow_behindview | _allow_overlay_map;

		replay.extension_header.extension_type = recording_extension_type::none;
		replay.extension_header.length = 0;

		int file_length;
		FilmFile.GetLength(file_length);

		successful = file_length > replay.header.length ? handle_replay_extension() : use_map_file(replay.header.map_checksum);
	
		/* Set to the mapfile this replay came from.. */
		if (successful)
		{
			replay.fsread_buffer= new char[DISK_CACHE_SIZE];
			replay.location_in_cache= NULL;
			replay.bytes_in_cache= 0;
			replay.replay_speed= 1;
			
#ifdef DEBUG_REPLAY
			open_stream_file();
#endif
			if (prompt_to_export)
				Movie::instance()->PromptForRecording();
		} else {
			/* Tell them that this map wasn't found.  They lose. */
			alert_user(infoError, strERRORS, cantFindReplayMap, 0);
			replay.valid= false;
			replay.game_is_being_replayed= false;
			FilmFile.Close();
		}
	}
	
	return successful;
}

void set_recording_saved_wad_data(const std::vector<byte>& saved_wad_data)
{
	replay.saved_wad_data = saved_wad_data;
}

/* Note that we _must_ set the header information before we start recording!! */
void start_recording(
	void)
{
	assert(!replay.valid);
	replay.valid= true;
#ifdef A1_N64
	return;	// no films on the N64: games are never recorded
#endif
	
	if(get_recording_filedesc(FilmFileSpec))
		FilmFileSpec.Delete();

	if (FilmFileSpec.Create(_typecode_film))
	{
		/* I debate the validity of fsCurPerm here, but Alain had it, and it has been working */
		if (FilmFileSpec.Open(FilmFile,true))
		{
			replay.game_is_being_recorded= true;
	
			// save a header containing information about the game.
			byte Header[SIZEOF_recording_header];
			pack_recording_header(Header,&replay.header,1);
			FilmFile.Write(SIZEOF_recording_header,Header);
		}
	}
}

void stop_recording(
	void)
{
	if (replay.game_is_being_recorded)
	{
		replay.game_is_being_recorded = false;
		
		short player_index;
		int32 total_length;

		assert(replay.valid);
		for (player_index= 0; player_index<dynamic_world->player_count; player_index++)
		{
			save_recording_queue_chunk(player_index);
		}

		/* Rewrite the header, since it has the new length */
		FilmFile.SetPosition(0);
		byte Header[SIZEOF_recording_header];
		pack_recording_header(Header,&replay.header,1);

		// ZZZ: removing code that does stuff from assert() argument.  BUT...
		// should we really be asserting on this anyway?  I mean, the write could fail
		// in 'normal operation' too, not just when we screwed something up in writing the program?
		bool successfulWrite = FilmFile.Write(SIZEOF_recording_header,Header);
		assert(successfulWrite);

		bool has_extension_header = false;
		replay.extension_header.length = 0;
		replay.extension_header.extension_type = recording_extension_type::none;

		int extension_data_length = 0;
		byte* extension_data = nullptr;

		if (replay.saved_wad_data.size())
		{
			extension_data_length = replay.saved_wad_data.size();
			extension_data = replay.saved_wad_data.data();
			replay.extension_header.extension_type = recording_extension_type::saved_game_wad;
			replay.extension_header.length = SIZEOF_recording_extension_header + replay.saved_wad_data.size();
			has_extension_header = true;
		}

		if (has_extension_header)
		{
			FilmFile.SetPosition(replay.header.length);
			byte extension_header[SIZEOF_recording_extension_header];
			pack_recording_extension_header(extension_header, &replay.extension_header, 1);

			successfulWrite = FilmFile.Write(SIZEOF_recording_extension_header, extension_header);
			assert(successfulWrite);

			FilmFile.SetPosition(replay.header.length + SIZEOF_recording_extension_header);
			successfulWrite = FilmFile.Write(extension_data_length, extension_data);
			assert(successfulWrite);
		}
		
		FilmFile.GetLength(total_length);
		assert(total_length==replay.header.length + replay.extension_header.length);
		
		FilmFile.Close();
	}

	replay.saved_wad_data.clear();
	replay.valid= false;
}

bool handle_replay_extension()
{
	bool successful = false;
	FilmFile.SetPosition(replay.header.length);
	byte extension_header[SIZEOF_recording_extension_header];
	FilmFile.Read(SIZEOF_recording_extension_header, extension_header);
	unpack_recording_extension_header(extension_header, &replay.extension_header, 1);

	switch (replay.extension_header.extension_type)
	{
		case recording_extension_type::saved_game_wad:
		{
			auto saved_wad = (byte*)malloc(replay.extension_header.length);
			FilmFile.Read(replay.extension_header.length, saved_wad);
			successful = load_saved_game_from_flat_data(saved_wad);
			break;
		}

		default:
			assert(false);
			break;
	}

	FilmFile.SetPosition(SIZEOF_recording_header);
	return successful;
}

void rewind_recording(
	void)
{
	if(replay.game_is_being_recorded)
	{
		/* This is unnecessary, because it is called from reset_player_queues, */
		/* which is always called from revert_game */
		/*
		FilmFile.SetLength(sizeof(recording_header));
		FilmFile.SetPosition(sizeof(recording_header));
		*/
		// Alternative that does not use "SetLength", but instead creates and re-creates the file.
		FilmFile.SetPosition(0);
		byte Header[SIZEOF_recording_header];
		FilmFile.Read(SIZEOF_recording_header,Header);
		FilmFile.Close();
		FilmFileSpec.Delete();
		FilmFileSpec.Create(_typecode_film);
		FilmFileSpec.Open(FilmFile,true);
		FilmFile.Write(SIZEOF_recording_header,Header);
		
		// Use the packed length here!!!
		replay.header.length= SIZEOF_recording_header;
	}
}

void check_recording_replaying(
	void)
{
	short player_index, queue_size;

	if (replay.game_is_being_recorded)
	{
		bool enough_data_to_save= true;
	
		// it's time to save the queues if all of them have >= RECORD_CHUNK_SIZE flags in them.
		for (player_index= 0; enough_data_to_save && player_index<dynamic_world->player_count; player_index++)
		{
			queue_size= get_recording_queue_size(player_index);
			if (queue_size < RECORD_CHUNK_SIZE)	enough_data_to_save= false;
		}
		
		if(enough_data_to_save)
		{
			FileSpecifier FilmFile_Check;
			get_recording_filedesc(FilmFile_Check);

			for (player_index= 0; player_index<dynamic_world->player_count; player_index++)
			{
				save_recording_queue_chunk(player_index);
			}
		}
	}
	else if (replay.game_is_being_replayed)
	{
		bool load_new_data= true;
	
		// it's time to refill the requeues if they all have < RECORD_CHUNK_SIZE flags in them.
		for (player_index= 0; load_new_data && player_index<dynamic_world->player_count; player_index++)
		{
			queue_size= get_recording_queue_size(player_index);
			if(queue_size>= RECORD_CHUNK_SIZE) load_new_data= false;
		}
		
		if(load_new_data)
		{
			// at this point, we've determined that the queues are sufficently empty, so
			// we'll fill 'em up.
			read_recording_queue_chunks();
		}
	}
}

void reset_recording_and_playback_queues(
	void)
{
	short index;
	
	for(index= 0; index<MAXIMUM_NUMBER_OF_PLAYERS; ++index)
	{
		replay.recording_queues[index].read_index= replay.recording_queues[index].write_index= 0;
	}
}

void stop_replay(
	void)
{
	if (replay.game_is_being_replayed)
	{
		assert(replay.valid);

		replay.game_is_being_replayed= false;
		if (replay.resource_data)
		{
			delete []replay.resource_data;
			replay.resource_data= NULL;
		}
		else
		{
			FilmFile.Close();
			assert(replay.fsread_buffer);
			delete []replay.fsread_buffer;
		}
#ifdef DEBUG_REPLAY
		close_stream_file();
#endif
	}

	/* Unecessary, because reset_player_queues calls this. */
	replay.valid= false;
}

static void read_recording_queue_chunks(
	void)
{
	logContext("reading recording queue chunks");

	int32 i, sizeof_read;
	uint32 action_flags; 
	int16 count, player_index, num_flags;
	ActionQueue *queue;
	
	for (player_index = 0; player_index < dynamic_world->player_count; player_index++)
	{
		queue= get_player_recording_queue(player_index);
		for (count = 0; count < RECORD_CHUNK_SIZE; )
		{
			if (replay.resource_data)
			{
				bool hit_end= false;
				
				if (replay.film_resource_offset >= replay.resource_data_size)
				{
					hit_end = true;
				}
				else
				{
					uint8* S;
					S = (uint8 *)(replay.resource_data + replay.film_resource_offset);
					StreamToValue(S,num_flags);
					replay.film_resource_offset += sizeof(num_flags);
					S = (uint8 *)(replay.resource_data + replay.film_resource_offset);
					StreamToValue(S,action_flags);
					replay.film_resource_offset+= sizeof(action_flags);
				}
				
				if (hit_end || num_flags == END_OF_RECORDING_INDICATOR)
				{
					replay.have_read_last_chunk= true;
					break;
				}
			}
			else
			{
				sizeof_read = sizeof(num_flags);
				uint8 NumFlagsBuffer[sizeof(num_flags)];
				bool HitEOF = false;
				if (vblFSRead(FilmFile, &sizeof_read, NumFlagsBuffer, HitEOF))
				{
					uint8 *S = NumFlagsBuffer;
					StreamToValue(S,num_flags);
					sizeof_read = sizeof(action_flags);
					uint8 ActionFlagsBuffer[sizeof(action_flags)];
					bool status = vblFSRead(FilmFile, &sizeof_read, ActionFlagsBuffer, HitEOF);
					S = ActionFlagsBuffer;
					StreamToValue(S,action_flags);
					assert(status || (HitEOF && sizeof_read == sizeof(action_flags)));
				}
				else
				{
					logError("film file read error");
					replay.have_read_last_chunk = true;
					break;
				}
				
				if ((HitEOF && sizeof_read != sizeof(action_flags)) || num_flags == END_OF_RECORDING_INDICATOR)
				{
					replay.have_read_last_chunk = true;
					break;
				}
			}

			if (!(replay.have_read_last_chunk || num_flags))
			{
				logAnomaly("chunk contains no flags");
			}

			count += num_flags;

			for (i = 0; i < num_flags; i++)
			{
				*(queue->buffer + queue->write_index) = action_flags;
				INCREMENT_QUEUE_COUNTER(queue->write_index);
				assert(queue->read_index != queue->write_index);
			}
		}
		assert(replay.have_read_last_chunk || count == RECORD_CHUNK_SIZE);
	}
}

/* This is gross, (Alain wrote it, not me!) but I don't have time to clean it up */
static bool vblFSRead(
	OpenedFile& File,
	int32 *count, 
	void *dest,
	bool& HitEOF)
{
	int32 fsread_count;
	bool status = true;
	
	assert(replay.fsread_buffer);
	
	// LP: way for testing whether hitting end-of-file;
	// doing that by testing for whether a read was complete.
	HitEOF = false;

	if (replay.bytes_in_cache < *count)
	{
		assert(replay.bytes_in_cache + *count < int(DISK_CACHE_SIZE));
		if (replay.bytes_in_cache)
		{
			memcpy(replay.fsread_buffer, replay.location_in_cache, replay.bytes_in_cache);
		}
		replay.location_in_cache = replay.fsread_buffer;
		fsread_count= DISK_CACHE_SIZE - replay.bytes_in_cache;
		int32 PrevPos;
		File.GetPosition(PrevPos);
		int32 replay_left= replay.header.length - PrevPos;
		if(replay_left < fsread_count)
			fsread_count= replay_left;
		if(fsread_count > 0)
		{
			assert(fsread_count > 0);
			// LP: wrapped the routines with some for finding out the file positions;
			// this finds out how much is read indirectly
			status = File.Read(fsread_count,replay.fsread_buffer+replay.bytes_in_cache);
			int32 CurrPos;
			File.GetPosition(CurrPos);
			int32 new_fsread_count = CurrPos - PrevPos;
			int32 FileLen;
			File.GetLength(FileLen);
			HitEOF = (new_fsread_count < fsread_count) && (CurrPos == FileLen);
			fsread_count = new_fsread_count;
			if(status) replay.bytes_in_cache += fsread_count;
		}
	}

	// If we're still low, then we've consumed the disk cache
	if(replay.bytes_in_cache < *count)
	{
		HitEOF = true;
	}

	// Ignore EOF if we still have cache
	if (HitEOF && replay.bytes_in_cache < *count)
	{
		*count= replay.bytes_in_cache;
	}
	else
	{
		status = true;
		HitEOF = false;
	}
	
	memcpy(dest, replay.location_in_cache, *count);
	replay.bytes_in_cache -= *count;
	replay.location_in_cache += *count;
	
	return status;
}

static void remove_input_controller(
	void)
{
	remove_timer_task(input_task);
	if (replay.game_is_being_recorded)
	{
		stop_recording();
	}
	else if (replay.game_is_being_replayed)
	{
		if (replay.resource_data)
		{
			delete []replay.resource_data;
			replay.resource_data= NULL;
			replay.resource_data_size= 0l;
			replay.film_resource_offset= NONE;
		}
		else
		{
			FilmFile.Close();
		}
	}

	replay.valid= false;
}

static void StreamToPlayerStart(uint8* &S, player_start_data& Object)
{
	StreamToValue(S,Object.team);
	StreamToValue(S,Object.identifier);
	StreamToValue(S,Object.color);
	StreamToBytes(S,Object.name,MAXIMUM_PLAYER_START_NAME_LENGTH+2);
}

static void PlayerStartToStream(uint8* &S, player_start_data& Object)
{
	ValueToStream(S,Object.team);
	ValueToStream(S,Object.identifier);
	ValueToStream(S,Object.color);
	BytesToStream(S,Object.name,MAXIMUM_PLAYER_START_NAME_LENGTH+2);
}


static void StreamToGameData(uint8* &S, game_data& Object)
{
	StreamToValue(S,Object.game_time_remaining);
	StreamToValue(S,Object.game_type);
	StreamToValue(S,Object.game_options);
	StreamToValue(S,Object.kill_limit);
	StreamToValue(S,Object.initial_random_seed);
	StreamToValue(S,Object.difficulty_level);
	StreamToList(S,Object.parameters,2);
}

static void GameDataToStream(uint8* &S, game_data& Object)
{
	ValueToStream(S,Object.game_time_remaining);
	ValueToStream(S,Object.game_type);
	ValueToStream(S,Object.game_options);
	ValueToStream(S,Object.kill_limit);
	ValueToStream(S,Object.initial_random_seed);
	ValueToStream(S,Object.difficulty_level);
	ListToStream(S,Object.parameters,2);
}

uint8* pack_recording_extension_header(uint8* Stream, recording_extension_header* Objects, size_t Count)
{
	uint8* S = Stream;
	recording_extension_header* ObjPtr = Objects;

	for (size_t k = 0; k < Count; k++, ObjPtr++)
	{
		ValueToStream(S, ObjPtr->length);
		ValueToStream(S, static_cast<int>(ObjPtr->extension_type));
	}

	assert(static_cast<size_t>(S - Stream) == (Count * SIZEOF_recording_extension_header));
	return S;
}

uint8* unpack_recording_extension_header(uint8* Stream, recording_extension_header* Objects, size_t Count)
{
	uint8* S = Stream;
	recording_extension_header* ObjPtr = Objects;

	for (size_t k = 0; k < Count; k++, ObjPtr++)
	{
		StreamToValue(S, ObjPtr->length);
		int extension_type;
		StreamToValue(S, extension_type);
		ObjPtr->extension_type = static_cast<recording_extension_type>(extension_type);
	}

	assert(static_cast<size_t>(S - Stream) == (Count * SIZEOF_recording_extension_header));
	return S;
}

uint8 *unpack_recording_header(uint8 *Stream, recording_header *Objects, size_t Count)
{
	uint8* S = Stream;
	recording_header* ObjPtr = Objects;
	
	for (size_t k = 0; k < Count; k++, ObjPtr++)
	{
		StreamToValue(S,ObjPtr->length);
		StreamToValue(S,ObjPtr->num_players);
		StreamToValue(S,ObjPtr->level_number);
		StreamToValue(S,ObjPtr->map_checksum);
		StreamToValue(S,ObjPtr->version);
		for (int m = 0; m < MAXIMUM_NUMBER_OF_PLAYERS; m++)
			StreamToPlayerStart(S,ObjPtr->starts[m]);
		StreamToGameData(S,ObjPtr->game_information);
	}
	
	assert(static_cast<size_t>(S - Stream) == (Count*SIZEOF_recording_header));
	return S;
}

uint8 *pack_recording_header(uint8 *Stream, recording_header *Objects, size_t Count)
{
	uint8* S = Stream;
	recording_header* ObjPtr = Objects;
	
	for (size_t k = 0; k < Count; k++, ObjPtr++)
	{
		ValueToStream(S,ObjPtr->length);
		ValueToStream(S,ObjPtr->num_players);
		ValueToStream(S,ObjPtr->level_number);
		ValueToStream(S,ObjPtr->map_checksum);
		ValueToStream(S,ObjPtr->version);
		for (size_t m = 0; m < MAXIMUM_NUMBER_OF_PLAYERS; m++)
			PlayerStartToStream(S,ObjPtr->starts[m]);
		GameDataToStream(S,ObjPtr->game_information);
	}
	
	assert(static_cast<size_t>(S - Stream) == (Count*SIZEOF_recording_header));
	return S;
}

// Constants
#define MAXIMUM_FLAG_PERSISTENCE    15
#define DOUBLE_CLICK_PERSISTENCE    10
#define FILM_RESOURCE_TYPE          FOUR_CHARS_TO_INT('f', 'i', 'l', 'm')

#define NUMBER_OF_SPECIAL_FLAGS (sizeof(special_flags)/sizeof(struct special_flag_data))
static struct special_flag_data special_flags[]=
{
	{_double_flag, _look_dont_turn, _looking_center},
	{_double_flag, _run_dont_walk, _action_trigger_state},
	{_latched_flag, _action_trigger_state},
	{_latched_flag, _cycle_weapons_forward},
	{_latched_flag, _cycle_weapons_backward},
	{_latched_flag, _toggle_map}
};


/*
 *  Get FileDesc for replay, ask user if desired
 */

bool find_replay_to_use(bool ask_user, FileSpecifier &file)
{
	if (ask_user) {
		return file.ReadDialog(_typecode_film);
	} else
		return get_recording_filedesc(file);
}


/*
 *  Get FileDesc for default recording file
 */

bool get_recording_filedesc(FileSpecifier &File)
{
	File.SetToLocalDataDir();
	File += getcstr(temporary, strFILENAMES, filenameMARATHON_RECORDING);
	return File.Exists();
}


/*
 *  Save film buffer to user-selected file
 */

void move_replay(void)
{
	// Get source file specification
	FileSpecifier src_file, dst_file;
	if (!get_recording_filedesc(src_file))
		return;

	// Ask user for destination file
	char prompt[256], default_name[256];
	if (!dst_file.WriteDialog(_typecode_film, getcstr(prompt, strPROMPTS, _save_replay_prompt), getcstr(default_name, strFILENAMES, filenameMARATHON_RECORDING)))
		return;

	// Copy file
	dst_file.CopyContents(src_file);
	int error = dst_file.GetError();
	if (error)
		alert_user(infoError, strERRORS, fileError, error);
}

static uint32_t hotkey_sequence[3] {0};
static constexpr uint32_t hotkey_used = 0x80000000;

void encode_hotkey_sequence(int hotkey)
{
	hotkey_sequence[0] =
		(3 << _cycle_weapons_forward_bit) |
		hotkey_used;
	
	hotkey_sequence[1] =
		((hotkey / 4 + 1) << _cycle_weapons_forward_bit) |
		hotkey_used;
	
	hotkey_sequence[2] =
		((hotkey % 4) << _cycle_weapons_forward_bit) |
		hotkey_used;
}

/*
 *  Poll keyboard and return action flags
 */

uint32_t last_input_update;

uint32 parse_keymap(void)
{
  uint32 flags = 0;

  if(get_keyboard_controller_status())
    {
		Uint8 key_map[SDL_NUM_SCANCODES];
      if (Console::instance()->input_active()) {
	memset(key_map, 0, sizeof(key_map));
      } else {
		  memcpy(key_map, SDL_GetKeyboardState(NULL), sizeof(key_map));
		  auto mod_state = SDL_GetModState();
		  key_map[SDL_SCANCODE_CAPSLOCK] = mod_state & KMOD_CAPS ? 1 : 0;
      }
      
      // ZZZ: let mouse code simulate keypresses
      mouse_buttons_become_keypresses(key_map);
      joystick_buttons_become_keypresses(key_map);
      
      // Parse the keymap
		for (int i = 0; i < NUMBER_OF_STANDARD_KEY_DEFINITIONS; ++i)
		{
			for (const SDL_Scancode& code : input_preferences->key_bindings[i])
			{
				if (key_map[code])
					flags |= standard_key_definitions[i].action_flag;
			}
		}
		
      // Post-process the keymap
		struct special_flag_data *special = special_flags;
      for (unsigned i=0; i<NUMBER_OF_SPECIAL_FLAGS; i++, special++) {
	if (flags & special->flag) {
	  switch (special->type) {
	  case _double_flag:
	    // If this flag has a double-click flag and has been hit within
	    // DOUBLE_CLICK_PERSISTENCE (but not at MAXIMUM_FLAG_PERSISTENCE),
	    // mask on the double-click flag */
	    if (special->persistence < MAXIMUM_FLAG_PERSISTENCE
		&&	special->persistence > MAXIMUM_FLAG_PERSISTENCE - DOUBLE_CLICK_PERSISTENCE)
	      flags |= special->alternate_flag;
	    break;
	    
	  case _latched_flag:
	    // If this flag is latched and still being held down, mask it out
	    if (special->persistence == MAXIMUM_FLAG_PERSISTENCE)
	      flags &= ~special->flag;
	    break;
	    
	  default:
	    assert(false);
	    break;
	  }
	  
	  special->persistence = MAXIMUM_FLAG_PERSISTENCE;
	} else
	  special->persistence = FLOOR(special->persistence-1, 0);
      }

	  if (!hotkey_sequence[0])
	  {
		  for (auto i = 0; i < NUMBER_OF_HOTKEYS; ++i)
		  {
			  auto& hotkey = input_preferences->hotkey_bindings[i];
			  for (auto it : hotkey)
			  {
				  if (key_map[it])
				  {
					  encode_hotkey_sequence(i);
					  break;
				  }
			  }
		  }
	  }

	  if (hotkey_sequence[0])
	  {
		  flags &= ~(_cycle_weapons_forward | _cycle_weapons_backward);
		  flags |= (hotkey_sequence[0] & ~hotkey_used);
		  hotkey_sequence[0] = hotkey_sequence[1];
		  hotkey_sequence[1] = hotkey_sequence[2];
		  hotkey_sequence[2] = 0;
	  }

	  if (input_preferences->input_device == _mouse_yaw_pitch) {
		  flags = process_aim_input(flags, pull_mouselook_delta());
	  }

	  flags = process_joystick_axes(flags);

      // if the user prefers to toggle run/swim, the flag becomes latched
      if (input_preferences->modifiers & _inputmod_run_key_toggle)
      {
          static bool persistence = false;
          if (flags & _run_dont_walk)
          {
              if (persistence)
              {
                  flags &= ~_run_dont_walk;
              }

              persistence = true;
          }
          else
          {
              persistence = false;
          }
      }

      if (input_preferences->modifiers & _inputmod_run_key_toggle)
      {
          static bool run_swim = false;
          if (flags & _run_dont_walk)
          {
              run_swim = !run_swim;
          }

          if (run_swim)
          {
              flags |= _run_dont_walk;
          }
          else
          {
              flags &= ~_run_dont_walk;
          }
      }
      else
      {
          bool do_interchange =
              (local_player->variables.flags & _HEAD_BELOW_MEDIA_BIT) ?
              (input_preferences->modifiers & _inputmod_interchange_swim_sink) != 0:
#ifdef A1_N64
              false;	// always run on land (below); under water the run key (A) swims
#else
              (input_preferences->modifiers & _inputmod_interchange_run_walk) != 0;
#endif

           if (do_interchange)
           {
               flags ^= _run_dont_walk;
           }
#ifdef A1_N64
           if (!(local_player->variables.flags & _HEAD_BELOW_MEDIA_BIT)) flags |= _run_dont_walk;
#endif
      }
		
      
      if (player_in_terminal_mode(local_player_index))
	flags = build_terminal_action_flags((char *)key_map);
    } // if(get_keyboard_controller_status())
  
  return flags;
}

extern std::vector<DirectorySpecifier> data_search_path;
/*
 *  Get random demo replay from map
 */

bool setup_replay_from_random_resource()
{
#ifdef A1_N64
	return false;	// no demos on the N64
#endif
	std::vector<FileSpecifier> demos;
	
	// search the Demos/ folder for *.filA files
	for (auto& dir : data_search_path)
	{
		DirectorySpecifier scripts = dir + "Demos";

		auto entries = scripts.ReadDirectory();
		for (auto& entry : entries)
		{
			if (entry.is_directory)
			{
				continue;
			}

			if (boost::algorithm::ends_with(entry.name, ".filA"))
			{
				FileSpecifier demo = scripts + entry.name;
				demos.push_back(demo);
			}
		}
	}

	if (demos.size())
	{
		static auto last_played_index = -1;
		auto index = 0;
		if (demos.size() > 1)
		{
			do
			{
				index = local_random() % demos.size();
			}
			while (index == last_played_index);
		}
		
		last_played_index = index;
		return setup_for_replay_from_file(demos[index], 0, false);
	}
	
	// not supported in SDL version
	return false;
}


/*
 *  Periodic task management
 */

typedef bool (*timer_func)(void);

static timer_func tm_func = NULL;	// The installed timer task
static uint64_t tm_period;			// Ticks between two calls of the timer task
static uint64_t tm_last = 0, tm_accum = 0;
#ifdef A1_N64
extern "C" uint32_t sdl_n64_tv_pictures(void);	// sdl_n64.c: the TV's pictures so far (0: not a 60 Hz TV), two to a tick
#endif

timer_task_proc install_timer_task(short tasks_per_second, timer_func func)
{
	// We only handle one task, which is enough
	tm_period = 1000 / tasks_per_second;
	tm_func = func;
	tm_last = machine_tick_count();
#ifdef A1_N64
	if (const uint32_t n = sdl_n64_tv_pictures()) { tm_period = 60 / tasks_per_second; tm_last = n; }
#endif
	tm_accum = 0;
	return (timer_task_proc)tm_func;
}

void remove_timer_task(timer_task_proc proc)
{
	tm_func = NULL;
}

void execute_timer_tasks(uint64_t time)
{
	if (tm_func) {
		if (Movie::instance()->IsRecording()) {
			if (get_fps_target() == 0 ||
				movie_export_phase++ % (get_fps_target() / 30) == 0)
			{
				tm_func();
			}
			return;
		}
		
		auto now = time;
#ifdef A1_N64
		if (const uint32_t n = sdl_n64_tv_pictures()) now = n;
#endif
		tm_accum += now - tm_last;
		tm_last = now;
		bool first_time = true;
		while (tm_accum >= tm_period) {
			tm_accum -= tm_period;
			if (first_time) {
				if(get_keyboard_controller_status())
					mouse_idle(input_preferences->input_device);

				first_time = false;
			}
			tm_func();
		}
	}
}


