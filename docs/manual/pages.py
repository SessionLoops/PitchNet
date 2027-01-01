# Content of the PitchNet Reference Manual.
# Each page body is an HTML fragment. [[fig:file|caption]] inserts a screenshot
# from images/ when that file exists.

VERSION = "1.1.1"

def ico(name, alt=""):
    return f'<span class="ico"><img src="images/icons/btn-{name}.png" alt="{alt}"></span>'

# Numbered regions of the main window (x, y in % of images/main-window.jpg).
WINDOW_REGIONS = [
    ("Transport Toolbar", "toolbar.html#transport", 21.5, 3.6),
    ("Edit Tools", "edit-tools.html", 49.5, 3.6),
    ("Scale Selector", "correct-pitch.html#scale", 76.6, 3.6),
    ("Correct Pitch Macro", "correct-pitch.html#macro", 83.7, 3.6),
    ("Live Audition", "toolbar.html#audition", 87.3, 3.6),
    ("Undo / Redo", "toolbar.html#undo", 92.5, 3.6),
    ("Parameters Panel button", "parameters.html", 97.2, 3.6),
    ("Timeline", "piano-roll.html#timeline", 12.0, 14.7),
    ("Loop Bar", "piano-roll.html#loop", 40.0, 17.0),
    ("Piano Keys", "piano-roll.html#keys", 1.5, 40.0),
    ("Note Canvas", "piano-roll.html#canvas", 40.0, 55.0),
    ("Blob Height slider", "piano-roll.html#view-controls", 92.0, 70.5),
    ("Vertical Zoom slider", "piano-roll.html#view-controls", 92.0, 84.3),
    ("Vertical Auto-Zoom", "piano-roll.html#view-controls", 92.0, 91.9),
    ("Horizontal Zoom slider", "piano-roll.html#view-controls", 82.5, 96.2),
    ("Overview toggle", "piano-roll.html#overview", 97.2, 96.2),
    ("Vertical Scroll Bar", "piano-roll.html#view-controls", 99.4, 52.0),
]

def window_guide():
    pins = "".join(
        f'<a class="pin" href="{href}" style="left:{x}%;top:{y}%" title="{n}. {label}">{n}</a>'
        for n, (label, href, x, y) in enumerate(WINDOW_REGIONS, 1))
    legend = "".join(f'<li><a href="{href}">{label}</a></li>' for label, href, _, _ in WINDOW_REGIONS)
    return (f'<div class="guide"><img src="images/main-window.jpg" alt="The PitchNet main window">{pins}</div>'
            f'<p style="font-size:13.5px;color:#5d6470">Click a number to go to the page about that part of the window.</p>'
            f'<ol class="legend">{legend}</ol>')

PAGES = []
def page(slug, title, body):
    PAGES.append({"slug": slug, "title": title, "body": body})

# ---------------------------------------------------------------- Home
page("index", "PitchNet Reference Manual", f"""
<div class="hero"><img src="images/icon-128.png" alt="">
<div><h2>PitchNet {VERSION} Reference Manual</h2>
<p>PitchNet is a free, open-source pitch editor for vocals and instruments. It finds the notes in a recording,
shows them in a piano roll, and lets you change their pitch, timing, level and tone &mdash; with an instant preview
through a neural vocoder or a classic DSP engine. It runs as a standalone app and as a VST3, AU and AAX plug-in with ARA.</p></div></div>

<div class="quick">
<a href="getting-started.html">Getting Started</a>
<a href="tutorial-first-edit.html">Your first edit</a>
<a href="shortcuts.html">Keyboard shortcuts</a>
<a href="troubleshooting.html">FAQ &amp; Troubleshooting</a>
<a href="https://github.com/SessionLoops/PitchNet/issues">Report a problem</a>
<a href="search.html">Search the manual</a>
</div>

<h2>Guide to the PitchNet Window</h2>
<p>This is the PitchNet main window. Each numbered part links to its own page in this manual.</p>
{window_guide()}

<div class="note"><b>Help in the app:</b> hover over any button in PitchNet to see its name and shortcut.
The <a href="menus.html">menus</a> also show the shortcut for each command.</div>

<h2>PitchNet Reference Guide</h2>
<div class="cards">
<div class="card"><h3>Using PitchNet</h3><ul>
<li><a href="getting-started.html">Getting Started</a></li>
<li><a href="tutorial-first-edit.html">Tutorial: your first vocal edit</a></li>
<li><a href="projects.html">Opening, saving and exporting</a></li>
<li><a href="plugin.html">Using the plug-in (ARA and capture)</a></li>
<li><a href="ai-access.html">AI apps (MCP)</a></li></ul></div>
<div class="card"><h3>The PitchNet window</h3><ul>
<li><a href="menus.html">Menu Bar</a></li>
<li><a href="toolbar.html">Toolbar</a></li>
<li><a href="edit-tools.html">Edit Tools</a></li>
<li><a href="piano-roll.html">Piano Roll</a></li>
<li><a href="parameters.html">Parameters Panel</a></li>
<li><a href="tracks.html">Tracks Panel</a></li></ul></div>
<div class="card"><h3>Editing notes</h3><ul>
<li><a href="note-handles.html">Note Handles</a></li>
<li><a href="correct-pitch.html">Correct Pitch, Scales and Restore</a></li>
<li><a href="pitch-drawing.html">Drawing pitch curves</a></li>
<li><a href="timing.html">Timing edits</a></li>
<li><a href="breaths-sibilance.html">Breaths and sibilants</a></li></ul></div>
<div class="card"><h3>Analysis and sound</h3><ul>
<li><a href="analysis.html">How analysis works</a></li>
<li><a href="polyphonic.html">Polyphonic editing</a></li>
<li><a href="rendering.html">Rendering engines</a></li>
<li><a href="chord-track.html">Chord Track</a></li>
<li><a href="midi.html">MIDI reference and export</a></li></ul></div>
<div class="card"><h3>Customizing</h3><ul>
<li><a href="settings.html">Settings</a></li>
<li><a href="preferences.html">Preferences and shortcut sets</a></li>
<li><a href="shortcuts.html">Keyboard shortcuts</a></li>
<li><a href="mouse.html">Mouse and trackpad</a></li>
<li><a href="languages.html">Languages</a></li></ul></div>
<div class="card"><h3>Index, Glossary and More</h3><ul>
<li><a href="glossary.html">Glossary of terms</a></li>
<li><a href="troubleshooting.html">FAQ and error messages</a></li>
<li><a href="building.html">Building from source</a></li>
<li><a href="credits.html">Credits and license</a></li></ul></div>
</div>
""")

# ---------------------------------------------------------------- Getting started
page("getting-started", "Getting Started", """
<p>This page covers installing PitchNet, what happens the first time you open a recording, and the basic
idea behind editing in PitchNet.</p>

<h2>Installing</h2>
<p>Download PitchNet from <a href="https://sessionloops.com/pitchnet#downloads">sessionloops.com/pitchnet</a>.
The download contains:</p>
<ul>
<li><b>PitchNet</b> &ndash; the standalone app.</li>
<li><b>PitchNet plug-in</b> &ndash; VST3 and AU (macOS), VST3 (Windows) and, in builds made with the AAX SDK, AAX. The plug-in supports
<a href="plugin.html">ARA</a> in hosts such as Studio One, Cubase and Logic Pro.</li>
</ul>
<p>The neural models PitchNet needs are installed with the app. Nothing has to be downloaded on first launch.</p>

<h3>System requirements</h3>
<table>
<tr><th>Platform</th><th>Notes</th></tr>
<tr><td>macOS</td><td>Apple Silicon or Intel. AI Resynthesis and analysis use CoreML (Neural Engine / GPU) when available.</td></tr>
<tr><td>Windows</td><td>64-bit. GPU acceleration through DirectML (most GPUs) or CUDA (NVIDIA builds). The CPU always works.</td></tr>
<tr><td>Linux</td><td>Build from source (<a href="building.html">see Building</a>). ALSA audio.</td></tr>
</table>

<h2>The basic idea</h2>
<p>PitchNet works in four steps, most of which happen on their own:</p>
<ol>
<li><b>Open</b> an audio file (WAV, MP3, FLAC, AIFF, OGG or M4A) with <kbd>Cmd</kbd>+<kbd>O</kbd>, or drag it onto the window.</li>
<li><b>Analysis</b> runs automatically. PitchNet detects the pitch of every frame, decides whether the input is a voice or
several instruments, and splits the audio into <a href="glossary.html#note">notes</a>. The notes appear as coloured
&ldquo;blobs&rdquo; in the <a href="piano-roll.html">piano roll</a>, with the detected pitch curve drawn through them.</li>
<li><b>Edit</b> the notes: drag them up or down, change their length and position, shape their pitch curve, or correct a whole passage at
once with <a href="correct-pitch.html">Correct Pitch</a>.</li>
<li><b>Listen and export.</b> Every edit is re-rendered in the background, so pressing <kbd>Space</kbd> plays the result straight away.
When you are happy, <a href="projects.html#export">export</a> the audio or the notes as MIDI, or save a project to keep working later.</li>
</ol>

<div class="tip"><b>Tip:</b> Nothing you do changes your original audio file. Edits live in the PitchNet project
(or in your DAW session when you use the plug-in), and every edit can be undone or restored per note.</div>

<h2>What next?</h2>
<ul>
<li>Follow the <a href="tutorial-first-edit.html">first-edit tutorial</a>.</li>
<li>Learn the window with the <a href="index.html">annotated window guide</a>.</li>
<li>Learn the <a href="shortcuts.html">keyboard shortcuts</a> &ndash; especially <kbd>1</kbd>&ndash;<kbd>4</kbd> for the edit tools.</li>
</ul>
""")

# ---------------------------------------------------------------- Tutorial
page("tutorial-first-edit", "Tutorial: Your First Vocal Edit", f"""
<p>This tutorial tunes a few notes of a sung phrase, adjusts one note's timing, and exports the result.
It takes about five minutes. Any dry (unprocessed) mono vocal recording works.</p>

<h2>1. Open the recording</h2>
<p>Choose <b>File &rsaquo; Open</b> (<kbd>Cmd</kbd>+<kbd>O</kbd>) and pick the file, or drag the file onto the PitchNet window.
A progress bar shows <i>Loading audio&hellip;</i>, <i>Analyzing audio&hellip;</i> and <i>Detecting notes&hellip;</i>.
When it finishes, the notes appear in the piano roll.</p>
[[fig:main-window.jpg|A vocal after analysis: each note is a blob, the white line is the detected pitch.]]

<h2>2. Look around</h2>
<ul>
<li>Press <kbd>Space</kbd> to play, <kbd>Space</kbd> again to pause. <kbd>Home</kbd> returns to the start.</li>
<li>Scroll with the mouse wheel or trackpad; hold <kbd>Shift</kbd> to scroll sideways.</li>
<li>Zoom with <kbd>Cmd</kbd> + scroll, or scroll over the <a href="piano-roll.html#keys">piano keys</a> (vertical) or the
<a href="piano-roll.html#timeline">timeline</a> (horizontal). Click the {ico('autozoom')} <b>Vertical Auto-Zoom</b> button to fit the notes.</li>
</ul>

<h2>3. Tune a note</h2>
<ol>
<li>Make sure the {ico('select')} <b>Main Tool</b> is active (press <kbd>1</kbd>).</li>
<li>Click a note that sounds flat or sharp. The <b>Note</b> and <b>Cent</b> fields in the toolbar show how far it is from the nearest semitone.</li>
<li>Double-click the note. It snaps to its pitch centre (the nearest semitone, or the nearest scale note &ndash; see
<a href="parameters.html#pitch">Double Click Snap</a>).</li>
<li>Or drag the note up or down. With <b>Drag Snap</b> on it moves in semitones; hold <kbd>Option</kbd> while dragging to move freely.</li>
</ol>

<h2>4. Tune a whole phrase</h2>
<ol>
<li>Drag a box around several notes in an empty part of the canvas, or press <kbd>Cmd</kbd>+<kbd>A</kbd> to select all.</li>
<li>Click {ico('quantize')} <b>Correct Pitch Macro</b> in the toolbar.</li>
<li>Set <b>Pitch Center</b> (how far each note moves toward its target, 0&ndash;100&nbsp;%) and <b>Pitch Drift</b> (how much of the slow
wandering inside each note is straightened). Turn on <b>Snap to Scale</b> to aim for the notes of the current scale. Click <b>OK</b>.</li>
</ol>

<h2>5. Fix the timing of one note</h2>
<ol>
<li>Press <kbd>4</kbd> for the {ico('timing')} <b>Timing Tool</b>.</li>
<li>Drag the start or end of a note to move it, or drag the boundary between two notes. Consonants keep their length; the vowel is stretched.</li>
</ol>

<h2>6. Compare and export</h2>
<ul>
<li>Hover over a note and click the {ico('reset')} <b>Restore Original</b> button to undo just that note's pitch, timing, formant or level edits.</li>
<li>Choose <b>File &rsaquo; Export Audio&hellip;</b> (<kbd>Cmd</kbd>+<kbd>E</kbd>) to write a WAV, FLAC, AIFF or OGG file.</li>
<li>Choose <b>File &rsaquo; Save Project</b> (<kbd>Cmd</kbd>+<kbd>S</kbd>) to keep your edits in a <code>.pitchnet</code> project.</li>
</ul>
""")

