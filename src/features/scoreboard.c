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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scoreboard.h"
#include "server/dllmain.h"
#include "server/hooks.h"
#include "server/misc.h"

/* See scoreboard.h for what this works around. */

#define SCOREBOARD_MAX_CLIENTS 64 // level->sortedClients is a fixed 64 entries

// SV_SendServerCommand throws away anything this long or longer, without printing anything.
#define SB_ENGINE_LIMIT 1023

// ps.persistant[8..13]: gametype-specific scoreboard columns (captures, defends, ...).
// Taken as a range since the meaning varies but all of them are blankable.
#define SB_PERS_FIRST 8
#define SB_PERS_COUNT 6

// A row we can't read, so we guess how wide it is.
#define SB_OPAQUE_COST 64

// SV_AddServerCommand drops a client 65 commands behind. We stop a little short of that.
#define SB_RING_ROOM 60

enum {
    SB_BUILDER_TDM = 0, // TeamDeathmatchScoreboardMessage, "scores_tdm"
    SB_BUILDER_CA,      // ClanArenaScoreboardMessage,      "scores_ca"
    SB_BUILDER_CTF,     // CaptureTheFlagScoreboardMessage, "scores_ctf"
    SB_BUILDER_FT,      // FreezeTagScoreboardMessage,      "scores_ft"
    SB_BUILDER_SMALL,   // SmallScoreboardMessage,          "smscores"
    SB_BUILDER_FFA,     // FreeForAllScoreboardMessage,     "scores_ffa"
    SB_BUILDER_RR,      // RedRoverScoreboardMessage,       "scores_rr"
    SB_BUILDER_DEFAULT, // DefaultScoreboardMessage,        "scores"
    SB_BUILDER_COUNT,
    SB_BUILDER_NONE = -1
};

static const char* const sb_builder_name[SB_BUILDER_COUNT] = {"scores_tdm", "scores_ca", "scores_ctf", "scores_ft",
                                                              "smscores", "scores_ffa", "scores_rr", "scores"};

// How many fields each builder prints before the rows. The row count is always third from last.
static const int sb_header_fields[SB_BUILDER_COUNT] = {31, 3, 37, 31, 3, 3, 3, 3};

// How many fields each builder prints per row. The client number is always the first.
static const int sb_row_fields[SB_BUILDER_COUNT] = {15, 16, 17, 17, 8, 18, 19, 18};

// Used when a header could not be measured: every field at seven digits and a sign.
static const int sb_header_seed[SB_BUILDER_COUNT] = {289, 36, 343, 288, 35, 37, 36, 33};

enum {
    SB_TIER_FULL  = 0,
    SB_TIER_LIGHT = 1,
    SB_TIER_DROP  = 2
};
enum {
    SB_KIND_TEAM = 0,
    SB_KIND_SPEC,
    SB_KIND_OPAQUE
};

typedef struct {
    int client; // index into level->clients
    int enterTime;
    int accuracy_shots;
    int numKills;
    int numDeaths;
    int numTeamKills;
    int numTeamKilled;
    int totalDamageDealt;
    int persistant[SB_PERS_COUNT];
} sb_saved_client_t;

typedef struct {
    int client;
    int cost[2]; // SB_TIER_FULL, SB_TIER_LIGHT
    short rank;  // 1-based within its team; 0 for anything not ranked
    unsigned char team;
    unsigned char kind;
    unsigned char tier;
} sb_entry_t;

static struct {
    qboolean sorted_changed;
    int saved_sorted[SCOREBOARD_MAX_CLIENTS];
    int saved_numConnected;
    int trimmed[SCOREBOARD_MAX_CLIENTS]; // what we left in level->sortedClients
    sb_saved_client_t light[SCOREBOARD_MAX_CLIENTS];
    int num_light;

    qboolean measuring; // the throwaway build is running; nothing it sends may leave
    // Scoreboard_BuildFor is running: what it sends goes here rather than to the client.
    void (*take)(const char* cmd);
    int measured_len;
    int measured_builder;

    qboolean planned; // we worked out the widths, so we can check what came back
    int builder;
    int kept;
    int pinned; // whoever asked; their row is never cut

    int header[SB_BUILDER_COUNT]; // the last header worked out for each builder
} sb;

// Scoreboards held back at intermission, and when each client last got one.
static qboolean sb_pending[SCOREBOARD_MAX_CLIENTS];
static int sb_last_sent[SCOREBOARD_MAX_CLIENTS];
static qboolean sb_any_pending;

static cvar_t* qlx_scoreboardTrim;
static cvar_t* qlx_scoreboardFullPerTeam;
static cvar_t* qlx_scoreboardLightPerTeam;
static cvar_t* qlx_scoreboardMinPerTeam;
static cvar_t* qlx_scoreboardBudget;
static cvar_t* qlx_scoreboardResendMs;
static cvar_t* sb_gametype;
static cvar_t* sb_startingWeapons;
static cvar_t* sb_forceSmall;

static struct {
    unsigned built;     // scoreboards the game module handed us
    unsigned trimmed;   // scoreboards we altered
    unsigned lightened; // entries whose stats we zeroed
    unsigned omitted;   // entries we dropped
    unsigned fallback;  // times the stub came back when we had planned for something else
    unsigned oversize;  // scoreboards too long for the engine to send
    unsigned repaired;  // of those, the ones we cut rows from so they could go
    unsigned deferred;  // intermission scoreboards held back a few frames
    unsigned drift;     // rows that came back did not match the rows we asked for
    int worst_team;     // largest single-team headcount seen
    int last_len;       // bytes in the last scoreboard command
    int last_rows;      // rows we planned for it
    int last_builder;
} sb_stats;

