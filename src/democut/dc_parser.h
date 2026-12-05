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

// Message-level parser for .dm_91, plus the re-encoder the cut needs. It's a port of
// uberdemotools' udtBaseParser, which is id Tech 3's CL_Parse* with an output side. Keep the
// order of operations: it decides which messages a cut keeps. See dc_parser.c.
//
// The id Tech 3 code this derives from is GPL version 2 or later.

#ifndef DC_PARSER_H
#define DC_PARSER_H

#include <stdio.h>

#include "dc_msg.h"
#include "dc_protocol.h"

typedef struct dc_parser_s dc_parser_t;

#define DC_TOKEN_MAX   3
#define DC_TOKEN_CHARS DC_BIG_INFO_STRING

typedef struct {
    void *user;
    // Fired after a complete gamestate message has been parsed.
    void (*on_gamestate)(dc_parser_t *p, void *user);
    // Fired for every server command, after it has been applied to the parser's
    // config string table. csIndex is -1 for anything that is not a "cs".
    void (*on_command)(dc_parser_t *p, int seq, const char *text, int csIndex, const char *csValue, void *user);
    // Fired once per valid snapshot, after it has been stored in the ring.
    void (*on_snapshot)(dc_parser_t *p, const dc_snapshot_t *snap, void *user);
} dc_parser_cb_t;

struct dc_parser_s {
    // Input state, the same as udtBaseParser's _in* members.
    int inServerMessageSequence;
    int inServerCommandSequence;
    int inReliableSequenceAcknowledge;
    int inClientNum;
    int inChecksumFeed;
    int inServerTime;
    int inLastSnapshotMessageNumber;
    int inGameStateIndex; // -1 until the first gamestate; 0 for the first
    int inParseEntitiesNum;

    char *configStrings[DC_MAX_CONFIGSTRINGS]; // NULL = never set
    dc_entityState_t baselines[DC_MAX_GENTITIES];
    dc_snapshot_t snapshots[DC_PACKET_BACKUP];
    dc_entityState_t parseEntities[DC_MAX_PARSE_ENTITIES];

    // Holds "cs <index> \"<value>\"" while we put a bcs0/bcs1*/bcs2 chain back together. Three
    // times BIG_INFO_STRING, so two maximum-length tokens plus the wrapper fit.
    char bigConfigString[3 * DC_BIG_INFO_STRING];
    char tokens[DC_TOKEN_MAX][DC_TOKEN_CHARS]; // dc_parse_command_string's

    dc_parser_cb_t cb;

    // Output state, only used while a cut is running.
    int cutActive;
    int cutStartMs;
    int cutEndMs;
    // Lowest block sequence number the window may open on, or -1 to go by time alone. See
    // dc_parser_set_cut.
    int cutStartSeq;
    int outWriteMessage;
    int outWriteFirstMessage;
    int outServerCommandSequence;
    int outSnapshotsWritten;
    int outSnapshotCount;  // snapshots actually emitted, for the caller's stats
    int outMessageCount;   // messages actually emitted, gamestate included
    FILE *outFile;
    int outCreated; // we created outPath, so a failed cut removes it
    char outPath[1024];
    dc_msg_t outMsg;
    dc_byte outMsgData[DC_MAX_MSGLEN];

    char err[512];
    int errSet;
};

dc_parser_t *dc_parser_create(void);
void dc_parser_destroy(dc_parser_t *p);

// Sets up the one cut this parser can do. Call it before the first message. Like UDT, we only
// create out_path at the first in-window message, so a cut that selects nothing leaves no file.
//
// No message with a block sequence number below start_seq can open the window, whatever its
// server time. Pass -1 to go by time alone. See demo_cut() in democut.h.
void dc_parser_set_cut(dc_parser_t *p, int start_ms, int end_ms, int start_seq, const char *out_path);

// Feeds one length-prefixed block's payload. seq is the block's own sequence
// number from the .dm_91 framing.
// Returns 1 to keep going, 0 when parsing should stop (the cut finished), -1 on
// error (p->err holds why).
int dc_parser_parse_message(dc_parser_t *p, const dc_byte *data, int len, int seq);

// Closes an in-progress cut properly (trailer + close). Safe to call always.
void dc_parser_finish(dc_parser_t *p);

#endif /* DC_PARSER_H */