# ---------------------------------------------------------------- Menus
page("menus", "Menu Bar", """
<p>On macOS the menus are in the system menu bar; on Windows and Linux they are at the top of the window.
In the plug-in, the same commands are reached from the editor's toolbar and right-click menus.</p>

<h2 id="pitchnet">PitchNet menu (macOS)</h2>
<table><tr><th>Command</th><th>Shortcut</th><th>What it does</th></tr>
<tr><td>About PitchNet</td><td></td><td>Version, credits and third-party notices.</td></tr>
<tr><td>Settings&hellip;</td><td><kbd>Cmd</kbd>+<kbd>,</kbd></td><td>Opens <a href="settings.html">Settings</a> (standalone app only).</td></tr>
<tr><td>Quit PitchNet</td><td><kbd>Cmd</kbd>+<kbd>Q</kbd></td><td>Asks to save unsaved changes, then quits.</td></tr>
</table>

<h2 id="file">File menu</h2>
<table><tr><th>Command</th><th>Shortcut</th><th>What it does</th></tr>
<tr><td>Open</td><td><kbd>Cmd</kbd>+<kbd>O</kbd></td><td>Opens an audio file (WAV, MP3, FLAC, AIFF, OGG, M4A) or a PitchNet project (<code>.pitchnet</code>). See <a href="projects.html">Opening, saving and exporting</a>.</td></tr>
<tr><td>Recent Files</td><td></td><td>The files you opened most recently. Shows <i>No Recent Files</i> when the list is empty.</td></tr>
<tr><td>Save Project</td><td><kbd>Cmd</kbd>+<kbd>S</kbd></td><td>Saves the edits, analysis and settings to a <code>.pitchnet</code> project.</td></tr>
<tr><td>Save Project As&hellip;</td><td><kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>S</kbd></td><td>Saves the project to a new file.</td></tr>
<tr><td>Export Audio&hellip;</td><td><kbd>Cmd</kbd>+<kbd>E</kbd></td><td>Renders the edited audio to a file. See <a href="projects.html#export">Export Settings</a>.</td></tr>
<tr><td>Export MIDI&hellip;</td><td></td><td>Writes the notes as a Standard MIDI File.</td></tr>
<tr><td>Settings / About / Quit</td><td></td><td>On Windows and Linux these are in the File menu.</td></tr>
</table>

<h2 id="edit">Edit menu</h2>
<table><tr><th>Command</th><th>Shortcut</th><th>What it does</th></tr>
<tr><td>Undo</td><td><kbd>Cmd</kbd>+<kbd>Z</kbd></td><td>Undoes the last edit. Every edit can be undone.</td></tr>
<tr><td>Redo</td><td><kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>Z</kbd> or <kbd>Cmd</kbd>+<kbd>Y</kbd></td><td>Redoes the last undone edit.</td></tr>
<tr><td>Cut / Copy / Paste</td><td><kbd>Cmd</kbd>+<kbd>X</kbd> / <kbd>C</kbd> / <kbd>V</kbd></td><td>For <a href="polyphonic.html">polyphonic</a> takes: cuts or copies the selected notes, and pastes them at the playhead.</td></tr>
<tr><td>Select All</td><td><kbd>Cmd</kbd>+<kbd>A</kbd></td><td>Selects every note.</td></tr>
<tr><td>Fourier Pitch Filter&hellip;</td><td></td><td>Smooths or isolates parts of the pitch curve. See <a href="correct-pitch.html#fourier">Fourier Pitch Filter</a>.</td></tr>
</table>

<h2 id="view">View commands</h2>
<p>These commands have shortcuts but no menu item:</p>
<table><tr><th>Command</th><th>Shortcut</th><th>What it does</th></tr>
<tr><td>Show Delta Pitch</td><td><kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>D</kbd></td><td>Shows or hides the delta pitch curve (the pitch detail on top of the note's base pitch).</td></tr>
<tr><td>Show Base Pitch</td><td><kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>B</kbd></td><td>Shows or hides the base pitch curve (the smooth line the notes form).</td></tr>
</table>
""")

# ---------------------------------------------------------------- Toolbar
page("toolbar", "Toolbar", f"""
<p>The toolbar runs along the top of the window. From left to right it holds the transport controls, the edit tools,
the selection fields, the scale selector and the action buttons.</p>
[[fig:toolbar.png|The PitchNet toolbar.]]

<h2 id="transport">Transport</h2>
<table><tr><th></th><th>Button</th><th>Shortcut</th><th>What it does</th></tr>
<tr><td>{ico('stop')}</td><td>Stop</td><td><kbd>Esc</kbd></td><td>Stops playback.</td></tr>
<tr><td>{ico('play')}</td><td>Play / Pause</td><td><kbd>Space</kbd></td><td>Plays from the playhead, or pauses. The button shows Pause while playing.</td></tr>
<tr><td>{ico('cycle')}</td><td>Loop</td><td></td><td>Repeats the range set in the <a href="piano-roll.html#loop">loop bar</a>.</td></tr>
<tr><td>{ico('scroll')}</td><td>Follow (Auto Scroll)</td><td></td><td>Keeps the playhead in view while playing.</td></tr>
<tr><td>{ico('record')}</td><td>Capture</td><td></td><td>Plug-in only, in hosts without ARA: records the track's audio into PitchNet. See <a href="plugin.html#capture">Capture</a>.</td></tr>
</table>
<p><kbd>Home</kbd> moves the playhead to the start and <kbd>End</kbd> to the end. Clicking in the
<a href="piano-roll.html#timeline">timeline</a> moves the playhead.</p>

<h2 id="tools">Edit tools</h2>
<table><tr><th></th><th>Tool</th><th>Shortcut</th></tr>
<tr><td>{ico('select')}</td><td><a href="edit-tools.html#main">Main Tool</a></td><td><kbd>1</kbd></td></tr>
<tr><td>{ico('split')}</td><td><a href="edit-tools.html#split">Note Separation Tool</a></td><td><kbd>2</kbd></td></tr>
<tr><td>{ico('drawing')}</td><td><a href="edit-tools.html#drawing">Pitch Drawing Tool</a></td><td><kbd>3</kbd></td></tr>
<tr><td>{ico('timing')}</td><td><a href="edit-tools.html#timing">Timing Tool</a></td><td><kbd>4</kbd></td></tr>
</table>

<h2 id="selection">Selection fields</h2>
<p>When notes are selected, the toolbar shows three fields for them:</p>
<ul>
<li><b>Note</b> &ndash; the pitch of the selected notes. Drag it, type a note name (<code>E4</code>), or type <code>+2</code> / <code>-1</code> to transpose them all by semitones.</li>
<li><b>Cent</b> &ndash; cents from the nearest semitone. Drag or type a value; every selected note moves by the same amount.</li>
<li><b>Level</b> &ndash; the level of the selected notes in dB. Drag it, or double-click for 0&nbsp;dB.</li>
</ul>
<p>For <a href="polyphonic.html">polyphonic</a> takes these fields replace the edit tools, next to a <b>Note Assignment Mode</b> button.
In Note Assignment Mode the toolbar shows a two-handle slider: <b>Note threshold</b> (how likely a sound must be to count as a note) and <b>Candidates</b>
(which other possible notes are shown). Double-click either handle to reset it.</p>

<h2 id="scale">Scale selector</h2>
<p>Shows the current key and scale (for example <b>C Major</b>). Click it to choose a root and mode. The scale is used by
<b>Drag Snap</b>, <b>Double Click Snap</b> and <b>Correct Pitch</b>, and its notes are highlighted in the piano roll.
See <a href="correct-pitch.html#scale">Scales</a>.</p>

<h2 id="actions">Action buttons</h2>
<table><tr><th></th><th>Button</th><th>What it does</th></tr>
<tr id="macro"><td>{ico('quantize')}</td><td>Correct Pitch Macro</td><td>Opens <a href="correct-pitch.html#macro">Correct Pitch</a> for the selected notes (or all notes).</td></tr>
<tr id="audition"><td>{ico('audition')}</td><td>Live Audition On/Off</td><td>When on, you hear a note while you drag it.</td></tr>
<tr id="undo"><td>{ico('undo')} {ico('redo')}</td><td>Undo / Redo</td><td><kbd>Cmd</kbd>+<kbd>Z</kbd> / <kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>Z</kbd>.</td></tr>
<tr id="help"><td><span class="ico"><img src="images/icons/btn-help.png" alt=""></span></td><td>Online Manual</td><td>Opens this manual in your web browser.</td></tr>
<tr><td>{ico('side')}</td><td>Parameters</td><td>Shows or hides the <a href="parameters.html">Parameters panel</a> on the right.</td></tr>
<tr><td>{ico('tracks')}</td><td>Tracks</td><td>Shows or hides the <a href="tracks.html">Tracks panel</a> on the left (when the project has tracks).</td></tr>
<tr><td>{ico('region')}</td><td>Clip / Track mode</td><td>ARA plug-in only. <b>Clip mode</b> shows the selected clip's source; <b>Track mode</b> shows every clip on the track.</td></tr>
</table>
""")

# ---------------------------------------------------------------- Edit tools
page("edit-tools", "Edit Tools", f"""
<p>PitchNet has four edit tools. Choose one in the toolbar or press its number key. You can also right-click the
canvas to switch tools from the menu.</p>

<h2 id="main">{ico('select')} Main Tool <kbd>1</kbd></h2>
<p>The tool you will use most. It selects notes and changes their pitch and level.</p>
<ul>
<li><b>Click</b> a note to select it; <b>drag</b> a box in an empty area to select several. <kbd>Cmd</kbd>-click adds a note to, or removes it from, the selection; <kbd>Cmd</kbd>-drag adds a box to it.</li>
<li><b>Drag</b> a note up or down to change its pitch. Dragging a selected note moves every selected note.
With <a href="parameters.html#pitch">Drag Snap</a> on, notes move in semitones (or scale steps); hold <kbd>Option</kbd> to move freely.</li>
<li><b>Double-click</b> a note to snap it to its pitch centre (see <a href="parameters.html#pitch">Double Click Snap</a>).</li>
<li>Hovering over a note shows its <a href="note-handles.html">note handles</a> for drift, modulation, slopes, level, formant and sibilant balance.</li>
<li>Hovering over a note shows two small buttons: {ico('preview')} <b>Context Audition</b> plays the note with a little audio around it, and
{ico('reset')} <b>Restore Original</b> opens the <a href="correct-pitch.html#restore">restore menu</a>.</li>
<li>Drag a <a href="breaths-sibilance.html#breath-notes">breath note</a> up or down to change its level; double-click it to reset.</li>
</ul>

<h2 id="split">{ico('split')} Note Separation Tool <kbd>2</kbd></h2>
<p>Splits and joins notes.</p>
<ul>
<li><b>Click</b> inside a note to split it in two at that point.</li>
<li><b>Click</b> on the boundary where two notes meet to merge them into one note.</li>
</ul>
<p>Splitting and merging do not change the pitch you hear, even in the middle of a glide; after a split each half keeps its part of a slope, and a merge runs one slope from the first note's Left Slope to the second note's Right Slope.
Undo restores the notes and their neighbours.</p>
<p>Use it when the analysis joined two sung syllables into one note, or split one long note in two.</p>

<h2 id="drawing">{ico('drawing')} Pitch Drawing Tool <kbd>3</kbd></h2>
<p>Draws a new pitch curve over the existing one. See <a href="pitch-drawing.html">Drawing pitch curves</a> for the full workflow.</p>
<ul>
<li><b>Click</b> to place anchor points; the new curve runs smoothly between them.</li>
<li>A panel asks <i>Apply new pitch curve?</i> Click the tick to apply or the cross to cancel. Cancelling puts the curve back exactly as it was.</li>
</ul>

<h2 id="timing">{ico('timing')} Timing Tool <kbd>4</kbd></h2>
<p>Moves and stretches notes in time. See <a href="timing.html">Timing edits</a>.</p>
<ul>
<li>Drag the start or end of a note, or the boundary between two notes.</li>
<li>Select several notes to move their boundaries together.</li>
<li>Stretching holds the vowel: consonants keep their recorded length and move with the note.</li>
</ul>
""")

