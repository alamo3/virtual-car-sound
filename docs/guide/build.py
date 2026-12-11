# The Sound Studio user's guide: HTML from the text below, the runtime's catalogue (catalogue.json),
# the studio's own block descriptions (studio/src/blocks.cpp) and the figures (fig/), printed to
# PDF by headless Chrome.   python3 docs/guide/build.py   (build.sh regenerates the data first)
import html, json, os, re, subprocess, sys

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.abspath(os.path.join(here, "..", ".."))
cat = json.load(open(os.path.join(here, "catalogue.json")))

# the studio's descriptions of each block: {"type", "group", "what", "more" "more"...}
src = open(os.path.join(root, "studio", "src", "blocks.cpp")).read()
blocks = {}
for m in re.finditer(r'\{"(\w+)", "([^"]+)", "([^"]+)",\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\}', src):
    more = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(4)))
    blocks[m.group(1)] = {"group": m.group(2), "what": m.group(3), "more": more}

# what every setting does, in words (studio/src/fieldhelp.cpp): {"type", "field", "text" "text"...}
hsrc = open(os.path.join(root, "studio", "src", "fieldhelp.cpp")).read()
fieldhelp = {}
for m in re.finditer(r'\{"(\w+)", "(\w+)",\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\}', hsrc):
    fieldhelp[(m.group(1), m.group(2))] = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(3))).replace('\\"', '"')

e = html.escape
def code(s): return f"<code>{e(s)}</code>"

def field_table(t):
    rows = []
    for f in t["fields"]:
        kind = f["kind"]
        if f["choices"]: kind += ": " + ", ".join(f["choices"].split("|"))
        words = fieldhelp.get((t["type"], f["name"]))
        what = e(words) + (f" <span class='unit'>({e(f['help'])})</span>" if f["help"] and words else "") if words else e(f["help"])
        rows.append(f"<tr><td><code>{e(f['name'])}</code></td><td>{e(kind)}</td><td>{e(f['default'])}</td><td>{what}</td></tr>")
    return ("<table class='fields'><tr><th>field</th><th>kind</th><th>default</th><th>what it does</th></tr>" + "".join(rows) + "</table>")

def block_section(type_list, kind):
    out = []
    for t in type_list:
        if t["type"] == "pulses": continue
        b = blocks.get(t["type"], {})
        ins = (" &middot; inputs: " + ", ".join(code(i) for i in t["inputs"])) if t["inputs"] else ""
        out.append(f"<div class='block'><h4>{e(t['type'])} <span class='what'>&mdash; {e(b.get('what', ''))}</span></h4>"
                   f"<p>{e(b.get('more', t['help']))}</p><p class='small'>{e(t['help'])}{ins}</p>{field_table(t)}</div>")
    return "\n".join(out)

sources = "".join(f"<tr><td><code>{e(s['name'])}</code></td><td>{e(s['help'])}</td></tr>" for s in cat["sources"])
nodes_by_type = {t["type"]: t for t in cat["nodes"]}
groups = [("Sources", ["osc", "stack", "noise", "sample", "loops"]),
          ("Shaping", ["filter", "resonator", "shaper", "delay", "amp", "follow", "space"]),
          ("Combustion: an engine's firings", ["firings", "misfire", "pops", "burst"]),
          ("Out", ["output"])]
block_ref = "".join(f"<h3>{e(g)}</h3>" + block_section([nodes_by_type[x] for x in types], "node") for g, types in groups)
control_ref = block_section(cat["controls"], "control")

def fig(name, caption, width="100%"):
    return f"<figure><img src='fig/{name}' style='width:{width}'><figcaption>{caption}</figcaption></figure>"

# --- diagrams (SVG) ---------------------------------------------------------------------------
def boxes(items, y, h=38, x0=10, gap=14, w=None, fill="#eef3fa", stroke="#2f6db5", spans=None):
    out, x = [], x0
    for i, (label, sub) in enumerate(items):
        bw = w or max(92, 7.2 * max(len(label), len(sub)) + 18)
        out.append(f"<rect x='{x}' y='{y}' width='{bw}' height='{h}' rx='6' fill='{fill}' stroke='{stroke}'/>"
                   f"<text x='{x + bw / 2}' y='{y + 16}' text-anchor='middle' class='b'>{e(label)}</text>"
                   f"<text x='{x + bw / 2}' y='{y + 30}' text-anchor='middle' class='s'>{e(sub)}</text>")
        if spans is not None: spans.append((x, bw))
        if i + 1 < len(items):
            out.append(f"<line x1='{x + bw}' y1='{y + h / 2}' x2='{x + bw + gap}' y2='{y + h / 2}' class='a'/>")
        x += bw + gap
    return "".join(out), x

def svg(body, w, h):
    return (f"<svg viewBox='0 0 {w} {h}' width='100%' xmlns='http://www.w3.org/2000/svg'>"
            "<defs><marker id='ar' markerWidth='8' markerHeight='8' refX='7' refY='4' orient='auto'><path d='M0,0 L8,4 L0,8 z' fill='#2f6db5'/></marker></defs>"
            "<style>.b{font:600 11px sans-serif;fill:#222831}.s{font:9.5px sans-serif;fill:#555}.a{stroke:#2f6db5;stroke-width:1.4;marker-end:url(#ar)}"
            ".t{font:600 10px sans-serif;fill:#2f6db5}</style>" + body + "</svg>")

