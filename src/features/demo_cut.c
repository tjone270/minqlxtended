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

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demo_cut.h"
#include "engine/protocol.h"

/*
 * The parser is a port of uberdemotools' udtBaseParser, id Tech 3's CL_Parse* with an output side.
 * Three of its rules decide what a cut keeps:
 *  1. The window test runs at the end of a message, against the time of its snapshot, or of the
 *     last one if it carried none. The first message in the window is then replaced by a gamestate
 *     built from the state so far, since a .dm_91 has to start with one.
 *  2. Messages keep their sequence numbers, since snapshot deltas count messages back. The
 *     gamestate takes the number of the message it replaces.
 *  3. Server command numbers restart at 0 with the gamestate. The client refuses a gap.
 *
 * See demo_cut.h for the clock, the cut window and how each call fails.
 */

// The client's entity ring across its snapshots, as in Q3's client.
#define MAX_PARSE_ENTITIES 2048

// One snapshot as the client keeps it. Its entities are a window of the parser's entity ring, so
// it can be copied whole into the PACKET_BACKUP ring.
typedef struct {
    int valid;
    int snapFlags;
    int serverTime;
    int messageNum;
    int deltaNum;     // the message number of the delta base, -1 for none
    int deltaWireNum; // the byte the file carries: messages back, 0 for a full snapshot
    int areamaskLen;
    byte areamask[MAX_MAP_AREA_BYTES];
    int serverCommandNum;
    demo_playerState_t ps;
    int numEntities;
    int parseEntitiesNum;
} demo_cut_snapshot_t;

typedef struct demo_cut_parser_s demo_cut_parser_t;

#define DEMO_CUT_TOKEN_MAX 3
#define DEMO_CUT_TOKEN_CHARS BIG_INFO_STRING

typedef struct {
    void* user;
    // After a whole gamestate message has been parsed.
    void (*on_gamestate)(demo_cut_parser_t* p, void* user);
    // For every server command, once it is in the parser's config string table. cs_index is -1
    // for anything other than a "cs".
    void (*on_command)(demo_cut_parser_t* p, int seq, const char* text, int cs_index, const char* cs_value, void* user);
    // Once per valid snapshot, after it is stored in the ring.
    void (*on_snapshot)(demo_cut_parser_t* p, const demo_cut_snapshot_t* snap, void* user);
} demo_cut_parser_cb_t;

struct demo_cut_parser_s {
    // Input state, udtBaseParser's _in* members.
    int in_server_message_sequence;
    int in_server_command_sequence;
    int in_reliable_sequence_acknowledge;
    int in_client_num;
    int in_checksum_feed;
    int in_server_time;
    int in_last_snapshot_message_number;
    int in_gamestate_index; // -1 until the first gamestate, then 0
    int in_parse_entities_num;

    char* config_strings[MAX_CONFIGSTRINGS]; // NULL if never set
    demo_entityState_t baselines[MAX_GENTITIES];
    demo_cut_snapshot_t snapshots[PACKET_BACKUP];
    demo_entityState_t parse_entities[MAX_PARSE_ENTITIES];

    // Holds "cs <index> \"<value>\"" while a bcs0/bcs1*/bcs2 chain is put back together. Two
    // maximum-length tokens plus the wrapper fit in three times BIG_INFO_STRING.
    char big_config_string[3 * BIG_INFO_STRING];
    char tokens[DEMO_CUT_TOKEN_MAX][DEMO_CUT_TOKEN_CHARS]; // demo_cut_parse_command_string's

    demo_cut_parser_cb_t cb;

    // Output state, used only while a cut runs.
    int cut_active;
    int cut_start_ms;
    int cut_end_ms;
    int cut_start_seq; // see demo_cut_parser_set_cut
    int out_write_message;
    int out_write_first_message;
    int out_server_command_sequence;
    int out_snapshots_written;
    int out_snapshot_count; // snapshots written, for the caller's stats
    int out_message_count;  // messages written, the gamestate included
    FILE* out_file;
    int out_created; // we created out_path, so a failed cut removes it
    char out_path[1024];
    demo_msg_t out_msg;
    byte out_msg_data[MAX_MSGLEN];

    char err[512];
    int err_set;
};

