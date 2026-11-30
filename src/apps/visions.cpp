// VISIONS — nine visions in the blood ramp, each one playable.
//   ASCII 3D (a character-cell renderer with a z-buffer):
//     1 torus    arrows spin it by hand, with momentum
//     2 navi     the Wired's motto wrapped round a sphere; type your own words
//     3 solids   heptagram prism, icosahedron, tesseract, star tetrahedron
//     4 tunnel   arrows steer, enter boosts
//   pixel fields (half-res, 2x2):
//     5 plasma   arrows move a stirring point that ripples the field
//     6 gate     an Oblivion-gate throat; arrows look around, enter pulses
//     7 ashfire  arrows blow the wind; typed letters burn into the fire
//     8 rain     Daedric glyph rain; arrows tilt it, typed letters fall
//     9 kaleido  heptagram kaleidoscope; arrows change the fold, enter bursts
//
// And some things are only shown to those who look long enough, or who know
// the old ways in.
//
// keys  tab / 1-9 vision   arrows play   enter act   space pause   0 sound
#include "../daedric_glyphs.h"
#include "../dsp.h"
#include "../rite.h"
#include "../theme.h"
#include "../vox.h"
#include <math.h>
#include <new>
#include <stdio.h>
#include <string.h>

using namespace theme;

