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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "common.h"
#include "demo_name.h"
#include "demos.h"
#include "profile.h"
#include "server/dllmain.h"
#include "stream.h"

#define DEMO_RING_SIZE (16u * 1024 * 1024) // power of two

// Every client slot, then the multi-POV recording's, which has no client. Only what the writer
// and an open segment need runs this far. The input and map-load state stops at MAX_CLIENTS.
#define DEMO_SLOTS (MAX_CLIENTS + 1)
_Static_assert(DEMO_MULTIPOV_SLOT == DEMO_SLOTS - 1, "the multi-POV slot is the last demo slot");

typedef enum {
    DEMO_REC_OPEN = 1,  // payload: null-terminated file path, then the .ucmd_91 header if input is on
    DEMO_REC_BLOCK,     // payload: message bytes incl. Huffman svc_EOF
    DEMO_REC_CLOSE,     // no payload; seq carries input commands dropped that no INPUT counted
    DEMO_REC_CLOSE_ALL, // no payload, slot ignored
    DEMO_REC_SHUTDOWN,  // no payload; writer finalises every open demo and exits
    DEMO_REC_FLUSH,     // no payload; seq carries the expected gen
    DEMO_REC_INPUT,     // payload: control byte, then .ucmd_91 records; seq is commands dropped before them
} demo_rec_type_t;

typedef struct {
    int32_t type; // demo_rec_type_t
    int32_t slot;
    int32_t seq;  // BLOCK: netchan outgoingSequence. See the types above for the rest.
    uint32_t len; // payload bytes following this header
} demo_rec_hdr_t; // 16 bytes

// Input recording (sv_demoRecord 2 and 3, or a slot's own level). The Input Recording wiki page has
// the file format.
#define INPUT_HDR_SIZE 32
#define INPUT_VERSION 1
#define INPUT_HDR_RESULTS 0x01 // header flags: each command's result block follows it
#define INPUT_COMMANDS 1       // the levels, as Python's DemoInput
#define INPUT_RESULTS 2        // each command's results as well
#define INPUT_STAGE_SIZE 16384
#define INPUT_RECORD_MAX 64                   // one command and the packet records ahead of it
#define INPUT_RESULT_MAX 96                   // the result block after a command
#define INPUT_EXTRA_SIZE 8192                 // the records one command's call produces
#define INPUT_EXTRA_RECORD_MAX 96             // the largest of those
#define INPUT_RING_RESERVE (4u * 1024 * 1024) // a batch leaves this much free for the .dm_91 blocks
#define INPUT_FINAL_RESERVE 1024u             // the last batch of a file leaves room for CLOSE and OPEN
#define INPUT_CTRL_STOPPED 0x01               // control byte: input recording was turned off for the slot
#define INPUT_CTRL_GAP 0x02                   // and: records were lost ahead of these, count or not
_Static_assert(INPUT_RECORD_MAX + INPUT_RESULT_MAX + INPUT_EXTRA_SIZE < INPUT_STAGE_SIZE,
               "a command with its results has to fit an empty stage");

enum {
    INPUT_REC_END     = 0x80,
    INPUT_REC_GAP     = 0x81,
    INPUT_REC_PING    = 0x82,
    INPUT_REC_DROPPED = 0x83,
    INPUT_REC_SHOT    = 0x84, // this one onwards only in a file with results
    INPUT_REC_TRACE   = 0x85,
    INPUT_REC_TARGET  = 0x86,
    INPUT_REC_MISSILE = 0x87,
    INPUT_REC_DAMAGE  = 0x88,
    INPUT_REC_LOST    = 0x89,
};
enum {
    INPUT_CMD_NEW_PACKET = 0x01,
    INPUT_CMD_ANGLE0     = 0x02, // 0x04 and 0x08 for angles[1] and angles[2]
    INPUT_CMD_BUTTONS    = 0x10,
    INPUT_CMD_MOVES      = 0x20,
    INPUT_CMD_WEAPONS    = 0x40,
};
enum { // the result block's mask byte
    INPUT_RES_STATUS = 0x01,
    INPUT_RES_TIME   = 0x02,
    INPUT_RES_MOTION = 0x04,
    INPUT_RES_PMOVE  = 0x08,
    INPUT_RES_DELTA  = 0x10,
};
enum { // what ClientThink did with the command
    INPUT_STATUS_RAN = 0,
    INPUT_STATUS_NOT_CONNECTED,
    INPUT_STATUS_STALE,
    INPUT_STATUS_INTERMISSION,
    INPUT_STATUS_PAUSED,
    INPUT_STATUS_SPAWNED,
    INPUT_STATUS_SPECTATOR,
    INPUT_STATUS_FOLLOWING,
    INPUT_STATUS_INACTIVE,
};
enum {
    INPUT_SHOT_PROBE  = 0x01,
    INPUT_SHOT_REWIND = 0x02,
};
enum {
    INPUT_TRACE_START      = 0x01,
    INPUT_TRACE_BOX        = 0x02,
    INPUT_TRACE_CAPSULE    = 0x04,
    INPUT_TRACE_STOPPED    = 0x08,
    INPUT_TRACE_STARTSOLID = 0x10,
    INPUT_TRACE_ALLSOLID   = 0x20,
    INPUT_TRACE_CONTENTS   = 0x40,
};
#define INPUT_TARGET_BOX 0x01
enum {
    INPUT_DAMAGE_SPLASH    = 0x01,
    INPUT_DAMAGE_INFLICTOR = 0x02,
    INPUT_DAMAGE_IN_SHOT   = 0x04,
    INPUT_DAMAGE_OUTSIDE   = 0x08,
    INPUT_DAMAGE_DEAD      = 0x10,
    INPUT_DAMAGE_KILLED    = 0x20,
};
// FireWeapon rewinds the other players for these when g_lagHaxMs and g_lagHaxHistory are set:
// machinegun, shotgun, lightning, railgun, chaingun, heavy machinegun.
#define INPUT_REWOUND_WEAPONS 0x60ccu
// Grenade, rocket, plasma, BFG, grapple, nailgun and proximity launchers.
#define INPUT_MISSILE_WEAPONS 0x1f30u

typedef enum {
    DEMO_THREAD_STOPPED = 0,
    DEMO_THREAD_RUNNING,
    DEMO_THREAD_STOPPING, // writer still draining
} demo_thread_state_t;

static unsigned char demo_ring[DEMO_RING_SIZE];
static uint64_t demo_head; // advanced by the game thread.
static uint64_t demo_tail; // advanced by the writer thread.
static pthread_mutex_t demo_lock             = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t demo_cond              = PTHREAD_COND_INITIALIZER;
static demo_thread_state_t demo_thread_state = DEMO_THREAD_STOPPED;

static demo_thread_state_t demo_state_cached = DEMO_THREAD_STOPPED;
static uint8_t demo_active[DEMO_SLOTS]; // slot has an open segment.
static unsigned char capture_scratch[MAX_MSGLEN + 64];
static unsigned char catchup_scratch[MAX_MSGLEN + 64];

// Per-slot override of sv_demoRecord set from Python: 0 follows the cvar, 1 always
// records, -1 never does. Game thread only, same as demo_active.
static int8_t demo_request[DEMO_SLOTS];
static int demo_forced_on; // number of slots currently set to 1.

// Per-slot input level set from Python: INPUT_COMMANDS or INPUT_RESULTS, 0 for no .ucmd_91.
// -1 follows sv_demoRecord. It only counts while the slot is recorded. Game thread only.
static int8_t demo_input_request[MAX_CLIENTS] = {[0 ... MAX_CLIENTS - 1] = -1};

// For sv_demoSkipMapLoad. Game thread only. The stream uses these too, so stopping the disk
// writer leaves them alone.
static uint8_t demo_bias_window[MAX_CLIENTS]; // segment opened while the clock was biased
static int32_t demo_bias_cmdseq[MAX_CLIENTS]; // reliableSequence the gamestate declared
// Demo_Frame forces a full snapshot while the client's delta base is below this. 0 is off.
static int32_t demo_delta_floor[MAX_CLIENTS];

static char demo_path[DEMO_SLOTS][512];
static uint32_t demo_gen[DEMO_SLOTS]; // bumped per OPEN, to match completions up.

typedef struct {
    FILE* fh;
    char path[512];
    long blocks;  // blocks written to this segment (gamestate counts as 1.)
    long bytes;   // bytes written to the file so far.
    uint32_t gen; // demo_gen[slot] of the OPEN this segment came from.

    int input;
    int ifailed;
    int istopped;
    FILE* ifh;
    uint32_t idropped;
    long ibytes;
    char ipath[520]; // the .dm_91 path with .ucmd_91 for its suffix
} demo_client_t;
static demo_client_t demos[DEMO_SLOTS];
// The failure paths publish the ".part" name, so the completion field has to hold it.
// Truncating there would report a file that is not on disk.
_Static_assert(sizeof(((demo_finished_t*)0)->path) >= sizeof(demos[0].path) + 8,
               "demo_finished_t.path must hold a segment path plus the .part suffix");
_Static_assert(sizeof(((demo_finished_t*)0)->input_path) >= sizeof(demos[0].ipath) + 8,
               "demo_finished_t.input_path must hold an input path plus the .part suffix");
static unsigned char writer_scratch[MAX_MSGLEN + 64];

// Finalised segments waiting to be reported to Python: writer pushes, game thread pops,
// both under demo_lock. Sized to absorb a whole-server finalise, every slot at once.
#define DEMO_DONE_MAX (DEMO_SLOTS + 16)
static demo_finished_t demo_done[DEMO_DONE_MAX];
static unsigned demo_done_head, demo_done_tail;
static unsigned demo_done_dropped;
// Queued + dropped, so the frame hook can bail without touching demo_lock at all.
static atomic_uint demo_done_pending;

// Records queued and records fully handled, so Demo_DrainFinalise can wait for one to have taken
// effect rather than merely been read out of the ring. demo_seq_put is written only by the game
// thread and demo_seq_done only by the writer, so a release store paired with the other side's
// acquire load is enough.
static atomic_ullong demo_seq_put;
static atomic_ullong demo_seq_done;

// How long the shutdown finalise waits for the writer before giving up and leaving the
// segments as .part. Bounded so a wedged writer cannot hang the server's exit.
#define DEMO_DRAIN_TIMEOUT_MS 2000

// sv_demoRecord: 0 off, 1 records every connected client, 2 adds a .ucmd_91 of their commands
// beside each segment, 3 the commands' results too.
static cvar_t* sv_demoRecord;
static cvar_t* sv_demoDir;          // output subdirectory, under fs_homepath
static cvar_t* sv_demoNameFormat;   // filename template: %date %slot %name
static cvar_t* sv_demoCleanupParts; // remove leftover .part files at startup
static cvar_t* sv_demoSkipMapLoad;  // leave out the blocks a client is sent while it loads a map
static cvar_t* sv_demoMultiPov;     // record the multi-POV file too; see demo_multipov.c
static cvar_t* fs_homepath;

// The game thread's half of input recording. A command is encoded into the slot's stage as it
// runs, and the stage goes into the ring as one INPUT record per frame, or sooner if it fills.
typedef struct {
    uint32_t motion[6]; // origin and velocity, as float bits
    int32_t pm_type, pm_flags, ground, viewheight;
    int32_t delta[3];
    uint32_t box[MAX_CLIENTS][6]; // mins and maxs of each client's last TARGET record
} result_state_t;

