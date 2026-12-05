/*
Copyright (C) 2026 mgaertne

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

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common.h"
#include "features/steam_query_limit.h"
#include "server/dllmain.h"

// The same limits ioquake3 puts on getstatus.
#define DEFAULT_RATE 1.0         // Queries per second and source.
#define DEFAULT_BURST 10.0       // Queries a source can send at once.
#define DEFAULT_GLOBAL_RATE 10.0 // Queries per second from all sources together.

#define CVAR_RATE "qlx_steamQueryRate"
#define CVAR_BURST "qlx_steamQueryBurst"
#define CVAR_GLOBAL_RATE "qlx_steamQueryGlobalRate"
#define CVAR_RULES_RATE "qlx_steamQueryRulesRate"
#define CVAR_RULES_BURST "qlx_steamQueryRulesBurst"
#define CVAR_RULES_GLOBAL_RATE "qlx_steamQueryRulesGlobalRate"
#define CVAR_DROP_RULES "qlx_steamQueryDropRules"

#define LIMITS_REFRESH_INTERVAL_MS 5000
#define SUMMARY_INTERVAL_MS 60000

#define TABLE_BITS 11
#define TABLE_SIZE (1 << TABLE_BITS)

// A connectionless packet starts with four 0xFF bytes, and a Steam query's opcode follows.
static const unsigned char QUERY_HEADER[4] = {0xFF, 0xFF, 0xFF, 0xFF};
static const char QUERY_OPCODES[]          = "TUV"; // A2S_INFO, A2S_PLAYER, A2S_RULES
#define OPCODE_RULES 'V'

// Every query counts against LIMIT_ANY. A2S_RULES counts against LIMIT_RULES as well: its reply
// is every serverinfo cvar, the largest of the three.
enum {
    LIMIT_ANY = 0,
    LIMIT_RULES,
    LIMIT_COUNT
};

typedef struct {
    double rate; // 0 turns the limit off
    double burst;
    double global_rate;
} query_limits_t;

typedef struct {
    double tokens;
    uint64_t last_refill_ms;
} bucket_t;

typedef struct {
    unsigned char source[4];
    int in_use;
    bucket_t bucket[LIMIT_COUNT];
} slot_t;

static query_limits_t limits[LIMIT_COUNT] = {
    {DEFAULT_RATE, DEFAULT_BURST, DEFAULT_GLOBAL_RATE},
    {DEFAULT_RATE, DEFAULT_BURST, DEFAULT_GLOBAL_RATE},
};
static int drop_rules;
static uint64_t limits_refreshed_ms;
static int limits_loaded;

static slot_t slots[TABLE_SIZE];
static bucket_t global_bucket[LIMIT_COUNT] = {{DEFAULT_GLOBAL_RATE, 0}, {DEFAULT_GLOBAL_RATE, 0}};

static uint64_t dropped;
static uint64_t last_summary_ms;

static uint64_t NowMs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

// At least one token, so a global rate below 1 a second still lets queries through.
static double GlobalCapacity(int which) {
    return limits[which].global_rate > 1.0 ? limits[which].global_rate : 1.0;
}

static double RefilledTokens(const bucket_t* bucket, double rate, double capacity, uint64_t now_ms) {
    double elapsed_secs = now_ms > bucket->last_refill_ms ? (double)(now_ms - bucket->last_refill_ms) / 1000.0 : 0.0;
    double tokens       = bucket->tokens + elapsed_secs * rate;
    return tokens < capacity ? tokens : capacity;
}

static int TryTakeToken(bucket_t* bucket, double rate, double capacity, uint64_t now_ms) {
    bucket->tokens         = RefilledTokens(bucket, rate, capacity, now_ms);
    bucket->last_refill_ms = now_ms;
    if (bucket->tokens < 1.0) {
        return 0;
    }

    bucket->tokens -= 1.0;
    return 1;
}

static unsigned SlotIndex(const unsigned char* source) {
    uint32_t address = ((uint32_t)source[0] << 24) | ((uint32_t)source[1] << 16) | ((uint32_t)source[2] << 8) | source[3];
    return (uint32_t)(address * 0x9E3779B1u) >> (32 - TABLE_BITS);
}

// Either at 0 turns a source limit off. A bucket with a burst of 0 would drop everything.
static int SourceLimited(int which) {
    return limits[which].rate > 0.0 && limits[which].burst > 0.0;
}

// A full bucket, or a limit that is off, says nothing against the slot being idle.
static int BucketIdle(const slot_t* slot, int which, uint64_t now_ms) {
    if (!SourceLimited(which)) {
        return 1;
    }
    return RefilledTokens(&slot->bucket[which], limits[which].rate, limits[which].burst, now_ms) >= limits[which].burst;
}

static slot_t* SlotFor(const unsigned char* source, uint64_t now_ms) {
    slot_t* slot = &slots[SlotIndex(source)];
    // Sources that hash to a busy slot share its buckets, so one can't reset another's limit. Full
    // buckets mean the slot has gone idle, and the new source takes it over.
    int takes_over = !slot->in_use || (memcmp(slot->source, source, 4) != 0 && BucketIdle(slot, LIMIT_ANY, now_ms) &&
                                       BucketIdle(slot, LIMIT_RULES, now_ms));
    if (takes_over) {
        memcpy(slot->source, source, 4);
        slot->in_use = 1;
        for (int i = 0; i < LIMIT_COUNT; i++) {
            slot->bucket[i].tokens         = limits[i].burst;
            slot->bucket[i].last_refill_ms = now_ms;
        }
    }
    return slot;
}

static int SourceAllows(slot_t* slot, int which, uint64_t now_ms) {
    if (!SourceLimited(which)) {
        return 1;
    }
    return TryTakeToken(&slot->bucket[which], limits[which].rate, limits[which].burst, now_ms);
}

static int GlobalAllows(int which, uint64_t now_ms) {
    if (limits[which].global_rate <= 0.0) {
        return 1;
    }

    return TryTakeToken(&global_bucket[which], limits[which].global_rate, GlobalCapacity(which), now_ms);
}

// Reads a cvar as a non-negative number. A missing cvar or a bad value gives the default.
static double CvarValue(const char* name, double default_value) {
    cvar_t* cvar = Cvar_FindVar(name);
    if (cvar == NULL || cvar->string == NULL) {
        return default_value;
    }

    char* end;
    double value = strtod(cvar->string, &end);
    if (end == cvar->string || *end != '\0' || !isfinite(value) || value < 0.0) {
        return default_value;
    }

    return value;
}

static void RefreshLimits(uint64_t now_ms) {
    if (limits_loaded && now_ms - limits_refreshed_ms < LIMITS_REFRESH_INTERVAL_MS) {
        return;
    }

    limits[LIMIT_ANY].rate          = CvarValue(CVAR_RATE, DEFAULT_RATE);
    limits[LIMIT_ANY].burst         = CvarValue(CVAR_BURST, DEFAULT_BURST);
    limits[LIMIT_ANY].global_rate   = CvarValue(CVAR_GLOBAL_RATE, DEFAULT_GLOBAL_RATE);
    limits[LIMIT_RULES].rate        = CvarValue(CVAR_RULES_RATE, DEFAULT_RATE);
    limits[LIMIT_RULES].burst       = CvarValue(CVAR_RULES_BURST, DEFAULT_BURST);
    limits[LIMIT_RULES].global_rate = CvarValue(CVAR_RULES_GLOBAL_RATE, DEFAULT_GLOBAL_RATE);
    drop_rules                      = CvarValue(CVAR_DROP_RULES, 0.0) != 0.0;

    limits_refreshed_ms = now_ms;
    limits_loaded       = 1;
}

// One line a minute at most, so a flood does not flood the log as well.
static void ReportDroppedPackets(uint64_t now_ms) {
    if (now_ms - last_summary_ms < SUMMARY_INTERVAL_MS) {
        return;
    }

    last_summary_ms = now_ms;
    if (dropped > 0) {
        DebugPrint("Dropped %llu Steam query packets that exceeded the rate limit.\n", (unsigned long long)dropped);
        dropped = 0;
    }
}

// The query's opcode, or 0 for anything that is not a Steam query.
static int SteamQueryOpcode(const msg_t* msg) {
    if (msg == NULL || msg->data == NULL) {
        return 0;
    }

    // Do not trust a message that claims to be larger than its buffer.
    if (msg->cursize <= (int)sizeof(QUERY_HEADER) || msg->cursize > msg->maxsize) {
        return 0;
    }

    // memchr, since strchr would also match the terminator for a 0 byte.
    int opcode = msg->data[sizeof(QUERY_HEADER)];
    if (memcmp(msg->data, QUERY_HEADER, sizeof(QUERY_HEADER)) != 0 ||
        memchr(QUERY_OPCODES, opcode, sizeof(QUERY_OPCODES) - 1) == NULL) {
        return 0;
    }
    return opcode;
}

void SteamQueryLimit_Init(void) {
    char value[32];

    snprintf(value, sizeof(value), "%g", DEFAULT_RATE);
    Cvar_Get(CVAR_RATE, value, CVAR_ARCHIVE);
    Cvar_Get(CVAR_RULES_RATE, value, CVAR_ARCHIVE);
    snprintf(value, sizeof(value), "%g", DEFAULT_BURST);
    Cvar_Get(CVAR_BURST, value, CVAR_ARCHIVE);
    Cvar_Get(CVAR_RULES_BURST, value, CVAR_ARCHIVE);
    snprintf(value, sizeof(value), "%g", DEFAULT_GLOBAL_RATE);
    Cvar_Get(CVAR_GLOBAL_RATE, value, CVAR_ARCHIVE);
    Cvar_Get(CVAR_RULES_GLOBAL_RATE, value, CVAR_ARCHIVE);
    Cvar_Get(CVAR_DROP_RULES, "0", CVAR_ARCHIVE);
}

int SteamQueryLimit_Allow(const netadr_t* from, const msg_t* msg) {
    // Only IPv4 sources are limited. Other address types, like the loopback, are not forged.
    int opcode = SteamQueryOpcode(msg);
    if (from == NULL || from->type != NA_IP || !opcode) {
        return 1;
    }

    uint64_t now_ms = NowMs();
    RefreshLimits(now_ms);

    int rules   = (opcode == OPCODE_RULES);
    int allowed = !(rules && drop_rules);
    if (allowed) {
        // Sources first, so a source over its limit can't drain the global buckets.
        slot_t* slot = SlotFor(from->ip, now_ms);
        allowed      = (!rules || SourceAllows(slot, LIMIT_RULES, now_ms)) && SourceAllows(slot, LIMIT_ANY, now_ms) &&
                       (!rules || GlobalAllows(LIMIT_RULES, now_ms)) && GlobalAllows(LIMIT_ANY, now_ms);
    }
    if (!allowed) {
        dropped++;
    }
    ReportDroppedPackets(now_ms);

    return allowed;
}