namespace {
constexpr int N_VIS = 9;
const char *const NAMES[N_VIS] = {"torus", "navi", "solids", "tunnel", "plasma", "gate", "ashfire", "rain", "kaleido"};
const char *const HINTS[N_VIS] = {
    "arrows spin  space pause  tab next",   "type words  arrows turn  tab next",
    "arrows turn  ent next solid  tab",     "arrows steer  ent boost  tab next",
    "arrows stir  space pause  tab next",   "arrows look  ent pulse  tab next",
    "type to burn  arrows wind  tab next",  "type to rain  arrows tilt  tab next",
    "arrows fold  ent burst  tab next",
};
constexpr int TOP = 19, BOT = 123; // the stage between header and footer

// ---- ASCII stage ----------------------------------------------------------
constexpr int COLS = 40, ROWS = 13, AOY = 20;
const char LUM[] = ".,-~:;=!*#$@";
constexpr int NLUM = sizeof(LUM) - 1;
const char MOTTO[] = "LETALLTHECHILDRENOFTHEWIREDBECONNECTED";

// ---- pixel stage ----------------------------------------------------------
constexpr int VW = 120, VH = 52, POY = 20;

// ---- the hidden things ----------------------------------------------------
enum Egg : uint8_t { E_NONE, E_EYE, E_LIBRARY, E_LAYER, E_SIGIL, E_ELRIEL, N_EGG };
const char *const EGG_NAME[N_EGG] = {"", "the eye", "the library", "the hidden layer", "the sigil", "elriel"};
// what each vision becomes if you simply keep looking
const Egg GAZE[N_VIS] = {E_EYE, E_EYE, E_SIGIL, E_LIBRARY, E_LAYER, E_LIBRARY, E_LAYER, E_ELRIEL, E_EYE};
constexpr uint32_t GAZE_MS = 66600;
const char URL1[] = "libraryofelriel.neocities.org";
const char URL2[] = "hiddenlayermedia.neocities.org";
uint8_t found = 0; // secrets seen this session (bitmask over Egg)

struct State {
    int vis = 0;
    float t = 0, speed = 1.f;
    bool paused = false, sound = true;
    uint32_t lastKey = 0, visAt = 0;
    // input-driven controls (eased)
    float ax = 0, ay = 0;   // arrow axes, -1..1, decay toward 0
    float vx = 0, vy = 0;   // momentum (torus/navi/solids)
    float px = 0, py = 0;   // a position (stir point, steer, look, wind)
    float boost = 0, pulse = 0;
    int fold = 7;
    // ASCII stage
    float a = 0, b = 0, tilt = 0.6f;
    char ch[ROWS][COLS];
    uint8_t lum[ROWS][COLS];
    float zb[ROWS][COLS];
    int solid = 0;
    char navi[48];
    int naviLen = 0;
    uint32_t typedAt = 0;
    // pixel stage
    uint8_t ang[VH][VW], dist[VH][VW];
    bool tablesBuilt = false;
    uint8_t fire[VH + 1][VW];
    char burn[8];
    int burnN = 0;
    struct Ember {
        float x, y, vy;
        uint8_t life;
    } embers[24];
    struct Drop {
        float x, y, v;
        char g;
        uint8_t len, typed;
    } drops[26];
    // secrets
    char typed[8] = {};
    uint8_t seq[8] = {};
    Egg egg = E_NONE;
    uint32_t eggAt = 0;
    // sound
    dsp::Noise rng;
    dsp::SVF windF;
    dsp::Osc lfo, tone, tone2, blip, choir[3];
    dsp::Decay blipEnv;
    volatile float level = 0.5f, choirAmp = 0, choirT = 0;
    volatile float blipHz = 0;
    vox::Voice voice;
    vox::Reader rd;
} *S = nullptr;

void tick(float hz) { S->blipHz = hz; } // a small sound for an action

// ===================================================================== sound
void render(int16_t *out, int n) {
    State &s = *S;
    for (int i = 0; i < n; ++i) {
        float x = 0;
        if ((i & 31) == 0) {
            float l = s.lfo.sine();
            s.windF.set(250.f + 700.f * (0.5f + 0.5f * l) * (1 + s.vis * 0.12f) + 900.f * s.boost, 0.9f);
            if (s.blipHz > 0) {
                s.blip.hz(s.blipHz);
                s.blipEnv.trigger(0.35f);
                s.blipHz = 0;
            }
            s.choirAmp += (s.choirT - s.choirAmp) * 0.01f;
        }
        if (s.sound) {
            x = s.windF.bp(s.rng.white()) * 0.12f + (s.tone.sine() + s.tone2.sine()) * 0.035f;
            if (s.blipEnv.v > 0.001f) x += s.blip.tri() * s.blipEnv.tick() * 0.2f;
        }
        // a revelation brings a choir and a voice, sound on or off
        if (s.choirAmp > 0.001f) {
            float c = (s.choir[0].sine() + s.choir[1].sine() + s.choir[2].sine() * 0.7f) * s.choirAmp * 0.09f;
            x = x * (1.f - s.choirAmp * 0.7f) + c;
        }
        s.rd.step(s.voice);
        x += s.voice.tick() * 0.8f;
        out[i] = dsp::toPcm(x);
    }
}

void retone() {
    static const float ROOTS[N_VIS] = {55.f, 49.f, 61.7f, 41.2f, 55.f, 41.2f, 36.7f, 61.7f, 49.f};
    S->tone.hz(ROOTS[S->vis]);
    S->tone2.hz(ROOTS[S->vis] * 1.498f);
}

// =============================================================== ASCII stage
void aclear() {
    memset(S->ch, ' ', sizeof(S->ch));
    memset(S->lum, 0, sizeof(S->lum));
    memset(S->zb, 0, sizeof(S->zb));
}

inline void plot(int x, int y, float ooz, float L, char override = 0) {
    if (x < 0 || x >= COLS || y < 0 || y >= ROWS) return;
    if (ooz <= S->zb[y][x]) return;
    S->zb[y][x] = ooz;
    L = L < 0 ? 0 : L > 1 ? 1 : L;
    S->ch[y][x] = override ? override : LUM[(int)(L * (NLUM - 1))];
    S->lum[y][x] = (uint8_t)(70 + L * 185);
}

void torus() {
    float cA = cosf(S->a), sA = sinf(S->a), cB = cosf(S->b), sB = sinf(S->b);
    const float K2 = 5, K1 = 18;
    for (float th = 0; th < 6.283f; th += 0.09f) {
        float ct = cosf(th), st = sinf(th);
        for (float ph = 0; ph < 6.283f; ph += 0.035f) {
            float cp = cosf(ph), sp = sinf(ph);
            float cx = 2 + ct, cy = st;
            float x = cx * (cB * cp + sA * sB * sp) - cy * cA * sB;
            float y = cx * (sB * cp - sA * cB * sp) + cy * cA * cB;
            float z = K2 + cA * cx * sp + cy * sA;
            float ooz = 1 / z;
            int xp = (int)(COLS / 2 + K1 * 1.33f * ooz * x);
            int yp = (int)(ROWS / 2 - K1 * 0.42f * ooz * y);
            float L = cp * ct * sB - cA * ct * sp - sA * st + cB * (cA * st - ct * sA * sp);
            if (L > 0) plot(xp, yp, ooz, L * 0.7f);
        }
    }
}

void navi() {
    const float R = 1.f, K2 = 3.2f, K1 = 16.f;
    float spin = S->a, tl = S->tilt * 0.5f;
    float ct = cosf(tl), st = sinf(tl);
    const char *txt = S->naviLen ? S->navi : MOTTO;
    int tlen = S->naviLen ? S->naviLen : (int)sizeof(MOTTO) - 1;
    for (int la = 0; la < 36; ++la) {
        float lat = -1.5708f + la * 3.14159f / 35;
        for (int lo = 0; lo < 116; ++lo) {
            float lon = lo * 6.2831853f / 116 + spin;
            float x = R * cosf(lat) * cosf(lon), y = R * sinf(lat), z = R * cosf(lat) * sinf(lon);
            float y2 = y * ct - z * st, z2 = y * st + z * ct;
            if (z2 > 0.15f) continue; // back face
            float ooz = 1 / (K2 + z2);
            int xp = (int)(COLS / 2 + K1 * 1.33f * ooz * x);
            int yp = (int)(ROWS / 2 - K1 * 0.98f * ooz * y2);
            float L = (-x * 0.5f + y2 * 0.6f - z2 * 0.62f);
            // the words run along the equator band and every sixth meridian
            char c = (lo % 6 == 0 || la % 6 == 0) ? txt[(lo / 2 + la * 3) % tlen] : 0;
            plot(xp, yp, ooz, 0.25f + L * 0.75f, c);
        }
    }
}

struct V3 {
    float x, y, z;
};
void project(V3 p, int &xp, int &yp, float &ooz) {
    float cA = cosf(S->a), sA = sinf(S->a), cB = cosf(S->tilt), sB = sinf(S->tilt);
    float x = p.x * cA + p.z * sA, z = -p.x * sA + p.z * cA;
    float y = p.y * cB - z * sB;
    z = p.y * sB + z * cB;
    ooz = 1.f / (z + 4.f);
    xp = (int)(COLS / 2 + 22.f * 1.33f * ooz * x);
    yp = (int)(ROWS / 2 - 22.f * 1.0f * ooz * y);
}
void edge(V3 a, V3 b) {
    int x0, y0, x1, y1;
    float z0, z1;
    project(a, x0, y0, z0);
    project(b, x1, y1, z1);
    int n = abs(x1 - x0) > abs(y1 - y0) ? abs(x1 - x0) : abs(y1 - y0);
    if (n == 0) n = 1;
    for (int i = 0; i <= n; ++i) {
        float t = (float)i / n;
        float ooz = z0 + (z1 - z0) * t;
        int x = x0 + (int)roundf((x1 - x0) * t), y = y0 + (int)roundf((y1 - y0) * t);
        float dx = x1 - x0, dy = (y1 - y0) * 2.f;
        char c = fabsf(dx) > 2 * fabsf(dy) ? '-' : fabsf(dy) > 2 * fabsf(dx) ? '|' : (dx * dy > 0 ? '\\' : '/');
        plot(x, y, ooz, (ooz - 0.17f) * 5.f, c);
    }
    int xp, yp;
    float o;
    project(a, xp, yp, o);
    plot(xp, yp, o + 0.001f, 1.f, '@');
}
void solids() {
    if (S->solid == 0) { // heptagram prism: the {7/3} star at two depths
        V3 top[7], bot[7];
        for (int i = 0; i < 7; ++i) {
            float t = i * 6.2831853f / 7;
            top[i] = {cosf(t) * 1.4f, 0.55f, sinf(t) * 1.4f};
            bot[i] = {cosf(t) * 1.4f, -0.55f, sinf(t) * 1.4f};
        }
        for (int i = 0; i < 7; ++i) {
            edge(top[i], top[(i + 3) % 7]);
            edge(bot[i], bot[(i + 3) % 7]);
            edge(top[i], bot[i]);
        }
    } else if (S->solid == 1) { // icosahedron
        const float p = 1.618f * 0.75f, q = 0.75f;
        V3 v[12] = {{-q, p, 0}, {q, p, 0}, {-q, -p, 0}, {q, -p, 0}, {0, -q, p}, {0, q, p},
                    {0, -q, -p}, {0, q, -p}, {p, 0, -q}, {p, 0, q}, {-p, 0, -q}, {-p, 0, q}};
        for (int i = 0; i < 12; ++i)
            for (int j = i + 1; j < 12; ++j) {
                float dx = v[i].x - v[j].x, dy = v[i].y - v[j].y, dz = v[i].z - v[j].z;
                if (fabsf(dx * dx + dy * dy + dz * dz - 4 * q * q) < 0.05f) edge(v[i], v[j]);
            }
    } else if (S->solid == 2) { // tesseract shadow: the inner cube breathes
        float s1 = 1.1f, s2 = 0.45f + 0.15f * sinf(S->b * 2);
        V3 o[8], in[8];
        for (int i = 0; i < 8; ++i) {
            float x = i & 1 ? 1 : -1, y = i & 2 ? 1 : -1, z = i & 4 ? 1 : -1;
            o[i] = {x * s1, y * s1, z * s1};
            in[i] = {x * s2, y * s2, z * s2};
        }
        for (int i = 0; i < 8; ++i)
            for (int bit = 1; bit < 8; bit <<= 1)
                if (!(i & bit)) {
                    edge(o[i], o[i | bit]);
                    edge(in[i], in[i | bit]);
                }
        for (int i = 0; i < 8; ++i) edge(o[i], in[i]);
    } else { // star tetrahedron: two tetrahedra through each other
        const float k = 1.05f;
        V3 t1[4] = {{k, k, k}, {k, -k, -k}, {-k, k, -k}, {-k, -k, k}};
        V3 t2[4] = {{-k, -k, -k}, {-k, k, k}, {k, -k, k}, {k, k, -k}};
        for (int i = 0; i < 4; ++i)
            for (int j = i + 1; j < 4; ++j) {
                edge(t1[i], t1[j]);
                edge(t2[i], t2[j]);
            }
    }
}

void tunnel() {
    float t = S->b * 2.f + S->boost * 3.f;
    float cx = S->px * 9.f + sinf(t * 0.35f) * 3.f, cy = S->py * 3.f;
    for (int y = 0; y < ROWS; ++y)
        for (int x = 0; x < COLS; ++x) {
            float dx = (x - COLS / 2 + 0.5f - cx) * 0.75f, dy = (y - ROWS / 2 + 0.5f - cy) * 1.6f;
            float d = sqrtf(dx * dx + dy * dy) + 0.001f;
            float ang = atan2f(dy, dx) + S->a * 0.5f;
            float depth = 18.f / d + t * 2.f;
            int ring = (int)depth, spoke = (int)((ang + 3.1416f) * 7 / 6.2832f * 2);
            float L = fminf(1.f, d / 14.f);
            bool on = ((ring + spoke) & 1);
            char c = on ? LUM[(int)(L * (NLUM - 1))] : (ring % 3 == 0 ? '.' : ' ');
            if (c == ' ') continue;
            S->ch[y][x] = c;
            S->lum[y][x] = (uint8_t)(40 + L * 210 * (on ? 1.f : 0.5f));
        }
}

void drawAscii(uint32_t now) {
    State &s = *S;
    Canvas &cv = hal::canvas();
    cv.setFont(&fonts::Font0);
    cv.setTextSize(1);
    // bright cells get a dim halo behind them: a cheap bloom
    for (int y = 0; y < ROWS; ++y)
        for (int x = 0; x < COLS; ++x)
            if (s.lum[y][x] > 205) cv.fillRect(x * 6 - 1, AOY + y * 8, 8, 8, C_ASH);
    for (int y = 0; y < ROWS; ++y)
        for (int x = 0; x < COLS; ++x) {
            char c = s.ch[y][x];
            if (c == ' ') continue;
            cv.setTextColor(ramp(s.lum[y][x]));
            cv.drawChar(c, x * 6, AOY + y * 8);
        }
    int sl = (now / 16) % 104;
    cv.drawFastHLine(0, AOY + sl, 240, C_DUSK); // a CRT sweep
}

// =============================================================== pixel stage
int8_t sin8(uint8_t a) { // -127..127
    static int8_t t[256];
    static bool built = false;
    if (!built) {
        for (int i = 0; i < 256; ++i) t[i] = (int8_t)(127 * sinf(i * 6.2831853f / 256));
        built = true;
    }
    return t[a];
}
inline void cell(int x, int y, uint16_t c) { hal::canvas().fillRect(x * 2, POY + y * 2, 2, 2, c); }

void plasma() {
    int t = (int)(S->t * 40);
    float sx = VW / 2 + S->px * 50.f, sy = VH / 2 + S->py * 22.f; // the stirring point
    for (int y = 0; y < VH; ++y)
        for (int x = 0; x < VW; ++x) {
            float dx = x - sx, dy = (y - sy) * 2.f;
            int ripple = (int)(sqrtf(dx * dx + dy * dy) * 5.f);
            int v = sin8(x * 3 + t) + sin8(y * 5 - t * 2 / 3) + sin8((x + y) * 2 + t / 2) + sin8(ripple - t * 2);
            uint8_t u = (uint8_t)((v + 508) * 255 / 1016);
            int val = sin8(u + t / 3) + 128;
            // a glint where the ripple crests near the stirring point
            if (ripple < 90 && ((ripple - t * 2) & 31) < 3) val = val + 70 > 255 ? 255 : val + 70;
            cell(x, y, ramp((uint8_t)val));
        }
    int qx = (int)(sx * 2), qy = POY + (int)(sy * 2);
    diamond(qx, qy, 2, C_BONE, false);
}

void buildTunnel() {
    for (int y = 0; y < VH; ++y)
        for (int x = 0; x < VW; ++x) {
            float dx = x - VW / 2 + 0.5f, dy = (y - VH / 2 + 0.5f) * 1.1f;
            float d = sqrtf(dx * dx + dy * dy) + 0.5f;
            S->dist[y][x] = (uint8_t)((int)(900.f / d) & 255);
            S->ang[y][x] = (uint8_t)(128 * atan2f(dy, dx) / 3.14159f);
        }
    S->tablesBuilt = true;
}

void gate() {
    if (!S->tablesBuilt) buildTunnel();
    int t = (int)(S->t * 60);
    int ox = (int)(S->px * 14), oy = (int)(S->py * 6); // looking around shifts the throat
    int pulseRing = S->pulse > 0 ? (int)((1.f - S->pulse) * 255) : -999;
    for (int y = 0; y < VH; ++y)
        for (int x = 0; x < VW; ++x) {
            int sx = x - ox, sy = y - oy;
            sx = sx < 0 ? 0 : sx >= VW ? VW - 1 : sx;
            sy = sy < 0 ? 0 : sy >= VH ? VH - 1 : sy;
            uint8_t d = S->dist[sy][sx], a = S->ang[sy][sx];
            uint8_t u = d + t, v = a * 2 + t / 4;
            int pat = ((u >> 4) ^ (v >> 4)) & 1 ? 150 : 40;
            pat += sin8(u * 2 + v) / 3;
            if (abs((int)d - pulseRing) < 10) pat += 120; // the pulse travelling down
            int dx = sx - VW / 2, dy = sy - VH / 2;
            int fade = dx * dx + dy * dy * 4;
            int k = fade > 2400 ? 255 : fade * 255 / 2400;
            int val = pat * k / 255;
            cell(x, y, ramp((uint8_t)(val < 0 ? 0 : val > 255 ? 255 : val)));
        }
    // the rim: runes turning round the gate
    Canvas &cv = hal::canvas();
    int cx = 120 + ox * 2, cy = POY + VH + oy * 2;
    cv.drawEllipse(cx, cy, 112, 50, C_BLOOD);
    const char *ring = "OBLIVIONGATE";
    for (int i = 0; i < 12; ++i) {
        float a = i * 6.2831853f / 12 + S->t * 0.25f;
        char g[2] = {ring[i], 0};
        int gx = cx + (int)(cosf(a) * 106) - 4, gy = cy + (int)(sinf(a) * 46) - 8;
        if (gy > TOP && gy < BOT - 12) glyphs(DAEDRIC_S, g, gx, gy, (i + (int)(S->t * 3)) % 12 == 0 ? C_GLOW : C_RUST);
    }
}

void ashfire() {
    State &s = *S;
    auto &f = s.fire;
    for (int x = 0; x < VW; ++x) f[VH][x] = (s.rng.next() % 100) < 55 ? 255 : 60;
    int wind = (int)roundf(s.px * 2.f); // -2..2 columns of drift per row
    for (int y = 0; y < VH; ++y)
        for (int x = 0; x < VW; ++x) {
            int r = (int)(s.rng.next() % 3) - 1 + (wind && (s.rng.next() & 1) ? (wind > 0 ? -1 : 1) : 0);
            int sx = x + r;
            sx = sx < 0 ? 0 : sx >= VW ? VW - 1 : sx;
            int y2 = y + 2 > VH ? VH : y + 2;
            int v = (f[y + 1][sx] * 2 + f[y + 1][x] + f[y2][x]) / 4;
            v -= 3 + (s.rng.next() & 3) + (s.py > 0.2f ? 2 : 0) - (s.py < -0.2f ? 2 : 0);
            f[y][x] = v < 0 ? 0 : v > 255 ? 255 : v;
        }
    // typed letters burn into the fire: rasterise them, then pour in heat
    Canvas &cv = hal::canvas();
    if (s.burnN) {
        cv.fillRect(0, POY, 240, VH * 2, 0); // true black: C_VOID isn't zero
        cv.setFont(&fonts::Font0);
        cv.setTextSize(4);
        cv.setTextColor(0xFFFF);
        int w = s.burnN * 24, x0 = 120 - w / 2;
        for (int i = 0; i < s.burnN; ++i) cv.drawChar(s.burn[i], x0 + i * 24, POY + 40);
        cv.setTextSize(1);
        const uint16_t *buf = (const uint16_t *)cv.getBuffer();
        for (int y = 0; y < VH; ++y)
            for (int x = 0; x < VW; ++x)
                if (buf[(POY + y * 2) * 240 + x * 2] == 0xFFFF) f[y][x] = 255;
        s.burnN = 0;
    }
    for (int y = 0; y < VH; ++y)
        for (int x = 0; x < VW; ++x) cell(x, y, ramp(f[y][x]));
    // embers lifting off the top of the flames
    for (auto &e : s.embers) {
        if (!e.life) {
            if (s.rng.next() % 9) continue;
            e = {(float)(s.rng.next() % 240), (float)(POY + 60 + s.rng.next() % 40), 0.6f + (s.rng.next() % 100) / 90.f, 255};
        }
        e.y -= e.vy;
        e.x += s.px * 1.2f + ((int)(s.rng.next() % 3) - 1) * 0.4f;
        e.life = e.life > 6 ? e.life - 6 : 0;
        if (e.y < TOP) e.life = 0;
        cv.drawPixel((int)e.x, (int)e.y, ramp(e.life));
    }
}

void glyphRain() {
    State &s = *S;
    Canvas &cv = hal::canvas();
    cv.fillRect(0, TOP, 240, BOT - TOP, C_VOID);
    for (int i = 0; i < 26; ++i) {
        auto &d = s.drops[i];
        if (d.v == 0 || d.y > 150) {
            d.x = i * 9.4f;
            d.y = -(float)(s.rng.next() % 80);
            d.v = 0.6f + (s.rng.next() % 100) / 70.f;
            d.len = 3 + s.rng.next() % 5;
            d.typed = 0;
        }
        if (!s.paused) {
            d.y += d.v * s.speed * (1.f + s.boost);
            d.x += s.px * 0.8f;
            if (d.x < -8) d.x += 244;
            if (d.x > 236) d.x -= 244;
        }
        for (int j = 0; j < d.len; ++j) {
            int y = (int)d.y - j * 16;
            if (y < TOP - 10 || y > BOT - 4) continue;
            char g[2] = {d.typed ? d.g : (char)('A' + ((i * 7 + j * 3 + (int)(d.y / 16)) % 26)), 0};
            uint16_t c = j == 0 ? (d.typed ? C_BONE : C_GLOW) : blend(d.typed ? C_EMBER : C_RUST, C_VOID, 255 - j * 255 / d.len);
            glyphs(DAEDRIC_S, g, (int)d.x, y, c);
            if (j == 0 && d.typed) { // a typed stream shows its letter as it falls
                char l[2] = {(char)(d.g | 32), 0};
                text(l, (int)d.x + 1, y + 17, C_DIM);
            }
        }
    }
}

void kaleido() {
    State &s = *S;
    Canvas &cv = hal::canvas();
    cv.fillRect(0, TOP, 240, BOT - TOP, C_VOID);
    float t = s.t;
    const int cx = 120, cy = POY + VH;
    int n = s.fold;
    float burst = s.pulse;
    for (int ring = 0; ring < 6; ++ring) {
        float r = 10 + ring * 9 + 4 * sinf(t * 1.3f + ring) + burst * 14 * (ring + 1) / 6;
        float rot = t * (ring & 1 ? -0.4f : 0.3f) + ring * 0.4f + s.px * ring * 0.3f;
        int step = n >= 7 ? 2 + ring % 2 : 2;
        int px[9], py[9];
        for (int i = 0; i < n; ++i) {
            float a = rot + i * 6.2831853f / n;
            px[i] = cx + (int)(cosf(a) * r * 1.6f);
            py[i] = cy + (int)(sinf(a) * r);
        }
        uint16_t c = ramp((uint8_t)(80 + ring * 28 + 40 * sinf(t + ring)));
        for (int i = 0; i < n; ++i) cv.drawLine(px[i], py[i], px[(i + step) % n], py[(i + step) % n], c);
        for (int i = 0; i < n; ++i) diamond(px[i], py[i], 1 + (ring == 5), C_GLOW);
    }
    for (int i = 0; i < n; ++i) {
        float a = t * 0.9f + i * 6.2831853f / n;
        float r = 30 + 22 * sinf(t * 2.1f) + burst * 20;
        cv.fillCircle(cx + (int)(cosf(a) * r * 1.6f), cy + (int)(sinf(a) * r), 2, C_BONE);
    }
    char b[8];
    snprintf(b, sizeof b, "%d-fold", n);
    text(b, 4, BOT - 10, C_DIM);
}

// ============================================================ the revelations
uint32_t hash32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352d;
    x ^= x >> 15;
    x *= 0x846ca68b;
    return x ^ (x >> 16);
}

