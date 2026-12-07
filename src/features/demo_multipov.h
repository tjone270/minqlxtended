/*
Copyright (C) 2026 alexeytihomirov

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

#ifndef DEMO_MULTIPOV_H
#define DEMO_MULTIPOV_H

#include <stdint.h>

/*
 * One multi-POV recording per server (sv_demoMultiPov 1). Rather than tap a client's outgoing
 * messages, the server builds a plain protocol 91 .dm_91 of its own from its world state, once
 * per server frame:
 *
 *   - the gamestate's clientNum is a slot no player has (sv_maxclients), with its own CS_PLAYERS
 *     row as a spectator;
 *   - every entity a client could be sent, with no PVS test;
 *   - the playerState of the followed player (the lowest slot in the game) as a follow spectator
 *     gets it, or a free spectator at the intermission point while nobody plays;
 *   - the server commands that go to everyone and to the followed player.
 *
 * It goes through demos.c's DEMO_MULTIPOV_SLOT, so it is cut, flushed and reported like any
 * other segment, and with sv_demoStream through stream.c's STREAM_MULTIPOV_SLOT. Game thread
 * only, all of it.
 */

// Once per server frame, after G_RunFrame and the game event poll. Both builds.
void MultiPov_Frame(void);

// A server command as it goes out, after the server_command dispatch. slot is the client it is
// for, -1 for everyone. Python builds only, since only they hook SV_SendServerCommand.
void MultiPov_ServerCommand(int slot, const char* text);

// The sequence number the recording's next block will carry: what a client's
// netchan.outgoingSequence is to its own demo. Python reads it as DemoStatus.next_seq.
int32_t MultiPov_NextSeq(void);

#endif /* DEMO_MULTIPOV_H */
