// SEQ — 16-step, 4-track groovebox: kick, snare, hat and an acid bass line
// (saw through a resonant low-pass with accent and slide). Euclidean fills
// make a track from a density; the bass line can be rolled from the scale.
//
// keys  ;./, move   enter toggle   space play/stop   [ ] tempo   ' swing
//       a-k (bass row) set note   z/x octave   v accent   l slide
//       q euclid fill (cycles)   r roll bass   m mute row (this pattern)
//       c clear row   < > shift row one step (wraps)   1-4 live mute
//       5/6 acid env  7/8 acid decay  9/0 cutoff  -/= resonance
//       i tilt: the IMU bends cutoff + resonance   p sound page
//
// sound page: ;. pick   ,/ adjust   enter audition   del reset   p back
//
// MIDI clock in (24 ppqn, start/stop/continue) from the Grove port at
// 31250 baud (M5 Unit MIDI in SEPARATE mode) or as raw bytes over the USB
// serial port (tools/midi_clock.py). While clock arrives SEQ follows it;
// half a second without clock and it runs on its own tempo again. "lead" on
// the sound page plays that many ms ahead of the clock to hide audio latency.
#include "../dsp.h"
#include "../rite.h"
#include "../theme.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef GRIM_DEVICE
#include <Arduino.h>
#include <Preferences.h> // must be at global scope, NOT inside the anon namespace below
#endif

using namespace theme;

namespace {
constexpr int STEPS = 16, TRACKS = 4;
enum { KICK, SNARE, HAT, ACID };
const char *TRACK_NAMES[TRACKS] = {"kick", "snar", "hat", "acid"};
const int8_t MINOR[] = {0, 2, 3, 5, 7, 8, 10};

struct Step {
    bool on = false;
    bool accent = false;
    bool slide = false;
    int8_t note = 0; // semitones above the bass root (acid only)
};

// Sound parameters, edited on the sound page. Kept apart from Bank so saved
// patterns from older builds still load (their blob size is unchanged).
enum {
    K_TUNE, K_DECAY, K_PUNCH,
    S_TUNE, S_DECAY, S_TONE,
    H_TUNE, H_DECAY, H_OPEN,
    A_WAVE, A_CUT, A_RES, A_ENV, A_FDEC, A_ADEC,
    M_SYNC, M_PIN, M_LEAD, // append only: saved sounds are read back by position
    NPARAM
};
struct Param {
    const char *track, *name;
    float lo, hi, step, def;
};
const Param PARAMS[NPARAM] = {
    {"kick", "tune", 0.5f, 2.f, 0.05f, 1.f},
    {"kick", "decay", 0.05f, 1.2f, 0.02f, 0.32f},
    {"kick", "punch", 0.f, 400.f, 10.f, 150.f},
    {"snar", "tune", 0.5f, 2.f, 0.05f, 1.f},
    {"snar", "decay", 0.03f, 0.6f, 0.01f, 0.13f},
    {"snar", "tone", 0.f, 1.5f, 0.05f, 0.5f},
    {"hat", "tune", 0.5f, 2.f, 0.05f, 1.f},
    {"hat", "decay", 0.01f, 0.2f, 0.005f, 0.035f},
    {"hat", "open", 0.05f, 0.8f, 0.01f, 0.22f},
    {"acid", "wave", 0.f, 1.f, 1.f, 0.f},
    {"acid", "cutoff", 60.f, 1600.f, 20.f, 180.f},
    {"acid", "reso", 0.f, 0.98f, 0.02f, 0.82f},
    {"acid", "env", 0.f, 3000.f, 50.f, 900.f},
    {"acid", "f.dec", 0.03f, 1.f, 0.01f, 0.18f},
    {"acid", "a.dec", 0.05f, 1.5f, 0.05f, 0.3f},
    {"midi", "sync", 0.f, 1.f, 1.f, 0.f},
    {"midi", "rx", 1.f, 2.f, 1.f, 1.f},
    {"midi", "lead", 0.f, 30.f, 1.f, 12.f}, // ms to play ahead of the clock
};

static constexpr int NPAT = 4;
struct Bank {
    Step pat[TRACKS][STEPS];
    bool mute[TRACKS] = {};
    int euclid[TRACKS] = {4, 2, 8, 5};
};
struct State {
    Bank bank[NPAT];
    volatile int cur = 0; // active pattern (edit + play)
    bool song = false;    // chain A->B->C->D
    bool loaded = false;
    int bpm = 124;
    float swing = 0.08f;
    int bassRoot = 33; // A1
    volatile bool playing = true;
    volatile int step = -1;
    volatile uint32_t trigAt[TRACKS] = {};
    uint64_t sampleClock = 0, nextStepAt = 0;
    int cx = 0, cy = 0;

