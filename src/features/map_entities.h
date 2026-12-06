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

// The map_entities event: plugins edit the map's entity list before the game spawns from it.

#ifndef MAP_ENTITIES_H
#define MAP_ENTITIES_H

// Call before G_InitGame with the syscall table's trap_GetEntityToken entry, or NULL when the
// table wasn't found. With a plugin hooked it reads every token the engine has, raises the
// event, and puts a function in the entry that serves the game the edited list.
void MapEntities_Begin(void** entry);

// Call after G_InitGame. Puts the engine's function back.
void MapEntities_End(void);

#endif /* MAP_ENTITIES_H */
