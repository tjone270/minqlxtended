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

// demo_scan, demo_index and demo_cut. See democut.h for the contract, the clock and the failure
// modes.

#include "democut.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dc_parser.h"
#include "dc_protocol.h"

// ---------------------------------------------------------------------------
// shared walk
// ---------------------------------------------------------------------------

typedef struct {
    demo_scan_t *scan;
    int armSeq;

    int haveFirst;
    int pendingLive;
    int seenArm;

    // Block sequence and server time of the first snapshot in the current clock epoch. Reset at
    // every backward clock jump, so they hold arm_ms's epoch when arm_ms is found.
    int epochSeq;
    int epochMs;

    // Current block, set by the walker before each message so the snapshot
    // callback can stamp an index row with it.
    long long curOff;
    int curLen;
    int curSeq;

    // demo_index() only.
    int collectRows;
    demo_snap_t *rows;
    int rowCount;
    int rowCap;
    int oom;
} dc_scan_state_t;

static void dc_err(char *err_buf, int err_buf_len, const char *fmt, ...) {
    if (!err_buf || err_buf_len <= 0) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err_buf, (size_t)err_buf_len, fmt, ap);
    va_end(ap);
}

// 1 when a config string value has exactly "\time\0", QL's "match in progress" marker. 0 for any
// other "\time\" value or none. See DEMO_CS_WARMUP_INDEX in democut.h.
static int dc_cs_time_is_match_live(const char *cs) {
    static const char key[] = "\\time\\";
    if (cs == NULL) {
        return 0;
    }
    const char *p = strstr(cs, key);
    if (p == NULL) {
        return 0;
    }
    p += sizeof(key) - 1;
    return (p[0] == '0' && (p[1] == '\0' || p[1] == '\\')) ? 1 : 0;
}

static int dc_rows_add(dc_scan_state_t *st, long long off, int t, int len, int delta) {
    if (st->oom) {
        return 0;
    }
    if (st->rowCount == st->rowCap) {
        // ~40 Hz snapshots, so 4096 rows is roughly the first 100 seconds; a
        // long match doubles a handful of times and stops there.
        const int newCap       = (st->rowCap == 0) ? 4096 : (st->rowCap * 2);
        demo_snap_t *const buf = (demo_snap_t *)realloc(st->rows, (size_t)newCap * sizeof(demo_snap_t));
        if (buf == NULL) {
            st->oom = 1;
            return 0;
        }
        st->rows   = buf;
        st->rowCap = newCap;
    }
    demo_snap_t *const row = &st->rows[st->rowCount++];
    row->off               = off;
    row->t                 = t;
    row->len               = len;
    row->delta             = delta;
    return 1;
}

static void dc_on_gamestate(dc_parser_t *p, void *user) {
    dc_scan_state_t *st = (dc_scan_state_t *)user;
    st->scan->gamestate_count++;
    if (st->scan->gamestate_count == 1) {
        st->scan->client_num     = p->inClientNum;
        st->scan->gamestate_live = dc_cs_time_is_match_live(p->configStrings[DEMO_CS_WARMUP_INDEX]);
    }
}

static void dc_on_command(dc_parser_t *p, int seq, const char *text, int csIndex, const char *csValue,
                          void *user) {
    dc_scan_state_t *st = (dc_scan_state_t *)user;
    (void)seq;
    (void)text;

    if (p->inGameStateIndex != 0) {
        return; // past the leading gamestate: a different clock entirely
    }
    if (csIndex != DEMO_CS_WARMUP_INDEX || st->scan->live_ms >= 0) {
        return;
    }
    if (st->armSeq < 0 || st->curSeq < st->armSeq) {
        return;
    }
    if (dc_cs_time_is_match_live(csValue)) {
        // Commands come before the snapshot in a server message, so this update already applies
        // to this message's snapshot, and that's the time we report.
        st->pendingLive = 1;
    }
}

