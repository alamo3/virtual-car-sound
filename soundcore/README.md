# soundcore: the shared native sound engine

One C++ implementation of the car's sound for every host: the Raspberry Pi's player
(`sc_player`), Open Blue (through JNI), and offline rendering. Ported from Open Blue's Kotlin and
checked against it (within 0.2 dB(A) over the standard test drive); the Kotlin copies are gone now.

| file | what |
| --- | --- |
| `src/dsp.h` | the real-time DSP kit (biquads, resonators, PolyBLEP, table sine, noise) |
| `src/dct.*` | the 7-speed dual-clutch gearbox and its control unit; revving in place |
| `src/v8.cpp` `hypercar.cpp` `jet.cpp` `warp.cpp` | the four voices (the V8 is Open Blue's piston V8, which replaced the Flat-6) |
| `src/tires.*` | the tires in hard corners: scrub, then a squeal, from the cornering force (speed x yaw rate) at speed |
| `src/effects.*` | chime, launches, gear engagement, reverse (WAVs from `effects/`) |
| `src/eq.h` | bass, mids and treble (-12 to +12 dB), before the limiter: `eq 3 0 -2` over the socket, `--eq 3,0,-2` on `sc_render`, sliders in `remote.py` |
| `src/patch.*` `src/json.h` | patches: voices as data (a JSON graph), compiled once and rendered with no allocation -- see `patches/README.md` |
| `src/loopset.*` | engine recordings measured for the `loops` node: their true revs, and each engine cycle's orders (for resynthesis) |
| `patches/` | the patches (every one is played through by `sc_tests`) |
| `src/engine.*` | the one entry point: car inputs in, stereo out, per block (plus hill effort, the test drive, the output stage) |
| `tools/player.cpp` | `sc_player`: the engine to an ALSA device, fed over a local socket |
| `tools/sweep.h` | the player's speaker test: a rising tone for a measurement mic (`measure_speakers.py`) |
| `tools/render.cpp` | `sc_render`: a drive to WAV, with levels and speed |
| `tools/loops_from_drive.py` | loops for the `loops` node cut from a recording of a car being driven: follows the revs, sorts on / off the throttle, flattens the sweeps into loops every 500 rpm, writes a patch (`--help`) |
| `tools/import_loop_set.py` | a game's engine loop sets into a patch: by ear from the sets alone, or (`--car`, with the sets' settings files) the way the game puts them together (`--help`) |
| `tools/analyze.cpp` | `sc_analyze`: what the `loops` node finds in a recording, and an A/B WAV of the recording against its resyntheses |
| `tests/test_core.cpp` | `sc_tests` |

    cmake -S soundcore -B soundcore/build && cmake --build soundcore/build
    soundcore/build/sc_tests soundcore/effects
    soundcore/build/sc_render hypercar out.wav soundcore/effects
    soundcore/build/sc_render soundcore/patches/inline5.json out.wav soundcore/effects --knob rasp=0.8
    soundcore/build/sc_analyze sounds/extracted/bsk_hyundai_ioniq5_n/500ss_on_3000.wav 3000 --ab ab.wav [--at 4000]
    soundcore/build/sc_analyze some_loop.wav --clean 0.8 cleaned.wav

On the Pi, `sudo ./install_service.sh --native-sound` builds it and runs `main.py
--native-sound`: Python reads the car and serves the phone, and sends each reading and setting
change to `sc_player` (`native_sound.py`). The player loads ready-made WAVs from `effects/`.
The Pi needs no speech service or additional packages for playback.

### Drive realism on the Pi

The Pi's native player starts with Drive realism enabled. In OpenBlue
(`~/open-blue-android`, branch `staging-changes`), open Sound, turn on
**Use car data from the Pi**, and connect to a Pi running the updated native
player. In **Raspberry Pi sound**, open **Adjust drive settings** to see the
seven sliders. Turn off **Drive realism** to compare the previous mix without
losing the slider positions. Older Pi versions omit these controls. Settings persist
on the Pi. The existing Quieter when cruising switch still controls cruise relief.
The studio and other library hosts retain the original mix until they opt in
with `engine.setDriveMix(sc::DriveMix{})`.