# ---------------------------------------------------------------- Piano roll
page("piano-roll", "Piano Roll", f"""
<p>The piano roll is the main editing area. Time runs from left to right and pitch from bottom to top.</p>
[[fig:main-window.jpg|The piano roll with an analysed vocal (a phrase from the vocadito dataset).]]

<h2 id="timeline">Timeline</h2>
<p>The ruler at the top shows time in minutes and seconds, or in bars and beats when the timeline is in
<b>Beats</b> mode (<a href="parameters.html#time">Parameters &rsaquo; Time</a>).</p>
<ul>
<li>Click in the timeline to move the playhead.</li>
<li>Scroll over the timeline to zoom in or out horizontally.</li>
<li>Click and drag with the middle mouse button anywhere in the timeline or canvas to scrub (or to move the view, if <a href="preferences.html#mouse">Preferences</a> makes it the hand tool).</li>
</ul>

<h2 id="loop">Loop bar</h2>
<p>The strip below the timeline sets the loop range. Drag in it to set the range, and drag its ends to adjust it.
Turn on {ico('cycle')} <b>Loop</b> in the toolbar to repeat the range during playback.</p>

<h2 id="keys">Piano keys</h2>
<p>The note names down the left side, from C1 at the bottom to C7 at the top. Rows of notes that are in the current <a href="correct-pitch.html#scale">scale</a>
are shaded lighter. Scroll over the keys to zoom vertically.</p>

<h2 id="canvas">Note canvas</h2>
<p>Each <b>note</b> is drawn as a blob. Its height follows the loudness of the audio, its colour helps tell neighbouring
notes apart, and its vertical position is the note's pitch. The faint waveform behind the notes shows the whole recording.</p>
<ul>
<li>The <b>pitch curve</b> (white line) is the detected pitch, after your edits. It is left out over breaths and sibilants, which play the original recording.</li>
<li><b>Hatched</b> parts of a note are breaths or sibilants (&ldquo;s&rdquo;, &ldquo;sh&rdquo;, &ldquo;t&rdquo;&hellip;). See <a href="breaths-sibilance.html">Breaths and sibilants</a>.</li>
<li>When a <a href="midi.html#reference">MIDI reference</a> is loaded, its notes are drawn as flat blocks behind the blobs.</li>
<li>The <a href="chord-track.html">Chord Track</a> can be shown above the notes.</li>
</ul>

<h2 id="view-controls">View controls</h2>
<p>The floating controls at the bottom right of the piano roll change the view:</p>
<table><tr><th></th><th>Control</th><th>What it does</th></tr>
<tr><td></td><td>Blob Height</td><td>The short vertical slider. Makes note blobs taller or flatter. Double-click to reset.</td></tr>
<tr><td></td><td>Vertical Zoom</td><td>The tall vertical slider. Changes how many semitones fit on screen.</td></tr>
<tr><td>{ico('autozoom')}</td><td>Vertical Auto-Zoom</td><td>Zooms and scrolls so all notes fit vertically.</td></tr>
<tr><td></td><td>Horizontal Zoom</td><td>The horizontal slider. Changes how much time fits on screen.</td></tr>
<tr><td>{ico('thumbnail')}</td><td>Overview</td><td>Shows or hides the overview strip.</td></tr>
</table>
<p>In the standalone app, the <b>AI</b> button at the bottom left, next to the piano keys, opens <b>AI Access</b>. See <a href="ai-access.html">AI apps (MCP)</a>.</p>

<h3>Scrolling and zooming</h3>
<table><tr><th>Do this</th><th>To</th></tr>
<tr><td>Scroll wheel / two-finger swipe</td><td>Scroll up, down, left and right</td></tr>
<tr><td><kbd>Shift</kbd> + scroll</td><td>Scroll sideways with a vertical wheel</td></tr>
<tr><td><kbd>Cmd</kbd> + scroll</td><td>Zoom horizontally (time) around the pointer</td></tr>
<tr><td><kbd>Shift</kbd>+<kbd>Cmd</kbd> + scroll</td><td>Zoom vertically (pitch) around the pointer</td></tr>
<tr><td>Scroll over the piano keys</td><td>Zoom vertically</td></tr>
<tr><td>Scroll over the timeline</td><td>Zoom horizontally</td></tr>
<tr><td>Pinch on a trackpad</td><td>Zoom horizontally</td></tr>
<tr><td><kbd>Cmd</kbd> + drag, with no note selected</td><td>Zoom: drag sideways for time, up or down for pitch</td></tr>
<tr><td><kbd>Option</kbd> + drag in an empty area</td><td>Pan the view (not while a note is under the pointer or any note is selected)</td></tr>
</table>
<p>These are the defaults. Which modifier each wheel action takes, whether the wheel zooms over the keys and timeline, and the zoom direction
can be changed in <a href="preferences.html#mouse">Preferences</a>.</p>

<h2 id="overview">Overview</h2>
<p>The overview at the bottom of the window shows the whole recording in miniature, with the visible part outlined.
Drag the outline to move through the recording, or drag its edges to zoom.</p>

<h2 id="context-menu">Right-click menu</h2>
<p>Right-clicking the canvas opens a menu to switch tools (Select, Split, Drawing, Timing) and to <b>Select All</b>.
Right-clicking a note selects it (if it was not selected) and offers <a href="correct-pitch.html#restore">Restore Original</a>.
For polyphonic takes the menu has <b>Cut</b>, <b>Copy</b>, <b>Delete</b> (or <b>Resume</b>), <b>Paste</b>, <b>Select All</b> and a <b>Restore Original</b> submenu;
in <a href="polyphonic.html#assignment">Note Assignment Mode</a> it has <b>Deactivate Notes</b> and <b>Select All</b>.</p>
""")

# ---------------------------------------------------------------- Note handles
page("note-handles", "Note Handles", f"""
<p>When you hover over a note with the <a href="edit-tools.html#main">Main Tool</a>, small handles appear
around it. Each handle changes one aspect of the note. Drag a handle up or down; double-click it to reset it.
Hover over a handle to see its name and current value.</p>
[[fig:note-handles.jpg|A note with its handles. Above it: Pitch Drift, Pitch Modulation and Fine Pitch; below it: Sibilant Balance, Amplitude and Formant Shift, then Context Audition and Restore Original.]]
<p>The three handles <b>above</b> the note are, from left to right, <b>Pitch Drift</b>, <b>Pitch Modulation</b> and <b>Fine Pitch</b>.
The three <b>below</b> it are <b>Sibilant Balance</b>, <b>Amplitude</b> and <b>Formant Shift</b>. Under them are the
{ico('preview')} Context Audition and {ico('reset')} Restore Original buttons.</p>

<table>
<tr><th></th><th>Handle</th><th>What it changes</th><th>Double-click</th></tr>
<tr><td><img src="images/icons/cent.png" alt="" width="16"></td><td><b>Fine Pitch</b> (cents)</td><td>Moves the whole note by cents, like dragging the note itself.</td><td>Puts the note back on its nearest semitone.</td></tr>
<tr><td><img src="images/icons/drift.png" alt="" width="16"></td><td><b>Pitch Drift</b></td><td>Scales the slow wandering of pitch within the note. Down straightens the note; up exaggerates the drift.</td><td>Resets.</td></tr>
<tr><td><img src="images/icons/vibrato.png" alt="" width="16"></td><td><b>Pitch Modulation</b></td><td>Scales the fast movement in the pitch curve &ndash; mostly vibrato. Down flattens vibrato; up deepens it.</td><td>Resets.</td></tr>
<tr><td><img src="images/icons/ltilt.png" alt="" width="16"> <img src="images/icons/rtilt.png" alt="" width="16"></td><td><b>Left Slope</b> / <b>Right Slope</b></td><td>Tilts the pitch at the start or end of the note &ndash; useful for scoops into a note and falls at its end. Hold <kbd>Option</kbd> while the handles show: Pitch Drift and Fine Pitch change to Left Slope and Right Slope, each on the side of the note it bends; Pitch Modulation stays in the middle. The handles do not change during a drag.</td><td>Resets.</td></tr>
<tr><td><img src="images/icons/amplitude.png" alt="" width="16"></td><td><b>Amplitude</b></td><td>The note's level in dB.</td><td>0&nbsp;dB.</td></tr>
<tr><td><img src="images/icons/formant.png" alt="" width="16"></td><td><b>Formant Shift</b></td><td>Moves the formants (the tone colour of the voice) up or down without changing the pitch. Higher sounds smaller and brighter; lower sounds bigger and darker.</td><td>Resets.</td></tr>
<tr><td><img src="images/icons/sibilant.png" alt="" width="16"></td><td><b>Sibilant Balance</b></td><td>Turns down the note's sibilants (hatched frames), or the rest of the note. See <a href="breaths-sibilance.html#sibilant-balance">Sibilant Balance</a>.</td><td>Mutes the sibilants (&minus;100&nbsp;%); again restores them (0&nbsp;%).</td></tr>
</table>

<div class="note"><b>Smooth edges:</b> a change made with Pitch Drift or the slopes eases into the neighbouring note over about 80&nbsp;ms
instead of stopping at the note's edge. An unedited neighbour stays as it is, two edited notes meet halfway, and next to a voiced gap the edit eases back to the original pitch.
Vibrato and drift further inside the note are kept.</div>

<div class="tip"><b>Tip:</b> To change these values for several notes at once, select them and use
<a href="correct-pitch.html#macro">Correct Pitch</a> (pitch centre and drift), the <b>Level</b> field in the
<a href="toolbar.html#selection">toolbar</a>, or the global <a href="parameters.html#rendering">Formant</a> control.</div>
""")

# ---------------------------------------------------------------- Pitch drawing
page("pitch-drawing", "Drawing Pitch Curves", f"""
<p>The {ico('drawing')} <b>Pitch Drawing Tool</b> (<kbd>3</kbd>) replaces part of a pitch curve with one you draw.
Use it for things the note handles cannot do: a custom scoop, a specific fall-off, or repairing a glitch in the detected pitch.</p>

<h2>Drawing a curve</h2>
<ol>
<li>Press <kbd>3</kbd>.</li>
<li>Click where the new curve should start. Each further click adds an anchor point. The new line is drawn between the points with a smooth
(&ldquo;smootherstep&rdquo;) transition, flat at each anchor.</li>
<li>Drag an anchor to move it. The preview updates as you drag, and you hear the result.</li>
<li>Click the tick in the <i>Apply new pitch curve?</i> panel to keep it, or the cross to discard it.</li>
</ol>
<p>While points are being placed, the line is dashed over breaths and sibilants: those frames keep the original recording.</p>
<p>Applying a drawing moves each note's pitch only as far as the drawing changed its curve. A note you redraw completely takes the pitch you drew;
a note you only partly redraw moves part of the way; a note you drew over at the same pitch, or barely touched, keeps its pitch.</p>

<div class="note"><b>Note:</b> Applying a drawing is one undo step. Cancelling restores the previous curves exactly, including the
pitch of frames between notes.</div>

<h2 id="fourier">Fourier Pitch Filter</h2>
<p><b>Edit &rsaquo; Fourier Pitch Filter&hellip;</b> filters the pitch curve of the selected notes in the frequency domain.
Set <b>Highpass (Hz)</b> to remove slow pitch movement (drift), and <b>Lowpass (Hz)</b> to remove fast movement (jitter and vibrato).
For example, a lowpass of a few Hz smooths a shaky note while keeping its overall shape.</p>
""")

# ---------------------------------------------------------------- Timing
page("timing", "Timing Edits", f"""
<p>The {ico('timing')} <b>Timing Tool</b> (<kbd>4</kbd>) changes when notes start and end.</p>

<h2>Moving and stretching</h2>
<ul>
<li><b>Drag a note's start or end</b> to make it longer or shorter.</li>
<li><b>Drag the boundary between two notes</b> to move it: one note gets longer and the other shorter.</li>
<li><b>Select notes</b> first to move all their boundaries together; their distances are kept.</li>
<li>A boundary next to a rest can approach the next note, but never cross it.</li>
</ul>

<h2 id="vowel">Consonants keep their length</h2>
<p>When a note is stretched or squeezed, PitchNet holds the vowel: the consonant at the start of the note keeps its
recorded length and moves with the note, and the vowel takes up the change. Breaths and sibilants inside the note
play the original recording, copied from where they were recorded. This keeps words intelligible even after large timing changes.</p>

<h2 id="snap">Snapping</h2>
<p>With <b>Drag Snap</b> on in <a href="parameters.html#time">Parameters &rsaquo; Time</a> (Beats mode), the boundary you grab snaps to the grid.
When you move a note's start, it is the <i>vowel onset</i> that lands on the grid, not the consonant &ndash; so the
note sounds on the beat. Hold <kbd>Option</kbd> to invert snapping while dragging.</p>
""")

# ---------------------------------------------------------------- Correct pitch / scale / restore
page("correct-pitch", "Correct Pitch, Scales and Restore", f"""
<h2 id="macro">{ico('quantize')} Correct Pitch Macro</h2>
<p>Corrects many notes at once. Select the notes (or none for all notes) and click <b>Correct Pitch Macro</b> in the toolbar.</p>
[[fig:correct-pitch.jpg|The Correct Pitch panel opens under its toolbar button.]]
<table><tr><th>Setting</th><th>What it does</th></tr>
<tr><td><b>Pitch Center</b> (0&ndash;100&nbsp;%)</td><td>How far each note's average pitch moves toward its target note. 100&nbsp;% puts it exactly on the note;
lower values keep some of the original intonation.</td></tr>
<tr><td><b>Pitch Drift</b> (0&ndash;100&nbsp;%)</td><td>How much of the slow pitch wandering inside each note is removed. Vibrato is kept.</td></tr>
<tr><td><b>Snap to Scale</b></td><td>When on, the targets are the notes of the current scale; when off, the nearest semitone.</td></tr>
</table>
<p>The macro is one undo step, and each note can still be edited or restored afterwards.</p>

<h2 id="scale">Scales</h2>
<p>Click the scale selector in the toolbar (it shows, for example, <b>C Major</b>) to choose a <b>Root</b> and a <b>Mode</b>:</p>
<p>Major, Minor, Harmonic Minor, Melodic Minor, Dorian, Phrygian, Phrygian Dominant, Lydian, Mixolydian, Locrian,
Major Pentatonic, Minor Pentatonic, Blues and Whole Tone.</p>
<p>After analysis PitchNet detects the key and sets the scale to it, as a starting point you can change. In the standalone app, a key written in the
audio file's name is used instead of detection (see <a href="analysis.html#filename">Key and tempo from the file name</a>).</p>
<p>In the plug-in with ARA, <b>Use Project Key</b> follows the key set in the host.</p>
<p>The scale is used by:</p>
<ul>
<li><b>Drag Snap</b> set to <i>Scale</i> &ndash; notes move in scale steps.</li>
<li><b>Double Click Snap</b> set to <i>Scale</i> &ndash; double-clicking a note moves it to the nearest scale note.</li>
<li><b>Correct Pitch</b> with <b>Snap to Scale</b>.</li>
</ul>
<p>Set Drag Snap and Double Click Snap in <a href="parameters.html#pitch">Parameters &rsaquo; Pitch</a>.</p>

<h2 id="restore">{ico('reset')} Restore Original</h2>
<p>Hover over a note and click the Restore Original button, or right-click the note. The menu restores one kind of edit
for the note (or for all selected notes):</p>
<ul>
<li><b>Pitch</b> &ndash; pitch, drift, modulation, slopes and drawn curves.</li>
<li><b>Formant</b> &ndash; the formant shift.</li>
<li><b>Timing</b> &ndash; the note's position and length.</li>
<li><b>Amplitude</b> &ndash; the level and sibilant balance.</li>
<li><b>All Edits</b> &ndash; everything above.</li>
</ul>

<h2 id="fourier">Fourier Pitch Filter</h2>
<p>See <a href="pitch-drawing.html#fourier">Drawing pitch curves &rsaquo; Fourier Pitch Filter</a>.</p>
""")