static void demo_cut_parser_err(demo_cut_parser_t* p, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

static void demo_cut_parser_err(demo_cut_parser_t* p, const char* fmt, ...) {
    if (p->err_set) {
        return; // keep the first, most specific error
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->err, sizeof(p->err), fmt, ap);
    va_end(ap);
    p->err_set = 1;
}

static demo_entityState_t* demo_cut_entity(demo_cut_parser_t* p, int index) {
    return &p->parse_entities[index & (MAX_PARSE_ENTITIES - 1)];
}

static demo_cut_snapshot_t* demo_cut_client_snapshot(demo_cut_parser_t* p, int index) {
    return &p->snapshots[index & PACKET_MASK];
}

// Q3's command tokeniser, enough for "cs" and the bcs0/1/2 chunks of an oversized one. Tokens
// split on whitespace, and a double quote runs to the next one with the quotes dropped.
static int demo_cut_tokenize(const char* text, char tokens[DEMO_CUT_TOKEN_MAX][DEMO_CUT_TOKEN_CHARS]) {
    int count     = 0;
    const char* s = text;

    while (count < DEMO_CUT_TOKEN_MAX) {
        while (*s && (unsigned char)*s <= ' ') {
            s++;
        }
        if (!*s) {
            break;
        }
        int len = 0;
        if (*s == '"') {
            s++;
            while (*s && *s != '"') {
                if (len < DEMO_CUT_TOKEN_CHARS - 1) {
                    tokens[count][len++] = *s;
                }
                s++;
            }
            if (*s == '"') {
                s++;
            }
        } else {
            while (*s && (unsigned char)*s > ' ') {
                if (len < DEMO_CUT_TOKEN_CHARS - 1) {
                    tokens[count][len++] = *s;
                }
                s++;
            }
        }
        tokens[count][len] = '\0';
        count++;
    }
    return count;
}

static int demo_cut_parse_int(const char* s, int* out) {
    char* end = NULL;
    long v;
    if (!s || !*s) {
        return 0;
    }
    v = strtol(s, &end, 10);
    if (end == s || (end && *end != '\0')) {
        return 0;
    }
    *out = (int)v;
    return 1;
}

static void demo_cut_free_config_strings(demo_cut_parser_t* p) {
    for (int i = 0; i < MAX_CONFIGSTRINGS; i++) {
        free(p->config_strings[i]);
        p->config_strings[i] = NULL;
    }
}

static int demo_cut_store_config_string(demo_cut_parser_t* p, int index, const char* value) {
    if (index < 0 || index >= MAX_CONFIGSTRINGS) {
        return 0;
    }
    char* copy = strdup(value ? value : "");
    if (!copy) {
        return 0;
    }
    free(p->config_strings[index]);
    p->config_strings[index] = copy;
    return 1;
}

static demo_cut_parser_t* demo_cut_parser_create(void) {
    demo_cut_parser_t* p = (demo_cut_parser_t*)calloc(1, sizeof(demo_cut_parser_t));
    if (!p) {
        return NULL;
    }
    p->in_server_message_sequence       = -1;
    p->in_server_command_sequence       = -1;
    p->in_reliable_sequence_acknowledge = -1;
    p->in_client_num                    = -1;
    p->in_checksum_feed                 = -1;
    p->in_server_time                   = INT32_MIN;
    p->in_last_snapshot_message_number  = INT32_MIN;
    p->in_gamestate_index               = -1;
    p->cut_start_seq                    = -1;
    return p;
}

static void demo_cut_parser_destroy(demo_cut_parser_t* p) {
    if (!p) {
        return;
    }
    if (p->out_file) {
        fclose(p->out_file);
        p->out_file = NULL;
    }
    demo_cut_free_config_strings(p);
    free(p);
}

// Sets up the one cut a parser can do; call it before the first message. out_path is only created
// at the first message in the window, so a cut that selects nothing leaves no file. No message
// numbered below start_seq can open the window, or pass -1 to go by time alone.
static void demo_cut_parser_set_cut(demo_cut_parser_t* p, int start_ms, int end_ms, int start_seq, const char* out_path) {
    p->cut_active    = 1;
    p->cut_start_ms  = start_ms;
    p->cut_end_ms    = end_ms;
    p->cut_start_seq = start_seq;
    snprintf(p->out_path, sizeof(p->out_path), "%s", out_path);
}

// Clears what a new gamestate makes stale, as UDT's ResetForGamestateMessage does, apart from the
// current message's sequence number. UDT sets that to -1 mid-message, and a cut that opens on this
// message would get a bad header.
static void demo_cut_reset_for_gamestate(demo_cut_parser_t* p) {
    p->in_server_command_sequence       = -1;
    p->in_reliable_sequence_acknowledge = -1;
    p->in_client_num                    = -1;
    p->in_checksum_feed                 = -1;
    p->in_parse_entities_num            = 0;
    p->in_server_time                   = INT32_MIN;
    p->in_last_snapshot_message_number  = INT32_MIN;

    p->out_server_command_sequence = 0;
    p->out_snapshots_written       = 0;

    memset(p->baselines, 0, sizeof(p->baselines));
    memset(p->snapshots, 0, sizeof(p->snapshots));
    demo_cut_free_config_strings(p);
    p->big_config_string[0] = '\0';
}

static int demo_cut_should_write(const demo_cut_parser_t* p) {
    return p->cut_active && p->out_write_message;
}

static void demo_cut_write_gamestate(demo_cut_parser_t* p) {
    static const demo_entityState_t null_state;

    DemoMsg_Init(&p->out_msg, p->out_msg_data, (int)sizeof(p->out_msg_data));

    DemoMsg_WriteLong(&p->out_msg, p->in_reliable_sequence_acknowledge);

    DemoMsg_WriteByte(&p->out_msg, svc_gamestate);
    DemoMsg_WriteLong(&p->out_msg, p->out_server_command_sequence);
    p->out_server_command_sequence++;

    for (int i = 0; i < MAX_CONFIGSTRINGS; i++) {
        const char* cs = p->config_strings[i];
        if (cs == NULL || cs[0] == '\0') {
            continue;
        }
        DemoMsg_WriteByte(&p->out_msg, svc_configstring);
        DemoMsg_WriteShort(&p->out_msg, i);
        DemoMsg_WriteBigString(&p->out_msg, cs);
    }

    for (int i = 0; i < MAX_GENTITIES; i++) {
        const demo_entityState_t* new_state = &p->baselines[i];
        // The engine skips a baseline whose number is 0, as in an unused slot. Every baseline we
        // hold has its index for a number, so comparing with the null state skips the same ones.
        if (memcmp(&null_state, new_state, sizeof(null_state)) == 0) {
            continue;
        }
        DemoMsg_WriteByte(&p->out_msg, svc_baseline);
        DemoMsg_WriteDeltaEntity(&p->out_msg, &null_state, new_state, 1);
    }

    DemoMsg_WriteByte(&p->out_msg, svc_EOF);

    DemoMsg_WriteLong(&p->out_msg, p->in_client_num);
    DemoMsg_WriteLong(&p->out_msg, p->in_checksum_feed);

    DemoMsg_WriteByte(&p->out_msg, svc_EOF);
}

static int demo_cut_flush_message(demo_cut_parser_t* p) {
    const int32_t seq    = (int32_t)p->in_server_message_sequence;
    const int32_t length = (int32_t)p->out_msg.cursize;

    if (p->out_msg.overflowed) {
        demo_cut_parser_err(p, "output message overflowed (%d bytes) at sequence %d", length, seq);
        return 0;
    }
    if (length <= 0 || length > MAX_MSGLEN) {
        demo_cut_parser_err(p, "output message length %d out of range at sequence %d", length, seq);
        return 0;
    }
    if (fwrite(&seq, 4, 1, p->out_file) != 1 || fwrite(&length, 4, 1, p->out_file) != 1 ||
        fwrite(p->out_msg.data, (size_t)length, 1, p->out_file) != 1) {
        demo_cut_parser_err(p, "write error on %s", p->out_path);
        return 0;
    }
    p->out_message_count++;
    return 1;
}

static void demo_cut_write_trailer_and_close(demo_cut_parser_t* p) {
    if (!p->out_file) {
        return;
    }
    const int32_t marker = -1;
    fwrite(&marker, 4, 1, p->out_file);
    fwrite(&marker, 4, 1, p->out_file);
    if (fclose(p->out_file) != 0) {
        demo_cut_parser_err(p, "close error on %s", p->out_path);
    }
    p->out_file = NULL;
}

// UDT's WriteBigConfigStringCommand: a config string too long for one server
// command goes out as a bcs0/bcs1*/bcs2 chain the client reassembles.
static void demo_cut_write_big_config_string_command(demo_cut_parser_t* p, const char* cs_index, const char* cs_data) {
    const unsigned max_length_per_cmd = MAX_STRING_CHARS - 2;
    const unsigned per_cmd_overhead   = 8 + (unsigned)strlen(cs_index);
    const unsigned data_length        = (unsigned)strlen(cs_data);
    unsigned max_data_length;
    unsigned output_chunks = 0;

    if (per_cmd_overhead >= max_length_per_cmd) {
        return; // absurd index length; nothing sane to emit
    }
    max_data_length = max_length_per_cmd - per_cmd_overhead;

    for (unsigned i = 2;; ++i) {
        const unsigned per_cmd_data = (data_length + i - 1) / i;
        if (per_cmd_data + per_cmd_overhead <= max_length_per_cmd) {
            output_chunks = i;
            break;
        }
        if (i > BIG_INFO_STRING) {
            return; // cannot happen for a real config string; do not spin
        }
    }

    unsigned data_offset = 0;
    for (unsigned i = 0; i < output_chunks; ++i) {
        const char* bcs_idx = (i == 0) ? "0" : ((i == output_chunks - 1) ? "2" : "1");
        char chunk[MAX_STRING_CHARS];
        // Sized past MAX_STRING_CHARS so the snprintf below never truncates. The chunk size is
        // picked to fit, and the check after it drops a command that somehow doesn't.
        char command[MAX_STRING_CHARS + 64];
        unsigned take = (bcs_idx[0] == '2') ? (data_length > data_offset ? data_length - data_offset : 0) : max_data_length;

        if (data_offset >= data_length) {
            take = 0;
        } else if (data_offset + take > data_length) {
            take = data_length - data_offset;
        }
        if (take >= sizeof(chunk)) {
            take = sizeof(chunk) - 1;
        }
        memcpy(chunk, cs_data + data_offset, take);
        chunk[take] = '\0';

        snprintf(command, sizeof(command), "bcs%s %s \"%s\"", bcs_idx, cs_index, chunk);
        if (strlen(command) >= MAX_STRING_CHARS) {
            continue; // cannot happen with the chunking above; never emit it if it does
        }

        DemoMsg_WriteByte(&p->out_msg, svc_serverCommand);
        DemoMsg_WriteLong(&p->out_msg, p->out_server_command_sequence);
        DemoMsg_WriteString(&p->out_msg, command);
        p->out_server_command_sequence++;

        data_offset += max_data_length;
    }
}

static int demo_cut_parse_gamestate(demo_cut_parser_t* p, demo_msg_t* msg) {
    static const demo_entityState_t null_state;

    demo_cut_reset_for_gamestate(p);

    p->in_server_command_sequence = DemoMsg_ReadLong(msg);

    for (;;) {
        const int command = DemoMsg_ReadByte(msg);
        if (command == svc_EOF || command == -1) {
            break;
        }
        if (command == svc_configstring) {
            const int index = DemoMsg_ReadShort(msg);
            if (index < 0 || index >= MAX_CONFIGSTRINGS) {
                demo_cut_parser_err(p, "gamestate config string index out of range: %d", index);
                return 0;
            }
            const char* value = DemoMsg_ReadBigString(msg);
            if (!demo_cut_store_config_string(p, index, value)) {
                demo_cut_parser_err(p, "out of memory storing config string %d", index);
                return 0;
            }
        } else if (command == svc_baseline) {
            const int new_index = DemoMsg_ReadBits(msg, GENTITYNUM_BITS);
            if (new_index < 0 || new_index >= MAX_GENTITIES) {
                demo_cut_parser_err(p, "gamestate baseline number out of range: %d", new_index);
                return 0;
            }
            DemoMsg_ReadDeltaEntity(msg, &null_state, &p->baselines[new_index], new_index);
        } else {
            demo_cut_parser_err(p, "unrecognized gamestate command byte: %d", command);
            return 0;
        }
        if (msg->readOverrun) {
            demo_cut_parser_err(p, "truncated gamestate message");
            return 0;
        }
    }

    p->in_client_num    = DemoMsg_ReadLong(msg);
    p->in_checksum_feed = DemoMsg_ReadLong(msg);

    p->in_gamestate_index++;

    if (p->cb.on_gamestate) {
        p->cb.on_gamestate(p, p->cb.user);
    }
    return 1;
}

static int demo_cut_parse_command_string(demo_cut_parser_t* p, demo_msg_t* msg) {
    char (*tokens)[DEMO_CUT_TOKEN_CHARS] = p->tokens;
    // Same size as p->big_config_string, since the bcs2 branch copies that back in here and gcc's
    // format-truncation check (debug builds, -O0) measures against the source buffer.
    char command_string[3 * BIG_INFO_STRING];
    int cs_index         = -1;
    int is_config_string = 0;
    const char* cs_value = NULL;

    const int command_sequence = DemoMsg_ReadLong(msg);
    const char* raw            = DemoMsg_ReadString(msg);

    // Already seen, since the server resends unacknowledged commands. The engine ignores these and
    // so must we, or the renumbered output gets a duplicate sequence number.
    if (p->in_server_command_sequence >= command_sequence) {
        return 1;
    }
    p->in_server_command_sequence = command_sequence;

    snprintf(command_string, sizeof(command_string), "%s", raw);

    for (int pass = 0; pass < 2; pass++) {
        const int token_count = demo_cut_tokenize(command_string, tokens);
        const char* name      = (token_count > 0) ? tokens[0] : "";

        if (token_count == 3 && strcmp(name, "cs") == 0) {
            int index = -1;
            if (demo_cut_parse_int(tokens[1], &index) && index >= 0 && index < MAX_CONFIGSTRINGS) {
                is_config_string = 1;
                cs_index         = index;
                cs_value         = tokens[2];
                if (!demo_cut_store_config_string(p, index, tokens[2])) {
                    demo_cut_parser_err(p, "out of memory storing config string %d", index);
                    return 0;
                }
            }
        } else if (token_count == 3 && strcmp(name, "bcs0") == 0) {
            snprintf(p->big_config_string, sizeof(p->big_config_string), "cs %s \"%s", tokens[1], tokens[2]);
        } else if (token_count == 3 && strcmp(name, "bcs1") == 0) {
            const size_t have = strlen(p->big_config_string);
            snprintf(p->big_config_string + have, sizeof(p->big_config_string) - have, "%s", tokens[2]);
        } else if (token_count == 3 && strcmp(name, "bcs2") == 0) {
            const size_t have = strlen(p->big_config_string);
            snprintf(p->big_config_string + have, sizeof(p->big_config_string) - have, "%s\"", tokens[2]);
            // Tokenise the reassembled "cs <idx> "<value>"" again on the second pass, like UDT's
            // `goto tokenize`. The config string table gets the whole value, and the output splits
            // it up again itself.
            snprintf(command_string, sizeof(command_string), "%s", p->big_config_string);
            continue;
        }
        break;
    }

    if (p->cb.on_command) {
        p->cb.on_command(p, command_sequence, command_string, is_config_string ? cs_index : -1, cs_value, p->cb.user);
    }

    if (demo_cut_should_write(p)) {
        // SV_SendServerCommand sends at most MAX_STRING_CHARS - 2 characters, and a QL client
        // misreads a longer command, so a config string past that goes out as a bcs chain.
        const int length = (int)strlen(command_string);
        if (is_config_string && length > MAX_STRING_CHARS - 2) {
            char idx_text[16];
            snprintf(idx_text, sizeof(idx_text), "%d", cs_index);
            demo_cut_write_big_config_string_command(p, idx_text, p->config_strings[cs_index] ? p->config_strings[cs_index] : "");
        } else if (length <= MAX_STRING_CHARS - 2) {
            DemoMsg_WriteByte(&p->out_msg, svc_serverCommand);
            DemoMsg_WriteLong(&p->out_msg, p->out_server_command_sequence);
            DemoMsg_WriteString(&p->out_msg, command_string);
            p->out_server_command_sequence++;
        } else {
            // Too long and not a config string, so there's nothing legal to emit. A no-op keeps the
            // stream in step.
            DemoMsg_WriteByte(&p->out_msg, svc_nop);
        }
    }
    return 1;
}

static int demo_cut_delta_entity(demo_cut_parser_t* p, demo_msg_t* msg, demo_cut_snapshot_t* frame, int newnum,
                                 const demo_entityState_t* old, int unchanged) {
    demo_entityState_t* state = demo_cut_entity(p, p->in_parse_entities_num);

    if (unchanged) {
        *state = *old;
    } else {
        DemoMsg_ReadDeltaEntity(msg, old, state, newnum);
        if (msg->readOverrun) {
            demo_cut_parser_err(p, "truncated entity delta (entity %d)", newnum);
            return 0;
        }
    }

    if (state->number == ENTITYNUM_NONE) {
        return 1; // removed by the delta, so left out of the frame
    }

    p->in_parse_entities_num++;
    frame->numEntities++;
    return 1;
}

static int demo_cut_parse_packet_entities(demo_cut_parser_t* p, demo_msg_t* msg, const demo_cut_snapshot_t* oldframe,
                                          demo_cut_snapshot_t* newframe) {
    int oldnum, newnum;
    int oldindex                       = 0;
    const demo_entityState_t* oldstate = NULL;
    int guard                          = 0;

    newframe->parseEntitiesNum = p->in_parse_entities_num;
    newframe->numEntities      = 0;

    if (!oldframe || oldindex >= oldframe->numEntities) {
        oldnum = 99999;
    } else {
        oldstate = demo_cut_entity(p, oldframe->parseEntitiesNum + oldindex);
        oldnum   = oldstate->number;
    }

    for (;;) {
        // A truncated or garbled message makes the reader return the same value forever. No real
        // snapshot names more than MAX_GENTITIES entities, so past that it's corrupt.
        if (++guard > MAX_GENTITIES + 1) {
            demo_cut_parser_err(p, "packet entities did not terminate (message %d)", p->in_server_message_sequence);
            return 0;
        }
        newnum = DemoMsg_ReadBits(msg, GENTITYNUM_BITS);
        if (newnum == ENTITYNUM_NONE) {
            break;
        }
        if (msg->readOverrun) {
            demo_cut_parser_err(p, "truncated packet entities (message %d)", p->in_server_message_sequence);
            return 0;
        }

        while (oldnum < newnum) {
            if (!demo_cut_delta_entity(p, msg, newframe, oldnum, oldstate, 1)) {
                return 0;
            }
            oldindex++;
            if (!oldframe || oldindex >= oldframe->numEntities) {
                oldnum = 99999;
            } else {
                oldstate = demo_cut_entity(p, oldframe->parseEntitiesNum + oldindex);
                oldnum   = oldstate->number;
            }
        }

        if (oldnum == newnum) {
            if (!demo_cut_delta_entity(p, msg, newframe, newnum, oldstate, 0)) {
                return 0;
            }
            oldindex++;
            if (!oldframe || oldindex >= oldframe->numEntities) {
                oldnum = 99999;
            } else {
                oldstate = demo_cut_entity(p, oldframe->parseEntitiesNum + oldindex);
                oldnum   = oldstate->number;
            }
            continue;
        }

        if (oldnum > newnum) {
            if (!demo_cut_delta_entity(p, msg, newframe, newnum, &p->baselines[newnum], 0)) {
                return 0;
            }
            continue;
        }
    }

    while (oldnum != 99999) {
        if (!demo_cut_delta_entity(p, msg, newframe, oldnum, oldstate, 1)) {
            return 0;
        }
        oldindex++;
        if (!oldframe || oldindex >= oldframe->numEntities) {
            oldnum = 99999;
        } else {
            oldstate = demo_cut_entity(p, oldframe->parseEntitiesNum + oldindex);
            oldnum   = oldstate->number;
        }
    }

    return 1;
}

static void demo_cut_emit_packet_entities(demo_cut_parser_t* p, const demo_cut_snapshot_t* from, const demo_cut_snapshot_t* to) {
    static const demo_entityState_t null_state;
    int oldindex = 0, newindex = 0;
    int oldnum, newnum;
    const demo_entityState_t* oldent = NULL;
    const demo_entityState_t* newent = NULL;
    const int from_num_entities      = from ? from->numEntities : 0;

    while (newindex < to->numEntities || oldindex < from_num_entities) {
        if (newindex >= to->numEntities) {
            newnum = 9999;
        } else {
            newent = demo_cut_entity(p, to->parseEntitiesNum + newindex);
            newnum = newent->number;
        }

        if (oldindex >= from_num_entities) {
            oldnum = 9999;
        } else {
            oldent = demo_cut_entity(p, from->parseEntitiesNum + oldindex);
            oldnum = oldent->number;
        }

        if (newnum == oldnum) {
            DemoMsg_WriteDeltaEntity(&p->out_msg, oldent, newent, 0);
            oldindex++;
            newindex++;
            continue;
        }
        if (newnum < oldnum) {
            const demo_entityState_t* baseline = (newnum >= 0 && newnum < MAX_GENTITIES)
                                                     ? &p->baselines[newnum]
                                                     : &null_state;
            DemoMsg_WriteDeltaEntity(&p->out_msg, baseline, newent, 1);
            newindex++;
            continue;
        }
        // newnum > oldnum: the old entity is gone from this frame.
        DemoMsg_WriteDeltaEntity(&p->out_msg, oldent, NULL, 1);
        oldindex++;
    }

    DemoMsg_WriteBits(&p->out_msg, ENTITYNUM_NONE, GENTITYNUM_BITS);
}

static int demo_cut_parse_snapshot(demo_cut_parser_t* p, demo_msg_t* msg) {
    demo_cut_snapshot_t new_snap;
    const demo_cut_snapshot_t* old_snap = NULL;
    int delta_num;

    memset(&new_snap, 0, sizeof(new_snap));

    p->in_server_time = DemoMsg_ReadLong(msg);

    new_snap.serverCommandNum = p->in_server_command_sequence;
    new_snap.serverTime       = p->in_server_time;
    new_snap.messageNum       = p->in_server_message_sequence;

    delta_num             = DemoMsg_ReadByte(msg);
    new_snap.deltaWireNum = delta_num;
    new_snap.deltaNum     = delta_num ? (new_snap.messageNum - delta_num) : -1;
    new_snap.snapFlags    = DemoMsg_ReadByte(msg);

    if (new_snap.deltaNum <= 0) {
        new_snap.valid = 1; // uncompressed frame
        old_snap       = NULL;
    } else {
        const demo_cut_snapshot_t* candidate = demo_cut_client_snapshot(p, new_snap.deltaNum);
        old_snap                             = candidate;
        // A real server never deltas from 29 or more frames back. From 32 the slot is the one
        // this frame goes into, and the cut would encode the frame against itself.
        if (delta_num < PACKET_BACKUP && candidate->valid && candidate->messageNum == new_snap.deltaNum &&
            p->in_parse_entities_num - candidate->parseEntitiesNum <= MAX_PARSE_ENTITIES - 128) {
            new_snap.valid = 1;
        }
        // Otherwise it stays invalid, like in the engine. We still read the whole message below
        // to keep the bitstream in sync.
    }

    {
        const int area_mask_length = DemoMsg_ReadByte(msg);
        if (area_mask_length < 0 || area_mask_length > (int)sizeof(new_snap.areamask)) {
            demo_cut_parser_err(p, "invalid areamask size %d (message %d)", area_mask_length, new_snap.messageNum);
            return 0;
        }
        new_snap.areamaskLen = area_mask_length;
        DemoMsg_ReadData(msg, new_snap.areamask, area_mask_length);
    }

    DemoMsg_ReadDeltaPlayerstate(msg, old_snap ? &old_snap->ps : NULL, &new_snap.ps);
    if (msg->readOverrun) {
        demo_cut_parser_err(p, "truncated playerstate (message %d)", new_snap.messageNum);
        return 0;
    }

    // old_snap goes through even when it failed the validity test, as in the engine. The bitstream
    // is self-describing, so it only decides which entities carry over and doesn't change how
    // many bits we read. Passing NULL would build different frames from the engine's.
    if (!demo_cut_parse_packet_entities(p, msg, old_snap, &new_snap)) {
        return 0;
    }

    // Did we write enough snapshots already? If the delta base isn't in the output, send this one
    // in full, or the client drops the frame ("Delta frame too old").
    if (p->out_snapshots_written < delta_num) {
        delta_num = 0;
        old_snap  = NULL;
    }

    // A big frame delta'd from far back can wrap the entity ring onto the old frame's entities.
    // The parse above read each one before it was overwritten, but encoding against them now
    // would use the new frame's data, so this one goes out in full.
    if (old_snap && p->in_parse_entities_num - old_snap->parseEntitiesNum >= MAX_PARSE_ENTITIES) {
        delta_num = 0;
        old_snap  = NULL;
    }

    if (!new_snap.valid) {
        return 1;
    }

    *demo_cut_client_snapshot(p, new_snap.messageNum) = new_snap;

    if (new_snap.messageNum == p->in_last_snapshot_message_number) {
        return 1; // don't report or write the same snapshot twice
    }
    p->in_last_snapshot_message_number = new_snap.messageNum;

    if (p->cb.on_snapshot) {
        p->cb.on_snapshot(p, demo_cut_client_snapshot(p, new_snap.messageNum), p->cb.user);
    }

    if (demo_cut_should_write(p)) {
        const demo_cut_snapshot_t* stored = demo_cut_client_snapshot(p, new_snap.messageNum);
        DemoMsg_WriteByte(&p->out_msg, svc_snapshot);
        DemoMsg_WriteLong(&p->out_msg, stored->serverTime);
        DemoMsg_WriteByte(&p->out_msg, delta_num);
        DemoMsg_WriteByte(&p->out_msg, stored->snapFlags);
        DemoMsg_WriteByte(&p->out_msg, stored->areamaskLen);
        DemoMsg_WriteData(&p->out_msg, stored->areamask, stored->areamaskLen);
        // A full snapshot writes clientNum even when it's 0. A reader that starts a blank
        // playerState from the gamestate's clientNum would otherwise put a POV of player 0 in the
        // recorder's slot. The engine reads the same value either way.
        static const demo_playerState_t keyframe_base = {.clientNum = -1};
        DemoMsg_WriteDeltaPlayerstate(&p->out_msg, old_snap ? &old_snap->ps : &keyframe_base, &stored->ps);
        demo_cut_emit_packet_entities(p, delta_num ? old_snap : NULL, stored);
        p->out_snapshots_written++;
        p->out_snapshot_count++;
    }

    return 1;
}

// Feeds one block's payload, with seq from the block's header. Returns 1 to go on, 0 once the cut
// has finished, and -1 on error, with the reason in p->err.
static int demo_cut_parser_parse_message(demo_cut_parser_t* p, const byte* data, int len, int seq) {
    demo_msg_t msg;
    int cut_ended_here = 0;

    p->in_server_message_sequence = seq;

    DemoMsg_Init(&msg, (byte*)data, len);
    msg.cursize = len;
    DemoMsg_BeginReading(&msg);

    DemoMsg_Init(&p->out_msg, p->out_msg_data, (int)sizeof(p->out_msg_data));

    p->in_reliable_sequence_acknowledge = DemoMsg_ReadLong(&msg);
    if (demo_cut_should_write(p)) {
        DemoMsg_WriteLong(&p->out_msg, p->in_reliable_sequence_acknowledge);
    }

    for (;;) {
        if (msg.readcount > msg.cursize) {
            demo_cut_parser_err(p, "read past the end of message %d", seq);
            return -1;
        }
        if (msg.readcount == msg.cursize) {
            break;
        }

        const int command = DemoMsg_ReadByte(&msg);
        if (command == svc_EOF || command == -1) {
            break;
        }

        switch (command) {
        case svc_nop:
            if (demo_cut_should_write(p)) {
                DemoMsg_WriteByte(&p->out_msg, svc_nop);
            }
            break;
        case svc_serverCommand:
            if (!demo_cut_parse_command_string(p, &msg)) {
                return -1;
            }
            break;
        case svc_gamestate:
            if (p->out_write_message) {
                // A second gamestate restarts the clock and all state, so it ends the cut. UDT
                // stops writing here without a trailer, and the engine never sees that demo end,
                // so we close the file properly. Our own captures only ever hold one gamestate,
                // so only a hand-recovered file gets here.
                demo_cut_write_trailer_and_close(p);
                p->out_write_message       = 0;
                p->out_write_first_message = 0;
                p->cut_active              = 0;
                cut_ended_here             = 1;
            }
            if (!demo_cut_parse_gamestate(p, &msg)) {
                return -1;
            }
            break;
        case svc_snapshot:
            if (!demo_cut_parse_snapshot(p, &msg)) {
                return -1;
            }
            break;
        default:
            demo_cut_parser_err(p, "unrecognized server message command byte %d in message %d", command, seq);
            return -1;
        }

        if (msg.readOverrun) {
            demo_cut_parser_err(p, "truncated message %d", seq);
            return -1;
        }
    }

    if (demo_cut_should_write(p)) {
        DemoMsg_WriteByte(&p->out_msg, svc_EOF);
    }

    // The window test, at the end of the message and against its own server time (rule 1).
    if (p->cut_active) {
        const int game_time = p->in_server_time;

        // start_seq only applies to the opening edge. A capture that starts at a map change can
        // open with a stretch on the previous map's clock whose times overlap the window, and
        // time alone would open the cut there. Block sequence numbers only go up through the
        // file, so they can tell the two apart.
        if (p->in_gamestate_index == 0 && !p->out_write_message && game_time >= p->cut_start_ms &&
            game_time <= p->cut_end_ms && (p->cut_start_seq < 0 || seq >= p->cut_start_seq)) {
            p->out_write_message       = 1;
            p->out_write_first_message = 1;
        } else if ((p->in_gamestate_index == 0 && p->out_write_message && game_time > p->cut_end_ms) ||
                   (p->in_gamestate_index > 0 && p->out_write_message)) {
            demo_cut_write_trailer_and_close(p);
            p->out_write_message       = 0;
            p->out_write_first_message = 0;
            p->cut_active              = 0;
            return p->err_set ? -1 : 0; // the only cut is done: stop parsing
        }
    }

    if (p->out_write_first_message) {
        p->out_file = fopen(p->out_path, "wb");
        if (!p->out_file) {
            demo_cut_parser_err(p, "cannot create %s", p->out_path);
            return -1;
        }
        p->out_created = 1;
        demo_cut_write_gamestate(p);
        if (!demo_cut_flush_message(p)) {
            return -1;
        }
        p->out_write_first_message = 0;
    } else if (p->out_write_message) {
        if (!demo_cut_flush_message(p)) {
            return -1;
        }
    }

    return cut_ended_here ? 0 : 1;
}

// Closes a cut in progress with its trailer. Safe to call at any time.
static void demo_cut_parser_finish(demo_cut_parser_t* p) {
    if (p->cut_active && p->out_write_message) {
        demo_cut_write_trailer_and_close(p);
        p->out_write_message       = 0;
        p->out_write_first_message = 0;
    }
    if (p->out_file) {
        fclose(p->out_file);
        p->out_file = NULL;
    }
}

typedef struct {
    demo_cut_scan_t* scan;
    int arm_seq;

    int have_first;
    int pending_live;
    int seen_arm;

    // Block sequence and server time of the first snapshot in the current clock epoch. Reset at
    // every backward clock jump, so they hold arm_ms's epoch when arm_ms is found.
    int epoch_seq;
    int epoch_ms;

    // Current block, set by the walker before each message so the snapshot
    // callback can stamp an index row with it.
    long long cur_off;
    int cur_len;
    int cur_seq;

    // DemoCut_Index only.
    int collect_rows;
    demo_cut_snap_t* rows;
    int row_count;
    int row_cap;
    int oom;
} demo_cut_scan_state_t;

static void demo_cut_err(char* err_buf, int err_buf_len, const char* fmt, ...) {
    if (!err_buf || err_buf_len <= 0) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err_buf, (size_t)err_buf_len, fmt, ap);
    va_end(ap);
}

