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

// Standalone harness for democut's reading side (demo_scan + demo_index).
//
// Build from democut/, all on one line (leave out test_cut.c, which has its own main()):
//     gcc -std=gnu11 -O2 -Wall -Wextra -o test_scan test_scan.c democut.c dc_parser.c
//         dc_msg_read.c dc_msg_write.c dc_fields.c dc_huffman.c
//
// Usage:
//     ./test_scan [--json] [--limit bytes] <demo.dm_91> [arm_seq]
//
// --json prints one line of JSON for the UDT differ: the fields the acceptance criteria compare,
// so two cutters can be compared with a plain text diff. --limit scans only the first <bytes>,
// skips demo_index and the checks, and always prints JSON.
//
// Otherwise these checks run, and any failure exits non-zero:
//   1. demo_index() and demo_scan() agree on the snapshot count, range, gamestate count, message
//      count and client number. They share one walker.
//   2. Every row sits inside the file (off + 8 + len included), offsets never go backwards and
//      every length is positive. A seeker relies on this.
//   3. delta_unknown is 0 and every delta is a real wire byte, 0 to 255.
// A cut output's first row should also be a full snapshot (delta 0). That's printed, but a raw
// capture can start mid-chain, so it isn't checked.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "democut.h"

static long long file_size(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    const long long n = ftell(f);
    fclose(f);
    return n;
}

// The scalar fields come from the demo_scan() run, the only one given arm_seq. The rows come from
// demo_index(), which always uses arm_seq = -1. Swap them and every arm field prints -1.
static void print_json(const char *path, const demo_scan_t *s, const demo_index_result_t *idx,
                       int arm_seq) {
    printf("{\"file\":\"%s\",\"arm_seq\":%d,", path, arm_seq);
    printf("\"first_ms\":%d,\"last_ms\":%d,\"arm_ms\":%d,\"live_ms\":%d,", s->first_ms, s->last_ms,
           s->arm_ms, s->live_ms);
    printf("\"live_seq\":%d,\"arm_epoch_seq\":%d,\"arm_epoch_firstms\":%d,", s->live_seq,
           s->arm_epoch_seq, s->arm_epoch_firstms);
    printf("\"gamestate_count\":%d,\"clock_resets\":%d,\"clock_resets_since_arm\":%d,", s->gamestate_count,
           s->clock_resets, s->clock_resets_since_arm);
    printf("\"clock_resets_since_live\":%d,", s->clock_resets_since_live);
    printf("\"snapshot_count\":%d,\"message_count\":%d,\"client_num\":%d,", s->snapshot_count,
           s->message_count, s->client_num);
    printf("\"gamestate_live\":%d", s->gamestate_live);
    if (!idx) {
        printf("}\n"); // --limit: demo_index reads the whole file, so there are no rows to show
        return;
    }
    printf(",\"delta_unknown\":%d,\"snapshots\":[", idx->delta_unknown);
    for (int i = 0; i < idx->count; i++) {
        const demo_snap_t *r = &idx->snaps[i];
        printf("%s{\"t\":%d,\"off\":%lld,\"len\":%d,\"delta\":%d}", i ? "," : "", r->t, r->off, r->len,
               r->delta);
    }
    printf("]}\n");
}

