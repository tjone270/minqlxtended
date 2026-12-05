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

// Standalone test for Demo_SanitiseName, the player-name part of a demo filename. It has its
// own main(), so like src/democut's harnesses it stays out of the Makefile. Build and run it
// from the repository root; it exits non-zero on a failure.
//     gcc -std=gnu11 -O2 -Wall -Wextra -Isrc -o test_demo_name src/features/test_demo_name.c src/features/demo_name.c
//     ./test_demo_name

#include <stdio.h>
#include <string.h>

#include "features/demo_name.h"

typedef struct {
    const char *what;
    const char *in;
    size_t n;
    const char *want;
} case_t;

static const case_t cases[] = {
    {"plain ascii", "Vasya", 64, "Vasya"},
    {"colour codes stripped, space to underscore", "^1Red^7 Name", 64, "Red_Name"},
    {"ascii punctuation dropped", "a.b/c\\d:e*f?g\"h<i>j|k", 64, "abcdefghijk"},
    {"path traversal dropped", "../etc", 64, "etc"},
    {"empty name", "", 64, "x"},
    {"nothing usable", "!!!", 64, "x"},
    // "Петров" in UTF-8: every Cyrillic letter is a two-byte sequence.
    {"cyrillic kept", "\xD0\x9F\xD0\xB5\xD1\x82\xD1\x80\xD0\xBE\xD0\xB2", 64,
     "\xD0\x9F\xD0\xB5\xD1\x82\xD1\x80\xD0\xBE\xD0\xB2"},
    {"mixed latin and cyrillic", "Vasya_\xD0\x9F\xD0\xB5\xD1\x82\xD1\x80\xD0\xBE\xD0\xB2", 64,
     "Vasya_\xD0\x9F\xD0\xB5\xD1\x82\xD1\x80\xD0\xBE\xD0\xB2"},
    {"colour code before cyrillic", "^3\xD0\x9F\xD0\xB5", 64, "\xD0\x9F\xD0\xB5"},
    // U+4E2D (three bytes) and U+1F600 (four bytes).
    {"three-byte sequence kept", "\xE4\xB8\xAD", 64, "\xE4\xB8\xAD"},
    {"four-byte sequence kept", "\xF0\x9F\x98\x80", 64, "\xF0\x9F\x98\x80"},
    {"stray continuation byte dropped", "\x80" "abc", 64, "abc"},
    {"truncated sequence at the end dropped", "ab\xD0", 64, "ab"},
    {"truncated sequence in the middle dropped", "ab\xD0" "cd", 64, "abcd"},
    {"overlong form dropped", "\xC0\xAF", 64, "x"},
    {"surrogate dropped", "\xED\xA0\x80", 64, "x"},
    {"above U+10FFFF dropped", "\xF4\x90\x80\x80", 64, "x"},
    {"C1 controls dropped", "a\xC2\x80" "b\xC2\x9B" "c\xC2\x9F" "d", 64, "abcd"},
    {"U+00A0 kept after the C1 range", "\xC2\xA0", 64, "\xC2\xA0"},
    {"right-to-left override dropped", "abc\xE2\x80\xAE" "fed", 64, "abcfed"},
    {"bidi isolates dropped", "\xE2\x81\xA6" "a\xE2\x81\xA9", 64, "a"},
    {"arabic letter mark dropped", "a\xD8\x9C" "b", 64, "ab"},
    {"zero-width space and joiner dropped", "a\xE2\x80\x8B" "b\xE2\x80\x8D" "c", 64, "abc"},
    {"line separator dropped", "a\xE2\x80\xA8" "b", 64, "ab"},
    {"word joiner dropped", "a\xE2\x81\xA0" "b", 64, "ab"},
    {"byte order mark dropped", "\xEF\xBB\xBF" "abc", 64, "abc"},
    {"only invisible characters", "\xE2\x80\x8B\xEF\xBB\xBF", 64, "x"},
    {"en dash kept next to the dropped range", "a\xE2\x80\x93" "b", 64, "a\xE2\x80\x93" "b"},
    // A buffer of 4 holds one two-byte character plus NUL; the second must not be cut in half.
    {"never a cut sequence at the buffer end", "\xD0\x9F\xD0\xB5", 4, "\xD0\x9F"},
    {"ascii fills the buffer exactly", "abcdef", 4, "abc"},
    {"null source", NULL, 64, "x"},
};

int main(void) {
    int failed = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char out[64];
        memset(out, 0x7f, sizeof(out));
        Demo_SanitiseName(out, cases[i].n, cases[i].in);
        if (strcmp(out, cases[i].want) != 0) {
            printf("FAIL %s: got \"%s\" want \"%s\"\n", cases[i].what, out, cases[i].want);
            failed++;
        }
    }
    printf("%s: %zu cases, %d failed\n", failed ? "FAIL" : "OK", sizeof(cases) / sizeof(cases[0]), failed);
    return failed ? 1 : 0;
}
