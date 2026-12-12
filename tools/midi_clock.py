#!/usr/bin/env python3
"""Send MIDI clock to SEQ over the Cardputer's USB serial port.

    tools/midi_clock.py /dev/ttyACM0 --bpm 128      # start + 24 ppqn clock
    tools/midi_clock.py /dev/ttyACM0 --bridge       # forward clock from an ALSA/
                                                     # CoreMIDI input (needs mido)

SEQ reads raw MIDI realtime bytes (F8 clock, FA start, FB continue,
FC stop) from the USB serial port as well as from the Grove port. Ctrl-C
sends stop. DTR/RTS are held low so opening the port doesn't reset the S3.
"""
import argparse, sys, time

import serial  # pyserial


def open_port(path):
    s = serial.Serial()
    s.port = path
    s.baudrate = 115200
    s.dtr = False
    s.rts = False
    s.open()
    return s


def clock(port, bpm):
    period = 60.0 / bpm / 24.0
    port.write(b"\xfa")
    t = time.perf_counter()
    try:
        while True:
            port.write(b"\xf8")
            t += period
            d = t - time.perf_counter()
            if d > 0:
                time.sleep(d)
    except KeyboardInterrupt:
        port.write(b"\xfc")


def bridge(port, name):
    import mido
    names = mido.get_input_names()
    if not names:
        sys.exit("no MIDI inputs")
    name = name or names[0]
    print("forwarding clock from", name)
    with mido.open_input(name) as inp:
        try:
            for m in inp:
                if m.type in ("clock", "start", "stop", "continue"):
                    port.write(bytes(m.bytes()))
        except KeyboardInterrupt:
            port.write(b"\xfc")


ap = argparse.ArgumentParser()
ap.add_argument("port")
ap.add_argument("--bpm", type=float, default=120)
ap.add_argument("--bridge", action="store_true")
ap.add_argument("--input", help="MIDI input name for --bridge")
a = ap.parse_args()
p = open_port(a.port)
bridge(p, a.input) if a.bridge else clock(p, a.bpm)