// 1 when a config string holds exactly "\time\0", QL's marker for a match in progress. See
// CS_WARMUP in engine/shared.h.
static int demo_cut_cs_time_is_match_live(const char* cs) {
    static const char key[] = "\\time\\";
    if (cs == NULL) {
        return 0;
    }
    const char* p = strstr(cs, key);
    if (p == NULL) {
        return 0;
    }
    p += sizeof(key) - 1;
    return (p[0] == '0' && (p[1] == '\0' || p[1] == '\\')) ? 1 : 0;
}

static int demo_cut_rows_add(demo_cut_scan_state_t* st, long long off, int t, int len, int delta) {
    if (st->oom) {
        return 0;
    }
    if (st->row_count == st->row_cap) {
        // ~40 Hz snapshots, so 4096 rows is roughly the first 100 seconds; a
        // long match doubles a handful of times and stops there.
        const int new_cap          = (st->row_cap == 0) ? 4096 : (st->row_cap * 2);
        demo_cut_snap_t* const buf = (demo_cut_snap_t*)realloc(st->rows, (size_t)new_cap * sizeof(demo_cut_snap_t));
        if (buf == NULL) {
            st->oom = 1;
            return 0;
        }
        st->rows    = buf;
        st->row_cap = new_cap;
    }
    demo_cut_snap_t* const row = &st->rows[st->row_count++];
    row->off                   = off;
    row->t                     = t;
    row->len                   = len;
    row->delta                 = delta;
    return 1;
}