sp1 = []
row1, _ = boxes(spans=sp1, items=[("the car", "pedal, speed, motor rpm, yaw"), ("gearbox (DCT)", "7 speeds, shifts, limiter"),
                 ("engine state", "rpm, load, overrun, gear..."), ("the patch", "controls, then nodes")], y=22)
row2, _ = boxes([("settle", "eases a drone down"), ("fuel cut", "the limiter's stutter"), ("tires", "scrub, squeal"),
                 ("effects", "chime, launch, shifts"), ("speed mix", "+3 dB at speed"), ("lean", "toward the outside"),
                 ("limiter", "look-ahead, -1 dBFS")], 104, w=96, gap=12)
signal_path = svg("<text x='10' y='14' class='t'>every 256 samples (5.3 ms at 48 kHz): the car read, the gearbox stepped, the patch evaluated</text>" + row1 +
                  f"<path d='M {sp1[-1][0] + sp1[-1][1] / 2} 60 V 84 H 58 V 102' fill='none' class='a'/><text x='{sp1[-1][0] + sp1[-1][1] / 2 + 8}' y='78' class='s'>stereo</text>"
                  "<text x='76' y='98' class='t'>the output stage (soundcore's Engine, as the car runs it)</text>" + row2 +
                  "<text x='10' y='164' class='s'>then the speakers: Open Blue's Android audio, the Pi's ALSA, the studio's sound device, or a WAV (sc_render)</text>", 860, 172)

pipe, _ = boxes([("source", "a number, rpm, load, a knob..."), ("power", "bend it"), ("shape", "a drawn curve"), ("times", "scale"),
                 ("plus", "offset"), ("keep within", "clamp"), ("smooth", "glide")], 20, w=104, gap=12)
expr_pipe = svg("<text x='10' y='12' class='t'>an expression, once a block, in this order (each step is optional), then glided sample by sample</text>" + pipe, 860, 66)

inl, _ = boxes([("firings", "fireHz, the pattern"), ("burble", "misfire"), ("fire", "burst"), ("body + pipes", "lowpass, modes"),
                ("pre, rasp", "gain, asym shaper"), ("boxy, thin", "peak, low shelf"), ("tube", "2.7 ms comb"), ("exhaust", "output")], 26, w=92, gap=10)
inl2, _ = boxes([("bangs", "pops (from burble)"), ("bang", "burst, 0.6 ms")], 84, x0=214, w=104, gap=10, fill="#fbf0f5", stroke="#96557a")
inl3, _ = boxes([("intakeRes", "resonator, rpm x 0.45"), ("intake", "output, on load")], 140, x0=214, w=120, gap=10, fill="#f3f3ea", stroke="#7a7a40")
inline5 = svg("<text x='10' y='14' class='t'>the Inline-5, as wired</text>" + inl + inl2 + inl3 +
              "<path d='M 214 102 C 200 102, 196 64, 214 64' fill='none' stroke='#96557a' stroke-width='1'/>"
              "<text x='440' y='104' class='s'>the bangs join fire into pipes, body and intakeRes</text>"
              "<text x='470' y='160' class='s'>fire and bang ring the intake resonance too</text>", 860, 186)

