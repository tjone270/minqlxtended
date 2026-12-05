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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "features/fps.h"
#include "server/dllmain.h"
#include "server/hooks.h"
#include "server/misc.h"

#define STOCK_FPS 40
#define STOCK_FRAME_MS 25

// The game module's own defaults, for before it has registered them.
#define STOCK_LAGHAX_MS 80
#define STOCK_LAGHAX_HISTORY 4

#define MAX_FPS_CLIENTS 64

// SV_SendClientSnapshot keeps 32 snapshots per client and will not delta against one this
// many behind the one being sent. The client keeps 32 as well.
#define DELTA_FRAMES 29

// How long a client has to stay outside that before the console is told.
#define WARN_SECONDS 3

static cvar_t* sv_fps;
static cvar_t* sv_lanForceRate;
static cvar_t* qlx_lagHaxAuto;
static cvar_t* qlx_fpsNormaliseDamage;

static int seen_fps;

// The g_lagHaxHistory we replaced, to put back when the server returns to 40. 0 for none.
static int configured_history;

static unsigned sent[MAX_FPS_CLIENTS];
static unsigned rate_delayed[MAX_FPS_CLIENTS];
static unsigned sent_full[MAX_FPS_CLIENTS];
static unsigned full_run[MAX_FPS_CLIENTS];
static char outside_warned[MAX_FPS_CLIENTS];

static int current_fps(void) {
    int fps = sv_fps ? sv_fps->integer : STOCK_FPS;
    return fps > 0 ? fps : STOCK_FPS;
}

static int frame_ms(void) {
    int ms = 1000 / current_fps();
    return ms > 0 ? ms : 1;
}

int Fps_FrameMs(void) {
    return frame_ms();
}

static int cvar_integer(const char* name, int fallback) {
    cvar_t* cvar = Cvar_FindVar(name);
    if (!cvar || !cvar->string || !cvar->string[0]) {
        return fallback;
    }
    return atoi(cvar->string);
}

void Fps_Init(void) {
    qlx_lagHaxAuto         = Cvar_Get("qlx_lagHaxAuto", "1", CVAR_ARCHIVE);
    qlx_fpsNormaliseDamage = Cvar_Get("qlx_fpsNormaliseDamage", "1", CVAR_ARCHIVE);
    sv_lanForceRate        = Cvar_FindVar("sv_lanForceRate");

    sv_fps = Cvar_FindVar("sv_fps");
    if (sv_fps) {
        sv_fps->flags |= CVAR_SYSTEMINFO;
    }
}

void Fps_BeforeGameInit(void) {
    Fps_Init();
    if (!qlx_lagHaxAuto || !qlx_lagHaxAuto->integer) {
        return;
    }

    int fps  = current_fps();
    int have = cvar_integer("g_lagHaxHistory", STOCK_LAGHAX_HISTORY);
    int ms   = cvar_integer("g_lagHaxMs", STOCK_LAGHAX_MS);
    int want = 0;

    if (fps > STOCK_FPS && ms > 0 && have > 0) {
        // One entry per frame back to g_lagHaxMs, and the one for the frame in hand.
        int need = (ms * fps + 999) / 1000 + 1;
        int base = configured_history ? configured_history : have;
        if (need > base) {
            if (!configured_history) {
                configured_history = have;
            }
            want = need;
        } else if (configured_history) {
            want               = configured_history;
            configured_history = 0;
        }
    } else if (fps <= STOCK_FPS && configured_history) {
        want               = configured_history;
        configured_history = 0;
    }

    if (want && want != have) {
        char value[16];
        snprintf(value, sizeof(value), "%d", want);
        ENGINE_CVAR_SET2("g_lagHaxHistory", value, qtrue);
        DebugPrint("g_lagHaxHistory %d -> %d for sv_fps %d.\n", have, want, fps);
    }
}

// SV_UserinfoChanged works snapshotMsec out at connect and on a userinfo change only.
static void fps_changed(int fps) {
    int ms = frame_ms();

    if (svs && svs->clients && sv_maxclients) {
        for (int i = 0; i < sv_maxclients->integer; i++) {
            client_t* cl = &svs->clients[i];
            if (cl->state >= CS_CONNECTED) {
                cl->snapshotMsec = ms;
            }
        }
    }

    memset(outside_warned, 0, sizeof(outside_warned));

    if (fps == STOCK_FPS) {
        return;
    }
    if (1000 % fps) {
        DebugPrint("WARNING: sv_fps %d does not divide 1000. Frames are %d ms, which is %.1f a second.\n", fps, ms,
                   1000.0 / ms);
    }
    if (fps > STOCK_FPS && sv_lanForceRate && !sv_lanForceRate->integer) {
        DebugPrint("WARNING: sv_fps %d with sv_lanForceRate 0. Snapshots will be held back for each "
                   "client's rate and arrive unevenly.\n",
                   fps);
    }
}