static void demo_cut_on_gamestate(demo_cut_parser_t* p, void* user) {
    demo_cut_scan_state_t* st = (demo_cut_scan_state_t*)user;
    st->scan->gamestate_count++;
    if (st->scan->gamestate_count == 1) {
        st->scan->client_num     = p->in_client_num;
        st->scan->gamestate_live = demo_cut_cs_time_is_match_live(p->config_strings[CS_WARMUP]);
    }
}

static void demo_cut_on_command(demo_cut_parser_t* p, int seq, const char* text, int cs_index, const char* cs_value,
                                void* user) {
    demo_cut_scan_state_t* st = (demo_cut_scan_state_t*)user;
    (void)seq;
    (void)text;

    if (p->in_gamestate_index != 0) {
        return; // past the leading gamestate: a different clock entirely
    }
    if (cs_index != CS_WARMUP || st->scan->live_ms >= 0) {
        return;
    }
    if (st->arm_seq < 0 || st->cur_seq < st->arm_seq) {
        return;
    }
    if (demo_cut_cs_time_is_match_live(cs_value)) {
        // Commands come before the snapshot in a server message, so this update already applies
        // to this message's snapshot, and that's the time we report.
        st->pending_live = 1;
    }
}

static void demo_cut_on_snapshot(demo_cut_parser_t* p, const demo_cut_snapshot_t* snap, void* user) {
    demo_cut_scan_state_t* st = (demo_cut_scan_state_t*)user;
    demo_cut_scan_t* s        = st->scan;
    const int t               = snap->serverTime;

    if (p->in_gamestate_index != 0) {
        return; // only gamestate 0 contributes times
    }

    if (!st->have_first) {
        s->first_ms    = t;
        st->have_first = 1;
        st->epoch_seq  = st->cur_seq;
        st->epoch_ms   = t;
    } else if (t < s->last_ms) {
        st->epoch_seq = st->cur_seq; // a new clock epoch starts on this snapshot
        st->epoch_ms  = t;
        s->clock_resets++;
        // With arm_ms set, this jump is inside the range a cut would select from. A jump before
        // arm_ms is in stale data the cut drops anyway, so it doesn't count.
        if (s->arm_ms >= 0) {
            s->clock_resets_since_arm++;
        }
        // The same for a cut from live_ms.
        if (s->live_ms >= 0) {
            s->clock_resets_since_live++;
        }
    }
    s->last_ms = t;
    s->snapshot_count++;

    if (s->arm_ms < 0 && st->arm_seq >= 0 && st->cur_seq >= st->arm_seq) {
        s->arm_ms            = t;
        s->arm_epoch_seq     = st->epoch_seq;
        s->arm_epoch_firstms = st->epoch_ms;
    }
    if (st->pending_live && s->live_ms < 0) {
        s->live_ms       = t;
        s->live_seq      = st->cur_seq;
        st->pending_live = 0;
    }

    if (st->collect_rows) {
        demo_cut_rows_add(st, st->cur_off, t, st->cur_len, snap->deltaWireNum);
    }
}

