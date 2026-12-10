# osstempo — project notes

A TempoStik-style golf tempo trainer: ESP32 (classic WROOM-32, CP2102) drives a
144-LED/m WS2812B strip; a white "comet" animates a putt or full-swing stroke,
controlled over BLE. See `README.md` for the full hardware/firmware/physics spec.

## Layout
- `tempo_trainer/tempo_trainer.ino` — the firmware (Arduino C++, FastLED + ESP32 BLE + Preferences).
- `web/index.html` — Web Bluetooth control page (single self-contained file).
- **iOS app lives in the separate [osstempo-ios repo](https://github.com/OSSGolf/osstempo-ios)** — kept in its own checkout, separate from this repo. Native SwiftUI + CoreBluetooth controller, dev-only (no App Store). **Implemented** (Swift 6, 4-layer: Domain/BLE/App/UI, pure reducer + `@Observable` shell); talks to the same BLE GATT. See its `DESIGN.md` + `README.md`. Build/test via **`Tools/test.sh`** in that repo — a plain `xcodebuild test` leaks ~20-50 MB of simulator data per run and the wrapper caps it. It uses the **iPhone 17** simulator (iPhone 16 isn't installed for iOS 26.5) with `-parallel-testing-enabled NO`. `Tools/test.sh` runs the unit tests (~20 s), `Tools/test.sh ui` the three UI journeys, `Tools/test.sh all` both (before commits and TestFlight uploads); `REPEAT=50` is the flake check. Its `TESTING.md` sets the rules: behaviour in unit tests over FakeTransport + ManualScheduler, UI journeys for wiring only, no real time, condition waits via `TestSync`, no retries.

## Firmware build (verified)
`arduino-cli` is installed. Build and flash through **`tools/flash.sh`**, not bare `arduino-cli`.
Compile-check after any firmware edit:

```
sh tools/flash.sh --compile-only            # default build: generic ESP32 (BOARD_DIY_ESP32)
sh tools/flash.sh --compile-only --dig2go   # the Dig2go build must keep compiling too
sh tools/flash.sh                           # compile + flash the one ESP32 plugged in
sh tools/flash.sh --loop                    # flash a batch, swapping boards between prompts
```

- **Why the wrapper:** arduino-cli's bundled `ctags` is Intel-only and this Mac has no Rosetta, so a
  bare `arduino-cli compile` dies with `ctags: bad CPU type in executable`. The script builds a
  native ctags once into `~/.cache/osstempo/` and passes it as `tools.ctags.cmd.path`.
- **Default board is the generic ESP32** (GPIO5 data). The Dig2go (GPIO16 + GPIO12 relay) needs
  `--dig2go`; the wrong build boots and advertises but leaves the strip dark.
- Board: **ESP32 Dev Module**, Partition: **Huge APP (3MB No OTA)** — BLE+FastLED overflow the default partition.
- ESP32 core 3.3.10 (v3.x) + FastLED already installed.
- Arduino auto-generates prototypes at the top of the .ino, so **types used in function
  signatures (`EaseFn`, `RefDot`) must be declared near the top**, before the first function.

## BLE reference
- Device name `PuttTempo`; service `6e400001-b5a3-f393-e0a9-e50e24dcca9e`.
- **21 tunable characteristics, tails `0002`–`0011` plus `0014`–`0018`** (see README GATT table); `0012`/`0013` are the multi-stick status/command channels, not tunables. Scan by **service UUID** (most reliable on iOS); the name is in the scan response. `control` (`0006`) supports NOTIFY.
- Per-mode params apply to the active mode; writing `mode` (`000a`) refreshes the per-mode characteristic values.
- `000e railsLit` (global) keeps the impact/aim dots lit; `get-ready ms` is a countdown of `round(ms/1000)` smooth impact pulses; the comet is bounded by the impact/aim markers per segment.
- `0014 flip` (global, device-local, persisted) mirrors the finished frame end-for-end; it is the only characteristic the iOS app treats as **optional**, so older firmware still connects.
- `0015 tail` (global, persisted, carried in the sync beacon) is the comet's fading tail length in LEDs, 0–20; 0 = no tail. `BEACON_VERSION` is bumped whenever the beacon layout changes (now 5), so sticks on different firmware refuse to pair.
- `0018 start` (global, persisted, kinematic so staged + beacon-carried, optional for clients): 0 = standard countdown, 1 = "Rolling start". The comet approaches from the target side during the last `leadInMs()` of get-ready at a constant speed and rolls through the ball with no pause (`inLeadIn` in `positionAt`/`strokeDirAt`/`renderFrameAt`), with the green dot repainted on top. In this mode the backswing's first leg uses `rollEase` (`s + s² − s³`: starts at the approach speed, rests at the leg's end) instead of starting from rest, and the approach lasts exactly that leg's time (a 700 ms putt backswing has a 700 ms approach from `−reach`); the top, downswing and `cycleDuration` never change.
- **Off/on:** `0006 control` = 4 is off (strip dark, CPU at 80 MHz via `setLowPower()`, BLE still up; Dig2go also opens the strip relay). `0017` is the auto-off timer in minutes (uint16, 0 cancels, runtime only, optional for clients like `0014`); it lives on the stick and sets control to 4 when it expires. Followers go dark through the beacon's `control` byte, so the beacon layout is unchanged.
- `0016 through` (global, persisted, kinematic so staged + beacon-carried): 0 = pendulum through-swing (default: the downswing's last leg mirrored through the ball, so it takes exactly that leg's time and rests at the finish), 1 = constant speed (holds impact speed, finishes sooner), 2 = long finish (pendulum stretched 1.5×, capped to the strip; `longFinishK`, putt only, full mode plays it as 0). All are identical up to impact. The **putt up to impact is Grober's resonant-pendulum curve** (`puttBackEase`/`puttDownEase`, arXiv:0903.1762; impact speed 1.61× the downswing average). `000d followMs` is only the through-swing on/off; its duration is derived (`followDurMs`).
- **Firmware version over BLE:** standard Device Information Service `0x180A` — Firmware Revision `0x2A26` = `<git sha>[-dirty] <compile date time>`, Model Number `0x2A24` = `generic-esp32`/`dig2go`. `tools/flash.sh` writes the sha into the untracked `tempo_trainer/build_version.h`. No `0x180A` service = a build from before version reporting.
- `000f`-`0011` are the **full-swing purple aiming dot** (per-mode): enabled, absolute LED position (skips other dots), and appear-moment (0 address / 1 top / 2 downswing / 3 impact); stays lit until the next rep, independent of `railsLit`.