# --- the text ---------------------------------------------------------------------------------
body = f"""
<section class='cover'>
<h1>Sound Studio</h1>
<p class='sub'>A user's guide to designing your car's sounds &mdash; engines, electric drive sounds, warnings and chimes: the studio, the blocks, and how the sound is made</p>
<p class='small'>For soundcore patches (<code>soundcore/patches/*.json</code>) and the studio that edits them
(<code>studio/</code>). Everything a patch does here, it does in the car.</p>
<div class='toc'>
<ol>
<li>What it is</li><li>Getting started</li><li>The studio, window by window</li><li>How the sound is made</li>
<li>Patches: knobs, controls, nodes</li><li>Expressions: how a field follows the car</li>
<li>Listening closely: solo, mute, bypass, scope, A/B</li><li>Walkthrough: the Inline-5</li>
<li>Beyond engines: electric, synthetic, warning and event sounds</li><li>Recordings: the loops node</li>
<li>Command-line tools</li><li>What's there, and what's missing</li><li>Reference: every block</li>
</ol></div>
</section>

<h2>1. What it is</h2>
<p><b>soundcore</b> is the car's sound engine: one C++ library that reads the car (pedal, speed, the motor's
revs, cornering), runs a virtual gearbox, makes the sound and limits it, every 5.3 ms. The Raspberry Pi's
player, Open Blue on Android and the offline renderer all run the same code. It has four built-in voices
(V8, Hypercar, Turbofan, Warp) and <b>patches</b>: voices written as data, a JSON file describing a graph
of blocks, compiled when it loads. A patch can be any sound the car makes as it's driven: a combustion engine, an
electric motor, a synthetic drive sound, a pedestrian warning, a chime on going into reverse.</p>
<p><b>Sound Studio</b> is the desktop editor for patches: a node graph you wire, an inspector to set every field,
a simulated car to drive, meters, a scope, and tools to listen to one part at a time and compare against a
recording. It plays through soundcore exactly as the car does, so what you hear is what the car plays. A
patch file is the one truth: the studio edits it, the car loads it, a text editor can change it too.</p>

<h2>2. Getting started</h2>
<pre>cmake -S studio -B studio/build &amp;&amp; cmake --build studio/build -j
studio/build/sound_studio soundcore/patches/inline5.json</pre>
<ol>
<li><b>Hear it.</b> The patch plays at once. In <b>Car</b>, press <b>test drive</b> (or <b>T</b>): the car idles,
pulls away, goes hard to 100 km/h, lifts off, brakes to a stop. Or drive yourself: hold <b>W</b> / Up for the pedal,
<b>Space</b> to floor it, <b>S</b> / Down to brake.</li>
<li><b>Look at it.</b> The <b>Graph</b> shows the blocks and their wiring; click one and the <b>Inspector</b> shows
what it is, what it does, and every field.</li>
<li><b>Change it.</b> Drag a number; click a field that follows the car to open its editor; drag a block in from
<b>Blocks</b>. Every change is heard at once and can be undone (Ctrl+Z).</li>
<li><b>Start something new.</b> <b>File &gt; New from template</b> starts an electric motor, a synthetic drive sound, a
pedestrian warning, event sounds or a combustion engine (section 9) &mdash; a copy, unsaved.</li>
<li><b>Keep it.</b> Ctrl+S saves the patch. Ctrl+R renders the standard drive to <code>studio/renders/</code>.
Send the file to the car (<code>patch &lt;file&gt;</code> to the Pi's player) and it plays there.</li>
</ol>

<h2 class='page'>3. The studio, window by window</h2>
{fig("studio_s.png", "The studio with the Inline-5 open. Left: Patch / Controls / Knobs / Blocks. Middle: the graph. Right: the inspector. Bottom: Car / Reference, Meters, Scope, and the status line.")}
<table class='plain'>
<tr><td><b>Graph</b></td><td>The blocks and their wiring. Drag from a block's <code>out</code> to another's input to wire it; drag a
wire's end off to cut it; Delete removes what's selected. <b>+ block</b> or right-click adds a block; Arrange lays it
out afresh. Each card shows its first fields in a line each, and <b>S M B ~</b> (solo, mute, bypass, scope). Hover a card
for what it does.<br>Each input says what it does with what's wired to it. <code>in</code> (a round pin, blue wires) is the sound the block
works on; <code>mod</code> and <code>fm</code> (a triangle pin, orange wires) act on a sound rather than adding to it: an amp's <code>mod</code>
multiplies its <code>in</code> (in &times; gain &times; (bias + mod)), an oscillator's <code>fm</code> bends its pitch. <b>Several wires into one input
are added together</b> &mdash; a mix &mdash; and the card shows it (<code>duck -6 dB + hum (mixed)</code>). To balance them, select the block: the
Inspector's <b>inputs</b> lists every wire with its own level in dB, live as you drag (<b>0</b> puts it back). In the file a wire with a level is
<code>{{"from": "duck", "gain": 0.5}}</code> in place of the id.</td></tr>
<tr><td><b>Inspector</b></td><td>The selected block or control: its description, its id (renaming it rewires everything that uses
it), the listen buttons, and every field. Numbers drag straight into the sound with no recompile. <b>f</b> makes a number
follow the car; a field that follows the car shows what it does in a line &mdash; click it to edit (section 6). <b>#</b> back to
a plain number, <b>x</b> back to the default, <b>{{}}</b> to type JSON.<br><br><b>Graphs and automation, as in FMOD Studio.</b> At the top of a block, its own picture, live: a filter's response (drag the
dot: across the frequency, up and down a peak's or shelf's gain; the wheel its Q), a burst's firing shape (drag its peak or its fall), a
delay's echoes, a shaper's curve, a resonator's partials, an envelope's attack, hold and decay (drag the corners), an LFO's cycle, and a
modulator's last few seconds. Every field's <b>+</b> automates it: <b>+ automation</b> draws a curve over the revs, load, a knob or a
control; <b>+ modulator</b> makes an envelope, an LFO, random or wander, shown right there. An automated field opens as rows, one a
parameter, each a curve; the rows multiply (or add). <b>formula</b> shows the same thing as one expression.</td></tr>
<tr><td><b>Blocks</b></td><td>Every block and control, grouped (sources, shaping, combustion, out, controls), with what each is for. Drag one into the graph to put it there, or click
to add it. Type to find one.</td></tr>
<tr><td><b>Patch</b></td><td>The patch's name, rev range (idle, redline), whether it's an engine (makes its own fuel cuts) and has
gears, its launch effect, and the master stage: trim (gain), clip (a safety soft-clipper), highpass. Its knobs.</td></tr>
<tr><td><b>Controls</b></td><td>The patch's controls (values, LFOs, wanders, envelopes, randoms), in the order they run, each with its live value.</td></tr>
<tr><td><b>Knobs</b></td><td>The patch's knobs, turned live. <b>keep</b> makes a setting its default.</td></tr>
<tr><td><b>Car</b></td><td>How the car is driven: yourself, the standard drive (the one the tests and <code>sc_render</code> use), or
revving in place; <b>test drive</b> runs the app's test drive once over any of them. <b>reverse</b> (R) puts it in reverse. <b>fire</b>
sets off any event in the patch now, as if the car had made it: a start-up, a chime, a shift's bark, without driving to it.
<b>listen to</b> switches to a built-in voice to compare.
Gearshifts, cruise settle, pause, volume.</td></tr>
<tr><td><b>Reference</b></td><td>A recording to A/B against (section 7).</td></tr>
<tr><td><b>Meters</b></td><td>rpm, gear, speed, load, pedal, their last 10 s, the engine's CPU use, and every source and control's value.
For a patch without gears: speed, the motor's rpm and regen instead of the revs and gear.</td></tr>
<tr><td><b>Plot</b></td><td>Values over the last ~11 s, recorded every block as the engine runs: a field's value, any term inside its
expression, its value after any step, a source, a control. Add them with the small chart buttons &mdash; beside each field's name in the
Inspector, on every term and step in the expression editor (which also shows each one's value now), on every value in the Meters &mdash; or
<b>plot every part</b> at the top of an expression editor. Each chart keeps its scale (it only grows to take in new values) so its shape
holds still; <b>fit</b> fits it again. To find which part of an expression does what (the Inline-5's low-pass on the pedal
is fire's attack term), plot every part and drive.</td></tr>
<tr><td><b>Learn</b></td><td>A guided course for beginners (also Help, Learn sound design): 13 lessons, from what a waveform is to
building an engine and working from references. Each lesson loads its own small patch; each step says why, what to do and what to listen
for, ticks itself off when the patch shows it's done, and <b>show me</b> does it for you.</td></tr>
<tr><td><b>Character</b></td><td>The sound in qualities you'd say out loud &mdash; loudness, depth (below 200 Hz), brightness (above 3 kHz), roughness
(how much one firing differs from the next), whine (the strongest single tone over what's around it), crackle (peaks over the level) &mdash;
for the patch now or over a stretch of the standard drive, against the reference, with what's different in words. Under <b>what to turn</b>,
for each quality, the controls that move it most and by how much: measured, not guessed &mdash; a moment after each edit the patch is driven
through the standard drive in the background with every knob and field nudged a step in turn. <b>up</b> / <b>down</b> nudges one. Compare like
with like: a recording revving in place against the patch revving in place, a pull against a pull.</td></tr>
<tr><td><b>Scope</b></td><td>The waveform, the spectrum (with peak hold, or averaged over ~3 s) and a scrolling spectrogram &mdash; of what's
heard, or of one block (<b>~</b>).</td></tr>
</table>
<p>Edits to the file in a text editor are picked up. Saving keeps the file's opening comment block. Every recompile is
crossfaded (section 4), so even rewiring doesn't click.</p>

<h2 class='page'>4. How the sound is made</h2>
{signal_path}
<h3>The car and the gearbox</h3>
<p>The car gives the pedal, the road speed, its motor's revs and how hard it's cornering. An electric car has no gears,
so soundcore runs a virtual 7-speed dual-clutch gearbox (ratios 3.91 to 0.62) and gives the sound the revs a combustion
car would have at that speed in that gear. It shifts on an adaptive schedule (gently when you're gentle, late when you're
hard on it), kicks down when you stamp on the pedal, holds the gear for 2.5 s after a sudden lift, downshifts as you brake,
slips its clutch to launch, bounces off the rev limiter, and idles a little unevenly (faster when cold).</p>
<p>What a patch reads from it is the <b>engine state</b>: <code>rpm</code>, <code>load</code> (the pedal, dipping through each shift's
torque handover), <code>overrun</code> (engine braking, off the pedal), <code>shifting</code>, <code>gear</code>, the speed, and
<b>events</b>: <code>shift</code>, <code>downshift</code>, <code>liftoff</code> (off the pedal after a hard pull), <code>limiter</code>,
<code>cut</code> (each fuel cut), <code>gear</code>. Revving in place sets the gearbox aside: the rev slider sets the revs directly.</p>
<h3>Blocks and samples</h3>
<p>Sound runs at 48,000 samples a second, worked out 256 at a time (a <b>block</b>, 5.3 ms). Once a block, every
<b>control</b> is worked out in order, then every field of every block (each field is an <b>expression</b> of the car: section 6).
Then audio runs sample by sample through the blocks in wiring order, each field gliding from its last value to its new one
across the block so nothing steps. Blocks that don't reach an output aren't run. Each <b>output</b> pans its input into the
stereo mix; the patch's master stage then applies its highpass, soft clip and trim.</p>
<h3>The output stage</h3>
<p>What the patch makes then goes through what every voice gets, in this order:</p>
<ul>
<li><b>settle</b> (cruise settle on): a steady cruise for 4 s eases the sound 8 dB down, stopped idling for 3 s 9 dB, with a
little drift in load and revs; any change brings it straight back. A steady sound is a drone.</li>
<li><b>fuel cut</b>: for voices that aren't engines, the limiter's fuel cut stutters the sound (engines make their own).</li>
<li><b>tires</b>: in hard corners at speed, a scrub, then a squeal.</li>
<li><b>effects</b>: the start-up chime, launches, the hydraulic shift sound when shifting hard, reversing (WAVs from <code>soundcore/effects/</code>).</li>
<li><b>speed mix</b>: from 30 to 120 km/h the sound comes up 3 dB and 2 dB brighter, to stay over road and wind noise.</li>
<li><b>lean</b>: in a corner the sound leans toward the outside.</li>
<li><b>limiter</b>: a look-ahead peak limiter (3 ms) holds every peak under -1 dBFS without clicking. The output is trimmed
to leave headroom: turn the car up, not the patch.</li>
</ul>
<h3>Changing the patch while it plays</h3>
<p>A plain number dragged in the inspector goes straight into the running sound. Anything else recompiles the patch: the
new version is built off the audio thread, run silently for a quarter second in the state the car is in (so its filters,
delays and glides have settled), then crossfaded in over the old one in 60 ms. Solo, mute, bypass and scope carry over.
A patch that doesn't compile says why in the status line (naming the block and field) and the last good one plays on.</p>

<h2>5. Patches: knobs, controls, nodes</h2>
<p>A patch is a JSON file (with <code>//</code> comments): its name and rev range, its master stage, and three lists.</p>
<ul>
<li><b>knobs</b>: named controls you turn by hand (in Knobs, from the phone, or <code>sc_render --knob</code>), each with a default
and a range. Each is a source like the car's. The Inline-5 has <code>rasp</code> and <code>pops</code>.</li>
<li><b>controls</b>: numbers that change, worked out once a block, in order (each can use the ones above it):
<b>value</b> (a named expression), <b>lfo</b>, <b>wander</b>, <b>env</b> (an envelope fired by events), <b>random</b>.</li>
<li><b>nodes</b>: the audio blocks and their wiring (section 12).</li>
</ul>
<h3>Sources</h3>
<p>What an expression can follow, besides knobs and controls:</p>
<table class='fields'><tr><th>source</th><th>what it is</th></tr>{sources}</table>

<h2 class='page'>6. Expressions: how a field follows the car</h2>
<p>Every field of a block is an expression: a number, or something that follows the car. A field that follows the car shows
what it does in one line &mdash; <code>rpm * 0.45, in 300..3200</code> &mdash; and clicking it opens its editor:</p>
{expr_pipe}
<div class='pair'>{fig("expr.png", "The editor for a pops block's chance: overrun x the pops knob x (the crackle envelope x 0.3 + 0.04).")}
{fig("curve.png", "A shape step: load across, the boxy filter's boost up (10 dB off the pedal, 2 dB on it). The green dot is where it is now.")}</div>
<ul>
<li><b>follows</b>: what drives it &mdash; a number, one of the car's sources, a knob, a control, or several combined (multiply, add,
subtract, divide, smallest of, largest of). Each term of a combination is an expression of its own, edited the same way. Its value
now is shown beside it.</li>
<li><b>then</b> the steps, in the order they apply: <b>power</b> (bends a 0..1 value: under 1 it rises fast, over 1 it starts slow),
<b>shape</b> (a curve you draw), <b>times</b>, <b>plus</b>, <b>keep within</b> (never below, never above), <b>smooth</b> (glides
to changes over a time; two times for rising and falling). <b>+ step</b> adds one, <b>x</b> removes one.</li>
</ul>
<p><b>The curve editor.</b> Drag a point to move it (Shift: only up and down), double-click to add one, right-click to remove one;
<b>points</b> lists them to type exactly. Past its end points a curve holds its end values. A <b>f</b> on a plain number starts a flat
line over load at that number, so the sound doesn't change until you shape it. Sliders and curves are heard while you drag.</p>
<p class='small'>In the file, an expression is <code>"load"</code>, <code>{{"src": "rpm", "scale": 0.45, "clamp": [300, 3200]}}</code>,
<code>{{"mul": ["overrun", "pops"]}}</code>, <code>{{"src": "load", "range": [10, 2]}}</code> (a range is a two-point curve over 0..1) or
<code>{{"src": "load", "curve": [[0, 0], [0.5, 0.8], [1, 1]]}}</code>. The editor writes the smallest form that says it.</p>

<h2>7. Listening closely</h2>
{fig("monitor.png", "Solo on body (yellow, SOLO), intake muted (its M lit). Every card has S M B ~.")}
<table class='plain'>
<tr><td><b>S &nbsp;solo</b></td><td>Hear only this block: its signal straight to both speakers, before any output's gain or pan. Solo an output to
hear just that output. Again to hear everything.</td></tr>
<tr><td><b>M &nbsp;mute</b></td><td>This block gives silence, and so does whatever only it feeds. Several can be muted.</td></tr>
<tr><td><b>B &nbsp;bypass</b></td><td>Take this block out: what goes into it comes straight out, as if it weren't there. Only for blocks with an
input to pass on (filters, resonators, shapers, delays, amps, misfire, pops, burst); a source has none &mdash; mute it. The block runs on
underneath, and the switch fades over 10 ms. The card turns orange and says BYPASS.</td></tr>
<tr><td><b>~ &nbsp;scope</b></td><td>The Scope shows this block's signal instead of what's heard. The sound doesn't change.</td></tr>
</table>
<p>The status line says what's on. To find what makes a sound wrong: <b>solo</b> along the chain from the source to the output
and note where it appears; <b>bypass</b> a block to hear the chain without it (the difference is that block's doing);
<b>mute</b> a branch to hear the rest without it.</p>
<h3>A/B against a recording</h3>
{fig("reference.png", "Reference: a recording to flip to (B), levelled to the patch's loudness. On the scope, its average spectrum (orange) over the patch's (blue).")}
<p>In <b>Reference</b>, load a WAV of the real thing. <b>B</b> flips between the patch and it (15 ms crossfade). <b>match loudness</b>
levels it to the patch's last 4 s so you compare sound, not level (<b>trim</b> to taste). On the Scope its average spectrum is
drawn in orange over the patch's averaged spectrum in blue: where blue sits under orange at the top, the patch is duller;
a blue peak orange doesn't have is a resonance the real one hasn't got.</p>

<h2 class='page'>8. Walkthrough: the Inline-5</h2>
{inline5}
<p>An inline-5 fires 2.5 times a revolution, so its firing never quite settles into a tone. Everything you hear is the
firings &mdash; there's no noise layer. The controls first: <code>fireHz</code> = rpm x 5 / 120 (firings a second);
<code>open</code> = 0.75 load + 0.25 rpmN, smoothed (how open the throttle and exhaust are); <code>bark</code> (an envelope on each upshift);
<code>crackle</code> (an envelope on each lift-off, held 0.3-1.5 s by the pops knob, falling over 1 s); <code>drift</code> (a slow wander, for pan).</p>
{fig("chain.png", "The Inline-5 at 3000 rpm on the pedal, stage by stage (each tapped from the running engine).")}
<ol>
<li><b>firings</b> fires 125 times a second at 3000 rpm, each firing its own level in turn (the pattern 1, 0.8, 0.95, 0.7, 0.9: the
firing order's unevenness), wobbling 0.4-1.2 % in time and 10-20 % in level. Its gain follows <code>open</code>, dips 80 % through a
shift's torque cut, and swells 50 % with the bark.</li>
<li><b>burble</b> (misfire) drops some firings off the pedal: overrun x (the pops knob -&gt; 5-30 %).</li>
<li><b>fire</b> (burst) makes each firing a rise and fall: decay 0.10-0.15 / fireHz (as wide as the crank angle between firings), attack
0.002-0.05 / fireHz.</li>
<li><b>bangs</b> (pops) makes some of burble's firings bang off the pedal: overrun x pops x (crackle x 0.3 + 0.04) &mdash; 4 % of firings
on a plain overrun, a lot more just after a hard lift. <b>bang</b> makes each a sharp burst (0.6 ms), 1.8-4.6x louder, added to the firing.</li>
<li><b>pipes</b> (a resonator at 92 Hz with modes at 2.04, 3.1, 4.3, 6.2x) and <b>body</b> (a lowpass at 5-12 kHz with the revs, opened
further by the crackle) give it an exhaust's tone.</li>
<li><b>pre</b> and <b>rasp</b> (an asymmetric shaper, its drive the rasp knob) add harmonics, lopsided like a real exhaust.</li>
<li><b>boxy</b> (+10 dB at 450 Hz off the pedal, +2 on it) and <b>thin</b> (-12 dB below 140 Hz off the pedal, 0 on it) make it hollow and
light off the pedal, full on it.</li>
<li><b>tube</b> (a 2.7 ms delay, feedback 0.3, damped above 2.8 kHz, 20 % in) is a short pipe's comb. <b>exhaust</b> sends it out, drifting a
little left and right.</li>
<li><b>intakeRes</b> (a resonance at rpm x 0.45, 300-3200 Hz) is the intake, heard on load through <b>intake</b>.</li>
</ol>
<h3>Why it goes dull on the pedal</h3>
{fig("burst.png", "One firing's burst at 3000 rpm. On the pedal its attack is 20x longer: a slower rise is a gentler edge, and a gentler edge has less treble.")}
{fig("onoff.png", "The whole exhaust at 3000 rpm. On the pedal (solid blue) it's 10-15 dB down above 3 kHz against off the pedal (orange); with fire's attack held at its off-pedal value (dashed) the treble is all back.")}
<p>The low-pass you hear when you accelerate is <b>fire's attack</b>: 0.002 / fireHz off the pedal (a near-instant edge), 0.05 / fireHz on
it, up to 1.2 ms. A burst that rises over 0.4 ms is a lowpass at about 1 kHz on every firing. Of everything in the patch that follows
load, it's the one that matters: holding the decay, thin or boxy still changes the treble by under 2 dB. To keep the brightness on the
pedal, shorten the attack's top &mdash; in fire's attack, the load range from 0.002..0.05 to 0.002..0.01, or a shape that stays low &mdash; or
make the body filter open with load to match.</p>
<h3>The whine on launch</h3>
<p><b>intakeRes</b> follows the revs (x 0.45), so as they climb on a launch its ring sweeps up through 400-1500 Hz: a whine. A real
intake's resonance hardly moves with the revs. Fix its frequency (a number, 400-600 Hz), or give its frequency a shape that
flattens out, or turn it down (its output's gain).</p>

<h2 class='page'>9. Beyond engines: electric, synthetic, warning and event sounds</h2>
<p>Nothing in a patch has to be an engine. The gearbox runs underneath whatever plays, but a patch reads the car however suits it:</p>
<table class='plain'>
<tr><td><b>One fixed gear</b></td><td>A patch with <code>gears</code> off drives in one gear, the way an electric car does: no shifts, the revs following
speed. <code>engine</code> off leaves the limiter's fuel cut to the output stage.</td></tr>
<tr><td><b>The car's sources</b></td><td><code>kmh</code> and <code>motorHz</code> (the motor's speed, 77 rpm a km/h) for pitch;
<code>power</code> (-1..1: <code>load</code> pushing, <code>-regen</code> slowing) and <code>regen</code> (0..1: off the pedal and slowing) for how hard it's
working either way; <code>reverse</code>; <code>turn</code> (-1..1, + left); <code>moving</code>.</td></tr>
<tr><td><b>The car's events</b></td><td><code>start</code> (the patch starts playing), <code>stop</code> (comes to rest), <code>pullaway</code>
(starts rolling), <code>reverse</code> (goes into reverse), with the gearbox's own (<code>shift</code>, <code>liftoff</code>...). Any of them fires an
<b>env</b>, a <b>random</b> or a <b>sample</b>; the Car window's <b>fire</b> row sets one off by hand.</td></tr>
<tr><td><b>stack</b></td><td>A chord: tones at freq &times; each ratio, each a few detuned voices wide. The layered tone of a drive sound,
a pad, a hum of a motor's orders.</td></tr>
<tr><td><b>follow</b></td><td>How loud something is, as a signal for an amp's mod: one layer moving with another, or (gain -1, the amp's bias 1)
ducking under it.</td></tr>
<tr><td><b>space</b></td><td>A small room (a feedback delay network): size 0.1 a cabin, 1 a room. A touch places a sound in the car or gives a
synthetic tone air.</td></tr>
</table>
<h3>The templates</h3>
<table class='plain'>
<tr><td><b>Electric motor</b></td><td>A stack of the motor's orders (its pitch <code>motorHz</code> &times; a knob, from 115 Hz), through a lowpass
that opens with <code>power</code> and closes a little on <code>regen</code>; a whine six orders up, heard under load and regen; a little cabin.</td></tr>
<tr><td><b>Synthetic drive</b></td><td>A wide saw chord (root, fifth, octave, twelfth; three voices each) rising 0.7 Hz a km/h from 130 Hz and
opening as you push; on regen a softer triangle chord a fourth up comes in and the first steps back; in a space.</td></tr>
<tr><td><b>Pedestrian warning</b></td><td>The rules for quiet cars ask for a sound at low speeds &mdash; up to 20 km/h in UN R138 (Europe and
others), up to 30 km/h in FMVSS 141 (the US) &mdash; with energy in at least two bands between 160 Hz and 5 kHz and a pitch that
rises with speed (R138: at least 0.8 % a km/h). This one is full to 20 km/h and gone by 30, four partials from 260 Hz, rising 1.2 %
a km/h, pulsing twice a second in reverse. A starting point, not a certified sound.</td></tr>
<tr><td><b>Event sounds</b></td><td>No drive sound: a chord that swells and rises a fourth on <code>start</code>, a bell struck going into
<code>reverse</code> (pink noise through a resonator at inharmonic ratios), a low settling tone on <code>stop</code>.</td></tr>
<tr><td><b>Four-cylinder</b></td><td>The firing blocks at their plainest: firings, burble on the overrun, a burst, a pipe, a little rasp, a lowpass
opening with load (section 8 goes much further).</td></tr>
</table>
<p>A drive sound and a warning or chime are best kept as separate patches while designing them, each soloed by itself; one patch can
hold several, each to its own output, to balance one against another.</p>

<h2>10. Recordings: the loops node</h2>
<p>A <b>loops</b> block plays recordings of a real engine, each held at some revs, crossfaded as the revs move (equal power, on log rpm).
Each recording is measured when the patch loads: its true revs (labels are round numbers), its firing period, and for
resynthesis every engine cycle's Fourier series.</p>
<table class='plain'>
<tr><td><b>grains</b></td><td>A grain a firing long started at every firing, taken from the recording as it plays on, snapped to its firings.
<code>formant</code> keeps the recording's resonances in place as the revs move (0.6 is closest to real recordings at other revs).</td></tr>
<tr><td><b>orders</b></td><td>The recording resynthesised: every engine cycle a bank of up to 512 oscillators at the orders of the cycle rate, each
gliding from one cycle's level and phase to the next. <code>steady</code> 1 plays one average cycle (an organ: real engines differ cycle to
cycle); <code>half</code> sets the half orders (the lumpiness).</td></tr>
<tr><td><b>tape</b></td><td>Sped up and slowed down. For layers made at road speeds (<code>rpm</code>: <code>kmh</code>), with <code>follow</code> setting how far the
pitch goes with it.</td></tr>
</table>
<p><code>clean</code> turns down everything in a recording that isn't a steady tone (for EV whines, not combustion: an engine's roughness
lives between its tones). <code>sc_analyze</code> shows what the analysis finds and writes an A/B of a recording against its resyntheses.</p>

<h2>11. Command-line tools</h2>
<table class='plain'>
<tr><td><code>sc_render patch.json out.wav soundcore/effects [--testdrive] [--knob name=value]</code></td><td>A drive to a WAV, with levels per stage.</td></tr>
<tr><td><code>sc_analyze rec.wav 3000 [--ab ab.wav]</code></td><td>A recording's true revs, cycles and orders; an A/B of it against grains and orders.</td></tr>
<tr><td><code>sc_analyze rec.wav --clean 0.8 out.wav</code></td><td>A recording cleaned of what isn't a steady tone.</td></tr>
<tr><td><code>sc_tests soundcore/effects</code></td><td>The engine's tests: every patch is compiled and driven (clean, under the limiter, louder pulling than cruising, fast enough).</td></tr>
<tr><td><code>studio_tests</code></td><td>The studio's document model: every patch round-trips; undo; curves; the expression editor's changes.</td></tr>
<tr><td><code>sound_studio patch.json --no-audio --screenshot shot.png --frames 300</code></td><td>A screenshot; also <code>--mode standard|rev|test</code>, <code>--select</code>,
<code>--solo</code>, <code>--mute</code>, <code>--bypass</code>, <code>--plot</code>, <code>--tap</code>, <code>--reference rec.wav</code>, <code>--show Window</code>, <code>--curve node.field</code>.</td></tr>
</table>
<p class='small'>On the Pi the player takes commands over <code>/tmp/vcs-sound.sock</code>: <code>patch &lt;file.json&gt;</code>, <code>knob &lt;name&gt; &lt;value&gt;</code>,
<code>volume</code>, <code>gearshifts</code>, <code>testdrive start|stop</code>, <code>rev 0..1|off</code>.</p>

<h2 class='page'>12. What's there, and what's missing</h2>
<p>There's enough to build a convincing engine from first principles: firings with their order and unevenness, misfires and bangs,
the burst of each firing, filters, ringing modes, a short pipe (the delay's comb), distortion, ring modulation, noise to shape, tones,
envelopes on events, randomness, and recordings when they're good. What a real engine has that these don't yet do well, the biggest first:</p>
<ol>
<li><b>Each cylinder its own path.</b> In a real exhaust each cylinder's pulse travels a different length of pipe to the collector, and
the pulses interfere there: most of what makes a V8 burble or an inline-5 warble. Today all the firings are one stream (the pattern only
sets their levels). A <b>cylinders</b> block splitting the stream round-robin into one per cylinder, each through its own delay and filter,
would do it.</li>
<li><b>A real pipe.</b> The delay is a comb; an exhaust is a tube with reflections at both ends and losses that depend on frequency. A
<b>pipe</b> block set by length in metres and its open or closed ends would make the exhaust's tone far more natural.</li>
<li><b>The cabin's own colour.</b> <b>space</b> gives a sound a room, but the sound inside a car is coloured by that cabin and the
firewall in particular ways; a short convolution with a measured cabin would place it exactly.</li>
<li><b>Mechanical sounds.</b> Gear whine and turbo whistle can be made now (tones following the revs, with a smooth for spool lag);
valvetrain tick and a blow-off are a burst on a fast firing stream and an envelope on liftoff &mdash; possible, but there are no ready blocks.</li>
</ol>

<h2 class='page'>13. Reference: every block</h2>
<p>A firing stream (out of <b>firings</b>, <b>misfire</b>, <b>pops</b>) is a signal that's 0 but for one sample at each firing, its value the
firing's level: feed it to a <b>burst</b> to hear it. Every expression field takes anything section 6 describes.</p>
{block_ref}
<h3>Controls</h3>
{control_ref}
<p class='small'>Events, for a control's <code>on</code> or a sample's: {", ".join(code(x) for x in cat["events"])}.</p>
"""