// A non-zero collect_rows keeps the per-snapshot index rows.
static int demo_cut_walk(const char* who, const char* in_path, long long max_bytes, int arm_seq, demo_cut_scan_t* out,
                         demo_cut_scan_state_t* st, int collect_rows, demo_cut_parser_t* parser,
                         char* err_buf, int err_buf_len) {
    FILE* fp           = NULL;
    byte* buffer       = NULL;
    long long file_pos = 0;
    int rc             = 0;

    if (err_buf && err_buf_len > 0) {
        err_buf[0] = '\0';
    }

    memset(out, 0, sizeof(*out));
    out->first_ms                = -1;
    out->last_ms                 = -1;
    out->arm_ms                  = -1;
    out->live_ms                 = -1;
    out->live_seq                = -1;
    out->arm_epoch_seq           = -1;
    out->arm_epoch_firstms       = -1;
    out->client_num              = -1;
    out->clock_resets_since_arm  = (arm_seq >= 0) ? 0 : -1;
    out->clock_resets_since_live = (arm_seq >= 0) ? 0 : -1;

    memset(st, 0, sizeof(*st));
    st->scan         = out;
    st->arm_seq      = arm_seq;
    st->cur_seq      = -1;
    st->collect_rows = collect_rows;

    fp = fopen(in_path, "rb");
    if (fp == NULL && max_bytes >= 0) {
        // A capture still recording is read as "<name>.part", and the writer renames it to
        // <name> when it ends.
        char final[1024];
        const size_t n = strlen(in_path);
        if (n > 5 && n - 5 < sizeof(final) && !strcmp(in_path + n - 5, ".part")) {
            memcpy(final, in_path, n - 5);
            final[n - 5] = '\0';
            fp           = fopen(final, "rb");
        }
    }
    if (fp == NULL) {
        demo_cut_err(err_buf, err_buf_len, "%s: cannot open %s", who, in_path);
        return 1;
    }

    buffer = (byte*)malloc(MAX_MSGLEN);
    if (buffer == NULL) {
        fclose(fp);
        demo_cut_err(err_buf, err_buf_len, "%s: out of memory", who);
        return 1;
    }

    parser->cb.user         = st;
    parser->cb.on_gamestate = demo_cut_on_gamestate;
    parser->cb.on_command   = demo_cut_on_command;
    parser->cb.on_snapshot  = demo_cut_on_snapshot;

    for (;;) {
        const long long msg_off = file_pos;
        int32_t header[2];

        if (max_bytes >= 0 && msg_off + 8 > max_bytes) {
            break; // the limit ends the file here, like a short read
        }
        if (fread(header, sizeof(int32_t), 2, fp) != 2) {
            break; // clean end of file, or a capture truncated by a crash
        }
        if (header[0] == -1 && header[1] == -1) {
            break; // the writer's explicit end-of-demo marker
        }
        if (header[0] == 0 && header[1] == 0) {
            break; // zeros, as a file can end after a power cut: keep what we have
        }
        const int seq = (int)header[0];
        const int len = (int)header[1];
        if (len <= 0 || len > MAX_MSGLEN) {
            demo_cut_err(err_buf, err_buf_len, "%s: bad block length %d at message %d in %s", who, len,
                         out->message_count, in_path);
            rc = 1;
            break;
        }
        if (max_bytes >= 0 && msg_off + 8 + len > max_bytes) {
            break;
        }
        if (fread(buffer, 1, (size_t)len, fp) != (size_t)len) {
            break; // truncated tail: keep whatever we parsed up to here
        }
        file_pos = msg_off + 8 + (long long)len;

        st->cur_off = msg_off;
        st->cur_len = len;
        st->cur_seq = seq;

        const int step = demo_cut_parser_parse_message(parser, buffer, len, seq);
        out->message_count++;
        if (step < 0) {
            demo_cut_err(err_buf, err_buf_len, "%s: %s (message %d of %s)", who,
                         parser->err_set ? parser->err : "parse error", out->message_count, in_path);
            rc = 1;
            break;
        }
        if (st->oom) {
            demo_cut_err(err_buf, err_buf_len, "%s: out of memory collecting snapshot %d of %s", who,
                         out->snapshot_count, in_path);
            rc = 1;
            break;
        }
        if (step == 0) {
            break; // the cut finished; nothing past here is wanted
        }
    }

    demo_cut_parser_finish(parser);
    if (rc == 0 && parser->err_set) {
        demo_cut_err(err_buf, err_buf_len, "%s: %s", who, parser->err);
        rc = 1;
    }

    free(buffer);
    fclose(fp);
    return rc;
}

