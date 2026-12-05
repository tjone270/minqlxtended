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

// Standalone harness for democut's writing side (demo_cut).
//
// Build from democut/, all on one line:
//     gcc -std=gnu11 -O2 -Wall -Wextra -o test_cut test_cut.c democut.c dc_parser.c
//         dc_msg_read.c dc_msg_write.c dc_fields.c dc_huffman.c
//
// Usage:
//     ./test_cut [--limit bytes] <in.dm_91> <out_folder> <start_ms> [end_ms] [start_seq]
//
// --limit reads only the first <bytes> of the input, the way a plugin cuts a capture that's still
// recording. start_seq is the lowest block sequence number the window may open on (default -1,
// none). end_ms defaults to INT32_MAX, since -1 is an error.
//
// The cut goes in out_folder as "<input stem>_CUT_<mmss>_<mmss>.dm_91", UDT's name for it.
//
// Afterwards we scan the output and check it has one gamestate, first_ms inside the window,
// last_ms no later than end_ms, and no clock reset the source didn't have. A time-only window
// over a raw capture with two clock epochs can carry the source's reset over, and that's fine.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "democut.h"

// The same as UDT's FormatTimeForFileName: minutes unpadded, seconds padded to two.
static void format_time(char *out, size_t out_len, int time_ms) {
    const char *sign = "";
    if (time_ms < 0) {
        time_ms = -time_ms;
        sign    = "-";
    }
    const int seconds = time_ms / 1000;
    snprintf(out, out_len, "%s%d%02d", sign, seconds / 60, seconds % 60);
}

static void file_stem(const char *path, char *out, size_t out_len) {
    const char *sep  = strrchr(path, '/');
    const char *leaf = sep ? sep + 1 : path;
    snprintf(out, out_len, "%s", leaf);
    char *dot = strrchr(out, '.');
    if (dot != NULL && dot != out) {
        *dot = '\0';
    }
}

int main(int argc, char **argv) {
    long long limit = -1;
    if (argc > 2 && strcmp(argv[1], "--limit") == 0) {
        limit = atoll(argv[2]);
        argv += 2;
        argc -= 2;
    }
    if (argc < 4 || argc > 6) {
        fprintf(stderr, "usage: %s [--limit bytes] <in.dm_91> <out_folder> <start_ms> [end_ms] [start_seq]\n",
                argv[0]);
        return 2;
    }

    const int start_ms = atoi(argv[3]);
    const int end_ms   = (argc >= 5) ? atoi(argv[4]) : 2147483647;
    // -1 by default, so we test the time-only selection unless you pin the opening edge.
    const int start_seq = (argc >= 6) ? atoi(argv[5]) : -1;

    char err[512];

    // Scan the source first, since some checks below compare against it. A window over a
    // backwards clock jump carries it into the output.
    demo_scan_t src;
    if (demo_scan(argv[1], limit, -1, &src, err, (int)sizeof(err)) != 0) {
        fprintf(stderr, "demo_scan of the input failed: %s\n", err);
        return 1;
    }

    char stem[512], start_text[32], end_text[32], cut[1024];
    file_stem(argv[1], stem, sizeof(stem));
    format_time(start_text, sizeof(start_text), start_ms);
    format_time(end_text, sizeof(end_text), end_ms);
    snprintf(cut, sizeof(cut), "%s/%s_CUT_%s_%s.dm_91", argv[2], stem, start_text, end_text);

    if (demo_cut(argv[1], limit, cut, start_ms, end_ms, start_seq, err, (int)sizeof(err)) != 0) {
        fprintf(stderr, "demo_cut failed: %s\n", err);
        return 1;
    }

    demo_scan_t scan;
    if (demo_scan(cut, -1, -1, &scan, err, (int)sizeof(err)) != 0) {
        fprintf(stderr, "demo_cut produced %s but it does not scan: %s\n", cut, err);
        return 1;
    }

    printf("demo_cut OK: %s\n", cut);
    printf("  source    [%d,%d] %d snapshot(s), %d gamestate(s), %d clock reset(s)\n", src.first_ms,
           src.last_ms, src.snapshot_count, src.gamestate_count, src.clock_resets);
    printf("  requested [%d,%d]\n", start_ms, end_ms);
    printf("  shipped   [%d,%d] %d snapshot(s), %d message(s), %d gamestate(s), %d clock reset(s), "
           "client_num %d\n",
           scan.first_ms, scan.last_ms, scan.snapshot_count, scan.message_count, scan.gamestate_count,
           scan.clock_resets, scan.client_num);

    int failures = 0;
    if (scan.gamestate_count != 1) {
        fprintf(stderr, "FAIL: a cut output must contain exactly 1 gamestate, got %d\n",
                scan.gamestate_count);
        failures++;
    }
    if (scan.first_ms < start_ms || scan.first_ms > end_ms) {
        fprintf(stderr, "FAIL: first shipped snapshot %d is outside the requested [%d,%d]\n",
                scan.first_ms, start_ms, end_ms);
        failures++;
    }
    if (scan.last_ms > end_ms) {
        fprintf(stderr, "FAIL: last shipped snapshot %d is past the requested end %d\n", scan.last_ms,
                end_ms);
        failures++;
    }
    if (scan.clock_resets != 0) {
        if (src.clock_resets == 0) {
            fprintf(stderr, "FAIL: the cut output has %d backwards clock jump(s) but its source had none\n",
                    scan.clock_resets);
            failures++;
        } else {
            printf("  note: %d backwards clock jump(s) carried over from the source (which has %d) - "
                   "the requested window spans a server-clock reset\n",
                   scan.clock_resets, src.clock_resets);
        }
    }
    return failures ? 1 : 0;
}
