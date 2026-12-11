# ThrottleFeel

![ThrottleFeel](docs/cover.png)

A VISE plugin for larp that sets the DualSense's adaptive triggers while you drive.

larp gives R2 the notch from the PS5 version: the trigger pulls freely, has one bump at 70%, then pulls freely again. With ThrottleFeel, while you drive with the engine running:

- R2 (throttle) and L2 (brake) each get a resistance that depends on the vehicle type, shaped further for every car.
- Both triggers kick back like a gun on full auto when the tyres skid or the engine revs high.

With the engine off, both triggers are free. Out of the car, they go back to what larp sets.

It needs a DualSense and larp (not Darner), with larp's adaptive triggers on (`LARP_DS_TRIGGERS` not `0`, trigger strength not `Off`).

## Install

In [Ignition](https://github.com/zro-zro-zro-zro/Ignition): Mods tab, ThrottleFeel, Install. Updates show up there too, and your `ThrottleFeel.ini` stays as it is.

By hand:

1. Install [VISE](https://github.com/letilav0/VISE) into larp's `bin` folder (next to `larp.exe`).
2. Take the zip from [Releases](https://github.com/zro-zro-zro-zro/ThrottleFeel/releases) and copy its `plugins` folder into `bin\`.
3. Start the game with the DualSense connected.

Press **0** in game to turn the mod on and off and compare.

## Settings (`ThrottleFeel.ini`)

| Key | What it does |
| --- | --- |
| `enabled` | `1` on, `0` off |
| `style` | R2. `brake`: copies the game's own brake resistance from L2. `curve`: uses `curve` |
| `strength` | R2 resistance in percent, `10` to `200` |
| `curve` | R2: 10 zones from released to fully pulled, `0` none, `1` to `8` resistance |
| `brake_style` | L2. `game`: as the game sets it. `curve`: uses `brake_curve` |
| `brake_strength` | L2 resistance in percent, `10` to `200` |
| `brake_curve` | L2: 10 zones, like `curve` |
| `ticks` | `1` kicks on skids and high revs, `0` none |
| `tick_hz` | Kicks per second, `1` to `40` (11 is about an assault rifle) |
| `tick_strength` | How hard at the strongest skid or rev, `1` to `8` |
| `toggle_key` | `0` to `9` (number row or numpad), `A` to `Z`, `F1` to `F24`, or `off` |

`[ThrottleFeel]` is the default. Each vehicle type has its own section that can set any key but `toggle_key`; a key a section leaves out comes from the default. The types are the game's vehicle classes: `compact`, `sedan`, `suv`, `coupe`, `muscle`, `sports_classic`, `sports`, `super`, `motorcycle`, `offroad`, `industrial`, `utility`, `van`, `bicycle`, `boat`, `helicopter`, `plane`, `service`, `emergency`, `military`, `commercial`, `rail`, `buggy`, `cart` and `pickup`.

The shipped ini gives every type its own throttle and brake: sports and super cars have a light throttle and brakes that bite early, muscle cars a heavy throttle and late, soft brakes, trucks a stiff throttle and air brakes that go hard after a long travel, motorcycles a light throttle and a short brake. Boats keep the game's L2 (it is reverse there) and have no ticks. Bicycles, aircraft and trains are left to larp.

## Every car its own feel

The vehicle type's settings are the starting point. Each car is then shaped by what the game knows about it:

- **Weight**: heavier cars push back harder on the throttle, their brakes bite later and harder, and their ticks are slower and heavier.
- **Top speed**: faster cars build throttle resistance later and their brakes bite earlier.
- **The model itself**: a small fixed variation per model (where resistance starts, a zone or two of strength, the tick rate), so two cars of the same type and weight still differ. A model always gets the same variation.

`vise.log` shows each car you drive with its model hash, weight, top speed and the feel it got. To hand-tune one car, add a section named after its model (`[car:tempesta]`) or its hash from the log (`[car:0x1234ABCD5678EF90]`) with any of the keys above. It applies on top of everything else.

## When it ticks

The game gives mods no engine RPM or tyre slip, so ThrottleFeel works them out:

- **Skid**: the car slides sideways at more than 2.5 m/s and at more than about 15 degrees off where it points, or the game reports a burnout. A 45 degree slide ticks hardest.
- **High revs**: R2 near the floor while the car barely moves (revving in place, a launch). ThrottleFeel reads R2 from the pad on a handle of its own.

Revving near the limiter at speed can't be told apart from plain full throttle, so it doesn't tick.

## How it works

larp writes the DualSense output reports itself. ThrottleFeel redirects larp's `WriteFile` imports to its own function. That function changes only the trigger effect bytes in DualSense reports, and only while the player is in a driver seat with the engine running (checked every script tick with VISE natives). Bluetooth reports get their CRC recomputed. No game or larp files are changed.

## Build

Needs MinGW g++ (C++20) and VISE's `sdk\include` folder:

```powershell
.\build.ps1 -ViseInclude C:\path\to\VISE\sdk\include
```

This runs the report tests in `tests\test_rewrite.cpp`, then builds `out\ThrottleFeel.asi`.