static int demo_cut_scan_common(const char* who, const char* in_path, long long max_bytes, int arm_seq, demo_cut_scan_t* out,
                                demo_cut_scan_state_t* st, int collect_rows, char* err_buf, int err_buf_len) {
    memset(st, 0, sizeof(*st));
    if (in_path == NULL || out == NULL) {
        demo_cut_err(err_buf, err_buf_len, "%s: NULL argument", who);
        return 1;
    }

    demo_cut_parser_t* parser = demo_cut_parser_create();
    if (parser == NULL) {
        demo_cut_err(err_buf, err_buf_len, "%s: out of memory", who);
        return 1;
    }

    int rc = demo_cut_walk(who, in_path, max_bytes, arm_seq, out, st, collect_rows, parser, err_buf, err_buf_len);
    demo_cut_parser_destroy(parser);

    if (rc == 0 && out->snapshot_count == 0) {
        demo_cut_err(err_buf, err_buf_len, "%s: no snapshot found in %s (%d messages)", who, in_path,
                     out->message_count);
        rc = 1;
    }
    return rc;
}

int DemoCut_Scan(const char* in_path, long long max_bytes, int arm_seq, demo_cut_scan_t* out, char* err_buf,
                 int err_buf_len) {
    demo_cut_scan_state_t st;
    const int rc = demo_cut_scan_common("demo_scan", in_path, max_bytes, arm_seq, out, &st, 0, err_buf, err_buf_len);
    free(st.rows);
    return rc;
}

