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

// Python functions as an entity's think, reached, blocked, touch, use, pain and die.

#ifndef SCRIPTED_H
#define SCRIPTED_H

// Python.h's own name for it, so a file that can't include Python.h first can include this.
typedef struct _object PyObject;

// Stores `fn` for the entity's field `name` and returns the C function to put in the field.
// NULL when that field can't take a Python function. Needs the GIL.
void* Scripted_Assign(int entity, const char* name, PyObject* fn);

// The Python function behind the field, borrowed, or NULL when `current` isn't ours.
PyObject* Scripted_Lookup(int entity, const char* name, void* current);

// The field is being given an address or cleared. Needs the GIL.
void Scripted_Forget(int entity, const char* name);

// Drops functions whose entity was freed or had the field overwritten. Once a frame; it does
// its walk once a second and only while something is stored.
void Scripted_Frame(void);

// Drops everything. The game module is unloading.
void Scripted_Clear(void);

#endif /* SCRIPTED_H */