// The two addresses, decoding letter by letter out of noise.
void urls(uint32_t age) {
    const int y1 = 100, y2 = 110;
    const char *u[2] = {URL1, URL2};
    for (int k = 0; k < 2; ++k) {
        int n = strlen(u[k]);
        int shown = (int)((age > 2200u + k * 900u ? age - 2200 - k * 900 : 0) / 55);
        char line[40];
        for (int i = 0; i < n; ++i)
            line[i] = i < shown ? u[k][i] : (i < shown + 6 ? "#$%&@*+=<>"[hash32(age / 60 + i * 31) % 10] : ' ');
        line[n] = 0;
        int w = n * 6;
        hal::canvas().fillRect(120 - w / 2 - 3, (k ? y2 : y1) - 1, w + 6, 10, C_VOID);
        text(line, 120 - w / 2, k ? y2 : y1, shown >= n ? (k ? C_EMBER : C_GLOW) : C_RUST);
    }
}

void eggEye(uint32_t age) {
    Canvas &cv = hal::canvas();
    cv.fillRect(0, TOP, 240, BOT - TOP, C_VOID);
    const int cx = 120, cy = 56;
    // concentric heptagram rings closing in
    for (int r = 0; r < 4; ++r) {
        float rad = 70 - r * 12 - fminf(1.f, age / 2500.f) * 10;
        float rot = age * 0.0003f * (r & 1 ? -1 : 1);
        for (int i = 0; i < 7; ++i) {
            float a = rot + i * 6.2831853f / 7, b = rot + (i + 3) * 6.2831853f / 7;
            cv.drawLine(cx + (int)(cosf(a) * rad * 1.5f), cy + (int)(sinf(a) * rad * 0.7f),
                        cx + (int)(cosf(b) * rad * 1.5f), cy + (int)(sinf(b) * rad * 0.7f), r == 0 ? C_CLOT : C_DUSK);
        }
    }
    // the lids open, and blink now and then
    float open = fminf(1.f, age / 1800.f);
    uint32_t bl = age % 5200;
    if (bl > 5000) open *= fabsf((bl - 5100) / 100.f);
    const int W = 70;
    for (int x = -W; x <= W; ++x) {
        float k = 1.f - (float)(x * x) / (W * W);
        int h = (int)(k * 30 * open);
        cv.drawPixel(cx + x, cy - h, C_EMBER);
        cv.drawPixel(cx + x, cy + h, C_EMBER);
        if (x % 9 == 0 && h > 2) cv.drawLine(cx + x, cy - h, cx + x * 1.1f, cy - h - 6, C_RUST); // lashes
    }
    // the iris follows something only it can see
    float gx = sinf(age * 0.0011f) * 16, gy = cosf(age * 0.0008f) * 3;
    int ir = (int)(22 * open);
    for (int r = ir; r > 0; r -= 2) cv.drawCircle(cx + (int)gx, cy + (int)gy, r, ramp((uint8_t)(120 + r * 5)));
    if (open > 0.3f) { // the pupil, with a rune burning in it
        cv.fillCircle(cx + (int)gx, cy + (int)gy, (int)(9 * open), C_VOID);
        glyphsCentre(DAEDRIC_S, "E", cx + (int)gx, cy + (int)gy - 8, C_GLOW);
    }
    // trim what spilled past the lids
    for (int x = -W - 2; x <= W + 2; ++x) {
        float k = 1.f - (float)(x * x) / (W * W);
        int h = k > 0 ? (int)(k * 30 * open) : 0;
        cv.drawFastVLine(cx + x, TOP, cy - h - TOP, C_VOID);
        cv.drawFastVLine(cx + x, cy + h + 1, 96 - (cy + h + 1), C_VOID);
    }
}