int DemoCut_Index(const char* in_path, demo_cut_index_t* out, char* err_buf, int err_buf_len) {
    demo_cut_scan_state_t st;

    if (err_buf && err_buf_len > 0) {
        err_buf[0] = '\0';
    }
    if (out == NULL) {
        demo_cut_err(err_buf, err_buf_len, "demo_index: NULL argument");
        return 1;
    }
    memset(out, 0, sizeof(*out));

    // arm_seq is -1. arm_ms/live_ms only make sense on a raw capture, and we only index finished
    // files.
    const int rc = demo_cut_scan_common("demo_index", in_path, -1, -1, &out->scan, &st, 1, err_buf, err_buf_len);
    if (rc != 0) {
        free(st.rows);
        memset(out, 0, sizeof(*out));
        return rc;
    }

    out->snaps         = st.rows;
    out->count         = st.row_count;
    out->delta_unknown = 0;

    // The rows and snapshot_count come off the same callback, so this only trips if a code change
    // breaks that. It stops a short index from being published.
    if (out->count != out->scan.snapshot_count) {
        demo_cut_err(err_buf, err_buf_len, "demo_index: collected %d row(s) but counted %d snapshot(s) in %s",
                     out->count, out->scan.snapshot_count, in_path);
        DemoCut_FreeIndex(out);
        return 1;
    }
    return 0;
}