typedef struct {
    int32_t seq;
    int32_t sv_time;
    uint32_t recv_ms;
    int32_t ping;
    int32_t server_time;
    uint16_t angles[3];
    uint16_t buttons;
    int8_t moves[3];
    uint8_t weapon, weapon_primary, fov;
    result_state_t res;
} input_state_t;

typedef struct {
    input_state_t st;
    uint8_t results;   // the file has results
    uint8_t fresh;     // the next command starts a packet whatever its sequence
    uint8_t stopped;   // input recording was turned off for the slot during the segment
    uint8_t stop_sent; // and an INPUT record has told the writer
    uint8_t warned;
    uint8_t gap;    // a refused batch held records, so the next one starts with a GAP
    uint32_t lost;  // commands dropped that no queued record has counted yet
    uint32_t cmds;  // commands in the stage
    uint32_t len;   // bytes in the stage, counting stage[0], the writer's control byte
    uint64_t t0_ms; // CLOCK_MONOTONIC when the gamestate went out
    unsigned char stage[INPUT_STAGE_SIZE];
} input_slot_t;
static input_slot_t inputs[MAX_CLIENTS];
static uint8_t input_on[MAX_CLIENTS];   // capturing this slot's commands
static uint8_t input_open[MAX_CLIENTS]; // the slot's open segment has a .ucmd_91

// Results. qagame runs one command at a time, so the state of the call is global.
static int input_results_ok;      // the trace and link hooks are in place
static int input_think_slot = -1; // whose command qagame is running
static uint32_t input_think_gen;  // demo_gen of that slot when the call began
static int input_think_status;
static int input_think_team;
static unsigned char input_extra[INPUT_EXTRA_SIZE]; // records from the call, to follow its command
static uint32_t input_extra_len;
static uint32_t input_extra_lost;
static int input_shot_slot = -1;
static int input_shot_traced;
static int input_shot_missiles;
static int input_shot_has_start;
static uint32_t input_shot_start[3];
static uint64_t input_shot_moved; // clients linked between the shot's start and its first trace
static int input_damage_depth;    // traces inside G_Damage aren't the shot's
static uint8_t input_missiles_before[MAX_GENTITIES / 8];
static cvar_t* input_lag_ms;      // g_lagHaxMs
static cvar_t* input_lag_history; // g_lagHaxHistory

static const int32_t demo_eof[2] = {-1, -1};