void Scoreboard_Init(void) {
    if (!Cvar_Get) {
        return;
    }
    qlx_scoreboardTrim         = Cvar_Get("qlx_scoreboardTrim", "1", CVAR_ARCHIVE);
    qlx_scoreboardFullPerTeam  = Cvar_Get("qlx_scoreboardFullPerTeam", "8", CVAR_ARCHIVE);
    qlx_scoreboardLightPerTeam = Cvar_Get("qlx_scoreboardLightPerTeam", "12", CVAR_ARCHIVE);
    qlx_scoreboardMinPerTeam   = Cvar_Get("qlx_scoreboardMinPerTeam", "3", CVAR_ARCHIVE);
    qlx_scoreboardBudget       = Cvar_Get("qlx_scoreboardBudget", "1022", CVAR_ARCHIVE);
    qlx_scoreboardResendMs     = Cvar_Get("qlx_scoreboardResendMs", "500", CVAR_ARCHIVE);
}

// Ranks up to here keep every stat the builder would normally emit.
static int full_per_team(void) { return cvar_clamped(qlx_scoreboardFullPerTeam, 8, 0, SCOREBOARD_MAX_CLIENTS); }

// Ranks past full_per_team() up to here keep their row, with the stats blanked. Set below the
// full cutoff it would blank no one and drop everyone, so we raise it.
static int light_per_team(void) {
    int full  = full_per_team();
    int light = cvar_clamped(qlx_scoreboardLightPerTeam, 12, 0, SCOREBOARD_MAX_CLIENTS);
    return (light < full) ? full : light;
}

// How far down we are willing to cut a team when nothing else has worked.
static int min_per_team(void) {
    int light = light_per_team();
    int min   = cvar_clamped(qlx_scoreboardMinPerTeam, 3, 1, SCOREBOARD_MAX_CLIENTS);
    return (min > light) ? light : min;
}

// How many bytes the whole command can be. Go over what the engine allows and it is thrown away.
static int budget_bytes(void) { return cvar_clamped(qlx_scoreboardBudget, 1022, 256, SB_ENGINE_LIMIT - 1); }

// The shortest gap between two intermission scoreboards for one client. 0 turns the wait off.
static int resend_ms(void) { return cvar_clamped(qlx_scoreboardResendMs, 500, 0, 10000); }

static cvar_t* find_cvar(cvar_t** cache, const char* name) {
    if (!*cache && Cvar_FindVar) {
        *cache = Cvar_FindVar(name);
    }
    return *cache;
}

// Which builder SelectScoreboardMessage will use. Duel and Race are left alone: neither gets
// long enough to matter, and Duel's builder archives rows as it goes.
static int builder_for_gametype(void) {
    if (!find_cvar(&sb_gametype, "g_gametype")) {
        return SB_BUILDER_NONE;
    }
    if (find_cvar(&sb_forceSmall, "g_forceSmallScoreboardMessage") && sb_forceSmall->integer) {
        return SB_BUILDER_SMALL;
    }

    switch (sb_gametype->integer) {
    case 0: // Free For All
        return SB_BUILDER_FFA;
    case 1: // Duel
    case 2: // Race
        return SB_BUILDER_NONE;
    case 3: // Team Deathmatch
        return SB_BUILDER_TDM;
    case 4: // Clan Arena
        return SB_BUILDER_CA;
    case 5:  // Capture the Flag
    case 6:  // One Flag CTF
    case 8:  // Harvester
    case 10: // Domination
    case 11: // Attack & Defend
        return SB_BUILDER_CTF;
    case 9: // Freeze Tag
        return SB_BUILDER_FT;
    case 12: // Red Rover
        return SB_BUILDER_RR;
    default:
        return SB_BUILDER_DEFAULT;
    }
}

static qboolean is_team_builder(int builder) {
    return (builder == SB_BUILDER_TDM || builder == SB_BUILDER_CA || builder == SB_BUILDER_CTF ||
            builder == SB_BUILDER_FT)
               ? qtrue
               : qfalse;
}

// At intermission SelectScoreboardMessage follows the scoreboard with one ctfstats, tdmstats or
// castats per row. Gametypes 3 to 11 do, except 7.
static qboolean sends_stats(void) {
    if (!find_cvar(&sb_gametype, "g_gametype")) {
        return qfalse;
    }
    int g = sb_gametype->integer;
    return (g >= 3 && g <= 11 && g != 7) ? qtrue : qfalse;
}

static qboolean enabled(void) {
    return (qlx_scoreboardTrim && qlx_scoreboardTrim->integer && level && level->clients) ? qtrue : qfalse;
}

// Width of one %i, sign included.
static int dec_len(int v) {
    unsigned u;
    int n;

    if (v < 0) {
        n = 2;
        u = (unsigned)(-(long)v);
    } else {
        n = 1;
        u = (unsigned)v;
    }
    while (u >= 10) {
        u /= 10;
        n++;
    }
    return n;
}

// Every field is printed as " %i", so one byte of separator plus the digits.
#define SB_FIELD(v) (cost += 1 + dec_len((v)))

// The same as STAT_GetBestWeapon: most damage dealt, ties go to the lower index, otherwise the
// highest weapon in g_startingWeapons.
static int sb_best_weapon(const gclient_t* client) {
    int starting = find_cvar(&sb_startingWeapons, "g_startingWeapons") ? sb_startingWeapons->integer : 0;
    int fallback = 1;
    int best     = 0;
    int most     = 0;

    for (int w = 2; w < 15; w++) {
        if (starting & (1 << (w - 1))) {
            fallback = w;
        }
    }
    for (int w = 1; w < 15; w++) {
        int damage = client->expandedStats.damageDealt[w];
        if (most < damage) {
            most = damage;
            best = w;
        }
    }
    return best ? best : fallback;
}

static int pers_at(const gclient_t* client, int slot, qboolean light) {
    if (light && slot >= SB_PERS_FIRST && slot < SB_PERS_FIRST + SB_PERS_COUNT) {
        return 0;
    }
    return client->ps.persistant[slot];
}

