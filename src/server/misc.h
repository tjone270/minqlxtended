/*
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

#ifndef MISC_H
#define MISC_H

#include <string.h>

#include "engine/shared.h"

// Matches a server command's first word.
static inline qboolean cmd_word_is(const char* cmd, const char* word) {
    size_t n = strlen(word);
    if (strncmp(cmd, word, n)) {
        return qfalse;
    }
    char c = cmd[n];
    return (c == '\0' || c == ' ' || c == '\n') ? qtrue : qfalse;
}

// Reads an integer cvar, substituting a default if it is not registered yet.
static inline int cvar_clamped(cvar_t* cvar, int fallback, int lo, int hi) {
    int v = cvar ? cvar->integer : fallback;
    if (v < lo) {
        return lo;
    }
    return (v > hi) ? hi : v;
}

#endif /* MISC_H */
