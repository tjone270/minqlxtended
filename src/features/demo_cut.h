/*
Copyright (C) 2026 alexeytihomirov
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

#ifndef DEMO_CUT_H
#define DEMO_CUT_H

/*
 * Reads and cuts .dm_91 demos for minqlxtended.demo_scan, demo_cut and demo_index. The protocol
 * tables, Huffman coder and delta coders are ports of id Software's Quake III Arena code by way of
 * wolfcamql, and the cut picks messages the way uberdemotools does.
 *
 * Times are the demo's server time, in ms since the map loaded on the server that recorded it, so
 * take them from DemoCut_Scan on the same file. A .dm_91 has to start with a gamestate, and the cut
 * writes one in place of the first message in the window. Message sequence numbers are copied as
 * they are, server command numbers restart at 0, and the first snapshot is written in full.
 */

// What DemoCut_Scan reports. It covers the first gamestate only, since that's all DemoCut_Cut can
// cut. A level reload adds a second one and the clock jumps backwards, so don't cut a file whose
// gamestate_count isn't 1. Our own captures always have 1.
typedef struct {
    // Server time (ms) of the first and last snapshots of gamestate 0, -1 with none.
    int first_ms;
    int last_ms;

    // Server time of the first snapshot in a message numbered arm_seq or later: the clock when this
    // POV was armed. -1 if arm_seq was negative or no snapshot came after it.
    int arm_ms;

    // Server time of the first snapshot after CS_WARMUP changed to "\time\0" at or after arm_seq,
    // as the match went live. -1 with no such change, as in a file begun mid-match or all warmup.
    int live_ms;

    // The block sequence number of live_ms's message, the start_seq for a cut from live_ms. -1
    // whenever live_ms is.
    int live_seq;

    // 1 when the first gamestate already has the match live, as in a capture begun mid-match.
    int gamestate_live;

    // The block sequence number and server time of the first snapshot in arm_ms's clock epoch, -1
    // without arm_ms. Passed as start_seq, arm_epoch_seq opens the window before arm_ms, for a
    // player who joined mid-match, and arm_epoch_firstms is as far back as it can go.
    int arm_epoch_seq;
    int arm_epoch_firstms;

    int gamestate_count; // gamestate messages in the whole file

    // Backward jumps of gamestate 0's clock over the whole file. A capture that starts at a map
    // change has one near its start, where it leaves the previous map's clock.
    int clock_resets;
    // The same, counted from arm_ms or from live_ms, and -1 when arm_seq was negative. A cut's
    // closing edge goes by time alone, so check the matching count is 0 before cutting to last_ms.
    int clock_resets_since_arm;
    int clock_resets_since_live;

    int snapshot_count; // in gamestate 0
    int message_count;  // in the whole file

    // The recording player's client number in the first gamestate, -1 with none. It can differ from
    // the server slot in the file's name.
    int client_num;
} demo_cut_scan_t;

// Walks in_path once and fills *out, reading max_bytes as DemoCut_Cut does. A negative arm_seq
// skips arm_ms and live_ms. Returns 0, or non-zero with a message in err_buf.
int DemoCut_Scan(const char* in_path, long long max_bytes, int arm_seq, demo_cut_scan_t* out,
                 char* err_buf, int err_buf_len);

// Cuts [start_ms, end_ms] of in_path into out_path, replacing any file there. To cut to the end,
// pass the file's last_ms or INT32_MAX, since an end_ms of -1 is an error. Returns 0, or non-zero
// with a message in err_buf. A cut with no snapshot fails, and a failed cut removes what it wrote.
//
// start_seq is the lowest block sequence number the window may open on, or -1 to go by time
// alone. A connected client gets snapshots on the old map's clock until it acknowledges a new
// gamestate, so one file can hold overlapping times. sv_demoSkipMapLoad keeps that stretch out
// of our captures. Pass the arm_seq you gave DemoCut_Scan, or its live_seq.
//
// With max_bytes zero or more, only that much of in_path is read, for a capture still recording,
// and a missing "<name>.part" is opened as <name>, since the writer renames it at the end.
int DemoCut_Cut(const char* in_path, long long max_bytes, const char* out_path, int start_ms, int end_ms,
                int start_seq, char* err_buf, int err_buf_len);

// One row of the per-POV byte index, for a snapshot of gamestate 0.
typedef struct {
    long long off; // the file offset of the message's 8-byte (int32 seq, int32 len) header
    int t;         // the snapshot's server time, on the clock DemoCut_Scan and DemoCut_Cut use
    int len;       // the header's len field, so the next header is at off + 8 + len
    // The snapshot's deltaNum byte, how many messages back its delta base is. 0 is a full snapshot,
    // the only kind a seeker can jump straight to.
    int delta;
} demo_cut_snap_t;

typedef struct {
    demo_cut_scan_t scan;
    demo_cut_snap_t* snaps; // in file order, NULL when count is 0
    int count;              // scan.snapshot_count on success
    int delta_unknown;      // rows with a delta of -1, always 0 here
} demo_cut_index_t;

// DemoCut_Scan's walk, keeping a row per snapshot. Both use the same walker, so they agree on what
// is in a file. Returns 0, or non-zero with a message in err_buf. Free a success with
// DemoCut_FreeIndex.
int DemoCut_Index(const char* in_path, demo_cut_index_t* out, char* err_buf, int err_buf_len);

// Frees out->snaps and zeroes snaps and count. Safe on a zeroed struct, and safe to call twice.
void DemoCut_FreeIndex(demo_cut_index_t* out);

#endif /* DEMO_CUT_H */