// Exactly how wide the row the builder prints will be. If this ever gets out of step with
// qagame, the row-count mismatch counter picks it up. alone says the row is the only one built.
static int entry_cost(int client_num, int builder, qboolean light, qboolean alone) {
    const gclient_t* c = &level->clients[client_num];
    int cost           = 0;

    int ping    = (c->pers.connected == CON_CONNECTING) ? -1 : (c->ps.ping < 1000 ? c->ps.ping : 999);
    int minutes = light ? 0 : (level->time - c->pers.enterTime) / 60000;
    int shots   = light ? 0 : c->accuracy_shots;
    int alive   = (c->ps.pm_type == 0);
    int kills   = light ? 0 : c->expandedStats.numKills;
    int deaths  = light ? 0 : c->expandedStats.numDeaths;
    int tkills  = light ? 0 : c->expandedStats.numTeamKills;
    int tkilled = light ? 0 : c->expandedStats.numTeamKilled;
    int damage  = light ? 0 : c->expandedStats.totalDamageDealt;
    int ready   = c->ps.persistant[2] == 0 ? (c->ps.persistant[7] == 0) : 0;
    int acc     = shots ? (c->accuracy_hits * 100) / shots : 0;

    if (builder == SB_BUILDER_SMALL) {
        SB_FIELD(client_num);
        SB_FIELD(c->ps.persistant[0]);
        SB_FIELD(ping);
        SB_FIELD(minutes);
        SB_FIELD(pers_at(c, 13, light));
        SB_FIELD(alive);
        SB_FIELD(kills);
        SB_FIELD(deaths);
        return cost;
    }

    // Comes from shotsFired/shotsHit, which lighten() leaves alone.
    int best     = sb_best_weapon(c);
    int fired    = c->expandedStats.shotsFired[best];
    int best_acc = fired > 0 ? (int)(((double)c->expandedStats.shotsHit[best] * 100.0) / (double)fired) : 0;

    if (builder == SB_BUILDER_FFA) {
        SB_FIELD(client_num);
        SB_FIELD(c->ps.persistant[0]);
        SB_FIELD(ping);
        SB_FIELD(minutes);
        SB_FIELD(acc);
        SB_FIELD(pers_at(c, 8, light));
        SB_FIELD(pers_at(c, 9, light));
        SB_FIELD(pers_at(c, 12, light));
        SB_FIELD(pers_at(c, 10, light));
        SB_FIELD(pers_at(c, 11, light));
        SB_FIELD(ready);
        SB_FIELD(pers_at(c, 13, light));
        SB_FIELD(alive);
        SB_FIELD(kills);
        SB_FIELD(deaths);
        SB_FIELD(best);
        SB_FIELD(best_acc);
        SB_FIELD(damage);
        return cost;
    }

    if (builder == SB_BUILDER_DEFAULT) {
        SB_FIELD(client_num);
        SB_FIELD(c->ps.persistant[0]);
        SB_FIELD(ping);
        SB_FIELD(minutes);
        SB_FIELD(0);
        SB_FIELD(0);
        SB_FIELD(acc);
        SB_FIELD(pers_at(c, 8, light));
        SB_FIELD(pers_at(c, 9, light));
        SB_FIELD(pers_at(c, 12, light));
        SB_FIELD(pers_at(c, 10, light));
        SB_FIELD(pers_at(c, 11, light));
        SB_FIELD(ready);
        SB_FIELD(pers_at(c, 13, light));
        SB_FIELD(alive);
        SB_FIELD(kills);
        SB_FIELD(deaths);
        SB_FIELD(best);
        return cost;
    }

    if (builder == SB_BUILDER_RR) {
        SB_FIELD(client_num);
        SB_FIELD(c->ps.persistant[0]);
        SB_FIELD(c->ps.localPersistant[0]);
        SB_FIELD(ping);
        SB_FIELD(minutes);
        SB_FIELD(kills);
        SB_FIELD(deaths);
        SB_FIELD(acc);
        SB_FIELD(best);
        // The builder never clears this between rows, so a player who has not fired prints the
        // figure from the row above. Three digits is the widest it gets.
        if (fired > 0 || alone) {
            SB_FIELD(best_acc);
        } else {
            cost += 1 + 3;
        }
        SB_FIELD(damage);
        SB_FIELD(pers_at(c, 8, light));
        SB_FIELD(pers_at(c, 9, light));
        SB_FIELD(pers_at(c, 12, light));
        SB_FIELD(pers_at(c, 10, light));
        SB_FIELD(pers_at(c, 11, light));
        SB_FIELD(ready);
        SB_FIELD(pers_at(c, 13, light));
        SB_FIELD(alive);
        return cost;
    }

    // The nine fields every team builder starts with.
    SB_FIELD(client_num);
    SB_FIELD(c->sess.sessionTeam);
    SB_FIELD(c->ps.persistant[0]);
    SB_FIELD(ping);
    SB_FIELD(minutes);
    SB_FIELD(kills);
    SB_FIELD(deaths);
    SB_FIELD(acc);
    SB_FIELD(best);

    switch (builder) {
    case SB_BUILDER_TDM:
        SB_FIELD(pers_at(c, 8, light));
        SB_FIELD(pers_at(c, 9, light));
        SB_FIELD(pers_at(c, 12, light));
        SB_FIELD(tkills);
        SB_FIELD(tkilled);
        SB_FIELD(damage);
        break;

    case SB_BUILDER_CA:
        SB_FIELD(best_acc);
        SB_FIELD(damage);
        SB_FIELD(pers_at(c, 8, light));
        SB_FIELD(pers_at(c, 9, light));
        SB_FIELD(pers_at(c, 12, light));
        SB_FIELD(ready);
        SB_FIELD(alive);
        break;

    case SB_BUILDER_CTF:
        SB_FIELD(pers_at(c, 8, light));
        SB_FIELD(pers_at(c, 9, light));
        SB_FIELD(pers_at(c, 12, light));
        SB_FIELD(pers_at(c, 10, light));
        SB_FIELD(pers_at(c, 11, light));
        SB_FIELD(pers_at(c, 13, light));
        SB_FIELD(ready);
        SB_FIELD(alive);
        break;

    case SB_BUILDER_FT:
        SB_FIELD(pers_at(c, 8, light));
        SB_FIELD(pers_at(c, 9, light));
        SB_FIELD(pers_at(c, 12, light));
        SB_FIELD(pers_at(c, 11, light));
        SB_FIELD(tkills);
        SB_FIELD(tkilled);
        SB_FIELD(damage);
        SB_FIELD(alive);
        break;

    default:
        break;
    }
    return cost;
}

