/*
Copyright (C) 2015 Mino <mino@minomino.org>
Copyright (C) 2022-2026 Thomas Jones <me@thomasjones.id.au>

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

#ifndef DEMOS_H
#define DEMOS_H

#include "engine/game.h"

// A segment the writer thread has finished with, handed back to the game thread so the
// completion is reported to Python from a context that can take the GIL.
typedef struct {
    int slot;
    int discarded; // held only a gamestate and was removed again; nothing at path
    int failed;    // open/write/rename error; path is the .part left on disk
    // Set on an answer to Demo_Flush. The slot is still recording: path is its .part and bytes
    // is how much of it is whole, or path is empty if the flush failed. Anything that reacts to a
    // demo ending must skip these.
    int flushed;
    uint32_t gen; // demo_gen[slot] at the time the segment was opened
    long bytes;   // bytes written to the file
    // 512 for the final name, plus room for the ".part" suffix the failure paths report.
    char path[520];

    // The segment's .ucmd_91 input file (the Input Recording wiki page). The fields below only mean anything
    // when input is set, and it is never set for a discarded segment or a flush answer.
    int input;
    int input_failed;       // open/write/rename error; input_path is then the .part name
    uint32_t input_dropped; // commands that never reached the file; see the Input Recording wiki page
    long input_bytes;
    char input_path[528];
} demo_finished_t;

// The multi-POV recording (sv_demoMultiPov, demo_multipov.c) is not a client, so it gets a slot
// number of its own after the last client's. The per-slot Demo_* calls below take it, and
// demo_finished_t.slot carries it for its segments. Python sees it as client id -1.
#define DEMO_MULTIPOV_SLOT MAX_CLIENTS

void Demo_Init(void);                            // register + cache cvars
void Demo_Capture(msg_t* msg, client_t* client); // called for every S2C message
void Demo_ClientDisconnect(int slot);            // finalise a client's demo
void Demo_CloseAll(void);                        // finalise every open demo
void Demo_Frame(void);                           // once per game frame, before the snapshots go out

// Demo_CloseAll, but waits (bounded) for the writer to finish with the files rather than only
// queueing the request. For the shutdown path, where returning early leaves the process exiting
// from under the writer and the segments still .part.
void Demo_DrainFinalise(void);

// Per-slot override of sv_demoRecord: mode 1 always records, -1 never, 0 follows the
// cvar. qfalse if the slot is out of range. Game thread only, as are the five below.
qboolean Demo_Request(int slot, int mode);
// The .ucmd_91 level the slot's next segments get while it is recorded: 0 none, 1 commands, 2
// with results, -1 to follow sv_demoRecord. A disconnect puts it back to -1. qfalse if the slot
// or the level is out of range.
qboolean Demo_RequestInput(int slot, int level);
void Demo_ClearRequests(void);                 // server shutdown only; see the note on the definition
int Demo_GetRequest(int slot);                 // current override mode for the slot
qboolean Demo_IsRecording(int slot);           // a segment is currently open for the slot
const char* Demo_GetPath(int slot);            // final name of the open segment, else NULL
void Demo_AbandonSlot(int slot, uint32_t gen); // stop capturing a segment the writer lost

// Asks the writer to flush this slot's open segment and report how much of its .part is a whole
// demo, as a completion with .flushed set. The segment keeps recording. Returns qfalse, with no
// completion, when the slot isn't recording or the ring is full.
qboolean Demo_Flush(int slot);

/*
 * Input recording, game thread only. Demo_InputCapture runs for every usercmd handed to
 * ClientThink. A nonzero return means the file records results, and
 * Demo_InputResult must run once ClientThink returns. The rest feed
 * those results from the hooks qagame calls during the command and from G_Damage.
 */
int Demo_InputCapture(int slot);
void Demo_InputResult(int slot);
void Demo_InputResultsAvailable(int available);      // the trace and link hooks are in place
void Demo_InputShotBegin(gentity_t* ent, int probe); // FireWeapon, or CheckGauntletAttack (probe)
void Demo_InputShotEnd(void);
void Demo_InputTrace(const trace_t* tr, const float* start, const float* mins, const float* maxs,
                     const float* end, int capsule);
void Demo_InputLink(const gentity_t* ent);

typedef struct {
    int record;
    int blood, armor, health;
} demo_damage_t;
void Demo_InputDamageBegin(demo_damage_t* d, const gentity_t* targ, const gentity_t* attacker);
void Demo_InputDamageEnd(const demo_damage_t* d, const gentity_t* targ, const gentity_t* inflictor,
                         const gentity_t* attacker, int dflags, int mod);

/*
 * The disk side of the multi-POV recording, for demo_multipov.c. Game thread only.
 *   Demo_MultiPovAvailable: the slot exists, i.e. sv_maxclients is below 64.
 *   Demo_MultiPovOn: sv_demoMultiPov is set and the slot exists. The stream reads it too.
 *   Demo_MultiPovWanted: the slot should be recording now (sv_demoMultiPov or a request). Closes
 *     an open segment that no longer is.
 *   Demo_MultiPovWant: with is_gamestate opens a new segment, closing the last one. Otherwise
 *     says whether the open segment takes the block.
 *   Demo_MultiPovBlock: queues one block (body ending in svc_EOF). A full ring closes the segment.
 */
int Demo_MultiPovAvailable(void);
int Demo_MultiPovOn(void);
int Demo_MultiPovWanted(void);
int Demo_MultiPovWant(int is_gamestate);
void Demo_MultiPovBlock(int seq, const unsigned char* data, uint32_t len);

// Completion queue. Demo_PendingFinished is a lock-free count so the frame hook can skip
// the rest when there is nothing to report. Game thread only.
unsigned Demo_PendingFinished(void);
qboolean Demo_PollFinished(demo_finished_t* out);
unsigned Demo_TakeDroppedCount(void); // dropped-on-overflow count, then clears it

#endif /* DEMOS_H */