# ---------------------------------------------------------------- Breaths
page("breaths-sibilance", "Breaths and Sibilants", """
<p>PitchNet labels every frame of a vocal as <b>sibilance</b>, <b>breath</b> or neither, and treats each kind differently
so that edits sound natural.</p>

<h2>What you see</h2>
<ul>
<li>Inside a note, sibilant and breath frames are <b>hatched</b>, and the pitch curve is left out over them.</li>
<li>Every breath between notes is drawn as its own <b>breath note</b>.</li>
<li>Turn the display on or off with <b>Show Breaths &amp; Sibilance</b> in <a href="parameters.html#ui">Parameters &rsaquo; UI</a>.</li>
</ul>

<h2>What happens to them</h2>
<ul>
<li><b>Consonants join the note they lead into.</b> The &ldquo;s&rdquo; in &ldquo;sun&rdquo; belongs to the note &ldquo;sun&rdquo;, so moving the note moves the consonant too.
A word-final consonant before a pause stays with its note.</li>
<li><b>Breaths stay out of notes.</b></li>
<li><b>Breaths and sibilants keep the original recording</b> when notes are retuned. They carry no pitch to correct, so they are not resynthesised &ndash; they come back bit-identical.</li>
<li><b>Stretching a note holds its vowel</b> &ndash; see <a href="timing.html#vowel">Timing edits</a>.</li>
</ul>

<h2 id="breath-notes">Breath notes</h2>
<p>Drag a breath note up or down with the Main Tool to make the breath louder or quieter. Double-click it to reset its level.
The waveform behind it follows the level while you drag.</p>

<h2 id="sibilant-balance">Sibilant Balance</h2>
<p>Each note has a <b>Sibilant Balance</b> <a href="note-handles.html">handle</a>, similar to the one in Melodyne.</p>
<ul>
<li>Drag it down to turn down the note's sibilants (a per-note de-esser).</li>
<li>Drag it up to turn down the rest of the note, leaving the sibilants.</li>
<li>Double-click it to mute the sibilants (&minus;100&nbsp;%); double-click again to restore the note (0&nbsp;%).</li>
</ul>
<p>Stray sibilance just outside a note (such as a final &ldquo;s&rdquo; the note stops short of) belongs to that note, so turning a note or its sibilants down leaves no stray &ldquo;s&rdquo; behind.</p>
""")

# ---------------------------------------------------------------- Analysis
page("analysis", "How Analysis Works", """
<p>When you open audio, PitchNet analyses it in several stages. Knowing them helps when a result is not what you expected.</p>

<h2>Stages</h2>
<ol>
<li><b>Input type.</b> A classifier decides whether the recording is a solo voice or several instruments (polyphonic).
You can override it with <b>Input</b> in <a href="parameters.html#analysis">Parameters &rsaquo; Rendering</a>: <i>Automatic</i>, <i>Vocal</i> or <i>Polyphonic</i>.</li>
<li><b>Pitch detection.</b> A neural pitch detector, AstraF0, estimates the pitch (F0) of every 512-sample frame.
Where the detector briefly jumps exactly an octave up or down inside a held note and then jumps back (up to 0.75&nbsp;s), or at a note's
first or last moment (up to 0.15&nbsp;s), PitchNet moves those frames back to the note's octave. This also works during a fast glide.
A very short voiced fragment (80&nbsp;ms or less) between consonants that sits an octave from the notes on both sides of it is moved onto their octave too.
The detector can also lock onto a higher harmonic for a moment: a jump of 10 semitones or more that comes straight back (up to 0.1&nbsp;s, or up to
0.75&nbsp;s for a harmonic 15 semitones or more away) is brought back to the note, keeping its vibrato.
Other octave leaps across a breath or consonant are left alone.</li>
<li><b>Voicing and breath/sibilance labels.</b> Each frame is marked voiced or unvoiced, and unvoiced frames are labelled breath or sibilance.</li>
<li><b>Note segmentation.</b> The GAME model splits the pitch into notes; PitchNet then moves note edges so that consonants join the note they lead into.</li>
<li><b>Mel spectrogram.</b> Prepared for the neural vocoder, so that edits can be previewed instantly.</li>
</ol>
<p>For polyphonic input, analysis instead runs the <a href="polyphonic.html">polyphonic engine</a>.</p>

<h2 id="filename">Key and tempo from the file name</h2>
<p>In the standalone app, if the name of the file you open contains a key or a tempo, PitchNet uses it instead of detecting one.
Sample packs and DAW exports often name files this way:</p>
<table><tr><th>File name</th><th>Key</th><th>Tempo</th></tr>
<tr><td><code>Pad_Am_120bpm.wav</code></td><td>A Minor</td><td>120 BPM</td></tr>
<tr><td><code>Guitar Loop - F# minor - 92.5 BPM.wav</code></td><td>F# Minor</td><td>92.5 BPM</td></tr>
<tr><td><code>Keys_Ebmaj_bpm140.wav</code></td><td>Eb Major</td><td>140 BPM</td></tr>
</table>
<ul>
<li>A key is a note letter with an optional <code>#</code>, <code>b</code>, &ldquo;sharp&rdquo; or &ldquo;flat&rdquo;, followed by <code>m</code>, <code>min</code>/<code>minor</code> or <code>maj</code>/<code>major</code>
(<code>Am</code>, <code>Ebm</code>, <code>C major</code>). A lone letter only counts after the word &ldquo;key&rdquo; (<code>key C</code>), so a name like &ldquo;Vocal A&rdquo; is not read as a key. A capital letter with a sharp or flat (<code>F#</code>, <code>Bb</code>) counts as major.</li>
<li>A tempo is a number next to &ldquo;bpm&rdquo; (<code>120bpm</code>, <code>120 BPM</code>, <code>bpm140</code>), between 40 and 300.</li>
<li>The key sets the <a href="correct-pitch.html#scale">scale</a>. The tempo is used for <a href="polyphonic.html">polyphonic</a> takes, with bar 1 at the start of the file.</li>
<li>The plug-in always detects, since it reads audio from the host rather than from a file.</li>
</ul>

<h2 id="reanalyze">Analysing again</h2>
<p>Changing the <b>Input</b> type, or choosing <b>Re-analyze</b> when PitchNet offers it, analyses the audio again.
This discards your edits to that take and cannot be undone, so PitchNet asks first.</p>

<p>If pitch extraction fails on the GPU, PitchNet retries on the CPU. If it still fails, see <a href="troubleshooting.html">Troubleshooting</a>.</p>
""")

# ---------------------------------------------------------------- Polyphonic
page("polyphonic", "Polyphonic Editing", f"""
<p>PitchNet can edit recordings where several notes sound at once &ndash; a piano chord, a guitar strum, a string section.
Each note can be re-pitched, re-gained, muted, moved in time, lengthened or shortened on its own, while everything you do not edit
comes back untouched.</p>

[[fig:polyphonic.jpg|A piano chord progression (C &ndash; Am &ndash; F &ndash; G) analysed as a polyphonic take. Every note of every chord is its own note, the chords are named in the Chord Track, and the timeline shows bars from the detected tempo.]]

<h2>Opening polyphonic audio</h2>
<p>Open the file as usual. If the input classifier hears instruments rather than a voice, the take is analysed as polyphonic.
To force it, set <b>Input</b> to <i>Polyphonic</i> in <a href="parameters.html#analysis">Parameters &rsaquo; Rendering</a>.</p>
<p>After analysis:</p>
<ul>
<li>Each note is drawn as a thin blob on its pitch; its thickness follows the note's level, so you can see each note decay.</li>
<li>The <a href="chord-track.html">Chord Track</a> names the chords the notes play.</li>
<li>If the project still has the default tempo, PitchNet <b>detects the tempo and the first downbeat</b> from the notes and switches the timeline to bars and beats,
so timing edits can snap to the music's own grid. In the plug-in, the host's tempo is used instead. In the standalone app, a tempo in the file name
(for example <code>Pad_Am_120bpm.wav</code>) is used instead of detection, with bar 1 at the start of the file; see
<a href="analysis.html#filename">Key and tempo from the file name</a>.</li>
<li>The toolbar shows the <b>Note</b>, <b>Cent</b> and <b>Level</b> fields for the selected notes and the
<b>Note Assignment Mode</b> button in place of the vocal edit tools.</li>
</ul>

<h2>Detectors</h2>
<table><tr><th>Detector</th><th>How it works</th></tr>
<tr><td><b>Harmonic</b></td><td>Finds notes from the harmonic patterns in the sound; a neural note detector confirms them. The default.</td></tr>
<tr><td><b>Guided</b></td><td>A neural note detector proposes the notes and the harmonic analysis refines them. Try it when Harmonic misses notes.</td></tr>
</table>

<h2>Editing notes</h2>
<ul>
<li>Drag notes to re-pitch them, and use the <b>Level</b> field to change their level.</li>
<li>Use the Timing Tool to move or stretch them. A lengthened decaying note (piano, harp) rings on naturally instead of slowing down.</li>
<li><b>Cut</b>, <b>Copy</b> and <b>Paste</b> (<kbd>Cmd</kbd>+<kbd>X</kbd> / <kbd>C</kbd> / <kbd>V</kbd>) work on notes: paste places copies of the copied notes at the playhead, on top of the take (the originals stay).
With <a href="parameters.html#time">Drag Snap</a> on, the earliest pasted note starts on the grid and the others keep their distances from it; hold <kbd>Option</kbd> while choosing <b>Paste</b> from a menu to invert this.</li>
<li><b>Delete</b> (the <kbd>Delete</kbd> key or the right-click menu) mutes the selected notes; pasted notes are removed. With only deleted notes selected, the menu item is <b>Resume</b>, which brings them back with their other edits.</li>
<li><b>Restore Original</b> in the right-click menu restores the selected notes' <b>Pitch</b>, <b>Amplitude</b> or <b>Timing</b>, or <b>All Edits</b>.</li>
</ul>

<h2 id="assignment">Note Assignment Mode</h2>
<p>Sometimes the analysis misses a note or finds one that is not there. Turn on <b>Note Assignment Mode</b> in the toolbar
to see the other <i>candidate</i> notes PitchNet considered. Candidates are drawn as dashed outlines. While the mode is on, you see the take as analysed (your edits are hidden until you leave the mode)
and you hear the original recording.</p>
[[fig:polyphonic-assignment.jpg|Note Assignment Mode: the toolbar shows the threshold slider, and candidate notes appear as dashed outlines (for example the F4 in bar 3 and the A2 in bar 2).]]
<ul>
<li><b>Note threshold</b> (left handle of the slider): how likely a sound must be to be a note. Drag left for fewer notes, right for more.</li>
<li><b>Candidates</b> (right handle): which other possible notes are shown. Drag right to show more.</li>
<li>Double-click a handle to reset it.</li>
</ul>
<ul>
<li><b>Double-click</b> a candidate to make it a note, or a note to deactivate it (it becomes a candidate). <kbd>Delete</kbd> or <b>Deactivate Notes</b> in the right-click menu deactivates the selected notes.</li>
<li><b>Drag</b> a note up or down onto a candidate it overlaps, or onto one of its own harmonics or subharmonics, to move it there. Dropped anywhere else, it springs back.</li>
<li>With the {ico('split')} Note Separation Tool, click a note to split it, or click the line between two consecutive notes to merge them.</li>
<li>A note whose assignment changes loses its edits; other notes keep theirs. Each change is one undo step.</li>
</ul>

<div class="note"><b>Good to know:</b> Only pitched sound is modelled. Attack noise, breath and percussion are not notes of their own;
by default each edited note takes its share of that unpitched sound with it.</div>
""")