void eggLibrary(uint32_t age) {
    Canvas &cv = hal::canvas();
    cv.fillRect(0, TOP, 240, BOT - TOP, C_VOID);
    const int vx = 120, vy = 52; // vanishing point
    float z0 = age * 0.0009f;    // walking forward
    // shelves on both sides, receding; book spines between the planks
    for (int i = 14; i >= 1; --i) {
        float z = i - fmodf(z0, 1.f);
        float s = 1.f / z;
        int xl = vx - (int)(150 * s), xr = vx + (int)(150 * s);
        int yt = vy - (int)(60 * s), yb = vy + (int)(60 * s);
        uint8_t bright = (uint8_t)fminf(255.f, 255 * s * 1.6f);
        uint16_t plank = blend(C_UMBER, C_VOID, bright);
        cv.drawFastVLine(xl, yt, yb - yt, plank);
        cv.drawFastVLine(xr, yt, yb - yt, plank);
        for (int shelf = 0; shelf < 4; ++shelf) {
            int y = yt + (yb - yt) * shelf / 4;
            float nz = i + 1 - fmodf(z0, 1.f);
            int nxl = vx - (int)(150 / nz), nxr = vx + (int)(150 / nz);
            int ny = vy - (int)(60 / nz) + (int)(120 / nz) * shelf / 4;
            cv.drawLine(xl, y, nxl, ny, plank);
            cv.drawLine(xr, y, nxr, ny, plank);
            uint32_t h = hash32(i * 977 + shelf * 31 + (int)z0 * 131);
            int spines = 2 + h % 3;
            for (int b = 0; b < spines; ++b) {
                int bh = (int)((yb - yt) / 4 * (0.5f + ((h >> (b * 5)) & 7) / 16.f));
                uint16_t c = blend(ramp((uint8_t)(90 + ((h >> b) & 127))), C_VOID, bright);
                int bxL = xl + (nxl - xl) * (b + 1) / (spines + 1), bxR = xr + (nxr - xr) * (b + 1) / (spines + 1);
                int byT = y + (yb - yt) / 4 - bh;
                cv.drawFastVLine(bxL, byT, bh, c);
                cv.drawFastVLine(bxR, byT, bh, c);
            }
        }
    }
    // the far door, glowing
    int dw = 8 + (int)(4 * sinf(age * 0.003f));
    cv.fillRect(vx - dw / 2, vy - 12, dw, 24, C_EMBER);
    cv.drawRect(vx - dw / 2 - 2, vy - 14, dw + 4, 28, C_GLOW);
    // motes of glyphs drifting toward you
    for (int m = 0; m < 10; ++m) {
        uint32_t h = hash32(m * 7919);
        float z = 1.f + fmodf((h % 1000) / 100.f - z0 * 2.f + 100.f, 9.f);
        int x = vx + (int)(((int)(h >> 10) % 200 - 100) / z), y = vy + (int)(((int)(h >> 20) % 100 - 50) / z);
        char g[2] = {(char)('A' + h % 26), 0};
        if (z < 4) glyphs(DAEDRIC_S, g, x, y, blend(C_BONE, C_VOID, (uint8_t)(255 - z * 55)));
    }
}