static void demo_mkdir_p(const char* path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void demo_build_name(char* out, size_t n, int slot, const char* client_name) {
    const char* subdir = (sv_demoDir && sv_demoDir->string[0]) ? sv_demoDir->string : "demos";

    time_t now = time(NULL);
    struct tm tmv;
    char date[32] = "00000000-000000";
    if (localtime_r(&now, &tmv)) {
        strftime(date, sizeof(date), "%Y%m%d-%H%M%S", &tmv);
    }

    char name[64];
    Demo_SanitiseName(name, sizeof(name), client_name);

    const char* fmt = (sv_demoNameFormat && sv_demoNameFormat->string[0]) ? sv_demoNameFormat->string
                                                                          : "%date_slot%slot_%name";
    char body[256];
    size_t o = 0;
    for (size_t i = 0; fmt[i] && o + 1 < sizeof(body);) {
        if (fmt[i] == '%') {
            const char* rep = NULL;
            char num[16];
            if (!strncmp(fmt + i + 1, "date", 4)) {
                rep = date;
                i += 5;
            } else if (!strncmp(fmt + i + 1, "name", 4)) {
                rep = name;
                i += 5;
            } else if (!strncmp(fmt + i + 1, "slot", 4)) {
                if (slot == DEMO_MULTIPOV_SLOT) {
                    snprintf(num, sizeof(num), "mp");
                } else {
                    snprintf(num, sizeof(num), "%02d", slot);
                }
                rep = num;
                i += 5;
            }
            if (rep) {
                for (const char* p = rep; *p && o + 1 < sizeof(body); p++) {
                    body[o++] = *p;
                }
                continue;
            }
        }
        body[o++] = fmt[i++];
    }
    body[o] = '\0';

    snprintf(out, n, "%s/%s/%s.dm_91", fs_homepath->string, subdir, body);
}

// Both ring copy helpers require demo_lock to be held and handle wraparound with a split copy.
static void ring_copy_in(uint64_t pos, const void* src, size_t n) {
    size_t off   = (size_t)(pos & (DEMO_RING_SIZE - 1));
    size_t first = DEMO_RING_SIZE - off;
    if (first > n) {
        first = n;
    }
    memcpy(demo_ring + off, src, first);
    memcpy(demo_ring, (const unsigned char*)src + first, n - first);
}

static void ring_copy_out(uint64_t pos, void* dst, size_t n) {
    size_t off   = (size_t)(pos & (DEMO_RING_SIZE - 1));
    size_t first = DEMO_RING_SIZE - off;
    if (first > n) {
        first = n;
    }
    memcpy(dst, demo_ring + off, first);
    memcpy((unsigned char*)dst + first, demo_ring, n - first);
}

// Caller holds demo_lock. Returns 0 on success, -1 if the record does not fit. The signal
// cannot wake the writer before the caller unlocks, so state may be published after it in
// the same critical section.
static int demo_ring_put_locked(const demo_rec_hdr_t* hdr, const void* payload) {
    size_t need = sizeof(*hdr) + hdr->len;

    if (DEMO_RING_SIZE - (demo_head - demo_tail) < need) {
        return -1;
    }
    ring_copy_in(demo_head, hdr, sizeof(*hdr));
    if (hdr->len) {
        ring_copy_in(demo_head + sizeof(*hdr), payload, hdr->len);
    }
    demo_head += need;
    // Under the lock and before the signal, so the writer can never bump demo_seq_done
    // past a put that has not been counted yet.
    atomic_store_explicit(&demo_seq_put, atomic_load_explicit(&demo_seq_put, memory_order_relaxed) + 1,
                          memory_order_relaxed);
    pthread_cond_signal(&demo_cond);
    return 0;
}

// Game thread only. Returns 0 on success, -1 if the record does not fit.
static int demo_ring_put(const demo_rec_hdr_t* hdr, const void* payload) {
    pthread_mutex_lock(&demo_lock);
    int rc = demo_ring_put_locked(hdr, payload);
    pthread_mutex_unlock(&demo_lock);
    return rc;
}

// Game thread only. An INPUT record goes in only if it leaves reserve bytes free,.
static int input_ring_put(const demo_rec_hdr_t* hdr, const void* payload, uint32_t reserve) {
    int rc = -1;
    pthread_mutex_lock(&demo_lock);
    if (DEMO_RING_SIZE - (demo_head - demo_tail) >= sizeof(*hdr) + hdr->len + reserve) {
        rc = demo_ring_put_locked(hdr, payload);
    }
    pthread_mutex_unlock(&demo_lock);
    return rc;
}

// Unsigned LEB128, at most 5 bytes.
static unsigned char* put_varint(unsigned char* p, uint32_t v) {
    while (v >= 0x80) {
        *p++ = (unsigned char)(v | 0x80);
        v >>= 7;
    }
    *p++ = (unsigned char)v;
    return p;
}

static unsigned char* put_zigzag(unsigned char* p, int32_t v) {
    return put_varint(p, ((uint32_t)v << 1) ^ (uint32_t)(v >> 31));
}

// d->path holds the final name; the segment is recorded into "<name>.part" until finalised.
static void demo_part_name(char* out, size_t n, const char* path) {
    snprintf(out, n, "%s.part", path);
}

// Queues a finished segment for the game thread to report. Must not block: on overflow we
// count the loss instead of stalling the writer. in is the segment whose .ucmd_91 goes with
// the report, if it has one.
static void writer_publish_done(int slot, uint32_t gen, const char* path, long bytes, int discarded,
                                int failed, int flushed, demo_client_t* in) {
    pthread_mutex_lock(&demo_lock);
    if (demo_done_head - demo_done_tail >= DEMO_DONE_MAX) {
        demo_done_dropped++;
    } else {
        demo_finished_t* f = &demo_done[demo_done_head % DEMO_DONE_MAX];
        f->slot            = slot;
        f->gen             = gen;
        f->discarded       = discarded;
        f->failed          = failed;
        f->flushed         = flushed;
        f->bytes           = bytes;
        snprintf(f->path, sizeof(f->path), "%s", path);
        f->input = in && in->input;
        if (f->input) {
            f->input_failed  = in->ifailed;
            f->input_dropped = in->idropped;
            f->input_bytes   = in->ibytes;
            if (in->ifailed) {
                demo_part_name(f->input_path, sizeof(f->input_path), in->ipath);
            } else {
                snprintf(f->input_path, sizeof(f->input_path), "%s", in->ipath);
            }
        }
        demo_done_head++;
    }
    // Under the lock, so the count can never drift from the queue it describes.
    atomic_fetch_add_explicit(&demo_done_pending, 1, memory_order_relaxed);
    pthread_mutex_unlock(&demo_lock);
    if (in) {
        in->input = 0;
    }
}

static void writer_input_fail(demo_client_t* d) {
    DebugPrint("demo: write error on %s.part; input for slot %d stops here\n", d->ipath, (int)(d - demos));
    fclose(d->ifh); // left behind as .part
    d->ifh     = NULL;
    d->ifailed = 1;
}

static void writer_input_write(demo_client_t* d, const void* data, size_t len) {
    if (!d->ifh) {
        return;
    }
    if (fwrite(data, 1, len, d->ifh) != len) {
        writer_input_fail(d);
        return;
    }
    d->ibytes += (long)len;
}

static void writer_input_open(demo_client_t* d, const unsigned char* header) {
    d->input    = 1;
    d->ifailed  = 0;
    d->istopped = 0;
    d->idropped = 0;
    d->ibytes   = 0;

    size_t stem = strlen(d->path);
    if (stem >= 6 && !strcmp(d->path + stem - 6, ".dm_91")) {
        stem -= 6;
    }
    // Protocol 91 in the extension, as the demo has it.
    static const char ext[] = ".ucmd_91";
    if (stem > sizeof(d->ipath) - sizeof(ext)) {
        stem = sizeof(d->ipath) - sizeof(ext);
    }
    memcpy(d->ipath, d->path, stem);
    memcpy(d->ipath + stem, ext, sizeof(ext));

    char part[sizeof(d->ipath) + 8];
    demo_part_name(part, sizeof(part), d->ipath);
    d->ifh = fopen(part, "wb");
    if (!d->ifh) {
        DebugPrint("demo: could not open %s\n", part);
        d->ifailed = 1;
        return;
    }
    setvbuf(d->ifh, NULL, _IOFBF, 16 * 1024);
    writer_input_write(d, header, INPUT_HDR_SIZE);
}

// dropped is the count of commands the game thread had to throw away just before these bytes.
// The decoder learns of them from the GAP we write here.
static void writer_handle_input(int slot, uint32_t dropped, const unsigned char* data, uint32_t len) {
    demo_client_t* d = &demos[slot];
    if (!d->input) {
        return; // no .ucmd_91 with this segment, or it went with a completion already
    }
    if (len && (data[0] & INPUT_CTRL_STOPPED)) {
        d->istopped = 1;
    }
    if (dropped || (len && (data[0] & INPUT_CTRL_GAP))) {
        d->idropped += dropped;
        unsigned char gap[8];
        gap[0] = INPUT_REC_GAP;
        writer_input_write(d, gap, (size_t)(put_varint(gap + 1, dropped) - gap));
    }
    if (len > 1) {
        writer_input_write(d, data + 1, len - 1);
    }
}

// Ends the .ucmd_91 and renames it into place, ahead of its .dm_91, or removes it with a
// discarded segment. The outcome is left in d for writer_publish_done to report.
static void writer_input_finalise(demo_client_t* d, int discard) {
    if (!d->input) {
        return;
    }
    if (d->ifh && !discard) {
        unsigned char end[16];
        unsigned char* p = end;
        *p++             = INPUT_REC_END;
        p                = put_varint(p, d->idropped);
        p                = put_varint(p, d->istopped ? 1u : 0u);
        writer_input_write(d, end, (size_t)(p - end));
    }
    // Same as the .dm_91: on a full disk fclose can be the first to know.
    if (d->ifh) {
        int bad = ferror(d->ifh);
        bad |= (fclose(d->ifh) != 0);
        d->ifh = NULL;
        if (bad) {
            d->ifailed = 1;
        }
    }

    char part[sizeof(d->ipath) + 8];
    demo_part_name(part, sizeof(part), d->ipath);
    if (discard) {
        unlink(part);
        d->input = 0;
        return;
    }
    if (d->ifailed) {
        DebugPrint("demo: input for slot %d left as %s\n", (int)(d - demos), part);
    } else if (rename(part, d->ipath)) {
        DebugPrint("demo: could not rename %s into place\n", part);
        d->ifailed = 1;
    }
}

static void writer_finalise(demo_client_t* d) {
    if (!d->fh) {
        return;
    }
    // The stream is 64 KB fully buffered, so on a full disk the last blocks are still in
    // stdio and fclose's return is the only sign.
    int bad = (fwrite(demo_eof, sizeof(demo_eof), 1, d->fh) != 1) || ferror(d->fh);
    d->bytes += (long)sizeof(demo_eof);
    bad |= (fclose(d->fh) != 0);
    d->fh = NULL;

    int slot = (int)(d - demos);

    char part[sizeof(d->path) + 8];
    demo_part_name(part, sizeof(part), d->path);
    if (bad) {
        // Leave it as .part and report the failure, matching writer_handle_block. The byte
        // count is what we handed to stdio, so it overstates what reached the disk.
        DebugPrint("demo: write failed finalising %s\n", part);
        writer_input_finalise(d, 0);
        writer_publish_done(slot, d->gen, part, d->bytes, 0, 1, 0, d);
        return;
    }
    if (d->blocks <= 1) { // only the gamestate.
        unlink(part);
        writer_input_finalise(d, 1);
        DebugPrint("demo: discarded empty segment %s\n", d->path);
        writer_publish_done(slot, d->gen, d->path, d->bytes, 1, 0, 0, NULL);
        return;
    }
    // Published only once the file is in its final place, so a handler never sees a
    // half-written .part. A failed rename leaves it under the .part name, so report that.
    writer_input_finalise(d, 0);
    if (rename(part, d->path)) {
        DebugPrint("demo: could not rename %s into place\n", part);
        writer_publish_done(slot, d->gen, part, d->bytes, 0, 1, 0, d);
        return;
    }
    writer_publish_done(slot, d->gen, d->path, d->bytes, 0, 0, 0, d);
}

static void writer_handle_open(int slot, uint32_t gen, const char* path, const unsigned char* input_header) {
    demo_client_t* d = &demos[slot];
    writer_finalise(d); // just in case this slot's CLOSE was dropped.

    d->gen = gen;

    size_t plen = strlen(path);
    if (plen >= sizeof(d->path)) {
        DebugPrint("demo: path too long, not recording slot %d\n", slot);
        writer_publish_done(slot, gen, path, 0, 0, 1, 0, NULL);
        return;
    }
    memcpy(d->path, path, plen + 1);

    char dir[512];
    memcpy(dir, d->path, plen + 1);
    char* sep = strrchr(dir, '/');
    if (sep) {
        *sep = '\0';
        demo_mkdir_p(dir);
    }

    char part[sizeof(d->path) + 8];
    demo_part_name(part, sizeof(part), d->path);
    d->fh = fopen(part, "wb");
    if (!d->fh) {
        DebugPrint("demo: could not open %s\n", part);
        writer_publish_done(slot, gen, part, 0, 0, 1, 0, NULL);
        return;
    }
    setvbuf(d->fh, NULL, _IOFBF, 64 * 1024);
    d->blocks = 0;
    d->bytes  = 0;
    DebugPrint("demo: recording slot %d -> %s\n", slot, d->path);
    if (input_header) {
        writer_input_open(d, input_header);
    }
}

static void writer_handle_block(int slot, int32_t seq, const unsigned char* data, uint32_t len) {
    demo_client_t* d = &demos[slot];
    if (!d->fh) {
        return; // dropped OPEN or earlier write error.
    }
    int32_t hdr[2] = {seq, (int32_t)len};
    if (fwrite(hdr, sizeof(hdr), 1, d->fh) != 1 || fwrite(data, 1, len, d->fh) != len) {
        DebugPrint("demo: write error on slot %d, closing\n", slot);
        fclose(d->fh); // left behind as .part to mark it incomplete.
        d->fh = NULL;
        // Report it so the game thread stops capturing this segment; without that it
        // keeps queueing blocks the writer will drop until the next gamestate. The .ucmd_91
        // is still whole, so it ends normally and goes in the same report.
        char part[sizeof(d->path) + 8];
        demo_part_name(part, sizeof(part), d->path);
        writer_input_finalise(d, 0);
        writer_publish_done(slot, d->gen, part, d->bytes, 0, 1, 0, d);
        return;
    }
    d->blocks++;
    d->bytes += (long)sizeof(hdr) + (long)len;
}

// Flushes a segment that is still recording and reports how much of its .part is whole. Nothing
// below that length changes again, so a plugin can cut from it while we keep writing. On a
// one-map server that's the only way to get a demo of each match: the map_restart between two
// matches sends no gamestate, and a demo has to start with one.
static void writer_handle_flush(int slot, uint32_t gen) {
    demo_client_t* d = &demos[slot];

    // Closed or reopened since the request was queued. No path, so no one cuts the wrong file.
    if (!d->fh || d->gen != gen) {
        writer_publish_done(slot, gen, "", 0, 0, 1, 1, NULL);
        return;
    }
    if (fflush(d->fh) || ferror(d->fh)) {
        DebugPrint("demo: could not flush slot %d\n", slot);
        writer_publish_done(slot, gen, "", 0, 0, 1, 1, NULL);
        return;
    }
    // The .ucmd_91's whole records go to disk too. The flush answer only reports the .dm_91.
    if (d->ifh && (fflush(d->ifh) || ferror(d->ifh))) {
        writer_input_fail(d);
    }

    char part[sizeof(d->path) + 8];
    demo_part_name(part, sizeof(part), d->path);
    writer_publish_done(slot, gen, part, d->bytes, 0, 0, 1, NULL);
}

static void* demo_writer_main(void* unused) {
    (void)unused;

    // Keep the engine's asynchronous signal handling on the main thread. SIGSEGV, SIGBUS,
    // SIGFPE and SIGILL stay unblocked, since blocking a fault the thread raises itself is
    // undefined, and SIGABRT with them so the engine still prints a backtrace.
    sigset_t all;
    sigfillset(&all);
    sigdelset(&all, SIGSEGV);
    sigdelset(&all, SIGBUS);
    sigdelset(&all, SIGFPE);
    sigdelset(&all, SIGILL);
    sigdelset(&all, SIGABRT);
    pthread_sigmask(SIG_BLOCK, &all, NULL);

    for (;;) {
        demo_rec_hdr_t hdr;
        uint32_t len;

        pthread_mutex_lock(&demo_lock);
        while (demo_head == demo_tail) {
            pthread_cond_wait(&demo_cond, &demo_lock);
        }
        ring_copy_out(demo_tail, &hdr, sizeof(hdr));
        len = hdr.len;
        if (len > sizeof(writer_scratch)) { // should be impossible.
            len = 0;
        }
        if (len) {
            ring_copy_out(demo_tail + sizeof(hdr), writer_scratch, len);
        }
        demo_tail += sizeof(hdr) + hdr.len;
        pthread_mutex_unlock(&demo_lock);

        if (hdr.type == DEMO_REC_SHUTDOWN) {
            for (int i = 0; i < DEMO_SLOTS; i++) {
                writer_finalise(&demos[i]);
            }
            pthread_mutex_lock(&demo_lock);
            demo_thread_state = DEMO_THREAD_STOPPED;
            pthread_mutex_unlock(&demo_lock);
            DebugPrint("demo: writer thread stopped\n");
            return NULL;
        }
        // A malformed record is still a record that has been consumed, so it has to be
        // counted like any other or Demo_DrainFinalise would wait for it forever.
        if (len == hdr.len && hdr.slot >= 0 && hdr.slot < DEMO_SLOTS) {
            switch (hdr.type) {
            case DEMO_REC_OPEN:
                if (len > 0) {
                    // The path, and after its terminator the .ucmd_91 header if the segment wants one.
                    size_t plen = strnlen((const char*)writer_scratch, len);
                    if (plen == len) {
                        writer_scratch[--plen] = '\0';
                    }
                    const unsigned char* input_header = NULL;
                    if (len - plen - 1 == INPUT_HDR_SIZE) {
                        input_header = writer_scratch + plen + 1;
                    }
                    writer_handle_open(hdr.slot, (uint32_t)hdr.seq, (const char*)writer_scratch, input_header);
                }
                break;
            case DEMO_REC_BLOCK:
                writer_handle_block(hdr.slot, hdr.seq, writer_scratch, len);
                break;
            case DEMO_REC_FLUSH:
                writer_handle_flush(hdr.slot, (uint32_t)hdr.seq);
                break;
            case DEMO_REC_INPUT:
                writer_handle_input(hdr.slot, (uint32_t)hdr.seq, writer_scratch, len);
                break;
            case DEMO_REC_CLOSE:
                if (hdr.seq > 0) {
                    writer_handle_input(hdr.slot, (uint32_t)hdr.seq, NULL, 0);
                }
                writer_finalise(&demos[hdr.slot]);
                break;
            case DEMO_REC_CLOSE_ALL:
                for (int i = 0; i < DEMO_SLOTS; i++) {
                    writer_finalise(&demos[i]);
                }
                break;
            }
        }

        // Release, so a waiter that sees this count has also seen the finalise behind it.
        atomic_store_explicit(&demo_seq_done,
                              atomic_load_explicit(&demo_seq_done, memory_order_relaxed) + 1,
                              memory_order_release);
    }
}

static void put_le16(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static void put_le32(unsigned char* p, uint32_t v) {
    put_le16(p, v & 0xFFFF);
    put_le16(p + 2, v >> 16);
}

static uint64_t input_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

// Every delta in the file is taken modulo 2^32.
static int32_t input_delta(int32_t now, int32_t prev) {
    return (int32_t)((uint32_t)now - (uint32_t)prev);
}

// The input level the settings ask for on a recorded slot, or 0 for none: the slot's own level if
// Python set one, else INPUT_COMMANDS at sv_demoRecord 2 and INPUT_RESULTS at 3 or more.
static int input_level(int slot) {
    if (demo_input_request[slot] >= 0) {
        return demo_input_request[slot];
    }
    int record = sv_demoRecord ? sv_demoRecord->integer : 0;
    return record >= 3 ? INPUT_RESULTS : (record == 2 ? INPUT_COMMANDS : 0);
}

// The input level a segment opening now gets, or 0 for no file.
static int input_wanted(int slot) {
    int level = input_level(slot);
    if (!level) {
        return 0;
    }
    if (!sv) {
        static int warned;
        if (!warned) {
            warned = 1;
            DebugPrint("demo: sv did not resolve, so input recording records nothing\n");
        }
        return 0;
    }
    if (level >= INPUT_RESULTS) {
        if (input_results_ok) {
            return INPUT_RESULTS;
        }
        static int warned;
        if (!warned) {
            warned = 1;
            DebugPrint("demo: the trace hooks are not in place, so input recording records "
                       "commands only\n");
        }
    }
    return INPUT_COMMANDS;
}

// The 32-byte .ucmd_91 header, built when the gamestate goes out.
static void input_header(unsigned char* out, int slot, const client_t* client, int level) {
    memset(out, 0, INPUT_HDR_SIZE);
    memcpy(out, "QLUC", 4);
    put_le16(out + 4, INPUT_VERSION);
    put_le16(out + 6, INPUT_HDR_SIZE);
    put_le32(out + 8, (uint32_t)slot);
    put_le32(out + 12, (uint32_t)client->gamestateMessageNum);
    put_le32(out + 16, (uint32_t)sv->time);
    put_le32(out + 20, (uint32_t)client->oldServerTime);
    put_le32(out + 24, level >= INPUT_RESULTS ? INPUT_HDR_RESULTS : 0);
}

static void input_reset(input_slot_t* in) {
    memset(&in->st, 0, sizeof(in->st));
    in->fresh = 1;
}

static void input_begin(int slot, int level) {
    input_slot_t* in = &inputs[slot];
    input_reset(in);
    in->results      = level >= INPUT_RESULTS;
    in->stopped      = 0;
    in->stop_sent    = 0;
    in->warned       = 0;
    in->gap          = 0;
    in->lost         = 0;
    in->cmds         = 0;
    in->len          = 1;
    in->t0_ms        = input_now_ms();
    input_on[slot]   = 1;
    input_open[slot] = 1;
}

static void input_stop(int slot) {
    input_on[slot]       = 0;
    inputs[slot].stopped = 1;
}

// Queues the stage along with what the writer hasn't been told yet: the commands dropped
// ahead of it, and the stop. Returns 0 once that is in the ring, or if there was nothing to send.
static int input_flush(int slot, uint32_t reserve) {
    input_slot_t* in = &inputs[slot];
    if (in->len <= 1 && !in->lost && !in->gap && !(in->stopped && !in->stop_sent)) {
        return 0;
    }
    in->stage[0]       = (in->stopped ? INPUT_CTRL_STOPPED : 0) | (in->gap ? INPUT_CTRL_GAP : 0);
    demo_rec_hdr_t hdr = {DEMO_REC_INPUT, slot, (int32_t)in->lost, in->len};
    int rc             = input_ring_put(&hdr, in->stage, reserve);
    if (rc == 0) {
        in->lost      = 0;
        in->gap       = 0;
        in->stop_sent = in->stopped;
    } else if (in->len > 1) {
        // These records never reach the file, so the next command is encoded from a reset. The
        // writer puts the GAP that tells the decoder ahead of the next batch that gets in. A
        // batch can hold DAMAGE records and no command, so the GAP's count may be zero.
        if (!in->warned) {
            in->warned = 1;
            DebugPrint("demo: ring nearly full, dropping input for slot %d\n", slot);
        }
        in->lost += in->cmds;
        in->gap = 1;
        input_reset(in);
    }
    in->cmds = 0;
    in->len  = 1;
    return rc;
}

// The last batch of a file, ahead of the record that closes it. If the stage won't fit, the
// drop count alone may.
static void input_flush_final(int slot) {
    if (input_flush(slot, INPUT_FINAL_RESERVE) != 0) {
        input_flush(slot, INPUT_FINAL_RESERVE);
    }
}

// Stops capturing and hands back the drop count no INPUT record had room for.
static uint32_t input_end(int slot) {
    input_slot_t* in = &inputs[slot];
    input_on[slot]   = 0;
    input_open[slot] = 0;
    if (in->stopped && !in->stop_sent) {
        DebugPrint("demo: ring full, so slot %d's input file won't show it was stopped\n", slot);
    }
    if (in->gap && !in->lost) {
        DebugPrint("demo: ring full, so slot %d's input file won't show the records it lost last\n", slot);
    }
    uint32_t lost = in->lost;
    in->lost      = 0;
    in->gap       = 0;
    return lost;
}

static void input_warn_lost(int slot, uint32_t lost) {
    if (lost) {
        DebugPrint("demo: ring full, so slot %d's input file leaves %u dropped commands out of its count\n",
                   slot, lost);
    }
}

// CLOSE_ALL and SHUTDOWN carry no count for each slot, so these go either side of one.
static void input_flush_all_final(void) {
    for (int slot = 0; slot < MAX_CLIENTS; slot++) {
        if (input_open[slot]) {
            input_flush_final(slot);
        }
    }
}

static void input_end_all(void) {
    for (int slot = 0; slot < MAX_CLIENTS; slot++) {
        if (input_open[slot]) {
            input_warn_lost(slot, input_end(slot));
        }
    }
}

// A per-slot CLOSE. Its seq carries any input drop count the last INPUT record couldn't.
static void demo_put_close(int slot) {
    demo_rec_hdr_t hdr = {DEMO_REC_CLOSE, slot, 0, 0};
    if (slot < MAX_CLIENTS && input_open[slot]) {
        input_flush_final(slot);
        hdr.seq = (int32_t)input_end(slot);
    }
    if (demo_ring_put(&hdr, NULL) != 0) {
        input_warn_lost(slot, (uint32_t)hdr.seq);
    }
}

// Appends the command qagame is about to run to the stage. See the Input Recording wiki page.
static void input_encode(input_slot_t* in, const client_t* cl) {
    input_state_t* s   = &in->st;
    const usercmd_t* c = &cl->lastUsercmd;
    unsigned char* p   = in->stage + in->len;
    int32_t seq        = cl->netchan.incomingSequence;
    int new_packet     = in->fresh || seq != s->seq;

    if (new_packet) {
        if (cl->ping != s->ping) {
            *p++    = INPUT_REC_PING;
            p       = put_zigzag(p, input_delta(cl->ping, s->ping));
            s->ping = cl->ping;
        }
        if (cl->netchan.dropped > 0) {
            *p++ = INPUT_REC_DROPPED;
            p    = put_varint(p, (uint32_t)cl->netchan.dropped);
        }
    }

    unsigned char* tag = p++;
    unsigned bits      = 0;
    if (new_packet) {
        uint32_t recv = (uint32_t)(input_now_ms() - in->t0_ms);
        bits |= INPUT_CMD_NEW_PACKET;
        p          = put_zigzag(p, input_delta(seq, s->seq));
        p          = put_zigzag(p, input_delta(sv->time, s->sv_time));
        p          = put_varint(p, recv - s->recv_ms);
        s->seq     = seq;
        s->sv_time = sv->time;
        s->recv_ms = recv;
        in->fresh  = 0;
    }

    p              = put_zigzag(p, input_delta(c->serverTime, s->server_time));
    s->server_time = c->serverTime;

    for (int i = 0; i < 3; i++) {
        uint16_t a = (uint16_t)c->angles[i];
        if (a != s->angles[i]) {
            bits |= INPUT_CMD_ANGLE0 << i;
            p            = put_zigzag(p, (int16_t)(uint16_t)(a - s->angles[i]));
            s->angles[i] = a;
        }
    }

    // The client sends 16 bits. MSG_ReadDeltaKey XORs the key in with a 17-bit mask, so bit 16
    // of the engine's copy is a bit of the key.
    uint16_t buttons = (uint16_t)c->buttons;
    if (buttons != s->buttons) {
        bits |= INPUT_CMD_BUTTONS;
        p          = put_varint(p, buttons);
        s->buttons = buttons;
    }

    int8_t moves[3] = {(int8_t)c->forwardmove, (int8_t)c->rightmove, (int8_t)c->upmove};
    if (memcmp(moves, s->moves, sizeof(moves))) {
        bits |= INPUT_CMD_MOVES;
        memcpy(p, moves, sizeof(moves));
        p += sizeof(moves);
        memcpy(s->moves, moves, sizeof(moves));
    }

    unsigned which = (c->weapon != s->weapon) | (c->weaponPrimary != s->weapon_primary) << 1 |
                     (c->fov != s->fov) << 2;
    if (which) {
        bits |= INPUT_CMD_WEAPONS;
        *p++ = (unsigned char)which;
        if (which & 1) {
            *p++ = s->weapon = c->weapon;
        }
        if (which & 2) {
            *p++ = s->weapon_primary = c->weaponPrimary;
        }
        if (which & 4) {
            *p++ = s->fov = c->fov;
        }
    }

    *tag    = (unsigned char)bits;
    in->len = (uint32_t)(p - in->stage);
    in->cmds++;
}

static unsigned char* put_floats(unsigned char* p, const float* v, int n) {
    for (int i = 0; i < n; i++) {
        uint32_t bits;
        memcpy(&bits, &v[i], sizeof(bits));
        put_le32(p, bits);
        p += 4;
    }
    return p;
}

// A command that can't be recorded. The stage is flushed first so the GAP comes after its records.
static void input_drop(int slot) {
    input_slot_t* in = &inputs[slot];
    input_flush(slot, INPUT_RING_RESERVE);
    in->lost++;
    input_reset(in);
}

// ClientThink_real's early returns (qagame 0x159df0), tested in its order before it runs.
static int input_status(const gclient_t* gc, int32_t server_time) {
    if (gc->pers.connected != CON_CONNECTED) {
        return INPUT_STATUS_NOT_CONNECTED;
    }
    int32_t t = server_time;
    if (t > level->time + 200) {
        t = level->time + 200;
    }
    if (t < level->time - 1000) {
        t = level->time - 1000;
    }
    if (t - gc->ps.commandTime < 1 && gc->sess.spectatorState != SPECTATOR_FOLLOW) {
        return INPUT_STATUS_STALE;
    }
    if (level->intermissionTime) {
        return INPUT_STATUS_INTERMISSION;
    }
    if (level->timePauseBegin) {
        return INPUT_STATUS_PAUSED;
    }
    if (gc->deferredSpawnTime && gc->deferredSpawnTime < level->time) {
        return INPUT_STATUS_SPAWNED;
    }
    if (gc->ps.pm_type == PM_SPECTATOR) {
        if (gc->queuedSpectatorFollow == qtrue || gc->sess.spectatorState == SPECTATOR_FOLLOW) {
            return INPUT_STATUS_FOLLOWING;
        }
        return INPUT_STATUS_SPECTATOR;
    }
    return INPUT_STATUS_RAN;
}

// The result block that follows each command in a file with results. See the Input Recording wiki
// page.
static unsigned char* input_put_result(result_state_t* r, unsigned char* p, int status,
                                       const playerState_t* ps, int32_t server_time) {
    unsigned char* mask = p++;
    unsigned bits       = 0;
    if (status != INPUT_STATUS_RAN) {
        bits |= INPUT_RES_STATUS;
        *p++ = (unsigned char)status;
    }
    // A follower's ps is a copy of the followed player's.
    if (status == INPUT_STATUS_FOLLOWING || status == INPUT_STATUS_NOT_CONNECTED) {
        *mask = (unsigned char)bits;
        return p;
    }
    if (ps->commandTime != server_time) {
        bits |= INPUT_RES_TIME;
        p = put_zigzag(p, input_delta(ps->commandTime, server_time));
    }

    uint32_t motion[6];
    memcpy(motion, ps->origin, 3 * sizeof(float));
    memcpy(motion + 3, ps->velocity, 3 * sizeof(float));
    unsigned char* sub = p++;
    unsigned which     = 0;
    for (int i = 0; i < 6; i++) {
        if (motion[i] != r->motion[i]) {
            which |= 1u << i;
            p            = put_zigzag(p, input_delta((int32_t)motion[i], (int32_t)r->motion[i]));
            r->motion[i] = motion[i];
        }
    }
    if (which) {
        bits |= INPUT_RES_MOTION;
        *sub = (unsigned char)which;
    } else {
        p = sub;
    }

    sub   = p++;
    which = 0;
    if (ps->pm_type != r->pm_type) {
        which |= 0x01;
        p          = put_varint(p, (uint32_t)ps->pm_type);
        r->pm_type = ps->pm_type;
    }
    if (ps->pm_flags != r->pm_flags) {
        which |= 0x02;
        p           = put_varint(p, (uint32_t)ps->pm_flags);
        r->pm_flags = ps->pm_flags;
    }
    if (ps->groundEntityNum != r->ground) {
        which |= 0x04;
        p         = put_varint(p, (uint32_t)ps->groundEntityNum);
        r->ground = ps->groundEntityNum;
    }
    if (ps->viewheight != r->viewheight) {
        which |= 0x08;
        p             = put_zigzag(p, ps->viewheight);
        r->viewheight = ps->viewheight;
    }
    if (which) {
        bits |= INPUT_RES_PMOVE;
        *sub = (unsigned char)which;
    } else {
        p = sub;
    }

    sub   = p++;
    which = 0;
    for (int i = 0; i < 3; i++) {
        if (ps->delta_angles[i] != r->delta[i]) {
            which |= 1u << i;
            p           = put_zigzag(p, input_delta(ps->delta_angles[i], r->delta[i]));
            r->delta[i] = ps->delta_angles[i];
        }
    }
    if (which) {
        bits |= INPUT_RES_DELTA;
        *sub = (unsigned char)which;
    } else {
        p = sub;
    }

    *mask = (unsigned char)bits;
    return p;
}

// Room for one record in input_extra, or NULL if there is none and the record is counted as lost.
// The tail is kept for the LOST record.
static unsigned char* input_extra_room(void) {
    if (input_extra_len + INPUT_EXTRA_RECORD_MAX + 8 > sizeof(input_extra)) {
        input_extra_lost++;
        return NULL;
    }
    return input_extra + input_extra_len;
}

static void input_extra_commit(const unsigned char* end) {
    input_extra_len = (uint32_t)(end - input_extra);
}

static int input_capture(int slot) {
    if (!input_level(slot)) {
        input_stop(slot);
        return 0;
    }
    input_slot_t* in = &inputs[slot];
    if (in->results) {
        if (!g_entities || !level || !g_entities[slot].client) {
            input_drop(slot);
            return 0;
        }
        // The whole command goes in after the call, so the stage has to have room for the most it
        // can come to. Nothing else writes this slot's stage until then.
        if (in->len + INPUT_RECORD_MAX + INPUT_RESULT_MAX + INPUT_EXTRA_SIZE > sizeof(in->stage)) {
            input_flush(slot, INPUT_RING_RESERVE);
        }
        const gclient_t* gc = g_entities[slot].client;
        input_think_slot    = slot;
        input_think_gen     = demo_gen[slot];
        input_think_status  = input_status(gc, svs->clients[slot].lastUsercmd.serverTime);
        input_think_team    = gc->sess.sessionTeam;
        input_extra_len     = 0;
        input_extra_lost    = 0;
        input_shot_slot     = -1;
        input_damage_depth  = 0; // ClientThink is never reached from inside G_Damage
        return 1;
    }
    if (in->len + INPUT_RECORD_MAX > sizeof(in->stage)) {
        input_flush(slot, INPUT_RING_RESERVE);
    }
    input_encode(in, &svs->clients[slot]);
    return 0;
}

static void input_result(int slot) {
    input_slot_t* in    = &inputs[slot];
    const client_t* cl  = &svs->clients[slot];
    const gclient_t* gc = g_entities[slot].client;

    // ClientThink_real's inactivity check puts the player on the spectator team and returns.
    int status = input_think_status;
    if ((status == INPUT_STATUS_RAN || status == INPUT_STATUS_SPECTATOR || status == INPUT_STATUS_FOLLOWING) &&
        input_think_team != TEAM_SPECTATOR && gc->sess.sessionTeam == TEAM_SPECTATOR) {
        status = INPUT_STATUS_INACTIVE;
    }

    input_encode(in, cl);
    unsigned char* p = input_put_result(&in->st.res, in->stage + in->len, status, &gc->ps,
                                        cl->lastUsercmd.serverTime);
    memcpy(p, input_extra, input_extra_len);
    p += input_extra_len;
    if (input_extra_lost) {
        *p++ = INPUT_REC_LOST;
        p    = put_varint(p, input_extra_lost);
    }
    in->len = (uint32_t)(p - in->stage);
}

// TARGET records for the clients HAX_Begin moved back, as the shot's first trace finds them.
static void input_put_targets(int slot) {
    result_state_t* r = &inputs[slot].st.res;
    uint64_t moved    = input_shot_moved;
    for (int n = 0; moved; n++, moved >>= 1) {
        if (!(moved & 1)) {
            continue;
        }
        unsigned char* p = input_extra_room();
        if (!p) {
            continue;
        }
        const gentity_t* e = &g_entities[n];
        uint32_t box[6];
        memcpy(box, e->r.mins, 3 * sizeof(float));
        memcpy(box + 3, e->r.maxs, 3 * sizeof(float));
        int changed = memcmp(box, r->box[n], sizeof(box)) != 0;
        *p++        = INPUT_REC_TARGET;
        p           = put_varint(p, (uint32_t)n);
        *p++        = changed ? INPUT_TARGET_BOX : 0;
        p           = put_floats(p, e->r.currentOrigin, 3);
        if (changed) {
            p = put_floats(p, e->r.mins, 3);
            p = put_floats(p, e->r.maxs, 3);
            memcpy(r->box[n], box, sizeof(box));
        }
        input_extra_commit(p);
    }
}

static int input_lag_on(int weapon) {
    if (!input_lag_ms) {
        input_lag_ms = Cvar_FindVar("g_lagHaxMs");
    }
    if (!input_lag_history) {
        input_lag_history = Cvar_FindVar("g_lagHaxHistory");
    }
    return input_lag_ms && input_lag_history && input_lag_ms->integer && input_lag_history->integer &&
           weapon >= 0 && weapon < 32 && ((INPUT_REWOUND_WEAPONS >> weapon) & 1);
}

// Before the shot, notes the owner's missiles. After it, a MISSILE record for each one that is new.
static void input_missile_scan(int owner, int report) {
    int n = level->num_entities;
    if (n > MAX_GENTITIES) {
        n = MAX_GENTITIES;
    }
    if (!report) {
        memset(input_missiles_before, 0, sizeof(input_missiles_before));
    }
    for (int i = MAX_CLIENTS; i < n; i++) {
        const gentity_t* e = &g_entities[i];
        if (!e->inuse || e->s.eType != ET_MISSILE || e->r.ownerNum != owner) {
            continue;
        }
        uint8_t bit = (uint8_t)(1u << (i & 7));
        if (!report) {
            input_missiles_before[i >> 3] |= bit;
            continue;
        }
        if (input_missiles_before[i >> 3] & bit) {
            continue;
        }
        unsigned char* p = input_extra_room();
        if (!p) {
            return;
        }
        *p++ = INPUT_REC_MISSILE;
        p    = put_varint(p, (uint32_t)i);
        input_extra_commit(p);
    }
}

static int input_box_set(const float* mins, const float* maxs) {
    uint32_t bits[6] = {0};
    if (mins) {
        memcpy(bits, mins, 3 * sizeof(float));
    }
    if (maxs) {
        memcpy(bits + 3, maxs, 3 * sizeof(float));
    }
    for (int i = 0; i < 6; i++) {
        if (bits[i]) {
            return 1;
        }
    }
    return 0;
}

// Once a frame: the frame's commands go to the writer in one record per slot.
static void input_frame(void) {
    for (int slot = 0; slot < MAX_CLIENTS; slot++) {
        if (!input_open[slot]) {
            continue;
        }
        if (input_on[slot] && !input_level(slot)) {
            input_stop(slot);
        }
        input_flush(slot, INPUT_RING_RESERVE);
    }
}

// sv_demoMultiPov is set and the multi-POV slot exists.
static int demo_multipov_cvar(void) {
    return sv_demoMultiPov && sv_demoMultiPov->integer && Demo_MultiPovAvailable();
}

// An explicit per-slot request wins over the global cvar. The multi-POV slot follows
// sv_demoMultiPov rather than sv_demoRecord, and needs a free slot number either way.
static int demo_slot_wanted(int slot) {
    if (slot == DEMO_MULTIPOV_SLOT && !Demo_MultiPovAvailable()) {
        return 0;
    }
    if (demo_request[slot] > 0) {
        return 1;
    }
    if (demo_request[slot] < 0) {
        return 0;
    }
    if (slot == DEMO_MULTIPOV_SLOT) {
        return demo_multipov_cvar();
    }
    return sv_demoRecord->integer != 0;
}

static int demo_reconcile_thread(void) {
    // Needed if we're recording everyone, the multi-POV file, or any one slot was explicitly
    // asked for.
    int enabled = sv_demoRecord->integer != 0 || demo_multipov_cvar() || demo_forced_on > 0;

    if (enabled && demo_state_cached == DEMO_THREAD_RUNNING) {
        return 1;
    }
    if (!enabled && demo_state_cached == DEMO_THREAD_STOPPED) {
        return 0;
    }

    if (demo_state_cached == DEMO_THREAD_STOPPING) {
        pthread_mutex_lock(&demo_lock);
        demo_state_cached = demo_thread_state;
        pthread_mutex_unlock(&demo_lock);
        if (demo_state_cached != DEMO_THREAD_STOPPED) {
            return 0; // writer still draining
        }
        if (!enabled) {
            return 0;
        }
    }

    if (enabled) { // cached state is STOPPED, so start the writer.
        pthread_t th;
        if (pthread_create(&th, NULL, demo_writer_main, NULL)) {
            DebugPrint("demo: could not start writer thread; recording disabled\n");
            return 0;
        }
        pthread_detach(th);
        pthread_mutex_lock(&demo_lock);
        demo_thread_state = DEMO_THREAD_RUNNING;
        pthread_mutex_unlock(&demo_lock);
        demo_state_cached = DEMO_THREAD_RUNNING;
        DebugPrint("demo: writer thread started\n");
        return 1;
    }

    // Disabled while RUNNING: stop the writer, and SHUTDOWN finalises all open demos.
    // STOPPING is published in the same critical section as the record. Released first, the
    // writer can store STOPPED before this lands, leaving STOPPING stuck with no writer
    // alive: recording dead for the process, and every shutdown waiting out the drain.
    input_flush_all_final();
    demo_rec_hdr_t hdr = {DEMO_REC_SHUTDOWN, 0, 0, 0};
    pthread_mutex_lock(&demo_lock);
    int queued = demo_ring_put_locked(&hdr, NULL);
    if (queued == 0) {
        demo_thread_state = DEMO_THREAD_STOPPING;
    }
    pthread_mutex_unlock(&demo_lock);

    if (queued == 0) {
        demo_state_cached = DEMO_THREAD_STOPPING;
        memset(demo_active, 0, sizeof(demo_active));
        input_end_all();
    } // ring full: retried on a later message.
    return 0;
}

// sv_demoNameFormat can contain a '/', so segments are not necessarily all in one directory.
#define DEMO_SWEEP_DEPTH 8
#define DEMO_SWEEP_MIN_AGE 60 // seconds; see the note about other servers below.

static void demo_sweep_dir(const char* dir, int depth, time_t cutoff, unsigned* removed, unsigned* kept) {
    DIR* d = opendir(dir);
    if (!d) {
        return;
    }

    for (struct dirent* e = readdir(d); e; e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) {
            continue;
        }

        char path[512];
        if ((size_t)snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= sizeof(path)) {
            continue;
        }

        struct stat st;
        if (lstat(path, &st)) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (depth + 1 < DEMO_SWEEP_DEPTH) {
                demo_sweep_dir(path, depth + 1, cutoff, removed, kept);
            }
            continue;
        }
        if (!S_ISREG(st.st_mode)) {
            continue; // lstat, so a symlink is left alone rather than followed.
        }

        size_t len = strlen(e->d_name);
        if (len <= 5 || strcmp(e->d_name + len - 5, ".part")) {
            continue;
        }

        // Another server sharing this directory could have one of these open right now, and
        // an open segment gets written to constantly, so leave anything recent alone.
        if (st.st_mtime > cutoff) {
            (*kept)++;
            continue;
        }
        if (unlink(path)) {
            DebugPrint("demo: could not remove %s\n", path);
        } else {
            (*removed)++;
        }
    }

    closedir(d);
}

