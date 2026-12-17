# Airloom

An instrument for live, looping, ambient performance on Windows: play loops and samples in
groups, record new loops from a mic or plug-in instruments in time, shape everything with effects,
and move between scenes - from the screen, any MIDI keyboard or controller, or both. Open source.

![Airloom: groups of loops and samples, scenes along the top, live inputs and instruments in the dock below](docs/screenshot.png)

## Get Airloom

The ready-to-install version is in the [shop](https://headless-uaqvmbpihri-innerrelix-140a.wix-site-host.com/products/airloom):
a ZIP with the Windows installer. It installs just for you (no administrator prompt), adds Airloom to the Start menu,
can put a shortcut on the desktop, and makes sets (`.airloom`, `.airloompack`) open in Airloom with a double-click.
Uninstall it from Windows Settings > Apps; your sets, recordings and settings stay.

Windows 10 or 11, 64-bit. Until the builds are signed, Windows may say "Windows protected your PC": click *More info* >
*Run anyway*. You can also build it yourself from this source code (below).

## Build

Requires Visual Studio 2022 or 2026 (Desktop C++ workload), CMake 3.22+, and JUCE 8 at `C:\JUCE`
(override with `-DJUCE_DIR=...`). Keep the build folder on a short path (MSBuild breaks past 260 chars), and out of Temp, which Windows clears:

```
cmake -S . -B %LOCALAPPDATA%\Airloom-build -A x64
cmake --build %LOCALAPPDATA%\Airloom-build --config Release
```

The app is at `%LOCALAPPDATA%\Airloom-build\LiveRig_artefacts\Release\Airloom.exe`. It has the C++ runtime built in,
so it runs on any Windows 10/11 PC with nothing else to install.

Self-test (renders test signals through the real effects, looper and Fire pad code, draws the
panels to pictures in `%TEMP%`, and plays a note on Vital if it's installed; writes a pass/fail report;
can run while the app is open):

```
"Airloom.exe" --fx-selftest "%TEMP%\airloom-selftest.txt"
```

## Releasing

`powershell -ExecutionPolicy Bypass -File package.ps1` builds, runs the self-test, and makes
`Release\Airloom-Setup-<version>.exe` (with [Inno Setup 6](https://jrsoftware.org/isinfo.php):
`winget install JRSoftware.InnoSetup`) and `Release\Airloom for Windows.zip`. The version comes
from `project(... VERSION x.y.z)` in `CMakeLists.txt`; the installer is `Packaging\Airloom.iss`.

On GitHub, `.github/workflows/build.yml` does the same on every push (the files are kept with the
run) and, for a tag like `v1.0.0`, makes a draft release with both files attached: bump the version,
commit, `git tag v1.0.0`, `git push origin v1.0.0`, then check the draft and publish it.

**Signing**, so Windows stops warning about an unknown publisher: open-source projects can get a
free certificate through [SignPath Foundation](https://signpath.org) once the repository is public.
After they accept it, add their signing step to the workflow (where it's marked). With a certificate
of your own, `package.ps1 -Sign "signtool sign /fd sha256 /tr http://timestamp.digicert.com /td sha256 /a"`
signs the program and the installer.

## Licence

Airloom is free software under the [GNU Affero General Public License v3](LICENSE). It's built
on [JUCE](https://juce.com), used under the same licence, and hosts VST3 plug-ins through the
VST3 SDK (MIT). VST is a registered trademark of Steinberg Media Technologies GmbH.

## How it works

```
 SAMPLES   | PADS       [row vol][mute] | [E maj warm  ] [A min soft  ] [C maj airy ] [+]  | MASTER
 (all your |                            | [PLAY ][XF]    [STOP ][XF]    [PLAY ][XF]        |
  loaded   |                            | [--volume--]   [--volume--]   [--volume--]       |
  samples) | AMBIENT    [grp vol][mute] | [Rain] [Stream] [Birds] [+]                        |
           | TONES      [grp vol][mute] | [Alpha 10Hz] [Theta 6Hz] [+]                       |
           | ONE-SHOTS  [grp vol][mute] | [Bowl 1x] [Chime 1x] [Gong 1x] [+]                 |
```

- **Samples panel (left):** drop audio files or whole folders on it, or use Add files / Add folder. Everything you
  load for the set lives here. Each sample shows which groups use it. Samples are shown in **folders** - at first the
  folder each is in on disk (a saved set has one per group). Click a folder to open or close it. Right-click samples >
  **Move to folder** (or drag them onto a folder) to sort them into folders of your own; right-click a folder to
  rename or remove it (its samples go back to their own folders) or make a new one. Files are never moved: the folders
  are saved with the set. A folder with a playing sample in it shows a dot, even closed.
- **Groups** (loop, input and instrument groups) can go anywhere: **drag a group by its name** and drop it - an
  outline shows where it lands, and it stays exactly there. Near another group's edge it snaps to it: beside it or
  below it, tops or sides lined up. Groups never overlap: one dropped onto another (or that grows into the next)
  pushes just the group in the way down. **Settings > Layout > Rearrange groups to fit the window** (on by default) slides groups
  in and wraps channels when the window gets narrower; turn it off to keep the layout exactly as it is at the
  current size - a smaller window then scrolls sideways instead of moving anything (saved with the set). Collapsing a group pulls the groups under it up to close the space;
  expanding it pushes them back where they were. Drag
  a group's **right edge** to set how many columns its grid has (6 channels as 6x1, 3x2, 2x3...); double-click the
  edge to go back to automatic. The **<** button folds the
  samples list into a thin strip to give the groups more room (click the strip to open it again).
- Each group is a layer, with its own volume fader, meter and mute on the left. A new set starts with a
  **Samples** group and a **Live Loops** group (where loops recorded with no key land). Right-click a group's name for its card: rename it, recolour it, remove it, or add a channel.
  **GROUP** (in the header) adds one (up to 8).
- **Collapse a group** with the arrow by its name (or *Collapse* in its name menu; *Collapse all groups* /
  *Expand all groups* do every group). A collapsed group is a short bar: its name, MUTE and FX, and a tile per
  channel that lights while it plays - click a tile to play or stop it, right-click for its menu. The group fader
  and its MIDI control keep working. The set remembers which groups are collapsed. Input and instrument groups collapse the
  same way: each strip becomes a tile, lit while it's live (unmuted, and for an input, monitored) - click a tile to
  mute or unmute that strip.
- **Channels** each hold one sample with its own volume. Drag samples from the panel (or straight from Explorer) onto
  a channel, or onto a group to fill its empty channels. **+** at the end of a group adds a channel. Right-click a channel's
  name (or click its ... button) to open its **card**: everything for that channel in tiles - Sample, Playback, Tempo
  and key, Make something new (Chop to pads, Auto-chop, Overdub) and Channel (move, clear, remove). Buttons that are lit
  show how it's set, and the card stays open, so you can make several changes in a row; Esc or a click outside closes
  it. **Everything as a menu...** on the card shows the same options as one menu.
- **Groups, inputs and instruments** have cards too: right-click a group's, input's or instrument's name. A loop group's
  card has *Group* (rename, colour, plug-in effect, collapse, remove), *Channels* (add, Switch, Choke, Assign to pads)
  and *PERFORM* (Duck, PERFORM on it). An input's has where it comes in, its plug-in effect, how its loops record and
  PERFORM; an instrument's has the plug-in, where its notes come from, the sustain pedal, its key, recording and
  PERFORM. Wherever this manual says a group's, input's or instrument's *menu*, it's on its card, and under
  **Everything as a menu...**.
- **Drag a channel** (by its name or background) to reorder it within its group or move it to another group; a line in
  the group's colour shows where it will land. A playing loop keeps playing when reordered; moved to another group, it
  fades out and back in there.

## Playing

- **PLAY / STOP** fades a loop in or out over the **Fade time**. Loops in the same group play together.
- **XF** (auto crossfade) fades that channel in while every other loop in the group fades out over the fade time.
- **Switch groups** (group menu > *Switch: one loop at a time*): PLAY brings a loop straight in - no fade - on the next
  beat or bar (as **Loops in** says), from its top, and every other loop in the group stops at that same moment. Put a
  sustained chord in each channel and play chord progressions, or a drum part per song section and move between them.
  Pressing the loop that's playing stops it on the next beat or bar. One-shots in the group play as usual. A Switch
  group shows **SWITCH** under its name.
- For a **manual crossfade**, move the channel faders yourself. Each channel is a mixer strip with its own vertical
  fader and level meter; the group's fader and meter sit at the left of the group. A channel with its own **FX**
  is metered after them (so a reverb tail shows); the group meter shows the group after its FX and fader.
- **One-shots** (marked `1x`) play once on top of everything; each has its own volume, plus the group's fader.
- **Channel FX:** every channel (loops, live loops, one-shots) has its own **FX** button with the full effects chain,
  applied before the group's FX. Up to 16 channels per group can have their own effects at once; tails ring out after a
  channel stops. The button lights in the group's colour when something's on. As on a mixer, the channel's fader comes
  **after** its effects, so pulling it down turns the reverb and delay tails down too.
- **Safety net:** if an effect ever produces something out of control (an invalid or hugely over-full-scale signal),
  Airloom empties that effect at once instead of letting it ring, shows a message and notes it in the crash log.
- **Edit sample:** a channel's card > **Edit sample...** shows its waveform. Drag the bars at either edge to **trim** the
  start and end (cuts land where the sound crosses zero, so they don't click; for loops, **Snap to beats** keeps the
  length a whole number of beats at the set's BPM), and the dots at the top to **fade** in and out. **Gain** and
  **Normalise** (loudest moment to just under full scale) set its level before the fader; **Reset** goes back to the
  whole sample. **PLAY** plays the channel itself, and a playing loop crossfades to each change in time. Nothing is
  written into the file - it's saved with the channel - and it works with reverse (the start is where it starts
  playing), smooth loop points and channel FX. Overdubbing a trimmed loop records the trimmed version.
- **Zooming in the sample editor:** the mouse wheel over the waveform zooms in and out around the pointer, down to
  5 ms across, where the wave itself shows; **+** / **-**, **WHOLE** (or double-click), and **START** / **END** to jump
  close in on a trim handle. Shift + wheel, or dragging the waveform, scrolls. The exact start and end times are at the
  top; the arrow keys move the last handle you touched by 1 ms (10 ms with Shift).
- **Seeing where it plays:** a ruler along the top of the sample editor shows the time (down to milliseconds when
  zoomed in), and loops show bar numbers at their bar lines. While the channel plays, a white **needle** moves across
  the waveform with its time beside it - a loop as it goes round, stretched to the tempo or not, and a one-shot from
  when it's fired - and the **CUE** preview has an orange one. Play it, watch where the hit you want falls, and put the
  cut there. The beat lines count from the start of the trim; while you drag the start they stay where they were, so
  only the cut moves, and they count from the new start once you let go.
- **Reverse:** a channel's card > **Play reversed** flips the sample (it crossfades over if playing). The channel
  shows `REV`. Works with smooth loop points and overdubs; recorded files stay forwards on disk.
- **Samples that aren't cut as loops:** right-click the channel name > **Smooth loop point** and pick a blend time
  (0.5-8 s). The end of the sample is blended into its start so it repeats without a jump; the channel shows `~`.
  Longer blends are smoother but shorten the loop by that much (at most a third of the sample).
- Each group has its own **colour**, one of 16 (change it from the group name menu); a new group gets whichever
  colour is used least.
- **Muted** strips and groups read **MUTED** on a grey key and fade back (a muted group's channels fade with it), so
  what's live stands out. Red is kept for recording, STOP ALL and MUTE OUT. Buttons stay quiet until they're on. A playing channel lights up in its group's
  colour; amber means fading in or loading.
- The window resizes freely. **Ctrl +** / **Ctrl -** zoom the whole interface, **Ctrl 0** resets (also in Settings > Look);
  the zoom is remembered.
- **Settings > Look > Theme** changes the colours straight away: **Graphite** (the original), **Midnight** (blue), **Ember** (warm),
  **Forest** (green), **Night** (dimmer everything, for a dark room) and **High contrast** (brighter text and edges, for
  bright stage light or daylight). Each theme has its own take on the 16 group colours - cooler in Midnight, warmer in
  Ember, softer in Forest, dimmer in Night, stronger in High contrast - but each keeps its hue, so a group is still
  recognisably its colour. The theme is remembered on this computer.
- **STOP ALL** fades everything out over the fade time. **Esc** is a quick 1.5 s panic fade.
- Samples are loaded into memory in the background as soon as they're on a button, so presses respond instantly.

## Live inputs and effects

- **The LIVE dock:** interface inputs and hosted instruments sit in their own groups in a dock along the bottom, under
  the loop groups and the samples list (the main area is for loops). The **v** button (or a click on its bar) folds it:
  every group becomes a short bar with a named tile for each input and instrument (click one to mute or unmute it),
  so it takes little room but still shows what's there; **^** opens it again - remembered on this computer. Drag a group by its name to move it along the dock; wider than the window, the dock scrolls sideways.
- **Live groups:** interface inputs and hosted instruments sit in their own groups.
  A new set has an **Inputs** group and an **Instruments** group; **GROUP** > *Input group* or *Instrument group*
  adds more (up to 8 live groups), e.g. "Synths" and "Drones". Like a loop group, each has a **fader**, meter,
  **MUTE** and **FX** on its left that act on everything in it (Space sends included), and **+** to add an input or
  instrument to it. Right-click its name to rename it, recolour it or remove it (its strips move to another group of the
  same kind); drag its name to move it, and its right edge to set how many strips sit on a line. Move a strip to
  another group from its name menu > *Move to group*, or **drag the strip** (by its name or background) to reorder it
  in its group or drop it into another - a line in the group's colour shows where it will land. Live group faders and mutes can be MIDI-learned and are saved
  in scenes. Sets from before live groups open with their inputs in an Inputs group where the old panel was and
  their instruments in an Instruments group.
- **Muted instruments rest:** once a muted instrument (or one in a muted group) has faded out, its plug-in stops
  running until it's unmuted, so a muted group of synths costs no CPU. An armed instrument keeps running (recording
  takes it before the mute). Waking up it gets "all notes off", so nothing played before the mute hangs on.
- The **Inputs** group starts with two input channels, **Mic** (interface input 1) and **Instrument** (input 2).
  Each has its own fader, a meter, mute, **MONITOR** and **FX**. Input and instrument meters show **what you hear**:
  after the effects, the fader and mute.
- **MONITOR** is off by default so a mic can't feed back when the app opens. With monitoring off the meter shows the
  input itself instead, so you can set your interface gain first, then switch MONITOR on.
- Right-click an input's name to rename it or choose its source: input 1, input 2, or inputs 1 + 2 as one stereo channel.
- **FX** opens the effects chain, in signal order:
  - **Channel** - gain (-24 to +24 dB) and pan
  - **Gate** - silences hiss and room noise below a threshold, between phrases
  - **Low cut** - removes rumble and handling noise
  - **EQ** - six points to drag on a curve, +/-15 dB, with the live sound behind it (see [Effects](#effects))
  - **Compressor** - threshold, ratio, release, makeup; evens out breath and dynamics
  - **Delay** - **Sync to BPM** with note lengths (1/16 to 1 bar, dotted and triplet) or free time in ms; feedback,
    **tone** (repeats get darker as they fade), mix, and **ping-pong**
  - **Reverb** - a lush ambient reverb: **decay** up to 20 s, size, tone (bright/warm/dark), pre-delay,
    **movement** (slow modulation for a shimmering tail) and mix
  The card shows the effects you use; the rest wait in the list on its left. Each has its own on/off switch;
  double-click any knob to reset it. The Mic starts with low cut and reverb on.
- **Plug-in effect on an input** (auto-tune, vocoder, anything VST3): right-click the input's name > *Plug-in effect* and
  pick one - e.g. a pitch-correction plug-in, from gentle to hard robotic auto-tune. It runs first, before
  the built-in chain. *Open ...* in the same menu shows its window (set its key there to match what
  you're playing). It's saved with the set, included in recordings made with effects and left out of dry ones. The input
  shows the plug-in's name under its own.
- **Every group has an FX button too**, with the same chain applied to everything playing in that group (before the
  group fader). The FX button lights in the group's colour when any effect is on. Reverb and delay tails ring out after a
  channel stops.
- **Beat lights:** four lights next to BPM (and in the looper) pulse in time, one per beat of the bar, beat 1
  outlined brighter. TAP sets where beat 1 falls. While recording, the looper's lights turn red and count from the
  moment you pressed REC, and the status shows "bar N - beat N" - handy for stopping on a bar line with Snap to bars.
- **Set BPM from a loop:** right-click a loop channel's name > *Set BPM from this loop*. It offers the tempo written in the
  file name (e.g. "Drum Loop 72 BPM") and the tempos that fit the loop's length as a whole number of bars
  ("2 bars = 88.42 BPM", "4 bars = 176.84 BPM"...) - pick the one that sounds right. If the loop is playing, beat 1
  lines up with its start. BPM is kept to hundredths, so recorded loops snapped to bars stay locked to it.
- **BPM and TAP** sit in the bottom bar. Click the BPM to type a tempo (then Enter), drag it (slowly for small steps; it settles on a whole
  number), or tap it in (TAP is MIDI-learnable). Right-click the BPM for:
  - **Typed tempos glide over** *At once* (the default) or 1 to 16 bars: a tempo you type is reached gradually, a whole BPM
    at a time, about once a beat - loops that follow the tempo, the beat lights, synced delays and MIDI clock move with it.
    Dragging, TAP or typing again stops a glide; so does *Stop the glide here*. With Link or MIDI clock leading the
    tempo, changes are at once.
  - **Learn MIDI control**: turn a knob and it sets the tempo, 60 to 187 BPM, a whole BPM per step. Like the faders it
    picks up: it takes over once it's turned to the tempo shown, so the tempo never jumps. Synced delays
  follow it live. Sample loops don't need it - they repeat at their own length - but Stage 5's loop recording will be
  able to snap to bars.
- Right-click an input fader or mute to learn a MIDI control for it.
- For live playing, latency matters: use the smallest buffer size that plays without crackles in Settings > Audio, and
  ideally the interface's ASIO driver (see Low latency below).

## Instruments (VST3)

Hosted instruments sit in instrument groups (up to 8 instruments in a set).

- **+** on an instrument group lists your VST3 instruments by maker. With none yet, it opens **Free instruments** (below), whose *Find my own plug-ins* scans the
  standard VST3 folder (`C:\Program Files\Common Files\VST3`); a plug-in that crashes while scanning is remembered
  and skipped next time. Rescan any time from an instrument's menu > *Scan for plug-ins*.
- Each instrument strip has **EDIT** (the plug-in's own window), **ARM** (record it into the looper, with or
  without its effects), **FX** (the same effects chain as everything else), a fader, meter and mute.
- **Playing it:** every MIDI keyboard plays it, on every note. With an Akai Fire, its pads play it too, as a scale
  keyboard - see *Akai Fire* under *Controllers with extra support*.
- **Key:** an instrument can have a key - its menu > *Key* > **Key** and **Scale** (minor or major pentatonic,
  natural minor, major, Dorian, Hijaz, chromatic). Loops recorded from it are named and grouped by it ("Loop Bb major 1"),
  and a Fire's pads follow it. New instruments start on **Any key**; keyboards always play every note either way.
  - **Key buttons:** *Key* > **Add key button** puts the instrument's key on a row of one-click buttons shown on
    every instrument strip (up to 5); the active one lights up. Right-click a button to remove it. The buttons belong to
    the set: a new set has none (and no row), and older sets keep the buttons they had.
  - Scenes remember each instrument's key, scale, octave - and Any key.
- **Preset names:** an instrument's strip is titled with the **preset loaded in it** (e.g. "Flume Pad"), with the
  plug-in's name moving to the line under it. Airloom reads it from the settings the plug-in saves - it works for
  Vital and Zyklop (and plug-ins that save a preset name the same way); Serum 2 and Analog Lab don't say, so they show
  the plug-in's name. It updates when the plug-in's window closes, and every 2 s while it's open.
- **Rename...** (in its menu) gives an instrument your own name instead - shown on its strip, in the stage view and
  everywhere else, saved with the set. *Name it after its preset* (or *Use the plug-in's name*) goes back, and
  changing the instrument clears it.
- **SOLO** (beside MUTE) hears only that instrument out of the ones on the same MIDI controller: the others on that
  controller go quiet and fade back on screen; instruments on other controllers, loops and inputs carry on. Soloing
  another on the same controller moves the solo to it; press again to unsolo. Right-click it to assign a MIDI button.
  Solos are saved with the set; scenes leave them alone.
- **Key** (in its menu) names and groups the loops you record from it (*Loops A minor*), and on an Akai Fire lays the
  pads out in that key. Keyboards and other controllers still play every note, unless you tick **Keep keyboards in
  key**: then a note outside the key plays the nearest note in it (the lower one when two are as near), so every key
  you press is a right note. *Any key* plays everything as it comes.
- *Play from* (in its menu) limits an instrument to one controller, e.g. one keyboard for a pad and another for a
  lead.
- **Sustain pedal** (in its menu): a sustain pedal (CC 64) holds the instrument's notes - the plug-in itself does the
  holding, so pianos that know half-pedalling get the in-between values too. It works when the keyboard the pedal is
  plugged into plays the instrument; an instrument played from a Fire (which has no pedal socket) or from a keyboard
  without one shows *Sustain pedal: off* until you pick the controller the pedal is on, or *Any controller*. Untick
  *Sustain pedal holds its notes* for instruments the pedal should leave alone (a bass, say). A pedal
  that holds notes until you press it works backwards: tick *The pedal on ... works backwards* (kept for each
  controller on this computer). Turning sustain off, changing where the pedal or the notes come from, Stop all,
  opening a set or unplugging a controller lets the pedal up, so nothing hangs. If you give the pedal to an Airloom
  control with MIDI learn (as a footswitch for REC, say), it stops sustaining; the menu then reads *Pedal is on
  REC: give it back to sustain*, which clears that assignment.
- The plug-in and all its settings are saved with the set and reload when you open it. Instruments also receive the
  set's BPM, so their own synced delays and arpeggiators follow TAP.

### Piano roll: notes made into a sample

Right-click an instrument > **Piano roll...** to write notes for it and turn them into a sample:

- **Notes:** click the grid to add a note (drag to set its length), drag a note to move it, drag its right end to
  change its length, right-click or double-click to delete it, and shift-drag to select several. Click the keyboard
  on the left to hear a note. Keys: Delete, Ctrl+A, Ctrl+Z / Ctrl+Y, Ctrl+D (duplicate), the arrows (move;
  Shift+up/down an octave), Space (play) and R (record). *Length* (1 to 16 bars) and *Snap* are at the top.
  Every key on the left has its note name (middle C is C4), and so does every note wide enough to hold it. The
  keys light up, with a faint stripe across their row, while the instrument plays them, from your keyboard or the
  loop, so you can see where a note you're playing goes. While the loop plays, the notes under the line glow.
- **Velocity:** the stems under the grid; drag one up or down, or drag across several.
- **Envelope:** Attack, Decay, Sustain and Release shape each note's volume on top of the instrument's own sound.
  They change the selected notes, or every note when none are selected. Release at the far right leaves the
  instrument's own release alone; *Plain* takes the envelope off.
- **Controller lane:** pick a controller (mod wheel, pitch bend, filter cutoff, expression and others) and draw on
  the lane at the bottom; it's sent to the instrument as the notes play. Right-click the lane to clear it.
- **PLAY** loops the notes through the instrument and its effects, so you can hear them while you edit. Envelopes
  are only heard in the sample.
- **REC** (or R) records from the keyboard: the notes loop with a click on the beat, and whatever you play on this
  instrument's keyboard or Fire (see its *Play from*) is added where you played it, round after round, until you
  press REC again. The sustain pedal holds notes on as it does when you play. A key still down when you stop ends
  there. The new notes are left selected: **Quantize** moves them (or every note, when none are selected) to the
  nearest *Snap* line and keeps their lengths, and Ctrl+Z takes back the quantize, then the whole take. The click
  is only in your speakers, never in a recording.
- **MAKE SAMPLE** plays the notes through a copy of the instrument, with the same sound, while the one you play
  carries on. The result goes in **Samples**, in the *Piano roll* folder next to your recordings. With **Loop** on it
  is exactly the chosen length, and what rings on past the end comes round at the start, so it loops smoothly. With
  Loop off it's a one-shot that keeps its tail. The sample is the instrument's own sound: its effects aren't in it,
  so give the sample's channel its own.

The notes are saved with the set, so you can come back and change them.

### Free instruments

No instruments yet, or want more? **? > Free instruments** (the **?** button at the top right; also in the + menu on an instrument group, and a tick box
in Airloom's setup) offers free instruments, kept out of Airloom's own download so you only get the ones you want:

- **Surge XT** by the Surge Synth Team, **Odin 2** by TheWaveWarden and **Dexed** by Pascal Gauthier and contributors:
  open source (GNU GPL v3). **Install** fetches the latest Windows installer from the instrument's own GitHub releases
  (checked against its checksum when GitHub gives one) and starts it; the installer asks before installing, as usual.
  **Install all three** does them one after another.
- **Vital** by Matt Tytel and **Zyklop** by Dawesome are free under their own licences and need an account, so
  **Get it** opens their official pages.

Whatever gets installed (including ones you install from those pages) shows up in Airloom straight away while the
window is open, with no scanning. Airloom doesn't include or change any of them; thank you to the people who make them.

## Recording loops

The bottom bar has **STOP ALL** on the left, then three labelled sections: **PLAY** (FREEZE, PERFORM, the fade time
and *Loops in*), **RECORD** (REC, DUB, UNDO, loop length, 1ST NOTE and the looper's status) and **TEMPO** (the beat
lights, BPM, SYNC, CLICK and TAP). In a narrower window they tighten up: the fade time reads "8 s fade", PERFORM moves
under the master fader, and the looper's status moves to the line above the bar. In a window under about 1220 px wide,
RECORD gets a row of its own under PLAY and TEMPO, with full-size buttons and its status line back.

1. **ARM** the input(s) you want to record (or press a MIDI button assigned to ARM).
2. Press **REC** and play. The status shows the time.
3. Press **STOP** (the same button). The loop starts playing immediately, in time, as a new channel with its own
   fader, XF, effects and so on. Loops are grouped and named by the recording instrument's key (its menu > *Key*): the first loop in Bb
   major is **Loop Bb major 1** in a **Loops Bb major** group (created automatically, at the bottom); with no
   instrument key they go into **Live Loops**. If all 8 groups are taken, new keys share an existing loops group.
   **Several armed sources** (e.g. two instruments, or an instrument and the mic) record at once, **each onto its own
   channel**, all starting together in time - named after the source and its key: **Flume Pad A minor 1**,
   **CONDUIT Bb major 1** (an instrument by its preset or your name for it and its own key; an input by its name and
   the key being played). A source that stayed silent gets no channel. A single armed instrument is named the same
   way; a single input keeps **Loop Bb major 1**. With several sources the longest take is shared between them (5
   minutes for one, 2.5 each for two, never less than a minute each).
4. **DUB** records on top of the latest loop (or any loop: its menu > *Overdub on this loop*); press again to stop.
   Every loop channel also has its own small **DUB** under PLAY: it overdubs onto that loop (starting it first, and
   waiting for it to come in, if it's stopped) and lights amber while overdubbing. A second press always undoes the
   first: it stops the overdub (UNDO removes what was added), or cancels the wait and stops the loop it started. The
   main DUB button only moves to that loop once an overdub actually starts. Right-click it to map it to a MIDI button.
   The new layer lines up with what you heard - the interface's latency is compensated. **UNDO** removes the last
   overdub.

- **With or without effects:** loops are recorded with the input's effects by default (exactly what you hear).
  Right-click an input's name > *Record loops dry* to record it clean, so the loop's effects can be changed afterwards.
  The input shows "records dry" when set.
- **Length** (the menu next to UNDO): **Free length** (exactly as long as you played), **Snap to bars** (rounds to
  whole bars at the BPM - stop a little late and it trims, stop early and it records on to the bar line), or
  **Match first loop** (every new loop is a whole multiple of the first, so they never drift apart).
- The loop seam is blended using a moment of audio recorded just past the end, so loops repeat without a click
  and keep their exact length.
- **How long a take can be:** 5 minutes with one source armed; with several, at least 2 minutes each. In the last
  30 seconds the status counts down (*20 s LEFT*), a message warns at 15 s, and at the limit the take stops by itself and
  is kept as a loop.
- Every take is saved as a WAV straight away (in `%APPDATA%\Airloom\Recordings`), so it survives a restart; saving
  the set gathers takes into the set folder like any other sample. Overdubs are written after each pass.
- REC, DUB, UNDO and the ARM buttons are all MIDI-learnable (right-click), e.g. for a foot switch.

## Recording from the first note

Press **1ST NOTE** (next to the loop length in the bottom bar's RECORD section) and REC no longer starts straight away or counts in:
it waits - *WAITING FOR THE FIRST NOTE* - until you play, then records from there. You come in when you're ready.

- **In time with the loops:** with loops playing, the new loop starts on the bar line nearest your first note (with
  *Loops in: beat*, the nearest beat). Come in a little late and the loop still starts on the 1; come in a little early -
  up to a beat ahead, a pickup - and the loop starts on the 1 after it, with the pickup played before the 1 folded
  onto the loop's end, so it comes round again just before each downbeat. Snap to bars works as before.
- **Nothing playing yet:** the loop starts right at your first note, and (with *Free length*) sets the tempo.
- It listens to everything armed - instruments, the mic, any input - and needs a moment of quiet first, so a sound
  still ringing when you press REC doesn't start it. Press REC again while it's waiting to call it off.

## Set timer

The **TIMER** clock in the header shows how long the set has been going: **START** begins it, **STOP** pauses it
(START carries on), right-click resets it. Teal while running, amber while paused.

## Recording the set

**REC SET** (next to the set clock) records everything going to the speakers - after the master fader and limiter -
to a WAV file, until pressed again. The button shows how long it has been recording. Files go to
`Recordings/Sets/Set <date> <time>.wav` (right-click REC SET > **Show set recordings**). They're 24-bit stereo,
about 1 GB an hour at 48 kHz.

## Starting loops in time

**Loops in: now / beat / bar** (in the bottom bar's PLAY section) sets when a loop you press comes in. On *beat* or *bar* it waits for the
next beat or bar at the BPM, counted from the loops already playing, so it lands in time with them - and in a
crossfade the old loop starts fading at that same moment. A press just after the beat (within 50 ms) still counts as
on it. With nothing playing, a loop starts straight away and the beat grid starts with it. TAP and SYNC also reset
where the grid's beats fall. The setting is saved with the set. It only changes when loops start - instruments still
play the moment you play them.

## Inputs

The Inputs group starts with two (Mic on interface input 1, Instrument on input 2). **+** on an input group adds another, up to
eight - it takes the first interface input no other strip uses, or input 1 again when they're all taken (the same
mic through a second set of effects). Right-click an input's name to pick its source: any single
interface input (**Mono input**), or two side by side as a **Stereo pair** (e.g. a synth or a stereo mic on 3+4).
**Remove input** is in the same menu; MIDI assigned to later inputs moves down with them. Airloom opens every input
on the interface (up to 16), so there's nothing to switch on in Settings > Audio. Through Windows Audio, many interfaces
show Airloom just their first two inputs.

## Scenes

A **scene** is a saved mix: which loops are playing; every channel's level; every group's, input's and instrument's
fader and mute; and each instrument's key (scale and octave) - the key changes the moment the scene is pressed (and
an Akai Fire's pads relight). Mutes fade over the morph rather than cutting, so muting one instrument and unmuting another
in the next scene crossfades from one voice to the other. Scenes also keep **effects** - every channel's, group's,
input's and instrument's - and morph to them: knobs glide over the morph time, and an effect switched on or off comes
or goes with its mix fading, so reverbs and delays arrive and leave smoothly. Scenes made before effects were kept
leave effects alone until they're saved again (with *keep changes* on, leaving the scene does it). The **SCENES**
strip above the groups holds them. Set up a mix and press **+ SCENE** to save it; press a scene to move there.

- Recalling a scene **morphs**: loops it doesn't use fade out, loops it does fade in (on the beat or bar, if **Loops in**
  says so), and faders glide to their places over the scene's **morph time** (default: the fade time when it was
  saved). A bar along the scene's button shows the morph's progress; groups the scene mutes go quiet at the end.
- A scene **keeps what you change while you're in it**: start a loop or move a fader, go to another scene, and coming
  back finds it as you left it. Pressing the lit scene again puts it back as it was when you came in. To keep scenes
  fixed as saved instead, right-click **+ SCENE** and untick *Scenes keep changes made in them*.
- Right-click a scene to **update** it to the current mix, rename it, set its morph time (instant to 60 s), move it,
  delete it, or assign a MIDI button. Right-click **+ SCENE** for MIDI buttons that step to the **next** and
  **previous** scene - good on a foot switch.
- A scene also keeps the **layout**: where each group sits, which are collapsed and their grid width - loop and sample
  groups, and the input and instrument groups in the LIVE dock. Pressing the scene moves them there straight away, so
  each part of a set can show just what it needs. Right-click **+ SCENE** and untick *Scenes keep the layout* to keep
  one layout for every scene. Scenes saved before this keep no layout until they're updated (or left, when they keep
  changes).
- Scenes don't change monitoring, ARM or one-shots, and channels added after a scene was saved are left
  as they are. Scenes and their MIDI buttons are saved with the set.

## Stage view

**STAGE** (header) or **F11** swaps the mixer for a view made for performing - the same set, drawn big:

- **Scenes** across the top as large buttons (the morph bar fills along the active one), with + SCENE.
- **Every group's loops as big tiles**: press to play or stop, exactly like their PLAY buttons (Start on beat or bar,
  fades and crossfades all apply). Lit in the group's colour while playing, amber while fading in or **CUED**,
  blinking while it waits to stop. One-shots are tiles too (marked 1x). Each group has its **MUTE** beside its name.
- **LIVE** down the right: every input and instrument with a big mute toggle, and **MUTE OUT** at the bottom.

The bottom bar (looper, tempo, SYNC, STOP ALL) and the count-in stay as they are. Press **MIXER** (or F11) to go back;
Airloom remembers which view you were in. Right-click STAGE to put it on a MIDI button.

## Time signature

Click the **beat lights** (bottom bar; the signature shows beside them) to choose 2/4, 3/4, 4/4, 5/4, 6/8 or 7/8.
Everything that counts bars follows it: the beat lights, Start on the bar, count-ins, Snap to bars, the first loop
setting the tempo, synced "1 bar" delays and an Akai Fire's PLAY light. In 6/8 and 7/8 the BPM counts eighth notes
(plug-ins are given the matching quarter-note tempo). It's saved with the set.

## Recording in time

With **Loops in** on *beat* or *bar*, REC doesn't start straight away: it counts you in to the next bar line at least a
beat away (with nothing playing, one whole bar from the press). The beat lights go red and count the bar, the looper
says how many beats are left (an Akai Fire's REC button blinks too) - start playing on the next 1. The count also shows
**big in the middle of the window** (1, 2, 3, 4 - the last one red, "play on the next 1"), then **REC** for the first
beat of the recording. Press REC again during
the count-in to call it off. Recordings then start exactly on the bar, allowing for the interface's delay, so they
sit on the same grid as the loops already playing. With **Loops in: now**, REC starts the moment you press it, as before.

The **first loop** you record in *Free length* with nothing else playing sets the tempo: the BPM becomes the one that
fits a whole number of bars into it (the nearest to the BPM you had), and the beat grid starts with it. Everything
after - Start on the bar, Snap to bars, synced delays, SYNC - then follows what you actually played.

## Effects

Every input, instrument, group and channel has an **FX** card. It shows only the effects in use: the rest wait in the
list on the left. Click one there to add it, switched on. Its tick switches it off and on, and the **x** puts it back in
the list (its settings are kept for next time). Where an effect sits on the card doesn't change the sound: they always
run in the order below. Double-click a knob to reset it, or type into the number under it (`200`, `2.5k`, `30%`).

- **Channel** - gain, pan, and **Space**: how much goes to the shared Space reverb (see below).
- **Gate** - silences what's under the threshold (hiss, room noise).
- **Swell** - fades each note in, like a volume pedal, so the breath or attack at the start of a note blooms in like a bowed
  string. A gap below the threshold resets it for the next note.
- **Low cut**.
- **EQ** - six points on a curve, with the sound drawn live behind it. Points 1 and 6 turn everything below or above them
  up or down; 2 to 5 work around one spot. Drag a point sideways for its frequency and up or down for its gain, scroll on
  it to make it wider or narrower, or type exact numbers (Freq, Gain, Width) beside the curve. Double-click a point to reset
  it. With **Listen** lit, holding a point plays only its range: drag it around to find what you want to cut or lift.
- **Compressor**.
- **Tape** - soft saturation (Drive), a slow pitch wobble (Wow) and rolled-off highs (Tone): a worn, older sound.
- **Filter** - a resonant low-pass (or high-pass) for building up and pulling back; with a **Sweep rate** it moves by
  itself, **Sweep depth** octaves either side. Best on a controller knob (below).
- **Octave** - adds a copy an octave down or up, a fifth up or down, or two octaves down, for a bigger sound from one instrument.
- **Chorus** - gentle detuned doubling that widens and thickens.
- **Motion** - stereo **Width** (0 = mono, 200% = extra wide) and a slow **auto-pan** drifting the sound around.
- **Delay** - synced to the BPM or free, ping-pong.
- **Reverb** - with **Shimmer**: the tail rises an octave as it fades, the classic glowing ambient halo. **Dry** turns
  the original sound down under it: at 0 only the reverb is left (Mix then sets how loud the reverb is), for a washed-out
  sound or a group that's all space.

**Space** (button under the master fader) is one big reverb that everything can share: turn up a channel's **Space**
knob to send some of it there, after its fader. Sharing one room makes the set sound like one place, and is lighter on
the computer than a reverb on every channel. The Space panel sets its decay, size, tone, pre-delay, movement, shimmer and
return level; it's saved with the set.

**Plug-in effects** go on inputs (their menu), on groups (the group's menu: **Plug-in effect...**) and on the master
(**FX** under the master fader) - any VST3 effect, e.g. a Valhalla reverb on a whole loops group. A group's plug-in comes
after its built-in effects. Their settings are saved with the set.

**MIDI on knobs**: right-click any effect knob > Learn MIDI control, then turn a knob on your controller. Moving it switches its
section on, and an open panel follows along. **MIDI on the on/off boxes**: right-click an effect's tick box (Reverb,
Delay, Filter, Tape...; also Sync, Ping-pong and High-pass) > Learn MIDI control, then press a pad or button: each press
turns that effect on or off, and a MIDI Mix button lights while it's on. Knobs and buttons on groups, channels and Space
are saved with the set; those on inputs and instruments belong to the computer, like their faders.

## Sync

Loops start the moment you press them, so after a while they can sit off each other's beat. **SYNC** (next to TAP)
lines every playing loop back up with the one that's been playing longest - that one carries on untouched, the rest
slide into step with a 30 ms crossfade, and the beat lights follow. While overdubbing, the loop being overdubbed is the
one the others line up with. Right-click SYNC to **restart all loops together from the top** instead, or to assign a
MIDI button. Loops whose lengths fit together (whole bars at one tempo) stay together; loops of unrelated lengths drift
apart again over time, so press SYNC whenever they need it.

## On stage: cues, mute, CPU and the interface

- **CUED:** with **Loops in** on *beat* or *bar*, a loop you press waits for its moment - its PLAY button blinks amber and
  says **CUED** until it comes in (press again to cancel). Stopping one waits for the beat too: it blinks in its
  colour until it stops. A controller button that can light up blinks the same way, so you can tell without looking at
  the screen.
- **MUTE OUT** (under the master fader) silences the speakers instantly - for emergencies like feedback. Unlike
  STOP ALL and Esc (musical fades) everything keeps running underneath, so pressing it again brings the sound
  straight back. It blinks red (**MUTED**) while on, and set recordings hear the silence too. Right-click to assign a
  MIDI button.
- **CPU** (in the header) shows how hard the audio is working, and how many **dropouts** (clicks or gaps from the
  computer not keeping up) there have been. Amber over 70%, red over 90%; the dropout count flashes red when a new one
  happens. Click it to reset the count. Fix: a bigger buffer in Settings > Audio, or fewer reverbs and plug-ins (use
  Space).
- **Interface unplugged:** if the interface disappears (cable, power) or stops responding, a red banner says so and
  Airloom goes silent instead of switching to the computer's own speakers and mic (which could feed back). Plug it
  back in and it reconnects by itself with the same settings; loops carry on from where they stopped. Choosing a
  device in Settings > Audio instead ends the wait.

## Click (metronome)

**CLICK** (next to TAP) turns a metronome on and off in the **main output**, so everyone hears it: a click on every
beat, higher and louder on beat 1, in time with the loops. The master fader turns it up and down with everything
else, and it goes into a set recording. Right-click CLICK for its level or to give it a MIDI button. It always
starts off when Airloom opens. (For a click only you hear, use the headphones cue output: Settings.)

## Perform: beat repeat, filter, wash and ducking

**PERFORM** (beside FREEZE in the bottom bar; under the master fader in a narrow window) opens moves for playing live. **PERFORM on** at the top picks what the beat
repeat, filter and wash act on: the whole mix (*Master*), one group, one channel, or one input or instrument -
beat-repeat only the drums, filter only the chords, wash just the flute. Each keeps its own filter and wash while you
move to another. A group's, input's or instrument's menu (*PERFORM on ...*) and a channel's card (*PERFORM on this
channel...*) open the panel already on it. On an input or instrument it comes after its own effects, so a loop recorded
from it *with effects* has it in, and one recorded *dry* doesn't. A Fire's PERFORM page and knobs act on whatever is
picked.

- **Beat repeat:** hold **1/4**, **1/8**, **1/16** or **1/32** and the note-length under way right then repeats, in
  time with the loops; let go and the live sound is back at once. Holding another length while one is held switches to it.
- **Filter:** one knob. Left of centre closes a low-pass (the mix goes dark and muffled), right of centre opens a
  high-pass (it thins out). Double-click it to open it again; in the middle it doesn't touch the sound at all.
- **Wash:** reverb and a ping-pong echo (a dotted eighth) over everything, the dry sound stepping back as it comes up.
  Turned down, its tail rings out.
- **Duck:** a group or channel dips and swells back up, the pump a kick sidechain gives - either **on every beat**, or
  **to another group, channel, input or instrument** as it really plays (your drums group, a kick loop, or a drum
  machine coming into an input): then it ducks only when that
  one hits, follows off-beat kicks and fills, and stays still in a breakdown. It listens to the source's low end (the
  kick) and to how loud it has been lately, so a quiet kick ducks as far as a loud one. Turn groups on and off with the
  buttons along the bottom (or *Duck* in a group's, input's or instrument's menu); for the group or channel picked in **PERFORM on**, *Its
  ducking* turns it on and picks what it ducks to. The **Duck** knob sets how far: on *Master*, for everything that
  hasn't got a depth of its own; on a group or channel, just for it. Up to eight groups or channels can be ducked to
  at once. Saved with the set.

Right-click anything on the panel to give it a MIDI button or knob: any controller works. With a group or channel
picked, the knobs and repeat buttons learn for that one (so one knob can filter the drums and another the chords).
Repeat buttons hold while the hardware button is held.

## Freeze

**FREEZE** (bottom bar, next to STOP ALL) holds what you just played - the live inputs and instruments, with their
effects, not the loops - as an endless pad to play over. It keeps listening for a quarter of a second after the press,
to catch the note you're on. Press again (**FROZEN**) to let it go: it fades out over the **fade time**. Right-click
to assign a MIDI button.

## Sets

Everything - samples, groups, channels, volumes, mutes, effects, input settings, fade time - is a **set**. The working session is
saved automatically, so the app reopens exactly where you left off.

- **A saved set saves itself:** a moment after any change, its `.airloom` file is rewritten, so opening another set
  (or a crash) never loses work. Before overwriting, Airloom keeps a dated copy in a **Backups** folder beside the set
  (at most one every 10 minutes, the newest 20) - **Set > Show backups**, then open any of them like a set. A set that
  has never been saved is kept in the session; **New set** or **Open set** asks before replacing it.
- **Removing samples from the list:** select one or more in the samples panel and press **Delete**; Airloom asks
  first (Enter says yes). The files stay on your computer, and samples still on a channel stay.
- **Cleaning up recordings:** loops are recorded into Airloom's own folder until the set is saved. Loops recorded and
  never kept, or removed since, stay there. **Set > Clean up recordings...** finds the ones nothing uses - not this set,
  your recent sets or undo - says how much space they take, and after asking moves them to the Recycle Bin (so they can
  be brought back). Set recordings (REC SET) are never touched.
- **Samples in new places:** a set remembers samples outside its own folder by their full path, which another
  computer won't have. When a set opens, Airloom looks for missing samples in the same place under this computer's
  user folder and by name inside the set's folder, and relinks what it finds. For the rest, **Set > Find missing
  samples...** searches a folder you pick (and its subfolders). Exporting the set as one file avoids all this.
- **Opening from Explorer:** with Airloom installed, double-click an `.airloom` set or an `.airloompack` to open it
  (in the Airloom that's already open, if it is).
- **Undo / Redo:** **Ctrl Z** and **Ctrl Y** (or Ctrl Shift Z; also at the top of the Set menu), up to 60 steps.
  Edits are undone - loading or clearing samples, moving and renaming channels and groups, effects, trims, layout,
  scenes added or removed, folders - while what's playing keeps playing in time, faders and mutes stay where they
  are and plug-ins stay loaded. Playing isn't undone: faders, mutes, starting and stopping loops, scene recalls, keys,
  octaves and tempo. Changes in quick succession (turning a knob) are one step. Adding or removing an input or
  instrument isn't undone (their settings are). Opening a set starts its own history.
- **Messages:** confirmations ("Saved", "Undone", "recorded") and errors appear as cards in the top-right corner for a
  few seconds - errors (red edge) stay longer; click a card to dismiss it. The line along the bottom keeps hints, MIDI
  learn prompts and MIDI devices, and at its right end shows what's busy (samples or an instrument loading, a set
  being packed). Dialogs (rename, confirm) highlight the button Enter presses.
- **Finding things:** every channel, group and input or instrument strip has a small **...** button (top right)
  that opens its options - the same menu as right-clicking its name. **F1** (or the **?** button at the
  top right > Manual) opens this manual inside Airloom; **?** > Welcome screen shows the first-run welcome again.
- **Settings** (the header button, or **Ctrl ,**) has these tabs: **Audio** (the interface, buffer
  size, inputs), **MIDI**, **Plug-ins**, **Look** (theme, zoom, and "Show up in screen capture" for OBS Window Capture),
  **Layout** (rearranging groups to fit the window, folding the LIVE dock and the samples list), **Cue**, **Sync** and
  **Updates**. The window remembers its size, place and whether it was maximised.
  - **MIDI** lists each connected controller and what it does in Airloom (the Fire's pads, the MIDI Mix's faders, which
    instrument a keyboard plays, how many controls are learned on it), and every learned control: what it moves, which
    knob or button, and whether it travels with the set or stays on this computer. **Forget** removes one. To learn a new
    one, right-click the fader, button or knob > *Learn MIDI control*.
  - **Plug-ins** lists the VST3 instruments and effects Airloom has found, with **Scan for plug-ins...** and **Free
    instruments...**. If a plug-in is being skipped - Airloom closed while loading it, or it failed when scanning -
    it's named at the bottom, with **Try them again**.
- **Shortcuts:** Ctrl S save (Ctrl Shift S save as a new folder), Ctrl O open, Ctrl N new set, Ctrl Z / Ctrl Y undo and
  redo, Ctrl + / Ctrl - / Ctrl 0 zoom, Ctrl , settings, F1 the manual, F11 stage view, Esc stop all (or cancel MIDI learn).
- **Set > Rename set...** renames the set's file (its folder stays as it is); **Set > Open recent** lists the last 8.

- **Set > Save set as new folder...** creates a folder and gathers every sample into it - one subfolder per group,
  plus `Samples/` for anything not on a channel. You choose to **copy** (originals stay put) or **move** the files.
  Paths inside are relative, so the whole folder can be copied to another computer.
- **Set > Save set** updates it; **Set > Open set...** opens an `.airloom` - or a `.liverig`, from when the app was called Live Rig (it keeps
  saving to its own file).
- **Moving to another computer:** **Set > Export set as one file...** packs the set and every sample it uses (live-loop
  recordings included) into a single `.airloompack` - copy it on a USB stick or cloud drive. On the other computer,
  **Set > Open set...** and pick the pack: it unpacks into `Music\Airloom Sets\<name>` and opens, ready to play.
  Plug-ins (instruments and effects) can't travel in the pack - they need installing on each computer, often with a
  licence - so the pack includes **Plug-ins needed.txt** listing what to install; their settings are in the set and
  come back once they're installed.

## MIDI controllers

Airloom works with any MIDI keyboard or controller. Keyboards play the instruments (every note, from any
keyboard, unless *Play from* says otherwise). Anything else is yours to assign - nothing on a set is assigned automatically: **right-click a control and choose Learn MIDI control**, then move or
press the hardware control. Learnable controls:

- each channel's **PLAY/STOP**, **XF** and **volume** (a MIDI tag appears on the channel once it has any)
- each group's **fader** and **mute**
- master fader, inputs and instruments (faders, mutes, ARM), REC / DUB / UNDO, STOP ALL, MUTE OUT, TAP, SYNC, CLICK, FREEZE, REC SET
- everything on the **PERFORM** panel: the four beat-repeat lengths (held while the button or pad is), the filter, wash
  and duck-depth knobs, and each group's duck on/off

Channel and group assignments are **saved with the set** (and travel in an exported pack), and follow the channel or
group wherever it's moved. The rest belong to the computer. Out of the box nothing is assigned, except on the
controllers below. Buttons that can light up on a controller show their state: a group's mute while the group is on,
a channel's play button while it plays (blinking while it's cued), an ARM button while armed.

Faders and knobs use **soft takeover**: a hardware control only grabs the on-screen one once it passes its position,
so nothing jumps. On group and master faders an amber tick shows where the hardware is until then.

Right-click any learnable control to clear its assignment, or to clear all MIDI assignments.

**MIDI on another computer:** a set also carries a copy of the computer's own assignments (inputs, instruments, master,
REC and the rest). Opened on a computer that has nothing assigned for those - a laptop, a friend's - they come along,
so the controller works as it did; a message says how many. That computer's own assignments are never replaced, and a
control it already uses isn't taken.

## Controllers with extra support

Some controllers get more than MIDI-learn when they're plugged in. Without them, none of this shows up.

### Akai Fire

- **Pads:** the Fire's pads play its instruments as a scale keyboard: left to right walks the scale, each row up starts three scale steps higher.
  - On **Any key** the pads play every note (chromatic from C, rows a fourth apart, the Cs lit).
  - In a key (the instrument's menu > *Key*, see *Instruments*) they play its scale and light up: root notes in
    teal, the other scale notes dim. *Key* > **Octave** sets the bottom-left pad's octave.
- **GRID <** / **GRID >** on the Fire move the instruments it plays down / up an
  octave (octaves 1-6; with SHIFT held they pick the light-show pattern instead). The Fire's **VOLUME knob** (top left) turns
  the faders of the instruments it plays up or down together, all by the same dB, so the balance you set between
  them on screen stays the same (half a dB a click, faster below -30 dB). Turned all the way down, the quieter ones
  wait at off and come back in at their own levels on the way up. Moving a fader yourself sets a new balance. The Fire's other buttons stay free
  for MIDI-learn, and a GRID button given a MIDI-learn job does that job instead.
- **Two Fires** (Windows lists the second as "2 - FL STUDIO FIRE"): in *Play from*, set each instrument to its own Fire to split
  them: each Fire then plays only its instrument and lights its pads in that instrument's key. An instrument left on
  *All keyboards and the Fire* is played by both. Airloom knows each Fire by the **USB port** it's plugged into, so
  unplugging and replugging is fine even though Windows renames it ("3 - FL STUDIO FIRE"). Plugged into a different
  port, a Fire is taken to be the one no other instrument is using (the instrument's line shows "unplugged" for its
  old one); pick it again in *Play from* to make that its port.
- **STEP / NOTE / DRUM / PERFORM** (the mode buttons on the left) choose what its pads do; the lit one shows which. Each
  Fire has its own, so one can play notes while the other performs. A mode button given a job with MIDI learn does
  that job instead.
  - **STEP:** every group's samples at once. Each group has a block of eight pads in its colour, two groups to a row, in
    the order on screen; a bigger group goes on into the next eight. Press a pad to start a sample and again to stop it,
    like its play button. Dim is ready, bright is playing, blinking is loading or waiting for the beat. Nothing to
    assign: it follows the set. With more than fits, turn **SELECT** to scroll a row at a time and press it to go back to the top.
  - **NOTE:** the pads play its instruments, as above.
  - **DRUM:** the pads play your newest chop group (or the group you chose with *Assign to pads...* - pressing a Fire
    pad there puts it on the DRUM page) like a drum machine: the first chop bottom-left, along the row, then up.
    Pads with a chop light in the group's colour, bright while playing.
  - **PERFORM:** top row - hold the first four pads to beat-repeat 1/4, 1/8, 1/16, 1/32. Second row - each group's
    duck on/off, in its colour. Third row - the filter: low-pass on the left, open in the middle (white), high-pass on
    the right. Bottom row - the wash, from off (left) to full (right). The first three knobs turn the filter, wash and
    duck depth.
- **Its screen** shows what the pads are for, so you can play without looking at the computer:
  - **STEP:** the names of the groups, laid out like the pads. A group with something playing is filled in; small arrows
    mean SELECT has more to show.
  - **NOTE:** the instrument the pads play, its key, the tempo and the scene, and **REC** while a loop is recording.
    **DRUM** shows its group the same way.
  - **PERFORM:** what it's working on, the beat repeat being held, and bars for the filter, wash and duck depth.
  - **Anything you move** takes over the screen for a moment: a knob, fader or button learned on any controller shows its
    name and value (*Drums / Delay mix / 35%*), and a fader that hasn't been picked up yet says which way to move it.
    Starting a sample shows its name, and whether it's waiting for the beat. With two Fires, a Fire's own controls show on
    that one; other controllers show on both.
- **REC** is ready-assigned to record a loop, like REC on screen: dim red when ready, bright red while recording,
  amber while overdubbing; it blinks during a count-in.
- The Fire's **PLAY** button is a beat light while loops are playing or you're recording: green on beat 1, yellow
  on the others.

### Akai Fire light show

A Fire's pads can show a light show driven by what's going to the speakers. On the Fire, **hold SHIFT** and press:

| Button | Does |
| --- | --- |
| **ALT** | Light show on / off (back to the key lights). Remembers the last pattern and colours. |
| **GRID >** / **GRID <** | Next / previous pattern (switches it on) |
| **PATTERN up** / **down** | Next / previous colour palette |
| **BROWSER** | Join the two Fires into one display: steps this Fire through *on its own -> left -> right -> top -> below* |

Patterns: **Spectrum** (bars, lows on the left), **Mirror** (lows in the middle, bars growing up and down),
**Glow** (slow colour waves), **Plasma** (flowing colour field), **Waves** (two lines snaking across - lows and
highs), **Bursts** (rings bursting out on each beat, or each new sound when nothing's in time), **Kaleidoscope**
(spokes turning round the centre), **Diamonds** (diamond rings flowing out, a bright one on the beat), **Stars**
(twinkles where the music is loud). Palettes: Ambient, Aurora, Ember, Ocean, Rainbow, Moon.

Everything moves faster and brighter as the music fills out, and adjusts to the level so quiet passages still show.
Each Fire has its own setting; the pads keep playing their instrument. The status line shows the pattern and palette.

**Two Fires as one display:** press SHIFT + BROWSER on a Fire to say where it sits - left, right, top or below - and
the other Fire takes the opposite place. They then show one picture across both: 32 x 4 side by side, or 16 x 8
stacked (bars twice as tall). Waves, bursts and rings travel from one into the other, and a pattern or palette change
on either changes both. Keep pressing to go back to *on its own*. The positions are remembered for each Fire's USB port.

### Akai MidiMix

- Ready-assigned out of the box: the **master fader**, and the first two **REC ARM** buttons (arm inputs 1-2), which
  light up while armed. *Clear all MIDI* brings these back.
- Its buttons light up for whatever they're assigned to (mutes, play buttons, ARM), and it's never treated as a
  keyboard, so it doesn't play instruments.
- **Three pages:** BANK LEFT and BANK RIGHT step between them. Page 1 lights BANK LEFT, page 2 lights both, page 3
  lights BANK RIGHT. A knob, fader or button learned on the MIDI Mix works on the page it was learned on, so each one
  can do three jobs: go to a page, then right-click something in Airloom > Learn and move the control. The master
  fader works on every page. After a page change, faders and knobs pick up (move each one to its on-screen position
  first), and the buttons' lights show that page. Assignments made before 0.9.66 are on page 1. Airloom always
  starts on page 1.

## Telling the developer (F9)

Something not working, confusing, or not doing what you want? Press **F9** (or **? > Send a note to the developer**),
say what you did and what happened, and press Send. It goes to the developer's Discord with a picture of the window
(untick it if you'd rather not) and the details that help: Airloom's version, Windows, the audio interface and its
settings, CPU and memory, the set's name and the last crash if there was one in the last two days - never samples or
recordings. Every note is also kept in Airloom's folder (`feedback`), so a note written without internet isn't lost.

The Discord link isn't in the source code: a build gets it from `Packaging\feedback_webhook.txt` (one line, the
webhook's URL), which `package.ps1` puts beside Airloom.exe. Without it, F9 only saves notes.

## If Airloom closes unexpectedly

Airloom keeps a crash log in `%APPDATA%\Airloom` (`%APPDATA%\LiveRig` on computers that ran Live Rig): a crash writes `crash-log.txt` (what failed, and where) and a
minidump in `Crashes\`. If it closed any other way without quitting, the next start says so in the status line. Keep
those files to find the cause - the dump is read against `Airloom.pdb`, which the build writes beside Airloom.exe
(not packaged). `Airloom.exe --crash-test` checks the log by crashing on purpose.

To try Airloom as a brand-new install without touching your own settings, start it with
`Airloom.exe --settings-folder <folder>`: settings, session, recordings and logs are kept in that folder instead.


**When a plug-in crashes**, it takes Airloom with it (they run together). The next start says which plug-in it was,
and if loops were playing it offers to start them again. A plug-in that crashed Airloom *while loading* isn't loaded
again until you choose **Set > Load plug-ins that crashed** - so a set with one can't crash Airloom at every start.
## Low latency (ASIO)

Through Windows Audio there's a noticeable delay between playing and hearing. For live playing, open
**Settings > Audio**, choose **ASIO** as the type and pick your interface's ASIO driver (most interfaces come with
one - install it from the maker's site). Then use the smallest buffer that plays without crackles: 128 or 256 samples
is typical. Some drivers set the buffer in their own window - **Control Panel** on the same page opens it.

An ASIO driver usually lets one program use the interface at a time, so close other music software first. Airloom
remembers the choice, and if the interface is unplugged it waits for it and reopens it the same way.

## Inputs on another interface

Each input strip remembers the name its interface gives its input, as well as the number. If a set opens with the
inputs listed differently (another driver, another order), a strip moves back to its input by name, and a message says
so. On another interface altogether - a laptop's mic, a friend's interface - a message names the strips to check:
right-click an input's name to pick its source. It's said once; after that the new inputs are remembered.

## Headphones: the cue output (click and preview)

**Settings > Cue** sends a cue to outputs 3-4 of the interface, for your headphones - the audience keeps hearing
outputs 1-2. In it:
- **The click**, on Airloom's beat grid (it follows the BPM, Link and MIDI clock), beat 1 higher: off, *while counting in
  and recording*, or always. It's added after MUTE OUT, so an emergency mute silences the room, not your click.
- **Previews:** **CUE** in the sample editor plays the sample as trimmed, faded and gained, in the cue only - get it
  right before PLAY sends it out front. A sample's menu in the samples list has **Preview in the cue**.
- **Some of the main mix** (*Main mix in the cue*), so you hear everything with the click on top.

On a MOTU M4, outputs 3-4 are **LINE OUT 3 and 4** on the back (its headphone socket plays 1-2): use a small mixer or
headphone amp there, or an adapter from the two jacks to a 3.5 mm socket. An interface with only two outputs has no cue.

## Loops that follow the tempo

Loops you record follow the tempo: change the BPM (type it, TAP, Link, MIDI clock) and each one is stretched to last
the same bars at the new tempo, at the same pitch, carrying on from where it was. The stretched copy is made in the
background a moment after the tempo settles, so playing it costs no more than any other loop.

- **Samples** keep their own tempo until you choose **Follow the tempo** on a channel's card: its length in bars comes
  from a BPM in its file name, or else the nearest whole number of bars at the current tempo. Choose it again to
  turn it off. One-shots always play as they are.
- **Speed** (a channel's card, or its menu): *Half-time* plays a loop at half speed - it lasts twice the beats - and
  *Double-time* at twice the speed, both at the same pitch and in time with the set. A loop that doesn't follow the
  tempo yet starts to. *Normal* puts it back. Saved with the set.
- **Half (drums)** is half-time without the stretching: the loop is cut at its hits and the hits move apart, each at its
  own speed, so drums keep their punch. A hit's ring dies away into the gap after it. It follows the BPM like any other
  half-time. A sound with no clear hits, like a pad, is stretched instead, and Airloom says so.
- **Overdubbing** a stretched loop makes the stretched version its audio first, so what you play lines up with what
  you hear. It still follows the tempo afterwards.
- Stretching works best within about 20% of a loop's own tempo; much further, drums soften and pads smear.
- Older recordings (before 0.9.23) keep their own tempo until you choose Follow the tempo.

## Transposing loops and samples

**Transpose** on a channel's card moves a loop or one-shot up to an octave up or down, a semitone at a time, keeping its
length (and its place in time, if it's playing). Like tempo stretching, the transposed copy is made in the background,
and it works together with Follow the tempo. Overdubbing a transposed loop makes the transposed version its audio.

- **Keys by name:** when Airloom knows a channel's key, Transpose lists keys ("D minor (+5)") instead of semitones, each
  reached the nearest way. It reads the key from the channel's name, its file's name or its group's ("Pad Bb major",
  "bass_Ebm_120", a group called "C Major"), or set it under *Transpose > Its key*. Semitones and octaves are still in
  *By semitones*.
- **Match the instruments:** when an instrument has a key, *Match the instruments* moves the loop into it (to the
  relative major or minor when the modes differ, so a C major loop with A minor stays as it is).
- **Smooth changes:** a playing loop blends from its old key into the new one, over a bar unless you choose otherwise in
  *Transpose > Key changes blend over* (at once, 1 or 2 beats, 1, 2, 4 or 8 bars; for the whole set, saved with it).

## Chop to pads

**Chop to pads** on a channel's card cuts its loop or sample into pieces you play from pads, in any order - the way
breakbeats are flipped. A new group appears, **Chops: (its name)**, with one play-once channel per chop; the loop
itself is left as it was. Each chop is the same sample trimmed (nothing new is saved), and plays transposed and
reversed if the loop is.
- **At its hits (drums)**: cut just before each hit, up to 16 or 32 chops (the sharpest hits, if there are more).
  Each is named by what it seems to be - Kick, Snare, Hat, or Hit - judged by what's new at the hit (lows for a kick,
  mids for a snare, highs for a hat), so a bass under the loop doesn't fool it. It's a good guess, not a promise.
- **Into equal parts (anything)**: 4, 8, 16 or 32 equal pieces - for vocals, melodies and pads, or a drum loop you
  want cut on the grid.
- Chops **cut each other off**, like a drum machine: a new one silences the one before. Untick *One-shots cut each other
  off* in the group's menu to let them ring over each other.
- **Pads:** the group's menu > **Assign to pads**, then press the pad (or key) for the first chop: the rest go on the
  pads after it, one note each (on a Fire, along a row of pads, then the next row). Esc cancels. Each chop's own
  menu can still learn a different pad.
- Trim or nudge a chop with its **Edit sample**; rename it like any channel.

## Auto-chop

**Auto-chop** in a loop's menu rearranges it for you: Airloom cuts it at its hits, plays them back in a new pattern and
saves the result as a **new loop next to the original** - the same length, so it swaps in and out in time, following the
tempo if the original does, transposed if it is. The original is never changed. The new loops are saved with your
recordings, in *Auto-chops*.

Drum presets ask for "a kick", "a snare", "a hat" (see Chop to pads for how hits are named) rather than a numbered
piece, so they work on any drum loop; each chop is brought to the loop's usual hit level first, so quiet hats still
count. If a loop has no clear snare or hat, the nearest thing stands in.
- **Favourites:** *Shuffle the bar* (same rhythm, the sounds swapped round), *Surprise me* (random, but with a kick on
  1 and snares on the backbeat), *Half-time*, *Stutter fill*, *Reverse tail*, *Boom-bap flip*.
- **Grooves:** *Double-time*, *Four-on-the-floor*, *Jungle shuffle*, *Drum and bass* (the two-step, with ghost snares and
  running hats; a loop under 120 BPM plays it double-time), *Trap hats* (rolls in 16ths, 32nds and triplets).
- **Fills**, at the end of the loop: *Snare roll build* (speeding up through the last bar), *Drop-out* (just a kick on the
  last beat), *Tape stop*.
- **Feel:** *Skip and swing* (drops some hits, pushes offbeats late), *Ghost notes*, *Pitched* (some hits tuned up or
  down), *Reverse sprinkle*, *Mirror* (a bar, then its pieces backwards).
- **Vocals, melodies, pads** (cut on the beat grid, not at hits): *Glitch*, *Stutter vocal* (the first sixteenth
  repeated before the phrase lands), *Reverse swells* (each bar's last beat is the next one's start, backwards).
- **Again**: an auto-chop's own menu > Auto-chop > *Again* makes another take of the same preset in its place (in time,
  if it's playing). Shuffle, Surprise me, Jungle, Drum and bass, Trap hats, Skip and swing, Ghost notes, Pitched, Reverse sprinkle and
  Glitch come out different every time; the rest are the same each time.

## Sync with other apps (Ableton Link)

**Settings > Sync > Ableton Link** joins a Link session on the same network (wired or Wi-Fi): Ableton Live, Bitwig,
many iPad and phone apps, and other Link software. With others in the session, Airloom follows its tempo and its bar -
new loops and recordings land on the shared bar - and tempo changed in Airloom (typing it, TAP, a first loop) goes to the
others. Alone, Airloom keeps its own tempo. Loops that follow the tempo are stretched to the session's; the rest keep their own timing,
so it's best to join before starting those. The first time, Windows may ask whether Airloom may use the network: allow it
on private networks. Settings > Sync shows how many other apps are in the session.

## Visuals that follow each loop (LumaTRX)

**Settings > Sync > Send to visuals** sends what every loop, sample, group, input and instrument is doing - its level,
its hits (drum hits, plucks), whether it's playing - and the beat, to a visuals app on the same computer, about 30
times a second. In LumaTRX, an effect's slider can then follow one loop or group (the kick loop, the pads) instead of
the whole mix. It sends numbers, not audio, so it costs nothing you'd notice. The format is in `docs/visuals-feed.md`,
for any app that wants to listen (UDP on this computer, port 9123).

## Sync with other apps and gear (MIDI clock)

**Settings > Sync** shares the tempo over MIDI clock, which FL Studio, drum machines and most music software understand.
- **Send MIDI clock to** a MIDI output: the other side follows Airloom's BPM. When loops start from silence, it gets
  *Start* on Airloom's next bar line (so its bar 1 is Airloom's), and *Stop* when everything stops; SYNC restarts it on
  the bar too.
- **Follow MIDI clock from** a MIDI input: Airloom's BPM follows the other side (to a tenth of a BPM, measured over
  four beats), and its *Start* becomes Airloom's bar 1.
- With FL Studio on the same computer, use a free virtual MIDI cable such as **loopMIDI**: pick it in Settings > Sync,
  and in FL's MIDI settings set the same port to follow (*External sync*) or to send (*Send master sync*). Between two
  computers, a MIDI cable or interface does the same.

MIDI clock carries the tempo and the start, not where in the bar a running song is - start both together, or press
SYNC to line them up again.

## When the interface isn't there

If the audio interface Airloom used last time isn't connected when it starts, Airloom doesn't quietly switch to the
computer's own speakers and mic (with an input's monitoring on, that can feed back). A red banner says *AUDIO INTERFACE
NOT CONNECTED*; plug it in and Airloom starts with it. To play on the computer's own audio instead, click the banner:
input monitoring goes off (press MON again when you're set up) and Settings > Audio opens. Unplugged mid-set, it's the
same banner (*AUDIO INTERFACE LOST*): Airloom waits and reconnects by itself.

## Memory

Samples and loops stay loaded after they stop, so pressing them again is instant - up to a quarter of the computer's
memory (between 512 MB and 2 GB); past that, the ones nothing is playing are let go. Point at the **CPU** meter to see how
much Airloom is using and how much is free. If the computer runs low, a message says so and Airloom lets go of loaded
samples nothing is playing; closing other programs helps. A single sample can be as long as the
computer can hold: about 46 minutes of stereo on a computer with 8 GB or more, about 23 on 4 GB (mono, twice that). A
longer file is refused with a message saying how long it is - trim or split it in an audio editor.

Once a minute Airloom also notes its memory in `memory-log.csv` in its settings folder (`%APPDATA%\Airloom`, or
`LiveRig` on older installs) - the time, the set, Airloom's memory and the computer's, how much audio is loaded, loops
playing and CPU. Over a long set it shows whether memory levels off; about 2 MB is kept.

## Updates

Once a day, when it starts, Airloom asks GitHub (where its source code lives) for the latest version number - nothing
about you or your computer is sent. When a newer version is out, an **UPDATE** button appears at the top of the window;
it opens the shop page to download the new installer, which installs over the old one (sets and settings stay).
**Settings > Updates** turns the check off, or checks right away.

## Licence and source code

Licensed under the GNU AGPL v3. Source code: https://github.com/Lynx-IX/airloom
