# padbridge

**Makes the 8BitDo Ultimate C 2.4G work in Kingdom Come: Deliverance II on macOS with
[Bridgeplay](https://github.com/raymondchins/Bridgeplay), rumble included.** The pad shows up in
the game as an Xbox controller, with Xbox button prompts that match its A/B/X/Y labels, both sticks,
analog triggers, and vibration the game wrote for this kind of motor.

There are two methods. **Xbox** is the default. **DualSense**, the earlier method, presents the pad
as a PlayStation controller instead; it is kept and still works (see
[DualSense method (archived)](#dualsense-method-archived)). `padbridge-mode` switches between them.

- [Is this your problem?](#is-this-your-problem)
- [How it works](#how-it-works)
- [Install](#install)
- [Turning it off for a while](#turning-it-off-for-a-while)
- [Button mapping](#button-mapping)
- [Settings](#settings)
- [Rumble](#rumble)
- [Bridgeplay and game updates](#bridgeplay-and-game-updates)
- [Troubleshooting](#troubleshooting)
- [DualSense method (archived)](#dualsense-method-archived)
- [Uninstall](#uninstall)
- [Credits](#credits)

## Is this your problem?

- You play Windows games on a Mac through Bridgeplay (Wine/CrossOver under the hood).
- Kingdom Come: Deliverance II says **no controller is connected**, even though the pad works in
  other games. Disabling Steam Input or replugging doesn't help.
- Your pad is an **8BitDo Ultimate C 2.4G** (USB dongle `2dc8:3016`) in **D-input** mode.

KCD2 finds Xbox pads through Microsoft **GameInput**. Wine's GameInput is a stub that fails, so the
game falls back to an XInput device that only connects on a Steam Deck or with Steam Input active.
Under Bridgeplay neither is true, so the pad Wine offers through XInput is never read. (Its
PlayStation path does work, which is what the DualSense method uses.) And even a connected XInput
pad gets no vibration in KCD2: the game's haptics only play on its "current" input device, which an
XInput device never becomes.

## How it works

Two small Windows DLLs go next to the game, and Wine loads them for `KingdomCome.exe` instead of its
own:

| DLL | What it does |
|---|---|
| `gameinput.dll` | The game's GameInput. The device callback the game registers is told about one connected **Xbox One/Series** gamepad, and KCD2 gives it its own GameInput device, as on Windows: every frame it asks for the pad's reading (`GetCurrentReading`, `GetGamepadState`), the pad becomes the game's current input device as it is used, and the game's haptics (doors, hits, riding) arrive as `SetRumbleState`. Readings come from, and rumble goes to, `xinput9_1_0.dll`. The parts of GameInput the game doesn't use answer "not implemented", and the first call to each is logged. |
| `xinput9_1_0.dll` | Owns the pad. The 8BitDo is read straight from its raw HID device: a reader thread keeps the latest state, which `XInputGetState` (user 0) hands over as an Xbox pad's, to the game and to `gameinput.dll`. `XInputSetState` drives the 8BitDo's motors through the receiver's vendor report `81 11 04 08`. |

The raw HID device exists because Wine is told to pass the 8BitDo through
(`HKLM\System\CurrentControlSet\Services\winebus`, `EnableHidraw = 2DC8:3016`). Its reports come from
IOKit through Wine's HID bus to the game, as on Windows; the game reads the latest state whenever it
wants, so nothing streams at a fixed rate.

**Sleep.** After a few idle minutes the pad sleeps and its HID device goes away. By default
(`keep_alive`) the game keeps a connected, centred pad meanwhile, so it doesn't pause for a
disconnected controller; when a button wakes the pad, the DLL picks the new device up within a
second, and any rumble the game asked for plays.

Nothing in Bridgeplay, Wine or the game is modified: two DLLs in the game folder and three settings
in its Wine prefix, which `padbridge-mode xbox` puts there.

## Install

You need Bridgeplay, KCD2 from Steam, Apple's Command Line Tools (`xcode-select --install`) and
[Homebrew](https://brew.sh) for the Windows cross-compiler.

**1. Build and install:**

```bash
brew install mingw-w64
```

```bash
git clone https://github.com/FijshH/padbridge.git
```

```bash
cd padbridge && ./build.sh
```

This installs the DLLs to `~/.local/lib/padbridge/`, the `~/.local/bin/padbridge` launch wrapper,
`~/.local/bin/padbridge-mode` and `~/.local/bin/padbridge-rumble` (and the archived method's
`~/.local/lib/padbridge.dylib`).

**2. Set the controller to D-input:** hold **B + Home** until it connects. It remembers the mode.
(XInput mode has no macOS driver, so nothing on the Mac can see the pad in it.)

**3. Switch the game to the Xbox method**, with the game closed:

```bash
padbridge-mode xbox
```

**4. Add the launch option.** In Steam, right-click **Kingdom Come: Deliverance II → Properties →
General → Launch Options** and paste the line `build.sh` printed, with your username:

```
/Users/yourname/.local/bin/padbridge %command%
```

Or, with Steam closed:

```bash
python3 scripts/set-launch-options.py 1771300 "$HOME/.local/bin/padbridge %command%"
```

The Xbox method works without it, but with it every launch checks the setup and repairs it (see
[Bridgeplay and game updates](#bridgeplay-and-game-updates)).

**5. Play.** The game's control prompts switch to Xbox buttons once you touch the pad.

## Turning it off for a while

With the game closed:

```bash
padbridge-mode off
```

padbridge then does nothing in any game: the DLLs and their Wine settings come out of the game's
prefix, and the launch option starts games untouched. Leave the launch option in place. To bring it
back as it was:

```bash
padbridge-mode on
```

`on` returns to the method you used before `off` (Xbox if none). `padbridge-mode status` shows
which state you're in.

## Button mapping

| 8BitDo | Xbox |
|---|---|
| A / B / X / Y | A / B / X / Y |
| LB / RB | LB / RB |
| LT / RT | LT / RT, analog |
| L3 / R3 | Left / right stick click |
| D-pad | D-pad |
| View | View (Back) |
| Menu | Menu (Start) |
| Home | Guide (only to games that ask for it) |

The sticks' resting value, 127, is the Xbox centre, 0, with both ends kept; up is up.

## Settings

`~/.config/padbridge/padbridge.conf`, read when the game starts. Every key is optional.
[`docs/padbridge.conf.example`](docs/padbridge.conf.example) lists them all.

| Key | Default | Meaning |
|---|---|---|
| `mode` | `dualsense` | `xbox`, `dualsense` or `off`; set by `padbridge-mode`, which also installs or removes the DLLs. In `xbox` mode the launch option leaves the DualSense library out of KCD2; other games still get it. In `off` mode it adds nothing to any game |
| `rumble_strength` | `100` | Percent, 0-200 |
| `rumble_gamma` | `0.58` | Response curve, 0.3-3: below 1 lifts weak rumble, `1` is linear (see [Rumble](#rumble)). The DualSense method reads it too, with `1.0` as its default |
| `rumble_floor` | `20` | Lowest sustained motor level for nonzero rumble, 0-200 (DualSense default: `0`) |
| `rumble_max` | `225` | Ceiling for full-strength rumble, 1-255; `255` turns it off (DualSense default: `180`) |
| `rumble_release_ms` | `18` | Exponential release smoothing in ms, 0-200: smooths abrupt drops and fast LFO troughs without delaying normal fades (DualSense default: `30`) |
| `rumble_kick` | `100` | Breakaway overdrive for stopped ERM motors, 0-200% (`0` off): overcomes static friction on short 35-50 ms pulses |
| `trigger_rumble` | `100` | How strongly Xbox Series impulse-trigger haptics (sword clashes, blacksmithing, whetstone, lockpicking, clinches) blend into the grip motors, 0-100% (`0` off) |
| `swap_motors` | `0` | `1` swaps left and right |
| `keep_alive` | `1` | Keep the pad connected to the game while it sleeps; `0` lets it disconnect from XInput. KCD2's GameInput pad stays connected either way, centred while the pad is away |
| `log` | `1` | `0` off, `1` events, `2` also what the game does with the pad: its rumble as it asks for it (`game rumble (GameInput)`, then XInput's 0-65535 and the motor levels), each `motor report` sent, and for the first minute how often it reads the pad |

The DualSense method has more; see [its settings](#dualsense-settings).

The log is `~/Library/Logs/padbridge.log`, shared by the DLLs (`[… xinput]`, `[… gameinput]`) and
the DualSense library.

## Rumble

KCD2 drives an Xbox Series pad at 200 Hz through GameInput's `SetRumbleState` (low/high grip motors
plus left/right impulse triggers). Strong effects (hits, falls) are near full strength, while many
everyday Xbox Series presets are brief and gentle: menu ticks at 4% for 50 ms, doors ramping 0-5%
over 400 ms, sprinting footsteps and horse gallop at 10% for 50 ms, and lockpicking at 0-10%. Major
combat and crafting effects (sword clashes, clinches, blacksmithing hammering, whetstone,
lockpicking, crossbow shots) also send substantial energy to the Xbox Series trigger motors.

The 8BitDo's ERM motors have static friction (stiction) and rotational inertia, so raw low PWM on a
50 ms pulse stalls randomly, fast 125 Hz single-step updates congest the 2.4 GHz link, and dropped
trigger channels mute half of combat and crafting feedback. padbridge's Xbox haptic engine handles
all four:

- **Trigger blending (`trigger_rumble`):** screen-blends left/right trigger haptics into the grip
  motors so sword clash rings, blacksmithing shudders, clinches, whetstone grinding and lockpicking
  tension come through naturally without clipping.
- **Calibrated ERM curve (`rumble_gamma`, `rumble_floor`, `rumble_max`):** maps `0-1` through
  `x^0.58` onto `20-225` (with a smooth ultra-low knee below 1% so slow door ramps never pop at
  start), keeping gentle effects reliably spinning while avoiding harsh 255 shell rattle:

| Game asks | 5% (door) | 10% (gallop) | 30% | 50% | 80% | 100% |
|---|---|---|---|---|---|---|
| Motor (default) | 56 | 74 | 122 | 157 | 200 | 225 |
| Motor (`gamma=1, floor=0, max=255`) | 13 | 26 | 77 | 128 | 204 | 255 |

- **Breakaway overdrive (`rumble_kick`):** tracks an estimated rotor speed per motor (heavy left vs
  light right) and gives crisp starts from standstill a brief 14-20 ms breakaway pulse so 35-50 ms
  footsteps, hoofbeats and menu ticks always spin up cleanly without stalling, while slow ramp-ins
  stay untouched.
- **Release smoothing & clean RF pacing (`rumble_release_ms`):** rises land within 2 ms, stops go
  out within 2 ms, falls glide through an 18 ms exponential release so 8-15 Hz oscillations
  (whetstone, bow draw, perfect block) stay smooth without ERM chatter, and mid-run updates pace to
  ~70 Hz (14 ms) with a 4-step deadband (resent every 80 ms before the receiver's 200 ms timeout).
  With `log = 2` the log shows each change the game asks for and the motor levels sent.

To feel the raw motor levels, with the game closed or open:

```bash
padbridge-rumble 4 16 32 64 128 255
```

## Bridgeplay and game updates

- **A Bridgeplay update** leaves everything in place: the DLLs live in the game folder and
  `~/.local`, the settings in the game's Wine prefix.
- **A prefix rebuild, a new runner, or a game update** can drop the settings or the DLLs. With the
  launch option set, each launch checks them (a few `grep`s) and, if something is missing or the
  built DLLs are newer, runs `padbridge-mode xbox` first: about half a minute, once. It logs
  `Xbox mode setup missing or outdated, repairing`.
- **If a future Wine implements GameInput**, KCD2 would stop calling these DLLs. The log would show
  no `GameInputCreate` line; `padbridge-mode dualsense` works meanwhile.

## Troubleshooting

**KCD2 says no controller.** Check `~/Library/Logs/padbridge.log`:

| Line | Meaning |
|---|---|
| `[… gameinput] … GameInputCreate` | Wine loaded the GameInput DLL. If missing, run `padbridge-mode xbox` with the game closed |
| `game registered a device callback … announcing an Xbox pad` | The game was told about the pad |
| `xinput9_1_0.dll is not padbridge …` | Wine loaded its own XInput (the prefix lost its DLL override) or an older padbridge's: run `padbridge-mode xbox` with the game closed |
| `[… xinput] 8BitDo found` | The DLL has the pad. If it says `not found`, wake the pad; check D-input mode and the dongle |
| `game called IGameInput::GetCurrentReading` | The game is reading it |
| `game rumble (GameInput) …` | The game's vibration, as it asks for it |
| `8BitDo gone (… asleep?)`, then `8BitDo back` | The pad slept and woke; the game kept it |

`padbridge-mode status` shows the mode, whether the game folder has the current DLLs, and whether
the prefix has the DLL overrides and raw HID on.

**No rumble.** Try `padbridge-rumble 64` (the pad must be awake). If that's silent too, replug the
dongle.

**Back to the PlayStation method:** `padbridge-mode dualsense`, with the game closed.

## DualSense method (archived)

The first method, kept because it works and needs no Windows DLLs: `padbridge.dylib` is inserted
into the game's Wine processes and makes Wine see the 8BitDo as a USB DualSense, which the game reads
through its PlayStation code. Prompts show PlayStation buttons. Switch to it with:

```bash
padbridge-mode dualsense
```

It needs the launch option (Bridgeplay's launcher forwards `STEAM_DYLD_INSERT_LIBRARIES` to Wine, and
the wrapper puts the library there). The same launch option works for other Bridgeplay games with
PlayStation controller support, in either mode: `mode = xbox` only keeps the library out of KCD2.

Wine's macOS HID bus (`winebus.sys`, `bus_iohid.c`) learns a device from `IOHIDDeviceGetProperty`,
reads it with `IOHIDDeviceRegisterInputReportCallback`, and writes it with
`IOHIDDeviceSetReport`/`GetReport`. The library interposes those calls for the 8BitDo only:

| Wine asks | padbridge answers |
|---|---|
| vendor, product, version, name | a USB DualSense's (`054c:0ce6`) |
| report descriptor, report sizes | a genuine DualSense's 337-byte descriptor |
| input reports | each 8BitDo report translated into a 64-byte DualSense report, and the last state repeated every 4 ms between them, like a real DualSense's 250 Hz stream |
| feature reports 05, 09, 20 | calibration, pairing and firmware replies the game's PlayStation code reads |
| output report 02 (rumble, lightbar) | rumble, scaled by the game's motor power setting, becomes the 8BitDo's motor report; the rest is accepted and ignored |

Wine's HID thread only hands reports on when its run loop has handled a source, so the 250 Hz
repeat is a run loop source, signalled by a small real-time thread (the kind audio uses): it keeps
4.0 ms ± 0.1 where a run loop timer drifted 3-5 ms. The first repeat after a real report waits 5 ms
so it never slips a stale copy in ahead of the pad's next report. Wine's HID thread and the rumble
thread run at user-interactive priority (`boost`). While the pad sleeps (`keep_alive`), the
DualSense stays connected with the pad centred, and moves onto the pad's new interface when it wakes.

| 8BitDo | DualSense |
|---|---|
| A / B / X / Y | Cross / Circle / Square / Triangle |
| LB / RB, LT / RT, L3 / R3 | L1 / R1, L2 / R2 (analog), L3 / R3 |
| View / Menu / Home | Touchpad click (`view` setting) / Options / PS |

### DualSense settings

| Key | Default | Meaning |
|---|---|---|
| `enabled` | `1` | `0` leaves the pad as it is |
| `view` | `touchpad` | What View sends: `touchpad`, `create`, `mute`, `ps` or `none` |
| `button3`, `button6` | `create`, `mute` | HID buttons 3 and 6, for 8BitDo pads that have them |
| `rumble_max` | `180` | Soft ceiling for strong rumble, 1-255; `255` turns it off |
| `rumble_floor` | `0` | Lowest motor level for any nonzero rumble, 0-200 (shared with the Xbox method) |
| `rumble_release_ms` | `30` | How long a falling level takes to fade out |
| `rumble_gamma` | `1.0` | Response curve, 0.3-3: below 1 lifts weak rumble (shared; the Xbox method's default is `0.6`) |
| `boost` | `1` | Input and rumble threads at user-interactive priority |
| `winedebug` | | Wine debug channels for the game's Wine processes (e.g. `+xinput`), for diagnosis; output in Bridgeplay's `bridgeplay-wine.log` |

KCD2 asks a DualSense for gentle levels, 1 to 25 of 255, which its voice coils play as a clear buzz;
the 8BitDo's ERM motors push with the square of their speed, so the same numbers feel weaker.
`rumble_gamma = 0.7` lifts 10 to 26 and 25 to 50. Strong rumble bends toward `rumble_max` (`tanh`)
instead of clipping.

## Uninstall

With the game closed, put the game back as it was, remove the launch option, then delete the files:

```bash
padbridge-mode off
```

```bash
rm -r ~/.local/lib/padbridge ~/.local/lib/padbridge.dylib ~/.local/bin/padbridge ~/.local/bin/padbridge-mode ~/.local/bin/padbridge-rumble
```

## Credits

- The DualSense report descriptor and firmware-info report are a genuine DualSense's, from
  [awalol/DS5Dongle](https://github.com/awalol/DS5Dongle) (MIT).
- Report layouts and rumble flags follow SDL's `SDL_hidapi_ps5.c` and Linux's `hid-playstation`.
- The 8BitDo motor report comes from
  [cyberpunk-2077-mac-controller-fix](https://github.com/FijshH/cyberpunk-2077-mac-controller-fix).
- [Bridgeplay](https://github.com/raymondchins/Bridgeplay) and CodeWeavers'
  [WineCX](https://www.codeweavers.com/crossover) run the game.

MIT license.
