#!/usr/bin/env python3
# minqlxtended - Extends Quake Live's dedicated server with extra functionality and scripting.
# Copyright (C) 2026 Thomas Jones <me@thomasjones.id.au>

# This file is part of minqlxtended.

# minqlxtended is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.

# minqlxtended is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.

# You should have received a copy of the GNU General Public License
# along with minqlxtended. If not, see <http://www.gnu.org/licenses/>.

"""What a player's .ucmd_91 says about their frame rate and their aim, for a person to review.

    python3 tools/ucmd_aim.py demos/20261206-092515_slot02_Purger.ucmd_91

The frame rate part works on any file. The aim part needs one recorded with results
(sv_demoRecord 3, or Player.record_demo(ucmd=DemoInput.RESULTS)), which has every shot's traces
and where the server put each target for it.

For each hitscan shot it works out how far the crosshair was from the nearest target's centre,
how much the view turned in the 100 ms before, and how fast its quickest step was. It prints
those per weapon, split by hit and miss, and lists the hits that came out of the sharpest turns
so they can be looked at in the demo.

It makes no judgement. A good player lands flick shots and tracks closely, and nothing here is
a threshold.
"""

import argparse
import math
import struct
import sys

WEAPONS = {1: "gauntlet", 2: "MG", 3: "SG", 4: "GL", 5: "RL", 6: "LG", 7: "RG", 8: "PG", 9: "BFG",
           10: "grapple", 11: "NG", 12: "prox", 13: "CG", 14: "HMG"}
HITSCAN = (2, 3, 6, 7, 13, 14)

SHOT_PROBE = 0x01
SHOT_REWIND = 0x02

WINDOW_MS = 100
LISTED = 15


class Reader:
    def __init__(self, buf, pos):
        self.buf = buf
        self.pos = pos

    def byte(self):
        value = self.buf[self.pos]
        self.pos += 1
        return value

    def varint(self):
        value = 0
        shift = 0
        while True:
            b = self.byte()
            value |= (b & 0x7F) << shift
            shift += 7
            if not b & 0x80:
                return value & 0xFFFFFFFF

    def zigzag(self):
        v = self.varint()
        return (v >> 1) ^ -(v & 1)

    def floats(self, count):
        values = struct.unpack_from(f"<{count}f", self.buf, self.pos)
        self.pos += 4 * count
        return values

    def int8s(self, count):
        values = struct.unpack_from(f"<{count}b", self.buf, self.pos)
        self.pos += count
        return values


def wrap32(value):
    value &= 0xFFFFFFFF
    return value - 0x100000000 if value & 0x80000000 else value


def fresh():
    return {"seq": 0, "sv_time": 0, "recv_ms": 0, "ping": 0, "server_time": 0, "angles": [0, 0, 0],
            "buttons": 0, "move": (0, 0, 0), "weapon": 0, "weapon_primary": 0, "fov": 0,
            "delta_angles": [0, 0, 0], "float_bits": [0] * 6, "boxes": {}}


def read_result(r, st):
    mask = r.byte()
    status = r.byte() if mask & 0x01 else 0
    if status in (1, 7):
        return status
    if mask & 0x02:
        r.zigzag()
    if mask & 0x04:
        sub = r.byte()
        for i in range(6):
            if sub & (1 << i):
                st["float_bits"][i] = (st["float_bits"][i] + r.zigzag()) & 0xFFFFFFFF
    if mask & 0x08:
        sub = r.byte()
        for bit in (1, 2, 4):
            if sub & bit:
                r.varint()
        if sub & 8:
            r.zigzag()
    if mask & 0x10:
        sub = r.byte()
        for i in range(3):
            if sub & (1 << i):
                st["delta_angles"][i] = wrap32(st["delta_angles"][i] + r.zigzag())
    return status


