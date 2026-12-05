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

#ifndef INPUT_WATCH_H
#define INPUT_WATCH_H

/*
 * Counts what each client's commands say about the client that sent them.
 *
 * A client sends one command per frame it draws, stamped with its own clock, and the engine
 * throws resent copies away before the game module sees them. So the commands in one second of
 * that clock are the client's frame rate. The stock client stops at com_maxfps 250, which
 * measures as 248 a second with no second over 266. A client patched past that sends more.
 *
 * The same clock against the server's shows a client running time fast, and every command
 * carries the field of view, which the stock client holds to 130.
 *
 * A lag switch holds a client's packets back, so the server hears nothing and then a burst. A
 * silence of 250 ms or more is counted as a stall. Packet loss on a bad link looks the same.
 *
 * Four limits are judged here: qlx_maxClientFps, qlx_maxClientTimeRatio, qlx_maxClientFov and
 * qlx_maxClientStalls. Going over one prints a console line and reports it to the caller.
 * Nothing here acts on it. Bots are counted but not judged.
 *
 * Movement values other than 0, 64 and 127 and button bits the game has no use for are counted
 * and never judged. A keyboard sends an in-between movement value on about one command in
 * five thousand, as a key goes down or up part-way through a frame. A stick sends them all
 * the time.
 *
 * Game thread only.
 */

// The gap between two commands in ms. The last bucket is everything longer.
#define INPUT_GAP_BUCKETS 18

typedef enum {
    INPUT_ANOMALY_NONE,
    INPUT_ANOMALY_FPS,
    INPUT_ANOMALY_TIME,
    INPUT_ANOMALY_FOV,
    INPUT_ANOMALY_LAG,
} input_anomaly_kind_t;

typedef struct {
    input_anomaly_kind_t kind;
    double value;
    double limit;
} input_anomaly_t;

typedef struct {
    unsigned commands;
    unsigned packets;
    int rate;          // commands in the last whole second of the client's clock
    int peak;          // the most in any one second
    int packet_rate;   // packets in that same last second
    int over_seconds;  // seconds over qlx_maxClientFps, with its margin
    double time_ratio; // client clock against server clock over the last window; 0 before one ends
    double time_ratio_peak;
    int lead; // ms the newest command's time is ahead of the server's
    int lead_peak;
    unsigned ahead;  // commands more than 200 ms ahead, where the game module pins them
    unsigned behind; // commands more than 1000 ms behind
    int fov_min;
    int fov_max;
    unsigned gaps[INPUT_GAP_BUCKETS];
    unsigned stalls;      // silences of 250 ms or more between two packets
    int stall_longest;    // ms
    int stalls_minute;    // stalls in the last whole minute
    int burst_peak;       // the most commands run in one server frame
    unsigned odd_moves;   // commands with a movement value other than 0, 64 or 127 either way
    unsigned odd_buttons; // commands with a button bit set that the game doesn't define
} input_stats_t;

void InputWatch_Init(void);

// Once per server frame, before any command. Notes a frame the server itself was late for, so
// the silence it caused isn't counted against every client.
void InputWatch_Frame(void);

// For the command the game module is about to run. Returns 1 with *anomaly filled when a limit
// was just passed. That happens once, and again only after a minute back under the limit.
int InputWatch_Command(int client_num, input_anomaly_t* anomaly);

const char* InputWatch_KindName(input_anomaly_kind_t kind);

// 0 when the slot is out of range.
int InputWatch_Stats(int client_num, input_stats_t* out);

void InputWatch_ClientGone(int client_num);
void InputWatch_Report(void); // "qlx_input" console output
void InputWatch_Reset(void);  // "qlx_input reset"

#endif /* INPUT_WATCH_H */
