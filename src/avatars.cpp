// Crimson hologram avatars and the skull drones. Ported from the browser mockups.
#include "avatars.h"
#include <math.h>
#include <string.h>

namespace {

struct RGB { uint8_t r, g, b; };
const RGB DEEP = {0xa8, 0x30, 0x4c};
const RGB MID = {0xe0, 0x48, 0x68};
const RGB LIGHT = {0xff, 0x80, 0x9c};
const RGB HI = {0xff, 0xe0, 0xe8};
const RGB SLIT = {0x03, 0x06, 0x0a};
const RGB WHITE = {255, 255, 255};

uint8_t *buf;     // current target, 32x32 RGBA
uint32_t t;       // frame counter
Mood mood;

// Small fast PRNG (xorshift32)
uint32_t rng = 0x12345678;
float frand() {
  rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
  return (rng >> 8) * (1.0f / 16777216.0f);
}

RGB scale(RGB c, float k) {
  if (k < 0) k = 0;
  if (k > 1) k = 1;
  return {(uint8_t)lroundf(c.r * k), (uint8_t)lroundf(c.g * k), (uint8_t)lroundf(c.b * k)};
}

void px(int x, int y, RGB c) {
  if (x < 0 || y < 0 || x >= AV_SIZE || y >= AV_SIZE) return;
  uint8_t *p = &buf[(y * AV_SIZE + x) * 4];
  p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = 255;
}

void R(int x, int y, int w, int h, RGB c) {
  for (int yy = y; yy < y + h; yy++)
    for (int xx = x; xx < x + w; xx++) px(xx, yy, c);
}

// Filled ellipse, pixel-centre test (matches the anti-aliased mockup after thresholding)
void E(float cx, float cy, float rx, float ry, RGB c) {
  for (int y = (int)floorf(cy - ry) - 1; y <= (int)ceilf(cy + ry) + 1; y++)
    for (int x = (int)floorf(cx - rx) - 1; x <= (int)ceilf(cx + rx) + 1; x++) {
      float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry;
      if (dx * dx + dy * dy <= 1.0f) px(x, y, c);
    }
}

// Filled convex/concave polygon, pixel-centre even-odd test
void poly(const float *pts, int n, RGB c) {
  float minx = 99, maxx = -99, miny = 99, maxy = -99;
  for (int i = 0; i < n; i++) {
    minx = fminf(minx, pts[i * 2]); maxx = fmaxf(maxx, pts[i * 2]);
    miny = fminf(miny, pts[i * 2 + 1]); maxy = fmaxf(maxy, pts[i * 2 + 1]);
  }
  for (int y = (int)floorf(miny); y <= (int)ceilf(maxy); y++)
    for (int x = (int)floorf(minx); x <= (int)ceilf(maxx); x++) {
      float X = x + 0.5f, Y = y + 0.5f;
      bool in = false;
      for (int i = 0, j = n - 1; i < n; j = i++) {
        float xi = pts[i * 2], yi = pts[i * 2 + 1], xj = pts[j * 2], yj = pts[j * 2 + 1];
        if (((yi > Y) != (yj > Y)) && (X < (xj - xi) * (Y - yi) / (yj - yi) + xi)) in = !in;
      }
      if (in) px(x, y, c);
    }
}

void line(float x0, float y0, float x1, float y1, RGB c) {
  int steps = (int)ceilf(fmaxf(fabsf(x1 - x0), fabsf(y1 - y0)) * 2) + 1;
  for (int i = 0; i <= steps; i++) {
    float f = (float)i / steps;
    px((int)floorf(x0 + (x1 - x0) * f), (int)floorf(y0 + (y1 - y0) * f), c);
  }
}

// Hologram effect: scanlines, flicker, pixel dropout, fading towards the bottom, row tears
struct Holo { float drop, glitch; int fadeStart; float fadeSpan, bright; };

void holoPass(const Holo &h) {
  float base = (mood == MOOD_SLEEP) ? h.bright + 0.12f * sinf(t * 0.07f)
                                    : (frand() < 0.04f ? h.bright * 0.75f : h.bright);
  int gl = frand() < h.glitch ? (int)(frand() * 30) : -1;
  int sh = (frand() < 0.5f ? 1 : -1) * (mood == MOOD_OUTAGE ? 2 : 1);
  for (int y = 0; y < AV_SIZE; y++) {
    float lineK = ((y + t / 3) % 2) ? 0.88f : 1.0f;  // gentle scanlines; strong ones look too dark on the panel
    float over = y - h.fadeStart > 0 ? (float)(y - h.fadeStart) : 0.0f;
    float fade = 1.0f - over / h.fadeSpan;
    if (fade < 0) fade = 0;
    for (int x = 0; x < AV_SIZE; x++) {
      uint8_t *p = &buf[(y * AV_SIZE + x) * 4];
      if (p[3] == 0) continue;
      float k = base * lineK;
      p[0] = (uint8_t)fminf(255, p[0] * k);
      p[1] = (uint8_t)fminf(255, p[1] * k);
      p[2] = (uint8_t)fminf(255, p[2] * k);
      if (frand() < h.drop + (1.0f - fade) * 0.6f) p[3] = 0;
    }
    if (gl >= 0 && (y == gl || (mood == MOOD_OUTAGE && y == gl + 1))) {
      uint8_t row[AV_SIZE * 4];
      memcpy(row, &buf[y * AV_SIZE * 4], sizeof(row));
      for (int x = 0; x < AV_SIZE; x++) {
        int src = ((x - sh) % AV_SIZE + AV_SIZE) % AV_SIZE;
        memcpy(&buf[(y * AV_SIZE + x) * 4], &row[src * 4], 4);
      }
    }
  }
}

// ---------------------------------------------------------------- Spectre
struct SpectreMood { bool scan; RGB sc; float speed; Holo holo; };
const SpectreMood SPECTRE[MOOD_COUNT] = {
  {true,  {255, 240, 220}, 0.06f, {0.012f, 0.03f, 14, 18, 1.00f}},
  {true,  {255, 200, 80},  0.17f, {0.03f,  0.10f, 12, 18, 1.00f}},
  {true,  {255, 255, 255}, 0.30f, {0.10f,  0.45f, 10, 18, 1.00f}},
  {false, {0, 0, 0},       0.0f,  {0.01f,  0.01f,  8, 18, 0.60f}},
};

int drawSpectre() {
  const SpectreMood &m = SPECTRE[mood];
  E(16, 32, 14, 6, DEEP); R(13, 24, 6, 4, DEEP); R(11, 25, 10, 2, MID);
  E(16, 14, 11, 11, MID); E(13, 8, 5, 3, LIGHT); E(12, 7, 2, 1, HI); E(23, 16, 3, 7, DEEP);
  R(9, 18, 14, 7, MID); R(19, 18, 4, 7, DEEP); R(12, 20, 8, 1, DEEP); R(12, 22, 8, 1, DEEP);
  E(5, 15, 3, 3, DEEP); E(27, 15, 3, 3, DEEP);
  RGB led = (t % 40 < 26 && mood != MOOD_SLEEP) ? HI : MID;
  R(5, 15, 1, 1, led); R(27, 15, 1, 1, led);
  R(5, 11, 22, 5, SLIT); R(5, 11, 22, 1, LIGHT);

  holoPass(m.holo);

  if (m.scan && !(mood == MOOD_OUTAGE && frand() < 0.2f)) {
    int sx = 16 + (int)lroundf(sinf(t * m.speed) * 8);
    if (mood == MOOD_OUTAGE && frand() < 0.3f) sx = 6 + (int)(frand() * 20);
    R(sx - 4, 13, 9, 1, scale(m.sc, 0.3f));
    R(sx - 1, 12, 3, 3, scale(m.sc, 0.7f));
    R(sx, 13, 1, 1, m.sc);
  }
  return mood == MOOD_SLEEP ? 0 : (int)lroundf(sinf(t * 0.08f));
}

// ---------------------------------------------------------------- Oracle
struct OracleMood { RGB lens; float bobA, bobS; Holo holo; };
const OracleMood ORACLE[MOOD_COUNT] = {
  {{255, 240, 220}, 1.2f, 0.09f, {0.012f, 0.03f, 22, 12, 1.00f}},
  {{255, 200, 80},  1.6f, 0.25f, {0.03f,  0.10f, 20, 12, 1.00f}},
  {{255, 255, 255}, 0.0f, 0.0f,  {0.10f,  0.45f, 18, 12, 1.00f}},
  {{255, 240, 220}, 0.0f, 0.0f,  {0.01f,  0.01f, 16, 12, 0.60f}},
};
int lookX = 0, lookY = 0, lookTX = 0, lookTY = 0;

int orbBob(float bobA, float bobS) {
  if (mood == MOOD_OUTAGE) return 1 + (frand() < 0.15f ? 1 : 0);
  if (mood == MOOD_SLEEP) return 2;
  return (int)lroundf(sinf(t * bobS) * bobA);
}

void oracleLens(int b, RGB lens) {
  int cx = 16, cy = 15 + b;
  if (mood == MOOD_SLEEP) { R(11, 15 + b, 10, 1, scale(lens, 0.25f + 0.1f * sinf(t * 0.07f))); return; }
  if (mood == MOOD_OUTAGE && frand() < 0.25f) return;
  if (frand() < (mood == MOOD_BUSY ? 0.25f : 0.04f)) {
    lookTX = (int)lroundf(frand() * 4 - 2); lookTY = (int)lroundf(frand() * 2 - 1);
  }
  if (mood == MOOD_OUTAGE) { lookTX = (int)lroundf(frand() * 4 - 2); lookTY = (int)lroundf(frand() * 4 - 2); }
  lookX += (lookTX > lookX) - (lookTX < lookX);
  lookY += (lookTY > lookY) - (lookTY < lookY);
  float k = mood == MOOD_CALM ? 0.85f + 0.15f * sinf(t * 0.1f) : (mood == MOOD_OUTAGE ? 0.5f + frand() * 0.5f : 1.0f);
  float ix = cx + lookX, iy = cy + lookY;
  E(ix, iy, 4.5f, 4.5f, scale(lens, k * 0.35f));
  E(ix, iy, 3.2f, 3.2f, scale(lens, k * 0.75f));
  E(ix, iy, 1.6f, 1.6f, SLIT);
  R((int)ix - 2, (int)iy - 3, 2, 2, scale(WHITE, k));
}

int drawOracle() {
  const OracleMood &m = ORACLE[mood];
  int b = orbBob(m.bobA, m.bobS);
  bool sleep = mood == MOOD_SLEEP;
  E(16, 29, 4, 1.5f, sleep ? MID : (t % 3 == 0 ? HI : LIGHT));
  if (!sleep) E(16, 30, 2, 1, HI);
  R(16, 1 + b, 1, 4, MID); R(15, 0 + b, 3, 2, (t % 20 < 10 && !sleep) ? HI : DEEP);
  R(2, 13 + b, 4, 5, DEEP); R(26, 13 + b, 4, 5, DEEP); R(2, 13 + b, 4, 1, LIGHT); R(26, 13 + b, 4, 1, LIGHT);
  E(16, 15 + b, 11, 11, DEEP); E(16, 15 + b, 10, 10, MID); E(13, 10 + b, 6, 4, LIGHT);
  E(12, 9 + b, 2, 1, HI); E(19, 21 + b, 6, 3, DEEP);
  R(6, 20 + b, 20, 1, DEEP); E(16, 15 + b, 6, 6, SLIT);

  holoPass(m.holo);
  oracleLens(b, m.lens);
  return 0;
}

// ---------------------------------------------------------------- Oracle Prime
struct PrimeMood { RGB lens; float bobA, bobS, ring, aperture; int motes; Holo holo; };
const PrimeMood PRIME[MOOD_COUNT] = {
  {{255, 240, 220}, 1.2f, 0.09f, 0.045f, 1.9f,  2, {0.012f, 0.03f, 24, 10, 1.00f}},
  {{255, 200, 80},  1.6f, 0.25f, 0.16f,  1.0f,  5, {0.03f,  0.10f, 22, 10, 1.00f}},
  {{255, 255, 255}, 0.0f, 0.0f,  0.05f,  0.0f,  0, {0.10f,  0.45f, 20, 10, 1.00f}},
  {{255, 240, 220}, 0.0f, 0.0f,  0.0f,  -1.0f,  0, {0.01f,  0.01f, 18, 10, 0.60f}},
};
float phase = 0;
const float TILT = -0.22f;
struct Mote { int8_t x, y; bool live; };
Mote motes[12];

void primeRing(int b, bool front) {
  const float c = cosf(TILT), s = sinf(TILT);
  const float TWO_PI_F = 6.2831853f;
  for (float a = 0; a < TWO_PI_F; a += 0.08f) {
    bool isFront = sinf(a) >= 0;
    if (isFront != front) continue;
    int seg = (int)floorf((a + phase) / 0.24f);
    int segMod = ((seg % 5) + 5) % 5;
    if (segMod == 0) continue;
    if (mood == MOOD_OUTAGE && frand() < 0.35f) continue;
    float ex = 14.5f * cosf(a), ey = 4.0f * sinf(a);
    RGB col = front ? (mood == MOOD_SLEEP ? MID : (segMod == 1 ? HI : LIGHT))
                    : (mood == MOOD_SLEEP ? DEEP : LIGHT);
    px((int)lroundf(16 + ex * c - ey * s), (int)lroundf(15 + b + ex * s + ey * c), col);
  }
  if (mood != MOOD_SLEEP) {
    float na = fmodf(phase * 1.6f, TWO_PI_F);
    if (na < 0) na += TWO_PI_F;
    float ex = 14.5f * cosf(na), ey = 4.0f * sinf(na);
    if ((sinf(na) >= 0) == front)
      R((int)lroundf(16 + ex * c - ey * s) - 1, (int)lroundf(15 + b + ex * s + ey * c) - 1, 2, 2, front ? HI : LIGHT);
  }
}

void primeLens(int b, const PrimeMood &m) {
  float cx = 16, cy = 15 + b;
  if (mood == MOOD_OUTAGE && frand() < 0.25f) return;
  float k = mood == MOOD_CALM ? 0.85f + 0.15f * sinf(t * 0.1f)
          : mood == MOOD_OUTAGE ? 0.4f + frand() * 0.6f
          : mood == MOOD_SLEEP ? 0.3f + 0.1f * sinf(t * 0.07f) : 1.0f;
  E(cx, cy, 4.4f, 4.4f, scale(m.lens, k * 0.35f));
  E(cx, cy, 3.3f, 3.3f, scale(m.lens, k * 0.8f));
  float ap = m.aperture;
  if (mood == MOOD_OUTAGE) ap = 0.4f + frand() * 2.2f;
  float rad = ap < 0 ? 3.4f : ap, rot = t * 0.03f;
  float pts[12];
  for (int i = 0; i < 6; i++) {
    float a = rot + i * 1.0471976f;
    pts[i * 2] = cx + rad * cosf(a);
    pts[i * 2 + 1] = cy + rad * sinf(a);
  }
  poly(pts, 6, SLIT);
  if (ap < 0) {  // closed: faint blade lines
    for (int j = 0; j < 3; j++) {
      float a = rot + j * 1.0471976f;
      line(cx - 3 * cosf(a), cy - 3 * sinf(a), cx + 3 * cosf(a), cy + 3 * sinf(a), scale(m.lens, 0.18f));
    }
  } else {
    R((int)cx - 2, (int)cy - 3, 1, 1, scale(WHITE, k));
  }
}

int drawPrime() {
  const PrimeMood &m = PRIME[mood];
  phase += m.ring * ((mood == MOOD_OUTAGE && frand() < 0.5f) ? -1 : 1);
  int b = orbBob(m.bobA, m.bobS);
  bool sleep = mood == MOOD_SLEEP;

  primeRing(b, false);

  E(16, 28, 3, 1.2f, sleep ? DEEP : (t % 3 == 0 ? HI : LIGHT));
  R(16, 2 + b, 1, 4, MID); R(15, 1 + b, 3, 2, (t % 20 < 10 && !sleep) ? HI : DEEP);
  R(16, 23 + b, 1, 3, MID);
  E(16, 15 + b, 9, 9, DEEP); E(16, 15 + b, 8, 8, MID); E(13.5f, 11 + b, 4.5f, 3, LIGHT);
  E(12.5f, 10 + b, 1.6f, 1, HI); E(18.5f, 20 + b, 5, 2.2f, DEEP);
  for (int i = 0; i < 6; i++) {
    float ang = i * 1.0471976f + t * 0.01f;
    px((int)lroundf(16 + 7 * cosf(ang)), (int)lroundf(15 + b + 7 * sinf(ang)), DEEP);
  }
  E(16, 15 + b, 5, 5, SLIT);

  // data motes rising into the orb
  if (frand() < m.motes * 0.12f)
    for (Mote &mo : motes) if (!mo.live) { mo = {(int8_t)(11 + (int)(frand() * 10)), 31, true}; break; }
  for (Mote &mo : motes) {
    if (!mo.live) continue;
    if (t % 2 == 0) mo.y--;
    if (mo.y <= 22 + b) { mo.live = false; continue; }
    px(mo.x, mo.y, LIGHT);
  }

  holoPass(m.holo);
  primeRing(b, true);
  primeLens(b, m);
  return 0;
}

// ---------------------------------------------------------------- Skull drones (Revenant, Grave)
// Solid pixel art rather than hologram: warm bone on the left, chrome on the right,
// a steel-ringed lens, riveted plate and antenna on top, five cables underneath.
RGB hex(uint32_t c) { return {(uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c}; }
void pxf(float x, float y, RGB c) { px((int)lroundf(x), (int)lroundf(y), c); }
void clr(int x, int y) {
  if (x < 0 || y < 0 || x >= AV_SIZE || y >= AV_SIZE) return;
  buf[(y * AV_SIZE + x) * 4 + 3] = 0;
}
bool on(int x, int y) {
  if (x < 0 || y < 0 || x >= AV_SIZE || y >= AV_SIZE) return false;
  return buf[(y * AV_SIZE + x) * 4 + 3] != 0;
}
bool same(int x, int y, RGB c) {
  const uint8_t *p = &buf[(y * AV_SIZE + x) * 4];
  return p[0] == c.r && p[1] == c.g && p[2] == c.b;
}

struct SkullPal {
  uint32_t bHi, bL, bM, bD;   // bone
  uint32_t cL, cM, cD, cR;    // chrome half (cR = rivets)
  uint32_t sL, sM, sD, sR;    // steel plate, lens ring, grille
  uint32_t cab0, cab1, tip;   // cables and the red tips/antenna light
  bool dark;                  // Grave: charred, ember eye, red rim light
};
const SkullPal REVENANT = {0xF4ECD6, 0xE3D6B4, 0xC4B28A, 0x8E7C5A, 0xCFD5DE, 0x8A919C, 0x4A505A, 0xF2F5F8,
                           0xA9AFB8, 0x6E747E, 0x3C4048, 0xD8DDE4, 0x2A2226, 0x4A2A30, 0xFF5C7A, false};
const SkullPal GRAVE = {0xA89C88, 0x857A69, 0x62594C, 0x3E372E, 0x7C828C, 0x4A4F58, 0x26292F, 0xA4AAB4,
                        0x5C616A, 0x3A3E45, 0x202328, 0x8A9098, 0x1A1416, 0x3A1A20, 0xB0102A, true};

int drawSkull(const SkullPal &v, const AvatarFx *fx, int *offX) {
  const RGB INK = hex(0x120A0C);
  const Act act = fx ? fx->act : ACT_NONE;
  const uint32_t at = fx ? fx->actFrame : 0;   // frames since this activity started
  const bool none = act == ACT_NONE;
  const bool sleep = none && mood == MOOD_SLEEP, out = none && mood == MOOD_OUTAGE, busy = none && mood == MOOD_BUSY;
  const int oy = sleep ? 2 : 0;
  const int chatter = (t % 4 < 2) ? 0 : 1;
  const int jaw = (out || act == ACT_ERROR) ? 2
                : (busy || act == ACT_WRITE) ? chatter
                : (act == ACT_DONE && at % 20 < 10) ? 1 : 0;
  const float speed = act == ACT_WRITE ? 0.6f : act == ACT_RUN ? 0.35f : act == ACT_THINK ? 0.1f : (v.dark ? 0.12f : 0.18f);
  const float sway = t * speed;
  const float amp = act == ACT_WRITE ? 1.5f : sleep ? 0.3f : 1.1f;

  // Lens colour
  RGB lens;
  if (act == ACT_INPUT) lens = hex(t % 6 < 3 ? 0xFFE08A : 0xFFB547);
  else if (act == ACT_ERROR) lens = hex(t % 3 == 0 ? 0xFFFFFF : 0xFF3B3B);
  else if (act == ACT_DONE) lens = hex(at % 20 < 3 ? 0xFFFFFF : (v.dark ? 0xE0203A : 0xFF3B3B));
  else if (act == ACT_READ || act == ACT_BOTH) lens = hex(v.dark ? 0xFF4050 : 0xFF6B6B);
  else if (act == ACT_WRITE) lens = hex(t % 4 < 2 ? 0xFF8A2A : 0xFF3B3B);
  else if (act == ACT_CHECK) lens = hex(t % 4 < 2 ? 0xFF2A3A : 0xFF6B6B);
  else if (v.dark) {
    static const uint32_t PULSE[4] = {0xB0102A, 0xC8162E, 0xE0203A, 0xC8162E};
    lens = hex(sleep ? 0x3A0810 : out ? (t % 5 < 2 ? 0xFF6070 : 0x8A0A1A)
                   : busy ? (t % 4 < 2 ? 0xFF8A2A : 0xC0401A) : PULSE[(t / 4) % 4]);
  } else {
    lens = hex(sleep ? 0x5A1A20 : out ? (t % 5 < 2 ? 0xFFFFFF : 0xFF3B3B)
                   : busy ? (t % 4 < 2 ? 0xFFB547 : 0xFF8A2A) : (sinf(t * 0.2f) > 0 ? 0xFF3B3B : 0xE02A3A));
  }
  const float lensR = act == ACT_CHECK ? 2.2f : (act == ACT_READ || act == ACT_BOTH) ? 1.4f : 1.8f;
  int lx = 0, ly = 0;
  if (act == ACT_THINK) { lx = (int)lroundf(sinf(t * 0.3f)); ly = (int)lroundf(cosf(t * 0.3f) * 0.6f); }
  else if (act == ACT_CODEX && fx) { lx = fx->lookX; ly = fx->lookY; }
  else if (act == ACT_CHECK) { lx = 1; ly = -1; }

  // Cables (drawn first so the jaw sits over them)
  for (int i = 0; i < 5; i++) {
    int bx = 10 + i * 3, len = (i == 0 || i == 4) ? 5 : 7;
    for (int y = 25 + oy; y < 25 + oy + len; y++)
      pxf(bx + sinf(sway + i * 1.7f + y * 0.45f) * amp, y + jaw, hex(i % 2 ? v.cab1 : v.cab0));
    int ey = 25 + oy + len + jaw;
    float ex = bx + sinf(sway + i * 1.7f + (ey - jaw) * 0.45f) * amp;
    pxf(ex, ey, hex(i % 2 ? v.tip : v.sM));
    if (act == ACT_WRITE && (t + i) % 5 == 0) { pxf(ex + 1, ey + 1, hex(0xFFE0A0)); pxf(ex - 1, ey, hex(0xFFB547)); }
  }
  if (v.dark && !sleep) {   // a drop of red light running down the middle cable
    int y = 25 + oy + jaw + (int)((t >> 1) % 7);
    pxf(16 + sinf(sway + 3.4f + y * 0.45f) * 1.1f, y, hex(0xE0203A));
  }

  // Skull: bone shading on the left, chrome on the right
  auto skin = [&](int x, int y) -> RGB {
    int yy = y - oy;
    if (x >= 17) return hex(yy < 8 ? v.cL : yy < 16 ? v.cM : v.cD);
    float q = (x - 7) * 0.7f + (yy - 3);
    return hex(q < 7 ? v.bHi : q < 15 ? v.bL : q < 21 ? v.bM : v.bD);
  };
  for (int y = 0; y < AV_SIZE; y++)
    for (int x = 0; x < AV_SIZE; x++) {
      float dx = (x + 0.5f - 16) / 10, dy = (y + 0.5f - (11 + oy)) / 9;
      if (dx * dx + dy * dy <= 1) px(x, y, skin(x, y));
    }
  for (int y = 17 + oy; y < 22 + oy; y++)
    for (int x = 9; x < 23; x++) px(x, y, skin(x, y));
  R(10, 21 + oy, 12, 1, hex(v.bD));
  R(17, 21 + oy, 5, 1, hex(v.cD));
  for (int x = 11; x < 21; x++) px(x, 22 + oy, x % 2 ? hex(x >= 17 ? v.cL : v.bL) : INK);
  for (int x = 11; x < 21; x++) px(x, 23 + oy + jaw, x % 2 ? INK : hex(x >= 17 ? v.cM : v.bM));
  for (int y = 24; y < 26; y++)
    for (int x = 11; x < 21; x++) px(x, y + oy + jaw, hex(x >= 17 ? v.cD : v.bM));
  clr(11, 25 + oy + jaw);
  clr(20, 25 + oy + jaw);
  if (jaw) R(11, 23 + oy, 10, jaw, INK);
  for (int y = 3; y < 26; y += 3) px(17, y + oy, hex(v.cR));   // rivets down the seam

  // Nose, empty socket, crack
  R(15, 17 + oy, 2, 2, INK);
  px(16, 19 + oy, INK);
  E(11.5f, 14 + oy, 3, 3, INK);
  if (v.dark && !sleep) px(11, 14 + oy, hex(t % 16 < 8 ? 0x5A0A14 : 0x3A0610));   // ember
  else px(10, 13 + oy, hex(0x2A1A1E));
  px(9, 6 + oy, hex(v.bD)); px(10, 7 + oy, hex(v.bD)); px(10, 8 + oy, hex(v.bM)); px(11, 9 + oy, hex(v.bD));
  if (v.dark) {
    const int CR[7][2] = {{13, 4}, {13, 5}, {14, 6}, {7, 10}, {8, 11}, {8, 12}, {14, 20}};
    for (auto &c : CR) px(c[0], c[1] + oy, hex(v.bD));
  }

  // Riveted plate and antenna
  R(18, 2 + oy, 8, 3, hex(v.sM)); R(20, 5 + oy, 7, 3, hex(v.sM));
  R(18, 2 + oy, 8, 1, hex(v.sL)); R(20, 5 + oy, 7, 1, hex(v.sL));
  const int RV[4][2] = {{19, 3}, {24, 3}, {21, 6}, {25, 6}};
  for (auto &r : RV) px(r[0], r[1] + oy, hex(v.sR));
  for (int i = 0; i < 5; i++) pxf(23 + i * 0.6f, 2 - i * 0.4f + oy, hex(v.sL));
  uint32_t tipC = v.sD;
  if (act == ACT_THINK) tipC = t % 4 < 2 ? v.tip : v.sD;
  else if (act == ACT_INPUT) tipC = t % 6 < 3 ? 0xFFB547 : v.sD;
  else if (act == ACT_RUN || act == ACT_WRITE) tipC = t % 3 == 0 ? v.tip : v.sD;
  else if (act == ACT_CODEX || act == ACT_BOTH) tipC = t % 4 < 2 ? 0x3FE0FF : v.sD;   // Codex is busy
  else if (!sleep) tipC = busy ? (t % 4 < 2 ? v.tip : v.sD) : (t % 12 < 2 ? v.tip : v.sD);
  px(25, oy, hex(tipC));

  // Side grille (glows like an exhaust while a command runs)
  R(3, 11 + oy, 3, 5, hex(v.sD));
  for (int y = 11; y < 16; y += 2)
    R(3, y + oy, 3, 1, act == ACT_RUN ? hex(t % 4 < 2 ? 0xFF4F6F : 0x7A1A28) : hex(v.sM));
  if (act == ACT_RUN)
    for (int k = 0; k < 2; k++) px(2 - (int)((t + k * 2) % 3), 12 + k * 2 + oy, hex(k ? 0x8A7A80 : 0xC0B4B8));

  // Grave: pulsing red lights along the chrome
  if (v.dark && !sleep) {
    const int SL[6][2] = {{16, 10}, {25, 10}, {16, 18}, {25, 18}, {15, 14}, {26, 14}};
    for (auto &c : SL) px(c[0], c[1] + oy, hex(t % 8 < 4 ? 0x4A0812 : 0x2E050B));
  }

  // Lens
  E(20.5f, 14 + oy, 4.2f, 4.2f, hex(v.sD));
  E(20.5f, 14 + oy, 3.4f, 3.4f, hex(v.sL));
  E(20.5f, 14 + oy, 2.6f, 2.6f, INK);
  E(20.5f + lx, 14 + oy + ly, lensR, lensR, lens);
  if (!sleep) px(20 + lx, 13 + oy + ly, hex(v.dark ? 0xFF9AA6 : 0xFFE0E0));

  // Activity extras
  if (act == ACT_THINK)    // "..." loading dots above the head
    for (int k = 0; k < 3; k++) px(12 + k * 2, 0, hex(k == (int)((t / 4) % 3) ? 0xFFC4D0 : 0x5A2A38));
  if (act == ACT_READ || act == ACT_BOTH) {   // scan beam out of the eye
    int by = 14 + (int)lroundf(sinf(t * 0.4f) * 4);
    for (int x = 25; x < AV_SIZE; x++) {
      px(x, by, hex((x + t) % 2 ? 0xFF5C7A : 0xFFC4D0));
      if (act == ACT_READ && x > 27) px(x, by + (by < 14 ? -1 : 1), hex(0x7A2A3A));
    }
  }
  if (act == ACT_DONE) {   // glint running down the chrome seam
    int sy = 3 + (int)((at * 2) % 24);
    px(17, sy, WHITE);
    px(17, sy - 1, hex(0xFFE0E8));
  }

  // Grave: thin red rim light down the left edge
  if (v.dark) {
    const RGB RIM = hex(0x6A1E2A);
    for (int y = 3; y < AV_SIZE; y++)
      for (int x = 0; x < 16; x++)
        if (on(x, y) && !same(x, y, INK) && !on(x - 1, y)) px(x, y, RIM);
  }

  auto shiftRow = [&](int row, int by) {
    if (row < 0 || row >= AV_SIZE) return;
    for (int x = AV_SIZE - 1; x >= by; x--) memcpy(&buf[(row * AV_SIZE + x) * 4], &buf[(row * AV_SIZE + x - by) * 4], 4);
  };
  if (busy && t % 6 < 3) { px(28, 8 + oy, hex(0xFFB547)); px(29, 7 + oy, hex(0xFFE0A0)); }
  if (out && t % 9 < 3) shiftRow(8 + t % 12, 2);
  if (act == ACT_ERROR) {
    if (t % 2 == 0) { shiftRow(8 + t % 9, 3); shiftRow(16 + (t * 3) % 7, 3); }
    if (t % 5 == 0) { px(27, 6, hex(0xFFE0A0)); px(28, 5, hex(0xFFB547)); px(4, 9, hex(0xFFB547)); }
  }
  if (sleep) {   // dim while asleep
    for (int i = 0; i < AV_SIZE * AV_SIZE; i++) {
      uint8_t *p = &buf[i * 4];
      p[0] = p[0] * 7 / 10; p[1] = p[1] * 7 / 10; p[2] = p[2] * 7 / 10;
    }
  }

  // Movement (screen pixels): vertical bob returned, sideways shake via offX
  int sx = 0, sy = 0;
  switch (act) {
    case ACT_NONE:
      sy = sleep ? 0 : busy ? ((t % 4 < 2) ? -1 : 1) : (int)lroundf(sinf(t * 0.25f) * 2);
      break;
    case ACT_THINK: sy = (int)lroundf(sinf(t * 0.12f)); break;
    case ACT_READ: sy = 0; break;
    case ACT_WRITE: sy = (t % 2) ? -1 : 0; break;
    case ACT_RUN: sy = (int)lroundf(sinf(t * 0.6f) * 2); break;
    case ACT_INPUT: { int ph = t % 14; sx = ph < 4 ? ((ph % 2) ? 3 : -3) : 0; break; }
    case ACT_ERROR: sx = (t % 3 == 0) ? ((t % 2) ? 2 : -2) : 0; break;
    case ACT_DONE: sy = (at % 20 < 4) ? -3 : 0; break;
    default: sy = (int)lroundf(sinf(t * 0.25f)); break;
  }
  if (offX) *offX = sx;
  return sy;
}

}  // namespace

const char *avatarName(AvatarId id) {
  switch (id) {
    case AV_ORACLE: return "ORACLE";
    case AV_PRIME: return "ORACLE PRIME";
    case AV_SPROUT: return "SPROUT";
    case AV_REVENANT: return "REVENANT";
    case AV_GRAVE: return "GRAVE";
    default: return "SPECTRE";
  }
}

bool avatarHasBeam(AvatarId id) { return id == AV_SPECTRE; }

int renderAvatar(AvatarId id, Mood m, uint32_t frame, uint8_t *rgba, const AvatarFx *fx, int *offsetX) {
  if (offsetX) *offsetX = 0;
  buf = rgba;
  t = frame;
  mood = m;
  memset(rgba, 0, AV_SIZE * AV_SIZE * 4);
  switch (id) {
    case AV_ORACLE: return drawOracle();
    case AV_PRIME: return drawPrime();
    case AV_SPROUT: return 0;  // drawn by main.cpp
    case AV_REVENANT: return drawSkull(REVENANT, fx, offsetX);
    case AV_GRAVE: return drawSkull(GRAVE, fx, offsetX);
    default: return drawSpectre();
  }
}