#undef SB_FIELD

// Blanks the columns a light entry drops, remembering what was there. Score, ping, team, alive
// and ready are left alone so the row still sorts, and shotsFired/shotsHit with them: the
// per-weapon accuracy reads those through STAT_GetBestWeapon.
static void lighten(int client_num) {
    gclient_t* client    = &level->clients[client_num];
    sb_saved_client_t* s = &sb.light[sb.num_light++];

    s->client           = client_num;
    s->enterTime        = client->pers.enterTime;
    s->accuracy_shots   = client->accuracy_shots;
    s->numKills         = client->expandedStats.numKills;
    s->numDeaths        = client->expandedStats.numDeaths;
    s->numTeamKills     = client->expandedStats.numTeamKills;
    s->numTeamKilled    = client->expandedStats.numTeamKilled;
    s->totalDamageDealt = client->expandedStats.totalDamageDealt;
    for (int i = 0; i < SB_PERS_COUNT; i++) {
        s->persistant[i] = client->ps.persistant[SB_PERS_FIRST + i];
    }

    client->pers.enterTime                 = level->time; // (level->time - enterTime) / 60000 == 0
    client->accuracy_shots                 = 0;           // the builders guard the divide and emit 0
    client->expandedStats.numKills         = 0;
    client->expandedStats.numDeaths        = 0;
    client->expandedStats.numTeamKills     = 0;
    client->expandedStats.numTeamKilled    = 0;
    client->expandedStats.totalDamageDealt = 0;
    for (int i = 0; i < SB_PERS_COUNT; i++) {
        client->ps.persistant[SB_PERS_FIRST + i] = 0;
    }

    sb_stats.lightened++;
}

// Puts the blanked stats back. Done as soon as the scoreboard is built: the statistics messages
// and any plugin watching the command read the same fields.
static void put_back_stats(void) {
    for (int i = 0; i < sb.num_light; i++) {
        const sb_saved_client_t* s = &sb.light[i];
        gclient_t* client          = &level->clients[s->client];

        client->pers.enterTime                 = s->enterTime;
        client->accuracy_shots                 = s->accuracy_shots;
        client->expandedStats.numKills         = s->numKills;
        client->expandedStats.numDeaths        = s->numDeaths;
        client->expandedStats.numTeamKills     = s->numTeamKills;
        client->expandedStats.numTeamKilled    = s->numTeamKilled;
        client->expandedStats.totalDamageDealt = s->totalDamageDealt;
        for (int j = 0; j < SB_PERS_COUNT; j++) {
            client->ps.persistant[SB_PERS_FIRST + j] = s->persistant[j];
        }
    }
    sb.num_light = 0;
}

// Puts the full client list back. Left until SelectScoreboardMessage has returned: the
// statistics messages number their rows by this list, and the client files them by that number
// against the rows we sent.
static void put_back_list(void) {
    if (!sb.sorted_changed) {
        return;
    }
    sb.sorted_changed = qfalse;

    // CalculateRanks ran while the list was cut down, so what the level has now is newer than
    // our copy.
    if (level->numConnectedClients != sb.kept ||
        memcmp(level->sortedClients, sb.trimmed, sizeof(int) * (size_t)sb.kept)) {
        return;
    }
    memcpy(level->sortedClients, sb.saved_sorted, sizeof(int) * (size_t)sb.saved_numConnected);
    level->numConnectedClients = sb.saved_numConnected;
}

static void unwind(void) {
    put_back_stats();
    put_back_list();
    sb.planned = qfalse;
}

static int cost_of(const sb_entry_t* e, int tier) { return (tier == SB_TIER_DROP) ? 0 : e->cost[tier]; }

static void demote(sb_entry_t* e, int tier, int* total) {
    *total -= cost_of(e, e->tier) - cost_of(e, tier);
    e->tier = (unsigned char)tier;
}

// Lowest rank first, taking turns between the teams so one side doesn't lose more than the other.
static void shed_team(sb_entry_t* entries, int n, int* total, int budget, int floor_rank, int pinned, int tier) {
    int highest = 0;

    for (int i = 0; i < n; i++) {
        if (entries[i].kind == SB_KIND_TEAM && entries[i].rank > highest) {
            highest = entries[i].rank;
        }
    }

    for (int rank = highest; rank > floor_rank && *total > budget; rank--) {
        for (int team = 0; team < TEAM_NUM_TEAMS && *total > budget; team++) {
            for (int i = 0; i < n; i++) {
                sb_entry_t* e = &entries[i];
                if (e->kind != SB_KIND_TEAM || e->rank != rank || e->team != team) {
                    continue;
                }
                if (e->client != pinned && e->tier < tier) {
                    demote(e, tier, total);
                }
                break;
            }
        }
    }
}

// Spectators sort to the end, so working backwards takes the least interesting ones first.
static void shed_spectators(sb_entry_t* entries, int n, int* total, int budget, int pinned, int tier) {
    for (int i = n - 1; i >= 0 && *total > budget; i--) {
        sb_entry_t* e = &entries[i];
        if (e->kind == SB_KIND_SPEC && e->client != pinned && e->tier < tier) {
            demote(e, tier, total);
        }
    }
}