static void dc_on_snapshot(dc_parser_t *p, const dc_snapshot_t *snap, void *user) {
    dc_scan_state_t *st = (dc_scan_state_t *)user;
    demo_scan_t *s      = st->scan;
    const int t         = snap->serverTime;

    if (p->inGameStateIndex != 0) {
        return; // only gamestate 0 contributes times
    }

    if (!st->haveFirst) {
        s->first_ms  = t;
        st->haveFirst = 1;
        st->epochSeq  = st->curSeq;
        st->epochMs   = t;
    } else if (t < s->last_ms) {
        st->epochSeq = st->curSeq; // a new clock epoch starts on this snapshot
        st->epochMs  = t;
        s->clock_resets++;
        // With arm_ms set, this jump is inside the range a cut would select from. A jump before
        // arm_ms is in stale data the cut drops anyway, so it doesn't count.
        if (s->arm_ms >= 0) {
            s->clock_resets_since_arm++;
        }
        // The same for a cut from live_ms.
        if (s->live_ms >= 0) {
            s->clock_resets_since_live++;
        }
    }
    s->last_ms = t;
    s->snapshot_count++;

    if (s->arm_ms < 0 && st->armSeq >= 0 && st->curSeq >= st->armSeq) {
        s->arm_ms            = t;
        s->arm_epoch_seq     = st->epochSeq;
        s->arm_epoch_firstms = st->epochMs;
    }
    if (st->pendingLive && s->live_ms < 0) {
        s->live_ms      = t;
        s->live_seq     = st->curSeq;
        st->pendingLive = 0;
    }

    if (st->collectRows) {
        dc_rows_add(st, st->curOff, t, st->curLen, snap->deltaWireNum);
    }
}