// The writer renames a segment into place once finalised, and every ordinary way out of the
// server finalises first, so a surviving .part belongs to a run that was killed outright or
// crashed with it open, and will never be completed.
static void demo_sweep_parts(void) {
    if (sv_demoCleanupParts && !sv_demoCleanupParts->integer) {
        return;
    }
    if (!fs_homepath || !fs_homepath->string[0]) {
        return;
    }

    const char* subdir = (sv_demoDir && sv_demoDir->string[0]) ? sv_demoDir->string : "demos";
    char dir[512];
    if ((size_t)snprintf(dir, sizeof(dir), "%s/%s", fs_homepath->string, subdir) >= sizeof(dir)) {
        return;
    }

    unsigned removed = 0, kept = 0;
    demo_sweep_dir(dir, 0, time(NULL) - DEMO_SWEEP_MIN_AGE, &removed, &kept);
    if (removed) {
        DebugPrint("demo: removed %u incomplete .part file(s) left by a previous run.\n", removed);
    }
    if (kept) {
        DebugPrint("demo: left %u .part file(s) written in the last %d seconds alone; another server may "
                   "still be recording them.\n",
                   kept, DEMO_SWEEP_MIN_AGE);
    }
}

void Demo_Init(void) {
    if (!Cvar_Get) {
        return;
    }
    // In serverinfo, so each demo's gamestate shows how the server was recording.
    sv_demoRecord       = Cvar_Get("sv_demoRecord", "0", CVAR_ARCHIVE | CVAR_SERVERINFO);
    sv_demoDir          = Cvar_Get("sv_demoDir", "demos", CVAR_ARCHIVE);
    sv_demoNameFormat   = Cvar_Get("sv_demoNameFormat", "%date_slot%slot_%name", CVAR_ARCHIVE);
    sv_demoCleanupParts = Cvar_Get("sv_demoCleanupParts", "1", CVAR_ARCHIVE);
    sv_demoSkipMapLoad  = Cvar_Get("sv_demoSkipMapLoad", "1", CVAR_ARCHIVE);
    sv_demoMultiPov     = Cvar_Get("sv_demoMultiPov", "0", CVAR_ARCHIVE);
    fs_homepath         = Cvar_FindVar("fs_homepath");

    // Once per process: by the second G_InitGame the .part files on disk are our own. So
    // sv_demoCleanupParts only has a say at startup.
    static qboolean swept = qfalse;
    if (!swept) {
        swept = qtrue;
        demo_sweep_parts();
    }
}

