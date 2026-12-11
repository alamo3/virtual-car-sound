# Sound Studio

The user's guide -- the studio, every block, and how the sound is made -- is
[`docs/Sound_Studio_Guide.pdf`](../docs/Sound_Studio_Guide.pdf) (`docs/guide/build.sh` rebuilds it).

Designs patches (`soundcore/patches/*.json`, the format in `soundcore/patches/README.md`) and
plays them as you edit, through the car's own engine: the same gearbox, output stage and limiter
the Pi and the app run, fed by a simulated car.

Any car sound, not only an engine's: **File > New from template** starts an electric motor, a
synthetic drive sound, a pedestrian warning (AVAS), event sounds (start-up, reverse, stop) or a
combustion engine (`soundcore/patches/templates/`). A patch without `gears` drives in one fixed
gear, as an electric car does, and the Meters then read speed, the motor and regen.

    cmake -S studio -B studio/build && cmake --build studio/build -j
    studio/build/sound_studio [patch.json]          # inline5.json if none is given

The first build fetches Dear ImGui (docking), imnodes, miniaudio and GLFW's headers (it links
the system's GLFW if there is one, else builds it). Sound goes through whatever miniaudio finds
(PipeWire / PulseAudio / ALSA), loaded at run time.

## Windows

| window | what |
| --- | --- |
| Graph | the audio nodes and their wiring. Right-click to add a node (or duplicate / delete the one under the mouse); drag from a node's `out` to an input to wire it; drag a wire's end off to cut it, or Ctrl+click it; Delete removes what's selected. Arrange lays it out afresh. Each input says what it does: the sound itself (`in`, a round pin, blue wires) or something that acts on it (`mod` scales the sound, `fm` bends an oscillator's pitch: a triangle pin, orange wires). Several wires into one input are added together -- a mix -- and the card says so (`duck + hum (mixed)`); hover an input for more. The Inspector lists each input and what's wired to it, each wire with its own level (dB, live as you drag; **0** puts it back) -- how to balance a mix into one input. |
| Inspector | the selected node or control, field by field. A `loops` node lists its recordings (pick a WAV from the patch's folder or the project's `sounds/`, the revs it was made at, its gain) with the revs each is really at and what the analysis found. Plain numbers drag live, straight into the playing sound with no recompile, so no click. **f** makes a field follow the car (it opens the expression editor, below); **#** back to a plain number, **x** back to the default, **{}** to type the JSON instead. Each block's description is at the top; hover a field's name for what it does. A resonator's or stack's `ratios` and `levels` show as one table of **partials**, a row each: its ratio, the pitch it makes now (freq x ratio, while it's heard), its level (with dB against the loudest); **+ partial** adds the next one up. Renaming an id rewires everything that uses it. **Graphs and automation, as FMOD Studio does it.** At the top of a block, its own picture, live: a filter's response (drag the dot: across sets the frequency, up and down a peak's or shelf's gain; the wheel its Q), a burst's or pulses' firing shape (drag its peak or its fall: attack, decay), a delay's echoes, a shaper's curve (drag up and down: drive), a resonator's or stack's partials at their pitches now, an envelope's attack / hold / decay (drag the corners), an LFO's cycle, and a modulator's last few seconds. A field that's automated is dragged by scaling its curve. Every field's **+** automates it: **+ automation** draws a curve over one of the car's values, a knob or a control (a number becomes the curve, flat where it was: shape it from there); **+ modulator** makes an envelope (fired by events), an LFO, random or wander, its shape and settings right there. **+ volume envelope (ADSR)** (on any block with a level) gives a sound a synth-style amp envelope in one click: an ADSR on its gain, silent until it opens, opened by the pedal to start (change it to events or another gate under gain). An automated field opens as rows, one a parameter, each a curve with where it is now; rows multiply (or add: the menu at the top); a row of several values shows as a formula to open. **formula** shows the same thing as one expression (the old editor). It's the patch's JSON underneath either way. |
| Blocks | every block (node) and control, grouped, with what it's for. Drag one into the graph to put it there, or click it to add it. Hover for more; type to find one (whine, distortion, pipe...). The graph's **+ block** button and right-click menu add them too. |
| Patch | the rev range, engine / gears, trim, clip, highpass; the knobs (name, default, range) |
| Controls | the patch's values, LFOs, wanders, envelopes and randoms, in order, each with its live value |
| Knobs | the patch's knobs, turned live. **keep** makes a setting its default. |
| Car | drive it yourself (W / Up to drive, Space to floor it, S / Down to brake, cornering), the standard drive (the one `sc_render` and the tests use), rev in place, or **hold steady**: a speed, revs and load set on sliders (or presets: idle, cruise, pull, lift, redline; arrow keys nudge revs and load) and kept there, to listen to one state for as long as you like -- the revs exact, or **revs from the gearbox** to let it pick the gear for the speed and load as on the road. No cruise settle while held. **test drive** (or T) runs the app's test drive once over any of them -- idle, pull away through a left bend, hard to 100 km/h, off the pedal through a right bend (the tires squealing), brake to a stop, idle -- its stages lit as it goes, then hands back (driving yourself, stopped part-way, you take the car over at the speed it's at); **again** loops it. **reverse** (or R) puts it in reverse. **fire** sets off any event in the patch now, as if the car had made it -- a start-up, a chime into reverse, a shift's bark -- to hear it without driving to it. **listen to** switches to a built-in sound to compare with. |
| Meters | rpm, gear, speed, load, pedal, the last 10 s (for a patch without gears: speed, the motor's rpm, load, regen, pedal); every source, knob and control's value |
| Plot | values over the last ~11 s, recorded every block (5.3 ms) as the engine runs: a field, any term inside its expression, its value after any step, a source or a control. The small chart buttons add them: beside each field's name in the Inspector, on every term and step in the expression editor (with its value now), and on every value in the Meters; **plot every part** plots a whole expression at once. Each gets its own chart with its range and value now; a chart's scale only grows, so its shape holds still (**fit** / **fit all** fit it again to what's on screen) (or **one chart**, each scaled to its own range, to see what moves with what); hover a chart for that moment's values. |
| Learn | a guided course for beginners (also Help, Learn sound design): 13 lessons from what a waveform is (a waveform explorer: each wave drawn with its harmonics, click to hear it) through pitch, filters, envelopes, modulation, noise, distortion, layering, an engine from firings and pipes, an electric motor, space, to working from references. Each lesson loads its own small patch (asking first if yours has unsaved changes); each step says why, what to do and what to listen for, ticks itself off when the patch shows it's done (however you did it), and **show me** does it for you. `--learn 2.6` opens lesson 2, step 6. |
| Assistant | ask for a change in words ("it pulses near the redline, fix it", "add an intake roar under hard pulls"): a language model of your choice, through OpenRouter, works on the open patch. It can't hear, so it works from measurements: it reads the patch, looks blocks up, and listens in four ways -- **measure** (held at set revs and load: level, spectrum by octave, the strongest tones, how the level throbs, the Character qualities), **timeline** (the standard drive or a rev sweep as a table, a row every few seconds: revs, load, gear, level, octave bands, the strongest tone, and any field's value over time), **waveform** (one engine cycle's shape, from the output or any block) and, for models that see images, **look** (a spectrogram of the drive with the revs and level drawn on it), and for models that hear, **listen** (a clip of up to 15 s, mono 16 kHz, of the patch held, swept or through a stretch of the drive, one block soloed, or the loaded reference recording; for character, checked against the numbers) -- soloing or muting blocks to find where something comes from. It changes the patch with small edits (each request's edits one undo step each), measures again, and says what it did and what to listen for. Conversations are saved as they go (`~/.config/sound-studio/sessions/`): pick one from the list at the top to read it or carry on. **settings**: your OpenRouter key (or `OPENROUTER_API_KEY`), the model (**choose from the list**: those that can call tools, with prices), your standing rules (sent with every request), a cap on steps. Saved to `~/.config/sound-studio/assistant.json`, readable only by you. Requests go out through the system's `curl`; the key is passed in a private temporary file, never on a command line. The patch and the measurements are sent to OpenRouter and the model's provider; no audio is. |
| Character | the sound in qualities you'd say out loud -- loudness, depth (below 200 Hz), brightness (above 3 kHz), roughness (how much one firing differs from the next), whine (the strongest single tone over what's around it), crackle (peaks over the level) -- for the patch as you hear it now (the last 4 s) or over a stretch of the standard drive, against the reference (all of it, or the 4 s playing) with what's different in words. **what to turn**: for each quality, the controls that move it most and by how much, **measured**: a moment after each edit, the patch is driven through the standard drive in the background with every knob and field nudged a step in turn (~2 s). **up** / **down** nudges one (a knob 15 % of its range, a field x1.25 or / 1.25; Ctrl+Z undoes it). Against a reference, each quality that differs opens on the way to go. Compare like with like: a reference revving in place against the patch in rev in place, a pull against a pull. |
| Scope | the waveform, the spectrum (with peak hold, or **averages**: the last ~3 s) and a scrolling spectrogram. With a reference loaded, its average spectrum is drawn over the patch's (orange against blue). |
| Reference | a recording to compare with. **B** (or the A / B buttons) flips between the patch and it, looped; **match loudness** levels it to the patch's last 4 s so you hear the difference in sound, not level (**trim** to taste). The slider seeks in it. |