    float p[NPARAM];
    bool live[TRACKS] = {}; // 1-4 mutes: one layer over every pattern, for playing live
    bool soundPage = false;
    int sel = 0;            // sound page cursor
    bool tilt = false;
    volatile float tiltCut = 1.f, tiltRes = 0.f;
    float tilt0x = 0, tilt0y = 0; bool tiltZero = false; // pose when tilt was switched on
    float hatShortK = 0, hatOpenK = 0, acidAmpK = 0;

    // scheduler: gridNext is when the next step falls before swing
    double gridNext = 0;
    // MIDI clock follower (audio thread only, except the display copies)
    volatile bool ext = false;
    volatile int extBpm = 0;
    uint64_t lastTick = 0;
    uint32_t ticks = 0;           // clocks since start / since clock (re)appeared
    uint32_t stepsFired = 0;      // steps played since then
    uint64_t tickAt[25] = {};
    double extLen = 0;            // samples per 16th from the clock
    double firedGrid = 0;         // unswung time of the step last fired
    uint8_t midiPin = 0;          // Grove pin Serial1 is listening on (device)

    // voices
    dsp::Osc kickOsc;
    dsp::Decay kickAmp, kickPitch;
    dsp::Noise noise;
    dsp::SVF snareF, hatF, acidF;
    dsp::Osc snareTone;
    dsp::Decay snareAmp, snareToneAmp, hatAmp;
    dsp::Osc acidOsc;
    dsp::Decay acidAmp, acidEnv;
    float acidHz = 55, acidTarget = 55, acidAccent = 0;
    bool acidSliding = false;
    float hatPrev = 0;
    dsp::Delay<4500> echo;
    dsp::Scope scope;
} *S = nullptr;

int samplesPerStep() { return hal::RATE * 60 / S->bpm / 4; }

void trigger(int t, const Step &st) {
    State &s = *S;
    if (s.bank[s.cur].mute[t] || s.live[t]) return;
    s.trigAt[t] = hal::ms();
    float acc = st.accent ? 1.f : 0.72f;
    switch (t) {
    case KICK:
        s.kickAmp.trigger(acc);
        s.kickPitch.trigger(1.f);
        s.kickOsc.phase = 0;
        break;
    case SNARE:
        s.snareAmp.trigger(acc);
        s.snareToneAmp.trigger(acc * 0.7f);
        break;
    case HAT:
        s.hatAmp.k = st.accent ? s.hatOpenK : s.hatShortK;
        s.hatAmp.trigger(acc * 0.8f);
        break;
    case ACID: {
        s.acidTarget = dsp::midiHz(s.bassRoot + st.note);
        if (!s.acidSliding) {
            s.acidHz = s.acidTarget;
            s.acidAmp.k = s.acidAmpK;
            s.acidAmp.trigger(1.f);
            s.acidEnv.trigger(1.f);
        }
        s.acidAccent = st.accent ? 1.f : 0.f;
        s.acidSliding = st.slide;
        break;
    }
    }
}

void render(int16_t *out, int n);

// --- MIDI in ------------------------------------------------------------------
#ifdef GRIM_DEVICE
void midiListen(int pin) {
    int gpio = pin == 2 ? 2 : 1; // Grove: G1 / G2
    if (S->midiPin == gpio) return;
    // the audio task reads Serial1: park it while the port is rebuilt
    hal::setAudio(nullptr);
    Serial1.end();
    Serial1.begin(31250, SERIAL_8N1, gpio, -1); // receive only; never drive the Grove pins
    S->midiPin = gpio;
    hal::setAudio(render);
}
void midiClose() {
    if (S && S->midiPin) Serial1.end(), S->midiPin = 0;
}
bool midiByte(uint8_t &b) {
    if (S->midiPin && Serial1.available() > 0) return b = Serial1.read(), true;
    if (Serial.available() > 0) return b = Serial.read(), true; // USB serial bridge
    return false;
}
#else
void midiListen(int) {}
void midiClose() {}
// GRIM_MIDI_BPM=120 in the simulator fakes a clock so the follower can be seen
bool midiByte(uint8_t &b) {
    static double bpm = getenv("GRIM_MIDI_BPM") ? atof(getenv("GRIM_MIDI_BPM")) : 0;
    static double due = 0;
    static bool started = false;
    if (bpm <= 0) return false;
    double now = (double)S->sampleClock;
    if (!started) { started = true; due = now + hal::RATE; b = 0xFA; return true; }
    if (now < due) return false;
    due += hal::RATE * 60.0 / bpm / 24.0;
    b = 0xF8;
    return true;
}
#endif

void midiReset() {
    State &s = *S;
    s.ticks = 0;
    s.stepsFired = 0;
}

void midiIn(uint8_t b) {
    State &s = *S;
    if (s.p[M_SYNC] > 0.5f) return; // sync: internal
    uint64_t now = s.sampleClock;
    switch (b) {
    case 0xFA: // start: from the top, on the next clock
        s.step = -1;
        midiReset();
        s.playing = true;
        s.gridNext = 1e18; // hold until the first clock lands
        s.lastTick = now;  // ...or give up after half a second
        break;
    case 0xFB: // continue: from where we stopped
        midiReset();
        s.playing = true;
        s.gridNext = 1e18;
        s.lastTick = now;
        break;
    case 0xFC: s.playing = false; break;
    case 0xF8: {
        if (!s.ext) { s.ext = true; midiReset(); s.extLen = 0; }
        s.lastTick = now;
        s.tickAt[s.ticks % 25] = now;
        uint32_t span = s.ticks < 24 ? s.ticks : 24;
        if (span >= 6) {
            double len = (double)(now - s.tickAt[(s.ticks - span) % 25]) * 6.0 / span;
            s.extLen = s.extLen <= 0 ? len : s.extLen + (len - s.extLen) * 0.3;
            s.extBpm = (int)(hal::RATE * 60.0 / (s.extLen * 4) + 0.5);
        }
        if (s.ticks % 6 == 0) { // a 16th boundary
            uint32_t k = s.ticks / 6; // this boundary belongs to step k
            // stopped, or lost more than a step (clock ran while we were idle): re-anchor
            if (!s.playing) s.stepsFired = k;
            else if (s.stepsFired + 1 < k) { // skip the steps we missed so the bar lines up
                s.step = (s.step + (int)(k - s.stepsFired)) % STEPS;
                s.stepsFired = k;
            }
            if (s.stepsFired <= k) s.gridNext = (double)now; // behind (or first): play it now
            else s.gridNext += ((double)now - s.firedGrid) * 0.1; // ahead: nudge the phase
        }
        ++s.ticks;
        break;
    }
    default: break; // notes, sysex, everything else: ignored
    }
}

void render(int16_t *out, int n) {
    State &s = *S;
    uint8_t mb;
    for (int guard = 0; guard < 64 && midiByte(mb); ++guard)
        if (mb >= 0xF8 || mb == 0xFA || mb == 0xFB || mb == 0xFC) midiIn(mb);
    if ((s.ext || s.gridNext > 1e17) && s.sampleClock - s.lastTick > (uint64_t)hal::RATE / 2) {
        s.ext = false; // clock went away: carry on alone from here
        if (s.gridNext > 1e17) s.gridNext = (double)s.sampleClock;
    }
    for (int i = 0; i < n; ++i, ++s.sampleClock) {
        if (s.playing) {
            int next = (s.step + 1) % STEPS;
            double len = s.ext && s.extLen > 0 ? s.extLen : (double)samplesPerStep();
            // on clock, never run more than one step ahead of the last boundary
            // boundaries received = (ticks-1)/6 + 1; the step about to play
            // (index stepsFired) may be at most one past them
            bool gate = !s.ext || (s.ticks > 0 && s.stepsFired <= (s.ticks - 1) / 6 + 1);
            // on clock, start each step early by the lead so that it leaves the
            // speaker with the master instead of a couple of audio buffers late
            double lead = s.ext && s.extLen > 0 ? s.p[M_LEAD] * hal::RATE / 1000.0 : 0;
            if (gate && (double)s.sampleClock >= s.gridNext + (next & 1 ? len * s.swing : 0) - lead) {
                s.step = next;
                if (next == 0 && s.song) s.cur = (s.cur + 1) % NPAT; // chain to next pattern
                Bank &B = s.bank[s.cur];
                for (int t = 0; t < TRACKS; ++t)
                    if (B.pat[t][next].on) trigger(t, B.pat[t][next]);
                s.firedGrid = s.gridNext;
                s.gridNext += len;
                ++s.stepsFired;
                if (!B.pat[ACID][next].on && !s.acidSliding) s.acidAmp.k = 0.9985f; // gate off: ~30ms release
            }
        } else if (!s.ext) s.gridNext = (double)s.sampleClock;

        // kick: falling sine with a click
        float kp = s.kickPitch.tick();
        s.kickOsc.hz((42.f + s.p[K_PUNCH] * kp * kp) * s.p[K_TUNE]);
        float kick = s.kickOsc.sine() * s.kickAmp.tick();
        // snare: band-passed noise plus a short body tone
        float sn = s.snareF.bp(s.noise.white()) * s.snareAmp.tick() * 1.6f +
                   s.snareTone.sine() * s.snareToneAmp.tick() * s.p[S_TONE];
        // hat: high-passed noise
        float nz = s.noise.white();
        float hp = nz - s.hatF.lp(nz);
        float hat = hp * s.hatAmp.tick() * 0.55f;
        // acid
        if ((s.sampleClock & 31) == 0) {
            s.acidHz += (s.acidTarget - s.acidHz) * (s.acidSliding ? 0.06f : 1.f);
            s.acidOsc.hz(s.acidHz);
            float env = s.acidEnv.v;
            float cut = s.p[A_CUT] * s.tiltCut + s.p[A_ENV] * (1.f + 2.f * s.acidAccent) * env;
            if (cut > 9000.f) cut = 9000.f;
            float res = s.p[A_RES] + 0.12f * s.acidAccent + s.tiltRes;
            s.acidF.set(cut, res < 0.f ? 0.f : res > 0.98f ? 0.98f : res);
            s.acidEnv.tick();
        }
        float osc = s.p[A_WAVE] > 0.5f ? s.acidOsc.square() * 0.8f : s.acidOsc.saw();
        float acid = dsp::softclip(s.acidF.lp(osc) * 2.2f) * s.acidAmp.tick() * 0.42f;

        float dry = kick * 0.9f + sn * 0.42f + hat + acid;
        float wet = s.echo.tap(4499);
        s.echo.put(acid * 0.5f + sn * 0.12f + wet * 0.38f);
        int16_t p = dsp::toPcm((dry + wet * 0.35f) * 0.6f);
        out[i] = p;
        if ((i & 1) == 0) s.scope.put(p);
    }
}

void euclidFill(int t, int k) {
    // Bjorklund-style spread of k hits over 16 steps
    for (int i = 0; i < STEPS; ++i) {
        bool on = ((i * k) % STEPS) < k;
        S->bank[S->cur].pat[t][i].on = k > 0 && on;
        S->bank[S->cur].pat[t][i].accent = on && (i % 4 == 0);
    }
}

void rollBass() {
    dsp::Noise &r = S->noise;
    for (int i = 0; i < STEPS; ++i) {
        Step &st = S->bank[S->cur].pat[ACID][i];
        st.on = (r.next() % 100) < 62;
        st.note = MINOR[r.next() % 7] + ((r.next() % 5) == 0 ? 12 : 0);
        st.accent = (r.next() % 4) == 0;
        st.slide = (r.next() % 5) == 0;
    }
}

// rotate a row by one step, wrapping: dir +1 moves everything right
void shiftRow(int t, int dir) {
    Step *row = S->bank[S->cur].pat[t];
    if (dir > 0) {
        Step last = row[STEPS - 1];
        memmove(row + 1, row, sizeof(Step) * (STEPS - 1));
        row[0] = last;
    } else {
        Step first = row[0];
        memmove(row, row + 1, sizeof(Step) * (STEPS - 1));
        row[STEPS - 1] = first;
    }
}

// push the sound parameters into the voices (UI thread; expf lives here,
// not in the audio callback)
void applySound() {
    State &s = *S;
    float *p = s.p;
    s.kickAmp.time(p[K_DECAY]);
    s.snareF.set(1900.f * p[S_TUNE], 0.4f);
    s.snareTone.hz(185.f * p[S_TUNE]);
    s.snareAmp.time(p[S_DECAY]);
    s.snareToneAmp.time(p[S_DECAY] * 0.46f);
    s.hatF.set(3600.f * p[H_TUNE], 0.1f);
    dsp::Decay d;
    d.time(p[H_DECAY]); s.hatShortK = d.k;
    d.time(p[H_OPEN]); s.hatOpenK = d.k;
    d.time(p[A_ADEC]); s.acidAmpK = d.k;
    s.acidEnv.time(p[A_FDEC]);
    midiListen((int)p[M_PIN]);
}

void nudge(int i, int dir) {
    const Param &P = PARAMS[i];
    float v = S->p[i] + dir * P.step;
    S->p[i] = v < P.lo ? P.lo : v > P.hi ? P.hi : v;
    applySound();
}

#ifdef GRIM_DEVICE
void saveSong() {
    Preferences pr;
    if (!pr.begin("grimseq", false)) return;
    pr.putBytes("banks", S->bank, sizeof(S->bank));
    pr.putInt("bpm", S->bpm);
    pr.putInt("swing", (int)(S->swing * 1000));
    pr.putInt("root", S->bassRoot);
    pr.putBytes("snd", S->p, sizeof(S->p));
    pr.end();
}
void loadSong() {
    Preferences pr;
    if (!pr.begin("grimseq", true)) return;
    if (pr.getBytesLength("banks") == sizeof(S->bank)) {
        pr.getBytes("banks", S->bank, sizeof(S->bank));
        S->bpm = pr.getInt("bpm", S->bpm);
        S->swing = pr.getInt("swing", (int)(S->swing * 1000)) / 1000.f;
        S->bassRoot = pr.getInt("root", S->bassRoot);
    }
    // older builds saved fewer parameters; the ones they lack keep their defaults
    size_t snd = pr.getBytesLength("snd");
    if (snd > 0 && snd <= sizeof(S->p) && snd % sizeof(float) == 0) pr.getBytes("snd", S->p, snd);
    pr.end();
}
#else
void saveSong() {}
void loadSong() {}
#endif

void enter() {
    if (!S) {
        S = new State();
        for (int i = 0; i < NPARAM; ++i) S->p[i] = PARAMS[i].def;
        S->kickPitch.time(0.035f);
        euclidFill(KICK, 4);
        for (int i = 0; i < STEPS; ++i) S->bank[0].pat[SNARE][i].on = (i % 8) == 4;
        euclidFill(HAT, 8);
        for (int i = 0; i < STEPS; ++i)
            S->bank[0].pat[HAT][i].on = (i % 2) == 1, S->bank[0].pat[HAT][i].accent = i == 14;
        rollBass();
        loadSong(); // restore saved banks if any (device only)
    }
    S->midiPin = 0;
    applySound();
    hal::setAudio(render);
}
void leave() {
    hal::setAudio(nullptr); // audio reads Serial1; stop it before closing the port
    midiClose();
    saveSong();
}

const char PIANO[] = "awsedftgyhujk";

// keys that work on both pages; true if taken
bool sharedKey(char c) {
    State &s = *S;
    switch (c) {
    case '1': case '2': case '3': case '4': s.live[c - '1'] = !s.live[c - '1']; return true;
    case '5': nudge(A_ENV, -1); return true;
    case '6': nudge(A_ENV, +1); return true;
    case '7': nudge(A_FDEC, -1); return true;
    case '8': nudge(A_FDEC, +1); return true;
    case '9': nudge(A_CUT, -1); return true;
    case '0': nudge(A_CUT, +1); return true;
    case '-': nudge(A_RES, -1); return true;
    case '=': nudge(A_RES, +1); return true;
    case 'i':
        s.tilt = !s.tilt;
        s.tiltZero = s.tilt; // bend from wherever the device is held now
        if (!s.tilt) s.tiltCut = 1.f, s.tiltRes = 0.f;
        return true;
    case 'p': s.soundPage = !s.soundPage; return true;
    case ' ':
        s.playing = !s.playing;
        if (s.playing) s.step = -1, s.gridNext = (double)s.sampleClock;
        return true;
    case '[': if (s.bpm > 60) s.bpm -= 2; return true;
    case ']': if (s.bpm < 200) s.bpm += 2; return true;
    }
    return false;
}

bool soundKey(const hal::Key &k) {
    State &s = *S;
    switch (k.nav) {
    case hal::N_UP: s.sel = (s.sel + NPARAM - 1) % NPARAM; return true;
    case hal::N_DOWN: s.sel = (s.sel + 1) % NPARAM; return true;
    case hal::N_LEFT: nudge(s.sel, -1); return true;
    case hal::N_RIGHT: nudge(s.sel, +1); return true;
    case hal::N_BACK: s.p[s.sel] = PARAMS[s.sel].def; applySound(); return true;
    case hal::N_ENTER: { // audition the voice under the cursor
        int t = s.sel <= K_PUNCH ? KICK : s.sel <= S_TONE ? SNARE : s.sel <= H_OPEN ? HAT : ACID;
        Step st;
        st.on = true;
        st.accent = s.sel == H_OPEN;
        s.acidSliding = false;
        trigger(t, st);
        return true;
    }
    default: break;
    }
    sharedKey(k.ch);
    return true;
}

bool onKey(const hal::Key &k) {
    State &s = *S;
    if (s.soundPage) return soundKey(k);
    Step &cell = s.bank[s.cur].pat[s.cy][s.cx];
    switch (k.nav) {
    case hal::N_UP: s.cy = (s.cy + TRACKS - 1) % TRACKS; return true;
    case hal::N_DOWN: s.cy = (s.cy + 1) % TRACKS; return true;
    case hal::N_LEFT: s.cx = (s.cx + STEPS - 1) % STEPS; return true;
    case hal::N_RIGHT: s.cx = (s.cx + 1) % STEPS; return true;
    case hal::N_ENTER: cell.on = !cell.on; return true;
    case hal::N_BACK: cell.on = false; return true;
    case hal::N_TAB: s.cur = (s.cur + 1) % NPAT; return true; // next pattern
    default: break;
    }
    if (s.cy == ACID && k.ch) {
        const char *p = strchr(PIANO, k.ch);
        if (p) {
            cell.note = (cell.note >= 12 ? 12 : 0) + (p - PIANO);
            cell.on = true;
            return true;
        }
    }
    if (sharedKey(k.ch)) return true;
    switch (k.ch) {
    case '<': shiftRow(s.cy, -1); break;
    case '>': shiftRow(s.cy, +1); break;
    case '\'': s.swing = s.swing > 0.2f ? 0.f : s.swing + 0.06f; break;
    case 'z': if (cell.note >= 12) cell.note -= 12; break;
    case 'x': if (cell.note < 12) cell.note += 12; break;
    case 'v': cell.accent = !cell.accent; break;
    case 'l': cell.slide = !cell.slide; break;
    case 'm': s.bank[s.cur].mute[s.cy] = !s.bank[s.cur].mute[s.cy]; break;
    case 'c': for (auto &st : s.bank[s.cur].pat[s.cy]) st.on = false; break;
    case 'q':
        s.bank[s.cur].euclid[s.cy] = (s.bank[s.cur].euclid[s.cy] % 9) + 1;
        euclidFill(s.cy, s.bank[s.cur].euclid[s.cy]);
        break;
    case 'r': rollBass(); break;
    case 'g': s.song = !s.song; break;                 // song/chain mode
    case 'y': {                                        // copy this pattern into the next slot
        int nx = (s.cur + 1) % NPAT;
        s.bank[nx] = s.bank[s.cur];
        s.cur = nx;
        break;
    }
    }
    return true;
}

void readTilt() {
    State &s = *S;
    float x, y, z;
    if (!s.tilt || !hal::accel(x, y, z)) return;
    // roll opens/closes the filter over ~3 octaves, pitch pushes resonance
    if (s.tiltZero) s.tilt0x = x, s.tilt0y = y, s.tiltZero = false;
    auto cl = [](float v) { return v < -1.f ? -1.f : v > 1.f ? 1.f : v; };
    s.tiltCut = exp2f(cl(x - s.tilt0x) * 1.6f);
    s.tiltRes = cl(y - s.tilt0y) * 0.25f;
}

void drawSound(uint32_t now) {
    State &s = *S;
    header("SEQ", "sound");
    char b[32];
    for (int i = 0; i < NPARAM; ++i) {
        int col = i < A_WAVE ? 0 : 1;
        int row = col ? i - A_WAVE : i;
        int x = 4 + col * 120, y = 22 + row * 10;
        const Param &P = PARAMS[i];
        bool on = i == s.sel;
        float v = s.p[i];
        if (i == A_WAVE) snprintf(b, sizeof b, "%s", v > 0.5f ? "square" : "saw");
        else if (i == M_SYNC) snprintf(b, sizeof b, "%s", v > 0.5f ? "internal" : (s.ext ? "ext" : "auto"));
        else if (i == M_PIN) snprintf(b, sizeof b, "grove G%d", (int)v);
        else if (i == M_LEAD) snprintf(b, sizeof b, "%d ms", (int)v);
        else if (P.hi >= 100.f) snprintf(b, sizeof b, "%d", (int)v);
        else snprintf(b, sizeof b, P.step < 0.01f ? "%.3f" : "%.2f", v);
        bool first = i == 0 || strcmp(PARAMS[i - 1].track, P.track) != 0 || row == 0;
        if (first) text(P.track, x, y, i == s.sel ? C_GLOW : C_EMBER);
        text(P.name, x + 28, y, on ? C_GLOW : C_DIM);
        if (on) hal::canvas().fillRect(x + 26, y + 8, 84, 1, C_RUST);
        text(b, x + 66, y, on ? C_BONE : (fabsf(v - P.def) > 1e-4f ? C_RUST : C_DIM));
    }
    footer(now / 3500 % 2 ? "enter:hear del:reset p:grid" : ";.:pick ,/:adjust 1-4:mute");
}

// which of the two mutes is holding a row: m (this pattern) or 1-4 (all patterns)
const char *muteLabel(int t) {
    bool pat = S->bank[S->cur].mute[t], live = S->live[t];
    return pat && live ? "mute m+1-4" : pat ? "mute (m)" : live ? "mute (1-4)" : "";
}

void draw(uint32_t now) {
    State &s = *S;
    Canvas &cv = hal::canvas();
    cv.fillScreen(C_VOID);
    readTilt();
    if (s.soundPage) return drawSound(now);
    header("SEQ", "sequencer");

    const int gx = 30, gy = 24, cw = 13, ch = 17;
    int play = s.step;
    for (int t = 0; t < TRACKS; ++t) {
        int y = gy + t * (ch + 2);
        bool hot = now - s.trigAt[t] < 90;
        bool muted = s.bank[s.cur].mute[t] || s.live[t];
        text(TRACK_NAMES[t], 3, y + 5, muted ? C_UMBER : (hot ? C_GLOW : (t == s.cy ? C_EMBER : C_DIM)));
        for (int i = 0; i < STEPS; ++i) {
            int x = gx + i * cw;
            const Step &st = s.bank[s.cur].pat[t][i];
            uint16_t bg = (i / 4) & 1 ? C_ASH : C_DUSK;
            if (i == play && s.playing) bg = C_CLOT;
            cv.fillRect(x, y, cw - 2, ch, bg);
            if (st.on) {
                uint16_t c = muted ? C_UMBER : (st.accent ? C_GLOW : C_RUST);
                if (i == play && s.playing && !muted) c = C_BONE;
                if (t == ACID) {
                    int ny = y + ch - 3 - (st.note % 12);
                    cv.fillRect(x + 1, ny, cw - 4, 3, c);
                    if (st.note >= 12) cv.drawPixel(x + 5, y + 1, C_GLOW);
                    if (st.slide) cv.drawFastHLine(x + cw - 3, ny + 1, 3, C_EMBER);
                } else {
                    cv.fillRect(x + 2, y + 3, cw - 6, ch - 6, c);
                }
            }
            if (t == s.cy && i == s.cx) cv.drawRect(x - 1, y - 1, cw, ch + 2, C_GLOW);
        }
    }
    // mini scope under the grid
    int sy = 106;
    int w = s.scope.w;
    for (int i = 0; i < 100; ++i) {
        int16_t a = s.scope.s[(w + i * 2) & (dsp::Scope::N - 1)];
        int y = sy - a / 2600;
        cv.drawPixel(gx + i, y, C_BLOOD);
    }
    // pattern banks A-D row (top-right), active highlighted, song chain lit
    for (int pi = 0; pi < NPAT; ++pi) {
        int bx = 150 + pi * 15, by = 22;
        bool act = pi == s.cur;
        cv.fillRect(bx, by, 12, 10, act ? C_RUST : C_DUSK);
        if (s.song) cv.drawRect(bx, by, 12, 10, C_EMBER);
        char L[2] = {(char)('A' + pi), 0};
        text(L, bx + 3, by + 2, act ? C_GLOW : C_DIM);
    }
    if (s.song) text("SONG", 150, 34, C_EMBER);
    if (s.tilt) text("tilt", 3, 102, C_GLOW);

    char b[48];
    if (s.ext) snprintf(b, sizeof b, "%s EXT%3d sw%d", s.playing ? ">" : "#", s.extBpm, (int)(s.swing * 100));
    else snprintf(b, sizeof b, "%s %3dbpm sw%d", s.playing ? ">" : "#", s.bpm, (int)(s.swing * 100));
    text(b, 136, 102, s.playing ? C_EMBER : C_DIM);
    const Step &cell = s.bank[s.cur].pat[s.cy][s.cx];
    if (s.cy == ACID) {
        static const char *NN[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        int nn = s.bassRoot + cell.note;
        const char *mu = muteLabel(ACID);
        if (*mu) snprintf(b, sizeof b, "%s%d %s", NN[nn % 12], nn / 12 - 1, mu);
        else snprintf(b, sizeof b, "%s%d %s%s", NN[nn % 12], nn / 12 - 1, cell.accent ? "acc " : "", cell.slide ? "sld" : "");
    } else {
        snprintf(b, sizeof b, "e%d %s%s", s.bank[s.cur].euclid[s.cy], cell.accent ? "acc " : "", muteLabel(s.cy));
    }
    text(b, 136, 112, C_DIM);
    footer(now / 3500 % 2 ? "p:sound 1-4:mute <>:shift i:tilt" : "tab:pat y:copy g:song r:roll q:fill");
}
} // namespace

const Rite RITE_SEQ = {"SEQ", "seq", "16 step groovebox + acid", enter, leave, onKey, draw};