void DemoCut_FreeIndex(demo_cut_index_t* out) {
    if (out == NULL) {
        return;
    }
    free(out->snaps);
    out->snaps = NULL;
    out->count = 0;
}

int DemoCut_Cut(const char* in_path, long long max_bytes, const char* out_path, int start_ms, int end_ms,
                int start_seq, char* err_buf, int err_buf_len) {
    if (err_buf && err_buf_len > 0) {
        err_buf[0] = '\0';
    }
    if (in_path == NULL || out_path == NULL) {
        demo_cut_err(err_buf, err_buf_len, "demo_cut: NULL argument");
        return 1;
    }

    // This catches end_ms = -1; see demo_cut.h.
    if (start_ms >= end_ms) {
        demo_cut_err(err_buf, err_buf_len,
                     "demo_cut: start_ms (%d) must be less than end_ms (%d); to cut to the end, pass the "
                     "file's last_ms or INT32_MAX",
                     start_ms, end_ms);
        return 1;
    }

    demo_cut_parser_t* parser = demo_cut_parser_create();
    if (parser == NULL) {
        demo_cut_err(err_buf, err_buf_len, "demo_cut: out of memory");
        return 1;
    }
    if (strlen(out_path) >= sizeof(parser->out_path)) {
        demo_cut_parser_destroy(parser);
        demo_cut_err(err_buf, err_buf_len, "demo_cut: output path too long: %s", out_path);
        return 1;
    }
    demo_cut_parser_set_cut(parser, start_ms, end_ms, start_seq, out_path);

    demo_cut_scan_t scan;
    demo_cut_scan_state_t st;
    int rc                  = demo_cut_walk("demo_cut", in_path, max_bytes, -1, &scan, &st, 0, parser, err_buf, err_buf_len);
    const int out_messages  = parser->out_message_count;
    const int out_snapshots = parser->out_snapshot_count;
    const int out_created   = parser->out_created;
    free(st.rows);
    demo_cut_parser_destroy(parser);

    if (rc == 0 && out_messages == 0) {
        demo_cut_err(err_buf, err_buf_len,
                     "demo_cut: window [%d,%d] (from seq %d) selected no message of %s (its own range is "
                     "[%d,%d], %d snapshot(s), %d gamestate(s))",
                     start_ms, end_ms, start_seq, in_path, scan.first_ms, scan.last_ms, scan.snapshot_count,
                     scan.gamestate_count);
        rc = 1;
    } else if (rc == 0 && out_snapshots == 0) {
        // The engine opens a gamestate with nothing after it and sits there forever, so this is a
        // failed cut.
        demo_cut_err(err_buf, err_buf_len,
                     "demo_cut: window [%d,%d] (from seq %d) of %s produced a gamestate but no snapshot",
                     start_ms, end_ms, start_seq, in_path);
        rc = 1;
    }
    if (rc != 0 && out_created) {
        remove(out_path);
    }
    return rc;
}
