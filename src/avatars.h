// Avatars: crimson holograms (Spectre, Oracle, Oracle Prime) and skull drones (Revenant, Grave).
// Pure C++ with no ESP32 or LVGL dependencies, so it can be tested on a PC.
#pragma once
#include <stdint.h>

enum Mood { MOOD_CALM = 0, MOOD_BUSY, MOOD_OUTAGE, MOOD_SLEEP, MOOD_COUNT };
// AV_SPROUT is drawn by main.cpp (the original LVGL pixel pet); renderAvatar() leaves it blank
// New avatars go on the end so the saved choice (stored as a number) stays valid
enum AvatarId { AV_SPECTRE = 0, AV_ORACLE, AV_PRIME, AV_SPROUT, AV_REVENANT, AV_GRAVE, AV_COUNT };

static const int AV_SIZE = 32;  // sprites are 32x32, shown at 3x (96x96)

const char *avatarName(AvatarId id);   // "SPECTRE", "ORACLE", "ORACLE PRIME", "SPROUT", "REVENANT", "GRAVE"
bool avatarHasBeam(AvatarId id);       // Spectre stands on a projector beam

// What Claude Code / Codex is doing right now (from the activity hooks).
// The skull drones react to each one; the other avatars get a mood instead (see main.cpp).
enum Act {
  ACT_NONE = 0,   // nothing happening: the mood decides
  ACT_THINK,      // Claude is thinking
  ACT_READ,       // reading or searching
  ACT_WRITE,      // editing files
  ACT_RUN,        // running a command
  ACT_INPUT,      // waiting for you (permission or question)
  ACT_ERROR,      // a tool call just failed
  ACT_DONE,       // finished (Claude, or Codex handing back)
  ACT_CODEX,      // Claude is waiting while Codex works (eye follows the drone)
  ACT_CHECK,      // Claude checking what Codex did
  ACT_BOTH,       // Claude busy while Codex works in the background
  ACT_COUNT
};
struct AvatarFx {
  Act act;
  uint32_t actFrame;   // frames since the activity started (for one-off animations)
  int lookX, lookY;    // ACT_CODEX: where the eye looks (-1..1)
};

// Draws one animation frame into rgba (32*32*4 bytes, alpha is 0 or 255).
// Returns a vertical offset in screen pixels to apply to the image (bobbing);
// offsetX, if given, gets a sideways offset (shaking).
int renderAvatar(AvatarId id, Mood mood, uint32_t frame, uint8_t *rgba,
                 const AvatarFx *fx = nullptr, int *offsetX = nullptr);