// collectRows != 0 turns on the per-snapshot index rows.
static int dc_walk(const char *who, const char *in_path, long long max_bytes, int arm_seq, demo_scan_t *out,
                   dc_scan_state_t *st, int collectRows, dc_parser_t *parser,
                   char *err_buf, int err_buf_len) {
    FILE *fp          = NULL;
    dc_byte *buffer   = NULL;
    long long filePos = 0;
    int rc            = 0;

    if (err_buf && err_buf_len > 0) {
        err_buf[0] = '\0';
    }

    memset(out, 0, sizeof(*out));
    out->first_ms              = -1;
    out->last_ms               = -1;
    out->arm_ms                = -1;
    out->live_ms               = -1;
    out->live_seq              = -1;
    out->arm_epoch_seq         = -1;
    out->arm_epoch_firstms     = -1;
    out->client_num            = -1;
    out->clock_resets_since_arm  = (arm_seq >= 0) ? 0 : -1;
    out->clock_resets_since_live = (arm_seq >= 0) ? 0 : -1;

    memset(st, 0, sizeof(*st));
    st->scan        = out;
    st->armSeq      = arm_seq;
    st->curSeq      = -1;
    st->collectRows = collectRows;

    fp = fopen(in_path, "rb");
    if (fp == NULL && max_bytes >= 0) {
        // A capture still recording is read as "<name>.part", and the writer renames it to
        // <name> when it ends.
        char final[1024];
        const size_t n = strlen(in_path);
        if (n > 5 && n - 5 < sizeof(final) && !strcmp(in_path + n - 5, ".part")) {
            memcpy(final, in_path, n - 5);
            final[n - 5] = '\0';
            fp           = fopen(final, "rb");
        }
    }
    if (fp == NULL) {
        dc_err(err_buf, err_buf_len, "%s: cannot open %s", who, in_path);
        return 1;
    }

    buffer = (dc_byte *)malloc(DC_MAX_MSGLEN);
    if (buffer == NULL) {
        fclose(fp);
        dc_err(err_buf, err_buf_len, "%s: out of memory", who);
        return 1;
    }

    parser->cb.user         = st;
    parser->cb.on_gamestate = dc_on_gamestate;
    parser->cb.on_command   = dc_on_command;
    parser->cb.on_snapshot  = dc_on_snapshot;

    for (;;) {
        const long long msgOff = filePos;
        int32_t header[2];

        if (max_bytes >= 0 && msgOff + 8 > max_bytes) {
            break; // the limit ends the file here, like a short read
        }
        if (fread(header, sizeof(int32_t), 2, fp) != 2) {
            break; // clean end of file, or a capture truncated by a crash
        }
        if (header[0] == -1 && header[1] == -1) {
            break; // the writer's explicit end-of-demo marker
        }
        if (header[0] == 0 && header[1] == 0) {
            break; // zeros, as a file can end after a power cut: keep what we have
        }
        const int seq = (int)header[0];
        const int len = (int)header[1];
        if (len <= 0 || len > DC_MAX_MSGLEN) {
            dc_err(err_buf, err_buf_len, "%s: bad block length %d at message %d in %s", who, len,
                   out->message_count, in_path);
            rc = 1;
            break;
        }
        if (max_bytes >= 0 && msgOff + 8 + len > max_bytes) {
            break;
        }
        if (fread(buffer, 1, (size_t)len, fp) != (size_t)len) {
            break; // truncated tail: keep whatever we parsed up to here
        }
        filePos = msgOff + 8 + (long long)len;

        st->curOff = msgOff;
        st->curLen = len;
        st->curSeq = seq;

        const int step = dc_parser_parse_message(parser, buffer, len, seq);
        out->message_count++;
        if (step < 0) {
            dc_err(err_buf, err_buf_len, "%s: %s (message %d of %s)", who,
                   parser->errSet ? parser->err : "parse error", out->message_count, in_path);
            rc = 1;
            break;
        }
        if (st->oom) {
            dc_err(err_buf, err_buf_len, "%s: out of memory collecting snapshot %d of %s", who,
                   out->snapshot_count, in_path);
            rc = 1;
            break;
        }
        if (step == 0) {
            break; // the cut finished; nothing past here is wanted
        }
    }

    dc_parser_finish(parser);
    if (rc == 0 && parser->errSet) {
        dc_err(err_buf, err_buf_len, "%s: %s", who, parser->err);
        rc = 1;
    }

    free(buffer);
    fclose(fp);
    return rc;
}

static int dc_scan_common(const char *who, const char *in_path, long long max_bytes, int arm_seq, demo_scan_t *out,
                          dc_scan_state_t *st, int collectRows, char *err_buf, int err_buf_len) {
    memset(st, 0, sizeof(*st));
    if (in_path == NULL || out == NULL) {
        dc_err(err_buf, err_buf_len, "%s: NULL argument", who);
        return 1;
    }

    dc_parser_t *parser = dc_parser_create();
    if (parser == NULL) {
        dc_err(err_buf, err_buf_len, "%s: out of memory", who);
        return 1;
    }

    int rc = dc_walk(who, in_path, max_bytes, arm_seq, out, st, collectRows, parser, err_buf, err_buf_len);
    dc_parser_destroy(parser);

    if (rc == 0 && out->snapshot_count == 0) {
        dc_err(err_buf, err_buf_len, "%s: no snapshot found in %s (%d messages)", who, in_path,
               out->message_count);
        rc = 1;
    }
    return rc;
}

int demo_scan(const char *in_path, long long max_bytes, int arm_seq, demo_scan_t *out, char *err_buf,
              int err_buf_len) {
    dc_scan_state_t st;
    const int rc = dc_scan_common("demo_scan", in_path, max_bytes, arm_seq, out, &st, 0, err_buf, err_buf_len);
    free(st.rows);
    return rc;
}

