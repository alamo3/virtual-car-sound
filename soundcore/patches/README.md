# Patches

A patch is a voice written as data rather than C++: a JSON file (with `//` comments allowed) that
the sound core compiles into an audio graph. It plays everywhere the built-in voices do (the Pi's
player, Open Blue, `sc_render`), and the studio edits these same files.

    sc_render patches/inline5.json out.wav effects                       # the standard test drive
    sc_render patches/inline5.json out.wav effects --knob rasp=1 --knob pops=0.2
    echo "patch /path/to/inline5.json" | socat - UNIX-SENDTO:/tmp/vcs-sound.sock   # on the Pi
    echo "knob rasp 0.8"               | socat - UNIX-SENDTO:/tmp/vcs-sound.sock

| patch | what |
| --- | --- |
| `hypercar.json` | the built-in Hypercar, term for term (the tests hold it within 1 dB of `src/hypercar.cpp`) |
| `inline5.json` | an inline-5: uneven firing pulses through pipe modes, rasp, intake roar, shift bark, lift-off crackle. Knobs: `rasp`, `pops`, and macros left as tuned at 0.5: `depth`, `brightness`, `roughness`, `induction` |
| `jetsons.json` | the Jetsons' flying car from the recording itself (`sounds/jetsons/hum.wav`, cut from `jetson.mp3`), played like tape: tone, flutter and whistle all rise with speed, and the pedal swoops it up. Heard only while speeding up or slowing down: silent stopped and cruising. Knobs `pitch`, `climb` (how far speed takes it), `swoop` (the pedal's lift), `cutoff` (a lowpass, 3 kHz), `space`. Personal use only |
| `ev_loops.json` | a futuristic EV from ElevenLabs loops (`sounds/elevenlabs/`): layers crossfaded by speed, cleaned of the hiss between their tones |
| `ember.json` | Synthesized four-cylinder with no recording dependencies. `presence` adjusts upper-mid firing detail, `growl` controls intake resonance under load and `texture` adjusts timing, firing strength and overrun burble. |
| `ioniq5n_wavetable.json` | IONIQ 5 N cycle tables from the same local mod recordings as the loops patch. The mids and highs open up with the pedal; `attack` adds a brief kick as it goes down, and `texture` varies successive cycles. |
| `ioniq5n_loops.json` | recorded: the IONIQ 5 N mod's loops (needs `sounds/extracted/`: skipped by the tests without it); knob `synth` turns it from grains to resynthesis |
| `agera_game.json` | a game's engine sets (Forza-style EngineSynth archives), put together from the game's own settings by `tools/import_loop_set.py --car`: Acc recordings on the throttle and Dec off it, loops at steady revs and the rev sweep while they move, each layer at the level and curves its set gives (needs `sounds/extracted/fh6_game/`) |
| `etron_game.json` | the same importer on an electric car's sets (Audi e-tron): motor loops played by the speed (67 motor rpm per km/h, times each set's factor), the pedestrian tone under about 45 km/h (15 dB down, as the game's sound bank has it in the chase view), the cabin's left and right sets panned hard to their sides (needs `sounds/extracted/fh6_game/`) |
| `f812_game.json` | the same importer on the Ferrari 812 Superfast's V12 sets, put together the game's way; knob `mids` (also on `agera_game.json`): dB of broad lift about 700 Hz, 0 by default; knobs `sweepAt` (how slow a rev change still plays the sweep rather than the loops: 1 the game's rates, 0.4 by default) and `space` (the rooms either side, 0: dry; 0.8 by default) on all three game patches (needs `sounds/extracted/fh6_game/`) |
| `*_game.json` (the rest) | the same importer, the game's way, over one car of each main engine layout (inline-3 to W12, flat-4/6/12, rotaries, a diesel V8) and every electric car in the game; each patch's name says which. Personal use only, as above. `ix_game.json` and `minev_game.json` fail the tests' "a hard pull is louder than a cruise": their motor set is quiet and the pedestrian tone is as loud at town speed |

`templates/` holds starting points for each kind of car sound, offered by the studio's
**File > New from template** (a copy, unsaved):

| template | what |
| --- | --- |
| `electric.json` | an electric motor: a stack of the motor's orders, opening with power, darker on regen; a whine; a little cabin |
| `synth_drive.json` | a synthetic drive sound: a wide chord rising with speed, a second chord on regen, in a space |
| `avas.json` | a pedestrian warning: up to 20 km/h, gone by 30, pitch rising 1.2 % a km/h, pulsing in reverse |
| `events.json` | sounds on events: a swell on start, a bell into reverse, a tone on coming to a stop |
| `combustion.json` | a four-cylinder from the firing blocks (`inline5.json` goes much further) |

Every `.json` here is compiled and driven by `sc_tests`: it has to play cleanly, stay under the
limiter, be louder pulling than cruising, and run well over real time. (A patch whose recordings
under `sounds/extracted/` aren't there is skipped, and says so.)

## The file

```jsonc
{
  "name": "Inline-5",
  "idle": 800, "redline": 7200,  // the gearbox's rev range for this sound
  "engine": true,                // a combustion engine: makes its own fuel cuts (else the output stage stutters on the limiter)
  "gears": true,                 // a 7-speed gearbox; false: one fixed gear, the revs following speed (an electric car)
  "launch": "none",              // or "ev" / "boom": the launch effect it gets
  "trim": 1.0,                   // output gain
  "clip": 1.3,                   // the safety soft-clipper's drive (0: off)
  "highpass": 25,                // Hz, on the mix (0: off)
  "knobs":    { ... },
  "controls": [ ... ],
  "nodes":    [ ... ]
}
```

Any object may carry `"comment"`, `"ui"` (the studio's layout) or keys starting with `_`; every
other unknown key is an error, naming the node and the keys it does take, so typos don't pass
silently.

## Values: sources and expressions

Every parameter is an **expression**, worked out once per block (~5 ms) and glided across it:

- a number: `440`
- a source's, knob's or control's name: `"load"`
- a mapping: `{"src": X, "pow": p, "curve": [[x, y], ...], "scale": a, "offset": b, "clamp": [lo, hi], "smooth": s}`,
  applied in that order. `"range": [a, b]` is short for `"curve": [[0, a], [1, b]]`. Curves are
  piecewise linear and hold their end values. `"smooth"` is a time constant in seconds, or
  `[rising, falling]`.
- a combination: `{"mul" | "add" | "sub" | "div" | "min" | "max": [expr, expr, ...]}`, which can
  then be mapped like a source (`{"mul": ["load", "rpmN"], "scale": 0.5, "smooth": 0.05}`)

**Sources**, from the car and the gearbox:

| source | |
| --- | --- |
| `rpm`, `rpmHz` | the (virtual) engine's revs, per minute and per second |
| `rpmN` | 0 at idle, 1 at the redline |
| `load` | 0..1: how hard the engine's working |
| `pedal`, `throttle` | the car's pedal; the pedal as the gearbox read it |
| `kmh`, `speedN` | road speed; 0..1 up to 160 km/h |
| `accel` | m/s² |
| `overrun` | 0..1: engine braking off the pedal |
| `shifting` | 0..1 through a shift's torque cut |
| `gear` | 1..7; -1 one fixed gear; 0 revving in place |
| `motorRpm`, `motorHz` | the car's real motor (from the speed if it doesn't say) |
| `limiter`, `cut`, `engaged` | 0 / 1: on the rev limiter; its fuel cut is on now; clutch engaged |
| `time` | seconds since the patch started |
| `regen` | 0..1: off the pedal and slowing (an electric car's regenerative braking), eased over 0.1 s |
| `power` | -1..1: `load` while pushing, `-regen` while slowing |
| `reverse` | 1 in reverse |
| `turn` | -1..1: cornering, + left; full at 0.5 rad/s |
| `moving` | 1 once rolling (over 1.5 km/h; back to 0 under 0.5) |

`rpm` and `load` come from the gearbox for any patch, so an electric sound can use them, but
`motorHz`, `kmh`, `power` and `regen` are usually what it wants.

## Knobs

Named macro controls, turned live by the studio, the phone (`knob <name> <value>` to the
player) or `sc_render --knob`. Each is a source like the others.

```jsonc
"knobs": { "rasp": {"value": 0.5, "min": 0, "max": 1}, "drama": 0.3 }
```

## Controls

These are block-rate modulators, in order: each can use the sources, the knobs and the controls
before it. Every one has an `id` and a `type`.

| type | fields | gives |
| --- | --- | --- |
| `value` | `value` | a named expression: say it once, use it everywhere |
| `lfo` | `rate` (Hz), `shape` (sine, triangle, square, saw), `phase` | -1..1 |
| `wander` | `rate`, `seed` | -1..1, gliding to a new random place `rate` times a second |
| `env` | an ADSR: `on` (events open it for `hold` s), `gate` (expr > 0.5 holds it open), `attack` (s to full), `decay` (s to fall to `sustain`), `sustain` (0..1, the level held while open; absent: 1, and `decay` is the fall to silence), `release` (s to fade once closed; absent: `decay`) | 0..1 |
| `random` | `on` (events) and/or `rate`, `seed` | a new 0..1 on each |

**Events** (`on`: one name or a list): `shift` (upshift), `downshift`, `liftoff` (off the pedal after a
hard pull), `limiter` (reaches it), `cut` (each fuel cut), `gear` (any change); and the car's:
`start` (the patch starts playing), `stop` (comes to rest), `pullaway` (starts rolling),
`reverse` (goes into reverse). The studio's Car window fires any of them by hand.

## Nodes

Audio runs sample by sample. Inputs (`in`, and `fm` / `mod` where a node has them) are a node's
id or a list of them, summed. A wire can carry its own level into the mix: `{"from": id, "gain": g}`
in place of the id (`"in": [{"from": "whine", "gain": 0.5}, "hum"]`); the studio turns it live. Nodes that don't reach an `output` aren't run. Loops aren't
allowed: feedback goes through a `delay`'s own `feedback`.

| type | inputs | parameters (expressions) | fixed |
| --- | --- | --- | --- |
| `osc` | `fm` (phase modulation) | `freq`, `ratio`, `detune` (cents), `gain`, `pw` (pulse width), `fmAmount` (cycles) | `shape`: sine, saw, square, pulse, triangle; `phase` |
| `stack` | | `freq`, `spread` (cents between the outermost voices), `gain` | `ratios`, `levels`: partials at freq × ratio (up to 16); `voices` (1..4 a partial); `shape`: sine, saw, triangle, square. Chords, pads, layered drive tones |
| `noise` | | `gain` | `color`: white, pink, brown; `seed` |
| `firings` | | `freq` (firings/s: the revs x cylinders / 120), `gain` (every firing's level), `jitter` (timing), `ampJitter` | `pattern`: the firings' levels in turn; `seed`. A *firing stream*: 0 but for one sample at each firing, its level |
| `misfire` | `in` (firings) | `chance` (each firing dropped: burble) | `seed`. Firings in, firings out |
| `pops` | `in` (firings) | `chance` (each firing bangs), `gain` (how much louder, x 0.7..1) | `seed`. Only the bangs come out, to be made a sound of their own (a `burst`), added to the firings' |
| `burst` | `in` (firings) | `gain`, `decay` (s), `attack` (s), `noise` (0 click .. 1 burst) | `seed`. Each firing in becomes a sound, as loud as the firing |
| `pulses` | | all of the above in one block (older patches): `freq` (firings/s), `gain`, `decay` (s), `attack` (s; each pulse starts at its true time between samples), `jitter` (timing), `ampJitter`, `noise` (0 click .. 1 burst), `skip` (chance a firing misses), `boost` (chance a firing bangs: overrun pops), `boostGain` (how much louder), `boostDecay` (a bang's own, sharper fall) | `pattern`: the firings' levels in turn; `seed` |
| `sample` | | `rate`, `gain` | `file` (16-bit WAV, relative to the patch), `loop`, `on` (events restart it) |
| `loops` | | `rpm` (default: the engine's), `pitch`, `follow`, `gain`, `formant`, `scatter`, `life`, `steady`, `half`, `bite` | `loops`: the recordings, `mode`: grains, orders, tape, wavetable; `clean`, `cylinders`, `grain`, `orders`, `seed` -- see below |
| `filter` | `in` | `freq`, `q`, `gain` (dB, for peak / shelves) | `mode`: lowpass, highpass, bandpass, peak, lowshelf, highshelf; `stages` (1..4) |
| `resonator` | `in` | `freq`, `decay` (s), `gain` | `ratios`, `levels`: a bank of modes at freq × ratio |
| `shaper` | `in` | `drive`, `bias` (asym), `mix`, `gain` | `mode`: tanh, fold, asym, hard; `dcblock` (default true: the input's DC comes off first) |
| `delay` | `in` | `time` (ms), `feedback`, `damp` (Hz), `mix`, `gain` | `max` (ms) |
| `amp` | `in`, `mod` | `gain`, `bias`: in × gain × (bias + mod), or in × gain without a mod | |
| `follow` | `in` | `attack`, `release` (s), `gain` | its input's level as a signal, for an `amp`'s `mod`: `gain` -1 into an amp with `bias` 1 ducks one layer under another |
| `space` | `in` | `size` (0.1 a cabin .. 1 a room .. 2 a hall), `decay` (s to -60 dB), `damp` (Hz), `mix`, `gain` | `maxSize` (default 2). A feedback delay network |
| `output` | `in` | `gain`, `pan` (-1..1; centred is full level in both) | |

## Recordings: the `loops` node

A loop set is recordings of one engine, each held at some revs (and load): an idle, on-load loops
every 1000-1500 rpm, off-load loops. The node crossfades the two either side of the revs (equal
power, on log rpm) and plays them at the engine's revs:

```jsonc
{"id": "onload", "type": "loops", "mode": "grains", "gain": "load",
 "loops": [{"file": "rec/idle.wav", "rpm": 1000}, {"file": "rec/on_3000.wav", "rpm": 3000},
           {"file": "rec/on_5500.wav", "rpm": 5500, "gain": 0.8}]}
```

Use one node for the on-load set and one for the off-load set and blend them by `load` (as
`ioniq5n_loops.json` does); shift sounds and pops are `sample` nodes on events.

Each recording is measured when the patch loads (in a few tenths of a second, side by side, and
remembered: a studio recompile doesn't measure it again). The `rpm` you give is a starting point:
the true revs are found from the recording's own rhythm near it (names are round numbers: an
"idle 1000" may be at 905). `sc_analyze` shows what it finds.

| mode | how | cost |
| --- | --- | --- |
| `grains` | a grain a firing long (Hann, `grain` firings, overlapping), started at every firing at the revs wanted, taken from where a read position moving at normal speed has got to (± `scatter` firings at random), snapped to the recording's firings | cheap |
| `orders` | the recording resynthesised: every engine cycle (two turns) is followed one after another, and each one's Fourier series measured -- up to `orders` oscillators at the orders of the cycle rate (half orders included). Played back cycle after cycle, each oscillator gliding from one cycle's level and phase to the next | ~4x grains |
| `wavetable` | phase-aligned cycles built from each recording’s harmonic levels, blended by RPM | cheap |
| `tape` | sped up and slowed down | cheapest |

In `wavetable` mode each recording supplies one RPM anchor. The loader measures the RMS
amplitude and variation of up to 224 harmonics and builds 2,048-point tables at three
bandwidths. Playback advances one cycle per two crank revolutions, even at zero gain.
Use the same `rpm` and `pitch` for pull and coast nodes to keep them aligned. The
`life` control (0 to 1) scales cycle variation. `mids` and `highs` are the levels of 170 Hz to
1.15 kHz and of everything above (1 neutral): drive them from the pedal. Set `bite` from 0 to 2
to adjust both together, with 1 neutral. The crossover frequencies stay at 170 and 1,150 Hz.
This mode always follows the full pitch change and ignores `follow` and `formant`.

`rpm` needn't be revs: anything the recordings were made at. An EV's layers made for road speeds
go `"rpm": "kmh"` (or a smoothed control of it) with each loop's `rpm` its speed, in `tape` mode
(which takes the labels as they are: grains, orders and wavetable look for an engine's rhythm near them).
`follow` is how far the pitch goes with it: the ratio to the recording's, to that power (1: all the
way; 0.5: half as far in octaves; 0: not at all, only the crossfade).

`clean` (0..1, when the patch loads) turns down everything in a recording that isn't a steady
tone: a spectral gate keyed to the partials that hold still for ~100 ms. The tones keep their own
phases (nothing is synthesised); the hiss and junk between them drops 9-14 dB at 0.8 and 12-45 dB
at 1 on the ElevenLabs EV loops, the tones within 0.3 dB. For tonal sounds -- EV whines, turbines --
not combustion engines, whose roughness lives between the tones and would go with it.
`sc_analyze rec.wav --clean 0.8 out.wav` writes a recording cleaned, to hear it on its own.

`formant` (grains, orders): 1 keeps the recording's resonances where they were as the revs move,
0 moves them with the revs (like tape); 0.6 matches real recordings at other revs best. Outside wavetable mode, `life`
wanders each recording's pitch (±0.3 %) and level (±10 %) slowly so a loop never quite repeats.

Orders mode only (things a recording can't do):
- `steady`: 0 plays every cycle as recorded; 1 plays one average cycle over and over. Real
  combustion differs from cycle to cycle, and it's most of the sound (the average cycle is 1-11 dB
  under the whole): 1 is an organ, between is a smoother engine.
- `half`: the half orders' level (odd multiples of the cycle rate): the uneven, lumpy part --
  0 is a perfectly even engine, 2 a lumpier one.

How close it is: resynthesised cycle by cycle, the IONIQ loops come back within 10-18 dB of the
recording (what's left is mostly at high revs and above the top order), the same in every band to
about 1-2 dB. Played at other revs, both grains and orders land within 2-4 dB a band of the real
recording made there -- about as far apart as two neighbouring recordings are anyway. Above
~4 kHz at idle orders mode runs out of oscillators (512 orders of a 7.5 Hz cycle).

## Tips

- Loudness that follows load goes *after* any shaper: a driven shaper evens out whatever comes in.
- Pops are firings that bang (a `pops` block on the firing stream, then its own sharp `burst`),
  through the same exhaust as the rest: a separate pop layer with its own resonators sounds like
  something else falling over, not the engine.
- Hiss is the quickest way to a harsh sound: noise that isn't shaped by the firings (`burst.noise`, a
  steady noise layer) reads as static, not as an engine. Vary the firings' levels instead (`ampJitter`).
- Firing pulses want an `attack` and a `decay` set by the crank angle (`decay` ~ 0.2-0.3 / fireHz):
  instant edges and fixed-length pulses go harsh as the revs rise.
- Name the things you use twice with a `value` control (`"f"`, `"cutoff"`), as `hypercar.json` does.
- Things the ear notices repeating (a shift's bark, a lift's crackle) are better a little
  different every time: drive them from a `random` fired by the same event.