void eggLayer(uint32_t age) {
    // the vision already on screen splits into slices that slide apart,
    // and the layer beneath shows through the gaps
    Canvas &cv = hal::canvas();
    uint16_t *buf = (uint16_t *)cv.getBuffer();
    static uint16_t row[240];
    float peel = fminf(1.f, age / 3000.f);
    for (int y = TOP; y < BOT; ++y) {
        int band = (y - TOP) / 6;
        uint32_t h = hash32(band * 131 + age / 700);
        int shift = (int)(((int)(h % 61) - 30) * peel * (1 + (band & 1)));
        uint16_t *r = buf + y * 240;
        memcpy(row, r, sizeof row);
        for (int x = 0; x < 240; ++x) r[x] = row[((x - shift) % 240 + 240) % 240];
        // the hidden layer: bone on void, lines of its name
        if ((h >> 8) % 3 == 0 && peel > 0.3f) {
            int gap = (int)(peel * 120);
            int x0 = (int)((h >> 12) % 240);
            cv.drawFastHLine(x0, y, gap, ((y + age / 40) & 3) ? C_VOID : C_BONE);
        }
    }
    if (peel > 0.6f) {
        const char *L = "HIDDEN LAYER";
        for (int k = 0; k < 4; ++k) {
            int y = TOP + 8 + k * 20 + (int)(sinf(age * 0.002f + k) * 3);
            int x = (int)((age / 20 + k * 57) % 300) - 60;
            cv.fillRect(x - 2, y - 1, 76, 10, C_VOID);
            text(L, x, y, k & 1 ? C_BONE : C_DIM);
        }
    }
}

