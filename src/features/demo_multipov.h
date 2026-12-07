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

/*
 * sv_demoMultiPovChannel 1 adds a player data channel: what each in-game player's own playerState
 * holds and no entity does (ammo, stats, persistant, powerups...), so a viewer of the file can
 * show any player's numbers. It goes into fields of that player's own ET_PLAYER entity that the
 * game leaves at zero for players and cgame never reads for that type, so it takes no entity
 * slots and the file plays as before. Checked against the decompiled cgame of Quake Live 1069
 * and in its client. The followed player's own entity is not in the snapshot; his playerState is.
 *
 * Version 2 (frame 0xFB02). The data is one bit stream, least significant bit first, laid over
 * pos.trTime, pos.trDuration, pos.gravity, apos.trTime, apos.trDuration, apos.gravity, time2,
 * jumpTime (32 bits each), then origin[0..2], origin2[0..2], angles[0], angles[2], angles2[0],
 * angles2[2], apos.trDelta[0..2] (24 bits each, carried as whole numbers in the float), then
 * otherEntityNum (10 bits) and modelindex (8 bits): 586 bits. In it:
 *
 *   62 bits  which slots are non-zero: ammo[1..15], powerups[1..15], stats[0..15], persistant[0..15]
 *   24 bits  pm_flags; 4 bits pm_type; 4 bits weaponstate
 *   1 bit    set if the playerState's eFlags differ from the entity's, then 19 bits: the difference
 *   1 bit    set if the values below did not all fit; a slot whose value did not is left out of
 *            the mask, so it reads as zero
 *   then the non-zero slots in that order:
 *     ammo, stats, persistant  0 and 8 bits for 0..255, else 1 and 16 bits (sign-extended)
 *     powerups                 21 bits, signed: milliseconds left at the snapshot's server
 *                              time; 0xFFFFF for INT_MAX (flags) or 17 minutes and more
 *
 * weapon is the entity's own, which the game copies from the playerState.
 */
void MultiPov_Init(void);

// Once per server frame, after G_RunFrame and the game event poll. Both builds.
void MultiPov_Frame(void);

// A server command as it goes out, after the server_command dispatch. slot is the client it is
// for, -1 for everyone. Python builds only, since only they hook SV_SendServerCommand.
void MultiPov_ServerCommand(int slot, const char* text);

// The sequence number the recording's next block will carry: what a client's
// netchan.outgoingSequence is to its own demo. Python reads it as DemoStatus.next_seq.
int32_t MultiPov_NextSeq(void);

#endif /* DEMO_MULTIPOV_H */