/*
 * Work out how wide every row is, cut rows back until the command fits, then rewrite the list
 * the builder is about to walk. header leaves out the row count's digits. With may_drop off
 * nothing is touched unless blanking alone makes it fit, and the return says whether it did.
 */
static qboolean plan(int builder, int header, qboolean may_blank, qboolean may_drop) {
    sb_entry_t entries[SCOREBOARD_MAX_CLIENTS];
    // The stub prints minutes, kills and deaths too, so anything we blank shows up there.
    if (builder == SB_BUILDER_SMALL) {
        may_blank = qfalse;
    }

    int rank[TEAM_NUM_TEAMS] = {0};
    int n                    = 0;
    int pinned               = sb.pinned;

    int connected = level->numConnectedClients;
    if (connected <= 0 || connected > SCOREBOARD_MAX_CLIENTS) {
        return qfalse;
    }

    memcpy(sb.saved_sorted, level->sortedClients, sizeof(sb.saved_sorted));
    sb.saved_numConnected = connected;
    sb.header[builder]    = header + dec_len(connected);

    int total = sb.header[builder];
    for (int i = 0; i < connected; i++) {
        sb_entry_t* e = &entries[n++];

        // Bounded by maxclients, which is narrower than the array, and reached through by
        // lighten() and entry_cost(). game_events.c clamps the same way.
        int client_num = sb.saved_sorted[i];
        e->client      = client_num;
        e->tier        = SB_TIER_FULL;
        e->rank        = 0;
        e->team        = TEAM_FREE;

        if (client_num < 0 || client_num >= level->maxclients || client_num >= SCOREBOARD_MAX_CLIENTS) {
            e->kind    = SB_KIND_OPAQUE; // we don't know what this is, so pass it straight through
            e->cost[0] = SB_OPAQUE_COST;
            e->cost[1] = SB_OPAQUE_COST;
            total += SB_OPAQUE_COST;
            continue;
        }

        e->cost[SB_TIER_FULL]  = entry_cost(client_num, builder, qfalse, qfalse);
        e->cost[SB_TIER_LIGHT] = entry_cost(client_num, builder, qtrue, qfalse);
        total += e->cost[SB_TIER_FULL];

        team_t team = level->clients[client_num].sess.sessionTeam;
        if (team < TEAM_FREE || team >= TEAM_NUM_TEAMS || team == TEAM_SPECTATOR) {
            e->kind = SB_KIND_SPEC; // spectators are never ranked
            continue;
        }

        e->kind = SB_KIND_TEAM;
        e->team = (unsigned char)team;
        e->rank = (short)++rank[team];
        if (e->rank > sb_stats.worst_team) {
            sb_stats.worst_team = e->rank;
        }
    }

    int budget = budget_bytes();
    if (may_blank) {
        shed_spectators(entries, n, &total, budget, pinned, SB_TIER_LIGHT);
        shed_team(entries, n, &total, budget, full_per_team(), pinned, SB_TIER_LIGHT);
    }
    if (may_drop) {
        shed_team(entries, n, &total, budget, light_per_team(), pinned, SB_TIER_DROP);
        shed_spectators(entries, n, &total, budget, pinned, SB_TIER_DROP);
        shed_team(entries, n, &total, budget, min_per_team(), pinned, SB_TIER_DROP);
    } else if (total > budget) {
        return qfalse;
    }

    int kept = 0;
    for (int i = 0; i < n; i++) {
        sb_entry_t* e = &entries[i];
        if (e->tier == SB_TIER_DROP) {
            sb_stats.omitted++;
            continue;
        }
        if (e->tier == SB_TIER_LIGHT) {
            lighten(e->client);
        }
        sb.trimmed[kept++] = e->client;
    }

    if (kept != connected) {
        memcpy(level->sortedClients, sb.trimmed, sizeof(int) * (size_t)kept);
        level->numConnectedClients = kept;
        sb.sorted_changed          = qtrue;
    }

    sb.builder = builder;
    sb.kept    = kept;
    sb.planned = qtrue;

    if (sb.num_light || sb.sorted_changed) {
        sb_stats.trimmed++;
    }
    return qtrue;
}

// "smscores %i %i %i", and the same shape for Clan Arena, Free For All, Red Rover and the
// default: the row count, then the two team scores. Leaves out the row count's digits.
static int short_header(int builder) {
    return (int)strlen(sb_builder_name[builder]) + 1 + (1 + dec_len(level->teamScores[TEAM_RED])) +
           (1 + dec_len(level->teamScores[TEAM_BLUE]));
}

/*
 * TDM, CTF and Freeze Tag print thirty-odd level counters ahead of the rows, and zero about half
 * of them depending on who asked and whether the match is over. We have the game module build
 * the scoreboard once with a single row and throw the result away. Take off that row and what
 * is left is the header this player is about to get. Leaves out the row count's digits.
 */
static int measured_header(gentity_t* ent, int builder) {
    int connected = level->numConnectedClients;
    int row       = level->sortedClients[0];

    if (!SelectScoreboardMessage || row < 0 || row >= level->maxclients || row >= SCOREBOARD_MAX_CLIENTS) {
        return sb_header_seed[builder];
    }

    // One row and not zero: the builders fill the header in from inside their row loop.
    level->numConnectedClients = 1;
    sb.measured_len            = 0;
    sb.measured_builder        = SB_BUILDER_NONE;
    sb.measuring               = qtrue;
    SelectScoreboardMessage(ent);
    sb.measuring               = qfalse;
    level->numConnectedClients = connected;

    if (!sb.measured_len || sb.measured_builder != builder) {
        return sb_header_seed[builder];
    }
    // The row, and the "1" it was counted as.
    return sb.measured_len - entry_cost(row, builder, qfalse, qtrue) - 1;
}