# ---------------------------------------------------------------- Rendering
page("rendering", "Rendering Engines", """
<p>Every edit is rendered in the background as you work. Choose how in <a href="parameters.html#rendering">Parameters &rsaquo; Rendering</a>.</p>

<table><tr><th>Engine</th><th>How it works</th><th>Best for</th></tr>
<tr><td><b>AI Resynthesis</b></td><td>Neural vocoder (PC-NSF-HiFiGAN). Rebuilds the voice from its spectrum, and reshapes tone across the whole edited region.
An edit re-renders its whole voiced phrase, out to the breaths or consonants around it, so there is no join inside a vowel; unedited notes in that phrase keep their pitch.</td>
<td>Large pitch moves and formant changes. Available on macOS, and on Windows with DirectML.</td></tr>
<tr><td><b>Classic</b></td><td>Classic DSP (time-domain PSOLA). Shifts the original recording itself. Untouched audio stays identical and no model is needed.</td>
<td>Small corrections; much faster on the CPU. Large pitch moves sound rougher.</td></tr>
</table>

<h2>Device</h2>
<p>The <b>Device</b> menu in the Rendering section chooses which processor runs the neural models. It is shown for <b>AI Resynthesis</b> when there is
more than one choice. You cannot switch device while inference is running.</p>
<h3 id="device-macos">macOS</h3>
<p>The menu chooses what AI Resynthesis runs on. It does not change how takes are analysed.</p>
<table><tr><th>Device</th><th>What it uses</th></tr>
<tr><td><b>Auto</b> (default)</td><td>macOS chooses between the Neural Engine, the GPU and the CPU.</td></tr>
<tr><td><b>Neural Engine</b></td><td>The Neural Engine and the CPU, never the GPU.</td></tr>
<tr><td><b>GPU</b></td><td>The GPU and the CPU.</td></tr>
<tr><td><b>CPU</b></td><td>The CPU only.</td></tr>
</table>
<p>If PitchNet (or the DAW it runs in) crashes while AI Resynthesis may be using the GPU, <b>Auto</b> avoids the GPU from the next launch, until you update PitchNet or macOS.
Choosing <b>GPU</b> yourself still uses the GPU. If a render fails without a crash, PitchNet retries it on the CPU.
The plug-in uses the same setting.</p>
<h3 id="device-windows">Windows and Linux</h3>
<p>The menu lists the GPUs that PitchNet can use, through DirectML or CUDA.</p>
<p>Until you choose a device, PitchNet uses the GPU when one is available: DirectML on Windows, on the GPU with the most dedicated video memory
(the discrete card on computers that also have integrated graphics), and CUDA in Linux CUDA builds. The plug-in uses the same default.
Once you pick a device or GPU yourself, PitchNet keeps your choice.</p>

<h2>Global controls</h2>
<ul>
<li><b>Global Pitch (st)</b> transposes the whole take.</li>
<li><b>Formant Shift (st)</b> shifts the formants of the whole take.</li>
<li><b>Volume (dB)</b> changes the output level.</li>
</ul>
""")

# ---------------------------------------------------------------- Chord track
page("chord-track", "Chord Track", """
<p>For <a href="polyphonic.html">polyphonic</a> takes, the Chord Track shows the chords that the notes play, above the piano roll. In the plug-in it
shows the host's chords instead, for any take, a solo vocal included (see <a href="#plugin">In the plug-in</a>). Show or hide it with
<b>Show Chord Track</b> in <a href="parameters.html#ui">Parameters &rsaquo; UI</a>.</p>
<ul>
<li><b>Click a chord's name</b> to change it: type a chord such as <code>Cm7/G</code> and press <kbd>Return</kbd> (<kbd>Esc</kbd> cancels). The notes follow the new chord.
If PitchNet cannot read the text it says so; if the notes already fit the chord, or no note could become a missing chord tone, it tells you.</li>
<li><b>Click elsewhere on a chord</b> to split it. In Beats mode the split goes on the nearest grid line; a dashed line shows where.</li>
<li><b>Click where two chords meet</b> to merge them.</li>
<li><b>Drag a chord's start or end</b> where no chord is beside it (a gap, or the start or end of the track) to resize it. It snaps as Drag Snap says (<kbd>Option</kbd> inverts) and can grow up to the next chord, but not into it.</li>
<li>After a split or merge, right-click the lane and choose <b>Detect Chords Again</b> to go back to the detected chords.</li>
</ul>
<h2 id="plugin">In the plug-in</h2>
<p>The plug-in shows the Chord Track only when the host passes its own chord track over <a href="plugin.html#ara">ARA</a> (for example Studio One, or Cubase/Nuendo 11 and later).
The host's chords show for vocal and polyphonic takes alike, so you can tune a vocal against the song's harmony.
They are drawn in the accent colour and are read-only: edit them in the host. In a host without a chord track, or in Capture mode, there is no Chord Track.
The lane appears and disappears as the host's chords do.</p>
""")

# ---------------------------------------------------------------- MIDI
page("midi", "MIDI Reference and Export", """
<h2 id="export">Exporting notes as MIDI</h2>
<ul>
<li><b>File &rsaquo; Export MIDI&hellip;</b> writes the notes to a Standard MIDI File.</li>
<li><b>Drag to DAW</b> in <a href="parameters.html#midi">Parameters &rsaquo; MIDI</a>: drag it onto a DAW track to drop the notes as MIDI,
or click it to save a <code>.mid</code> file.</li>
</ul>
<p>If there are no notes yet, PitchNet asks you to load and analyse audio first.</p>

<h2 id="reference">MIDI reference</h2>
<p>A MIDI reference is a guide melody drawn behind the notes &ndash; for example the melody from the song's score or a guide vocal's MIDI.</p>
<ol>
<li>In <a href="parameters.html#midi">Parameters &rsaquo; MIDI</a>, click <b>Import Reference</b> and choose a <code>.mid</code> file.</li>
<li>Choose the <b>Track</b> to show if the file has several.</li>
<li>Turn <b>Show Reference</b> on or off.</li>
</ol>
<p><b>Align to Song Start</b> (on by default) places the file's start at the start of the song &ndash; right for a reference exported from your DAW.
The guide is then not cut to the clip, so in Track mode you also see the melody around it. Turn it off to place the file's start at the start of this clip instead.
When you import another file, it keeps the choice you made for the previous one.</p>
<p>Reference notes are drawn as flat blocks behind the notes.</p>
<p>With <b>Double Click Snap</b> set to <b>MIDI Ref.</b>, double-clicking a note moves it to the reference note under it.</p>
""")

# ---------------------------------------------------------------- Parameters
page("parameters", "Parameters Panel", f"""
<p>Click {ico('side')} <b>Parameters</b> at the right end of the toolbar to show or hide the Parameters panel.
It holds the settings of the current project in cards, from top to bottom: Rendering, Language, Time, Pitch, MIDI and UI.
Scroll the panel to reach the lower cards.</p>
[[fig:parameters.png|The Parameters panel (top and bottom).]]

<h2 id="rendering">Rendering</h2>
<table><tr><th>Control</th><th>What it does</th></tr>
<tr><td><b>AI Resynthesis</b> / <b>Classic</b></td><td>The rendering engine. See <a href="rendering.html">Rendering engines</a>.</td></tr>
<tr><td><b>Device</b></td><td>Which processor runs AI Resynthesis: <i>Auto</i>, <i>Neural Engine</i>, <i>GPU</i> or <i>CPU</i> on macOS; on Windows and Linux, the GPU to use. Shown when there is more than one choice. See <a href="rendering.html">Rendering</a>.</td></tr>
<tr id="analysis"><td><b>Input</b></td><td><i>Automatic</i>, <i>Vocal</i> or <i>Polyphonic</i>: how the take is analysed. Shows <i>Not analysed</i> before analysis.
Changing it analyses the take again and discards its edits, so PitchNet asks first.</td></tr>
<tr><td><b>Harmonic</b> / <b>Guided</b></td><td>For <a href="polyphonic.html">polyphonic</a> takes: the note detector.</td></tr>
</table>

<h2 id="language">Language</h2>
<p>The language of PitchNet's interface; <i>System default</i> follows your system. See <a href="languages.html">Languages</a>.</p>

<h2 id="time">Time</h2>
<table><tr><th>Control</th><th>What it does</th></tr>
<tr><td><b>Beats</b> / <b>Time</b></td><td>Shows the timeline in bars and beats, or in minutes and seconds.</td></tr>
<tr><td><b>Beat</b></td><td>Time signature, for example 4/4.</td></tr>
<tr><td><b>Tempo</b></td><td>Tempo in BPM. In the plug-in it follows the host.</td></tr>
<tr><td><b>Grid</b></td><td>The grid resolution for timing snaps, for example 1/4 or 1/16.</td></tr>
<tr><td><b>Drag Snap</b></td><td>Snaps timing edits to the grid. Time mode has no grid, so this works in Beats mode only.</td></tr>
</table>

<h2 id="pitch">Pitch</h2>
<table><tr><th>Control</th><th>What it does</th></tr>
<tr><td><b>Chromatic</b> / <b>Scale</b></td><td>Whether the piano roll and snapping use all 12 semitones or the current <a href="correct-pitch.html#scale">scale</a>.</td></tr>
<tr><td><b>Reference (A4)</b></td><td>Tuning reference, 440&nbsp;Hz by default. Change it for music tuned to, for example, 432 or 442&nbsp;Hz.</td></tr>
<tr><td><b>Drag Snap</b></td><td>When on, dragging notes moves them in whole steps &ndash; <i>Chromatic</i> (semitones) or <i>Scale</i> (scale notes), chosen with the button beside it. Hold <kbd>Option</kbd> while dragging to invert it.</td></tr>
<tr><td><b>Double Click Snap</b></td><td>Where a double-clicked note goes: <i>Pitch Center</i> (nearest semitone), <i>Scale</i> (nearest scale note) or <i>MIDI Ref.</i> (the <a href="midi.html#reference">MIDI reference</a> note).</td></tr>
</table>

<h2 id="midi">MIDI</h2>
<ul>
<li><b>Drag to DAW</b> &ndash; drag the notes onto a DAW track as MIDI, or click to save a <code>.mid</code> file.</li>
<li><b>Import Reference</b>, the track menu beside it, <b>Show Reference</b> and <b>Align to Song Start</b> &ndash; see <a href="midi.html#reference">MIDI reference</a>.</li>
</ul>

<h2 id="ui">UI</h2>
<ul>
<li><b>Show Breaths &amp; Sibilance</b> &ndash; hatching and breath notes. See <a href="breaths-sibilance.html">Breaths and sibilants</a>.</li>
<li><b>Show Chord Track</b> &ndash; see <a href="chord-track.html">Chord Track</a>.</li>
<li><b>Brightness</b> &ndash; the brightness of the piano roll display.</li>
<li><b>Preferences</b> &ndash; opens <a href="preferences.html">Preferences</a>: mouse, playback and keyboard settings, saved as sets.</li>
</ul>
""")

# ---------------------------------------------------------------- Tracks
page("tracks", "Tracks Panel", f"""
<p>The Tracks panel lists the tracks in the session. It is mainly used in the <a href="plugin.html">plug-in with ARA</a>,
where PitchNet sees every track and clip you added it to. Show it with {ico('tracks')} <b>Tracks</b> in the toolbar.</p>
<ul>
<li>Click a track to show its notes in the piano roll.</li>
<li><img src="images/icons/pin.png" alt="" width="16"> <b>Set as reference track</b> pins a track so that its notes are drawn behind the notes of the track you are editing &ndash; useful when tuning harmonies to a lead.</li>
<li><b>Use DAW Track Color</b> colours notes with each track's colour from the host.</li>
</ul>
<p>When the session has no tracks, the panel shows <i>No tracks</i>.</p>
""")

# ---------------------------------------------------------------- Projects
page("projects", "Opening, Saving and Exporting", """
<h2 id="open">Opening files</h2>
<p><b>File &rsaquo; Open</b> (<kbd>Cmd</kbd>+<kbd>O</kbd>), dragging a file onto the window, or passing a file on the command line
(<code>PitchNet path/to/take.wav</code>) opens it.</p>
<table><tr><th>Type</th><th>Extensions</th></tr>
<tr><td>Audio</td><td><code>.wav</code> <code>.mp3</code> <code>.flac</code> <code>.aiff</code> <code>.ogg</code> <code>.m4a</code></td></tr>
<tr><td>PitchNet project</td><td><code>.pitchnet</code></td></tr>
<tr><td>MIDI reference</td><td><code>.mid</code> <code>.midi</code> (from <a href="midi.html#reference">Parameters &rsaquo; MIDI</a>)</td></tr>
</table>
<p>Audio at any sample rate is accepted; PitchNet converts internally with high-quality band-limited resampling (r8brain).</p>

<h2 id="save">Saving projects</h2>
<p><b>File &rsaquo; Save Project</b> (<kbd>Cmd</kbd>+<kbd>S</kbd>) writes a <code>.pitchnet</code> file with the analysis, all your
edits and the project settings. The project refers to the original audio file; it does not copy it.
When you close a window with unsaved changes, PitchNet asks <i>Save changes to this project before closing?</i></p>

<h3>If the audio has moved or changed</h3>
<ul>
<li><b>Audio file missing</b> &ndash; PitchNet asks whether you want to <b>Locate Audio</b>. Choose the file in its new place.</li>
<li><b>Audio file changed</b> &ndash; the saved audio's fingerprint does not match the file. Choose <b>Use Saved Edits</b> to apply your
edits anyway, or <b>Re-analyze</b> to start again from the new audio.</li>
</ul>

<h2 id="export">Exporting audio</h2>
<p><b>File &rsaquo; Export Audio&hellip;</b> (<kbd>Cmd</kbd>+<kbd>E</kbd>) opens <b>Export Settings</b>:</p>
<table><tr><th>Setting</th><th>Choices</th></tr>
<tr><td>Format</td><td>WAV, FLAC, AIFF, OGG</td></tr>
<tr><td>Sample Rate</td><td>The project rate or a common rate</td></tr>
<tr><td>Bit Depth</td><td>16, 24 or 32 bit</td></tr>
<tr><td>Channels</td><td>Mono or stereo</td></tr>
</table>
<p>Click <b>Export</b> and choose where to save. PitchNet renders any pending edits first, then writes the file and confirms
<i>Audio exported successfully</i>.</p>

<h2 id="export-midi">Exporting MIDI</h2>
<p>See <a href="midi.html#export">MIDI reference and export</a>.</p>
""")

