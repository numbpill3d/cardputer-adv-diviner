// RAUM — a dub chamber. Every key throws a sound into a long tape echo with a
// filter and saturation inside the loop and a small spring tank in front of
// it. Turn the linger up and the echoes take longer to die; past the top it
// becomes "forever" and the room keeps singing what you fed it, wearing it
// down a little more on every pass. You feed it; it lives on its own.
//
// keys  a w s e d f t g y h u j k : throw a note   1-4 voice   z/x octave
//       up/down linger   left/right tone (the filter in the loop)
//       tab echo time   enter kick the spring   space siren
//       r warp the tape   bksp cut the echo
#include "../dsp.h"
#include "../rite.h"
#include "../theme.h"
#include <atomic>
#include <new>
#include <stdio.h>
#include <string.h>

using namespace theme;

namespace {
const char PIANO[] = "awsedftgyhujk";

enum VType : uint8_t { V_STAB, V_PLUCK, V_RIM, V_DROP, N_VT };
const char *const VNAME[N_VT] = {"stab", "pluck", "rim", "drop"};

struct Div {
    const char *name;
    float ms; // at 72 bpm
};
const Div DIVS[] = {{"1/8", 417}, {"3/16", 625}, {"1/4", 833}, {"3/8", 1250}};
constexpr int N_DIV = sizeof(DIVS) / sizeof(DIVS[0]);

constexpr int DN = 32768;  // 1.36 s of echo at 24 kHz, int16: 64 KB
constexpr int NV = 6;      // voice pool
constexpr float CEIL = 0.32f; // where the loop saturates

enum EvType : uint8_t { EV_NOTE, EV_SPRING, EV_CUT, EV_WARP };
struct Ev {
    uint8_t type, voice;
    int8_t semis;
};

struct Voice {
    uint8_t type = V_STAB;
    dsp::Osc o[4];
    dsp::Decay env;
    dsp::SVF f;
    float att = 1, pe = 0, pk = 0, hz = 0;
};

// Schroeder allpass: a smear that makes the spring sound like a spring
template <int L> struct AP {
    float b[L] = {};
    int i = 0;
    inline float p(float x, float g) {
        float y = b[i], v = x - g * y;
        b[i] = v;
        if (++i == L) i = 0;
        return y + g * v;
    }
};

struct State {
    // ---- shared params (UI writes, audio reads)
    int voice = V_STAB, div = 1, root = 43; // G2
    int ls = 13;                            // linger in 20ths; 20 = forever
    float tone = 0.45f;
    bool siren = false;
    // UI -> audio events
    Ev q[16];
    std::atomic<uint8_t> qh{0}, qt{0};
    // audio -> UI
    volatile float dcur = 15000, wetPk = 0;
    volatile uint32_t cuts = 0;

    // ---- audio only
    Voice v[NV];
    int nextV = 0;
    dsp::Delay16<DN> dl;
    float hp = 0, lpSm = 0;
    dsp::SVF loopF;
    float dTarget = 15000, slew = 0.00004f;
    int warpLeft = 0, cutLeft = 0;
    float wetEnv = 1;
    dsp::Osc wow, flutter, sirOsc, sirLfo;
    float sirEnv = 0, sirRise = 0;
    dsp::Noise rng;
    dsp::Decay crash;
    dsp::SVF crashF;
    AP<113> a1;
    AP<241> a2;
    AP<379> a3;
    AP<563> a4;
    float comb[1201] = {};
    int ci = 0;
    float combLp = 0;
    dsp::Scope scope;

