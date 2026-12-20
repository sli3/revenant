// Desk pet: crimson hologram avatars, skull drones and the original navy Sprout.
//
// Reacts live to Claude Code (hooks) and Codex (watcher) via POST /activity; tap the footer
// names to switch between Claude and Codex limits.
//
// Six avatars: Spectre, Oracle, Oracle Prime (crimson holograms), Sprout (the original
// navy pixel pet), Revenant and Grave (skull drones). Tap the screen to switch; the
// choice is saved across restarts.
//
// The board joins Wi-Fi and checks the Claude and OpenAI status pages itself
// every minute over HTTPS (certificates verified against Mozilla's root CA list,
// embedded from data/cert/x509_crt_bundle.bin). The fetch runs in its own task on
// core 0 so the avatar keeps animating on core 1 while a request is in flight.
//
// Usage limits arrive from Claude Code's status line via POST /update.
//
// Board: Freenove FNK0114A (ESP32-WROOM-32E, 2.4" 240x320 ST7789, XPT2046 resistive touch)

#include <Arduino.h>
#include <time.h>
#include <esp_heap_caps.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include <TFT_Touch.h>
#include <lvgl.h>
#include "avatars.h"
#include "secrets.h"  // WIFI_SSID, WIFI_PASS, SPROUT_TOKEN (not committed)

// ---------------------------------------------------------------------------
// Hardware
// ---------------------------------------------------------------------------
static const uint16_t SCREEN_W = 320;  // landscape
static const uint16_t SCREEN_H = 240;

// Touch pins and calibration from Freenove's 2.4"/2.8" touch draw sketch
#define TOUCH_DOUT 39
#define TOUCH_DIN  32
#define TOUCH_CS_PIN 33
#define TOUCH_CLK  25

TFT_eSPI tft = TFT_eSPI();
TFT_Touch touch = TFT_Touch(TOUCH_CS_PIN, TOUCH_CLK, TOUCH_DIN, TOUCH_DOUT);
WebServer server(80);

static const uint16_t BUF_LINES = 24;
static lv_disp_draw_buf_t drawBuf;
static lv_color_t *buf1 = nullptr;  // allocated in setup() so it lives on the heap

// ---------------------------------------------------------------------------
// Live state
// ---------------------------------------------------------------------------
static const char *URL_CLAUDE = "https://status.claude.com/api/v2/status.json";
static const char *URL_CHATGPT = "https://status.openai.com/api/v2/status.json";
static const uint32_t STATUS_EVERY_MS = 60 * 1000;
static const uint32_t STATUS_STALE_S = 5 * 60;   // no successful check for 5 min -> grey dot
static const long USAGE_AGE_NOTE_S = 5 * 60;      // show "25m ago" after this
static const long USAGE_OLD_S = 60 * 60;          // dim the bars after this

extern const uint8_t rootca_crt_bundle_start[] asm("_binary_data_cert_x509_crt_bundle_bin_start");

struct Limit { bool have; int pct; long resetsIn; };
struct Service { bool have; uint32_t okMs; char indicator[12]; };  // none/minor/major/critical
struct Live {
  Service claude = {false, 0, "unknown"};
  Service chatgpt = {false, 0, "unknown"};
  bool haveUsage = false;
  uint32_t usageMs = 0;
  Limit five = {false, 0, 0};
  Limit week = {false, 0, 0};

  // Codex limits (ChatGPT plan), pushed by the Codex watcher after each codex exec
  bool haveCodex = false;
  uint32_t codexMs = 0;
  Limit cxFive = {false, 0, 0};
  Limit cxWeek = {false, 0, 0};

  // Activity from the Claude Code hooks and the Codex watcher (POST /activity)
  uint8_t cState = 0;          // ClaudeState
  uint32_t cMs = 0;            // last Claude event
  uint32_t cSince = 0;         // when cState last changed
  char inputSess[40] = "";     // session waiting for you (empty = none)
  uint32_t inputMs = 0;
  bool cxActive = false;       // a codex exec is running
  uint8_t cxRole = 0;          // CodexRole
  uint32_t cxMs = 0;
  uint32_t cxDoneMs = 0;
  bool postCodex = false;      // Codex just handed back: Claude's next reading/running = checking it
  uint32_t postCodexMs = 0;
};
static Live live;                      // shared between the status task, web server and UI
static SemaphoreHandle_t liveMutex;

// ---------------------------------------------------------------------------
// Mood and avatar (Mood and AvatarId come from avatars.h)
// ---------------------------------------------------------------------------
static Mood mood = MOOD_SLEEP;
static AvatarId avatar = AV_REVENANT;
static Preferences prefs;
static char caption[40] = "Starting up";
static uint32_t frameNo = 0;

// Claude Code activity (from the hooks) and Codex roles (from the codex exec form)
enum ClaudeState : uint8_t { CS_IDLE = 0, CS_THINK, CS_READ, CS_WRITE, CS_RUN, CS_INPUT, CS_ERROR, CS_DONE, CS_DELEGATE };
enum CodexRole : uint8_t { CX_WRITE = 0, CX_FIX, CX_REVIEW };
// What the screen shows, after priorities are applied
enum Disp : uint8_t {
  D_NONE = 0, D_THINK, D_READ, D_WRITE, D_RUN, D_INPUT, D_ERROR, D_DONE,
  D_CX_WRITE, D_CX_FIX, D_CX_REVIEW, D_CHECK, D_BOTH, D_CX_DONE
};
static const uint32_t CLAUDE_EXPIRE_MS = 120 * 1000;     // no hook events for 2 min: back to moods
static const uint32_t INPUT_EXPIRE_MS = 10 * 60 * 1000;
static const uint32_t CODEX_EXPIRE_MS = 4UL * 3600 * 1000;
static const uint32_t POSTCODEX_EXPIRE_MS = 10 * 60 * 1000;
static Mood animMood = MOOD_SLEEP;      // mood used for drawing (activity can override it)
static bool showCodex = false;          // right-hand column: Claude limits or Codex limits

// ---------------------------------------------------------------------------
// Themes: crimson for the hologram avatars, the original navy look for Sprout
// ---------------------------------------------------------------------------
struct Theme {
  uint32_t bg, text, subtle, muted, info, divider, avatarBg, ring, track;
  uint32_t bar5, barW, hot, ok, warn, down, unknown;
  lv_opa_t frameOpa;            // bar outline strength
  const lv_font_t *titleFont;
  int titleSpace, titleY;
  const lv_font_t *smallFont;   // reset lines, caption, pace line
  int dividerH, footDividerY;
  bool circle;                  // round backdrop behind the avatar
  bool capsLabels;              // "5-HOUR LIMIT" vs "5-hour limit"
  uint32_t paceWarn;            // pace line when you'll run out early (small text needs a bright colour)
};

static const Theme CRIMSON = {
  0x100A0D, 0xFFF5F7, 0xFFD3DC, 0xC09AA4, 0xFFEDF1, 0xA0485E, 0x3A1826, 0xFF5C7A, 0x7A3A4C,
  0xFF4F6F, 0xFFC4D0, 0xFFB547, 0x6FD0A8, 0xFFB547, 0xFF4D4D, 0x8A7A80,
  LV_OPA_COVER, &lv_font_montserrat_14, 3, 10, &lv_font_montserrat_14, 2, 203, false, true, 0xFFB547,
};

static const Theme NAVY = {  // the original Sprout colours and styling
  0x141B2D, 0xF1EFE8, 0xC9C7BF, 0x8B91A8, 0xC4CADB, 0x2A3450, 0x1F2840, 0xC9E8C9, 0x26304A,
  0xF0A070, 0x7FD3E0, 0xFF7A6B, 0x5DCAA5, 0xEF9F27, 0xF09595, 0x5F6680,
  153, &lv_font_montserrat_16, 0, 9, &lv_font_montserrat_12, 1, 204, true, false, 0xFFC560,   // light amber: the coral "hot" was too dark for small text on navy
};

static const Theme *TH = &CRIMSON;

#define C_BG        (TH->bg)
#define C_TEXT      (TH->text)
#define C_SUBTLE    (TH->subtle)
#define C_MUTED     (TH->muted)
#define C_INFO      (TH->info)
#define C_DIVIDER   (TH->divider)
#define C_AVATAR_BG (TH->avatarBg)
#define C_RING      (TH->ring)
#define C_TRACK     (TH->track)
#define C_ORANGE    (TH->bar5)
#define C_CYAN      (TH->barW)
#define C_HOT       (TH->hot)
#define C_OK        (TH->ok)
#define C_WARN      (TH->warn)
#define C_DOWN      (TH->down)
#define C_UNKNOWN   (TH->unknown)

// Weekly pace prediction needs the real date, so the board syncs its clock over NTP.
// Override these in secrets.h if you want another zone or your router as the NTP server.
#ifndef SPROUT_TZ
#define SPROUT_TZ "ACST-9:30ACDT,M10.1.0,M4.1.0/3"   // default: Adelaide time, with daylight saving (override in secrets.h)
#endif
#ifndef SPROUT_NTP
#define SPROUT_NTP "pool.ntp.org"
#endif
static const long WEEK_S = 7L * 86400;   // assumes the weekly limit is a rolling 7-day window

// ---------------------------------------------------------------------------
// Avatar image: 32x32 RGBA from avatars.cpp, scaled 3x into a 96x96 ARGB image
// ---------------------------------------------------------------------------
static const int AV_SCALE = 3;
static const int AV_PX = AV_SIZE * AV_SCALE;  // 96
static const size_t AV_IMG_BYTES = AV_PX * AV_PX * LV_IMG_PX_SIZE_ALPHA_BYTE;
static uint8_t avRgba[AV_SIZE * AV_SIZE * 4];
static uint8_t *avImgBuf = nullptr;  // allocated in setup()
static lv_img_dsc_t avImg;

static void drawSprout(uint32_t t);