| Control | Default | What changes |
| --- | ---: | --- |
| Battery load | 80% | Gently adjusts sustained voice load using signed battery current, leaving DCT shift decisions alone |
| Pedal response | 65% | Briefly opens upper harmonics on a quick press and softens them on release |
| Cabin acoustics | 60% | Broad cut around 230 Hz, softer top end, narrower low frequencies and two quiet early reflections |
| Progressive cruise | 100% | Replaces the timed cruise drop with gradual attenuation, strongest above 720 Hz. Zero restores the old behavior |
| Regeneration | 85% | Blends battery current into patches' existing deceleration estimate and adds a winding tone to Turbofan |
| Voice level matching | 100% | Applies measured trims by sound name. Unknown sounds get no trim |
| Mechanical detail | 45% | Adds short, quiet engagement, torque reversal and stop pulses |

These are initial tuning values for a warm soundbar. They have not been measured
in the vehicle. Battery current is a proxy for effort. The existing OBD convention
assumes positive discharge and negative regeneration. Confirm polarity against a
drive log before tuning. The Pi socket alone uses flag bits 2–7 for BMS sample
age (zero means unavailable, otherwise subtract one and multiply by 25 ms).
The audio engine reduces confidence after one second and falls back to pedal
and deceleration by 1.5 seconds. Phone telemetry and polling rates are unchanged.

For the local socket use `mix off` or `mix 0.80 0.65 0.60 1.00 0.85 1.00 0.45`.
The numbers follow the table order. For a simulated drive from the repo root:

    soundcore/build/sc_render turbofan /tmp/drive.wav soundcore/effects --realism

The standard renderer has no BMS data. To recalibrate after editing sounds, build
`sc_render`, run `python3 soundcore/tools/measure_levels.py > /tmp/voice_trims.h`
with FFmpeg available, review the results, then copy the table to
`soundcore/src/voice_trims.h` and rebuild. The script measures the 52-second
drive without event clips at 80% volume, targets −17 LUFS, and limits boosts
to 3 dB or less for headroom. It cannot bring every quiet recording to target.

### Gear shifts, launches and spoken updates

The native engine prefers `cabin_*.wav` for shifts and launches. The older files
copied by `sync_effects.sh` remain fallbacks for hosts without those clips.
Upshifts have a short actuator tick followed by clutch engagement. Downshifts
have a rising tone and a softer catch, including a quiet catch when coasting.
Pedal position and gear adjust playback level and timing. Single-speed voices
stay single-speed. [Isolated effects](../demos/shift-launch.wav) and
[Hypercar on a simulated drive](../demos/hypercar-shifts.mp3).

The Pi player queues [spoken status messages](../demos/announcements.wav)
for download, build, ready and failure. It lowers the drive mix during speech.
To regenerate the assets on a development machine, run these from the repo root.

    python3 soundcore/tools/cabin_cues.py   # startup and reverse, needs NumPy
    python3 soundcore/tools/cabin_drive.py  # shifts and launches, needs NumPy

To regenerate speech as well, install Piper and FFmpeg on the development
machine. Keep the model and its JSON file outside the repo. Only the four
rendered `say_*.wav` files are needed by the player.

    python3 -m piper.download_voices en_US-lessac-high --data-dir /tmp/voices
    python3 soundcore/tools/cabin_drive.py --voice /tmp/voices/en_US-lessac-high.onnx

### Turbofan

[Turbofan](../demos/turbofan.mp3) is a continuous electric drive sound.
Road speed sets the main pitch. Pedal pressure brings in a paired turbine
tone that lingers on lift, with a short breath of air during changes in load.
A smooth harmonic swell comes in as the pedal passes halfway. Turbofan skips
virtual gear changes and launch impacts.

### Cabin cues and Pi startup

The greeting plays once on the first active block if stationary and off the pedal.
The reverse cue follows the existing reverse detection from signed motor speed.
It repeats while backing up and fades out when the reverse signal clears.
Listen to [both cues with Ion](../demos/cabin-cues.wav).