void Fps_Sent(const client_t* client) {
    int fps = current_fps();
    if (fps != seen_fps) {
        int first = !seen_fps;
        seen_fps  = fps;
        if (!first || fps != STOCK_FPS) {
            fps_changed(fps);
        }
    }

    if (!svs || !svs->clients) {
        return;
    }
    long slot = client - svs->clients;
    if (slot < 0 || slot >= MAX_FPS_CLIENTS) {
        return;
    }
    sent[slot]++;
    if (client->rateDelayed) {
        rate_delayed[slot]++;
    }

    // The send has moved outgoingSequence on by one.
    if (client->state != CS_ACTIVE || client->deltaMessage <= 0 ||
        client->netchan.outgoingSequence - 1 - client->deltaMessage < DELTA_FRAMES) {
        full_run[slot] = 0;
        return;
    }
    sent_full[slot]++;

    // A client reloading after map_restart stops answering for a moment too.
    if (++full_run[slot] >= (unsigned)(WARN_SECONDS * fps) && !outside_warned[slot]) {
        outside_warned[slot] = 1;
        DebugPrint("WARNING: %s (ping %d) answers too late for sv_fps %d, where a snapshot can be "
                   "delta compressed for %d ms. Theirs are being sent in full.\n",
                   client->name, client->ping, fps, DELTA_FRAMES * frame_ms());
    }
}

int Fps_NextHit(int scheduled, int now, int engine_next) {
    if (!qlx_fpsNormaliseDamage || !qlx_fpsNormaliseDamage->integer || frame_ms() >= STOCK_FRAME_MS) {
        return engine_next;
    }

    // Counted on from when the last hit was due, so the frames it landed late on don't add up.
    // Anything else is a first hit, or a time left over from another map.
    if (scheduled > now || scheduled + STOCK_FRAME_MS <= now) {
        return now + STOCK_FRAME_MS;
    }
    return scheduled + STOCK_FRAME_MS;
}

void Fps_ClientGone(int slot) {
    if (slot >= 0 && slot < MAX_FPS_CLIENTS) {
        sent[slot]           = 0;
        rate_delayed[slot]   = 0;
        sent_full[slot]      = 0;
        full_run[slot]       = 0;
        outside_warned[slot] = 0;
    }
}

void Fps_Reset(void) {
    memset(sent, 0, sizeof(sent));
    memset(rate_delayed, 0, sizeof(rate_delayed));
    memset(sent_full, 0, sizeof(sent_full));
}

void Fps_Report(void) {
    // A config can run this before the engine has registered sv_fps.
    Fps_Init();

    int fps     = current_fps();
    int ms      = frame_ms();
    int history = cvar_integer("g_lagHaxHistory", STOCK_LAGHAX_HISTORY);
    int rewind  = cvar_integer("g_lagHaxMs", STOCK_LAGHAX_MS);
    int reach   = history > 0 ? (history - 1) * ms : 0;

    ENGINE_PRINTF("sv_fps %d: %d ms frames, %.1f a second%s. In systeminfo: %s.\n", fps, ms, 1000.0 / ms,
                  (1000 % fps) ? " (sv_fps does not divide 1000)" : "",
                  (sv_fps && (sv_fps->flags & CVAR_SYSTEMINFO)) ? "yes" : "no");
    ENGINE_PRINTF("Antilag: g_lagHaxMs %d, g_lagHaxHistory %d, which reaches back %d ms%s.\n", rewind, history, reach,
                  (rewind > 0 && history > 0 && reach + ms < rewind) ? " (short; it grows at the next map)" : "");
    ENGINE_PRINTF("Snapshots are delta compressed for a client that answers within %d ms.\n", DELTA_FRAMES * ms);
    ENGINE_PRINTF("sv_lanForceRate %d. Per-frame damage held to %d ms: %s.\n",
                  sv_lanForceRate ? sv_lanForceRate->integer : 0, STOCK_FRAME_MS,
                  (qlx_fpsNormaliseDamage && qlx_fpsNormaliseDamage->integer) ? "yes" : "no");

    if (!svs || !svs->clients || !sv_maxclients) {
        return;
    }
    ENGINE_PRINTF("slot   rate  snapMs  ping      sent  rate-delayed      full  name\n");
    for (int i = 0; i < sv_maxclients->integer && i < MAX_FPS_CLIENTS; i++) {
        const client_t* cl = &svs->clients[i];
        if (cl->state < CS_CONNECTED) {
            continue;
        }
        ENGINE_PRINTF("%4d  %5d  %6d  %4d  %8u  %12u  %8u  %s\n", i, cl->rate, cl->snapshotMsec, cl->ping, sent[i],
                      rate_delayed[i], sent_full[i], cl->name);
    }
}
