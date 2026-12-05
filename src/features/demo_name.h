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

#ifndef DEMO_NAME_H
#define DEMO_NAME_H

#include <stddef.h>

// Copies the parts of src that can go in a demo filename into dst, at most n bytes and always
// NUL-terminated. Colour codes are stripped and a space becomes '_'. We keep ASCII letters,
// digits, '-', '_' and whole UTF-8 characters, and drop punctuation, '/', '.', controls, bidi
// and invisible characters and malformed UTF-8. An empty result becomes "x".
void Demo_SanitiseName(char *dst, size_t n, const char *src);

#endif /* DEMO_NAME_H */
