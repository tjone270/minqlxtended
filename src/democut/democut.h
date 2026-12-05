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

// democut reads and cuts .dm_91 (Quake Live protocol 91) demos. Plugins call it through
// minqlxtended.demo_scan, demo_cut and demo_index.
//
// The protocol tables, the Huffman coder and the delta encoders are ports of id Software's
// Quake III Arena source, GPL version 2 or later (via wolfcamql). The cut picks messages the way
// uberdemotools does, which is id Tech 3's CL_Parse* with an output side.
//
// start_ms/end_ms are the demo's server time: ms since the map loaded on the server that
// recorded it. One real capture ran from 176550 to 703000. Take them from demo_scan() on the
// same file; wall time is no use here.
//
// end_ms = -1 is an error, since demo_cut() rejects start_ms >= end_ms. To cut to the end of a
// file, pass its last_ms from demo_scan() or INT32_MAX. The window stops at the last snapshot.
//
// A .dm_91 has to start with a gamestate. demo_cut() keeps the config strings and baselines as it
// reads, and writes a gamestate built from them in place of the first message in the window, so
// the cut's first snapshot comes from the second in-window message. After that:
//   - Message sequence numbers are copied as they are, since snapshot deltas count messages back.
//   - Server command sequence numbers restart at 0 with the new gamestate. The client refuses a gap.
//   - The first snapshot is written in full, since its delta base isn't in the output.

#ifndef DEMOCUT_H
#define DEMOCUT_H

