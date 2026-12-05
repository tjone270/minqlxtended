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

#include "features/input_watch.h"

#define SECOND_MS 1000
#define WINDOW_MS 10000

// A gap this long between two commands is a map load or a stalled client. Counting starts over.
#define RESTART_MS 5000

// Over the limit this many seconds, or windows, running before it counts.
#define TRIP_RUN 3

// Back under a limit this long before going over it is reported again.
#define REARM_MS 60000

// qlx_maxClientFps 250 allows 275. The stock client's busiest second measures 266.
#define FPS_MARGIN_DIVISOR 10

// Where ClientThink_real pins a command's time against level.time.
#define AHEAD_MS 200
#define BEHIND_MS 1000

// No packet for this long is a stall.
#define STALL_MS 250
#define MINUTE_MS 60000

// A server frame this late by the wall clock held every client's packets up.
#define HITCH_MS 100

#define KINDS 5

typedef struct {
    int fps;      // 0 for no limit
    double ratio; // 0 for no limit
    int fov;      // 0 for no limit
    int stalls;   // a minute; 0 for no limit
} watch_limits_t;

// One command, as much of it as is judged or counted.
typedef struct {
    int client_time;
    int server_time;
    int seq; // the packet it came in
    int fov;
    int odd_move;
    int odd_button;
    int hitch_time; // server time of the last frame the server was late for
} watch_cmd_t;

typedef struct {
    input_stats_t stats;
    int seen;
    int last_time; // the client's clock on the last command
    int last_seq;
    int second_start; // the client's clock
    int second_commands;
    int second_packets;
    int fps_run;
    int window_server; // both clocks when the window opened
    int window_client;
    int ratio_run;
    int packet_server; // server time of the last packet
    int frame_time;    // server time of the frame being counted
    int frame_commands;
    int minute_start; // server time
    int minute_stalls;
    char tripped[KINDS];
    int last_over[KINDS]; // the client's clock
} watch_t;

static int trip(watch_t* w, input_anomaly_kind_t kind, double value, double limit, input_anomaly_t* out) {
    if (w->tripped[kind]) {
        return 0;
    }
    w->tripped[kind] = 1;
    out->kind        = kind;
    out->value       = value;
    out->limit       = limit;
    return 1;
}

static void restart(watch_t* w, int client_time, int server_time) {
    w->second_start    = client_time;
    w->second_commands = 0;
    w->second_packets  = 0;
    w->fps_run         = 0;
    w->window_server   = server_time;
    w->window_client   = client_time;
    w->ratio_run       = 0;
    w->packet_server   = server_time;
    w->frame_time      = server_time;
    w->frame_commands  = 0;
    w->minute_start    = server_time;
    w->minute_stalls   = 0;
    for (int k = 0; k < KINDS; k++) {
        w->last_over[k] = client_time;
    }
}