int main(int argc, char **argv) {
    int json        = 0;
    int argBase     = 1;
    long long limit = -1;

    for (; argBase < argc; argBase++) {
        if (strcmp(argv[argBase], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[argBase], "--limit") == 0 && argBase + 1 < argc) {
            limit = atoll(argv[++argBase]);
        } else {
            break;
        }
    }
    if (argc <= argBase) {
        fprintf(stderr, "usage: %s [--json] [--limit bytes] <demo.dm_91> [arm_seq]\n", argv[0]);
        return 2;
    }

    const char *path = argv[argBase];
    const int arm_seq = (argc > argBase + 1) ? atoi(argv[argBase + 1]) : -1;

    char err[512];
    demo_scan_t scan;
    if (demo_scan(path, limit, arm_seq, &scan, err, (int)sizeof(err)) != 0) {
        fprintf(stderr, "demo_scan failed: %s\n", err);
        return 1;
    }
    // demo_index has no limit, so the checks below don't apply. Compare this against a scan of a
    // copy truncated to the same length.
    if (limit >= 0) {
        print_json(path, &scan, NULL, arm_seq);
        return 0;
    }

    demo_index_result_t idx;
    if (demo_index(path, &idx, err, (int)sizeof(err)) != 0) {
        fprintf(stderr, "demo_index failed: %s\n", err);
        return 1;
    }

    int failures = 0;

    // (1) Both should describe the same file. demo_index walks with arm_seq = -1, so we leave out
    // the arm fields.
    if (idx.count != scan.snapshot_count) {
        fprintf(stderr, "FAIL: demo_index has %d row(s), demo_scan counted %d snapshot(s)\n", idx.count,
                scan.snapshot_count);
        failures++;
    }
    if (idx.scan.first_ms != scan.first_ms || idx.scan.last_ms != scan.last_ms ||
        idx.scan.gamestate_count != scan.gamestate_count ||
        idx.scan.message_count != scan.message_count || idx.scan.client_num != scan.client_num) {
        fprintf(stderr,
                "FAIL: demo_scan says [%d,%d] %d gs %d msgs client %d, demo_index says [%d,%d] %d gs "
                "%d msgs client %d\n",
                scan.first_ms, scan.last_ms, scan.gamestate_count, scan.message_count, scan.client_num,
                idx.scan.first_ms, idx.scan.last_ms, idx.scan.gamestate_count, idx.scan.message_count,
                idx.scan.client_num);
        failures++;
    }

    // (2) the index is a byte map of this exact file.
    const long long size = file_size(path);
    if (size < 0) {
        fprintf(stderr, "FAIL: cannot stat %s\n", path);
        failures++;
    } else {
        long long prevOff = -1;
        for (int i = 0; i < idx.count; i++) {
            const demo_snap_t *r = &idx.snaps[i];
            if (r->off < 0 || r->off + 8 + (long long)r->len > size) {
                fprintf(stderr, "FAIL: row %d points at [%lld,%lld) but the file is %lld bytes\n", i,
                        r->off, r->off + 8 + (long long)r->len, size);
                failures++;
                break;
            }
            if (r->off < prevOff) {
                fprintf(stderr, "FAIL: row %d offset %lld goes backwards (previous %lld)\n", i, r->off,
                        prevOff);
                failures++;
                break;
            }
            if (r->len <= 0) {
                fprintf(stderr, "FAIL: row %d has length %d\n", i, r->len);
                failures++;
                break;
            }
            prevOff = r->off;
        }
    }

    // (3) delta is always a real wire byte.
    if (idx.delta_unknown != 0) {
        fprintf(stderr, "FAIL: %d row(s) report delta = -1\n", idx.delta_unknown);
        failures++;
    }
    for (int i = 0; i < idx.count; i++) {
        if (idx.snaps[i].delta < 0 || idx.snaps[i].delta > 255) {
            fprintf(stderr, "FAIL: row %d has delta %d, which is not a wire byte\n", i, idx.snaps[i].delta);
            failures++;
            break;
        }
    }

    if (json) {
        print_json(path, &scan, &idx, arm_seq);
    } else {
        printf("scan  messages=%d snapshots(gs0)=%d gamestates=%d clock_resets=%d\n", scan.message_count,
               scan.snapshot_count, scan.gamestate_count, scan.clock_resets);
        printf("scan  first_ms=%d last_ms=%d span_ms=%d\n", scan.first_ms, scan.last_ms,
               scan.last_ms - scan.first_ms);
        printf("scan  arm_seq=%d -> arm_ms=%d (offset from first: %d ms), clock_resets_since_arm=%d\n",
               arm_seq, scan.arm_ms, (scan.arm_ms < 0) ? -1 : scan.arm_ms - scan.first_ms,
               scan.clock_resets_since_arm);
        printf("scan  arm epoch starts at seq=%d, %d ms\n", scan.arm_epoch_seq, scan.arm_epoch_firstms);
        printf("scan  live_ms=%d live_seq=%d (cs %d warmup->live at/after arm), "
               "clock_resets_since_live=%d\n",
               scan.live_ms, scan.live_seq, DEMO_CS_WARMUP_INDEX, scan.clock_resets_since_live);
        printf("scan  client_num=%d\n", scan.client_num);
        printf("index rows=%d delta_unknown=%d", idx.count, idx.delta_unknown);
        if (idx.count > 0) {
            int fullSnapshots = 0;
            for (int i = 0; i < idx.count; i++) {
                if (idx.snaps[i].delta == 0) {
                    fullSnapshots++;
                }
            }
            printf(" first_row={t=%d off=%lld len=%d delta=%d} full_snapshots=%d", idx.snaps[0].t,
                   idx.snaps[0].off, idx.snaps[0].len, idx.snaps[0].delta, fullSnapshots);
        }
        printf("\n");
        printf(failures ? "RESULT: %d integrity check(s) FAILED\n" : "RESULT: OK (%d failures)\n",
               failures);
    }

    demo_index_free(&idx);
    return failures ? 1 : 0;
}