# ---------------------------------------------------------------- Plug-in
page("plugin", "Using the Plug-in", f"""
<p>The PitchNet plug-in works in two ways, depending on your host.</p>

<h2 id="ara">ARA mode</h2>
<p>In hosts that support ARA 2 (for example Studio One, Cubase and Logic Pro), add PitchNet as an ARA
extension on an audio track or clip. PitchNet reads the audio directly from the host: there is nothing to record, and edits
follow the clips when you move, copy or trim them.</p>
<ul>
<li>{ico('region')} <b>Clip / Track mode</b> in the toolbar switches between editing the selected clip and seeing every clip on the track.</li>
<li>Tempo, time signature and (where the host provides them) key and chords come from the host.</li>
<li>The <a href="tracks.html">Tracks panel</a> lists every track using PitchNet; pin one as a reference to tune against it.</li>
<li>Edits are saved in the host session.</li>
</ul>

<h2 id="capture">Capture mode (hosts without ARA)</h2>
<p>This includes Pro Tools versions before 2024.6, where PitchNet appears as a regular AAX insert.</p>
<ol>
<li>Insert PitchNet as an effect on the audio track.</li>
<li>Click {ico('record')} <b>Capture</b> and play the part in the host. PitchNet records what it hears.</li>
<li>Stop playback. PitchNet analyses the captured take and shows its notes.</li>
<li>Edit as usual. When the host plays that part of the timeline, PitchNet plays the edited audio.</li>
</ol>
<div class="warn"><b>Limits:</b> a capture can be up to 5 minutes long; record the rest in a new take. If the host jumps on the timeline
during a capture, recording pauses &ndash; stop playback to analyse what was captured.</div>

<h2 id="ai">AI apps in the plug-in</h2>
<p>The plug-in has no <b>AI</b> button. It follows <b>Allow AI apps to edit</b> as set in the standalone app, read when the plug-in window opens,
and AI apps can reach it only while that window is open. See <a href="ai-access.html#plugin">AI apps (MCP)</a>.</p>
""")

# ---------------------------------------------------------------- AI apps
page("ai-access", "AI Apps (MCP)", """
<p>AI apps on your computer, such as Claude Code, Codex or any app that speaks the Model Context Protocol (MCP), can read and edit the
notes you have open in PitchNet. You ask in words, for example &ldquo;Move every note that is more than 30 cents off to the nearest semitone&rdquo;,
and the app makes the edit in PitchNet. You see every edit, and can undo it.</p>

<h2 id="setup">Turning it on</h2>
<ol>
<li>In the standalone app, click the <b>AI</b> button at the bottom left of the piano roll, next to the piano keys. The <b>AI Access</b> panel opens.</li>
<li>Turn on <b>Allow AI apps to edit</b>. It is off until you turn it on, and PitchNet remembers it.</li>
<li>Choose your app: <b>Claude</b>, <b>Codex</b> or <b>Other</b>.</li>
<li>Click <b>Copy</b> and follow the steps in the panel:
<ul>
<li><b>Claude</b> or <b>Codex</b>: open Claude Code or Codex and send it what you copied. It is a request that adds PitchNet to the app and checks that it works.</li>
<li><b>Other</b>: open your AI app's MCP settings and paste what you copied into them (an <code>"mcpServers"</code> entry that starts PitchNet with <code>--mcp</code>).</li>
</ul></li>
<li>Open a take in PitchNet and ask the AI app for an edit. If its PitchNet tools only appear in a new session, start one.</li>
</ol>
<p>Close the panel with its <b>X</b> button. To stop AI apps, turn <b>Allow AI apps to edit</b> off again.</p>
<div class="note"><b>Only on this computer:</b> PitchNet accepts AI apps only from this computer and this user account.</div>

<h2 id="button">The AI button</h2>
<ul>
<li>The button is <b>orange</b> while AI apps may connect, and grey while AI access is off.</li>
<li>For a few seconds after an AI edit it says what happened, for example <b>Changed 12 notes</b>, <b>Undone by AI app</b> or <b>Redone by AI app</b>.</li>
</ul>

<h2 id="can-do">What AI apps can do</h2>
<p>AI apps work through the same commands as the PitchNet window. Each request is one undo step, so <kbd>Cmd</kbd>+<kbd>Z</kbd> takes it back.</p>
<table><tr><th>Area</th><th>What AI apps can do</th></tr>
<tr><td>Notes</td><td>Read the notes; change pitch, timing and level; split and merge notes; snap them to the nearest semitone, scale note or MIDI reference note; <a href="correct-pitch.html#macro">Correct Pitch</a>; restore what was recorded.</td></tr>
<tr><td>Vocal takes</td><td>Sibilants, vibrato, pitch drift, formant, slopes and smoothing; read the pitch curve and draw a new one; read and change the level of <a href="breaths-sibilance.html">breaths</a>.</td></tr>
<tr><td>Polyphonic takes</td><td>Mute notes, copy notes to another time or pitch, <a href="polyphonic.html#assignment">Note Assignment</a>, and the <a href="chord-track.html">Chord Track</a>.</td></tr>
<tr><td>Project</td><td>Key, scale, tuning reference, tempo, time signature and engine; the <a href="midi.html#reference">MIDI reference</a>; analyse a take as vocal or polyphonic.</td></tr>
<tr><td>Files (standalone app)</td><td>Open a file, save the project and export.</td></tr>
<tr><td>Playback and view</td><td>Play, pause, stop, move the playhead, set the loop, select notes and show a part of the take.</td></tr>
<tr><td>History</td><td>Undo and redo.</td></tr>
</table>

<h3>What is left to you</h3>
<ul>
<li>Opening a file over unsaved edits.</li>
<li>Analysing a take again when that would drop your edits. In the plug-in, analysing again is always left to you.</li>
<li>In the plug-in: tempo, time signature, the host's chord track, and opening, saving and exporting &ndash; those belong to the DAW.</li>
<li>Audio devices, language and keyboard shortcuts.</li>
</ul>

<h2 id="plugin">In the plug-in</h2>
<p>The plug-in has no <b>AI</b> button: it follows <b>Allow AI apps to edit</b> as set in the standalone app, read when the plug-in window opens.
AI apps can reach the plug-in only while its window is open. In <a href="plugin.html#ara">ARA mode</a> they can list the DAW's clips that use PitchNet
and open one to work on; in <a href="plugin.html#capture">Capture mode</a> they work on the captured take.</p>

<h2 id="several">Several PitchNet windows</h2>
<p>When more than one PitchNet window is open (for example the standalone app and a plug-in), the AI app asks PitchNet for the list and picks the one to work on.</p>
""")

# ---------------------------------------------------------------- Settings
page("settings", "Settings", """
<p>Open Settings with <b>PitchNet &rsaquo; Settings</b> (macOS) or <b>File &rsaquo; Settings</b> (Windows/Linux), or press <kbd>Cmd</kbd>+<kbd>,</kbd>.
It holds the audio output settings. Close it with the <b>X</b> button.</p>
<div class="note"><b>Plug-in:</b> the plug-in has no Settings, because the host handles audio. There <kbd>Cmd</kbd>+<kbd>,</kbd> goes to your DAW.</div>
[[fig:settings.png|The Settings window in the standalone app.]]

<table><tr><th>Setting</th><th>What it does</th></tr>
<tr><td><b>Audio Driver</b></td><td>CoreAudio on macOS; Windows Audio, DirectSound or ASIO (ASIO builds) on Windows; ALSA on Linux.</td></tr>
<tr><td><b>Output Device</b></td><td>The audio interface or speakers to play through. <i>System Default</i> follows your system.</td></tr>
<tr><td><b>Sample Rate</b></td><td>The device sample rate.</td></tr>
<tr><td><b>Buffer Size</b></td><td>In samples. Smaller is more responsive; larger avoids dropouts on slower computers.</td></tr>
<tr><td><b>Channels</b></td><td>Mono or Stereo output.</td></tr>
</table>

<h2>Other settings</h2>
<ul>
<li>The inference <b>Device</b> is chosen in <a href="parameters.html#rendering">Parameters &rsaquo; Rendering</a>.
On Macs, <b>Auto</b> lets macOS choose between the Neural Engine, GPU and CPU (see <a href="rendering.html#device-macos">Device on macOS</a>); DirectML uses the GPU through DirectX 12 and works with most
GPUs on Windows; CUDA is fastest with an NVIDIA GPU; the CPU is the most compatible. The device cannot be changed while inference is running.</li>
<li>The interface <b>Language</b> is in <a href="parameters.html#language">Parameters &rsaquo; Language</a>.</li>
<li>Mouse wheel and middle-button behaviour, what Space does when it stops playback, and keyboard shortcuts are in <a href="preferences.html">Preferences</a>.</li>
</ul>
""")

# ---------------------------------------------------------------- Preferences
page("preferences", "Preferences", """
<p>Preferences hold how the mouse, playback and keyboard work in PitchNet. Open it with the <b>Preferences</b> button at the bottom of the UI card in the
<a href="parameters.html#ui">Parameters panel</a>. It is one scrolling page with three parts: <b>Mouse</b>, <b>Playback</b> and <b>Keyboard</b>.
Changes apply at once. Close it with the <b>X</b> button, <kbd>Esc</kbd>, or by clicking outside it.</p>
<p>Preferences are shared by the standalone app and every plug-in window. A key you change in one plug-in window reaches the other open windows.</p>

<h2 id="mouse">Mouse</h2>
<h3>Mouse Wheel</h3>
<p>Choose which modifier each wheel action takes. If you choose a combination another action already uses, the two actions swap.</p>
<table><tr><th>Action</th><th>Default</th></tr>
<tr><td>Scroll vertically</td><td>Wheel</td></tr>
<tr><td>Scroll horizontally</td><td><kbd>Shift</kbd> + Wheel</td></tr>
<tr><td>Zoom time (horizontal)</td><td><kbd>Cmd</kbd> + Wheel</td></tr>
<tr><td>Zoom pitch (vertical)</td><td><kbd>Cmd</kbd> + <kbd>Shift</kbd> + Wheel</td></tr>
</table>
<ul>
<li><b>Wheel over the time ruler and piano keys zooms</b> (on by default): with no modifier held, the wheel zooms time over the timeline and pitch over the piano keys.</li>
<li><b>Invert zoom direction</b>: wheel up zooms out instead of in.</li>
</ul>
<h3>Middle Mouse Button</h3>
<p><b>Middle-button drag</b> either <i>Move the playback cursor</i> (the default, as in Reaper) or <i>Hand tool (move the view)</i>.</p>
<p>Some gestures cannot be changed: <kbd>Cmd</kbd>-drag to zoom, <kbd>Option</kbd>-drag on empty space to move the view, and pinch to zoom on a trackpad.</p>

<h2 id="playback">Playback</h2>
<p><b>Space stops and returns to where playback started</b> (off by default): when you stop playback with <kbd>Space</kbd> or the play button,
the cursor goes back to where playback started, or to where you last clicked while playing, ready to play the same passage again.
When it is off, <kbd>Space</kbd> pauses where playback is.</p>

<h2 id="keyboard">Keyboard</h2>
<p>Every command with a key is listed by category, with its key.</p>
<ul>
<li>To change a key, click it or press <kbd>Enter</kbd> (it shows <i>Press a key&hellip; (click to cancel)</i>) and press the new key, or press <kbd>Tab</kbd> to cancel. If another command had that key, it moves over,
and the popup says which command now has no key.</li>
<li>Click <b>&times;</b> beside a command to remove its key.</li>
<li>In the plug-in on macOS and Windows, <b>Play/Pause</b> shows <i>Space (handled by your DAW)</i>: <kbd>Space</kbd> plays and stops the DAW itself.
Click it to give Play/Pause a key of its own.</li>
<li>While a screen reader is running, the <a href="shortcuts.html#accessibility">screen-reader commands</a> are listed too, under <b>Accessibility</b>.</li>
</ul>
<p><b>Reset to Default</b> puts both the mouse settings and the keys back to PitchNet's defaults.</p>

<h2 id="sets">Shortcut sets</h2>
<p>The <b>Shortcut set</b> menu at the top saves the mouse, playback and keyboard settings together under a name, so you can switch between them.
<b>PitchNet Default</b> is built in. A set you have changed since it was saved shows a <b>*</b> after its name.</p>
<ul>
<li>Choose a set in the menu to use it.</li>
<li><b>Save</b> writes your changes into the current set. <b>PitchNet Default</b> is never written over: Save asks for a name and makes a new set.</li>
<li>The <b>&hellip;</b> button beside it offers <b>Save As New Set&hellip;</b>, <b>Delete This Set</b>, <b>Import Shortcut Set&hellip;</b> and <b>Export Shortcut Set&hellip;</b>.</li>
<li>Export writes the set to a <code>.pitchnetshortcuts</code> file; import adds one as a new set (renamed if a set already has its name) and uses it.</li>
<li>After <b>Delete This Set</b>, the settings stay in effect and show as changes to PitchNet Default.</li>
</ul>
""")