def decode(buf):
    """Returns (header, commands). Each command is a dict; its shots are under "shots"."""
    if buf[:4] != b"QLUC":
        raise ValueError("not a .ucmd_91 file")
    version, header_size = struct.unpack_from("<HH", buf, 4)
    if version != 1:
        raise ValueError(f"version {version}")
    slot, gamestate_seq, server_time, bias, flags = struct.unpack_from("<iiiiI", buf, 8)
    header = {"slot": slot, "results": bool(flags & 1), "ended": False, "missing": 0}

    r = Reader(buf, header_size)
    st = fresh()
    commands = []
    shot = None
    while r.pos < len(buf):
        tag = r.byte()
        if tag < 0x80:
            if tag & 0x01:
                st["seq"] = wrap32(st["seq"] + r.zigzag())
                st["sv_time"] = wrap32(st["sv_time"] + r.zigzag())
                st["recv_ms"] += r.varint()
            st["server_time"] = wrap32(st["server_time"] + r.zigzag())
            for i in range(3):
                if tag & (0x02 << i):
                    st["angles"][i] = (st["angles"][i] + r.zigzag()) & 0xFFFF
            if tag & 0x10:
                st["buttons"] = r.varint()
            if tag & 0x20:
                st["move"] = r.int8s(3)
            if tag & 0x40:
                mask = r.byte()
                if mask & 1:
                    st["weapon"] = r.byte()
                if mask & 2:
                    st["weapon_primary"] = r.byte()
                if mask & 4:
                    st["fov"] = r.byte()
            status = read_result(r, st) if header["results"] else 0
            origin = struct.unpack("<3f", struct.pack("<3I", *st["float_bits"][:3]))
            commands.append({"index": len(commands), "server_time": st["server_time"], "sv_time": st["sv_time"],
                             "seq": st["seq"], "angles": tuple(st["angles"]), "delta_angles": tuple(st["delta_angles"]),
                             "buttons": st["buttons"], "fov": st["fov"], "status": status, "origin": origin,
                             "shots": []})
            shot = None
        elif tag == 0x80:
            header["missing"] = r.varint()
            r.varint()
            header["ended"] = True
            break
        elif tag == 0x81:
            r.varint()
            st = fresh()
            shot = None
            if commands:
                commands[-1]["gap_after"] = True
        elif tag == 0x82:
            st["ping"] = wrap32(st["ping"] + r.zigzag())
        elif tag == 0x83:
            r.varint()
        elif not header["results"]:
            raise ValueError(f"tag 0x{tag:02x} in a file without results")
        elif tag == 0x84:
            weapon, flags = r.byte(), r.byte()
            if flags & SHOT_REWIND:
                r.zigzag()
            shot = {"weapon": weapon, "flags": flags, "start": None, "traces": [], "targets": {}, "damage": []}
            if commands:
                commands[-1]["shots"].append(shot)
        elif tag == 0x85:
            flags = r.byte()
            start = r.floats(3) if flags & 0x01 else (shot["start"] if shot else None)
            if flags & 0x02:
                r.floats(6)
            end = r.floats(3)
            endpos = r.floats(3) if flags & 0x08 else end
            entity = r.varint()
            r.varint()
            if flags & 0x40:
                r.varint()
            if shot is not None:
                shot["start"] = start
                shot["traces"].append({"start": start, "end": end, "endpos": endpos, "entity": entity})
        elif tag == 0x86:
            client, flags = r.varint(), r.byte()
            origin = r.floats(3)
            if flags & 0x01:
                st["boxes"][client] = (r.floats(3), r.floats(3))
            if shot is not None:
                mins, maxs = st["boxes"].get(client, ((-15, -15, -24), (15, 15, 32)))
                shot["targets"][client] = tuple(origin[i] + (mins[i] + maxs[i]) / 2 for i in range(3))
        elif tag == 0x87:
            r.varint()
        elif tag == 0x88:
            target, take, armor = r.varint(), r.varint(), r.varint()
            r.byte()
            flags = r.byte()
            if flags & 0x02:
                r.varint()
            if flags & 0x08:
                r.zigzag()
            if shot is not None and flags & 0x04:
                shot["damage"].append((target, take + armor))
        elif tag == 0x89:
            r.varint()
        else:
            raise ValueError(f"unknown tag 0x{tag:02x} at {r.pos - 1}")
    return header, commands


def view_vector(command):
    """Where the command looks, as qagame works it out from the command and delta_angles."""
    def degrees(i):
        short = (command["angles"][i] + command["delta_angles"][i]) & 0xFFFF
        if short & 0x8000:
            short -= 0x10000
        return short * 360.0 / 65536

    pitch, yaw = math.radians(degrees(0)), math.radians(degrees(1))
    return (math.cos(pitch) * math.cos(yaw), math.cos(pitch) * math.sin(yaw), -math.sin(pitch))


def angle_between(a, b):
    dot = sum(x * y for x, y in zip(a, b))
    la = math.sqrt(sum(x * x for x in a))
    lb = math.sqrt(sum(x * x for x in b))
    if la == 0 or lb == 0:
        return 0.0
    return math.degrees(math.acos(max(-1.0, min(1.0, dot / (la * lb)))))


def percentile(values, fraction):
    if not values:
        return float("nan")
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(fraction * len(ordered)))]


def frame_rate(commands):
    gaps = {}
    seconds = {}
    for a, b in zip(commands, commands[1:]):
        if a.get("gap_after"):
            continue
        gap = b["server_time"] - a["server_time"]
        if 0 < gap < 1000:
            gaps[gap] = gaps.get(gap, 0) + 1
    for c in commands:
        second = c["server_time"] // 1000
        seconds[second] = seconds.get(second, 0) + 1
    total = sum(gaps.values())
    if not total:
        return
    span = (commands[-1]["server_time"] - commands[0]["server_time"]) / 1000
    print(f"Frame rate: {len(commands)} commands over {span:.1f} s. Busiest second {max(seconds.values())}. "
          f"Median second {percentile(list(seconds.values()), 0.5)}.")
    print("  Gap between commands: " +
          ", ".join(f"{gap} ms {100 * count / total:.1f}%"
                    for gap, count in sorted(gaps.items()) if count / total >= 0.005))
    fov = [c["fov"] for c in commands]
    print(f"  Field of view sent: {min(fov)} to {max(fov)}.")