static int Demo_Interested(int slot) {
    if (demo_state_cached != DEMO_THREAD_STOPPED || demo_active[slot] || demo_request[slot] > 0) {
        return 1;
    }
    return sv_demoRecord && sv_demoRecord->integer;
}

// client is NULL for the multi-POV slot, which has no input file.
static int Demo_Want(int slot, int is_gamestate, const char* name, const client_t* client) {
    if (!sv_demoRecord || !fs_homepath) {
        return 0;
    }
    if (!demo_reconcile_thread()) {
        return 0;
    }

    demo_rec_hdr_t hdr = {0};
    hdr.slot           = (int32_t)slot;

    if (!demo_slot_wanted(slot)) {
        // Turned off mid-segment, so finalise now instead of waiting for a disconnect.
        if (demo_active[slot]) {
            demo_put_close(slot);
            demo_active[slot] = 0;
        }
        return 0;
    }

    if (is_gamestate) {
        // A valid demo begins at a gamestate.
        if (demo_active[slot]) {
            demo_put_close(slot); // OPEN should also finalise the writer-side.
            demo_active[slot] = 0;
        }
        // The path, then the .ucmd_91 header when this segment records input too.
        unsigned char payload[512 + INPUT_HDR_SIZE];
        char* path = (char*)payload;
        demo_build_name(path, 512, slot, name);
        size_t plen = strlen(path) + 1;
        int input   = client ? input_wanted(slot) : 0;
        if (input) {
            input_header(payload + plen, slot, client, input);
        }
        hdr.type = DEMO_REC_OPEN;
        hdr.len  = (uint32_t)(plen + (input ? INPUT_HDR_SIZE : 0));
        hdr.seq  = (int32_t)(demo_gen[slot] + 1); // seq is unused for OPEN.
        if (demo_ring_put(&hdr, payload) != 0) {
            return 0; // ring full; retry at this client's next gamestate.
        }
        demo_gen[slot]++;
        demo_active[slot] = 1;
        if (plen > sizeof(demo_path[slot])) {
            plen = sizeof(demo_path[slot]);
        }
        memcpy(demo_path[slot], path, plen);
        demo_path[slot][plen - 1] = '\0';
        if (input) {
            input_begin(slot, input);
        }
    } else if (!demo_active[slot]) {
        return 0; // we have not seen this slot's gamestate yet.
    }

    return 1;
}