int demo_index(const char *in_path, demo_index_result_t *out, char *err_buf, int err_buf_len) {
    dc_scan_state_t st;

    if (err_buf && err_buf_len > 0) {
        err_buf[0] = '\0';
    }
    if (out == NULL) {
        dc_err(err_buf, err_buf_len, "demo_index: NULL argument");
        return 1;
    }
    memset(out, 0, sizeof(*out));

    // arm_seq is -1. arm_ms/live_ms only make sense on a raw capture, and we only index finished
    // files.
    const int rc = dc_scan_common("demo_index", in_path, -1, -1, &out->scan, &st, 1, err_buf, err_buf_len);
    if (rc != 0) {
        free(st.rows);
        memset(out, 0, sizeof(*out));
        return rc;
    }

    out->snaps         = st.rows;
    out->count         = st.rowCount;
    out->delta_unknown = 0;

    // The rows and snapshot_count come off the same callback, so this only trips if a code change
    // breaks that. It stops a short index from being published.
    if (out->count != out->scan.snapshot_count) {
        dc_err(err_buf, err_buf_len, "demo_index: collected %d row(s) but counted %d snapshot(s) in %s",
               out->count, out->scan.snapshot_count, in_path);
        demo_index_free(out);
        return 1;
    }
    return 0;
}

void demo_index_free(demo_index_result_t *out) {
    if (out == NULL) {
        return;
    }
    free(out->snaps);
    out->snaps = NULL;
    out->count = 0;
}

int demo_cut(const char *in_path, long long max_bytes, const char *out_path, int start_ms, int end_ms,
             int start_seq, char *err_buf, int err_buf_len) {
    if (err_buf && err_buf_len > 0) {
        err_buf[0] = '\0';
    }
    if (in_path == NULL || out_path == NULL) {
        dc_err(err_buf, err_buf_len, "demo_cut: NULL argument");
        return 1;
    }

    // This catches end_ms = -1; see democut.h.
    if (start_ms >= end_ms) {
        dc_err(err_buf, err_buf_len,
               "invalid range: start_ms (%d) must be < end_ms (%d); note end_ms=-1 does NOT mean "
               "\"to end of file\" -- pass a real end server-time (e.g. INT32_MAX)",
               start_ms, end_ms);
        return 1;
    }

    dc_parser_t *parser = dc_parser_create();
    if (parser == NULL) {
        dc_err(err_buf, err_buf_len, "demo_cut: out of memory");
        return 1;
    }
    if (strlen(out_path) >= sizeof(parser->outPath)) {
        dc_parser_destroy(parser);
        dc_err(err_buf, err_buf_len, "demo_cut: output path too long: %s", out_path);
        return 1;
    }
    dc_parser_set_cut(parser, start_ms, end_ms, start_seq, out_path);

    demo_scan_t scan;
    dc_scan_state_t st;
    int rc = dc_walk("demo_cut", in_path, max_bytes, -1, &scan, &st, 0, parser, err_buf, err_buf_len);
    const int outMessages  = parser->outMessageCount;
    const int outSnapshots = parser->outSnapshotCount;
    const int outCreated   = parser->outCreated;
    free(st.rows);
    dc_parser_destroy(parser);

    if (rc == 0 && outMessages == 0) {
        dc_err(err_buf, err_buf_len,
               "demo_cut: window [%d,%d] (from seq %d) selected no message of %s (its own range is "
               "[%d,%d], %d snapshot(s), %d gamestate(s))",
               start_ms, end_ms, start_seq, in_path, scan.first_ms, scan.last_ms, scan.snapshot_count,
               scan.gamestate_count);
        rc = 1;
    } else if (rc == 0 && outSnapshots == 0) {
        // The engine opens a gamestate with nothing after it and sits there forever, so this is a
        // failed cut.
        dc_err(err_buf, err_buf_len,
               "demo_cut: window [%d,%d] (from seq %d) of %s produced a gamestate but no snapshot",
               start_ms, end_ms, start_seq, in_path);
        rc = 1;
    }
    if (rc != 0 && outCreated) {
        remove(out_path);
    }
    return rc;
}