void eggSigil(uint32_t age) {
    Canvas &cv = hal::canvas();
    cv.fillRect(0, TOP, 240, BOT - TOP, C_VOID);
    // nine tiles (one per vision) collapse toward the centre...
    float c = fminf(1.f, age / 2200.f);
    for (int i = 0; i < 9; ++i) {
        int tx = 12 + (i % 3) * 76, ty = TOP + 2 + (i / 3) * 26;
        int x = (int)(tx + (120 - 36 - tx) * c), y = (int)(ty + (52 - 12 - ty) * c);
        int w = (int)(70 * (1 - c * 0.9f)), h = (int)(24 * (1 - c * 0.9f));
        for (int k = 0; k < 6; ++k)
            cv.drawFastHLine(x, y + k * h / 6, w, ramp((uint8_t)(60 + ((i * 40 + k * 30 + age / 9) & 127))));
    }
    // ...into a turning sigil of runes around a heptagram
    if (c >= 1.f) {
        uint32_t a2 = age - 2200;
        const int cx = 120, cy = 54, R = 40;
        const char *ring = "THEWIREDREMEMBERS";
        int n = strlen(ring);
        for (int i = 0; i < n; ++i) {
            float a = -1.5708f + i * 6.2831853f / n + a2 * 0.0004f;
            char g[2] = {ring[i], 0};
            bool lit = (a2 / 120) % n == (uint32_t)i;
            glyphs(DAEDRIC_S, g, cx + (int)(cosf(a) * R * 1.5f) - 4, cy + (int)(sinf(a) * R) - 8, lit ? C_GLOW : C_RUST);
        }
        int px[7], py[7];
        for (int i = 0; i < 7; ++i) {
            float a = -a2 * 0.0009f + i * 6.2831853f / 7;
            px[i] = cx + (int)(cosf(a) * 30 * 1.4f);
            py[i] = cy + (int)(sinf(a) * 26);
        }
        for (int i = 0; i < 7; ++i) cv.drawLine(px[i], py[i], px[(i + 3) % 7], py[(i + 3) % 7], C_BLOOD);
        for (int i = 0; i < 7; ++i) diamond(px[i], py[i], 2, C_GLOW);
    }
}