static void msg_put_byte(msg_t* m, int value) {
    MSG_WriteBits(m, value & 0xFF, 8);
}

static void msg_put_long(msg_t* m, int value) {
    MSG_WriteBits(m, value, 32);
}

// QL sends server commands as they are, '%' included, so no character filtering here.
static void msg_put_string(msg_t* m, const char* s) {
    size_t n = s ? strnlen(s, MAX_STRING_CHARS) : 0;
    if (!s || n >= MAX_STRING_CHARS) {
        msg_put_byte(m, 0);
        return;
    }
    for (size_t i = 0; i <= n; i++) {
        msg_put_byte(m, (unsigned char)s[i]);
    }
}

// Raw bytes. The longest code in QL's Huffman table is 11 bits, so this always fits the scratch.
#define DEMO_CATCHUP_BUDGET 8192

// The skipped blocks can carry server commands the client has acknowledged since, so the block we
// resume on would leave them out. Replays everything after the gamestate's sequence that the
// ring still holds; the newest are kept if the budget runs out. Duplicates are ignored on playback.
static uint32_t demo_build_catchup(int slot, const client_t* client) {
    int hi = client->reliableSequence;
    int lo = demo_bias_cmdseq[slot] + 1;
    if (lo < hi - (MAX_RELIABLE_COMMANDS - 1)) {
        lo = hi - (MAX_RELIABLE_COMMANDS - 1); // older than the ring is deep; the text is gone
    }
    if (lo > hi) {
        return 0;
    }

    size_t raw = 4;
    int first  = hi + 1;
    for (int seq = hi; seq >= lo; seq--) {
        size_t need = 5 + strnlen(client->reliableCommands[seq & (MAX_RELIABLE_COMMANDS - 1)], MAX_STRING_CHARS) + 1;
        if (raw + need > DEMO_CATCHUP_BUDGET) {
            break;
        }
        raw += need;
        first = seq;
    }
    if (first > hi) {
        return 0;
    }

    msg_t m;
    memset(&m, 0, sizeof(m));
    m.data    = catchup_scratch;
    m.maxsize = (int)sizeof(catchup_scratch);

    msg_put_long(&m, client->lastClientCommand);
    for (int seq = first; seq <= hi; seq++) {
        msg_put_byte(&m, svc_serverCommand);
        msg_put_long(&m, seq);
        msg_put_string(&m, client->reliableCommands[seq & (MAX_RELIABLE_COMMANDS - 1)]);
    }
    msg_put_byte(&m, svc_EOF);

    if (m.overflowed || m.cursize <= 0) {
        DebugPrint("demo: catch-up block for slot %d overflowed; dropping it\n", slot);
        return 0;
    }
    if (first > lo) {
        DebugPrint("demo: slot %d catch-up kept commands %d..%d of %d..%d\n", slot, first, hi, lo, hi);
    }
    return (uint32_t)m.cursize;
}