## Listening closely

Every node has **S M B ~** in its title (and **solo / mute / bypass / scope** in the Inspector):

- **S** solo: hear only that node, straight to both speakers before any output's gain or pan (solo
  an output to hear just that output). Again to hear everything. The title turns yellow.
- **M** mute: the node gives silence, and so does whatever only it feeds. Several can be muted.
- **B** bypass: take the node out -- what goes in comes straight out, as if it weren't there (it
  runs on underneath; the switch fades over 10 ms). Only for nodes with an input to pass on: a
  source has none (mute it). The title turns orange and says BYPASS.
- **~** scope: the Scope shows that node's signal instead of what's heard; the sound doesn't change.

They carry over every edit and recompile, and the status line says what's on. To find what makes a
sound wrong: solo down the chain from the source to the output until it appears, or mute nodes one
at a time until it goes; then A/B against a recording of the real thing.

## Expressions, without typing them

A field that follows the car shows what it does in a line (`rpm * 0.45, in 300..3200`); click it
to edit it:

- **follows**: what it's driven by -- a number, one of the car's values (rpm, load, kmh...), a knob,
  a control, or several combined (multiply, add, subtract, divide, smallest of, largest of), each
  term edited the same way. Its value now is beside it.
- **then** the steps, in the order they apply: **power** (bend it), **shape** (a curve you draw),
  **times**, **plus**, **keep within**, **smooth** (glide, or a different time up and down).
  **+ step** adds one, **x** takes one off. Sliders change the sound as you drag.