// One command. `judged` is 0 for a bot. Returns 1 with *out filled when a limit was just passed.
static int step(watch_t* w, const watch_limits_t* limits, int judged, const watch_cmd_t* cmd, input_anomaly_t* out) {
    input_stats_t* s = &w->stats;
    int tripped      = 0;
    int client_time  = cmd->client_time;
    int server_time  = cmd->server_time;
    int seq          = cmd->seq;
    int fov          = cmd->fov;

    if (!w->seen || client_time <= w->last_time || client_time - w->last_time > RESTART_MS ||
        server_time < w->window_server) {
        restart(w, client_time, server_time);
        if (!w->seen) {
            s->fov_min = fov;
            s->fov_max = fov;
        }
        w->seen     = 1;
        w->last_seq = seq - 1;
    } else {
        int gap = client_time - w->last_time;
        s->gaps[gap < INPUT_GAP_BUCKETS - 1 ? gap : INPUT_GAP_BUCKETS - 1]++;
    }
    w->last_time = client_time;

    for (int k = 1; k < KINDS; k++) {
        if (w->tripped[k] && client_time - w->last_over[k] > REARM_MS) {
            w->tripped[k] = 0;
        }
    }

    if (client_time - w->second_start >= SECOND_MS) {
        if (client_time - w->second_start < 2 * SECOND_MS) {
            s->rate        = w->second_commands;
            s->packet_rate = w->second_packets;
            if (s->rate > s->peak) {
                s->peak = s->rate;
            }
            if (judged && limits->fps > 0 && s->rate > limits->fps + limits->fps / FPS_MARGIN_DIVISOR) {
                s->over_seconds++;
                w->fps_run++;
                w->last_over[INPUT_ANOMALY_FPS] = client_time;
                if (w->fps_run >= TRIP_RUN && !tripped) {
                    tripped = trip(w, INPUT_ANOMALY_FPS, s->rate, limits->fps, out);
                }
            } else {
                w->fps_run = 0;
            }
            w->second_start += SECOND_MS;
        } else {
            // The client stalled across the boundary, so that second says nothing.
            w->fps_run      = 0;
            w->second_start = client_time;
        }
        w->second_commands = 0;
        w->second_packets  = 0;
    }

    s->commands++;
    w->second_commands++;
    s->odd_moves += cmd->odd_move;
    s->odd_buttons += cmd->odd_button;

    if (server_time != w->frame_time) {
        w->frame_time     = server_time;
        w->frame_commands = 0;
    }
    if (++w->frame_commands > s->burst_peak) {
        s->burst_peak = w->frame_commands;
    }

    if (server_time - w->minute_start >= MINUTE_MS) {
        s->stalls_minute = w->minute_stalls;
        w->minute_stalls = 0;
        w->minute_start  = server_time;
    }

    if (seq != w->last_seq) {
        w->last_seq = seq;
        s->packets++;
        w->second_packets++;

        int silence     = server_time - w->packet_server;
        int server_late = cmd->hitch_time > w->packet_server && cmd->hitch_time <= server_time;
        if (silence >= STALL_MS && !server_late) {
            s->stalls++;
            w->minute_stalls++;
            if (silence > s->stall_longest) {
                s->stall_longest = silence;
            }
            if (judged && limits->stalls > 0 && w->minute_stalls > limits->stalls) {
                w->last_over[INPUT_ANOMALY_LAG] = client_time;
                tripped                         = trip(w, INPUT_ANOMALY_LAG, w->minute_stalls, limits->stalls, out);
            }
        }
        w->packet_server = server_time;
    }

    s->lead = client_time - server_time;
    if (s->lead > s->lead_peak) {
        s->lead_peak = s->lead;
    }
    if (s->lead > AHEAD_MS) {
        s->ahead++;
    } else if (s->lead < -BEHIND_MS) {
        s->behind++;
    }

    if (server_time - w->window_server >= WINDOW_MS) {
        int server_span = server_time - w->window_server;
        int client_span = client_time - w->window_client;

        // A window the server itself stalled across says nothing either.
        if (server_span < 2 * WINDOW_MS && client_span > 0) {
            s->time_ratio = (double)client_span / server_span;
            if (s->time_ratio > s->time_ratio_peak) {
                s->time_ratio_peak = s->time_ratio;
            }
            if (judged && limits->ratio > 0 && s->time_ratio > limits->ratio) {
                w->ratio_run++;
                w->last_over[INPUT_ANOMALY_TIME] = client_time;
                if (w->ratio_run >= TRIP_RUN && !tripped) {
                    tripped = trip(w, INPUT_ANOMALY_TIME, s->time_ratio, limits->ratio, out);
                }
            } else {
                w->ratio_run = 0;
            }
        } else {
            w->ratio_run = 0;
        }
        w->window_server = server_time;
        w->window_client = client_time;
    }

    if (fov < s->fov_min) {
        s->fov_min = fov;
    }
    if (fov > s->fov_max) {
        s->fov_max = fov;
    }
    if (judged && limits->fov > 0 && fov > limits->fov) {
        w->last_over[INPUT_ANOMALY_FOV] = client_time;
        if (!tripped) {
            tripped = trip(w, INPUT_ANOMALY_FOV, fov, limits->fov, out);
        }
    }

    return tripped;
}

const char* InputWatch_KindName(input_anomaly_kind_t kind) {
    switch (kind) {
    case INPUT_ANOMALY_FPS:
        return "fps";
    case INPUT_ANOMALY_TIME:
        return "time";
    case INPUT_ANOMALY_FOV:
        return "fov";
    case INPUT_ANOMALY_LAG:
        return "lag";
    default:
        return "none";
    }
}

#ifndef INPUT_WATCH_HARNESS

#include <time.h>

#include "common.h"
#include "server/dllmain.h"
#include "server/hooks.h"

// Every button the game reads. See the BUTTON_ list in engine/shared.h.
#define KNOWN_BUTTONS \
    (BUTTON_ATTACK | BUTTON_TALK | BUTTON_USE_HOLDABLE | BUTTON_GESTURE | BUTTON_WALKING | BUTTON_UPMOVE | BUTTON_ANY | BUTTON_IS_ACTIVE)

static cvar_t* qlx_maxClientFps;
static cvar_t* qlx_maxClientTimeRatio;
static cvar_t* qlx_maxClientFov;
static cvar_t* qlx_maxClientStalls;

static watch_t watched[MAX_CLIENTS];
static int64_t frame_wall_ms;
static int hitch_time = -1;

static int odd_move(int value) {
    int size = abs(value);
    return size != 0 && size != 64 && size != 127;
}

void InputWatch_Frame(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t now = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    if (frame_wall_ms && now - frame_wall_ms >= HITCH_MS && sv) {
        hitch_time = sv->time;
    }
    frame_wall_ms = now;
}

