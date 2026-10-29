#!/usr/bin/env python3
"""Send MIDI messages to a CoreMIDI output port (default: the IAC Driver bus).

Run it with the virtual environment's python, which has python-rtmidi:

    ~/Development/tools/midi-venv/bin/python scripts/midi_send.py list
    ~/Development/tools/midi-venv/bin/python scripts/midi_send.py on C3
    ~/Development/tools/midi-venv/bin/python scripts/midi_send.py seq C3,C4,C5

Note names follow Live's convention: C3 = 60, octave range -2..8.
Exit codes: 0 success, 2 usage error, 1 MIDI error.
"""
import argparse
import sys
import time

import rtmidi

PITCH_CLASSES = {"C": 0, "D": 2, "E": 4, "F": 5, "G": 7, "A": 9, "B": 11}


class UsageError(Exception):
    pass


def parse_note(text):
    """Return a MIDI note number from '60', 'C3', 'F#4' or 'Db2' (C3 = 60)."""
    text = text.strip()
    if text.lstrip("-").isdigit():
        n = int(text)
    else:
        if not text or text[0].upper() not in PITCH_CLASSES:
            raise UsageError(f"bad note '{text}'")
        pc = PITCH_CLASSES[text[0].upper()]
        rest = text[1:]
        if rest[:1] == "#":
            pc, rest = pc + 1, rest[1:]
        elif rest[:1] == "b":
            pc, rest = pc - 1, rest[1:]
        try:
            octave = int(rest)
        except ValueError:
            raise UsageError(f"bad note '{text}'")
        n = (octave + 2) * 12 + pc
    if not 0 <= n <= 127:
        raise UsageError(f"note '{text}' is outside 0-127")
    return n


def note_arg(text):
    try:
        return parse_note(text)
    except UsageError as e:
        raise argparse.ArgumentTypeError(str(e))


def note_list(text):
    return [note_arg(p) for p in text.split(",") if p.strip()]


def ranged(lo, hi):
    def conv(text):
        v = int(text)
        if not lo <= v <= hi:
            raise argparse.ArgumentTypeError(f"{v} is outside {lo}..{hi}")
        return v
    return conv


def output_ports():
    midiout = rtmidi.MidiOut()
    try:
        return list(midiout.get_ports())
    finally:
        del midiout


def open_port(pattern):
    ports = output_ports()
    hits = [i for i, p in enumerate(ports) if pattern.lower() in p.lower()]
    if len(hits) != 1:
        listing = "\n".join(f"  {i}: {p}" for i, p in enumerate(ports)) or "  (none)"
        what = "no port" if not hits else "several ports"
        raise UsageError(f"{what} match '{pattern}'. Output ports:\n{listing}")
    midiout = rtmidi.MidiOut()
    midiout.open_port(hits[0])
    return midiout


def make_sender(midiout, channel):
    ch = channel - 1

    def send(label, status, d1, d2=None):
        msg = [status | ch, d1] + ([] if d2 is None else [d2])
        midiout.send_message(msg)
        print(f"{time.monotonic():.6f} {time.strftime('%H:%M:%S')}"
              f".{int(time.time() % 1 * 1e6):06d} ch{channel} {label}", flush=True)

    return send


def run(args):
    if args.cmd == "list":
        for i, p in enumerate(output_ports()):
            print(f"{i}: {p}")
        return
    midiout = open_port(args.port)
    send = make_sender(midiout, args.channel)
    try:
        on = lambda n, v: send(f"note-on {n} vel {v}", 0x90, n, v)
        off = lambda n: send(f"note-off {n}", 0x80, n, 0)
        if args.cmd == "on":
            on(args.note, args.velocity)
        elif args.cmd == "off":
            off(args.note)
        elif args.cmd == "panic":
            send("cc 123 = 0 (all notes off)", 0xB0, 123, 0)
            send("cc 120 = 0 (all sound off)", 0xB0, 120, 0)
            for n in range(128):
                off(n)
        elif args.cmd == "cc":
            send(f"cc {args.number} = {args.value}", 0xB0, args.number, args.value)
        elif args.cmd == "bend":
            v = args.value + 8192
            send(f"pitch-bend {args.value}", 0xE0, v & 0x7F, v >> 7)
        elif args.cmd == "aftertouch":
            send(f"channel-pressure {args.value}", 0xD0, args.value)
        elif args.cmd == "chord":
            for n in args.notes:
                on(n, args.velocity)
            time.sleep(args.hold)
            for n in args.notes:
                off(n)
        elif args.cmd == "seq":
            for _ in range(args.repeat):
                prev = None
                for n in args.notes:
                    on(n, args.velocity)
                    if args.overlap and prev is not None:
                        time.sleep(args.gap)
                        off(prev)
                        time.sleep(max(args.hold - args.gap, 0))
                    else:
                        time.sleep(args.hold)
                        if not args.overlap:
                            off(n)
                            time.sleep(args.gap)
                    prev = n
                if args.overlap and prev is not None:
                    off(prev)
                    time.sleep(args.gap)
        time.sleep(0.01)
    finally:
        del midiout


def build_parser():
    p = argparse.ArgumentParser(description="Send MIDI to a CoreMIDI port (default: IAC).")
    sub = p.add_subparsers(dest="cmd", required=True)
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--port", default="IAC", help="substring of the output port name (default IAC)")
    common.add_argument("--channel", type=ranged(1, 16), default=1, help="MIDI channel 1-16 (default 1)")
    vel = argparse.ArgumentParser(add_help=False)
    vel.add_argument("--velocity", type=ranged(1, 127), default=100, help="velocity (default 100)")

    sub.add_parser("list", help="list CoreMIDI output ports")
    s = sub.add_parser("on", parents=[common, vel], help="note-on, leave held")
    s.add_argument("note", type=note_arg)
    s = sub.add_parser("off", parents=[common], help="note-off")
    s.add_argument("note", type=note_arg)
    sub.add_parser("panic", parents=[common], help="all notes off, all sound off, note-off 0-127")
    s = sub.add_parser("cc", parents=[common], help="control change")
    s.add_argument("number", type=ranged(0, 127))
    s.add_argument("value", type=ranged(0, 127))
    s = sub.add_parser("bend", parents=[common], help="pitch bend -8192..8191")
    s.add_argument("value", type=ranged(-8192, 8191))
    s = sub.add_parser("aftertouch", parents=[common], help="channel pressure 0-127")
    s.add_argument("value", type=ranged(0, 127))
    s = sub.add_parser("seq", parents=[common, vel], help="play notes one after another")
    s.add_argument("notes", type=note_list, help="comma-separated, e.g. C3,C4,F#4")
    s.add_argument("--hold", type=float, default=1.0, help="seconds each note is held (default 1.0)")
    s.add_argument("--gap", type=float, default=0.5, help="seconds between notes (default 0.5)")
    s.add_argument("--repeat", type=ranged(1, 1000), default=1, help="repeat the sequence N times")
    s.add_argument("--overlap", action="store_true",
                   help="legato: next note-on is sent before the previous note-off, which follows after --gap")
    s = sub.add_parser("chord", parents=[common, vel], help="all notes at once")
    s.add_argument("notes", type=note_list, help="comma-separated, e.g. C3,E3,G3")
    s.add_argument("--hold", type=float, default=1.0, help="seconds held (default 1.0)")
    return p


def main():
    args = build_parser().parse_args()
    if args.cmd in ("seq", "chord") and not args.notes:
        print("error: no notes given", file=sys.stderr)
        return 2
    try:
        run(args)
    except UsageError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    except (rtmidi.RtMidiError, OSError) as e:
        print(f"MIDI error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
