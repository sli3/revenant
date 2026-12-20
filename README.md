# Revenant: an ESP32 desk pet for Claude Code

A pixel-art skull drone on a 2.4" ESP32 touch screen. It shows your Claude usage limits and service status, reacts live while Claude Code works, and follows jobs that Claude hands to Codex.

![Revenant's main screen, showing Claude limits and a weekly pace reading](docs/images/01-watching.png)

![Revenant reacting during a Claude Code session](docs/images/revenant-claude-session.gif)

Write-up: https://blog.decodedphilosophy.io/blog/revenant/

> Personal project. Not affiliated with, or endorsed by, Anthropic or OpenAI.

## What it shows

- **Claude limits:** 5-hour and weekly usage as segmented bars, with reset countdowns.
- **Weekly pace:** whether your average rate since the week started will last until the reset ("Pace: OK all week", "Pace: out Thu 3pm").
- **Service status:** a dot each for Claude and ChatGPT, from their public status pages (green, amber, red, or grey if not checked in 5 minutes).
- **Moods:** "Watching" when calm, "Running hot" when a limit is at 80% or more, an outage state, and a glitching "DC / DISCONNECTED" tag when the board can't reach the internet.
- **Claude Code activity:** thinking, reading files, writing code, running a command, waiting for your input (amber INPUT tag), tool failed, done.
- **Codex hand-offs:** a helper drone appears while Codex writes, fixes or reviews, docks when it finishes, and the skull's red scan locks onto it while Claude checks the work.
- **Codex limits:** tap **ChatGPT** in the footer to see your Codex 5-hour and weekly limits. Tap **Claude** to switch back.

It starts on Revenant. Tap anywhere above the footer to cycle through six avatars. Revenant and its darker twin Grave have the full set of reactions; the others borrow a mood. The choice is remembered across restarts.

## How it works

![Claude Code's status line and hooks send limits and activity to the board; a Codex watcher sends Codex limits; the board checks public status pages](docs/images/how-it-works.png)

| Data | Where it comes from |
| --- | --- |
| Claude usage limits | Claude Code's documented [status line](https://code.claude.com/docs/en/statusline): `tools/sprout_statusline.py` receives the limits and forwards them to the board |
| Claude Code activity | Claude Code's documented [hooks](https://code.claude.com/docs/en/hooks): `tools/sprout_hook.py` maps each event to a reaction |
| Codex done and Codex limits | `tools/sprout_codex_watch.py`, started when Claude runs `codex exec`. It watches the process list and reads the limits Codex already writes to its own session files in `~/.codex/sessions/` |
| Service status | The board fetches `status.claude.com` and `status.openai.com` itself, every minute, over HTTPS |

No OAuth tokens, scraping or unofficial APIs. The scripts never contact Anthropic or OpenAI and never use your login.

The hooks are registered as `async`, always exit 0 and print nothing, so Claude Code doesn't wait for them and they never allow or block anything.

> The firmware and scripts use the project's original name, Sprout (`X-Sprout-Token`, `~/.config/sprout/`). Revenant is the skull avatar it grew into.

## What you need

- A **Freenove FNK0114A** board (ESP32-WROOM-32E, 2.4" 240×320 ST7789 screen, resistive touch)
- A **data-capable** USB cable (some cables only carry power)
- A **2.4 GHz** Wi-Fi network (the ESP32 can't join 5 GHz)
- [PlatformIO](https://platformio.org/install) (the CLI or the VS Code extension)
- Python 3 on the computer that runs Claude Code (standard library only)
- [Claude Code](https://code.claude.com/docs/en/overview), for the limits and live reactions. Usage limits appear for claude.ai Pro, Max and Ultra plans, after the first response in a session.
- Optional: the Codex CLI, for Codex limits and hand-off animations

The computer-side scripts are written for Linux, macOS and WSL. The Codex watcher reads `/proc` or `ps`, so it won't run on native Windows Python.

## 1. Configure the firmware

```sh
git clone https://github.com/sli3/revenant
cd revenant
cp include/secrets.example.h include/secrets.h
python3 -c 'import secrets; print(secrets.token_hex(16))'
```

Edit `include/secrets.h` and fill in your Wi-Fi name and password, and paste the random value as `SPROUT_TOKEN`. `secrets.h` is in `.gitignore`, so it is never committed.

The pace line needs the right time zone. The default is Adelaide. To change it, add a POSIX time zone string to `secrets.h`, for example:

```c
#define SPROUT_TZ "AEST-10AEDT,M10.1.0,M4.1.0/3"   // Sydney
#define SPROUT_NTP "pool.ntp.org"                   // or your router
```

## 2. Build and flash

Plug the board in, then:

```sh
pio run -t upload
pio device monitor
```

PlatformIO finds the serial port itself. If it picks the wrong one, uncomment and set `upload_port` and `monitor_port` in `platformio.ini`.

When it boots, the board joins Wi-Fi and shows its IP address in the top-right corner. Note it down. A DHCP reservation in your router keeps it from changing.

Check it from your computer:

```sh
curl http://BOARD-IP/
```

This returns free memory and the last status results.

## 3. Send usage limits from Claude Code

Create the config the scripts share, using the board's IP and the same token as `secrets.h`:

```sh
mkdir -p ~/.config/sprout
echo '{"board": "http://BOARD-IP", "token": "SAME-TOKEN-AS-secrets.h"}' > ~/.config/sprout/config.json
chmod 600 ~/.config/sprout/config.json
```

Add the status line to `~/.claude/settings.json`, with the path to your clone:

```json
"statusLine": {
  "type": "command",
  "command": "python3 /path/to/revenant/tools/sprout_statusline.py"
}
```

Already have a status line? Wrap it instead, and its output stays unchanged:

```json
"command": "python3 /path/to/revenant/tools/sprout_statusline.py --wrap ~/.claude/statusline.sh"
```

The bars show `--` until Claude Code has sent data at least once. The board keeps the last values until each limit resets, and shows how old they are after 5 minutes.

## 4. Add the live reactions (hooks)

```sh
cd tools
python3 install_hooks.py            # shows what it will add
python3 install_hooks.py --apply    # adds the hooks to ~/.claude/settings.json (a backup is kept)
```

The hooks go in your user settings, so they cover every project. The installer only adds its own entries and never changes existing ones. Restart Claude Code sessions to pick them up. `--remove` takes them out again.

## 5. Optional: Codex

Nothing else to install. When Claude runs `codex exec`, the hook starts the watcher, and the drone appears. The role comes from the command's form:

| Command | Drone |
| --- | --- |
| `codex exec ...` | writing |
| `codex exec resume <id> ...` | fixing |
| `codex exec -m <model> ...` | reviewing |

When the last Codex job exits, the board shows "Codex done" and receives your latest Codex limits. To check or push them by hand:

```sh
python3 tools/sprout_codex_watch.py --show     # print what it would send
python3 tools/sprout_codex_watch.py --limits   # send it now
```

## Security notes

- The board verifies HTTPS certificates for the status pages against Mozilla's root CA list (`data/cert/x509_crt_bundle.bin`, generated with ESP-IDF's `gen_crt_bundle.py`).
- Updates to the board (`POST /update`, `POST /activity`) are only accepted with the shared secret in the `X-Sprout-Token` header.
- That traffic is plain HTTP on your local network, so the secret is readable by anyone on the same network. Keep the board on a network you trust, and use a random secret that you don't use anywhere else.
- The board only receives usage percentages, reset times and activity states. It never sees prompts, code or credentials. The hook also sends a session ID, so it can tell which session is waiting for you.

## Troubleshooting

| Problem | Try |
| --- | --- |
| Upload fails or no port found | Use a data cable, check the port with `pio device list`, then set `upload_port` |
| Stuck on "Joining Wi-Fi" | Check the name and password in `secrets.h`, and that the network is 2.4 GHz |
| "DC" tag shown | The board can't reach the status pages: check its internet access |
| Bars stay at `--` | Check `~/.config/sprout/config.json` (IP and token), then use Claude Code once |
| `curl` to the board returns 401 | The token in `config.json` doesn't match `SPROUT_TOKEN` |
| No reactions | Run `install_hooks.py --apply` again and restart Claude Code |
| Pace shows "out in 1d 4h" instead of a day | NTP is blocked: set `SPROUT_NTP` to your router |

## Files

- `platformio.ini`: board, libraries, display pins, CA bundle
- `include/lv_conf.h`: LVGL settings
- `include/secrets.example.h`: template for your Wi-Fi details and token
- `src/main.cpp`: screen layout, themes, moods, status checks and HTTP API
- `src/avatars.cpp`, `src/avatars.h`: the avatars and their reactions (plain C++, no ESP32 code)
- `data/cert/x509_crt_bundle.bin`: root certificates for HTTPS
- `tools/sprout_statusline.py`: Claude Code status line that sends usage to the board
- `tools/sprout_hook.py`: Claude Code hook that sends activity to the board
- `tools/sprout_codex_watch.py`: Codex watcher (done events and Codex limits)
- `tools/install_hooks.py`: adds or removes the hooks in `~/.claude/settings.json`

## Credits

Designed and built with Claude, which wrote the firmware and scripts. I steered the design, flashed it and tested it on the real board.

Libraries: [LVGL](https://lvgl.io/), [TFT_eSPI](https://github.com/Bodmer/TFT_eSPI), [TFT_Touch](https://github.com/Bodmer/TFT_Touch) and [ArduinoJson](https://arduinojson.org/). Display and touch pins come from Freenove's FNK0114A examples.

## Licence

MIT. See [LICENSE](LICENSE).