Existing service installations that use `VCS_ARGS` with `--native-sound` or
`--data-only` skip network checks in the pre-start script. The background updater
checks after 15 seconds and retries every minute when offline. The Python audio
service retains its pre-start check.

The installer and the background updater build only `sc_player`. To check every sound's level
and speed on the Pi itself, run `./install_service.sh test` (slow, and not needed for playback).

Run `./install_service.sh boot` on the Pi to see Linux boot timing, service
dependencies and journal times since boot. Compare the service start, car link,
ALSA device opening and first live player report. The last is sampled every
250 ms and does not measure when sound reaches the seat.

### Electric voices and Pi response

In native mode the phone offers five synthesized EV patches.
Flux has a pedal-driven FM rotor, a slower turbine rush and a separate braking tone.
Aurora opens a suspended chord under load and changes harmony on lift.
Vortex brings in a lower rotor as speed rises, with turbine resonance and a pressure
release on lift. Adjust the rotors, turbine and pressure knobs in the studio.
Solstice layers strings, rotating harmonics and resonant glass tones. Its glass,
choir and width knobs control the texture and stereo reflections.
Ion keeps the turbine from Vortex with clean sine tones that move independently. All five use
estimated regen from deceleration and pedal position. The patches need no recordings.
Installed packs with matching names take precedence over the bundled versions.

The Python launcher requests four 256-frame periods (21.3 ms capacity at 48 kHz).
Check the player's startup log for the actual device settings. If playback breaks
up or the underrun count rises, set `VCS_SAFE_BUFFER=1` in
`/etc/default/virtual-car-sound` and restart the service to request the original
three 512-frame periods. Both settings use 10 ms pedal attack and 18 ms release
time constants. Buffer capacity excludes telemetry and downstream audio delays.

**Sound packs: patches on the Pi.** `tools/make_pack.py pack.vcspack.zip soundcore/patches/*_game.json ...`
puts patches and the recordings they use into one zip. Get it to the Pi -- `scp` it into
`~/virtual-car-sound/inbox/`, or copy it to the top of a USB stick and plug that in -- and the
running engine (`main.py --native-sound`) unpacks it into `packs/` within a few seconds, checks
each patch (it parses, its recordings are there) and adds the good ones to the sounds the phone
lists; Open Blue's Sound screen shows them under Raspberry Pi, "Sound on the Pi's speaker". One
that fails is left in the inbox as `*.failed` with a `.txt` saying why (`packs.py` has the rest).

Open Blue builds `src/` into `libsoundcore_jni.so` from its own copy in
`app/src/main/cpp/soundcore` (with `soundcore_jni.cpp` and `SoundCore.kt` as the bridge). This
directory is the one to edit; `./sync_to_app.sh [path/to/open-blue-android]` copies it over.

Player socket (`/tmp/vcs-sound.sock`, UNIX datagrams): the 10-byte car-data packet of
`ble_control.py`, or a text command: `sound v8|hypercar|turbofan|warp` (`flat6` still means the V8), `patch <file.json>`, `knob <name> <value>`, `volume 0..1`,
`gearshifts 0|1`, `testdrive start|stop`, `rev 0..1|off`, `cue update|build|ready|problem`.

## The desktop remote

`remote.py` (project root) controls the Pi from a computer: the sound, volume, bass / mids / treble,
drive realism, test drive and revving, plus the engine's log. It can also restart the engine or reboot
the Pi (for rebooting, run `sudo ./install_service.sh` on the Pi once). `python remote.py --ssh omar@PI` connects
over Wi-Fi through SSH (`remote_relay.py` on the Pi; no extra port is opened), `--bluetooth` as the phone
does. It remembers the last one used.

Its **Car debug** tab sends requests through the OBD adapter on the Pi, between the engine's own reads, or
through one plugged into the computer. Scan a module's ids, watch the ones that answer, record a drive
and let `discover.py analyze` find the bytes that follow the speed or pedal. Only reading services are
sent, and never to the brakes, airbags, steering or driver assistance (`obd_debug.py`).