void InputWatch_Init(void) {
    qlx_maxClientFps       = Cvar_Get("qlx_maxClientFps", "250", CVAR_ARCHIVE);
    qlx_maxClientTimeRatio = Cvar_Get("qlx_maxClientTimeRatio", "1.05", CVAR_ARCHIVE);
    qlx_maxClientFov       = Cvar_Get("qlx_maxClientFov", "130", CVAR_ARCHIVE);
    qlx_maxClientStalls    = Cvar_Get("qlx_maxClientStalls", "0", CVAR_ARCHIVE);
}

int InputWatch_Command(int client_num, input_anomaly_t* anomaly) {
    if (client_num < 0 || client_num >= MAX_CLIENTS || !svs || !svs->clients || !sv || !qlx_maxClientFps) {
        return 0;
    }

    const client_t* cl    = &svs->clients[client_num];
    const usercmd_t* cmd  = &cl->lastUsercmd;
    watch_limits_t limits = {qlx_maxClientFps->integer, qlx_maxClientTimeRatio->value, qlx_maxClientFov->integer,
                             qlx_maxClientStalls->integer};
    watch_cmd_t seen      = {
        .client_time = cmd->serverTime,
        .server_time = sv->time,
        .seq         = cl->netchan.incomingSequence,
        .fov         = cmd->fov,
        .odd_move    = odd_move(cmd->forwardmove) || odd_move(cmd->rightmove) || odd_move(cmd->upmove),
        .odd_button  = (cmd->buttons & ~KNOWN_BUTTONS) != 0,
        .hitch_time  = hitch_time,
    };
    int judged  = cl->netchan.remoteAddress.type != NA_BOT;
    int tripped = step(&watched[client_num], &limits, judged, &seen, anomaly);

    if (tripped) {
        DebugPrint("%s (slot %d) is over qlx_maxClient%s: %g against a limit of %g.\n", cl->name, client_num,
                   anomaly->kind == INPUT_ANOMALY_FPS    ? "Fps"
                   : anomaly->kind == INPUT_ANOMALY_TIME ? "TimeRatio"
                   : anomaly->kind == INPUT_ANOMALY_FOV  ? "Fov"
                                                         : "Stalls",
                   anomaly->value, anomaly->limit);
    }
    return tripped;
}

int InputWatch_Stats(int client_num, input_stats_t* out) {
    if (client_num < 0 || client_num >= MAX_CLIENTS) {
        return 0;
    }
    *out = watched[client_num].stats;
    return 1;
}

void InputWatch_ClientGone(int client_num) {
    if (client_num >= 0 && client_num < MAX_CLIENTS) {
        memset(&watched[client_num], 0, sizeof(watched[client_num]));
    }
}

void InputWatch_Reset(void) {
    memset(watched, 0, sizeof(watched));
    hitch_time = -1;
}

void InputWatch_Report(void) {
    if (!svs || !svs->clients || !sv_maxclients || !qlx_maxClientFps) {
        return;
    }

    ENGINE_PRINTF("Limits: qlx_maxClientFps %d, qlx_maxClientTimeRatio %g, qlx_maxClientFov %d, "
                  "qlx_maxClientStalls %d a minute. 0 is no limit.\n",
                  qlx_maxClientFps->integer, qlx_maxClientTimeRatio->value, qlx_maxClientFov->integer,
                  qlx_maxClientStalls->integer);
    ENGINE_PRINTF("slot  cmd/s  peak  over  pkt/s  <4ms  ratio   peak  lead  ahead    fov  stalls  longest  burst  "
                  "oddmove  oddbtn  name\n");
    for (int i = 0; i < sv_maxclients->integer && i < MAX_CLIENTS; i++) {
        const client_t* cl = &svs->clients[i];
        if (cl->state < CS_CONNECTED) {
            continue;
        }

        const input_stats_t* s = &watched[i].stats;
        unsigned gaps          = 0;
        for (int g = 0; g < INPUT_GAP_BUCKETS; g++) {
            gaps += s->gaps[g];
        }
        unsigned quick = s->gaps[0] + s->gaps[1] + s->gaps[2] + s->gaps[3];

        ENGINE_PRINTF("%4d  %5d  %4d  %4d  %5d  %3u%%  %5.3f  %5.3f  %4d  %5u  %3d-%-3d  %6u  %7d  %5d  %7u  %6u  "
                      "%s%s\n",
                      i, s->rate, s->peak, s->over_seconds, s->packet_rate, gaps ? quick * 100 / gaps : 0,
                      s->time_ratio, s->time_ratio_peak, s->lead, s->ahead, s->fov_min, s->fov_max, s->stalls,
                      s->stall_longest, s->burst_peak, s->odd_moves, s->odd_buttons, cl->name,
                      cl->netchan.remoteAddress.type == NA_BOT ? " (bot)" : "");
    }
}

#endif /* INPUT_WATCH_HARNESS */
