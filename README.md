# Kickback

![Kickback](docs/cover.png)

A VISE plugin for larp that sets the DualSense's adaptive triggers while you drive.

larp gives R2 the notch from the PS5 version: the trigger pulls freely, has one bump at 70%, then pulls freely again. With Kickback, while you drive with the engine running:

- R2 (throttle) and L2 (brake) each get a resistance of their own for every car, from its weight, length and top speed.
- Both triggers knock like a gun on full auto when the tyres skid or the engine revs high. The harder the slide, the harder the knocks, and the ground changes them.

With the engine off, both triggers are free. Out of the car, they go back to what larp sets.

It needs a DualSense and larp (not Darner), with larp's adaptive triggers on (`LARP_DS_TRIGGERS` not `0`, trigger strength not `Off`).

## Install

In [Ignition](https://github.com/zro-zro-zro-zro/Ignition): Mods tab, Kickback, Install. Updates show up there too; your own settings in `Kickback.user.ini` stay as they are.

By hand:

1. Install [VISE](https://github.com/letilav0/VISE) into larp's `bin` folder (next to `larp.exe`).
2. Take the zip from [Releases](https://github.com/zro-zro-zro-zro/Kickback/releases) and copy its `plugins` folder into `bin\`.
3. Start the game with the DualSense connected.

Press **0** in game to turn the mod on and off and compare.

## Settings (`Kickback.ini`)

Updates replace `Kickback.ini`. Put your own changes in `Kickback.user.ini` next to it, with the same sections and keys: it is read after `Kickback.ini`, so its keys win, and updates never touch it.

| Key | What it does |
| --- | --- |
| `enabled` | `1` on, `0` off |
| `strength` | R2 resistance in percent of the car's own, `10` to `200` |
| `brake_strength` | L2 resistance in percent of the car's own, `10` to `200` |
| `brake_style` | `car` (default): L2 gets the car's own brake resistance. `game`: L2 stays as the game sets it |
| `ticks` | `1` knocks on skids and high revs, `0` none |
| `tick_hz` | Knocks per second on a full drift for an average car, `1` to `40`. Light cars knock faster (about 14), heavy ones slower (about 6) |
| `tick_strength` | How hard the knocks are on a full drift, `1` to `8`. Light cars get about half; a light skid knocks about 40% as hard |
| `tick_from` | Where on the pull the knocks start, `0` (top) to `9`; `4` is halfway down |
| `surfaces` | `1` (default) the ground changes the knocks like it does for real tyres: tarmac judders hard, gravel and dirt softer and slower, sand, mud and snow dull, grass smooth, ice almost not at all; `0` the same everywhere |
| `tick_feel` | `recoil` (default) knocks that get harder and faster the harder you slide; `buzz` the same knocks without the drift changing them; `kick` resistance pushes, only felt while the trigger moves |
| `engine_off` | `free` (default) no resistance with the engine off; `game` as the game sets it |
| `toggle_key` | `0` to `9` (number row or numpad), `A` to `Z`, `F1` to `F24`, or `off` |

`[Kickback]` is the default. A section named after a vehicle type can set any key but `toggle_key`; a key it leaves out comes from the default. The types are the game's vehicle classes: `compact`, `sedan`, `suv`, `coupe`, `muscle`, `sports_classic`, `sports`, `super`, `motorcycle`, `offroad`, `industrial`, `utility`, `van`, `bicycle`, `boat`, `helicopter`, `plane`, `service`, `emergency`, `military`, `commercial`, `rail`, `buggy`, `cart` and `pickup`.

The shipped ini leaves L2 to the game on boats (it is reverse there) and turns the knocks off there. Bicycles, aircraft and trains are left to larp.

## Every car its own feel

Every car's throttle and brake resistance comes from its own stats, nothing random: two cars with the same stats feel the same, and any difference moves the feel.

- **Weight**: the main one. A small car barely resists, a pickup about 68, a big sedan 80, a van 85, a bus or truck 91 on the throttle. Buses and trucks have a lighter brake (75). Heavier cars' brakes also bite later, and their knocks are slower and harder.
- **Length**: bigger vehicles push back a little more on the throttle.
- **Top speed**: faster cars have a lighter throttle with some free travel before it resists, and brakes that bite earlier and firmer.

Kickback uses the DualSense's simple resistance mode, which takes a force from 0 to 255, so cars only a little apart still differ.

## The throttle

R2 has the car's force over the first 80% of the pull. Over the last 20% it drops to a quarter (by 90%), so holding it floored on a long drive is comfortable, as a real accelerator takes less force to hold than to push.

## The brake

L2 works like a real brake pedal. Kickback reads how far it is pressed and sets the force for that point:

- **Free travel**: at first only a light return spring, like the slack at the top of a real pedal. Heavier vehicles have more of it (a bus's air brakes the most).
- **Then it builds**: slowly while the pads close up, then faster and faster once they clamp, up to the car's full brake force at the floor.
- **ABS**: braking hard (past about half) while the tyres slide, the pedal pulses about 15 times a second, as ABS does.

`vise.log` shows each car you drive with its model hash, weight, top speed, length and the throttle and brake force it got. To hand-tune one car, add a section named after its model (`[car:tempesta]`) or its hash from the log (`[car:0x1234ABCD5678EF90]`) with any of the keys above. It applies on top of everything else.

## When it ticks

The game gives mods no engine RPM or tyre slip, so Kickback works them out:

- **Skid**: the car slides sideways at more than 2.5 m/s and at more than about 15 degrees off where it points, or the game reports a burnout. A 45 degree slide ticks hardest.
- **High revs**: R2 near the floor while the car barely moves (revving in place, a launch). Kickback reads R2 from the pad on a handle of its own.

Revving near the limiter at speed can't be told apart from plain full throttle, so it doesn't tick.

## How it works

larp writes the DualSense output reports itself. Kickback redirects larp's `WriteFile` imports to its own function. That function changes only the trigger effect bytes in DualSense reports, and only while the player is in a driver seat with the engine running (checked every script tick with VISE natives). Bluetooth reports get their CRC recomputed. No game or larp files are changed.

## Build

Needs MinGW g++ (C++20) and VISE's `sdk\include` folder:

```powershell
.\build.ps1 -ViseInclude C:\path\to\VISE\sdk\include
```

This runs the report tests in `tests\test_rewrite.cpp`, then builds `out\Kickback.asi`.