static void renderAvatarImage(uint32_t t, int &offsetY, int &offsetX, const AvatarFx *fx) {
  offsetX = 0;
  if (avatar == AV_SPROUT) {
    drawSprout(t);
    if (animMood == MOOD_SLEEP) offsetY = 0;
    else if (animMood == MOOD_BUSY) offsetY = (t % 4 < 2) ? -1 : 1;
    else offsetY = (int)lroundf(sinf(t * 0.25f) * 2);
    return;
  }
  offsetY = renderAvatar(avatar, animMood, t, avRgba, fx, &offsetX);
  for (int y = 0; y < AV_SIZE; y++) {
    for (int x = 0; x < AV_SIZE; x++) {
      const uint8_t *s = &avRgba[(y * AV_SIZE + x) * 4];
      lv_color_t c = lv_color_make(s[0], s[1], s[2]);
      for (int dy = 0; dy < AV_SCALE; dy++) {
        uint8_t *d = &avImgBuf[((y * AV_SCALE + dy) * AV_PX + x * AV_SCALE) * LV_IMG_PX_SIZE_ALPHA_BYTE];
        for (int dx = 0; dx < AV_SCALE; dx++) {
          d[0] = c.full & 0xFF;
          d[1] = c.full >> 8;
          d[2] = s[3];
          d += LV_IMG_PX_SIZE_ALPHA_BYTE;
        }
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Sprout: the original green pixel pet (10x10 grid, 8 px per cell = 80x80),
// drawn straight into the 96x96 avatar image, in its original colours
// ---------------------------------------------------------------------------
static const int SC = 8;
static const int SPR = 80;
static const int SPROUT_OX = 8, SPROUT_OY = 10;  // keeps Sprout where it sat in the old layout
struct SproutLook { uint32_t body, leaf; };
static const SproutLook SPROUT_LOOKS[MOOD_COUNT] = {
  {0x5FB86B, 0x3D8C4A},  // calm
  {0x7FAE5A, 0x8A9A3A},  // nearly out
  {0x6F9A6A, 0x8B5A3C},  // outage
  {0x4FA05C, 0x3D8C4A},  // resting
};
static const char *BODY[10] = {
  "..........", "..........", "..........", "..bbbbbb..", ".bbbbbbbb.",
  ".bbbbbbbb.", ".bbbbbbbb.", ".bbbbbbbb.", "..bb..bb..", "..bb..bb.."};
static const char *LEAF_A[3]     = {".....aa...", "....aa....", "....a....."};
static const char *LEAF_B[3]     = {"...aa.....", "....aa....", "....a....."};
static const char *LEAF_DROOP[3] = {"..........", "....aaa...", "....a....."};
static const char *LEAF_CURL[3]  = {"..........", "....aa....", "....a....."};

static inline uint8_t *pxAt(int x, int y) {
  return &avImgBuf[((y + SPROUT_OY) * AV_PX + x + SPROUT_OX) * LV_IMG_PX_SIZE_ALPHA_BYTE];
}

static void fill(int x, int y, int w, int h, lv_color_t c) {
  for (int yy = y; yy < y + h; yy++) {
    if (yy < 0 || yy >= SPR) continue;
    for (int xx = x; xx < x + w; xx++) {
      if (xx < 0 || xx >= SPR) continue;
      uint8_t *p = pxAt(xx, yy);
      p[0] = c.full & 0xFF; p[1] = c.full >> 8; p[2] = 0xFF;
    }
  }
}

static void blend(int x, int y, int w, int h, lv_color_t c, uint8_t opa) {
  for (int yy = y; yy < y + h; yy++) {
    if (yy < 0 || yy >= SPR) continue;
    for (int xx = x; xx < x + w; xx++) {
      if (xx < 0 || xx >= SPR) continue;
      uint8_t *p = pxAt(xx, yy);
      if (p[2] == 0) {
        p[0] = c.full & 0xFF; p[1] = c.full >> 8; p[2] = opa;
      } else {
        lv_color_t e; e.full = p[0] | (p[1] << 8);
        lv_color_t m = lv_color_mix(c, e, opa);
        p[0] = m.full & 0xFF; p[1] = m.full >> 8;
      }
    }
  }
}

static void drawSprout(uint32_t t) {
  const Mood mood = animMood;   // activity can override the mood while Claude Code works
  const SproutLook &d = SPROUT_LOOKS[mood];
  const lv_color_t INK = lv_color_hex(0x1B1B1B);
  const lv_color_t WHITE = lv_color_hex(0xFFFFFF);
  const lv_color_t body = lv_color_hex(d.body);
  const lv_color_t leaf = lv_color_hex(d.leaf);

  memset(avImgBuf, 0, AV_IMG_BYTES);

  const char **lf;
  if (mood == MOOD_BUSY || mood == MOOD_OUTAGE) lf = LEAF_DROOP;
  else if (mood == MOOD_SLEEP) lf = LEAF_CURL;
  else lf = ((t / 8) % 2) ? LEAF_A : LEAF_B;

  for (int r = 0; r < 3; r++)
    for (int c = 0; c < 10; c++)
      if (lf[r][c] == 'a') fill(c * SC, r * SC, SC, SC, leaf);
  for (int r = 3; r < 10; r++)
    for (int c = 0; c < 10; c++)
      if (BODY[r][c] == 'b') fill(c * SC, r * SC, SC, SC, body);

  blend(2 * SC, 3 * SC + 2, SC, 4, WHITE, 46);

  bool blink = (mood == MOOD_SLEEP) || (t % 40 < 2);
  const int eyeCols[2] = {2, 7};
  for (int k = 0; k < 2; k++) {
    int ex = eyeCols[k] * SC, ey = 4 * SC;
    if (mood == MOOD_OUTAGE) {
      for (int i = 0; i < 7; i++) {
        fill(ex + i, ey + 2 + i, 2, 2, INK);
        fill(ex + SC - 2 - i, ey + 2 + i, 2, 2, INK);
      }
    } else if (blink) {
      fill(ex + 1, ey + SC + 2, SC - 2, 2, INK);
    } else {
      fill(ex + 2, ey + 1, SC - 4, 2 * SC - 3, INK);
      fill(ex + 3, ey + 3, 2, 2, WHITE);
    }
    if (mood == MOOD_BUSY) {
      for (int i = 0; i < SC; i++) {
        int dy = (i * 3 + 4) / 8;
        int y = (k == 0) ? ey - 1 - dy : ey - 4 + dy;
        fill(ex + i, y - 1, 1, 2, INK);
      }
    }
  }

  int mx = 5 * SC, my = 6 * SC + 5;
  switch (mood) {
    case MOOD_CALM: fill(mx - 4, my, 8, 2, INK); break;
    case MOOD_BUSY: {
      int w = (t % 6 < 3) ? 0 : 1;
      fill(mx - 4, my + w, 3, 2, INK);
      fill(mx - 1, my + 1 - w, 2, 2, INK);
      fill(mx + 1, my + w, 3, 2, INK);
      break;
    }
    case MOOD_OUTAGE:
      fill(mx - 3, my - 2, 6, 6, INK);
      fill(mx - 1, my, 2, 2, body);
      break;
    default: fill(mx - 2, my, 4, 2, INK); break;
  }

  if (mood != MOOD_OUTAGE) {
    blend(1 * SC + 2, 6 * SC + 1, SC - 3, 3, lv_color_hex(0xF08C82), 153);
    blend(8 * SC + 1, 6 * SC + 1, SC - 3, 3, lv_color_hex(0xF08C82), 153);
  }
  if (mood == MOOD_BUSY) {
    int dy = ((t % 16) * 7) / 10;
    fill(9 * SC, 3 * SC + dy, 5, 7, lv_color_hex(0x85B7EB));
  }
  if (mood == MOOD_OUTAGE && t % 9 < 2) {
    blend(0, (3 + t % 7) * SC, 10 * SC, 3, lv_color_hex(0xFF5A5A), 90);
  }
}

// ---------------------------------------------------------------------------
// UI objects
// ---------------------------------------------------------------------------
struct SegBar {
  lv_obj_t *frame;
  lv_obj_t *tracks[16];
  lv_obj_t *fills[16];
  int segW[16];
};

static lv_obj_t *titleLabel, *ipLabel, *avatarObj, *dcLabel, *dcGhost, *captionLabel, *syncLabel;
static lv_obj_t *p5Label, *r5Label, *pwLabel, *rwLabel, *paceLabel, *claudeDot, *gptDot;
static lv_obj_t *divTop, *divFoot, *circleObj, *l5Label, *lwLabel, *claudeName, *gptName;
static lv_obj_t *beam[3];
static SegBar bar5, barW;
// Footer names double as the Claude / Codex limits switch: the selected one is bright with a
// blinking cursor, the other is dimmed and glitches (ghost copy, jitter, scrambled letters)
static lv_obj_t *claudeGhost, *gptGhost, *srcCursor;

// Codex overlays: helper drone and its effects, drawn over the avatar column
static const int DR_W = 26, DR_H = 28;           // 13x14 cells at 2 px
static uint8_t droneBuf[DR_W * DR_H * LV_IMG_PX_SIZE_ALPHA_BYTE];
static lv_img_dsc_t droneDsc;
static lv_obj_t *droneObj;
static lv_obj_t *beamDot[4];                      // Codex writing: dots along the link
static lv_obj_t *armDot[7], *armJoint, *weldHot, *weldGlow, *spark[4];   // Codex fixing
static lv_obj_t *revScan, *revGlow;               // Codex reviewing: violet line across the avatar
static lv_obj_t *chkLine[6], *chkHalo, *chkBar, *chkBarGlow, *chkBracket[4];   // Claude checking Codex
static lv_point_t chkPts[6][2], brkPts[4][3];
static lv_obj_t *cxRing;                          // Codex done: ring from the antenna
static lv_obj_t *cxChip;                          // Claude + Codex: "CODEX" tag by the parked drone
static int tagKindShown = -1;                     // which tag (DC / INPUT) the tag labels are coloured for

static void setSourceLabels() {
  if (TH->capsLabels) {
    lv_label_set_text(l5Label, showCodex ? "CODEX 5-HOUR" : "CLAUDE 5-HOUR");
    lv_label_set_text(lwLabel, showCodex ? "CODEX WEEKLY" : "CLAUDE WEEKLY");
  } else {
    lv_label_set_text(l5Label, showCodex ? "Codex 5-hour" : "Claude 5-hour");
    lv_label_set_text(lwLabel, showCodex ? "Codex weekly" : "Claude weekly");
  }
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t col, int radius) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_set_pos(o, x, y);
  lv_obj_set_size(o, w, h);
  lv_obj_set_style_bg_color(o, lv_color_hex(col), 0);
  lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(o, 0, 0);
  lv_obj_set_style_pad_all(o, 0, 0);
  lv_obj_set_style_radius(o, radius, 0);
  lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
  return o;
}

static lv_obj_t *label(lv_obj_t *parent, const char *txt, const lv_font_t *font, uint32_t col) {
  lv_obj_t *l = lv_label_create(parent);
  lv_label_set_text(l, txt);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
  return l;
}

static void makeSegBar(SegBar &b, int x, int y, int w) {
  const int H = 16, PAD = 3, BORDER = 1, N = 16;
  const float GAP = 2.5f;
  const float sw = (w - PAD * 2 - GAP * (N - 1)) / N;

  b.frame = box(lv_scr_act(), x, y, w, H, C_BG, 4);
  lv_obj_set_style_bg_opa(b.frame, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(b.frame, BORDER, 0);
  lv_obj_set_style_border_opa(b.frame, TH->frameOpa, 0);

  for (int i = 0; i < N; i++) {
    int left = (int)lroundf(PAD + i * (sw + GAP)) - BORDER;
    int right = (int)lroundf(PAD + i * (sw + GAP) + sw) - BORDER;
    b.segW[i] = right - left;
    b.tracks[i] = box(b.frame, left, PAD - BORDER, b.segW[i], H - PAD * 2, C_TRACK, 2);
    b.fills[i] = box(b.tracks[i], 0, 0, 0, H - PAD * 2, C_ORANGE, 2);
  }
}

static void setSegBar(SegBar &b, int pct, uint32_t col) {
  lv_obj_set_style_border_color(b.frame, lv_color_hex(col), 0);
  float filled = pct / 100.0f * 16;
  for (int i = 0; i < 16; i++) {
    float f = filled - i;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    lv_obj_set_width(b.fills[i], (int)lroundf(f * b.segW[i]));
    lv_obj_set_style_bg_color(b.fills[i], lv_color_hex(col), 0);
  }
}

static void refreshCb(lv_timer_t *);

static inline void textCol(lv_obj_t *o, uint32_t c) { lv_obj_set_style_text_color(o, lv_color_hex(c), 0); }
static inline void bgCol(lv_obj_t *o, uint32_t c) { lv_obj_set_style_bg_color(o, lv_color_hex(c), 0); }

// Restyles every themed object for the current avatar. Colours that depend on live
// data (percentages, bars, dots) are set by refreshCb, which runs straight after.
static void applyTheme() {
  TH = (avatar == AV_SPROUT) ? &NAVY : &CRIMSON;
  bgCol(lv_scr_act(), C_BG);

  lv_obj_set_style_text_font(titleLabel, TH->titleFont, 0);
  lv_obj_set_style_text_letter_space(titleLabel, TH->titleSpace, 0);
  lv_obj_set_pos(titleLabel, 14, TH->titleY);
  textCol(titleLabel, C_TEXT);
  textCol(ipLabel, C_INFO);

  lv_obj_set_height(divTop, TH->dividerH);
  lv_obj_set_height(divFoot, TH->dividerH);
  lv_obj_set_y(divFoot, TH->footDividerY);
  bgCol(divTop, C_DIVIDER);
  bgCol(divFoot, C_DIVIDER);

  bgCol(circleObj, C_AVATAR_BG);
  if (TH->circle) lv_obj_clear_flag(circleObj, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(circleObj, LV_OBJ_FLAG_HIDDEN);
  for (lv_obj_t *b : beam) bgCol(b, C_RING);
  // DC tag: crimson with a cyan ghost, or cyan with a crimson ghost on Sprout's navy
  uint32_t dcMain = (TH == &NAVY) ? 0x7FD3E0 : C_RING, dcSplit = (TH == &NAVY) ? 0xFF5C7A : 0x3FE0FF;
  textCol(dcLabel, dcMain);
  lv_obj_set_style_border_color(dcLabel, lv_color_hex(dcMain), 0);
  textCol(dcGhost, dcSplit);

  setSourceLabels();
  if (claudeGhost) {
    uint32_t g = (TH == &NAVY) ? 0xFF5C7A : 0x3FE0FF;
    textCol(claudeGhost, g);
    textCol(gptGhost, g);
    bgCol(srcCursor, (TH == &NAVY) ? 0x7FD3E0 : C_RING);
  }
  tagKindShown = -1;
  textCol(l5Label, C_SUBTLE);
  textCol(lwLabel, C_SUBTLE);

  for (lv_obj_t *o : {captionLabel, r5Label, rwLabel, paceLabel, syncLabel}) {
    lv_obj_set_style_text_font(o, o == syncLabel ? &lv_font_montserrat_14 : TH->smallFont, 0);
    textCol(o, C_INFO);
  }
  textCol(claudeName, C_TEXT);
  textCol(gptName, C_TEXT);

  for (SegBar *b : {&bar5, &barW}) {
    lv_obj_set_style_border_opa(b->frame, TH->frameOpa, 0);
    for (lv_obj_t *t : b->tracks) bgCol(t, C_TRACK);
  }
}

static void applyAvatar() {
  applyTheme();
  lv_label_set_text(titleLabel, avatar == AV_SPROUT ? "Sprout" : avatarName(avatar));
  bool hasBeam = avatarHasBeam(avatar);
  for (lv_obj_t *b : beam) {
    if (hasBeam) lv_obj_clear_flag(b, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
  }
}

static lv_obj_t *dot(lv_obj_t *scr, int w, int h, uint32_t col, int radius = 0) {
  lv_obj_t *o = box(scr, 0, 0, w, h, col, radius);
  lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
  return o;
}

static lv_obj_t *ovLine(lv_obj_t *scr, lv_point_t *pts, int n, uint32_t col) {
  for (int i = 0; i < n; i++) pts[i] = {0, 0};
  lv_obj_t *l = lv_line_create(scr);
  lv_line_set_points(l, pts, n);
  lv_obj_set_style_line_width(l, 1, 0);
  lv_obj_set_style_line_color(l, lv_color_hex(col), 0);
  lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
  return l;
}

static void buildOverlays(lv_obj_t *scr) {
  revGlow = dot(scr, 6, 96, 0xC9B8FF);
  lv_obj_set_style_bg_opa(revGlow, 40, 0);
  revScan = dot(scr, 2, 96, 0xC9B8FF);
  lv_obj_set_style_bg_opa(revScan, 128, 0);

  for (int i = 0; i < 6; i++) chkLine[i] = ovLine(scr, chkPts[i], 2, i < 2 ? 0xFF2A3A : (i % 2 ? 0xFFC4D0 : 0xFF3B4A));
  chkHalo = dot(scr, 18, 18, 0xFF2A3A, LV_RADIUS_CIRCLE);
  for (int i = 0; i < 7; i++) armDot[i] = dot(scr, 2, 2, 0x6E747E);
  armJoint = dot(scr, 3, 3, 0x8A5A2E);
  weldGlow = dot(scr, 14, 14, 0xFFB547, LV_RADIUS_CIRCLE);
  lv_obj_set_style_bg_opa(weldGlow, 64, 0);
  weldHot = dot(scr, 4, 4, 0xFFFFFF);
  for (int i = 0; i < 4; i++) spark[i] = dot(scr, 2, 2, i % 2 ? 0xFFB547 : 0xFFE0A0);
  for (int i = 0; i < 4; i++) beamDot[i] = dot(scr, 2, 2, 0x3FE0FF);

  droneDsc.header.always_zero = 0;
  droneDsc.header.w = DR_W;
  droneDsc.header.h = DR_H;
  droneDsc.header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
  droneDsc.data_size = sizeof(droneBuf);
  droneDsc.data = droneBuf;
  droneObj = lv_img_create(scr);
  lv_img_set_src(droneObj, &droneDsc);
  lv_obj_add_flag(droneObj, LV_OBJ_FLAG_HIDDEN);

  chkBarGlow = dot(scr, DR_W + 6, 4, 0xFF3B4A);
  lv_obj_set_style_bg_opa(chkBarGlow, 77, 0);
  chkBar = dot(scr, DR_W + 6, 2, 0xFF3B4A);
  lv_obj_set_style_bg_opa(chkBar, 240, 0);
  for (int i = 0; i < 4; i++) chkBracket[i] = ovLine(scr, brkPts[i], 3, 0xFF5C7A);

  cxRing = dot(scr, 10, 10, 0x9FFFD8, LV_RADIUS_CIRCLE);
  lv_obj_set_style_bg_opa(cxRing, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(cxRing, 1, 0);
  lv_obj_set_style_border_color(cxRing, lv_color_hex(0x9FFFD8), 0);

  cxChip = label(scr, "CODEX", &lv_font_montserrat_12, 0x3FE0FF);
  lv_obj_set_style_text_letter_space(cxChip, 2, 0);
  lv_obj_set_pos(cxChip, 34, 44);
  lv_obj_add_flag(cxChip, LV_OBJ_FLAG_HIDDEN);
}

static void buildUi() {
  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  // Header
  titleLabel = label(scr, "", &lv_font_montserrat_14, C_TEXT);
  lv_obj_set_style_text_letter_space(titleLabel, 3, 0);
  lv_obj_set_pos(titleLabel, 14, 10);
  ipLabel = label(scr, "Joining Wi-Fi", &lv_font_montserrat_14, C_INFO);
  lv_obj_align(ipLabel, LV_ALIGN_TOP_RIGHT, -14, 10);
  divTop = box(scr, 12, 33, 296, 2, C_DIVIDER, 0);

  // Round backdrop (Sprout only), projector beam (Spectre only) and the avatar image
  circleObj = box(scr, 24, 56, 108, 108, C_AVATAR_BG, LV_RADIUS_CIRCLE);
  beam[0] = box(scr, 46, 158, 64, 1, C_RING, 0);
  beam[1] = box(scr, 56, 160, 44, 1, C_RING, 0);
  beam[2] = box(scr, 68, 162, 20, 1, C_RING, 0);

  avImg.header.always_zero = 0;
  avImg.header.w = AV_PX;
  avImg.header.h = AV_PX;
  avImg.header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
  avImg.data_size = AV_IMG_BYTES;
  avImg.data = avImgBuf;
  avatarObj = lv_img_create(scr);
  lv_img_set_src(avatarObj, &avImg);
  lv_obj_set_pos(avatarObj, 30, 58);

  // Sleep tag: a boxed "DC" that glitches, with an offset ghost copy behind it
  // in a second colour (the split-colour cyberpunk look)
  for (lv_obj_t **o : {&dcGhost, &dcLabel}) {
    *o = label(scr, "DC", &lv_font_montserrat_12, C_RING);
    lv_obj_set_style_text_letter_space(*o, 2, 0);
    lv_obj_set_style_pad_hor(*o, 4, 0);
    lv_obj_set_style_pad_ver(*o, 1, 0);
    lv_obj_set_style_border_width(*o, 1, 0);
    lv_obj_set_style_border_color(*o, lv_color_hex(C_RING), 0);
    lv_obj_add_flag(*o, LV_OBJ_FLAG_HIDDEN);
  }
  lv_obj_set_style_border_opa(dcGhost, LV_OPA_TRANSP, 0);  // same size as the main tag, text only
  lv_obj_set_style_text_opa(dcGhost, 170, 0);

  captionLabel = label(scr, "", &lv_font_montserrat_14, C_INFO);
  lv_obj_set_width(captionLabel, 150);
  lv_obj_set_style_text_align(captionLabel, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(captionLabel, 3, 175);

  // Usage bars
  l5Label = label(scr, "", &lv_font_montserrat_12, C_SUBTLE);
  lv_obj_set_pos(l5Label, 150, 49);
  p5Label = label(scr, "--", &lv_font_montserrat_18, C_ORANGE);
  makeSegBar(bar5, 150, 68, 156);
  r5Label = label(scr, "", &lv_font_montserrat_14, C_INFO);

  lwLabel = label(scr, "", &lv_font_montserrat_12, C_SUBTLE);
  lv_obj_set_pos(lwLabel, 150, 117);
  pwLabel = label(scr, "--", &lv_font_montserrat_18, C_CYAN);
  makeSegBar(barW, 150, 136, 156);
  rwLabel = label(scr, "", &lv_font_montserrat_14, C_INFO);
  paceLabel = label(scr, "", &lv_font_montserrat_14, C_INFO);

  // Footer
  divFoot = box(scr, 12, 203, 296, 2, C_DIVIDER, 0);
  claudeDot = box(scr, 14, 217, 9, 9, C_UNKNOWN, LV_RADIUS_CIRCLE);
  claudeGhost = label(scr, "Claude", &lv_font_montserrat_14, 0x3FE0FF);   // behind the name
  gptGhost = label(scr, "ChatGPT", &lv_font_montserrat_14, 0x3FE0FF);
  claudeName = label(scr, "Claude", &lv_font_montserrat_14, C_TEXT);
  lv_obj_set_pos(claudeName, 28, 212);
  gptDot = box(scr, 88, 217, 9, 9, C_UNKNOWN, LV_RADIUS_CIRCLE);
  gptName = label(scr, "ChatGPT", &lv_font_montserrat_14, C_TEXT);
  lv_obj_set_pos(gptName, 102, 212);
  syncLabel = label(scr, "", &lv_font_montserrat_14, C_INFO);
  srcCursor = box(scr, 0, 214, 2, 13, C_RING, 0);   // blinking cursor after the selected name

  buildOverlays(scr);
  applyAvatar();
}

// ---------------------------------------------------------------------------
// Turning live data into what's on screen
// ---------------------------------------------------------------------------
static bool isDown(const char *ind) { return !strcmp(ind, "major") || !strcmp(ind, "critical"); }

static uint32_t dotColour(const char *ind, bool stale) {
  if (stale) return C_UNKNOWN;
  if (!strcmp(ind, "none")) return C_OK;
  if (!strcmp(ind, "minor")) return C_WARN;
  if (isDown(ind)) return C_DOWN;
  return C_UNKNOWN;
}

static void formatDuration(long s, char *out, size_t n) {
  if (s <= 0) { snprintf(out, n, "now"); return; }
  long d = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60;
  if (d > 0) snprintf(out, n, "%ldd %ldh", d, h);
  else snprintf(out, n, "%ldh %ldm", h, m);
}

// Shows one limit. Values are kept until their window resets (usage only refreshes while
// Claude Code is in use); once the reset time passes the bar drops to 0%.
static void formatAge(long s, char *out, size_t n) {
  if (s < 3600) snprintf(out, n, "%ldm ago", s / 60);
  else if (s < 86400) snprintf(out, n, "%ldh ago", s / 3600);
  else snprintf(out, n, "%ldd ago", s / 86400);
}

static void showLimit(const Limit &l, long ageS, lv_obj_t *pct, lv_obj_t *reset, SegBar &bar,
                      uint32_t normal, int pctY, int resetY, const char *waiting) {
  long left = l.resetsIn - ageS;
  if (!l.have) {
    lv_label_set_text(pct, "--");
    lv_obj_set_style_text_color(pct, lv_color_hex(C_MUTED), 0);
    lv_label_set_text(reset, waiting);
    setSegBar(bar, 0, C_MUTED);
  } else if (left <= 0) {
    lv_label_set_text(pct, "0%");
    lv_obj_set_style_text_color(pct, lv_color_hex(normal), 0);
    lv_label_set_text(reset, "Reset, waiting for update");
    setSegBar(bar, 0, normal);
  } else {
    bool old = ageS >= USAGE_OLD_S;   // over an hour old: dim it so it doesn't mislead
    uint32_t col = old ? C_MUTED : (l.pct >= 80 ? C_HOT : normal);
    char dur[16], age[16];
    formatDuration(left, dur, sizeof(dur));
    formatAge(ageS, age, sizeof(age));
    lv_label_set_text_fmt(pct, "%d%%", l.pct);
    lv_obj_set_style_text_color(pct, lv_color_hex(col), 0);
    if (old) {
      // alternate every 3 s between the reset time and a hint
      if ((millis() / 3000) % 2) lv_label_set_text(reset, showCodex ? "Refresh by running Codex" : "Refresh in Claude Code");
      else lv_label_set_text_fmt(reset, "Resets %s, %s", dur, age);
    } else if (ageS >= USAGE_AGE_NOTE_S) {
      lv_label_set_text_fmt(reset, "Resets %s, %s", dur, age);
    } else {
      lv_label_set_text_fmt(reset, "Resets in %s", dur);
    }
    setSegBar(bar, l.pct, col);
  }
  lv_obj_align(pct, LV_ALIGN_TOP_RIGHT, -14, pctY);
  lv_obj_align(reset, LV_ALIGN_TOP_RIGHT, -14, resetY);
}

// Weekly pace: average burn rate since the window opened, projected forward.
// rate = pct / time elapsed in the window; time to 100% = (100 - pct) / rate.
static void showPace(const Limit &l, long ageS) {
  long left = l.resetsIn - ageS;
  long elapsed = WEEK_S - l.resetsIn;   // as of the last update
  uint32_t col = C_INFO;
  if (!l.have || left <= 0) {
    lv_label_set_text(paceLabel, "");
  } else if (l.pct >= 100) {
    lv_label_set_text(paceLabel, "Out until reset");
    col = TH->paceWarn;
  } else if (elapsed < 6 * 3600 || l.pct < 2) {
    lv_label_set_text(paceLabel, "Pace: too early");
    col = C_MUTED;
  } else {
    double secsTo100 = (100 - l.pct) * (double)elapsed / l.pct;
    long fromNow = (long)secsTo100 - ageS;
    if (fromNow >= left) {
      lv_label_set_text(paceLabel, "Pace: OK all week");
      col = C_OK;
    } else if (fromNow <= 0) {
      lv_label_set_text(paceLabel, "Pace: out any time");
      col = TH->paceWarn;
    } else {
      col = TH->paceWarn;
      time_t now = time(nullptr);
      if (now > 1700000000) {   // clock synced over NTP
        time_t at = now + fromNow;
        struct tm n, a;
        localtime_r(&now, &n);
        localtime_r(&at, &a);
        static const char *DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
        int h12 = a.tm_hour % 12 == 0 ? 12 : a.tm_hour % 12;
        const char *day = (a.tm_yday == n.tm_yday && a.tm_year == n.tm_year) ? "today" : DAYS[a.tm_wday];
        lv_label_set_text_fmt(paceLabel, "Pace: out %s %d%s", day, h12, a.tm_hour < 12 ? "am" : "pm");
      } else {
        char dur[16];
        formatDuration(fromNow, dur, sizeof(dur));
        lv_label_set_text_fmt(paceLabel, "Pace: out in %s", dur);
      }
    }
  }
  if (ageS >= USAGE_OLD_S && col != C_INFO) col = C_MUTED;   // stale data: don't shout
  textCol(paceLabel, col);
  lv_obj_align(paceLabel, LV_ALIGN_TOP_RIGHT, -14, TH->smallFont == &lv_font_montserrat_14 ? 179 : 177);
}

static bool limitHigh(const Limit &l, long ageS) { return l.have && l.resetsIn - ageS > 0 && l.pct >= 80; }

// Runs once a second on the UI core
static void refreshCb(lv_timer_t *) {
  if (WiFi.status() == WL_CONNECTED) lv_label_set_text(ipLabel, WiFi.localIP().toString().c_str());
  else lv_label_set_text(ipLabel, "Joining Wi-Fi");
  lv_obj_align(ipLabel, LV_ALIGN_TOP_RIGHT, -14, 10);

  Live s;
  xSemaphoreTake(liveMutex, portMAX_DELAY);
  s = live;
  xSemaphoreGive(liveMutex);

  uint32_t now = millis();
  auto ageOf = [now](uint32_t ms) { return (long)((now - ms) / 1000); };
  bool claudeFresh = s.claude.have && ageOf(s.claude.okMs) <= (long)STATUS_STALE_S;
  bool gptFresh = s.chatgpt.have && ageOf(s.chatgpt.okMs) <= (long)STATUS_STALE_S;
  long usageAge = s.haveUsage ? ageOf(s.usageMs) : 0;
  long codexAge = s.haveCodex ? ageOf(s.codexMs) : 0;

  // Mood
  bool claudeDown = claudeFresh && isDown(s.claude.indicator);
  bool gptDown = gptFresh && isDown(s.chatgpt.indicator);
  bool nearlyOut = limitHigh(s.five, usageAge) || limitHigh(s.week, usageAge) ||
                   limitHigh(s.cxFive, codexAge) || limitHigh(s.cxWeek, codexAge);
  if (!claudeFresh && !gptFresh) {
    mood = MOOD_SLEEP;
    snprintf(caption, sizeof(caption), "%s",
             WiFi.status() != WL_CONNECTED ? "No Wi-Fi"
             : (s.claude.have || s.chatgpt.have) ? "Can't reach the internet" : "Checking status");
  } else if (claudeDown || gptDown) {
    mood = MOOD_OUTAGE;
    snprintf(caption, sizeof(caption), "%s",
             claudeDown && gptDown ? "Both are down" : claudeDown ? "Claude is down" : "ChatGPT is down");
  } else if (nearlyOut) {
    mood = MOOD_BUSY;
    snprintf(caption, sizeof(caption), "%s", avatar == AV_SPROUT ? "Thirsty" : "Running hot");
  } else {
    mood = MOOD_CALM;
    snprintf(caption, sizeof(caption), "%s", avatar == AV_SPROUT ? "Growing" : "Watching");
  }

  // Limits (counting down locally between updates): Claude's, or Codex's after tapping ChatGPT
  if (showCodex) {
    showLimit(s.cxFive, codexAge, p5Label, r5Label, bar5, C_ORANGE, 45, 89, "Waiting for Codex");
    showLimit(s.cxWeek, codexAge, pwLabel, rwLabel, barW, C_CYAN, 113, 157, "Waiting for Codex");
    showPace(s.cxWeek, codexAge);
  } else {
    showLimit(s.five, usageAge, p5Label, r5Label, bar5, C_ORANGE, 45, 89, "Waiting for Claude Code");
    showLimit(s.week, usageAge, pwLabel, rwLabel, barW, C_CYAN, 113, 157, "Waiting for Claude Code");
    showPace(s.week, usageAge);
  }

  // Status dots and "checked" text
  lv_obj_set_style_bg_color(claudeDot, lv_color_hex(dotColour(s.claude.indicator, !claudeFresh)), 0);
  lv_obj_set_style_bg_color(gptDot, lv_color_hex(dotColour(s.chatgpt.indicator, !gptFresh)), 0);
  if (!s.claude.have && !s.chatgpt.have) {
    lv_label_set_text(syncLabel, "Not checked yet");
  } else {
    uint32_t last = s.claude.okMs;
    if (s.chatgpt.have && (!s.claude.have || (int32_t)(s.chatgpt.okMs - last) > 0)) last = s.chatgpt.okMs;
    long a = ageOf(last);
    if (a < 60) lv_label_set_text_fmt(syncLabel, "Checked %lds ago", a);
    else lv_label_set_text_fmt(syncLabel, "Checked %ldm ago", a / 60);
  }
  lv_obj_align(syncLabel, LV_ALIGN_TOP_RIGHT, -14, 212);
}

// ---------------------------------------------------------------------------
// Claude Code / Codex activity -> what the screen shows
// ---------------------------------------------------------------------------
// Priority: outage or no internet > Claude needs you > Codex working (Claude idle or waiting on it,
// or Claude busy too = "both") > Codex just finished > Claude checking Codex's work > Claude's own activity
static Disp computeDisp(const Live &s, uint32_t now, uint8_t &under) {
  under = CS_IDLE;
  if (mood == MOOD_OUTAGE || mood == MOOD_SLEEP) return D_NONE;
  if (s.inputSess[0] && now - s.inputMs < INPUT_EXPIRE_MS) return D_INPUT;
  uint8_t cs = (s.cMs && now - s.cMs < CLAUDE_EXPIRE_MS) ? s.cState : (uint8_t)CS_IDLE;
  if (cs == CS_DONE && now - s.cSince > 3000) cs = CS_IDLE;
  if (cs == CS_ERROR && now - s.cSince > 2000) cs = CS_THINK;
  if (cs == CS_INPUT) cs = CS_THINK;   // the request was answered elsewhere or expired
  if (s.cxActive && now - s.cxMs < CODEX_EXPIRE_MS) {
    if (cs == CS_IDLE || cs == CS_DELEGATE || cs == CS_DONE)
      return s.cxRole == CX_FIX ? D_CX_FIX : s.cxRole == CX_REVIEW ? D_CX_REVIEW : D_CX_WRITE;
    under = cs;
    return D_BOTH;
  }
  if (s.cxDoneMs && now - s.cxDoneMs < 2500) return D_CX_DONE;
  bool post = s.postCodex && now - s.postCodexMs < POSTCODEX_EXPIRE_MS;
  if (post && (cs == CS_THINK || cs == CS_READ || cs == CS_RUN)) return D_CHECK;
  switch (cs) {
    case CS_THINK: case CS_DELEGATE: return D_THINK;
    case CS_READ: return D_READ;
    case CS_WRITE: return D_WRITE;
    case CS_RUN: return D_RUN;
    case CS_ERROR: return D_ERROR;
    case CS_DONE: return D_DONE;
    default: return D_NONE;
  }
}

static Act actFor(Disp d, uint8_t under) {
  switch (d) {
    case D_THINK: return ACT_THINK;
    case D_READ: return ACT_READ;
    case D_WRITE: return ACT_WRITE;
    case D_RUN: return ACT_RUN;
    case D_INPUT: return ACT_INPUT;
    case D_ERROR: return ACT_ERROR;
    case D_DONE: case D_CX_DONE: return ACT_DONE;
    case D_CX_WRITE: case D_CX_FIX: case D_CX_REVIEW: return ACT_CODEX;
    case D_CHECK: return ACT_CHECK;
    case D_BOTH: return under == CS_WRITE ? ACT_WRITE : under == CS_RUN ? ACT_RUN : ACT_BOTH;
    default: return ACT_NONE;
  }
}

// Spectre, the Oracles and Sprout have no activity animations of their own: borrow a mood
static Mood moodFor(Disp d, uint8_t under) {
  if (d == D_ERROR) return MOOD_OUTAGE;
  if (d == D_WRITE || d == D_RUN || d == D_INPUT || (d == D_BOTH && (under == CS_WRITE || under == CS_RUN)))
    return MOOD_BUSY;
  return MOOD_CALM;
}

static const char *claudeCaption(uint8_t cs) {
  switch (cs) {
    case CS_THINK: return "Thinking";
    case CS_READ: return "Reading files";
    case CS_WRITE: return "Writing code";
    case CS_RUN: return "Running command";
    default: return "Working";
  }
}

static const char *dispCaption(Disp d, uint8_t under) {
  switch (d) {
    case D_THINK: return "Thinking";
    case D_READ: return "Reading files";
    case D_WRITE: return "Writing code";
    case D_RUN: return "Running command";
    case D_ERROR: return "Tool failed";
    case D_DONE: return "Done";
    case D_CX_WRITE: return "Codex writing";
    case D_CX_FIX: return "Codex fixing";
    case D_CX_REVIEW: return "Codex reviewing";
    case D_CHECK: return "Checking Codex";
    case D_BOTH: return claudeCaption(under);
    case D_CX_DONE: return "Codex done";
    default: return "";
  }
}

static uint32_t dispColour(Disp d) {
  switch (d) {
    case D_CX_WRITE: return 0x3FE0FF;
    case D_CX_FIX: return 0xFFB547;
    case D_CX_REVIEW: return 0xC9B8FF;
    case D_CHECK: return 0xFF8A96;
    case D_ERROR: return 0xFF8A8A;
    case D_DONE: case D_CX_DONE: return 0x6FD0A8;
    default: return C_INFO;
  }
}

// ---------------------------------------------------------------------------
// Helper drone: 13x14 cells at 2 px. Gunmetal hull, bronze trim, visor slit eye in Codex's colour.
// ---------------------------------------------------------------------------
static const char *DRONE[14] = {
  "......a......", ".....bab.....", "...kkhhhkk...", "..khhhhhhhk..", ".kMMrMMMrMMk.",
  "kMVVVVVVVVVMk", "kMVVVVVVVVVMk", ".kMMMMMMMMMk.", "F.kbbbbbbbk.F", "FF.kGGGGGk.FF",
  "....kgggk....", "......c......", "......c......", "......t......"};

static uint32_t mixRgb(uint32_t a, uint32_t b, float k) {   // k of a, (1-k) of b
  auto ch = [&](int sh) { return (uint32_t)lroundf(((a >> sh) & 255) * k + ((b >> sh) & 255) * (1 - k)); };
  return (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

static void droneCell(int cx, int cy, uint32_t rgb) {
  if (cx < 0 || cy < 0 || cx >= 13 || cy >= 14) return;
  lv_color_t c = lv_color_hex(rgb);
  for (int dy = 0; dy < 2; dy++)
    for (int dx = 0; dx < 2; dx++) {
      uint8_t *p = &droneBuf[((cy * 2 + dy) * DR_W + cx * 2 + dx) * LV_IMG_PX_SIZE_ALPHA_BYTE];
      p[0] = c.full & 0xFF; p[1] = c.full >> 8; p[2] = 0xFF;
    }
}

static void renderDrone(uint32_t role, uint32_t t, uint32_t eye, bool fast) {
  memset(droneBuf, 0, sizeof(droneBuf));
  const int finY = (t % 6 < 3) ? 0 : 1;
  const int sw = (int)lroundf(sinf(t * 0.3f));
  for (int r = 0; r < 14; r++)
    for (int c = 0; c < 13; c++) {
      char ch = DRONE[r][c];
      if (ch == '.') continue;
      uint32_t col = 0;
      int xx = c, yy = r;
      switch (ch) {
        case 'k': col = 0x14161A; break;
        case 'h': col = c >= 7 ? 0x7E858F : 0x9EA5AF; break;
        case 'M': col = (r == 4 && c < 4) ? 0x7A808A : 0x5C626C; break;
        case 'r': col = 0xC9CED6; break;
        case 'V': col = 0x0A0C0E; break;
        case 'b': col = 0x8A5A2E; break;
        case 'G': col = (c % 2) ? 0x3C4048 : 0x22252A; break;
        case 'F': col = 0x4A4F58; yy = r + finY; break;
        case 'g': col = (t % 3 == 0) ? 0xFFFFFF : role; break;
        case 'a': col = (r == 0) ? ((t % 8 < 4) ? role : 0x6E747E) : 0x6E747E; break;
        case 'c': col = 0x2A2226; xx = c + (r == 12 ? sw : 0); break;
        case 't': col = role; xx = c + sw; break;
      }
      droneCell(xx, yy, col);
    }
  // Visor eye sweeps side to side, leaving a fading trail
  const float sp = fast ? 0.5f : 0.22f;
  const int ex = 2 + (int)lroundf((sinf(t * sp) + 1) * 3.5f);
  const int dir = cosf(t * sp) >= 0 ? 1 : -1;
  for (int k = 2; k >= 1; k--) {
    uint32_t trail = mixRgb(eye, 0x0A0C0E, 0.45f / k);
    droneCell(ex - k * dir, 5, trail);
    droneCell(ex - k * dir, 6, trail);
  }
  droneCell(ex, 5, eye); droneCell(ex + 1, 5, eye);
  droneCell(ex, 6, eye); droneCell(ex + 1, 6, eye);
  uint8_t *g = &droneBuf[((5 * 2) * DR_W + ex * 2) * LV_IMG_PX_SIZE_ALPHA_BYTE];   // white glint
  lv_color_t w = lv_color_hex(0xFFFFFF);
  g[0] = w.full & 0xFF; g[1] = w.full >> 8;
}

static float droneX = 120, droneY = 38;   // top-left of the drone on screen
static bool droneShown = false, droneBehind = false;

static inline void vis(lv_obj_t *o, bool on) {
  if (on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void setLine(lv_obj_t *l, lv_point_t *pts, int x0, int y0, int x1, int y1, lv_opa_t opa) {
  pts[0] = {(lv_coord_t)x0, (lv_coord_t)y0};
  pts[1] = {(lv_coord_t)x1, (lv_coord_t)y1};
  lv_line_set_points(l, pts, 2);
  lv_obj_set_style_line_opa(l, opa, 0);
  vis(l, true);
}

// avX/avY: where the avatar image is this frame. f: frames since the display state changed.
static void updateOverlays(Disp d, uint32_t t, uint32_t f, int avX, int avY) {
  const float LX = avX + 61.5f, LY = avY + 42;       // the skull's lens
  const float ANTX = avX + 76, ANTY = avY;           // antenna tip
  const bool skull = avatar == AV_REVENANT || avatar == AV_GRAVE;
  const uint32_t role = d == D_CX_FIX ? 0xFFB547 : d == D_CX_REVIEW ? 0xC9B8FF : d == D_CX_DONE ? 0x9FFFD8 : 0x3FE0FF;
  const bool want = d == D_CX_WRITE || d == D_CX_FIX || d == D_CX_REVIEW || d == D_CHECK || d == D_BOTH ||
                    (d == D_CX_DONE && f < 12);

  // Drone target: hovers and wanders, always clear of the limits column (x >= 150)
  float tx = droneX, ty = droneY;
  bool behind = false, fast = false;
  uint32_t eye = role;
  switch (d) {
    case D_CX_WRITE:
      tx = 104 + sinf(t * 0.18f) * 5 + sinf(t * 0.07f) * 2;
      ty = 40 + cosf(t * 0.13f) * 4 + sinf(t * 0.05f) * 2;
      break;
    case D_CX_FIX:
      tx = 108 + sinf(t * 0.3f) * 1.5f + sinf(t * 0.9f);
      ty = 106 + sinf(t * 0.5f) * 2;
      fast = true;
      break;
    case D_CX_REVIEW: {
      float a = t * 0.08f;
      tx = 64 + cosf(a) * 46 + sinf(t * 0.3f) * 2;
      ty = 88 + sinf(a) * 14 + sinf(t * 0.21f) * 3;
      behind = sinf(a) < 0;
      break;
    }
    case D_CHECK:
      tx = 104 + sinf(t * 0.15f) * 4 + sinf(t * 0.06f) * 2;
      ty = 42 + cosf(t * 0.11f) * 3;
      fast = true;
      eye = (t % 4 < 2) ? 0xFF5C7A : 0x3FE0FF;
      break;
    case D_BOTH:
      tx = 4 + sinf(t * 0.15f) * 3;
      ty = 40 + cosf(t * 0.12f) * 3;
      break;
    case D_CX_DONE:
      tx = ANTX - 13;
      ty = ANTY - 12;
      break;
    default: break;
  }
  if (want && !droneShown) { droneX = 120; droneY = 38; }   // fly in from the top right
  droneX += (tx - droneX) * 0.35f;
  droneY += (ty - droneY) * 0.35f;
  droneShown = want;
  const int dX = (int)lroundf(droneX), dY = (int)lroundf(droneY);

  // Review: violet scan line sweeping across the avatar (under the drone)
  const bool rev = d == D_CX_REVIEW;
  if (rev) {
    int sx = avX + 4 + (int)fmodf(t * 2.5f, 92.0f);
    lv_obj_set_pos(revScan, sx, avY + 2);
    lv_obj_set_pos(revGlow, sx - 6, avY + 2);
  }
  vis(revScan, rev);
  vis(revGlow, rev);

  // Check: Claude's red scan locks onto the drone
  const bool chk = d == D_CHECK;
  if (chk) {
    setLine(chkLine[0], chkPts[0], LX + 4, LY, dX - 2, dY - 2, 90);
    setLine(chkLine[1], chkPts[1], LX + 4, LY, dX - 2, dY + DR_H + 2, 90);
    for (int k = 0; k < 4; k++) {
      int ty2 = dY + 4 + (int)fmodf(k * 7 + f * 1.5f, (float)(DR_H - 4));
      setLine(chkLine[2 + k], chkPts[2 + k], LX + 5, LY, dX, ty2, (lv_opa_t)(230 - k * 38));
    }
    int sy = dY + DR_H / 2 + (int)lroundf(sinf(t * 0.35f) * (DR_H / 2));
    lv_obj_set_pos(chkBar, dX - 3, sy);
    lv_obj_set_pos(chkBarGlow, dX - 3, sy - 4);
    lv_obj_set_pos(chkHalo, (int)LX - 8, (int)LY - 9);
    lv_obj_set_style_bg_opa(chkHalo, (t % 4 < 2) ? 150 : 90, 0);
    const int C[4][4] = {{dX - 4, dY - 4, 1, 1}, {dX + DR_W + 4, dY - 4, -1, 1},
                         {dX - 4, dY + DR_H + 4, 1, -1}, {dX + DR_W + 4, dY + DR_H + 4, -1, -1}};
    for (int i = 0; i < 4; i++) {
      brkPts[i][0] = {(lv_coord_t)C[i][0], (lv_coord_t)(C[i][1] + C[i][3] * 4)};
      brkPts[i][1] = {(lv_coord_t)C[i][0], (lv_coord_t)C[i][1]};
      brkPts[i][2] = {(lv_coord_t)(C[i][0] + C[i][2] * 4), (lv_coord_t)C[i][1]};
      lv_line_set_points(chkBracket[i], brkPts[i], 3);
      vis(chkBracket[i], true);
    }
  } else {
    for (lv_obj_t *l : chkLine) vis(l, false);
    for (lv_obj_t *l : chkBracket) vis(l, false);
  }
  vis(chkHalo, chk && skull);
  vis(chkBar, chk);
  vis(chkBarGlow, chk);

  // Writing: dots stream along the link from the lens to the drone
  const bool wr = d == D_CX_WRITE;
  for (int k = 0; k < 4; k++) {
    if (wr) {
      int i = (int)((t / 2) % 4) + k * 4;
      float fr = i / 16.0f;
      lv_obj_set_pos(beamDot[k], (int)(LX + (dX + 13 - LX) * fr) - 1, (int)(LY + (dY + 12 - LY) * fr) - 1);
    }
    vis(beamDot[k], wr);
  }

  // Fixing: jointed arm welds the avatar's cheek, with sparks
  const bool fx = d == D_CX_FIX;
  const int wx = avX + 67, wy = avY + 63;
  for (int k = 0; k < 7; k++) {
    if (fx) {
      float fr = k / 6.0f;
      lv_obj_set_pos(armDot[k], (int)(dX + 4 + (wx - dX - 4) * fr) - 1, (int)(dY + 18 + (wy - dY - 18) * fr) - 1);
    }
    vis(armDot[k], fx);
  }
  if (fx) {
    lv_obj_set_pos(armJoint, (dX + 4 + wx) / 2 - 1, (dY + 18 + wy) / 2 - 1);
    lv_obj_set_pos(weldHot, wx - 2, wy - 2);
    bgCol(weldHot, (t % 2) ? 0xFFFFFF : 0xFFE0A0);
    int gs = 12 + 2 * (int)(t % 3);
    lv_obj_set_size(weldGlow, gs, gs);
    lv_obj_set_pos(weldGlow, wx - gs / 2, wy - gs / 2);
  }
  vis(armJoint, fx);
  vis(weldHot, fx);
  vis(weldGlow, fx);
  for (int k = 0; k < 4; k++) {
    bool on = fx && (t + k) % 2 == 0;
    if (on) {
      float ang = t * 1.7f + k * 1.6f, r = 3 + ((t + k) % 5) * 2;
      lv_obj_set_pos(spark[k], wx + (int)(cosf(ang) * r), wy + (int)(fabsf(sinf(ang)) * r));
    }
    vis(spark[k], on);
  }

  // The drone itself (behind the avatar for the back half of the review orbit)
  if (want) {
    renderDrone(role, t, eye, fast);
    lv_obj_set_pos(droneObj, dX, dY);
    lv_obj_invalidate(droneObj);
    if (behind != droneBehind) {
      if (behind) {
        lv_obj_move_background(droneObj);
      } else {
        lv_obj_move_foreground(droneObj);
        lv_obj_move_foreground(chkBarGlow);
        lv_obj_move_foreground(chkBar);
        for (lv_obj_t *b : chkBracket) lv_obj_move_foreground(b);
      }
      droneBehind = behind;
    }
  }
  vis(droneObj, want);

  // Codex done: a ring pulses out of the antenna as the drone docks
  const bool ring = d == D_CX_DONE && f >= 12 && f < 26;
  if (ring) {
    int r = (f - 12) * 3 + 1;
    lv_obj_set_size(cxRing, r * 2, r * 2);
    lv_obj_set_pos(cxRing, (int)ANTX - r, (int)ANTY + 1 - r);
    lv_obj_set_style_border_opa(cxRing, (lv_opa_t)(255 - (f - 12) * 18), 0);
  }
  vis(cxRing, ring);
  vis(cxChip, d == D_BOTH);
}

// Glitching tag in the caption's place: 1 = "DC" (no internet), 2 = "INPUT" (Claude needs you)
static void updateTag(int kind, uint32_t t) {
  if (kind == 0) {
    lv_obj_add_flag(dcLabel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(dcGhost, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  static const char *shown = nullptr;
  if (kind != tagKindShown) {
    uint32_t m = kind == 2 ? 0xFFB547 : ((TH == &NAVY) ? 0x7FD3E0 : C_RING);
    uint32_t g = kind == 2 ? 0x3FE0FF : ((TH == &NAVY) ? 0xFF5C7A : 0x3FE0FF);
    textCol(dcLabel, m);
    lv_obj_set_style_border_color(dcLabel, lv_color_hex(m), 0);
    textCol(dcGhost, g);
    tagKindShown = kind;
    shown = nullptr;
  }
  // "DC" spells out "DISCONNECTED" for ~3 s every ~9 s; now and then it jitters, splits or blinks out
  const char *txt = kind == 2 ? "INPUT" : ((t / 28) % 3 == 2) ? "DISCONNECTED" : "DC";
  if (txt != shown) {
    lv_label_set_text(dcLabel, txt);
    lv_label_set_text(dcGhost, txt);
    shown = txt;
  }
  uint32_t h = t * 2654435761u;
  bool glitch = (h >> 27) < 4;            // about 1 frame in 8
  bool blank = ((h >> 20) % 37) == 0;     // rare blink-out
  int jit = glitch ? (int)((h >> 16) % 5) - 2 : 0;
  int split = glitch ? 3 : 1;
  const int CX = 78 - SCREEN_W / 2, Y = 173;  // where the caption sits, under the avatar
  lv_obj_align(dcLabel, LV_ALIGN_TOP_MID, CX + jit, Y);
  lv_obj_align(dcGhost, LV_ALIGN_TOP_MID, CX + jit - split, Y + (glitch ? 1 : 0));
  vis(dcLabel, !blank);
  vis(dcGhost, !blank);
}

// Footer names: tap one to show its limits. Selected = bright + blinking cursor; the other is
// dimmed with a faint ghost copy, and now and then it jitters, splits or scrambles a letter.
static void updateFooter(uint32_t t) {
  static const char *NAMES[2] = {"Claude", "ChatGPT"};
  static const int XS[2] = {28, 102};
  static int widths[2] = {0, 0};
  static char shown[2][8] = {"", ""};
  lv_obj_t *names[2] = {claudeName, gptName}, *ghosts[2] = {claudeGhost, gptGhost};
  if (!widths[0]) {
    lv_obj_update_layout(claudeName);
    lv_obj_update_layout(gptName);
    widths[0] = lv_obj_get_width(claudeName);
    widths[1] = lv_obj_get_width(gptName);
  }
  const int sel = showCodex ? 1 : 0;
  const uint32_t dim = (TH == &NAVY) ? 0x6A7090 : 0x8A6A74;
  for (int i = 0; i < 2; i++) {
    char txt[8];
    strlcpy(txt, NAMES[i], sizeof(txt));
    if (i == sel) {
      textCol(names[i], C_TEXT);
      lv_obj_set_style_text_opa(names[i], LV_OPA_COVER, 0);
      lv_obj_set_pos(names[i], XS[i], 212);
      vis(ghosts[i], false);
    } else {
      uint32_t h = (t + i * 7) * 2654435761u;
      bool glitch = (h >> 27) < 3;              // about 1 frame in 10
      bool scramble = ((h >> 20) % 23) == 0;    // a letter swaps for a frame
      bool blink = ((h >> 12) % 61) == 0;       // rare near blink-out
      if (scramble) {
        static const char SCR[] = "#/_\\=<>";
        size_t n = strlen(txt);
        txt[(h >> 8) % n] = SCR[(h >> 4) % (sizeof(SCR) - 1)];
      }
      int jit = glitch ? (int)((h >> 16) % 3) - 1 : 0, split = glitch ? 3 : 1;
      textCol(names[i], dim);
      lv_obj_set_style_text_opa(names[i], blink ? 77 : LV_OPA_COVER, 0);
      lv_obj_set_pos(names[i], XS[i] + jit, 212);
      lv_obj_set_pos(ghosts[i], XS[i] + jit - split, 212 + (glitch ? 1 : 0));
      lv_obj_set_style_text_opa(ghosts[i], blink ? 38 : glitch ? 153 : 90, 0);
      vis(ghosts[i], true);
    }
    if (strcmp(txt, shown[i])) {
      lv_label_set_text(names[i], txt);
      lv_label_set_text(ghosts[i], txt);
      strlcpy(shown[i], txt, sizeof(shown[i]));
    }
  }
  lv_obj_set_x(srcCursor, XS[sel] + widths[sel] + 3);
  vis(srcCursor, t % 8 < 5);
}

// Animation, about 9 frames per second
static void frameCb(lv_timer_t *) {
  frameNo++;
  const uint32_t t = frameNo, now = millis();

  Live s;
  xSemaphoreTake(liveMutex, portMAX_DELAY);
  s = live;
  xSemaphoreGive(liveMutex);

  uint8_t under = CS_IDLE;
  const Disp d = computeDisp(s, now, under);
  static Disp lastD = D_NONE;
  static uint32_t dFrame = 0;
  if (d != lastD) { lastD = d; dFrame = 0; } else dFrame++;

  // Avatar: skulls get the full reaction, the others a borrowed mood
  AvatarFx fx = {actFor(d, under), dFrame, 0, 0};
  if (fx.act == ACT_CODEX) {   // eye follows the drone
    float ax = droneX + 13 - (30 + 61.5f), ay = droneY + 12 - (58 + 42);
    float m = sqrtf(ax * ax + ay * ay);
    if (m > 0) { fx.lookX = (int)lroundf(ax / m); fx.lookY = (int)lroundf(ay / m * 0.7f); }
  }
  animMood = d == D_NONE ? mood : moodFor(d, under);
  int offY = 0, offX = 0;
  renderAvatarImage(t, offY, offX, &fx);
  const int avX = 30 + offX, avY = (avatarHasBeam(avatar) ? 60 : 58) + offY;
  lv_obj_set_pos(avatarObj, avX, avY);
  lv_obj_invalidate(avatarObj);

  if (avatarHasBeam(avatar)) {
    lv_opa_t o = animMood == MOOD_SLEEP ? 60 : 130;  // about 25% / 50%
    for (lv_obj_t *b : beam) lv_obj_set_style_bg_opa(b, o, 0);
  }

  updateOverlays(d, t, dFrame, avX, avY);
  updateFooter(t);

  // Caption, or a tag in its place: "DC" with no internet, "INPUT" when Claude needs you
  const int tag = d == D_INPUT ? 2 : (d == D_NONE && mood == MOOD_SLEEP) ? 1 : 0;
  vis(captionLabel, tag == 0);
  updateTag(tag, t);
  if (tag == 0) {
    static uint32_t capCol = 0xFFFFFFFF;
    const uint32_t col = d == D_NONE ? C_INFO : dispColour(d);
    if (col != capCol) { textCol(captionLabel, col); capCol = col; }
    const char *txt = d == D_NONE ? caption : dispCaption(d, under);
    const bool dots = d == D_NONE ? mood != MOOD_OUTAGE : !(d == D_DONE || d == D_ERROR || d == D_CX_DONE);
    static char cap[48];
    if (dots) snprintf(cap, sizeof(cap), "%s%.*s", txt, (int)(1 + (t / 7) % 3), "...");
    else snprintf(cap, sizeof(cap), "%s", txt);
    lv_label_set_text(captionLabel, cap);
  }
}

// ---------------------------------------------------------------------------
// Status checks (own task on core 0)
// ---------------------------------------------------------------------------
static bool fetchIndicator(const char *url, char *out, size_t n) {
  WiFiClientSecure client;
  client.setCACertBundle(rootca_crt_bundle_start);  // verify against Mozilla roots
  HTTPClient http;
  http.setTimeout(10000);
  http.setUserAgent("sprout-desk-pet/0.3");
  if (!http.begin(client, url)) return false;
  int code = http.GET();
  if (code != 200) {
    Serial.printf("Status check %s failed: %d\n", url, code);
    http.end();
    return false;
  }
  String body = http.getString();
  http.end();

  JsonDocument filter;
  filter["status"]["indicator"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, body, DeserializationOption::Filter(filter))) return false;
  strlcpy(out, doc["status"]["indicator"] | "unknown", n);
  return true;
}

static void checkService(const char *url, Service Live::*field) {
  char ind[12];
  if (!fetchIndicator(url, ind, sizeof(ind))) return;
  xSemaphoreTake(liveMutex, portMAX_DELAY);
  Service &svc = live.*field;
  strlcpy(svc.indicator, ind, sizeof(svc.indicator));
  svc.have = true;
  svc.okMs = millis();
  xSemaphoreGive(liveMutex);
}

static void statusTask(void *) {
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }
    checkService(URL_CLAUDE, &Live::claude);
    checkService(URL_CHATGPT, &Live::chatgpt);
    Serial.printf("Status: claude=%s chatgpt=%s  free heap %u, min %u\n", live.claude.indicator,
                  live.chatgpt.indicator, ESP.getFreeHeap(), ESP.getMinFreeHeap());
    vTaskDelay(pdMS_TO_TICKS(STATUS_EVERY_MS));
  }
}

// ---------------------------------------------------------------------------
// HTTP API (optional usage feed for part 3)
// ---------------------------------------------------------------------------
// POST /update  (header X-Sprout-Token: <token>)
// {"five_hour":{"pct":67,"resets_in":5700},"weekly":{"pct":42,"resets_in":273600}}
static void readLimit(JsonVariantConst v, Limit &l) {
  if (v.isNull()) { l.have = false; return; }
  l.have = true;
  l.pct = constrain(v["pct"] | 0, 0, 100);
  l.resetsIn = v["resets_in"] | 0L;
}

static void handleUpdate() {
  if (server.header("X-Sprout-Token") != SPROUT_TOKEN) {
    server.send(401, "application/json", "{\"ok\":false,\"error\":\"bad token\"}");
    return;
  }
  const String &body = server.arg("plain");
  if (body.length() == 0 || body.length() > 1024) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad body\"}");
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, body)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
    return;
  }
  xSemaphoreTake(liveMutex, portMAX_DELAY);
  JsonVariantConst cx = doc["codex"];
  if (!cx.isNull()) {   // from the Codex watcher: {"codex":{"five_hour":{...},"weekly":{...}}}
    readLimit(cx["five_hour"], live.cxFive);
    readLimit(cx["weekly"], live.cxWeek);
    live.haveCodex = live.cxFive.have || live.cxWeek.have;
    live.codexMs = millis();
  } else {              // from Claude Code's status line
    readLimit(doc["five_hour"], live.five);
    readLimit(doc["weekly"], live.week);
    live.haveUsage = live.five.have || live.week.have;
    live.usageMs = millis();
  }
  xSemaphoreGive(liveMutex);
  server.send(200, "application/json", "{\"ok\":true}");
  if (!cx.isNull())
    Serial.printf("Codex usage: 5h=%d%% wk=%d%%\n", live.cxFive.have ? live.cxFive.pct : -1,
                  live.cxWeek.have ? live.cxWeek.pct : -1);
  else
    Serial.printf("Usage update: 5h=%d%% wk=%d%%\n", live.five.have ? live.five.pct : -1,
                  live.week.have ? live.week.pct : -1);
}

// POST /activity  (header X-Sprout-Token)
// From the Claude Code hooks: {"src":"claude","state":"think|read|write|run|input|error|done|idle|delegate","session":"..."}
// From the hook / Codex watcher: {"src":"codex","state":"start","role":"write|fix|review"} or {"src":"codex","state":"done"}
static uint8_t claudeStateFrom(const char *st) {
  static const char *N[] = {"idle", "think", "read", "write", "run", "input", "error", "done", "delegate"};
  for (uint8_t i = 0; i < sizeof(N) / sizeof(N[0]); i++)
    if (!strcmp(st, N[i])) return i;
  return CS_THINK;
}

static void handleActivity() {
  if (server.header("X-Sprout-Token") != SPROUT_TOKEN) {
    server.send(401, "application/json", "{\"ok\":false,\"error\":\"bad token\"}");
    return;
  }
  const String &body = server.arg("plain");
  JsonDocument doc;
  if (body.length() == 0 || body.length() > 512 || deserializeJson(doc, body)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad body\"}");
    return;
  }
  const char *src = doc["src"] | "claude";
  const char *st = doc["state"] | "";
  const char *sess = doc["session"] | "";
  const uint32_t now = millis();
  xSemaphoreTake(liveMutex, portMAX_DELAY);
  if (!strcmp(src, "codex")) {
    if (!strcmp(st, "start")) {
      const char *role = doc["role"] | "write";
      live.cxRole = !strcmp(role, "fix") ? CX_FIX : !strcmp(role, "review") ? CX_REVIEW : CX_WRITE;
      live.cxActive = true;
      live.cxMs = now;
      live.postCodex = false;
    } else if (!strcmp(st, "done") && live.cxActive) {
      live.cxActive = false;
      live.cxDoneMs = now;
      live.postCodex = true;
      live.postCodexMs = now;
    }
  } else {
    uint8_t cs = claudeStateFrom(st);
    if (cs == CS_INPUT) {
      strlcpy(live.inputSess, sess, sizeof(live.inputSess));
      if (!live.inputSess[0]) strlcpy(live.inputSess, "?", sizeof(live.inputSess));
      live.inputMs = now;
    } else if (live.inputSess[0] && (!strcmp(live.inputSess, sess) || !strcmp(live.inputSess, "?"))) {
      live.inputSess[0] = 0;   // the session that was waiting has moved on
    }
    if (cs != live.cState || cs == CS_DONE || cs == CS_ERROR) live.cSince = now;
    live.cState = cs;
    live.cMs = now;
    if (cs == CS_DONE || cs == CS_IDLE) live.postCodex = false;
  }
  xSemaphoreGive(liveMutex);
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handleRoot() {
  char out[200];
  snprintf(out, sizeof(out),
           "{\"name\":\"sprout\",\"heap\":%u,\"min_heap\":%u,\"claude\":\"%s\",\"chatgpt\":\"%s\"}",
           ESP.getFreeHeap(), ESP.getMinFreeHeap(), live.claude.indicator, live.chatgpt.indicator);
  server.send(200, "application/json", out);
}

// ---------------------------------------------------------------------------
// LVGL glue
// ---------------------------------------------------------------------------
static void flushCb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *colors) {
  uint32_t w = area->x2 - area->x1 + 1;
  uint32_t h = area->y2 - area->y1 + 1;
  tft.startWrite();
  tft.setAddrWindow(area->x1, area->y1, w, h);
  tft.pushColors((uint16_t *)&colors->full, w * h, true);
  tft.endWrite();
  lv_disp_flush_ready(drv);
}

// Taps: footer names switch the limits shown; anywhere else switches avatar
static void touchCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  static bool wasPressed = false;
  static uint32_t lastTap = 0;
  bool pressed = touch.Pressed();
  if (pressed) {
    data->state = LV_INDEV_STATE_PR;
    data->point.x = touch.X();
    data->point.y = touch.Y();
    if (!wasPressed && millis() - lastTap > 400) {
      lastTap = millis();
      const int x = data->point.x, y = data->point.y;
      if (y >= 205) {
        // Footer: tap "Claude" or "ChatGPT" to choose whose limits the right-hand column shows
        if (x < 175) {
          showCodex = x >= 84;
          setSourceLabels();
          refreshCb(nullptr);
          Serial.printf("Limits: %s\n", showCodex ? "Codex" : "Claude");
        }
      } else {
        // Anywhere else: next avatar, remembered across restarts
        avatar = (AvatarId)((avatar + 1) % AV_COUNT);
        prefs.putUChar("avatar", (uint8_t)avatar);
        applyAvatar();
        refreshCb(nullptr);
        Serial.printf("Avatar: %s\n", avatarName(avatar));
      }
    }
  } else {
    data->state = LV_INDEV_STATE_REL;
  }
  wasPressed = pressed;
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("Spectre booting...");

  tft.init();
  tft.setRotation(1);
  tft.fillScreen(TFT_BLACK);
  touch.setCal(527, 3552, 683, 3464, SCREEN_W, SCREEN_H, 1);
  touch.setRotation(1);

  buf1 = (lv_color_t *)heap_caps_malloc(SCREEN_W * BUF_LINES * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  avImgBuf = (uint8_t *)malloc(AV_IMG_BYTES);
  if (!buf1 || !avImgBuf) {
    Serial.println("Out of memory allocating display buffers");
    for (;;) delay(1000);
  }

  lv_init();
  lv_disp_draw_buf_init(&drawBuf, buf1, NULL, SCREEN_W * BUF_LINES);
  static lv_disp_drv_t dispDrv;
  lv_disp_drv_init(&dispDrv);
  dispDrv.hor_res = SCREEN_W;
  dispDrv.ver_res = SCREEN_H;
  dispDrv.flush_cb = flushCb;
  dispDrv.draw_buf = &drawBuf;
  lv_disp_drv_register(&dispDrv);

  static lv_indev_drv_t indevDrv;
  lv_indev_drv_init(&indevDrv);
  indevDrv.type = LV_INDEV_TYPE_POINTER;
  indevDrv.read_cb = touchCb;
  lv_indev_drv_register(&indevDrv);

  prefs.begin("sprout", false);
  uint8_t saved = prefs.getUChar("avatar", AV_REVENANT);
  avatar = saved < AV_COUNT ? (AvatarId)saved : AV_REVENANT;

  liveMutex = xSemaphoreCreateMutex();
  buildUi();
  frameCb(nullptr);
  refreshCb(nullptr);
  lv_timer_create(frameCb, 110, NULL);
  lv_timer_create(refreshCb, 1000, NULL);

  WiFi.mode(WIFI_STA);
  WiFi.setHostname("sprout");
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  static const char *headers[] = {"X-Sprout-Token"};
  server.collectHeaders(headers, 1);
  server.on("/", HTTP_GET, handleRoot);
  server.on("/update", HTTP_POST, handleUpdate);
  server.on("/activity", HTTP_POST, handleActivity);
  server.begin();

  // TLS needs a deeper stack than most tasks; 10 KB is comfortable
  xTaskCreatePinnedToCore(statusTask, "status", 10240, NULL, 1, NULL, 0);

  Serial.printf("Ready. Free heap: %u bytes\n", ESP.getFreeHeap());
}

void loop() {
  static bool wasConnected = false;
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected && !wasConnected) {
    static bool ntpStarted = false;
    if (!ntpStarted) {
      configTzTime(SPROUT_TZ, SPROUT_NTP, "time.google.com");
      ntpStarted = true;
    }
    Serial.printf("Wi-Fi connected: %s  Free heap: %u bytes\n",
                  WiFi.localIP().toString().c_str(), ESP.getFreeHeap());
  }
  wasConnected = connected;

  server.handleClient();
  lv_timer_handler();
  delay(5);
}