static void Demo_CaptureBody(msg_t* msg, client_t* client) {
    if (!MSG_WriteBits || !svs || !svs->clients) {
        return;
    }
    if (msg->cursize <= 0 || msg->cursize > MAX_MSGLEN) {
        return;
    }

    long slot = client - svs->clients;
    if (slot < 0 || slot >= MAX_CLIENTS) {
        return;
    }

    int disk_maybe   = Demo_Interested((int)slot);
    int stream_maybe = Stream_Interested((int)slot);
    if (!disk_maybe && !stream_maybe) {
        return;
    }

    int seq          = client->netchan.outgoingSequence;
    int is_gamestate = (seq == client->gamestateMessageNum);

    // These reads are exact: Demo_Capture runs inside SV_SendClientSnapshot's own call to
    // SV_SendMessageToClient, after the snapshot was written from the same fields.
    int resumed = 0;
    if (!is_gamestate && demo_bias_window[slot]) {
        if (client->oldServerTime != 0) {
            return; // still stamped on the outgoing map's clock
        }
        if (client->state == CS_ACTIVE && client->deltaMessage > 0) {
            return; // a delta from a block we skipped; Demo_Frame makes the next one full
        }
        demo_bias_window[slot] = 0;
        resumed                = 1;
    }

    int to_disk   = disk_maybe && Demo_Want((int)slot, is_gamestate, client->name, client);
    int to_stream = stream_maybe && Stream_Want((int)slot, is_gamestate, client);

    if (is_gamestate) {
        demo_bias_window[slot] = (to_disk || to_stream) && sv_demoSkipMapLoad &&
                                 sv_demoSkipMapLoad->integer && client->oldServerTime != 0;
        demo_bias_cmdseq[slot] = client->reliableSequence;
        demo_delta_floor[slot] = demo_bias_window[slot] ? INT32_MAX : 0;
    } else if (resumed) {
        // No earlier snapshot made it into the file, so later ones may only delta from here on.
        demo_delta_floor[slot] = (to_disk || to_stream) ? seq : 0;
    }
    if (!to_disk && !to_stream) {
        return;
    }

    // With nothing skipped there is nothing to replay.
    uint32_t catchup = 0;
    if (resumed && seq - 1 > client->gamestateMessageNum) {
        catchup = demo_build_catchup((int)slot, client);
    }

    // Use a scratch buffer. The live outgoing message has to stay as it is.
    msg_t tmp   = *msg;
    tmp.data    = capture_scratch;
    tmp.maxsize = (int)sizeof(capture_scratch);
    memcpy(capture_scratch, msg->data, (size_t)msg->cursize);
    MSG_WriteBits(&tmp, svc_EOF, 8); // bit-accurate append.

    // Ahead of the resumed block, under the sequence of the last block we skipped, so the
    // sequence numbers in the file still go up.
    int catchup_lost = 0;
    if (catchup) {
        if (to_disk) {
            demo_rec_hdr_t hdr = {DEMO_REC_BLOCK, (int32_t)slot, (int32_t)(seq - 1), catchup};
            catchup_lost       = demo_ring_put(&hdr, catchup_scratch) != 0;
        }
        if (to_stream) {
            Stream_CatchupBlock((int)slot, seq - 1, catchup_scratch, catchup);
        }
    }

    if (to_disk) {
        demo_rec_hdr_t hdr = {DEMO_REC_BLOCK, (int32_t)slot, (int32_t)seq, (uint32_t)tmp.cursize};
        if (catchup_lost || demo_ring_put(&hdr, capture_scratch) != 0) {
            DebugPrint("demo: ring full, dropping slot %ld segment\n", slot);
            demo_active[slot] = 0;
            demo_put_close((int)slot);
        }
    }

    if (to_stream) {
        PROF_BEGIN(t_stream);
        Stream_Block((int)slot, seq, is_gamestate, client, capture_scratch, (uint32_t)tmp.cursize);
        PROF_END(PROF_STREAM_CAPTURE, t_stream);
    }
}

void Demo_Capture(msg_t* msg, client_t* client) {
    PROF_BEGIN(t_capture);
    Demo_CaptureBody(msg, client);
    PROF_END(PROF_DEMO_CAPTURE, t_capture);
}

// One byte load for every slot without a .ucmd_91 open, bots included.
int Demo_InputCapture(int slot) {
    if (slot < 0 || slot >= MAX_CLIENTS || !input_on[slot]) {
        return 0;
    }
    PROF_BEGIN(t_input);
    int after = input_capture(slot);
    PROF_END(PROF_INPUT_CAPTURE, t_input);
    return after;
}

// A drop during the call closes the file, and a command that ran into a different segment has
// nowhere to go, so either way nothing is recorded.
void Demo_InputResult(int slot) {
    input_think_slot = -1;
    input_shot_slot  = -1;
    if (slot < 0 || slot >= MAX_CLIENTS || !input_on[slot] || demo_gen[slot] != input_think_gen) {
        return;
    }
    PROF_BEGIN(t_result);
    input_result(slot);
    PROF_END(PROF_INPUT_RESULT, t_result);
}

void Demo_InputResultsAvailable(int available) {
    input_results_ok = available;
}

void Demo_InputShotBegin(gentity_t* ent, int probe) {
    int slot = input_think_slot;
    if (slot < 0 || input_shot_slot >= 0 || !ent || ent != &g_entities[slot] || !ent->client) {
        return;
    }
    unsigned char* p = input_extra_room();
    if (!p) {
        return;
    }
    // FireWeapon switches on s.weapon. ClientThink_real calls CheckGauntletAttack on ps.weapon.
    int weapon     = probe ? ent->client->ps.weapon : ent->s.weapon;
    unsigned flags = probe ? INPUT_SHOT_PROBE : 0;
    int32_t rewind = 0;
    // HAX_Begin (qagame 0x17b7a0): no rewind for a bot, and never further back than g_lagHaxMs.
    if (!probe && !(ent->r.svFlags & SVF_BOT) && input_lag_on(weapon)) {
        flags |= INPUT_SHOT_REWIND;
        rewind         = ent->client->ps.commandTime;
        int32_t oldest = level->time - input_lag_ms->integer;
        if (rewind < oldest) {
            rewind = oldest;
        }
    }
    *p++ = INPUT_REC_SHOT;
    *p++ = (unsigned char)weapon;
    *p++ = (unsigned char)flags;
    if (flags & INPUT_SHOT_REWIND) {
        p = put_zigzag(p, input_delta(rewind, sv->time));
    }
    input_extra_commit(p);

    input_shot_slot      = slot;
    input_shot_traced    = 0;
    input_shot_has_start = 0;
    input_shot_moved     = 0;
    input_shot_missiles  = !probe && weapon >= 0 && weapon < 32 && ((INPUT_MISSILE_WEAPONS >> weapon) & 1);
    if (input_shot_missiles) {
        input_missile_scan(slot, 0);
    }
}

void Demo_InputShotEnd(void) {
    if (input_shot_slot < 0) {
        return;
    }
    if (input_shot_missiles) {
        input_missile_scan(input_shot_slot, 1);
    }
    input_shot_slot = -1;
}

void Demo_InputTrace(const trace_t* tr, const float* start, const float* mins, const float* maxs,
                     const float* end, int capsule) {
    if (input_shot_slot < 0 || input_damage_depth || !tr || !start || !end) {
        return;
    }
    if (!input_shot_traced) {
        input_shot_traced = 1;
        input_put_targets(input_shot_slot);
    }
    unsigned char* p = input_extra_room();
    if (!p) {
        return;
    }
    *p++                    = INPUT_REC_TRACE;
    unsigned char* flags_at = p++;
    unsigned flags          = capsule ? INPUT_TRACE_CAPSULE : 0;

    uint32_t bits[3];
    memcpy(bits, start, sizeof(bits));
    if (!input_shot_has_start || memcmp(bits, input_shot_start, sizeof(bits))) {
        flags |= INPUT_TRACE_START;
        p = put_floats(p, start, 3);
        memcpy(input_shot_start, bits, sizeof(bits));
        input_shot_has_start = 1;
    }
    if (input_box_set(mins, maxs)) {
        static const float zero[3] = {0, 0, 0};
        flags |= INPUT_TRACE_BOX;
        p = put_floats(p, mins ? mins : zero, 3);
        p = put_floats(p, maxs ? maxs : zero, 3);
    }
    p = put_floats(p, end, 3);
    if (memcmp(end, tr->endpos, sizeof(tr->endpos))) {
        flags |= INPUT_TRACE_STOPPED;
        p = put_floats(p, tr->endpos, 3);
    }
    if (tr->startsolid) {
        flags |= INPUT_TRACE_STARTSOLID;
    }
    if (tr->allsolid) {
        flags |= INPUT_TRACE_ALLSOLID;
    }
    p = put_varint(p, (uint32_t)tr->entityNum);
    p = put_varint(p, (uint32_t)tr->surfaceFlags);
    // The railgun adds its headshot damage when contents has 0x400 (qagame 0x19a1b0).
    if (tr->contents) {
        flags |= INPUT_TRACE_CONTENTS;
        p = put_varint(p, (uint32_t)tr->contents);
    }
    *flags_at = (unsigned char)flags;
    input_extra_commit(p);
}

void Demo_InputLink(const gentity_t* ent) {
    if (input_shot_slot < 0 || input_shot_traced || input_damage_depth || !ent) {
        return;
    }
    ptrdiff_t n = ent - g_entities;
    if (n >= 0 && n < MAX_CLIENTS && n != input_shot_slot) {
        input_shot_moved |= 1ull << n;
    }
}

void Demo_InputDamageBegin(demo_damage_t* d, const gentity_t* targ, const gentity_t* attacker) {
    input_damage_depth++;
    d->record = 0;
    if (!targ || !targ->client || !attacker || !attacker->client || !g_entities) {
        return;
    }
    ptrdiff_t a = attacker - g_entities;
    if (a < 0 || a >= MAX_CLIENTS || !input_on[a] || !inputs[a].results) {
        return;
    }
    d->record = 1;
    d->blood  = targ->client->damage_blood;
    d->armor  = targ->client->damage_armor;
    d->health = targ->health;
}

// G_Damage adds what it took from health and armour to the target's damage_blood and
// damage_armor (qagame 0x172010), and nothing clears those until ClientEndFrame.
void Demo_InputDamageEnd(const demo_damage_t* d, const gentity_t* targ, const gentity_t* inflictor,
                         const gentity_t* attacker, int dflags, int mod) {
    if (input_damage_depth > 0) {
        input_damage_depth--;
    }
    if (!d->record) {
        return;
    }
    int take  = targ->client->damage_blood - d->blood;
    int asave = targ->client->damage_armor - d->armor;
    int slot  = (int)(attacker - g_entities);
    if ((!take && !asave) || !input_on[slot]) {
        return;
    }

    input_slot_t* in = &inputs[slot];
    int outside      = slot != input_think_slot;
    unsigned char* p;
    if (outside) {
        if (in->len + INPUT_EXTRA_RECORD_MAX > sizeof(in->stage)) {
            input_flush(slot, INPUT_RING_RESERVE);
        }
        p = in->stage + in->len;
    } else if (!(p = input_extra_room())) {
        return;
    }

    unsigned flags = 0;
    if (dflags & DAMAGE_RADIUS) {
        flags |= INPUT_DAMAGE_SPLASH;
    }
    if (inflictor && inflictor != attacker) {
        flags |= INPUT_DAMAGE_INFLICTOR;
    }
    if (input_shot_slot == slot) {
        flags |= INPUT_DAMAGE_IN_SHOT;
    }
    if (outside) {
        flags |= INPUT_DAMAGE_OUTSIDE;
    }
    if (d->health <= 0) {
        flags |= INPUT_DAMAGE_DEAD;
    } else if (targ->health <= 0) {
        flags |= INPUT_DAMAGE_KILLED;
    }
    *p++ = INPUT_REC_DAMAGE;
    p    = put_varint(p, (uint32_t)(targ - g_entities));
    p    = put_varint(p, (uint32_t)take);
    p    = put_varint(p, (uint32_t)asave);
    *p++ = (unsigned char)mod;
    *p++ = (unsigned char)flags;
    if (flags & INPUT_DAMAGE_INFLICTOR) {
        p = put_varint(p, (uint32_t)(inflictor - g_entities));
    }
    if (outside) {
        p       = put_zigzag(p, input_delta(level->time, in->st.sv_time));
        in->len = (uint32_t)(p - in->stage);
    } else {
        input_extra_commit(p);
    }
}