#ifdef __cplusplus
extern "C" {
#endif

// Cuts [start_ms, end_ms] out of in_path into out_path, replacing any file there.
//
// Returns 0 on success, or non-zero with a message in err_buf (truncated to err_buf_len). A cut
// that writes no file, or only a gamestate, is a failure, and a failed cut removes what it wrote.
//
// start_seq is the lowest block sequence number the window may open on, or -1 to go by time
// alone. One file can hold two clock epochs with overlapping times: after a map change, a client
// that stays connected is sent snapshots on the previous map's clock until it acknowledges the
// new gamestate, and a time-only cut opens in that stretch. sv_demoSkipMapLoad keeps it out of
// our own captures; older ones still have it. Block sequence numbers only go up, so pass one
// sampled at the moment you want (the arm_seq you gave demo_scan, or its live_seq). The
// closing edge is time-only: check clock_resets_since_arm or clock_resets_since_live is 0 first.
//
// Only the first max_bytes bytes of in_path are read, as if the file ended there, or all of it
// when max_bytes is negative. That's how a plugin cuts from a capture that is still recording,
// up to the length demo_flushed reported. With a limit, a missing "<name>.part" is opened as
// <name>, since the writer renames it when the capture ends.
int demo_cut(const char *in_path, long long max_bytes, const char *out_path,
             int start_ms, int end_ms, int start_seq,
             char *err_buf, int err_buf_len);

// The capture side only knows the netchan outgoingSequence it writes into each block's 8-byte
// header. demo_scan() decodes the messages and reports server times by that same number, which
// is the messageNum of the snapshot inside the block.

// demo_scan() only reports on the first gamestate, since that's all demo_cut() can cut. A level
// reload adds a second one and the clock jumps backwards (1077875 -> 7625 in a real capture), so
// refuse to cut when gamestate_count isn't 1. The normal capture path always writes 1.
typedef struct demo_scan_s {
    // Server time (ms) of the first / last snapshot of gamestate 0.
    // -1 when there is no snapshot at all.
    int first_ms;
    int last_ms;

    // Server time (ms) of the first snapshot in a message whose sequence number is >= arm_seq:
    // the server clock when this POV was armed. -1 if arm_seq was negative or no snapshot came
    // at or after it.
    int arm_ms;

    // Server time (ms) of the first snapshot once config string DEMO_CS_WARMUP_INDEX is set to
    // "\time\0", the moment the match went live. Only updates at or after arm_seq count. -1 when
    // there's no such update, as in a file that starts mid-match (cs 5 is then only in the
    // gamestate) or one that is all warmup.
    int live_ms;

    // Block sequence number of the message with the live_ms snapshot: the start_seq for a cut
    // from live_ms. -1 whenever live_ms is -1.
    int live_seq;

    // 1 when the first gamestate already has the match in progress (DEMO_CS_WARMUP_INDEX is
    // "\time\0"), as in a capture that began mid-match. live_ms stays -1 for such a file.
    int gamestate_live;

    // Block sequence number and server time of the first snapshot in arm_ms's clock epoch. Both
    // -1 when arm_ms is -1.
    //
    // Pass arm_epoch_seq as start_seq to open the window before arm_ms, as for a player who
    // joined mid-match. Earlier epochs still stay out, and arm_epoch_firstms is as far back as
    // the window can go. For a window that starts at arm_ms this works the same as arm_seq, since
    // server time only goes forward within an epoch.
    int arm_epoch_seq;
    int arm_epoch_firstms;

    // Number of gamestate messages in the whole file. The normal capture path always writes 1.
    // With more, first_ms/last_ms/arm_ms only cover the first, and you can't use demo_cut().
    int gamestate_count;

    // How many times the server clock jumped backwards between two snapshots of gamestate 0, over
    // the whole file. A capture that starts at a map change has one near its start, where it
    // leaves the previous map's clock (see start_seq above). The cut drops everything before the
    // arm point anyway, so check clock_resets_since_arm instead.
    int clock_resets;

    // The same count, only for resets at or after arm_ms. -1 when arm_seq was negative. Check
    // it's 0 before cutting [arm_ms, last_ms]. The closing edge is time-only, so a reset in there
    // puts a backwards clock jump in the cut and demo_cut() won't complain.
    int clock_resets_since_arm;

    // The same, counted from live_ms, for a cut of [live_ms, last_ms]. -1 when arm_seq was
    // negative.
    int clock_resets_since_live;

    // Diagnostics. snapshot_count covers gamestate 0 only; message_count is the
    // whole file.
    int snapshot_count;
    int message_count;

    // Client number of the player who recorded the demo, from the first gamestate. -1 when the
    // file has no gamestate. It can differ from the server slot in the file's name.
    int client_num;
} demo_scan_t;

// QL's warmup config string (cs 5), the only one with a "\time\" key in real captures. It goes
// "\time\-1" with no match, "\time\<start time>" during the countdown, then "\time\0" once the
// match is live. The countdown value is a large positive number, so only an exact 0 is live.
#define DEMO_CS_WARMUP_INDEX 5

// Walks in_path once and fills *out. max_bytes limits the walk as it does for demo_cut. arm_seq
// may be negative to skip the arm_ms/live_ms lookups. Returns 0 on success, non-zero with a
// message in err_buf otherwise.
int demo_scan(const char *in_path, long long max_bytes, int arm_seq, demo_scan_t *out,
              char *err_buf, int err_buf_len);

// demo_index() is demo_scan()'s walk with a row kept for each snapshot, for the per-POV byte
// index (index/<demo stem>.snaps.json). Both use the same walker, so they always agree on what's
// in a file.

typedef struct demo_snap_s {
    // File offset of this message's 8-byte (int32 seq, int32 len) header, the spec's
    // "index_framing": "with_header". It comes from the same read loop that hands the message to
    // the parser, so offset and server time always match.
    long long off;

    // Server time (ms) of the snapshot this message carries. Same clock as
    // demo_scan()'s first_ms/last_ms and demo_cut()'s start/end.
    int t;

    // The header's own len field: payload bytes following the 8-byte header. So
    // the next message's header starts at off + 8 + len.
    int len;

    // The svc_snapshot deltaNum byte as written in the file: how many messages back this
    // snapshot's delta base is. 0 is a full snapshot that decodes with no history, the only kind
    // a seeker can jump straight to.
    //
    // The contract allows -1 for "couldn't tell", but this code always reads the real byte.
    int delta;
} demo_snap_t;

typedef struct demo_index_result_s {
    // Everything demo_scan() would have reported for the same file.
    demo_scan_t scan;

    // One row per snapshot of gamestate 0, in file order. NULL when count is 0.
    // Free it with demo_index_free().
    demo_snap_t *snaps;
    int count; // always equals scan.snapshot_count on success

    // How many rows got delta = -1. Always 0 here, since we read the byte straight out of the
    // decoded message.
    int delta_unknown;
} demo_index_result_t;

// Walks in_path once and fills *out, including a row per snapshot.
// Returns 0 on success, non-zero with a message in err_buf otherwise.
// On success the caller must call demo_index_free(out).
int demo_index(const char *in_path, demo_index_result_t *out,
               char *err_buf, int err_buf_len);

// Releases out->snaps and zeroes the pointer/count. Safe on a zeroed struct and
// safe to call twice.
void demo_index_free(demo_index_result_t *out);

#ifdef __cplusplus
}
#endif

#endif /* DEMOCUT_H */
