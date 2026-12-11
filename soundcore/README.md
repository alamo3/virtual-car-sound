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
| `src/effects.*` | chime, launches, the hard-shift sound, reverse (WAVs from `effects/`) |
| `src/patch.*` `src/json.h` | patches: voices as data (a JSON graph), compiled once and rendered with no allocation -- see `patches/README.md` |
| `src/loopset.*` | engine recordings measured for the `loops` node: their true revs, and each engine cycle's orders (for resynthesis) |
| `patches/` | the patches (every one is played through by `sc_tests`) |
| `src/engine.*` | the one entry point: car inputs in, stereo out, per block (plus hill effort, the test drive, the output stage) |
| `tools/player.cpp` | `sc_player`: the engine to an ALSA device, fed over a local socket |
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
change to `sc_player` (`native_sound.py`). `effects/` is copied from Open Blue's assets by
`sync_effects.sh` -- run it after changing them there.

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
`gearshifts 0|1`, `testdrive start|stop`, `rev 0..1|off`.