void Demo_ClientDisconnect(int slot) {
    if (slot < 0 || slot >= MAX_CLIENTS) {
        return;
    }
    demo_active[slot]      = 0;
    demo_bias_window[slot] = 0;
    demo_delta_floor[slot] = 0;
    // Drop the overrides too: the next player in this slot shouldn't inherit them.
    Demo_Request(slot, 0);
    demo_input_request[slot] = -1;
    if (demo_state_cached == DEMO_THREAD_RUNNING) {
        demo_put_close(slot);
    }
}

void Demo_CloseAll(void) {
    memset(demo_active, 0, sizeof(demo_active));
    memset(demo_bias_window, 0, sizeof(demo_bias_window));
    memset(demo_delta_floor, 0, sizeof(demo_delta_floor));
    if (demo_state_cached == DEMO_THREAD_RUNNING) {
        input_flush_all_final();
        demo_rec_hdr_t hdr = {DEMO_REC_CLOSE_ALL, 0, 0, 0};
        demo_ring_put(&hdr, NULL);
    }
    input_end_all();
}

// A client whose acks still trail the block we resumed on can be sent a delta from a block that
// isn't in the file, and every snapshot after it fails to decode until the next full one. This
// runs after the client's packets and before its snapshot, so -1 here makes that snapshot full.
// Re-checked every frame, since a rate-delayed client's next packet sets deltaMessage again.
void Demo_Frame(void) {
    input_frame();
    if (!svs || !svs->clients || !sv_maxclients) {
        return;
    }
    int limit = sv_maxclients->integer;
    if (limit > MAX_CLIENTS) {
        limit = MAX_CLIENTS;
    }

    for (int slot = 0; slot < limit; slot++) {
        int32_t min_seq = demo_delta_floor[slot];
        if (!min_seq) {
            continue;
        }
        if (!demo_active[slot] && !Stream_IsStreaming(slot)) {
            demo_bias_window[slot] = 0; // no one is recording it any more
            demo_delta_floor[slot] = 0;
            continue;
        }
        client_t* cl = &svs->clients[slot];
        if (cl->deltaMessage >= min_seq) {
            demo_delta_floor[slot] = 0; // acks only go up from here
        } else if (cl->deltaMessage > 0) {
            cl->deltaMessage = -1;
        }
    }
}

// Drops every per-slot override. Not part of Demo_CloseAll: a map change keeps the same clients
// in the same slots, so an override has to survive it. A shutdown does not. SV_Shutdown Z_Free's
// the client array outright (@qzeroded 0x43d880) and never calls SV_DropClient, so nothing
// reaches Demo_ClientDisconnect and the override would still stand for the next occupant.
void Demo_ClearRequests(void) {
    for (int slot = 0; slot < MAX_CLIENTS; slot++) {
        Demo_Request(slot, 0); // keeps demo_forced_on in step
        demo_input_request[slot] = -1;
    }
    Demo_Request(DEMO_MULTIPOV_SLOT, 0);
}

// Milliseconds from now, on the clock PTHREAD_COND_INITIALIZER leaves a condvar using.
static void demo_deadline(struct timespec* ts, long ms) {
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000L;
    }
}

static int demo_past_deadline(const struct timespec* deadline) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    if (now.tv_sec != deadline->tv_sec) {
        return now.tv_sec > deadline->tv_sec;
    }
    return now.tv_nsec >= deadline->tv_nsec;
}

// Finalise every open segment and wait for the writer to have actually done it. Demo_CloseAll
// only posts to the ring, and the writer is detached, so at process exit that races and finalises
// nothing. The wait is bounded and polled. See demo_seq_done.
void Demo_DrainFinalise(void) {
    struct timespec deadline;
    demo_deadline(&deadline, DEMO_DRAIN_TIMEOUT_MS);

    // Already stopping means a SHUTDOWN record is in flight and finalises everything on its way
    // out, so wait for the writer rather than posting a CLOSE_ALL behind it. Nothing else can
    // have queued that SHUTDOWN; demo_reconcile_thread posts it from this same thread.
    if (demo_state_cached == DEMO_THREAD_STOPPING) {
        for (;;) {
            pthread_mutex_lock(&demo_lock);
            demo_thread_state_t state = demo_thread_state;
            pthread_mutex_unlock(&demo_lock);
            if (state == DEMO_THREAD_STOPPED) {
                demo_state_cached = state;
                return;
            }
            if (demo_past_deadline(&deadline)) {
                DebugPrint("demo: writer still draining after %d ms; segment(s) left as .part\n",
                           DEMO_DRAIN_TIMEOUT_MS);
                return;
            }
            usleep(1000);
        }
    }

    if (demo_state_cached != DEMO_THREAD_RUNNING) {
        return; // nothing has been recorded, so there is nothing open to finalise.
    }

    memset(demo_active, 0, sizeof(demo_active));
    memset(demo_bias_window, 0, sizeof(demo_bias_window));
    memset(demo_delta_floor, 0, sizeof(demo_delta_floor));
    input_flush_all_final();
    demo_rec_hdr_t hdr = {DEMO_REC_CLOSE_ALL, 0, 0, 0};
    int rc             = demo_ring_put(&hdr, NULL);
    input_end_all();
    if (rc != 0) {
        DebugPrint("demo: ring full at shutdown; open segment(s) left as .part\n");
        return;
    }

    // No other thread puts, so the count now standing is the record we just queued.
    unsigned long long target = atomic_load_explicit(&demo_seq_put, memory_order_relaxed);
    while (atomic_load_explicit(&demo_seq_done, memory_order_acquire) < target) {
        if (demo_past_deadline(&deadline)) {
            DebugPrint("demo: writer did not finalise within %d ms; segment(s) left as .part\n",
                       DEMO_DRAIN_TIMEOUT_MS);
            return;
        }
        usleep(1000);
    }
}

qboolean Demo_Request(int slot, int mode) {
    if (slot < 0 || slot >= DEMO_SLOTS) {
        return qfalse;
    }

    int8_t want = (mode > 0) ? 1 : (mode < 0 ? -1 : 0);
    if (demo_request[slot] == want) {
        return qtrue;
    }

    // demo_forced_on only changes here, so it can't drift from the array.
    if (demo_request[slot] > 0) {
        demo_forced_on--;
    }
    if (want > 0) {
        demo_forced_on++;
    }
    demo_request[slot] = want;
    return qtrue;
}

int Demo_GetRequest(int slot) {
    if (slot < 0 || slot >= DEMO_SLOTS) {
        return 0;
    }
    return demo_request[slot];
}

qboolean Demo_RequestInput(int slot, int level) {
    if (slot < 0 || slot >= MAX_CLIENTS || level < -1 || level > INPUT_RESULTS) {
        return qfalse;
    }
    demo_input_request[slot] = (int8_t)level;
    return qtrue;
}

qboolean Demo_IsRecording(int slot) {
    if (slot < 0 || slot >= DEMO_SLOTS) {
        return qfalse;
    }
    return demo_active[slot] ? qtrue : qfalse;
}

const char* Demo_GetPath(int slot) {
    if (slot < 0 || slot >= DEMO_SLOTS || !demo_active[slot] || !demo_path[slot][0]) {
        return NULL;
    }
    return demo_path[slot];
}

// See writer_handle_flush. We send the generation so the writer can fail the request if
// the slot has moved on to another segment by then.
qboolean Demo_Flush(int slot) {
    if (slot < 0 || slot >= DEMO_SLOTS) {
        return qfalse;
    }
    if (demo_state_cached != DEMO_THREAD_RUNNING || !demo_active[slot]) {
        return qfalse;
    }
    if (slot < MAX_CLIENTS && input_open[slot]) {
        input_flush(slot, INPUT_RING_RESERVE); // so the writer flushes this frame's commands too
    }
    demo_rec_hdr_t hdr = {DEMO_REC_FLUSH, (int32_t)slot, (int32_t)demo_gen[slot], 0};
    return demo_ring_put(&hdr, NULL) == 0 ? qtrue : qfalse;
}

// The writer lost the segment, so stop feeding it. Ignored unless the slot is still on
// the same segment, so a reopen in the meantime is never killed by a stale completion.
// Any .ucmd_91 went out in the same report.
void Demo_AbandonSlot(int slot, uint32_t gen) {
    if (slot < 0 || slot >= DEMO_SLOTS || demo_gen[slot] != gen) {
        return;
    }
    demo_active[slot] = 0;
    if (slot < MAX_CLIENTS) {
        input_on[slot]   = 0;
        input_open[slot] = 0;
    }
}

int Demo_MultiPovAvailable(void) {
    // The recording takes slot number sv_maxclients, the first one no client can have, so a
    // 64-slot server has none to give it.
    return sv_maxclients && sv_maxclients->integer > 0 && sv_maxclients->integer < MAX_CLIENTS;
}

int Demo_MultiPovWanted(void) {
    if (!sv_demoRecord || !fs_homepath) {
        return 0;
    }
    if (!demo_slot_wanted(DEMO_MULTIPOV_SLOT)) {
        if (demo_active[DEMO_MULTIPOV_SLOT]) {
            demo_put_close(DEMO_MULTIPOV_SLOT);
            demo_active[DEMO_MULTIPOV_SLOT] = 0;
        }
        return 0;
    }
    return 1;
}

int Demo_MultiPovWant(int is_gamestate) {
    return Demo_Want(DEMO_MULTIPOV_SLOT, is_gamestate, "multipov", NULL);
}

void Demo_MultiPovBlock(int seq, const unsigned char* data, uint32_t len) {
    if (!demo_active[DEMO_MULTIPOV_SLOT] || len == 0 || len > sizeof(writer_scratch)) {
        return;
    }
    demo_rec_hdr_t hdr = {DEMO_REC_BLOCK, DEMO_MULTIPOV_SLOT, (int32_t)seq, len};
    if (demo_ring_put(&hdr, data) != 0) {
        DebugPrint("demo: ring full, dropping the multi-POV segment\n");
        demo_active[DEMO_MULTIPOV_SLOT] = 0;
        demo_put_close(DEMO_MULTIPOV_SLOT);
    }
}

unsigned Demo_PendingFinished(void) {
    return atomic_load_explicit(&demo_done_pending, memory_order_relaxed);
}

qboolean Demo_PollFinished(demo_finished_t* out) {
    qboolean got = qfalse;
    pthread_mutex_lock(&demo_lock);
    if (demo_done_tail != demo_done_head) {
        *out = demo_done[demo_done_tail % DEMO_DONE_MAX];
        demo_done_tail++;
        atomic_fetch_sub_explicit(&demo_done_pending, 1, memory_order_relaxed);
        got = qtrue;
    }
    pthread_mutex_unlock(&demo_lock);
    return got;
}

unsigned Demo_TakeDroppedCount(void) {
    pthread_mutex_lock(&demo_lock);
    unsigned n        = demo_done_dropped;
    demo_done_dropped = 0;
    atomic_fetch_sub_explicit(&demo_done_pending, n, memory_order_relaxed);
    pthread_mutex_unlock(&demo_lock);
    return n;
}