static void begin(gentity_t* ent) {
    // The last call normally unwinds itself. This covers one that started inside another.
    unwind();
    sb.pinned = -1;

    if (!enabled()) {
        return;
    }

    if (ent && ent->client) {
        ptrdiff_t slot = ent->client - level->clients;
        if (slot >= 0 && slot < level->maxclients && slot < SCOREBOARD_MAX_CLIENTS) {
            sb.pinned = (int)slot;
        }
    }

    int builder   = builder_for_gametype();
    int connected = level->numConnectedClients;
    if (builder == SB_BUILDER_NONE || connected <= 0 || connected > SCOREBOARD_MAX_CLIENTS) {
        return;
    }

    if (builder == SB_BUILDER_TDM || builder == SB_BUILDER_CTF || builder == SB_BUILDER_FT) {
        plan(builder, measured_header(ent, builder), qtrue, qtrue);
        return;
    }
    if (is_team_builder(builder) || builder == SB_BUILDER_SMALL) {
        plan(builder, short_header(builder), qtrue, qtrue);
        return;
    }

    // One list of players. Blanking stats keeps everyone on the full scoreboard for longer.
    // Past that the stub is the better deal, since it lists more people than a cut-down board.
    if (!plan(builder, short_header(builder), qtrue, qfalse)) {
        plan(SB_BUILDER_SMALL, short_header(SB_BUILDER_SMALL), qfalse, qtrue);
    }
}

static qboolean is_scoreboard(const char* cmd) {
    if (cmd_word_is(cmd, "smscores") || cmd_word_is(cmd, "scores")) {
        return qtrue;
    }
    // scores_ad is Attack & Defend's round history. Its scoreboard is scores_ctf.
    return (!strncmp(cmd, "scores_", 7) && !cmd_word_is(cmd, "scores_ad")) ? qtrue : qfalse;
}

// Taken from the name, so the counters stay right for gametypes we don't handle.
static int builder_from_command(const char* cmd) {
    for (int i = 0; i < SB_BUILDER_COUNT; i++) {
        if (cmd_word_is(cmd, sb_builder_name[i])) {
            return i;
        }
    }
    return SB_BUILDER_NONE;
}

// Steps over k space-separated fields. Ends on the space before the next one, or on the
// terminator. NULL if there were fewer than k.
static char* skip_fields(char* p, int k) {
    for (int i = 0; i < k; i++) {
        while (*p == ' ') {
            p++;
        }
        if (!*p) {
            return NULL;
        }
        while (*p && *p != ' ') {
            p++;
        }
    }
    return p;
}

// Reads the nth integer after a command's first word.
static qboolean nth_int(const char* cmd, int n, int* out) {
    const char* p = skip_fields((char*)cmd, n + 1);
    char* end;

    if (!p) {
        return qfalse;
    }
    long v = strtol(p, &end, 10);
    if (end == p) {
        return qfalse;
    }
    *out = (int)v;
    return qtrue;
}

// Writes a smaller number over the nth integer after the command's first word.
static void set_nth_int(char* cmd, int n, int value) {
    char* p = skip_fields(cmd, n + 1);
    char digits[16];

    if (!p || *p != ' ') {
        return;
    }
    p++;
    char* end = p;
    while (*end && *end != ' ') {
        end++;
    }
    int len = snprintf(digits, sizeof(digits), "%d", value);
    if (len <= 0 || len > end - p) {
        return;
    }
    memcpy(p, digits, (size_t)len);
    memmove(p + len, end, strlen(end) + 1);
}

/*
 * A scoreboard the engine is about to throw away for being too long. Takes rows off the end
 * until it fits and lowers the row count to match. The game module lets 1023 bytes through and
 * the engine does not, and the stub is built with no upper limit at all, so this happens with
 * nothing of ours in the way.
 */
static void repair(char* cmd, int built) {
    char* rows[SCOREBOARD_MAX_CLIENTS + 1];
    int header = sb_header_fields[built];
    int width  = sb_row_fields[built];
    int n      = 0;

    char* p = skip_fields(cmd, header + 1);
    while (p && *p && n < SCOREBOARD_MAX_CLIENTS) {
        rows[n++] = p;
        p         = skip_fields(p, width);
    }

    // A row short of fields, or more text after the last one. Not a layout we know.
    int count;
    if (!p || *p || !nth_int(cmd, header - 3, &count) || count != n) {
        return;
    }
    rows[n] = p;

    int kept = n;
    while (rows[kept] - cmd >= SB_ENGINE_LIMIT && kept > 0) {
        int victim = kept - 1;
        if ((int)strtol(rows[victim], NULL, 10) == sb.pinned) {
            victim--;
        }
        if (victim < 0) {
            break;
        }

        ptrdiff_t cut = rows[victim + 1] - rows[victim];
        memmove(rows[victim], rows[victim + 1], (size_t)(rows[kept] - rows[victim + 1]) + 1);
        for (int i = victim + 1; i <= kept; i++) {
            rows[i - 1] = rows[i] - cut;
        }
        kept--;
    }

    if (kept != n) {
        set_nth_int(cmd, header - 3, kept);
        sb_stats.repaired++;
    }
}

/*
 * Every server command comes through here as the game module wrote it, before Python sees it.
 * qtrue has the caller throw it away, which is only ever the measuring build's output.
 */