def turn_before(commands, index):
    """The view's turn over the WINDOW_MS before a command: (total degrees, fastest step in deg/s)."""
    total = 0.0
    fastest = 0.0
    now = commands[index]["server_time"]
    i = index
    while i > 0 and now - commands[i - 1]["server_time"] <= WINDOW_MS and not commands[i - 1].get("gap_after"):
        if (commands[i - 1]["delta_angles"][1] ^ commands[i]["delta_angles"][1]) & 0xFFFF:
            break  # a teleport or a spawn turned the view here
        step = angle_between(view_vector(commands[i - 1]), view_vector(commands[i]))
        ms = commands[i]["server_time"] - commands[i - 1]["server_time"]
        total += step
        if ms > 0:
            fastest = max(fastest, step * 1000 / ms)
        i -= 1
    return total, fastest


def aim(commands):
    shots = []
    for command in commands:
        for shot in command["shots"]:
            if shot["flags"] & SHOT_PROBE or shot["weapon"] not in HITSCAN or not shot["traces"]:
                continue
            start = shot["traces"][0]["start"]
            if start is None:
                continue
            view = view_vector(command)
            offset = None
            for centre in shot["targets"].values():
                to_target = tuple(centre[i] - start[i] for i in range(3))
                this = angle_between(view, to_target)
                if offset is None or this < offset:
                    offset = this
            hit = any(trace["entity"] < 64 for trace in shot["traces"])
            total, fastest = turn_before(commands, command["index"])
            shots.append({"command": command, "weapon": shot["weapon"], "hit": hit, "offset": offset,
                          "turn": total, "fastest": fastest})

    if not shots:
        print("No hitscan shots in the file.")
        return

    print()
    print("Hitscan shots. Offset is the crosshair's angle from the nearest target's centre when the shot")
    print(f"was fired. Turn is how far the view moved in the {WINDOW_MS} ms before it, and step is the fastest")
    print("single command in that time. Median, with the 10th and 90th percentile in brackets. The last")
    print("three columns are the mean offset, the mean turn and the fastest step, which are what")
    print("Player.aim_stats and qlx_input keep live.")
    print()
    print(f"{'':<4} {'':<5} {'shots':>6}  {'offset (deg)':<22} {'turn (deg)':<22} {'step (deg/s)':<22} "
          f"{'offset':>7} {'turn':>6} {'max step':>9}")
    for weapon in HITSCAN:
        for hit in (True, False):
            rows = [s for s in shots if s["weapon"] == weapon and s["hit"] == hit]
            if not rows:
                continue

            def spread(key):
                values = [s[key] for s in rows if s[key] is not None]
                if not values:
                    return "-"
                return (f"{percentile(values, 0.5):.2f} "
                        f"({percentile(values, 0.1):.2f}, {percentile(values, 0.9):.2f})")

            offsets = [s["offset"] for s in rows if s["offset"] is not None]
            mean_offset = f"{sum(offsets) / len(offsets):.2f}" if offsets else "-"
            print(f"{WEAPONS[weapon]:<4} {'hit' if hit else 'miss':<5} {len(rows):>6}  "
                  f"{spread('offset'):<22} {spread('turn'):<22} {spread('fastest'):<22} "
                  f"{mean_offset:>7} {sum(s['turn'] for s in rows) / len(rows):>6.2f} "
                  f"{max(s['fastest'] for s in rows):>9.0f}")
        both = [s for s in shots if s["weapon"] == weapon]
        if both:
            print(f"{WEAPONS[weapon]:<4} {'':<5} {100 * sum(s['hit'] for s in both) / len(both):5.1f}%")

    print()
    print(f"The {LISTED} hits out of the sharpest turns, to look at in the demo:")
    print(f"{'command':>9} {'server time':>12}  {'':<4} {'turn (deg)':>10} {'step (deg/s)':>12} {'offset (deg)':>12}")
    hits = sorted((s for s in shots if s["hit"]), key=lambda s: s["turn"], reverse=True)
    for s in hits[:LISTED]:
        offset = "-" if s["offset"] is None else f"{s['offset']:.2f}"
        print(f"{s['command']['index']:>9} {s['command']['sv_time']:>12}  {WEAPONS[s['weapon']]:<4} "
              f"{s['turn']:>10.2f} {s['fastest']:>12.0f} {offset:>12}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("file", help="a .ucmd_91 file")
    args = ap.parse_args()

    with open(args.file, "rb") as f:
        header, commands = decode(f.read())

    cut = "" if header["ended"] else ", cut short"
    missing = f", {header['missing']} missing" if header["missing"] else ""
    print(f"{args.file}: slot {header['slot']}, {len(commands)} commands{cut}{missing}.")
    if not commands:
        return 0
    frame_rate(commands)
    if header["results"]:
        aim(commands)
    else:
        print("Recorded without results, so there are no shots to look at.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