# ---------------------------------------------------------------- Shortcuts
page("shortcuts", "Keyboard Shortcuts", """
<p>On Windows and Linux, use <kbd>Ctrl</kbd> for <kbd>Cmd</kbd> and <kbd>Alt</kbd> for <kbd>Option</kbd>.</p>
<p>These are the default keys. To change them, or to save them as a shortcut set, see <a href="preferences.html#keyboard">Preferences</a>.</p>
<h2>File</h2>
<table><tr><th>Shortcut</th><th>Command</th></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>O</kbd></td><td>Open</td></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>S</kbd></td><td>Save Project</td></tr>
<tr><td><kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>S</kbd></td><td>Save Project As&hellip;</td></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>E</kbd></td><td>Export Audio&hellip;</td></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>,</kbd></td><td>Settings (standalone app; in the plug-in it goes to the DAW)</td></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>Q</kbd></td><td>Quit</td></tr>
</table>
<h2>Edit</h2>
<table><tr><th>Shortcut</th><th>Command</th></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>Z</kbd></td><td>Undo</td></tr>
<tr><td><kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>Z</kbd>, <kbd>Cmd</kbd>+<kbd>Y</kbd></td><td>Redo</td></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>A</kbd></td><td>Select All</td></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>X</kbd> / <kbd>C</kbd> / <kbd>V</kbd></td><td>Cut / Copy / Paste notes (polyphonic takes)</td></tr>
</table>
<h2>Transport</h2>
<table><tr><th>Shortcut</th><th>Command</th></tr>
<tr><td><kbd>Space</kbd></td><td>Play / Pause. In the plug-in on macOS and Windows, <kbd>Space</kbd> is left to your DAW. To make <kbd>Space</kbd> return to where playback started, see <a href="preferences.html#playback">Preferences</a>.</td></tr>
<tr><td><kbd>Esc</kbd></td><td>Stop</td></tr>
<tr><td><kbd>Home</kbd></td><td>Go to Start</td></tr>
<tr><td><kbd>End</kbd></td><td>Go to End</td></tr>
</table>
<h2>Tools and view</h2>
<table><tr><th>Shortcut</th><th>Command</th></tr>
<tr><td><kbd>1</kbd></td><td>Main Tool</td></tr>
<tr><td><kbd>2</kbd></td><td>Note Separation Tool</td></tr>
<tr><td><kbd>3</kbd></td><td>Pitch Drawing Tool</td></tr>
<tr><td><kbd>4</kbd></td><td>Timing Tool</td></tr>
<tr><td><kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>D</kbd></td><td>Show Delta Pitch</td></tr>
<tr><td><kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>B</kbd></td><td>Show Base Pitch</td></tr>
</table>
<h2 id="accessibility">Accessibility (Screen Reader)</h2>
<p>These piano-roll shortcuts are active only when a screen reader (NVDA, JAWS, Narrator or VoiceOver) is running.
While active, <kbd>,</kbd> and <kbd>.</kbd> (or <kbd>Option</kbd>+<kbd>1</kbd>&ndash;<kbd>0</kbd>) choose which property
<kbd>Cmd</kbd>+<kbd>Up</kbd> and <kbd>Cmd</kbd>+<kbd>Down</kbd> edit, and every change is spoken aloud. The commands below that have a name in
<a href="preferences.html#keyboard">Preferences</a> are listed there under <b>Accessibility</b> while a screen reader is running, and their keys can be changed.</p>
<table><tr><th>Shortcut</th><th>Command</th></tr>
<tr><td><kbd>F6</kbd> / <kbd>Shift</kbd>+<kbd>F6</kbd></td><td>Cycle focus between Toolbar, Piano Roll, Parameters Panel and Tracks Panel (and the menu bar in the standalone app on Windows and Linux)</td></tr>
<tr><td><kbd>F10</kbd> or <kbd>Alt</kbd>+<kbd>F</kbd> / <kbd>Alt</kbd>+<kbd>E</kbd></td><td>Open the File / Edit menu (standalone app on Windows and Linux; works without a screen reader too). With a screen reader, <kbd>Alt</kbd> on its own also opens File</td></tr>
<tr><td><kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>P</kbd></td><td>Show or hide the Parameters panel</td></tr>
<tr><td><kbd>Left</kbd> / <kbd>Right</kbd></td><td>Select previous / next note (hold <kbd>Shift</kbd> to extend selection). In polyphonic takes, steps through each note inside a chord before moving to the next chord</td></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>Home</kbd> / <kbd>Cmd</kbd>+<kbd>End</kbd></td><td>Jump to first / last note</td></tr>
<tr><td><kbd>N</kbd> / <kbd>Shift</kbd>+<kbd>N</kbd></td><td>Jump to next / previous out-of-tune note</td></tr>
<tr><td><kbd>Option</kbd>+<kbd>[</kbd> / <kbd>Option</kbd>+<kbd>]</kbd></td><td>Jump to previous / next chord group (polyphonic takes)</td></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>Up</kbd> / <kbd>Down</kbd></td><td>Adjust the active property (<kbd>Shift</kbd>+<kbd>Cmd</kbd> for fine step, <kbd>Option</kbd>+<kbd>Shift</kbd> for coarse step); <kbd>Option</kbd>+<kbd>Cmd</kbd>+<kbd>Up</kbd> / <kbd>Down</kbd> always nudges pitch chromatically by 1 semitone bypassing scale snap</td></tr>
<tr><td><kbd>,</kbd> / <kbd>.</kbd></td><td>Cycle active editing property (Pitch, Fine Pitch, Note Start/End/Duration, Pitch Drift, Vibrato, Formant, Amplitude, Sibilant Balance, Left/Right Slope, Left/Right Smooth; in polyphonic takes: Pitch, Fine Pitch, Note Start/End/Duration, Amplitude)</td></tr>
<tr><td><kbd>F</kbd></td><td>Toggle between Pitch and Fine Pitch mode</td></tr>
<tr><td><kbd>Option</kbd>+<kbd>1</kbd>&ndash;<kbd>9</kbd>, <kbd>Option</kbd>+<kbd>0</kbd></td><td>Select editing property directly</td></tr>
<tr><td><kbd>Cmd</kbd>+<kbd>Left</kbd> / <kbd>Right</kbd></td><td>Nudge Note End (<kbd>Shift</kbd>+<kbd>Cmd</kbd>+<kbd>Left</kbd>/<kbd>Right</kbd> for Note Start)</td></tr>
<tr><td><kbd>Q</kbd> / <kbd>Shift</kbd>+<kbd>Q</kbd></td><td>Snap selected notes to pitch centre / open Correct Pitch Macro</td></tr>
<tr><td><kbd>K</kbd> / <kbd>Shift</kbd>+<kbd>K</kbd></td><td>Split selected note at playhead (or at the largest pitch jump / midpoint when playhead is outside the note) / merge selected notes (vocal mode)</td></tr>
<tr><td><kbd>R</kbd> / <kbd>Shift</kbd>+<kbd>R</kbd></td><td>Restore the active property / restore all edits on selected notes</td></tr>
<tr><td><kbd>Shift</kbd>+<kbd>F10</kbd></td><td>Open Restore / context menu for selected notes</td></tr>
<tr><td><kbd>Delete</kbd> / <kbd>Backspace</kbd></td><td>Mute / unmute selected notes or delete pasted copy (polyphonic takes)</td></tr>
<tr><td><kbd>P</kbd> / <kbd>Shift</kbd>+<kbd>P</kbd></td><td>Preview selected note / toggle automatic note preview while navigating</td></tr>
<tr><td><kbd>Enter</kbd></td><td>Edit focused chord (in Chord Track navigation mode)</td></tr>
<tr><td><kbd>G</kbd> / <kbd>Shift</kbd>+<kbd>G</kbd></td><td>Move playhead to selected note / select note at playhead</td></tr>
<tr><td><kbd>[</kbd> / <kbd>]</kbd></td><td>Step playhead backward / forward (hold <kbd>Shift</kbd> for full bar)</td></tr>
<tr><td><kbd>B</kbd> / <kbd>C</kbd></td><td>Toggle Breath note navigation (vocal mode; adjust gain with <kbd>Cmd</kbd>+<kbd>Up</kbd>/<kbd>Down</kbd>) / Chord Track navigation</td></tr>
<tr><td><kbd>S</kbd> / <kbd>I</kbd> / <kbd>Shift</kbd>+<kbd>I</kbd> / <kbd>T</kbd></td><td>Speak pitch and cents / full note inspector / reference comparison (pinned ARA tracks in Track view, or visible MIDI reference) / timeline and transport status</td></tr>
<tr><td><kbd>H</kbd></td><td>Speak keyboard shortcut help</td></tr>
</table>
<p>In the <b>Tracks</b> panel, use <kbd>Up</kbd> and <kbd>Down</kbd> to move through tracks, <kbd>Enter</kbd> or <kbd>Space</kbd> to switch the active track, and <kbd>P</kbd> to pin or unpin a track as a reference.</p>
<p>For mouse actions with modifier keys, see <a href="mouse.html">Mouse and trackpad</a>.</p>
""")

# ---------------------------------------------------------------- Mouse
page("mouse", "Mouse and Trackpad", """
<table><tr><th>Where</th><th>Action</th><th>Result</th></tr>
<tr><td rowspan="6">Note (Main Tool)</td><td>Click</td><td>Select the note</td></tr>
<tr><td><kbd>Cmd</kbd>-click</td><td>Add to / remove from the selection</td></tr>
<tr><td>Drag up/down</td><td>Change pitch (snapped if Drag Snap is on)</td></tr>
<tr><td><kbd>Option</kbd>-drag</td><td>Change pitch with snapping inverted</td></tr>
<tr><td>Double-click</td><td>Snap to pitch centre / scale / MIDI reference</td></tr>
<tr><td>Right-click</td><td>Select it and open Restore Original and the tool menu</td></tr>
<tr><td rowspan="3">Empty canvas</td><td>Drag</td><td>Box-select notes</td></tr>
<tr><td><kbd>Cmd</kbd>-drag</td><td>With no note selected: zoom (sideways for time, up or down for pitch). With notes selected: add a box to the selection</td></tr>
<tr><td><kbd>Option</kbd>-drag</td><td>Pan the view (not while any note is selected)</td></tr>
<tr><td>Note handle</td><td>Drag / double-click</td><td>Change / reset that handle (see <a href="note-handles.html">Note Handles</a>)</td></tr>
<tr><td>Note with its handles showing</td><td>Hold <kbd>Option</kbd></td><td>Show Left/Right Slope handles in place of Pitch Drift and Fine Pitch</td></tr>
<tr><td>Breath note</td><td>Drag / double-click</td><td>Change / reset the breath level</td></tr>
<tr><td>Note (Separation Tool)</td><td>Click inside / on a boundary</td><td>Split / merge notes</td></tr>
<tr><td>Note edge (Timing Tool)</td><td>Drag</td><td>Move or stretch in time; <kbd>Option</kbd> inverts grid snap</td></tr>
<tr><td>Timeline</td><td>Click</td><td>Move the playhead</td></tr>
<tr><td>Loop bar</td><td>Drag</td><td>Set the loop range</td></tr>
<tr><td>Timeline or canvas</td><td>Middle-button drag</td><td>Scrub (move the playback cursor), or move the view if set to the hand tool in Preferences</td></tr>
<tr><td>Anywhere in the piano roll</td><td>Scroll / <kbd>Shift</kbd>+scroll</td><td>Scroll vertically / horizontally</td></tr>
<tr><td>Anywhere in the piano roll</td><td><kbd>Cmd</kbd>+scroll / <kbd>Shift</kbd>+<kbd>Cmd</kbd>+scroll</td><td>Zoom time / pitch around the pointer</td></tr>
<tr><td>Anywhere in the piano roll</td><td>Pinch (trackpad)</td><td>Zoom time</td></tr>
<tr><td>Piano keys / timeline</td><td>Scroll</td><td>Zoom vertically / horizontally</td></tr>
<tr><td>Sliders and value fields</td><td>Double-click</td><td>Reset to default</td></tr>
</table>
<p>The wheel, ruler-zoom and middle-button gestures above are the defaults; change them in <a href="preferences.html#mouse">Preferences</a>.</p>
""")

# ---------------------------------------------------------------- Languages
page("languages", "Languages", """
<p>PitchNet's interface is available in English, Espa&ntilde;ol, &#26085;&#26412;&#35486;, &#54620;&#44397;&#50612;, Portugu&ecirc;s,
&#1056;&#1091;&#1089;&#1089;&#1082;&#1080;&#1081;, &#31616;&#20307;&#20013;&#25991; and &#32321;&#39636;&#20013;&#25991;.</p>
<p>Choose the language in <a href="parameters.html#language">Parameters &rsaquo; Language</a>. <b>System default</b> follows your
operating system's language. The change applies immediately.</p>
<p>Translations are JSON files in <code>Resources/lang</code>. To add or improve a translation, copy <code>en.json</code>,
translate the values and open a pull request on <a href="https://github.com/SessionLoops/PitchNet">GitHub</a>.</p>
""")