qboolean Scoreboard_FilterCommand(char* cmd) {
    if (!cmd) {
        return qfalse;
    }

    if (sb.measuring) {
        if (!sb.measured_len && is_scoreboard(cmd)) {
            sb.measured_len     = (int)strlen(cmd);
            sb.measured_builder = builder_from_command(cmd);
        }
        return qtrue;
    }

    if (!is_scoreboard(cmd)) {
        if (sb.take) {
            sb.take(cmd);
            return qtrue;
        }
        return qfalse;
    }

    // SB_BUILDER_NONE for scores_duel and scores_race. We count those and leave them alone.
    int len   = (int)strlen(cmd);
    int built = builder_from_command(cmd);

    sb_stats.built++;
    sb_stats.last_len     = len;
    sb_stats.last_rows    = sb.planned ? sb.kept : -1;
    sb_stats.last_builder = built;

    // The row loop is finished, so the stats can go back. The list stays cut down until
    // SelectScoreboardMessage returns.
    put_back_stats();

    if (sb.planned && built != SB_BUILDER_NONE) {
        int emitted;
        if (built == SB_BUILDER_SMALL && sb.builder != SB_BUILDER_SMALL) {
            sb_stats.fallback++;
        } else if (nth_int(cmd, sb_header_fields[built] - 3, &emitted) && emitted != sb.kept) {
            sb_stats.drift++;
        }
    }

    if (len >= SB_ENGINE_LIMIT) {
        sb_stats.oversize++;
        if (built != SB_BUILDER_NONE && qlx_scoreboardTrim && qlx_scoreboardTrim->integer) {
            repair(cmd, built);
        }
    }
    if (sb.take) {
        sb.take(cmd);
        return qtrue;
    }
    return qfalse;
}

static int slot_of(const gentity_t* ent) {
    if (!ent || !ent->client || !level || !level->clients) {
        return -1;
    }
    ptrdiff_t slot = ent->client - level->clients;
    return (slot >= 0 && slot < level->maxclients && slot < SCOREBOARD_MAX_CLIENTS) ? (int)slot : -1;
}

/*
 * At intermission every rank change sends everyone a scoreboard, and in the team gametypes a
 * statistics command per row behind it. Two leavers in a row is enough to push a full server
 * past the 64 commands a client can have outstanding, and a client dropped for that is another
 * rank change. So a client gets at most one per qlx_scoreboardResendMs, and none while the
 * burst would not fit behind what it still has to acknowledge.
 */
static qboolean should_wait(int slot) {
    if (!level->intermissionTime) {
        return qfalse;
    }
    int gap = resend_ms();
    if (gap <= 0) {
        return qfalse;
    }
    // A map_restart winds level->time back, so a time ahead of it is left over from before.
    int since = level->time - sb_last_sent[slot];
    if (sb_last_sent[slot] && since >= 0 && since < gap) {
        return qtrue;
    }

    if (!svs || !svs->clients || !sv_maxclients || slot >= sv_maxclients->integer) {
        return qfalse;
    }
    const client_t* cl = &svs->clients[slot];
    int backlog        = cl->reliableSequence - cl->reliableAcknowledge;
    int burst          = 1 + (sends_stats() ? level->numConnectedClients : 0);

    // With nothing outstanding it goes whatever its size. Waiting would not make it smaller.
    return (backlog > 0 && backlog + burst > SB_RING_ROOM) ? qtrue : qfalse;
}

static void send(gentity_t* ent, int slot) {
    begin(ent);
    SelectScoreboardMessage(ent);
    if (level && level->clients) {
        unwind();
    }

    if (slot >= 0 && level) {
        sb_pending[slot]   = qfalse;
        sb_last_sent[slot] = level->time;
    }
}

void Scoreboard_Select(gentity_t* ent) {
    int slot = slot_of(ent);

    if (slot >= 0 && should_wait(slot)) {
        if (!sb_pending[slot]) {
            sb_stats.deferred++;
        }
        sb_pending[slot] = qtrue;
        sb_any_pending   = qtrue;
        return;
    }
    send(ent, slot);
}

qboolean Scoreboard_BuildFor(gentity_t* ent, void (*take)(const char* cmd)) {
    if (!take || sb.take || !SelectScoreboardMessage || !level || !level->clients || level->intermissionTime ||
        slot_of(ent) < 0) {
        return qfalse;
    }
    sb.take = take;
    begin(ent);
    SelectScoreboardMessage(ent);
    unwind();
    sb.take = NULL;
    return qtrue;
}

void Scoreboard_Frame(void) {
    if (!sb_any_pending) {
        return;
    }
    sb_any_pending = qfalse;

    if (!level || !level->clients || !g_entities || !SelectScoreboardMessage) {
        memset(sb_pending, 0, sizeof(sb_pending));
        return;
    }

    for (int slot = 0; slot < level->maxclients && slot < SCOREBOARD_MAX_CLIENTS; slot++) {
        if (!sb_pending[slot]) {
            continue;
        }
        gentity_t* ent = &g_entities[slot];
        if (!level->intermissionTime || !ent->inuse || !ent->client ||
            ent->client->pers.connected != CON_CONNECTED) {
            sb_pending[slot] = qfalse;
            continue;
        }
        if (should_wait(slot)) {
            sb_any_pending = qtrue;
            continue;
        }
        send(ent, slot);
    }
}

static int forget(int* list, int count, int client) {
    int kept = 0;
    for (int i = 0; i < count; i++) {
        if (list[i] != client) {
            list[kept++] = list[i];
        }
    }
    return kept;
}

void Scoreboard_ClientGone(int slot) {
    if (slot < 0 || slot >= SCOREBOARD_MAX_CLIENTS) {
        return;
    }
    sb_pending[slot]   = qfalse;
    sb_last_sent[slot] = 0;

    // Dropped part-way through a scoreboard, by one of its own commands overflowing. They must
    // not come back when the list does.
    if (sb.sorted_changed) {
        sb.saved_numConnected = forget(sb.saved_sorted, sb.saved_numConnected, slot);
        sb.kept               = forget(sb.trimmed, sb.kept, slot);
    }
}

