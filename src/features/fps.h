/*
Copyright (C) 2026 Thomas Jones <me@thomasjones.id.au>

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef FPS_H
#define FPS_H

#include "engine/server.h"

/*
 * What a server needs to run at an sv_fps other than 40.
 *
 * The client's game module extrapolates other players and nudges missiles by 1000 / sv_fps,
 * read from the client's own cvar, which the stock server never sends. sv_fps goes into
 * systeminfo here, and the client sets its copy from that.
 *
 * The game module keeps one antilag position per server frame in a ring of g_lagHaxHistory
 * entries. The default of 4 reaches back 75 ms at 40 and 24 ms at 125, so the ring is grown
 * to cover g_lagHaxMs before the game module allocates it. qlx_lagHaxAuto 0 leaves it alone.
 *
 * A trigger_hurt and a target_laser hit once per server frame. qlx_fpsNormaliseDamage holds
 * both to the 25 ms of a 40 fps server.
 *
 * A frame is the integer 1000 / sv_fps milliseconds, so only a divisor of 1000 gives the rate
 * asked for.
 *
 * The engine delta compresses a snapshot against one the client has acknowledged, and only
 * while that one is under 29 snapshots old: 725 ms at 40, 116 ms at 250. A client that answers
 * later than that is sent every snapshot in full, which is counted and warned about.
 *
 * Game thread only.
 */

// Registers the cvars and puts sv_fps in systeminfo. Safe to call more than once.
void Fps_Init(void);

// Ahead of the game module's own init, which sizes the antilag ring from a latched cvar.
void Fps_BeforeGameInit(void);

// After each message the engine sends a client. Notices sv_fps changing and counts the
// snapshots the engine held back for the client's rate and the ones it sent in full.
void Fps_Sent(const client_t* client);

// When something that hits once a frame, last due at `scheduled`, should hit next. `engine_next`
// is what the game module chose, and is what comes back when there is nothing to hold.
int Fps_NextHit(int scheduled, int now, int engine_next);

void Fps_ClientGone(int slot);
int Fps_FrameMs(void); // the length of a server frame
void Fps_Report(void); // "qlx_fps" console output
void Fps_Reset(void);  // "qlx_fps reset"

#endif /* FPS_H */