void eggElriel(uint32_t age) {
    Canvas &cv = hal::canvas();
    cv.fillRect(0, TOP, 240, BOT - TOP, C_VOID);
    const char *W = "ELRIEL";
    int tw = glyphWidth(DAEDRIC_L, W), x0 = 120 - tw / 2;
    // rain falls; streams over each letter slow and lock into it
    for (int i = 0; i < 24; ++i) {
        uint32_t h = hash32(i * 2654435761u);
        float v = 0.05f + (h % 100) / 1500.f;
        int x = i * 10;
        int y = (int)fmodf(age * v + (h >> 8) % 200, 200.f) - 40;
        for (int j = 0; j < 4; ++j) {
            char g[2] = {(char)('A' + (h + j + age / 200) % 26), 0};
            int yy = y - j * 16;
            if (yy > TOP - 8 && yy < 92) glyphs(DAEDRIC_S, g, x, yy, blend(C_RUST, C_VOID, 200 - j * 50));
        }
    }
    float reveal = age < 2500 ? 0.f : fminf(1.f, (age - 2500) / 2500.f);
    cv.fillRect(x0 - 6, 30, tw + 12, 44, C_VOID);
    frame(x0 - 6, 30, tw + 12, 44, C_CLOT, C_UMBER);
    wordDissolve(DAEDRIC_L, W, 120, 34, 44, reveal, C_EMBER, C_GLOW, C_VOID, 2);
}

void revelation(uint32_t now) {
    State &s = *S;
    uint32_t age = now - s.eggAt;
    switch (s.egg) {
    case E_EYE: eggEye(age); break;
    case E_LIBRARY: eggLibrary(age); break;
    case E_LAYER: eggLayer(age); break;
    case E_SIGIL: eggSigil(age); break;
    case E_ELRIEL: eggElriel(age); break;
    default: break;
    }
    if (s.egg != E_LAYER) hal::canvas().fillRect(0, 97, 240, BOT - 97, C_VOID); // a clean band for the names
    urls(age);
}

void reveal(Egg e) {
    State &s = *S;
    if (s.egg != E_NONE) return;
    s.egg = e;
    s.eggAt = hal::ms();
    found |= 1 << e;
    // a choir and a whisper of the names
    float root = e == E_LAYER ? 49.f : 55.f;
    s.choir[0].hz(root * 2);
    s.choir[1].hz(root * 3);
    s.choir[2].hz(root * 4 * 1.189f);
    s.choirT = 1.f;
    s.rd.hz = 150.f;
    s.rd.sylSec = 0.1f;
    s.voice.legato = 0.6f;
    s.rd.post("library of elriel. hidden layer media.");
}

int eggsFound() {
    int n = 0;
    for (int i = 1; i < N_EGG; ++i) n += (found >> i) & 1;
    return n;
}

// ==================================================================== input
void watchSecrets(const hal::Key &k) {
    State &s = *S;
    // the old way in: up up down down left right left right
    static const uint8_t KONAMI[8] = {hal::N_UP, hal::N_UP, hal::N_DOWN, hal::N_DOWN,
                                      hal::N_LEFT, hal::N_RIGHT, hal::N_LEFT, hal::N_RIGHT};
    if (k.nav >= hal::N_UP && k.nav <= hal::N_RIGHT) {
        memmove(s.seq, s.seq + 1, 7);
        s.seq[7] = k.nav;
        if (!memcmp(s.seq, KONAMI, 8)) { reveal(E_SIGIL); memset(s.seq, 0, 8); }
    }
    // spoken names
    char c = k.ch | 32;
    if (c >= 'a' && c <= 'z' && !k.nav) {
        memmove(s.typed, s.typed + 1, 6);
        s.typed[6] = c;
        s.typed[7] = 0;
        if (!strcmp(s.typed + 1, "elriel")) reveal(E_ELRIEL);
        else if (!strcmp(s.typed + 2, "layer")) reveal(E_LAYER);
    }
}

