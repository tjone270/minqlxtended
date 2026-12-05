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

#ifndef AIM_WATCH_H
#define AIM_WATCH_H

#include "engine/game.h"

/*
 * Three measures for every hitscan shot, kept per player and weapon and split by hit and miss.
 * They are the ones tools/ucmd_aim.py works out from a .ucmd_91 with results, kept live so
 * nobody has to be recorded first:
 *
 *   offset  the angle between the crosshair and the nearest target's centre as the shot's
 *           first trace ran. Targets are the players the game moved back for the shot. When it
 *           moved nobody, they are every other player where they stood, which the tool has no
 *           figure for.
 *   turn    how far the view turned over the 100 ms before the shot's command.
 *   step    the fastest single command in that time, in degrees a second.
 *
 * Nothing here is judged and there is no limit. A good player lands flick shots and tracks
 * closely. The numbers are for a person to read next to a recording.
 *
 * qlx_aimStats 0 turns it off. Game thread only.
 */

#define AIM_WEAPONS 6
#define AIM_STEP_BUCKETS 8

// Upper edge of each step bucket in degrees a second. The last bucket has no upper edge.
extern const int aim_step_edges[AIM_STEP_BUCKETS - 1];
extern const int aim_weapons[AIM_WEAPONS];

typedef struct {
    unsigned shots;
    unsigned offset_shots; // shots that had a target to measure against
    double offset_sum;     // degrees, over offset_shots
    double turn_sum;       // degrees, over shots
    double step_max;       // degrees a second
    unsigned steps[AIM_STEP_BUCKETS];
} aim_row_t;

typedef struct {
    aim_row_t rows[AIM_WEAPONS][2]; // [weapon][0 miss, 1 hit]
} aim_stats_t;

void AimWatch_Init(void);

// After a client's command has run, and once a frame for the bots. Notes where it looks.
void AimWatch_AfterThink(int client_num);
void AimWatch_Frame(void);

// Around FireWeapon, and from the trace, link and damage hooks while it runs.
void AimWatch_ShotBegin(const gentity_t* ent);
void AimWatch_ShotEnd(void);
void AimWatch_Trace(const trace_t* tr, const float* start);
void AimWatch_Link(const gentity_t* ent);
void AimWatch_Damage(int entering);

// 0 when the slot is out of range.
int AimWatch_Stats(int client_num, aim_stats_t* out);

void AimWatch_ClientGone(int client_num);
void AimWatch_Report(void); // part of "qlx_input"
void AimWatch_Reset(void);  // "qlx_input reset"

#endif /* AIM_WATCH_H */
