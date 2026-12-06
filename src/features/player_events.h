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

#ifndef PLAYER_EVENTS_H
#define PLAYER_EVENTS_H

#include "engine/shared.h"

/*
 * Events and controls that hang off one player's own input: the inactivity timer, who a
 * spectator is watching, and the command itself. All of it is gated, so a server with nothing
 * hooked pays a few pointer tests per command. Game thread only. Python build only.
 */

// Who a client was watching before a call that can change it, for SpectateAfter to compare
// against and put back.
typedef struct {
    int taken;
    int state;
    int client;
    int queued;
    int queued_client;
    int team;
} spectate_snapshot_t;

// Around G_ClientThink. Before raises inactivity_warning and inactivity_kick ahead of the game
// acting on either; After raises player_think.
void PlayerEvents_BeforeThink(int client_num, spectate_snapshot_t* watching);
void PlayerEvents_AfterThink(int client_num, const spectate_snapshot_t* watching);

// Around anything else that runs one client's input, which is SV_ExecuteClientCommand.
void PlayerEvents_SpectateBefore(int client_num, spectate_snapshot_t* watching);
void PlayerEvents_SpectateAfter(int client_num, const spectate_snapshot_t* watching);

// Once a frame, for the changes the game makes on its own: the followed player leaving, a
// round ending, an admin moving someone.
void PlayerEvents_Frame(void);

// Makes a spectator follow `target`, or fly free with -1. Raises no event. Returns NULL on
// success and the reason otherwise.
const char* PlayerEvents_SetSpectating(int client_num, int target);

// Holds a spectator on `target` until it stops being someone they can follow; -1 lets go.
// Returns NULL on success and the reason otherwise.
const char* PlayerEvents_SetSpectateLock(int client_num, int target);
int PlayerEvents_SpectateLock(int client_num);

// Scales a player's movement speed; 1 is stock. Returns NULL on success and the reason otherwise.
const char* PlayerEvents_SetSpeedFactor(int client_num, float factor);
float PlayerEvents_SpeedFactor(int client_num);

// Gives a player this speed or gravity before every move, in place of the game's own.
// PlayerEvents_HoldMove with INT_MIN gives it back. Returns NULL on success and the reason
// otherwise. PlayerEvents_HeldMove returns 0 when nothing is held.
#define MOVE_SPEED 0
#define MOVE_GRAVITY 1
const char* PlayerEvents_HoldMove(int client_num, int which, int value);
int PlayerEvents_HeldMove(int client_num, int which, int* value);

// From the Pmove hook, with the playerState_t about to be moved.
void PlayerEvents_BeforeMove(playerState_t* ps);

// Air control to give a player at every spawn: 1 on, 0 off, -1 for whatever the game gives.
void PlayerEvents_SetAirControl(int client_num, int keep);
int PlayerEvents_AirControl(int client_num);

// From the ClientSpawn hook, straight after the game has set the player up.
void PlayerEvents_Spawned(int client_num);

void PlayerEvents_ClientGone(int client_num);
void PlayerEvents_Reset(void);

#endif /* PLAYER_EVENTS_H */