## PCB (`pcb/`)
- Build with **`sh pcb/build.sh`** only. It runs validate twice, reseeds `pcb/routed/`, writes the
  JLC order files, and **stops the Podman VM on exit** (idle it holds 2 cores + 4 GB). Never leave
  the VM running after a build. The board builds with the `osstempo-patches-v2` toolkit branch
  (upstream main + our patches) checked out beside this repo (`../kicad-agent-toolkit`), which is what
  `pcb/env.sh` points at by default. The older `osstempo-patches` branch that built the ordered
  v1.2 is deleted; a rebuild differs from the ordered gerbers only in Edge_Cuts corner segments.
- Silkscreen artwork: `pcb/examples/osstempo_led_carrier/artwork/silk_back_v1_2.json` ->
  `pcb/tools/make_logo_footprint.py --spec ... --board <built .kicad_pcb>`; the generator refuses
  missing fonts and reads pad/via/hole keepouts from the board. Trust the 2D plot, not the 3D
  render, for silkscreen checks.

## Gotchas (cost real debugging time)
- **`createService()` GATT handles:** default 15 silently truncates the table after ~7 chars, and the Arduino BLE wrapper doesn't check the error. Count exactly: 1 + chars×2 + 1 per CCCD — today `1 + 23×2 + 2 = 49` against the 52 reserved. Symptom of getting it wrong: client sees only the first 6-7 chars → "incompatible device".
- **`FastLED.show()` appears exactly once**, inside `showFrame()` — that's what makes the 180 flip (`0014`) total, since the mirror is applied to the finished frame. `FastLED.clear()`/`clear(true)` are banned (they touch the *physical* buffer / call `showColor()`); use `clearLeds()` + `showFrame()`. `firmware_tests/check_show_chokepoint.sh` enforces it.
- **`0014` flip is DEVICE-LOCAL**: not in the `SyncBeacon`, so a leader never rotates a follower's strip — and a follower is BLE-quiet, so set orientation before joining a set.
- **iOS GATT cache:** after re-flashing with a changed characteristic set, toggle the iPhone's Bluetooth (or forget the device) to drop the stale cached table.
- **`plutil -extract <key> <fmt> <file>` without `-o -` overwrites the file in place** with the extracted value — always append `-o -` to print to stdout.
