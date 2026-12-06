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

#ifndef FOOTSTEPS_H
#define FOOTSTEPS_H

/*
 * Footsteps for commands too short to make one.
 *
 * Pmove moves the step cycle on by (int)(msec * bobmove), with bobmove 0.4 for running, and
 * raises a footstep when the cycle passes a half turn. A command of 1 or 2 ms adds nothing, so
 * a client above 333 fps runs silently, and so does a bot at sv_fps 500 or 1000.
 *
 * This keeps the lost fraction per client and raises the step the game would have. The step
 * goes out as an event entity at the player's feet, carrying their client number. The player's
 * state is left alone: an extra event there would shift the numbering their client predicts
 * weapon fire and jumps against.
 *
 * A client's movement runs inside its own command. A bot's runs inside the game's frame. Both
 * places call in here, and each client is judged on how far its command time has moved since
 * the last call.
 *
 * qlx_footstepFix 0 turns it off. Game thread only.
 */

void Footsteps_Init(void);

// The game module was loaded. Finds G_TempEntity there, and stays off with a warning if it
// can't.
void Footsteps_VmLoaded(void);

// After the game's own ClientThink for one command.
void Footsteps_AfterThink(int client_num);

// After the game's frame, for the bots.
void Footsteps_Frame(void);

void Footsteps_ClientGone(int client_num);

#endif /* FOOTSTEPS_H */