css = """
@page { size: A4; margin: 16mm 15mm 18mm 15mm; @bottom-center { content: counter(page); font: 9px sans-serif; color: #888; } }
body { font: 10.2px/1.5 'Noto Sans', 'DejaVu Sans', sans-serif; color: #222831; }
h1 { font-size: 34px; margin: 70px 0 6px; color: #1d3f6e; }
h2 { font-size: 17px; color: #1d3f6e; border-bottom: 2px solid #c9d7ea; padding-bottom: 3px; margin-top: 22px; break-after: avoid; }
h2.page { break-before: page; }
h3 { font-size: 12.5px; color: #2f6db5; margin: 14px 0 4px; break-after: avoid; }
h4 { font-size: 11.5px; margin: 12px 0 2px; break-after: avoid; } h4 .what { font-weight: normal; color: #555; }
p, li { margin: 4px 0; } .small { color: #666; font-size: 9.2px; }
.sub { font-size: 15px; color: #444; } .cover { break-after: page; }
.toc ol { font-size: 12px; line-height: 1.9; }
code { font: 9.3px 'DejaVu Sans Mono', monospace; background: #f1f3f6; padding: 0 2px; border-radius: 2px; }
pre { font: 9.3px 'DejaVu Sans Mono', monospace; background: #f1f3f6; padding: 6px 8px; border-radius: 3px; }
figure { margin: 8px 0 10px; text-align: center; break-inside: avoid; }
figure img { border: 1px solid #dde2e8; border-radius: 3px; }
figcaption { font-size: 9px; color: #666; margin-top: 3px; }
table { border-collapse: collapse; width: 100%; margin: 4px 0 8px; break-inside: auto; }
td, th { vertical-align: top; padding: 3px 6px; text-align: left; }
table.fields th { background: #eef3fa; font-size: 9px; } table.fields td { border-bottom: 1px solid #eceff3; font-size: 9.2px; }
table.fields td:first-child { white-space: nowrap; }
table.plain td { border-bottom: 1px solid #eceff3; } table.plain td:first-child { width: 22%; }
.block { break-inside: avoid; } .pair { display: flex; gap: 10px; } .pair figure { flex: 1; } svg { margin: 6px 0 10px; }
"""

doc = f"<!doctype html><html><head><meta charset='utf-8'><title>Sound Studio: user's guide</title><style>{css}</style></head><body>{body}</body></html>"
out_html = os.path.join(here, "guide.html")
open(out_html, "w").write(doc)
out_pdf = os.path.join(root, "docs", "Sound_Studio_Guide.pdf")
r = subprocess.run(["google-chrome", "--headless=new", "--disable-gpu", "--no-pdf-header-footer", f"--print-to-pdf={out_pdf}",
                    "file://" + out_html], capture_output=True, text=True, timeout=120)
if not os.path.exists(out_pdf):
    print(r.stdout, r.stderr); sys.exit(1)
print("wrote", out_pdf, len(blocks), "block descriptions")