    // ---- UI only
    struct Throw {
        uint32_t at = 0;
        float lvl = 0;
        int8_t x = 0;
        uint8_t type = 0;
    } th[16];
    int thN = 0;
    uint32_t seenCuts = 0, crashAt = 0, warpAt = 0, cutAt = 0;
    float wetSm = 0; // the room meter, held so it doesn't flicker
} *S = nullptr;

void push(Ev e) {
    State &s = *S;
    uint8_t h = s.qh.load(std::memory_order_relaxed);
    uint8_t n = (h + 1) & 15;
    if (n == s.qt.load(std::memory_order_acquire)) return; // full: drop it
    s.q[h] = e;
    s.qh.store(n, std::memory_order_release);
}

void strike(int type, int semis) {
    State &s = *S;
    Voice &v = s.v[s.nextV];
    s.nextV = (s.nextV + 1) % NV;
    v.type = type;
    v.att = 0;
    switch (type) {
    case V_STAB: { // the skank: a minor seventh, voiced open
        float hz = dsp::midiHz(s.root + 12 + semis);
        static const float IV[4] = {0, 7, 10, 15};
        for (int i = 0; i < 4; ++i) v.o[i].hz(hz * powf(2.f, IV[i] / 12.f) * (1.f + 0.002f * i));
        v.f.set(fminf(hz * 5.f, 2600.f), 0.45f);
        v.env.time(0.16f);
        v.env.trigger(0.9f);
        break;
    }
    case V_PLUCK: {
        float hz = dsp::midiHz(s.root + 24 + semis);
        v.o[0].hz(hz);
        v.o[1].hz(hz * 2.f);
        v.env.time(0.45f);
        v.env.trigger(0.42f);
        v.pe = 1;
        v.pk = expf(-1.f / (0.08f * hal::RATE));
        break;
    }
    case V_RIM: {
        float hz = dsp::midiHz(s.root + 36 + semis);
        v.o[0].hz(hz * 2.f);
        v.f.set(fminf(hz * 3.f, 3500.f), 0.75f);
        v.env.time(0.035f);
        v.env.trigger(0.9f);
        v.pe = 1;
        v.pk = expf(-1.f / (0.012f * hal::RATE));
        v.att = 1;
        break;
    }
    case V_DROP: { // the boom: a sine that falls onto its note
        v.hz = dsp::midiHz(s.root + semis);
        v.env.time(0.42f);
        v.env.trigger(0.85f);
        v.pe = 1;
        v.pk = expf(-1.f / (0.05f * hal::RATE));
        v.att = 1;
        break;
    }
    }
}

inline float voiceTick(Voice &v) {
    if (v.env.v < 0.0004f) return 0;
    if (v.att < 1.f) v.att += 1.f / (0.002f * hal::RATE);
    float e = v.env.tick() * v.att;
    switch (v.type) {
    case V_STAB: {
        float x = (v.o[0].saw() + v.o[1].saw() + v.o[2].saw() + v.o[3].saw()) * 0.25f;
        return v.f.bp(x) * 1.8f * e;
    }
    case V_PLUCK: {
        float m = v.o[1].sine() * 0.9f * v.pe;
        v.pe *= v.pk;
        return v.o[0].pmSine(m) * e;
    }
    case V_RIM: {
        float n = (int32_t)(v.o[2].phase = v.o[2].phase * 1664525u + 1013904223u) * (1.f / 2147483648.f);
        float t = v.o[0].sine() * v.pe;
        v.pe *= v.pk;
        return (v.f.bp(n) * 1.2f + t * 0.6f) * e;
    }
    case V_DROP: {
        v.o[0].inc = dsp::hzToInc(v.hz * (1.f + 3.f * v.pe));
        v.pe *= v.pk;
        return v.o[0].sine() * e;
    }
    }
    return 0;
}

// fractional read so the echo time can glide (and the tape bends in pitch)
inline float readAt(const dsp::Delay16<DN> &d, float t) {
    if (t < 2) t = 2;
    if (t > DN - 3) t = DN - 3;
    int i = (int)t;
    float f = t - i;
    return d.tap(i) * (1.f - f) + d.tap(i + 1) * f;
}

void render(int16_t *out, int n) {
    State &s = *S;
    // events from the keys
    uint8_t t = s.qt.load(std::memory_order_relaxed);
    while (t != s.qh.load(std::memory_order_acquire)) {
        Ev e = s.q[t];
        t = (t + 1) & 15;
        switch (e.type) {
        case EV_NOTE: strike(e.voice, e.semis); break;
        case EV_SPRING: s.crash.trigger(1.f); break;
        case EV_CUT: s.cutLeft = (int)s.dcur + 600; s.cuts = s.cuts + 1; break;
        case EV_WARP: s.warpLeft = (int)(0.7f * hal::RATE); break;
        }
    }
    s.qt.store(t, std::memory_order_release);

    // block-rate params
    float div = DIVS[s.div].ms * (hal::RATE / 1000.f);
    if (s.warpLeft > 0) {
        // the tape drags: the echo time stretches, so what's in it drops in pitch
        s.dTarget = fminf(div * 1.9f, DN - 400.f);
        if (s.dTarget < div * 1.3f) s.dTarget = div * 0.5f; // no room to stretch: rush it instead
        s.slew = 0.00025f;
        s.warpLeft -= n;
    } else {
        s.dTarget = div;
        s.slew = 0.00004f;
    }
    float cut = 220.f * powf(16.f, s.tone);
    s.loopF.set(cut, 0.3f);
    // below 1 the loop loses a little every pass; "forever" pushes it into the
    // saturator so it holds itself up
    float g = s.ls >= 20 ? 1.28f : s.ls * (0.93f / 20.f);
    s.sirLfo.hz(2.3f);
    float pk = 0;

    for (int i = 0; i < n; ++i) {
        float dry = 0;
        for (auto &v : s.v) dry += voiceTick(v);
        dry *= 0.5f;

        // dub siren: a triangle swooping on a fast LFO, slowly climbing
        float st = s.siren ? 1.f : 0.f;
        s.sirEnv += (st - s.sirEnv) * 0.002f;
        if (s.sirEnv > 0.001f) {
            s.sirRise = s.siren ? fminf(s.sirRise + 0.000004f, 0.6f) : s.sirRise;
            float hz = 520.f * (1.f + s.sirRise) * (1.f + 0.45f * s.sirLfo.sine());
            s.sirOsc.inc = dsp::hzToInc(hz);
            dry += s.sirOsc.tri() * 0.11f * s.sirEnv;
        } else {
            s.sirRise = 0;
        }

        // the spring tank: a kick of noise (enter) plus whatever is sent
        float crash = 0;
        if (s.crash.v > 0.001f) crash = s.crashF.bp(s.rng.white()) * s.crash.tick() * 1.4f;
        float send = dry + crash;
        float sp = s.a4.p(s.a3.p(s.a2.p(s.a1.p(send, 0.6f), 0.6f), 0.62f), 0.65f);
        float cb = s.comb[s.ci];
        s.combLp += (cb - s.combLp) * 0.35f;
        s.comb[s.ci] = sp + s.combLp * 0.62f;
        if (++s.ci == 1201) s.ci = 0;
        float spring = cb * 0.5f + sp * 0.3f;

        // the echo: a glide toward the target time, plus wow and flutter
        s.dcur += (s.dTarget - s.dcur) * s.slew;
        float wob = s.wow.sine() * 9.f + s.flutter.sine() * 1.4f;
        float y = readAt(s.dl, s.dcur + wob);
        // in the loop: lose the mud, close the filter, saturate like tape
        s.hp += (y - s.hp) * 0.02f;
        float fb = s.loopF.lp(y - s.hp) * g;
        fb = CEIL * dsp::softclip(fb * (1.f / CEIL));
        float in = send * 0.8f + spring * 0.35f;
        if (s.cutLeft > 0) { // empty the tape
            --s.cutLeft;
            fb = 0;
            in = 0;
            s.wetEnv *= 0.9995f;
        } else {
            s.wetEnv += (1.f - s.wetEnv) * 0.001f;
        }
        s.dl.put(in + fb);

        float wet = y * s.wetEnv;
        float a = fabsf(wet);
        if (a > pk) pk = a;
        float mix = dry * 0.75f + spring * 0.25f + wet * 0.75f;
        int16_t o = dsp::toPcm(mix * 0.85f);
        out[i] = o;
        if ((i & 3) == 0) s.scope.put(o);
    }
    s.wetPk = pk;
}

void enter() {
    if (!S) S = new (std::nothrow) State();
    if (!S) return;
    State &s = *S;
    s.rng.s ^= hal::ms() * 2654435761u;
    s.wow.hz(0.37f);
    s.flutter.hz(5.3f);
    s.crash.time(0.22f);
    s.crashF.set(2600, 0.5f);
    s.dTarget = s.dcur = DIVS[s.div].ms * (hal::RATE / 1000.f);
    hal::setAudio(render);
}
void leave() {
    delete S;
    S = nullptr;
}

void remember(int type, int semis) {
    State &s = *S;
    auto &t = s.th[s.thN];
    s.thN = (s.thN + 1) % 16;
    t.at = hal::ms();
    t.type = type;
    t.lvl = type == 9 ? 0.9f : 1.f;
    t.x = (int8_t)(semis * 7 - 42);
}

bool onKey(const hal::Key &k) {
    if (!S) return false;
    State &s = *S;
    uint32_t now = hal::ms();
    if (k.ch) {
        if (const char *p = strchr(PIANO, k.ch)) {
            int semis = (int)(p - PIANO);
            push({EV_NOTE, (uint8_t)s.voice, (int8_t)semis});
            remember(s.voice, semis);
            return true;
        }
        if (k.ch >= '1' && k.ch < '1' + N_VT) { s.voice = k.ch - '1'; return true; }
        switch (k.ch) {
        case 'z': if (s.root > 31) s.root -= 12; return true;
        case 'x': if (s.root < 55) s.root += 12; return true;
        case ' ': s.siren = !s.siren; return true;
        case 'r': push({EV_WARP, 0, 0}); s.warpAt = now; return true;
        }
    }
    switch (k.nav) {
    case hal::N_ENTER: push({EV_SPRING, 0, 0}); s.crashAt = now; remember(9, 6); break;
    case hal::N_BACK: push({EV_CUT, 0, 0}); s.cutAt = now; s.thN = 0; for (auto &t : s.th) t.lvl = 0; break;
    case hal::N_TAB: s.div = (s.div + 1) % N_DIV; break;
    case hal::N_UP: if (s.ls < 20) s.ls++; break;
    case hal::N_DOWN: if (s.ls > 0) s.ls--; break;
    case hal::N_RIGHT: s.tone = fminf(1.f, s.tone + 0.05f); break;
    case hal::N_LEFT: s.tone = fmaxf(0.f, s.tone - 0.05f); break;
    default: break;
    }
    return true;
}

// ---- the room: frames receding to a vanishing point; each throw travels
// one frame deeper on every repeat, dimmer each time
constexpr int VX = 64, VY = 71, DEPTH = 7;
inline float depthScale(float d) { return powf(0.74f, d); }

void draw(uint32_t now) {
    if (!S) { starved("RAUM", "raum"); return; }
    State &s = *S;
    Canvas &cv = hal::canvas();
    cv.fillScreen(C_VOID);
    header("RAUM", "raum");

    bool forever = s.ls >= 20;
    float per = s.dcur * (1000.f / hal::RATE); // ms per repeat
    float gv = forever ? 1.f : s.ls * (0.93f / 20.f);
    uint32_t sinceCrash = now - s.crashAt;
    float shake = s.crashAt && sinceCrash < 700 ? (1.f - sinceCrash / 700.f) * 3.f : 0.f;
    s.wetSm = fmaxf(s.wetPk, s.wetSm * 0.93f);
    float wet = s.wetSm;

    // the back wall listens: the scope, faint, across the vanishing line
    {
        int prev = 0;
        for (int i = 0; i < 120; ++i) {
            int16_t v = s.scope.s[(s.scope.w - 120 + i) & (dsp::Scope::N - 1)];
            int y = VY + v * 14 / 32768;
            if (i) cv.drawLine(4 + i - 1, prev, 4 + i, y, C_DUSK);
            prev = y;
        }
    }

    // which frame is ringing right now: the newest echo's depth
    int ringing = -1;
    for (auto &t : s.th) {
        if (t.lvl <= 0 || !t.at) continue;
        float age = (float)(now - t.at);
        int k = (int)(age / per);
        if (age - k * per < 140) { ringing = k < DEPTH ? k : DEPTH - 1; }
    }

    for (int d = DEPTH - 1; d >= 0; --d) {
        float sc = depthScale(d);
        int jx = shake > 0 ? (int)((((now / 33 + d * 7) % 5) - 2) * shake * sc) : 0;
        int w = (int)(118 * sc), h = (int)(96 * sc);
        int x = VX - w / 2 + jx, y = VY - h / 2;
        uint16_t c = d == ringing ? blend(C_EMBER, C_CLOT, (uint8_t)(120 + wet * 300 > 255 ? 255 : 120 + wet * 300))
                                  : blend(C_CLOT, C_VOID, (uint8_t)(255 - d * 28));
        cv.drawRect(x, y, w, h, c);
        if (d < 4) {
            diamond(x, y, 1, C_UMBER);
            diamond(x + w - 1, y, 1, C_UMBER);
            diamond(x, y + h - 1, 1, C_UMBER);
            diamond(x + w - 1, y + h - 1, 1, C_UMBER);
        }
    }
    // corner rails, so it reads as a room and not a stack of boxes
    {
        float sc = depthScale(DEPTH - 1);
        int w0 = 118, h0 = 96, w1 = (int)(118 * sc), h1 = (int)(96 * sc);
        cv.drawLine(VX - w0 / 2, VY - h0 / 2, VX - w1 / 2, VY - h1 / 2, C_ASH);
        cv.drawLine(VX + w0 / 2 - 1, VY - h0 / 2, VX + w1 / 2 - 1, VY - h1 / 2, C_ASH);
        cv.drawLine(VX - w0 / 2, VY + h0 / 2 - 1, VX - w1 / 2, VY + h1 / 2 - 1, C_ASH);
        cv.drawLine(VX + w0 / 2 - 1, VY + h0 / 2 - 1, VX + w1 / 2 - 1, VY + h1 / 2 - 1, C_ASH);
    }

    // the siren: a beam swinging round the room while it wails
    if (s.siren) {
        for (int j = 0; j < 2; ++j) {
            float a = now * 0.0045f + j * 3.14159f;
            float sw = sinf(now * 0.0144f); // the same swoop you hear
            int ex = VX + (int)(cosf(a) * 58), ey = VY + (int)(sinf(a) * 46);
            cv.drawLine(VX, VY, ex, ey, blend(C_BLOOD, C_VOID, (uint8_t)(150 + 90 * sw)));
            diamond(ex, ey, 1, C_EMBER);
        }
    }

    // the throws and their echoes
    static const int8_t TY[10] = {-24, -8, -34, 30, 0, 0, 0, 0, 0, 8};
    for (auto &t : s.th) {
        if (t.lvl <= 0 || !t.at) continue;
        float age = (float)(now - t.at);
        int k = (int)(age / per);
        float frac = (age - k * per) / per;
        float lvl = t.lvl * powf(gv, (float)k);
        if (!forever && lvl < 0.03f) { t.lvl = 0; continue; }
        if (forever) lvl = fmaxf(lvl, fminf(1.f, 0.3f + wet / CEIL)); // it's feeding itself now
        // the further it's gone, the deeper it sits
        float d = k < DEPTH - 1 ? (float)k : DEPTH - 1 + 0.2f * sinf(age * 0.002f);
        float sc = depthScale(d);
        int x = VX + (int)(t.x * sc), y = VY + (int)(TY[t.type] * sc);
        bool hit = frac < 0.16f;
        uint8_t b = (uint8_t)fminf(255.f, lvl * 255.f * (hit ? 1.f : 0.7f));
        int r = (int)(4 * sc) + (hit ? 1 : 0);
        uint16_t c = ramp(b);
        if (t.type == 9) { // the spring: a coil, not a gem
            for (int j = 0; j < 5; ++j) cv.drawCircle(x - 6 + j * 3, y, r + 1, c);
        } else {
            diamond(x, y, r < 1 ? 1 : r, c, t.type != V_RIM);
        }
        if (hit && k > 0) cv.drawCircle(x, y, r + 2 + (int)(frac * 40), blend(c, C_VOID, 120));
    }

    // a cut: the room goes dark from the front back
    uint32_t sinceCut = now - s.cutAt;
    if (s.cutAt && sinceCut < 600) textCentre("cut", VX, VY - 4, blend(C_GLOW, C_VOID, (uint8_t)(255 - sinceCut * 255 / 600)));

    // ---- panel
    char b[40];
    int px = 132;
    frame(px - 4, 22, 110, 96, C_CLOT, C_UMBER);
    text("voice", px, 26, C_DIM);
    text(VNAME[s.voice], px + 38, 26, C_GLOW);
    snprintf(b, sizeof b, "%d", s.voice + 1);
    textRight(b, px + 102, 26, C_DIM);
    text("echo", px, 38, C_DIM);
    text(DIVS[s.div].name, px + 38, 38, C_BONE);
    snprintf(b, sizeof b, "%dms", (int)(per + 0.5f));
    textRight(b, px + 102, 38, s.warpAt && now - s.warpAt < 1200 ? C_GLOW : C_EMBER);
    if (forever) {
        text("linger", px, 50, C_DIM);
        // "forever" breathes with what's still in the tape
        uint8_t a = (uint8_t)(150 + 105 * (0.5f + 0.5f * sinf(now * 0.004f)));
        text("forever", px + 40, 50, blend(C_GLOW, C_RUST, a));
    } else {
        meter("linger", px, 50, px + 40, 62, s.ls / 20.f);
    }
    meter("tone", px, 62, px + 40, 62, s.tone);
    // wet level: how much is still in the room
    text("room", px, 74, C_DIM);
    int wl = (int)fminf(62.f, wet / CEIL * 62.f);
    cv.drawRect(px + 40, 75, 62, 5, C_CLOT);
    if (wl > 0) cv.fillRect(px + 40, 75, wl, 5, wl > 50 ? C_GLOW : C_EMBER);
    snprintf(b, sizeof b, "%s%d", noteName(s.root), s.root / 12 - 1);
    text("key", px, 86, C_DIM);
    text(b, px + 38, 86, C_BONE);
    if (s.siren) {
        uint8_t a = (uint8_t)(128 + 127 * sinf(now * 0.03f));
        textRight("SIREN", px + 102, 86, blend(C_GLOW, C_BLOOD, a));
    }
    const char *st = s.cutAt && sinceCut < 900 ? "emptied"
                     : s.warpAt && now - s.warpAt < 1000 ? "the tape drags"
                     : forever ? "it keeps itself"
                     : wet > 0.02f ? "still ringing" : "waiting";
    text(st, px, 104, forever ? C_GLOW : C_EMBER);
    footer("a-k throw 1-4 voice tab time ent spring");
}
} // namespace

const Rite RITE_RAUM = {"RAUM", "raum", "a dub chamber: throw sounds into the void", enter, leave, onKey, draw};