bool onKey(const hal::Key &k) {
    if (!S) return false;
    State &s = *S;
    uint32_t now = hal::ms();
    s.lastKey = now;
    if (s.egg != E_NONE) {
        // any key ends a revelation once it has had a moment
        if (now - s.eggAt > 2500) {
            s.egg = E_NONE;
            s.choirT = 0;
            s.rd.stop();
        }
        return true;
    }
    watchSecrets(k);
    if (s.egg != E_NONE) return true;
    if (k.nav == hal::N_TAB) { s.vis = (s.vis + 1) % N_VIS; s.visAt = now; retone(); tick(660); return true; }
    if (k.ch >= '1' && k.ch <= '9' && !k.nav) { s.vis = k.ch - '1'; s.visAt = now; retone(); tick(660); return true; }
    if (k.ch == '0' && !k.nav) { s.sound = !s.sound; return true; }
    bool typing = s.vis == 1 || s.vis == 6 || s.vis == 7; // these take words, spaces included
    if (k.ch == ' ' && !k.nav) {
        if (!typing) s.paused = !s.paused;
        else if (s.vis == 1) {
            if (hal::ms() - s.typedAt > 2500) s.naviLen = 0;
            s.typedAt = hal::ms();
            if (s.naviLen < (int)sizeof s.navi) s.navi[s.naviLen++] = ' '; // a gap on the globe
        }
        return true;
    }
    if (s.vis == 8 && (k.nav == hal::N_UP || k.nav == hal::N_DOWN)) { // up/down set the fold
        s.fold = k.nav == hal::N_UP ? (s.fold < 9 ? s.fold + 1 : 9) : (s.fold > 5 ? s.fold - 1 : 5);
        tick(300 + s.fold * 40);
        return true;
    }
    switch (k.nav) {
    case hal::N_UP: s.ay = -1; return true;
    case hal::N_DOWN: s.ay = 1; return true;
    case hal::N_LEFT: s.ax = -1; return true;
    case hal::N_RIGHT: s.ax = 1; return true;
    case hal::N_ENTER:
        switch (s.vis) {
        case 2: s.solid = (s.solid + 1) % 4; tick(440); break;
        case 3: case 7: s.boost = 1.f; tick(220); break;
        case 5: case 8: s.pulse = 1.f; tick(330); break;
        default: break;
        }
        return true;
    case hal::N_BACK:
        if (s.vis == 1 && s.naviLen) s.naviLen--;
        return true;
    default: break;
    }
    // letters: navi wraps them, ashfire burns them, rain drops them
    char c = k.ch;
    bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (!letter) return true;
    char up = c & ~32;
    if (s.vis == 1) {
        if (now - s.typedAt > 2500) s.naviLen = 0; // a pause starts new words
        s.typedAt = now;
        if (s.naviLen < (int)sizeof s.navi) s.navi[s.naviLen++] = up;
    } else if (s.vis == 6) {
        if (s.burnN < 8) s.burn[s.burnN++] = up;
        tick(180);
    } else if (s.vis == 7) {
        auto &d = s.drops[s.rng.next() % 26];
        d.y = TOP - 8;
        d.v = 1.2f;
        d.len = 5;
        d.g = up;
        d.typed = 1;
        tick(520 + (up - 'A') * 20);
    }
    return true;
}

// ==================================================================== frame
void enter() {
    if (!S) S = new (std::nothrow) State();
    if (!S) return;
    S->lfo.hz(0.07f);
    S->blipEnv.time(0.09f);
    S->visAt = S->lastKey = hal::ms();
    S->voice.gain = 0.9f;
    retone();
    hal::setAudio(render);
}
void leave() {
    delete S;
    S = nullptr;
}

void draw(uint32_t now) {
    if (!S) { starved("VISIONS", "visions"); return; }
    State &s = *S;
    Canvas &cv = hal::canvas();
    // controls ease: arrows are impulses, positions drift back slowly
    float rate = s.paused ? 0.f : 1.f;
    s.vx = (s.vx + s.ax * 0.02f) * 0.96f;
    s.vy = (s.vy + s.ay * 0.02f) * 0.96f;
    s.px = fmaxf(-1.f, fminf(1.f, s.px + s.ax * 0.12f)) * 0.995f;
    s.py = fmaxf(-1.f, fminf(1.f, s.py + s.ay * 0.12f)) * 0.995f;
    s.ax *= 0.5f;
    s.ay *= 0.5f;
    s.boost *= 0.95f;
    s.pulse = s.pulse > 0.02f ? s.pulse * 0.94f : 0;
    if (!s.paused) s.t += 0.033f * s.speed * (1.f + s.boost);
    // ASCII motion: drift, plus the hand on the wheel
    if (s.vis < 4) {
        s.a += (0.045f + s.vx * 3.f) * rate;
        s.b += (0.021f + s.vy * 3.f) * rate;
        if (s.vis == 1 || s.vis == 2) s.tilt += s.vy * 2.f * rate;
    }

    // the gaze: keep looking, without touching, and the vision turns
    if (s.egg == E_NONE && now - s.lastKey > GAZE_MS && now - s.visAt > GAZE_MS) reveal(GAZE[s.vis]);

    if (s.egg != E_NONE && s.egg != E_LAYER) {
        revelation(now);
    } else {
        if (s.vis < 4) {
            cv.fillRect(0, TOP, 240, BOT - TOP, C_VOID);
            aclear();
            switch (s.vis) {
            case 0: torus(); break;
            case 1: navi(); break;
            case 2: solids(); break;
            case 3: tunnel(); break;
            }
            drawAscii(now);
        } else {
            switch (s.vis) {
            case 4: plasma(); break;
            case 5: gate(); break;
            case 6: ashfire(); break;
            case 7: glyphRain(); break;
            case 8: kaleido(); break;
            }
        }
        if (s.egg == E_LAYER) revelation(now); // the layer peels the vision itself
    }
    // a quiet tell that something is waiting, past the halfway mark
    if (s.egg == E_NONE && now - s.lastKey > GAZE_MS / 2 && now - s.visAt > GAZE_MS / 2 && ((now / 700) & 1))
        cv.drawPixel(236, BOT - 3, C_GLOW);

    cv.fillRect(0, 0, 240, TOP, C_VOID);
    cv.fillRect(0, BOT, 240, 135 - BOT, C_VOID);
    if (s.egg != E_NONE) {
        header("VISIONS", EGG_NAME[s.egg]);
        char b[40];
        snprintf(b, sizeof b, "present day. present time.  %d/5", eggsFound());
        footer(b);
    } else {
        header("VISIONS", "visions");
        char b[16];
        snprintf(b, sizeof b, "%d %s", s.vis + 1, NAMES[s.vis]);
        textRight(b, 178, 5, C_DIM);
        footer(HINTS[s.vis]);
    }
}
} // namespace

const Rite RITE_VISIONS = {"VISIONS", "visions", "nine visions; some look back", enter, leave, onKey, draw};