# ---------------------------------------------------------------- Glossary
page("glossary", "Glossary", """
<dl>
<dt id="analysis"><b>Analysis</b></dt><dd>Detecting the pitch, voicing and notes of a recording. See <a href="analysis.html">How analysis works</a>.</dd>
<dt><b>ARA</b></dt><dd>Audio Random Access: a plug-in extension that lets PitchNet read audio straight from the host. See <a href="plugin.html#ara">ARA mode</a>.</dd>
<dt><b>AI Access</b></dt><dd>The panel behind the <b>AI</b> button that lets AI apps on your computer read and edit the open take. See <a href="ai-access.html">AI apps (MCP)</a>.</dd>
<dt><b>Base pitch</b></dt><dd>The smooth curve made by the notes' pitches, without the detail inside each note.</dd>
<dt><b>Breath note</b></dt><dd>A breath between notes, drawn as its own note so its level can be changed.</dd>
<dt><b>Cent</b></dt><dd>One hundredth of a semitone.</dd>
<dt><b>Delta pitch</b></dt><dd>The difference between the pitch curve and the base pitch &ndash; drift, vibrato and other detail.</dd>
<dt><b>F0</b></dt><dd>Fundamental frequency: the pitch of a voiced sound.</dd>
<dt><b>Formant</b></dt><dd>Resonances of the voice that give it its tone colour and vowel sound, independent of pitch.</dd>
<dt><b>Frame</b></dt><dd>The unit of analysis: 512 samples (about 11.6&nbsp;ms at 44.1&nbsp;kHz).</dd>
<dt><b>GAME</b></dt><dd>The neural note-segmentation model PitchNet uses to split pitch into notes.</dd>
<dt><b>MCP</b></dt><dd>Model Context Protocol: the way AI apps such as Claude and Codex use tools in other programs. PitchNet offers its editing as MCP tools. See <a href="ai-access.html">AI apps (MCP)</a>.</dd>
<dt id="note"><b>Note</b></dt><dd>A stretch of audio at one pitch, shown as a blob in the piano roll. Notes are what you edit.</dd>
<dt><b>Pitch Center</b></dt><dd>The average pitch of a note, which Double Click Snap and Correct Pitch move to a target.</dd>
<dt><b>Pitch Drift</b></dt><dd>Slow pitch wandering within a note.</dd>
<dt><b>Pitch Modulation</b></dt><dd>Faster pitch movement within a note, mostly vibrato.</dd>
<dt><b>Preferences</b></dt><dd>Mouse, playback and keyboard settings, opened from the Parameters panel. See <a href="preferences.html">Preferences</a>.</dd>
<dt><b>Polyphonic</b></dt><dd>Audio with several notes at once. See <a href="polyphonic.html">Polyphonic editing</a>.</dd>
<dt><b>PSOLA</b></dt><dd>Pitch-Synchronous Overlap-Add, the DSP method behind the Classic engine.</dd>
<dt><b>Shortcut set</b></dt><dd>A named, saved collection of <a href="preferences.html#sets">Preferences</a> that can be exported to a <code>.pitchnetshortcuts</code> file and imported elsewhere.</dd>
<dt><b>Sibilance</b></dt><dd>Hissing consonants such as &ldquo;s&rdquo; and &ldquo;sh&rdquo;.</dd>
<dt><b>Take</b></dt><dd>One analysed recording (a file, a captured passage, or an ARA clip).</dd>
<dt><b>Vocoder</b></dt><dd>A model that turns a spectrum and pitch back into audio. PitchNet uses PC-NSF-HiFiGAN for AI Resynthesis.</dd>
</dl>
""")

# ---------------------------------------------------------------- Troubleshooting
page("troubleshooting", "FAQ and Troubleshooting", """
<h2>Frequently asked questions</h2>
<h3>Does PitchNet change my original file?</h3>
<p>No. Edits are stored in the project (or the DAW session) and applied when you play or export.</p>
<h3>Why are some parts of a note hatched, without a pitch line?</h3>
<p>Those frames are breaths or sibilants. They keep the original recording, so there is no pitch to show. See <a href="breaths-sibilance.html">Breaths and sibilants</a>.</p>
<h3>Two syllables became one note (or one note became two).</h3>
<p>Use the <a href="edit-tools.html#split">Note Separation Tool</a> (<kbd>2</kbd>): click inside a note to split it, click a boundary to merge.</p>
<h3>Large pitch changes sound rough.</h3>
<p>Switch the engine to <b>AI Resynthesis</b> in <a href="parameters.html#rendering">Parameters &rsaquo; Rendering</a>.</p>
<h3>Editing is slow.</h3>
<p>On a Mac, set <b>Device</b> to <b>Auto</b> in <a href="parameters.html#rendering">Parameters &rsaquo; Rendering</a>; on Windows, choose a GPU there. Or use the <b>Classic</b> engine, which needs no model.
On Windows, PitchNet uses the GPU by default unless you chose the CPU; if editing is slow, check that <b>Device</b> is not set to CPU.</p>
<h3>On a Mac, PitchNet or my DAW crashes when AI Resynthesis renders.</h3>
<p>Open it again: after a crash while the GPU may have been in use, <b>Device: Auto</b> avoids the GPU until you update PitchNet or macOS.
If you had chosen <b>GPU</b>, change <b>Device</b> to <b>Auto</b>, <b>Neural Engine</b> or <b>CPU</b> in <a href="parameters.html#rendering">Parameters &rsaquo; Rendering</a>.
See <a href="rendering.html#device-macos">Device on macOS</a>.</p>
<h3>Part of a note shows an octave too high or too low.</h3>
<p>PitchNet already corrects short octave jumps in the detected pitch (see <a href="analysis.html">How analysis works</a>). For a longer one, redraw that part
with the <a href="pitch-drawing.html">Pitch Drawing Tool</a> (<kbd>3</kbd>).</p>
<h3>In the plug-in, Play/Pause shows &ldquo;Space (handled by your DAW)&rdquo;.</h3>
<p>That is on purpose: in the plug-in on macOS and Windows, <kbd>Space</kbd> plays and stops your DAW. To give Play/Pause a key of its own,
click it in <a href="preferences.html#keyboard">Preferences</a> and press a key.</p>
<h3>Can Space take me back to where I started playing?</h3>
<p>Yes. Turn on <b>Space stops and returns to where playback started</b> in <a href="preferences.html#playback">Preferences</a>.</p>
<h3>The wheel scrolls or zooms differently from my DAW.</h3>
<p>Change which modifier each wheel action takes in <a href="preferences.html#mouse">Preferences</a>, and save it as a shortcut set.</p>
<h3>My AI app can't reach PitchNet.</h3>
<p>Check that PitchNet is open with <b>Allow AI apps to edit</b> turned on (the <b>AI</b> button is orange), and in the plug-in that its window is open.
If several PitchNet windows are open, the AI app asks which one to work on. If the app's tools only appear in a new session, start one.
See <a href="ai-access.html">AI apps (MCP)</a>.</p>
<h3>PitchNet does not appear in Pro Tools.</h3>
<p>In Pro Tools versions before 2024.6, which do not host third-party ARA plug-ins, PitchNet appears as a regular AAX insert; use
<a href="plugin.html#capture">Capture mode</a>. Builds before 1.0.1 did not appear in those versions at all, so update PitchNet. AAX is only included in builds made with the AAX SDK.</p>

<h2>Error messages</h2>
<table><tr><th>Message</th><th>What to do</th></tr>
<tr><td>Missing model file / Model load failed / GAME models were not found</td><td>The installation is incomplete. Reinstall PitchNet. If you built it yourself, check that <code>Resources/models</code> contains every model (see <a href="building.html">Building</a>).</td></tr>
<tr><td>Failed to extract pitch (F0)</td><td>Choose the CPU device in <a href="parameters.html#rendering">Parameters &rsaquo; Rendering</a> and try again. PitchNet already retries on the CPU once; if that also fails, the log has details.</td></tr>
<tr><td>Inference failed</td><td>Check the inference device settings (CPU/CUDA/DirectML) or model compatibility.</td></tr>
<tr><td>Audio file missing</td><td>Click <b>Locate Audio</b> and choose the file in its new place.</td></tr>
<tr><td>Audio file changed</td><td>Choose <b>Use Saved Edits</b> or <b>Re-analyze</b>. See <a href="projects.html#save">Saving projects</a>.</td></tr>
<tr><td>Project opened, but applying saved pitch edits failed</td><td>Click <b>Re-analyze</b> to rebuild the pitch data.</td></tr>
<tr><td>No notes to export</td><td>Open and analyse audio before exporting MIDI.</td></tr>
<tr><td>Could not open file for writing / Failed to write audio data</td><td>Choose another export folder, or check that the file is not open in another app.</td></tr>
<tr><td>PitchNet could not open a connection for AI apps.</td><td>AI access stays off. Try turning it on again; if it keeps failing, the log has details.</td></tr>
<tr><td>5-minute capture limit reached</td><td>Stop playback to analyse; record the remainder in a new take.</td></tr>
</table>

<h2>Log files</h2>
<p>PitchNet writes a log for each session to <code>~/Library/Logs/PitchNet</code> on macOS, <code>%APPDATA%\\PitchNet\\Logs</code> on Windows
and <code>~/.config/PitchNet/logs</code> on Linux. Attach the log when you
<a href="https://github.com/SessionLoops/PitchNet/issues">report a problem</a>.</p>
""")

# ---------------------------------------------------------------- Building
page("building", "Building from Source", """
<p>PitchNet is built with CMake. You need CMake 3.22+, a C++17 compiler and Git.</p>
<table><tr><th>Platform</th><th>Requirements</th></tr>
<tr><td>Windows</td><td>Visual Studio 2019+ with the C++ workload, Windows SDK</td></tr>
<tr><td>macOS</td><td>Xcode and the command line tools</td></tr>
<tr><td>Linux</td><td>GCC or Clang, ALSA development libraries</td></tr>
</table>
<pre><code>git clone https://github.com/SessionLoops/PitchNet.git
cd PitchNet
git submodule update --init --recursive
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release</code></pre>
<p>On macOS you can also generate an Xcode project with <code>cmake -B build-xcode -G Xcode</code> and run the <b>PitchNet</b> scheme.</p>

<h2>Options</h2>
<table><tr><th>Flag</th><th>Effect</th></tr>
<tr><td><code>-DUSE_CUDA=ON</code></td><td>CUDA execution provider (Windows)</td></tr>
<tr><td><code>-DUSE_DIRECTML=ON</code></td><td>DirectML execution provider (Windows)</td></tr>
<tr><td><code>-DUSE_ASIO=ON</code></td><td>ASIO audio (Windows)</td></tr>
<tr><td><code>-DONNXRUNTIME_VERSION=&hellip;</code></td><td>Override the ONNX Runtime version (downloaded during configure)</td></tr>
<tr><td><code>AAX_SDK_PATH</code></td><td>Builds AAX when set to a valid AAX SDK</td></tr>
</table>
<p>CUDA and DirectML cannot be enabled together. ARA is enabled when the <code>third_party/ARA_SDK</code> submodule is present.</p>

<h2>Models</h2>
<p>The build expects these files in <code>Resources/models</code> and stops if one is missing:
<code>astra_f0.onnx</code>, <code>pc_nsf_hifigan.onnx</code> (on macOS <code>pc_nsf_hifigan.mlmodelc</code>, the CoreML build, from the repository's
<code>models</code> release) and the <code>GAME/</code> folder (downloaded by CMake when missing).
The optional <code>basic_pitch_nmp.onnx</code> and <code>yamnet.onnx</code> are downloaded by CMake when missing.</p>
<p><code>swift_f0.onnx</code>, <code>fcpe.onnx</code> (with its <code>cent_table.bin</code> and <code>mel_filterbank.bin</code>) and <code>rmvpe.onnx</code> are not needed: SwiftF0, FCPE and RMVPE are alternative pitch detectors
that only debug builds can select. Release builds always use AstraF0.</p>
""")

# ---------------------------------------------------------------- Credits
page("credits", "Credits and License", """
<h2>License</h2>
<p>PitchNet is free software, distributed under the <a href="https://www.gnu.org/licenses/agpl-3.0.html">GNU Affero General Public License, version 3</a>.
When you convey copies or modified versions, keep the copyright, license and attribution notices, and make the corresponding source available as the AGPLv3 requires.</p>

<h2>Origin</h2>
<p>PitchNet is a modified derivative of <a href="https://github.com/KCKT0112/HachiTune">HachiTune</a>, developed by the HachiTune contributors,
with later changes by Session Loops and other contributors.</p>

<h2>Models and libraries</h2>
<ul>
<li><a href="https://github.com/openvpi/GAME">GAME</a> &ndash; note segmentation, by OpenVPI.</li>
<li><a href="https://github.com/openvpi/vocoders">PC-NSF-HiFiGAN</a> &ndash; neural vocoder, by OpenVPI.</li>
<li><a href="https://github.com/yxlllc/RMVPE">RMVPE</a> &ndash; pitch estimation, by yxlllc.</li>
<li><a href="https://github.com/KdaiP/AstraF0">AstraF0</a> &ndash; pitch estimation, by KdaiP (MIT).</li>
<li>FCPE and SwiftF0 &ndash; pitch estimation; alternatives in debug builds.</li>
<li><a href="https://github.com/spotify/basic-pitch">Basic Pitch</a> &ndash; note evidence for polyphonic analysis, by Spotify (Apache-2.0).</li>
<li>YAMNet &ndash; input-type classification.</li>
<li><a href="https://github.com/avaneev/r8brain-free-src">r8brain-free-src</a> &ndash; sample-rate conversion, by Aleksey Vaneev (MIT).</li>
<li><a href="https://juce.com">JUCE</a> &ndash; application and plug-in framework; ONNX Runtime &ndash; model inference.</li>
</ul>
<p>The full list is in <b>PitchNet &rsaquo; About PitchNet</b> and in <code>THIRD_PARTY_NOTICES.txt</code>.</p>

<h2>About this manual</h2>
<p>The layout of this manual follows the <a href="https://manual.audacityteam.org/">Audacity Reference Manual</a>.
Corrections are welcome as pull requests to the <code>docs/manual</code> folder on GitHub.
The vocal in the screenshots is from the <a href="https://zenodo.org/record/5578807">vocadito</a> dataset (Bittner et al.).</p>
""")

# ---------------------------------------------------------------- Navigation
NAV = [
    ("Manual", ["index"]),
    ("Using PitchNet", ["getting-started", "tutorial-first-edit", "projects", "plugin", "ai-access"]),
    ("PitchNet Window", ["menus", "toolbar", "edit-tools", "piano-roll", "parameters", "tracks"]),
    ("Editing", ["note-handles", "correct-pitch", "pitch-drawing", "timing", "breaths-sibilance"]),
    ("Analysis & Sound", ["analysis", "polyphonic", "rendering", "chord-track", "midi"]),
    ("Customizing", ["settings", "preferences", "shortcuts", "mouse", "languages"]),
    ("Reference", ["glossary", "troubleshooting", "building", "credits"]),
]
