#!/usr/bin/env bash
# Headless screenshots of every rite: tools/shots.sh [outdir]
set -e
OUT=${1:-shots}; mkdir -p "$OUT"
BIN=.pio/build/native/program
run() { SDL_VIDEODRIVER=offscreen GRIM_WAV="$OUT/$1.wav" GRIM_SCRIPT="$2" timeout 30 $BIN || true; }
run menu   "2800:enter;3000:esc;3300:right;3500:left;4200:shot:$OUT/menu.ppm;4300:quit"
run splash "1500:shot:$OUT/splash.ppm;1600:quit"
run drone  "2800:key:1;3200:enter;9000:shot:$OUT/drone.ppm;12000:quit"
run seq    "2800:key:2;5000:right;5100:right;5200:down;5300:down;5400:down;6000:shot:$OUT/seq.ppm;10000:quit"
run beat   "2800:key:3;4000:tab;4200:tab;6500:shot:$OUT/beat.ppm;7000:key:t*(t>>5|t>>8)&+;7300:enter;7600:shot:$OUT/beat-err.ppm;10000:quit"
run visions "2800:key:9;4000:shot:$OUT/vis-torus.ppm;4100:key:2;5200:shot:$OUT/vis-navi.ppm;5300:key:3;6400:shot:$OUT/vis-solids.ppm;6500:key:4;7400:shot:$OUT/vis-tunnel.ppm;7500:key:5;8500:shot:$OUT/vis-plasma.ppm;8600:key:6;9500:shot:$OUT/vis-gate.ppm;9600:key:7;11000:shot:$OUT/vis-fire.ppm;11100:key:8;12500:shot:$OUT/vis-rain.ppm;12600:key:9;13500:shot:$OUT/vis-kaleido.ppm;13600:quit"
run canon  "2800:key:4;9000:shot:$OUT/canon.ppm;12000:quit"
run raum   "2800:key:5;3400:key:4;3500:key:a;3900:key:3;4000:key:g;4400:key:1;4500:key:k;5200:enter;5600:shot:$OUT/raum.ppm;7000:key: ;9000:shot:$OUT/raum-siren.ppm;10000:quit"
run spectra "2800:key:6;14000:shot:$OUT/spectra.ppm;16000:quit"
run glyphsong "2800:key:7;8000:shot:$OUT/glyphsong.ppm;9000:quit"
run coven  "2800:key:8;11000:shot:$OUT/coven.ppm;12000:quit"
run oracle "2800:right;2900:right;3000:right;3100:right;3200:right;3300:right;3400:right;3500:right;3600:right;3800:enter;4400:enter;6600:shot:$OUT/oracle.ppm;8600:quit"
python3 -I - "$OUT" <<'PY'
import sys, glob
from PIL import Image
for p in glob.glob(sys.argv[1] + "/*.ppm"):
    Image.open(p).resize((720, 405), Image.NEAREST).save(p[:-4] + ".png")
PY
rm -f "$OUT"/*.ppm