void Scoreboard_Reset(void) {
    // The match-end figures are the ones worth having, and they are about to go.
    if (sb_stats.built) {
        ENGINE_PRINTF(DEBUG_PRINT_PREFIX "scoreboards: %u built, %u trimmed, %u stubs, %u too long, %u repaired, "
                                         "%u held back, %u mismatched.\n",
                      sb_stats.built, sb_stats.trimmed, sb_stats.fallback, sb_stats.oversize, sb_stats.repaired,
                      sb_stats.deferred, sb_stats.drift);
    }

    // Nothing is put back: level->clients points at a fresh game, so writing the old values
    // into it would corrupt it.
    sb.sorted_changed = qfalse;
    sb.num_light      = 0;
    sb.measuring      = qfalse;
    sb.take           = NULL;
    sb.planned        = qfalse;
    sb.pinned         = -1;
    memset(sb.header, 0, sizeof(sb.header));
    memset(sb_pending, 0, sizeof(sb_pending));
    memset(sb_last_sent, 0, sizeof(sb_last_sent));
    sb_any_pending     = qfalse;
    sb_gametype        = NULL; // re-resolved on the new map
    sb_startingWeapons = NULL;
    sb_forceSmall      = NULL;
    memset(&sb_stats, 0, sizeof(sb_stats));
}

static const char* builder_name(int builder) {
    return (builder >= 0 && builder < SB_BUILDER_COUNT) ? sb_builder_name[builder] : "a scoreboard we do not model";
}

void Scoreboard_Report(void) {
    qboolean on = (qlx_scoreboardTrim && qlx_scoreboardTrim->integer) ? qtrue : qfalse;
    ENGINE_PRINTF("Scoreboard trim: %s, hook %s. Budget %d bytes, full stats to %d per team, rows to %d, floor %d.\n",
                  on ? "on" : "off", SelectScoreboardMessage ? "installed" : "missing", budget_bytes(),
                  full_per_team(), light_per_team(), min_per_team());
    if (!SelectScoreboardMessage) {
        ENGINE_PRINTF("  Without the hook nothing is trimmed or held back. Oversized scoreboards are still cut.\n");
    }

    // Resolves g_gametype as a side effect, so it has to run before that is read.
    int builder = builder_for_gametype();
    ENGINE_PRINTF("Gametype %d builds %s. g_forceSmallScoreboardMessage %d. Intermission resend gap %d ms.\n",
                  sb_gametype ? sb_gametype->integer : -1, builder_name(builder),
                  sb_forceSmall ? sb_forceSmall->integer : 0, resend_ms());

    ENGINE_PRINTF("Since the last map: %u scoreboards, %u trimmed, %u entries blanked, %u rows dropped.\n",
                  sb_stats.built, sb_stats.trimmed, sb_stats.lightened, sb_stats.omitted);
    ENGINE_PRINTF("  %u fell back to the stub, %u too long for the engine (%u cut to fit), %u held back, "
                  "%u row-count mismatches.\n",
                  sb_stats.fallback, sb_stats.oversize, sb_stats.repaired, sb_stats.deferred, sb_stats.drift);

    if (sb_stats.last_len) {
        int known = (sb_stats.last_builder >= 0 && sb_stats.last_builder < SB_BUILDER_COUNT);
        if (sb_stats.last_rows < 0) {
            ENGINE_PRINTF("Last scoreboard: %s, %d bytes, not planned.\n", builder_name(sb_stats.last_builder),
                          sb_stats.last_len);
        } else {
            ENGINE_PRINTF("Last scoreboard: %s, %d bytes, header %d, %d rows planned.\n",
                          builder_name(sb_stats.last_builder), sb_stats.last_len,
                          known ? sb.header[sb_stats.last_builder] : 0, sb_stats.last_rows);
        }
    }

    if (!level || !level->clients) {
        return;
    }
    ENGINE_PRINTF("Connected %d, largest team seen %d.\n", level->numConnectedClients, sb_stats.worst_team);
}

// Works out the widths for the current roster without changing anything, so a live capture can
// be compared against what we expected.
void Scoreboard_Verify(void) {
    if (!level || !level->clients) {
        ENGINE_PRINTF("No level loaded.\n");
        return;
    }

    int builder = builder_for_gametype();
    if (builder == SB_BUILDER_NONE) {
        ENGINE_PRINTF("Gametype %d builds a scoreboard we do not model.\n", sb_gametype ? sb_gametype->integer : -1);
        return;
    }

    int connected = level->numConnectedClients;
    if (connected <= 0 || connected > SCOREBOARD_MAX_CLIENTS) {
        return;
    }

    // The long headers change with who is asking, so all we have here is the last one sent.
    qboolean measured = (builder == SB_BUILDER_TDM || builder == SB_BUILDER_CTF || builder == SB_BUILDER_FT);
    int head          = measured ? (sb.header[builder] ? sb.header[builder] : sb_header_seed[builder])
                                 : short_header(builder) + dec_len(connected);
    int full          = 0;
    int light         = 0;

    ENGINE_PRINTF("%s: header %d (%s), budget %d.\n", sb_builder_name[builder], head,
                  !measured ? "worked out" : (sb.header[builder] ? "the last one sent" : "assumed"), budget_bytes());
    for (int i = 0; i < connected; i++) {
        int client_num = level->sortedClients[i];
        if (client_num < 0 || client_num >= level->maxclients || client_num >= SCOREBOARD_MAX_CLIENTS) {
            ENGINE_PRINTF("  slot %2d: client %d out of range, assumed %d bytes.\n", i, client_num, SB_OPAQUE_COST);
            full += SB_OPAQUE_COST;
            light += SB_OPAQUE_COST;
            continue;
        }
        int a = entry_cost(client_num, builder, qfalse, qfalse);
        int b = entry_cost(client_num, builder, qtrue, qfalse);
        full += a;
        light += b;
        ENGINE_PRINTF("  slot %2d: client %2d team %d, %d bytes full, %d blanked.\n", i, client_num,
                      level->clients[client_num].sess.sessionTeam, a, b);
    }
    ENGINE_PRINTF("Total %d bytes untrimmed, %d fully blanked, against %d.\n", head + full, head + light,
                  budget_bytes());
}