**shape** is the curve editor: the input across, the output up. Drag a point to move it (Shift: up
and down only), double-click to add one, right-click to remove one; **points** lists them to type
exactly. A green dot shows where the input is now. Past its end points a curve holds its end values.
A `"range"` shows as its two points and stays a range until a third is added.

Every edit is compiled and heard at once, the new version crossfaded in over the old (60 ms, after
running it for a quarter second where the car is, so its filters and delays have settled) -- adding,
removing or rewiring a node doesn't click. A patch that doesn't compile says why in the status line,
naming the node and field, and the last good one carries on playing. Ctrl+Z / Ctrl+Shift+Z undo
and redo; Ctrl+S saves; Ctrl+R renders the standard drive to `studio/renders/<patch>.wav`. Edit
a patch in a text editor and the studio picks the change up (unless it has unsaved edits of its
own).

Saving keeps a patch's opening `//` comment block but not comments inside it (the studio asks
first). Notes on a node can go in its `"comment"` field.

    studio/build/studio_tests      # the document model: every patch round-trips, undo / redo; curves
    studio/build/sound_studio --no-audio --mode standard --screenshot shot.png --frames 300
    # also: --solo node  --mute node / --bypass node (repeatable)  --tap node  --reference rec.wav [--listen-ref]
    #       --select node  --show Reference (a window's tab to the front)  --curve node.field (its expression editor open)
    #       --mode standard|rev|test (test: the test drive, again and again)
    #       --plot node:fire.attack/0#curve   (a value to plot; fire.attack* for every part of a field)
