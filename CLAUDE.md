# klaudiuszoweVST

AI-made VST plugins for testing and fun.

## Branding
- Company / vendor name is "Maki Plugins" (`KLAUD_COMPANY_NAME` in the root `CMakeLists.txt`); plugin headers show it via `JucePlugin_Manufacturer`.
- Never change an existing plugin's `PLUGIN_MANUFACTURER_CODE` or `PLUGIN_CODE`: DAWs use them to find the plugin in saved projects.

## Locations
- Source code lives in this repo (`C:\Users\user\Documents\GitHub\klaudiuszoweVST`), one folder per plugin.
- Built plugins (`.vst3` bundles) go to `C:\gen plugins`. Each plugin's build must copy its output there
  (e.g. JUCE CMake: `COPY_PLUGIN_AFTER_BUILD TRUE` with `VST3_COPY_DIR "C:/gen plugins"`).
  The path contains a space: always quote it.
- Never commit build output; keep `build/` directories out of git.

## Build
- JUCE is fetched by CMake (root `CMakeLists.txt`); each plugin is a subdirectory under `plugins/`, standalone apps
  under `apps/` (LavAlign), all added from the root.
- Shared UI look (FabFilter-inspired, keep it minimal) lives in `shared/KlaudLookAndFeel.h`; reuse it for new plugins.
  It also draws every popup menu: the ticked item takes the first `TextButton::buttonOnColourId` set on the menu's
  target or its parents (DynMap sets the stage colour on its main view, MSC the module colour on each module
  panel), else the palette accent. Menus have the same 4 px rounded corners as buttons (`cornerRadius`; this needs
  `PopupMenu::backgroundColourId` slightly transparent so JUCE gives the menu a transparent window) and a combo
  box's menu opens right under it: no `withItemThatMustBeVisible`, which slides the menu up over the button.
  `MSC_Tests` (GUI part) checks every dropdown's menu position at 1x and 1.25x. Every hand-made menu needs
  `menu.setLookAndFeel (&getLookAndFeel())` before `showMenuAsync` (a menu does not take the look from its
  target; only combo boxes set it themselves, otherwise it is JUCE's default style) and `withTargetComponent
  (this)` (then `.withMousePosition()` for a context menu) so the ticked item finds the module or stage colour.
- Choices with two or three short options use `klaud::ChoiceButtons` (`shared/KlaudChoiceButtons.h`, segments
  attached to the parameter) instead of a combo box; longer lists stay menus. `setVertical (true)` stacks them
  (MSC Chorus Mode, next to the Mix knob). Exception: a choice sitting among dropdowns stays a dropdown for
  consistency (MSC Dynamic Pan's mod source, next to Comp / Mod Clip / Makeup).
- `cmake -S . -B build -G "Visual Studio 17 2022" -A x64`, then `cmake --build build --config Release`.
- The shared look takes a `klaud::Palette` per plugin (StereoScale uses the default grey, MSC a navy palette
  with one accent colour per module).

## Testing
- Plugins with a `Tests/` folder build an offline test program (`<Plugin>_Tests`); `ctest --test-dir build -C Release`
  runs the DSP checks, and CI runs them on all three OSes.
- `MSC_Tests --snapshot <folder>` also renders the editor to PNG: use it to check the UI after layout changes.
- Tests that need a real on-screen window (menu tests) place it with `klaud::testWindowPosition()`
  (`shared/KlaudTestWindow.h`): the rightmost display, so it never flashes on the user's main monitor.
  That screen is 1920x1080 (MSC at 1.5x doesn't fit: the menu check runs at 1x and 1.25x).

## MSC (plugins/MSC)
- Chain: input band split (processed = filter(x), unprocessed = x - filter(x), so it always sums back to x)
  -> dynamic pan -> Haas -> Juno-style chorus -> dimension -> image, then the unprocessed band is added back.
- Modules default off; touching any control in a module switches it on. Off modules are skipped (15 ms fades).
- Dynamic pan: modulator = filter(mod source, read from the plugin input, not the input module's band)
  / max(its own peak level, floor `dp_thresh`) -> x amount = p, then
  side += mid * p (mono: L = x(1-p), R = x(1+p)). So peaks reach exactly Amount at any loudness and the
  panning fades out below the floor. Mid is untouched, so the effect cancels exactly in mono: this is the
  module's core promise, keep it. Never process L/R separately there. The modulator compressor and clipper
  were removed (they only added harmonics; the plugin should add as few as possible): `dp_clip`, `dp_comp`,
  `dp_makeup` stay in the layout as "(unused)" so old projects load, and are tested to change nothing.
  Above 100 % it overpans (one side flips polarity, kept on purpose); stereo peaks can rise up to +6 dB at |p| = 1.
  Level follower: instant attack, 20 ms hold (a peak within 0.1 dB renews it), 50 ms release. The hold makes
  steady tones above 25 Hz read flat (tested: no 4f/6f ripple harmonics on 40 Hz); the short release makes a
  drum's body pan as wide as its transient (tested; with the old 150 ms release the body got about half).
- Dimension = Xfer's DimensionExpander (the Dimension half of Serum's Hyper/Dimension), measured by deconvolving
  Reaper renders of noise (`dsp::dimension` in `DSP.h`): mid -> 4 whole-sample delays (15 ms + 99.5 ms x size,
  then x1.18 each) -> gains 0.500 sin, -0.445 cos, -0.484 sin, +0.470 cos of one 0.4547 Hz LFO -> x mix -> added
  to the side only (mono sum untouched, dry never attenuated). Taps stay on whole samples (interpolating dulls the
  highs: -4.7 instead of the measured -3.47 dB side on noise); a Size change glides between them. `MSC_Tests`
  checks the taps, the -3.47 dB level and the mono sum. The `dm_*` group was added after 1.0, so it is appended
  last in the layout (new parameters and factory presets always go at the end).
- Chorus Rate (`ch_rate`, added after 1.0, appended last) multiplies the Juno speed of the selected mode
  (`chorusModeRates`, 0.25-4x); its default 1x must stay bit-identical to the original chorus (tested).
- Panels share a row grid (`splitRows` in Components.cpp): row 1 = Dynamic Pan's top block height, so every
  row-1 knob shares the Amount knob's centre and value line; rows 2 and 3 split the rest evenly.
- `PluginMeasure` can't reproduce DimensionExpander (its side comes out ~40 dB low, delays 4.5x short, even with
  host time info), so the measurement used renders from Reaper instead.
- Parameter IDs in `Parameters.h` are saved in projects and presets: never rename or remove them.

## DynMap (plugins/DynMap)
- Multiband "dynamic mapping" (FabFilter Saturn's band system + Image-Line Maximus's drawn compressor curves).
  Chain: in gain -> Input stage -> band split -> band stages (solo/mute) -> sum -> Master stage -> out gain
  -> clipper -> true-peak limiter -> auto gain -> delta. The global Mix scales every stage's own dry/wet
  (never a dry signal around the whole plugin: min-phase crossovers shift phase, so that would cancel);
  Delta subtracts the dry input run through a copy of the band split, so neutral settings give silence.
- A stage (`Source/Stage.*`) = pre gain -> detector -> level curve (input dB -> output dB, gain = out - in,
  bottom edge = silence) + transient curve (x = attack/tail measure, y = gain) -> x Amount, clamp to max
  boost/cut, smoothing -> saturation or waveshaper mode (curve applied per sample), oversampled -> post, width, mix.
  Followers run on linear amplitude after a short peak hold, so steady tones read their true peak; the
  transient measure is dB(fast^2 / (slow-attack * slow-release)), positive on attacks, negative on tails.
- Bands belong to 12 slots: slot 0 is the lowest band, slots 1-11 own the crossover at their lower edge
  (`b<n>_on/_freq/_slope`); the layout sorts used slots by frequency, so splitting never renumbers bands.
  Minimum-phase crossovers are LR (6/12/24/48 dB/oct) with allpass compensation (sum is flat); linear phase
  designs nested FIRs on a background thread (sum is an exact delayed impulse).
- Sidechain = inputs 3/4 (bus on by default), scaled by `g_scgain`. Per stage `scsrc`: own signal, sidechain
  (bands: the same band of the sidechain, split by its own crossover) or sidechain full (bands: the whole
  sidechain). Sidechain copies are delayed to line up with the audio each stage sees. `g_sclisten` outputs it.
- Level curves can use linear amplitude axes (0..2, i.e. up to +6 dBFS) like Maximus, whose graph is not in dB:
  measured, its default curve gives +10.6 dB to quiet signals. `Curve::gainAt` converts, so the engine only
  ever sees dB tables. Past a linear curve's right edge the output holds its end value (Maximus limits there),
  and level tables reach +36 dB so pre gain can push past the edge. The "Linear ..." presets are Maximus factory
  presets read from their .fst files (knobs + curves; curve slots low 0, mid 2, high 4, master 6; bend on a
  segment's end point, ~1.65x ours) and corrected against FL Studio renders of six mastered songs (per-band
  loudness within ~0.7-1.3 dB) plus the sine kit for transients. Maximus PRE: amplitude = (e^(3.9 n) - 1) /
  (e^1.95 - 1), n = stored / 2000; POST: amplitude = stored / 1000. Bands in its RMS sustain mode let
  transients through like a classic attack at ~0.7-0.8x ATT, not like Ease.
- Detector timing modes, measured on the Maximus VST (all within ~0.2 dB of it):
  - Release mode (`rellaw`): Classic (one-pole, shaped by `relshape`), Auto (a dB follower charging over 3x
    and releasing over 6x the release time holds the release up on sustained level only), or Accel 1-8 =
    Maximus's REL curves: after the 10 ms peak window the envelope falls A * (t / release)^p dB.
  - Attack mode (`attlaw`): Classic or Ease 1-8 = Maximus's attack: ~45 % of a gain drop at once, the rest
    through a chain of 1-7 one-poles on the gain (dB). REL 2 (`rel2`, 0 = off) is the same chain on the gain
    coming back up (Maximus's REL2, applied after the first release); its shape follows the Ease number.
  - Maximus knob laws: ATT/SUSTAIN ms = 2 * (501^v - 1), REL/REL2 twice that; master ATT is a lookahead;
    SUSTAIN s ms (peak mode) = DynMap hold s - 10 ms.
- Input low cut (`g_lowcut`, 12 dB/oct, off at the bottom so Init stays bit-exact); width on every stage.
- History view (toggle in the band display's corner): stages push ~5 ms frames (in/out peak, gain range,
  transient gain) through a lock-free FIFO (`History.h`); `HistoryView` drains it on a timer.
- Curve undo/redo (`CurveUndo`, owned by the processor): a finished edit or drag is one step; cleared
  when a preset or project loads. Factory presets are grouped by category (`categoryOf` in Presets.cpp).
- User-facing text never needs Maximus knowledge: only the "Maximus" detector style is named after it; tooltips,
  descriptions and preset names (e.g. "Lift & Limit Master", "Linear ..." in the "Linear Curves" section) don't
  mention it. Code comments and docs may.
- Detector styles (`DetectorStyleBank` in Components): 12 built in + Custom 1-6, saved to
  `<user app data>/Maki plugins/DynMap/DetectorStyles.xml` and re-read by every instance when the file changes.
  Simple view: style grid + MAX BOOST/MAX CUT/DET HP (styles never set those); Advanced: every knob, with a style
  menu (arrows, apply, "Save to ... (Custom n)" then a name prompt, "Reset custom detection styles..." with a
  tick-list confirm dialog) in the panel header.
- Grid snapping (3 dB steps): Shift always snaps; the grid icon in each map's header (and the last item of the
  curve right-click menus) switches snapping on for mouse-only use. One UI state property `snapToGrid`, kept
  across preset loads like the other `uiProperties`.
- Curves are not parameters: `CurveBank` keeps them in the state tree child `CURVES` and hands baked tables
  to the audio thread through `CurveSlot` (spin lock, try-lock on the audio side).
- Latency is reported exactly (lookahead, oversampling, linear phase, limiter) and changes only with those settings.
- `DynMap_Tests` checks transparency (bit-exact init), latency, crossover flatness, static curve accuracy,
  transient curves, limiter ceiling, sidechain, presets and state; `--bench` measures CPU, `--only <group>`
  runs one group, `--snapshot <dir>` renders the editor. `--kit <wav>` writes a measurement signal and
  `--compare <render.wav> [--preset <name>]` measures another plugin's render of it (static curves, attack/
  release, frequency response) next to DynMap: used to match FL Studio's Maximus, which can't be hosted here.
  `PluginMeasure --plugin <x.vst3|x.dll> [--list] [--set "<name>=<text>|#<index>=[norm]"] [--state-in/-out <f>]
  --render <in> <out>` (Windows) hosts a VST3, or a VST2 through its own minimal loader (`Tools/Vst2Host.h`,
  no Steinberg SDK), to render the kit: OTT Style / Extreme OTT were fitted to Xfer OTT this way (OTT
  detects RMS), the timing modes to Image-Line's Maximus VST (a demo: it ignores loaded state, so only its
  parameters can be set, and its curves stay at the default straight-to-0 dBFS limit).
  `DynMap_Tests --render <in.wav> <out.wav> [--preset] [--set] [--curve]` runs any file through DynMap. The
  OTT presets are fitted on a music-like kit (drums, bass, pads, quiet passages, noise steps, vocal) as well as
  the sine kit, with 4-point monotone curves: tones alone overfit OTT's quirks.

## WaveRef (plugins/WaveRef)
- Reference A/B on the master bus: "Mix" = the DAW's signal, "Ref" = a loaded file (16 slots in two rows, WAV/AIFF/FLAC/OGG/MP3
  through JUCE, decoded once and resampled to the host rate with a windowed sinc, kept in RAM as float: about 90 MB
  per 4 minutes). Both are always analysed; A/B only chooses what is heard. Zero latency, bit-exact when A is selected
  and monitoring is off (`WaveRef_Tests` checks it).
- Switching is a 5 ms crossfade (short so a kick keeps its attack). `RefPlayer` plays the loop with voices: every jump
  (loop wrap, restart, slot change) starts a new voice and fades the old one, so nothing clicks. B with an empty slot is silent.
- Loudness: BS.1770 K-weighting + gating (`Loudness.h`). The ref loop's loudness comes from precomputed 100 ms energies
  (`TrackData::subEnergies`), the mix's from `LiveMeter` (3 s ungated or 30 s gated, chosen by `lm_mode`). Match gain =
  mix - ref loop, clamped to +-40 dB and applied through a 250 ms ramp, on top of the manual trim. Both analysers see the
  matched level.
- Spectrum (`Spectrum.h`): mid = (L+R)/2 and side = (L-R)/2 of mix and ref (4 curves). The audio thread only fills FIFOs
  (and only while an editor is open); the editor's timer runs the FFTs. Levels are noise-normalised, so white noise of RMS 1
  reads 0 dB at any FFT size. Curves are averaged in the power domain (speed = time constant), smoothed over 1/N octave
  (mean power) or, with smoothing off, the loudest bin between neighbouring points, so a sine never falls between points.
- Tracks reach the audio thread through `Slot::pending` -> `Slot::active` (raw pointers; the message thread keeps the owners
  and frees old ones in `collectGarbage()` only 2 s after retiring them and once the audio thread has moved on).
  Loop positions are kept in seconds in the state tree (`SLOTS`), the audio thread reads sample atomics.
- Editor settings (colours, FFT size, speed, smoothing, tilt, range...) live in the state tree child `UI` and in
  `<user app data>/Maki plugins/WaveRef/Settings.xml`, which new instances start from. Tests have no message loop: they
  use `loadFileBlocking`, `hasLoadsInFlight()` + `drainFinishedLoads()` and `WaveRefEditor::refresh()` (what the timers do).
- Parameter IDs in `Parameters.h` are saved in projects: never rename or remove them. `numSlots` is 16 (the `slot` choice
  list only grew, so saved indices keep their meaning); keys 1-8 pick the top row, Shift+1-8 the bottom one.
- Remembered references: every file loaded into a slot (path, loop, cues, bpm, bar start) is written to
  `<user app data>/Maki plugins/WaveRef/References.xml` (`Storage.h` holds the folder; tests redirect it), and a new instance
  fills its slots from it in its constructor (selected slot decodes first). Each update is a read-modify-write of one slot so
  several instances don't clobber each other; loop/cue/tempo edits are debounced (AsyncUpdater + timer) and only follow the
  file they were made on. A project's saved state always replaces the remembered slots. Toggle and "forget" are in the
  options menu; paths only, the audio files are not copied. RAM: every loaded slot is decoded (about 90 MB per 4 minutes).
- Reference transport (`ref_play`, `ref_mode`): Free = own transport (play/stop holds the position, 4 cue points per slot,
  double-click on the waveform plays from there, space bar, Q W E R). A seek goes through `seekRequest`; `RefPlayer` keeps the
  loop rules (before the loop it plays on into it, after it it runs to the file end and comes back; `inLoop` per voice).
  Host time = reference time = host time + `sync_offset` (no looping, voices re-aimed when more than 64 samples off).
  Beats = the reference's beat grid (`SlotInfo::bpm`/`downbeat`, seconds) follows the host's PPQ: ref time =
  downbeat + (ppq + `beat_offset`) x 60 / refBpm + `nudge_ms`. At equal tempo it uses the plain player (exact), otherwise
  `StretchPlayer` (Rubber Band R3, real-time, vendored through FetchContent as a single-file build; GPL v2+ so it is
  AGPL-compatible): it is primed with the start pad / start delay at the expected position, bends its time ratio by up to
  3 % to hold the position, and re-primes (cross-faded, 3 voices) when more than 40 ms off. Key lock off = varispeed. Measured: clicks
  land within ~7 ms of the host's beats at +-25 % tempo; about 8-12 % of one core while stretching.
- `BeatAnalysis.h`: tempo + bar start for a loaded file (onset curve, autocorrelation with a 125 BPM prior, fine tempo/phase
  search on the whole file, grid nudged onto the real attacks). Fast tempos can come out at half speed: the UI has /2, x2, tap.
- Monitoring order after the A/B crossfade: delta (mix - ref, matched) -> side or mono -> listening band. `side` wins over `mono`.
  The listening band can be dragged out on the spectrum (create, resize the edges, move, double-click clears).
- `Stereo.h`: smoothed correlation and width (side share) of mix and ref, plus decimated points for the goniometer.
- Parameter and state keys added after v1 (`ref_play`, `ref_mode`, `sync_offset`, `beat_offset`, `nudge_ms`, `key_lock`,
  `side`, `delta`; slot attributes `cue0-3`, `bpm`, `downbeat`) are saved: never rename or remove them.

## FloorMatch (plugins/FloorMatch)
- Made for friends doing film dialogue: all boom takes on one track, background noise brought to one target
  level (A-weighted, dB where a full-scale sine is 0) and optionally one colour; dialogue must stay untouched.
  Noise is only matched, never removed completely; "Room tone fill" adds shaped noise to takes below the target.
  Its only job is balancing backgrounds between takes (the friends follow it with a peak compressor, no makeup).
  Noise events inside a take (close cloth rustle, a passing car) are left alone by design: only sharp steps
  (< 150 ms) seen by at least a quarter of the bands count as cuts; everything else holds the background.
- DSP is in `Source/Engine.*` (STFT ~21 ms, 75 % overlap). Noise floor per bin = robust truncated mean over a
  window before and after each frame (lookahead, reported as latency); per-band cut detection picks the side
  that belongs to the current take, frames > 6 dB over the estimate are labelled speech and skipped, long
  phrases hold the last estimate, rises without a cut are rate-limited. Gain = sqrt(beta) + (1 - sqrt(beta)) *
  speech gain (MMSE-LSA + presence, lookahead attack, 50 ms release).
- Learned profile (61 bands of 1/6 octave, dB per Hz) is saved in the state tree property `profile`, not a parameter.
- Display: 1/12-octave curves (+ live input spectrum, toggled by the state property `showInputSpectrum`) and a
  ~15 s timeline from `Engine::TimelineColumn`s (~50 ms each): background in/out, target, input level, cut
  markers (where the estimate steps across most bands; set up to `timelineSettle` columns late, so the
  processor only copies settled columns), event-held shading and max-reduction-reached flags.
- `FloorMatch_Tests` measures everything on synthetic takes (formant "speech" over different noises joined with
  cuts); `--quality` isolates speech and noise via shadow channels, `--bench` measures CPU,
  `--render in.wav out.wav [--target dB] [--quietest] ...` processes real recordings for listening tests,
  `--trace in.wav <from s> <to s> [lookahead] [--bin k]` prints the estimator's per-band decisions over time.
  Keep these numbers passing when tuning: the thresholds encode the quality bar.

## LavAlign (apps/LavAlign)
- Standalone app (`juce_add_gui_app`, not a plugin), a free alternative to Sound Radix Auto-Align Post: aligns
  lav mics to the boom in recorder files and writes aligned copies. Made for the same film-dialogue friends as
  FloorMatch (one of them uses Pro Tools, so files in / files out suits every DAW). The Windows build copies
  `LavAlign.exe` to `C:\gen plugins`; CI ships `.exe` / `.app` / Linux binary in the zips and both installers
  (Program Files\Maki Plugins + Start menu, /Applications).
- Engine (`Source/Align.*`, no GUI): delay convention out[n] = polarity * lav[n - delay(n)], delay > 0 = lav early.
  1. Coarse offset (`Settings::maxOffsetMs`, UI "Search"): sum of per-segment PHAT-0.8 correlation magnitudes
     (one whole-file correlation smeared when the delay moves and picked wrong peaks), slight preference for
     small offsets. 2. Polarity: evidence-weighted vote of every third frame's strongest peak.
  3. Frames (~43 ms window, hop/4, cross-spectra averaged over +-`contextMs` = 70 ms, coherence-weighted
     gamma^2/(1-gamma^2) GCC on a half-sample lag grid, 120 Hz - 8 kHz) -> Viterbi over 0.08 ms cells with an L1
     cost per change and a fixed cost for a jump (cuts, other talker; crossfaded 10 ms when rendering; each
     jump then moves to the quietest lav moment within +-150 ms if that is >= 6 dB quieter, so it doesn't
     flam mid-word: on an edited Pro Tools dialogue scene 4 of 22 jumps were mid-speech, 1 after) ->
     sub-sample refine near the path -> Whittaker smoother per segment (`smoothingMs` 80; UI Follow
     Steady/Normal/Fast = 160/80/40), held flat before the first / after the last confident frame.
     `found` needs >= 25 frames with weight >= 0.2 (booth silence reached 38), otherwise the lav is left untouched.
  4. Render: 64-tap Kaiser (beta 9) windowed sinc, 1024 phases; integer delays are an exact copy (tested).
  5. Spectral phase correction (`correctPhase`): block stats every 0.25 s, +-1.5 s Hann, 1/6-octave (>= 60 Hz)
     complex smoothing, coherence-gated phase-only filter, IR tapered to +-8 ms, WOLA with interpolated filters.
     Magnitude untouched (tested: <= 0.12 dB per octave).
- Roles in the UI are *Ref / Align / Off* (code: `Role::boom / lav / off`): the Ref is usually the boom, a lav for
  lav-to-lav sync (tested on an edited scene: lav vs lav -0.07 -> 0.46). Phase correction statistics restart at
  each delay step (`Settings::phaseBySegment`, made no measurable difference on that scene but is the right model).
- Tracking is at its ceiling: a cross-validated oracle (best delay per 100 ms piece chosen from its neighbours,
  `scratchpad/py/oracle2.py` in the session that built it) scored at or below LavAlign on every real file. Low
  scores on some lavs come from little shared sound (bleed, room, noise), not from tracking. Aligning each mic
  to Ref + the other aligned mics (two passes) only gave +0.008 mix coherence / +0.08 lav-lav: not built.
  Next real comparison: the same files rendered through Auto-Align Post 2's trial.
- The app links the MSVC runtime statically (`MSVC_RUNTIME_LIBRARY`): `LavAlign.exe` is one file that runs on a
  PC without the VC++ redistributable (the plugins still need it).
- Quality metric (`measureQuality`): power-weighted mean cos(phase) of boom vs lav per 1/3 octave 150 Hz - 8 kHz
  over short frames; the UI shows it as "phase match" %.
- Tuning data (not in git): `C:\Users\user\Documents\LavAlign test data` (Zenodo 10.5281/zenodo.10844598 lav DPA
  6060 + cardioid at 50 cm, CC BY-NC-ND; AMI meetings lapel vs table array; `real_pairs.txt`, `listen/`) plus the
  friends' Zoom F6 AAF media in `Downloads\AAF_NEW` (boom Tr1 = A3, lavs Tr4/Tr5 = A4/A5, both lavs polarity
  inverted). `LavAlign_Tests --tune [smooth= context= phase= ...] real=<list>` prints synthetic delay error and
  real time-only quality. Measured on 16 real pairs: untreated ~0, one fixed offset 0.48, dynamic 0.67,
  dynamic + phase correction 0.80. Real data prefers faster tracking than synthetic; don't over-smooth.
  `--batch-eval <pairs.txt> <out.csv> [smooth=]` runs many short pairs in parallel (one CSV row each: delay,
  polarity, quality untreated / fixed offset / tracked / + phase). Whole Zenodo set (5,652 files, 4.6 h, 18
  talkers, `zenodo_pairs.txt`): -0.10 / 0.84 / 0.86 / 0.96; polarity consistent on every speech file, every
  silence-only file rejected; per-talker delay is stable except where the talker moved between recordings.
  Even there Follow Fast (40 ms) scored marginally best and Steady worst; Normal (80) stays the default because
  the user approved its renders by ear.
- Files (`Source/WavFile.*`): own RIFF/RF64 reader/writer. Every non-audio chunk (bext timecode, iXML, Zoom/SD
  notes) is copied verbatim, the sample format stays, untouched channels are copied byte for byte (tested),
  writes go to `.partial` then rename, never over the source. Track names: iXML TRACK_LIST, else bext `xTRKn=`
  lines (numbered by recorder slot: taken in order when the numbers run past the channel count).
- Takes (`Source/Session.*`): files grouped by overlapping bext timecode (> 25 % of the shorter), files without
  timecode only with files added in the same drop (mono). Roles are stored per key (track name, or a short
  file-name prefix like `A3` for AAF media) and apply to every take; all channels with the boom's key are booms
  (overlapping AAF clips) and each lav is compared with the boom file it overlaps most. Export: same names into
  `Aligned/` next to the source (or a folder; optional `_aligned` suffix), poly files keep all channels, or
  "Split lavs" mono files (bext kept, iXML dropped). Folders named `Aligned` are skipped when adding.
- Speed: analysis is split over threads (lavs in parallel, each lav's frames in blocks); ~25x real time per lav
  on the 12600K. `requestFullSpeed()` (Platform.cpp) opts the process out of Windows power throttling: without
  it the 12600K's scheduler moved the work to E-cores and analysis ran 4-5x slower.
- `LavAlign_Tests`: synthetic speech-like pairs (moving / walking / cut / wireless / offset / inverted /
  unrelated), renderer exactness, phase correction, BWF round trips (16/24/float, RF64, Zoom names), sessions.
  CLI: `--align boom[:ch] lav[:ch] out.wav [--curve csv]`, `--process <out dir> <files/folders> [--role key=boom]
  [--split]`, `--tune`, `--bench`, `--snapshot <dir>` (renders the window).
- Text built in loops must use `juce::MemoryOutputStream`, not `juce::String <<` (quadratic: a 20 min CSV hung).
- Bash heredocs in this environment turn `\\n` / `\\x..` escapes into real characters: patch C++ with the Edit
  tool or a Python script written with Write, not inline heredocs containing backslashes.

## HitStack (plugins/HitStack) - prototype, not in the pack yet
- Still in development: the user said backward compatibility doesn't matter yet, so ids, ranges and the saved format may
  change freely. Once it is released the usual rule applies (never rename or remove what is saved).
- Layered one-shot sampler for sound design. The first time a hit is heard it is computed live; two low-priority threads
  shared by all instances (`RenderPool`) render the same hit in the background, and from then on it only plays that
  render. Not in README / INSTALL / the installers' lists until the user decides it joins the pack.
- Files: `Patch.*` (the sound as plain values, saved as the state child `PATCH`), `Renderer.*` (patch -> audio for one
  hit), `Stretch.*` (time stretching, no JUCE), `Engine.*` (voices, stored renders, threads), `Preview.*` (the picture), `Dsp.h`, `Chaos.*` (variants and their sequence), `DragOut.*` (the WAV); UI in `Components` / `WaveEditor` / `LoopPanel` / `Blocks` / `EffectMenu` /
  `PluginEditor`.
- Core promise: live and stored are bit-identical, so a sounding hit can switch from one to the other. Both run
  `HitRenderer`, which always works in the same 64-sample steps from the hit's start. Never make anything depend on the
  host's block size, on time, or on state shared between hits. `HitStack_Tests` compares them to the bit.
- `HitKey` = what a hit depends on (note, velocity in 32 steps, 4 macros in 256, tempo, length of the note, chaos variant). `PatchUsage::reduce` drops what
  the patch doesn't use, so hits share renders. Velocity > Level, output, Gate
  release and Mono are applied after the render and cost nothing.
- Where the note or the velocity changes the sound (Notes = Follow counts), a hit is rendered only once it has come back
  a second time (`timesHeard` / `repeatsNeeded`): loops get cheap. One-offs are still taken over by the background, see below.
- Pitch: `dsp::PitchKernel`, 128-point Kaiser sinc (cutoff 0.955, images and aliasing under -100 dB); not going up in pitch it reads
  ready rows of weights (`readAll`, 3x faster), otherwise by table lookup. SSE2 by hand because
  compilers don't vectorise float sums. `SincTable` (48 points) is only for Erode's moving delay now, one row of weights per fraction so it vectorises.
- Length (Sample block's menu): Tape = pitch and length together, plain resampling. Clean / Smooth / Grains stretch first
  (`Stretcher` reads the sample at will: no latency) and the resampler then pitches the result, so pitch envelopes stay exact
  to the sample. Clean and Smooth are phase-locked overlap-add per frequency band (Clean 4096/1024 split at 4 kHz with
  detected attacks played 1:1, Smooth 8192/4096/2048). Window sizes come from measurements against sounds with a known
  stretched version (log-spectral distance at 2x: Clean 3.9, Smooth 4.0, Rubber Band R3 5.4, R2 7.8). At 100 % and 0 st with nothing
  modulating them the stretcher is bypassed, bit-exact. Turning Length on Tape switches to Clean.
- Level of a layer = Fades or ADSR (last box of the Sample block; both sets of values are kept). The ADSR sits before the
  effects, so a reverb rings out after the key. Letting go counts in the renderer's own 64-sample blocks
  (`HitKey::gate`, `HitRenderer::letGo` / `gateFor`), so live = stored holds. A stored hit let go at a length that has no
  render yet fades by itself (`Voice::interim`) until a live renderer takes over (`Handover`, 256-sample crossfade); renders per
  note length are only made for lengths that come back. The key's length for Play, the picture and the WAV is
  `HitStackProcessor::gateMs` (flag over the waveform, dashed line), saved with the project.
- Chaos (`Chaos.*`, `ChaosPanel.*`): the user wanted chance without real randomness. Two sources, Chaos 1 and 2 (-1..1), with
  eight variants = fixed pairs of values, all eight rendered as soon as one was heard (`Engine::want`, `HitKey::variant`). A sequence
  (up to 16 pages of 32 bars, default 4 pages of quarters = 32 bars of song; new instances start with a random one) says which
  variant plays at which place in the song. More hits inside one bar take the bars after it, a variant that has just played
  is passed over, hits within 20 ms are one chord, and with the song stopped every hit takes the next bar. Only the
  song position and the hits since the start decide, so live, stored and exported agree.
  Values are part of the sound (`edit`), the sequence isn't (`editSequence`, `Patch::sound` stays): changing it keeps every
  render. `viewVariant` is what the waveform, Play and Drag WAV use (Ctrl-drag exports all eight). Clicking a Chaos tile opens
  the panel between waveform and edit bar.
- Loops (`LoopMode`, `LayerRenderer::read`, `TimeMap`; `LoopPanel.*`): two modes per layer, the user's split. Sustain = only the sample
  goes round, envelopes and effects run on once. Loop = every round takes the envelopes of the whole layer back to the loop's start
  (`TimeMap` keeps the turns, because blocks behind a latency still ask for moments before the last one); tails and filters go on, the ADSR
  never starts over, envelopes on the Sum don't loop. Let go: Fades play the rest of the sample, an ADSR keeps going round through its
  release. Rounds 0 = "Key". Loop start, length and rounds can be modulated, start and length take envelopes, read at each turn.
  - Two read heads: after a turn the old one runs on and fades out (at most half a round; `seam` lifts the middle by how alike both sides
    are). Free lengths are measured in the file, and stay fractional under 2000 samples so a short loop is in tune; with Sync a round is
    counted in output samples with the fraction carried over, so it never drifts, and is silent when the sample is over early.
    Clean / Smooth start a second `Stretcher` at each turn, rounds under 30 ms are read straight from the file. Waves just run on.
  - A held loop has no end, so its stored render is only the beginning (`Stored::partial`, as long as the key was held lately, `neededOf`),
    and a voice that gets near the end goes on live through a `Handover` (its patch comes from `Stored::patch`). 120 s at most.
  - UI: the Loop button next to Reverse switches it on (whole sample, Loop) and opens the panel; again = off. Its lane above the waveform is
    there only while the layer loops. Later rounds are drawn from the turns the picture really had (`Traces::turns`).
  - Tests: `--looping` (with CPU of short loops), `--loop-gui`.
- Modulation amounts on pitch and dB controls are shown in st / dB; the bar for pitch is cubic, so small detunes can be set.
- Drag WAV (`DragOut`): renders on mouse down, writes on drag: 32-bit float, host rate, what Play plays (root, velocity 100,
  Output, macros now), into Documents/Maki Plugins/HitStack/Renders, never overwriting. Unchanged sound = same file.
- FM and AM (`Fm`, `Am`, `Listener` in Renderer.cpp): `Module::listensTo` = the id of another layer's Sample block, 0 = Self (what
  arrives at the block). The block runs a `LayerRenderer` of its own for that layer, in step with the hit's time (start delays
  included), so it works for muted layers and doesn't depend on the order of layers; the source's fader and mute don't count.
  Taken: after its effects, or the sample alone. A layer that is already being built (a circle) is taken as the sample alone, and a
  hit has 24 of these renderers at most. A removed source = the block passes the sound on. `PatchUsage::of` and the picture's
  `Front::others` look at what is listened to as well. FM is phase modulation: a delay line at 4x, its middle (40 ms) is latency,
  Depth in ms either way, six-point reading. AM uses Ring Mod's Carrier formula. Uses: the wave, its level, the level turned round.
- Generated waves (`Waves.*`, `Patch::addWave`): a layer whose `SampleData::wave` isn't none. `audio` is then only for the eye (and the
  length); the renderer works the wave out itself: `Tone` = tables per quarter octave, blended, no aliasing (-113 dB) and bright at any
  pitch, `Noise` = a loop of 2^17 samples without a seam, one value per host sample at 0 st. Pitch never changes a wave's length, so Tape /
  Clean don't exist for it; its block's menu switches the wave and shows Phase instead of Sync. Made as long as the longest layer
  (trimmed, pitched and delayed as it is; 1 s without any), at -12 dB, with a 5 ms fade out, noise with Notes on Fixed. In tune with the root (`Patch::setRoot`
  makes them again: never set `rootNote` alone). Projects save kind and length. Right-click on the empty slot adds one (left-click still
  opens a file), on a layer replaces it; "New wave" in FM's and AM's menu adds a muted one and listens to it. Pitch can be typed as a ratio (x3, 3:2).
- Speed of the DSP (`Dsp.h`): everything heavy works on whole blocks of 64. `Oversampler` = two half-band steps, `up` -> four values per
  sample -> `down` (flat to 20.7 kHz, latency 56): use it for every new block that bends or multiplies. `quickExp2`, `quickLog2`,
  `softClip`, `sineOfTurns`, `warp` have no branches, so loops over them vectorise; envelopes are mapped to values that way. AVX2 only
  in functions marked `HS_AVX2` behind `hasAvx2`, always with an SSE2/NEON way (`F4`) next to it; one machine always takes the same way, so
  live = stored holds. `-DHITSTACK_NO_AVX2=1` builds the other way for tests. Never write single floats and load them as a
  vector right after (store forwarding stalls: this made an AVX2 version twice as slow).
- Memory: a stored hit is cut where it falls under -100 dB for good, and kept once when both sides are equal. All instances of the process
  share one limit (`RenderPool::limit`, a 32nd of the computer's memory, 128 MB - 1 GB); over it the render that hasn't been played
  for longest goes, whichever instance it belongs to. Renders are only a cache: a missing one plays live and is made again. The same file is
  decoded once per process (`SampleData::fromMemory`), mono files are kept once. The editor's pictures go when it closes
  (`releasePictures`). `--bench-memory`: 20 instances with 16 different hi-hats each take 90 MB together.
- CPU under load (measure with `--bench-heavy`: long allpass + reverb, overlapping notes, a knob being turned; `--bench-turn`:
  the user's hi-hat in sixteenths with a knob being turned, split into audio, background and editing):
  - `Engine::relieve`: every hit that sounds live is rendered at once by a render thread, whatever patch it belongs to (also
    while a knob turns, also one-offs), and the voice changes over as soon as that is done: the audio thread works out some
    20 ms per hit instead of the whole tail (hi-hat: 14 % -> under 2 % of a core). Such renders are dropped after their hit (`once`)
    unless they are worth keeping anyway. Not for keys that are still held on a layer with an ADSR.
  - The picture (`PreviewMaker`, `Preview.*`) is drawn from the left in slices of 4-11 ms over the one before, so it moves with every
    frame however long the sound is; it may take 25 % of a core while something plays, 85 % otherwise. When the exact one would take
    more than 6 ms, drafts are drawn while knobs turn (`Effect::draft`: no oversampling, linear interpolation in Erode, 4-point
    pitch; same delays; columns are 0.6 % off on average), only as far as is on screen, and the exact picture follows 120 ms after
    the last change. What comes into the turned block is kept (`Prefix`, one for drafts, one for exact pictures), so only what
    comes after it is worked out again. Never use drafts for anything that is heard or exported.
    Zoomed out, drafts of long sounds take only every second or fourth sample (`strideFor`: 16 values per column stay, and only when the
    draft would take more than 9 ms); each exact picture checks the draft before it and stops that for sounds where it shows (`trusted`).
    `--bench-picture`: four seconds through eight blocks, 73 ms exact, 40 / 21 / 11 ms drafted (every, second, fourth sample) on a cloud core.
  - Waveforms are painted from `Peaks` (lowest and highest of every 32 samples) once a column covers 64 samples or more.
  - `ChainEnd`: once the sample is over, blocks that have fallen silent are skipped, front to back; deterministic, so
    live and stored stay identical. A long tail costs only the block that makes it.
  - `Engine::limitLoad`: when live playback takes over half of real time, the quietest live voices (old tails) fade out;
    never the newest, never in an export. Tests switch it off (`setLoadLimit (0)`).
  - While a knob turns a patch gets 2 live renderers instead of 8; the rest is added when it rests. The other notes of a chord
    play one of the last five patches meanwhile (`Engine::earlier`): with 2 alone chords lost notes. A key held through an
    edit lets go with the release the knob shows by then (`takeRelease`).
  - Patches reach the audio thread through one atomic pointer (`pending`), no lock: a low-priority thread stopped by the
    system while it held the lock made notes miss their patch.
- Moving macros (automation or a hand): while a used macro moves, and 0.4 s after, new hits play live and nothing is
  looked up or rendered ahead; sounding hits follow it (10 ms glide, `Voice::moved`, never stored). A hit playing from its
  render gets a live renderer first: a render thread runs one up to a bit past the voice (`Handover`), and the voice
  changes over where both are identical. Sample start/end, fades, delay and Take are read at the start of a hit only.
  Turning a knob holds renders ahead until it rests for 200 ms (hits that are sounding are still taken over). The editor doesn't redraw the waveform for
  automation while the host plays. `testMovingMacros` covers all of it, including that an export equals playback.
- Creative blocks: Ring Mod (4x oversampled, exact start phase), Allpass (0-128 second-order stages, pinch up to 9: the user's limits; cost kept low by
  running 8 or 16 stages of both channels at once, each a sample behind the one before, about 0.5 % of a cloud core at 128), Erode (like Ableton's Erosion: noise or
  a sine moves a very short delay; the Add modes mix noise in). Noise is the same on every hit (seeded by Take).
- Patches are immutable once shared: `HitStackProcessor::edit` copies, changes, publishes; undo is a list of pointers.
  Edits with the same gesture name are one step (`endGesture()` closes it). After an edit the last played hits are
  rendered again first (24, fewer when they are slow to render).
- Envelopes are offsets from the knob in the knob's own travel (`ParamDef::toNorm`: semitones, dB, octaves), times
  `Envelope::range`, which the UI shows in real units. The user's rules: turning a knob never changes or loses drawn
  points, and the drawing never moves on screen either (its middle line is the knob); only the waveform behind it changes.
- Envelope times are in the sound you hear, from the layer's start (after its delay). They are exact to the sample behind
  any effect: each block reports its latency, later blocks read their envelopes that much earlier, and the renderer runs
  through the whole latency before the hit starts, so nothing is reported to the host.
- Sample is always the first block; anything after it, in any order, the same effect any number of times. Level, pan and
  width are the Control effect; each layer also has a plain level on its strip, the sum has the `out` parameter.
  Param/choice/module ids in `Patch.cpp` and parameter ids in `PluginProcessor.cpp` are what gets saved.
  `Patch::fromTree` still reads version 1 (eight macros, numbered sources, fixed Output block, `depth`).
- UI rules agreed with the user (after looking at Phase Plant and Serum 2): no walls of small knobs. Every block has the
  same fixed size and nothing expands; 8 fit in view, longer chains get a scroll bar whose room is always kept: 2 big knobs
  (EQ 3) for what is set by ear, value boxes for what is set by number (`ModuleDef::knobs` / `fields`), knob values only
  under the mouse. A faint picture in the colour of the effect's family fills the block behind them, below the menu and never behind it, brighter while turning; compressor, transient and
  reverb draw what they really did to this sound (`Traces`, collected with the preview). Sample and Control have none.
  Blue = sound and values, violet = what is being edited, amber = modulation. Effects
  have a colour per family (`EffectMenu.*`), used in the menu that adds them and on a block's picture and on/off square.
  That menu is a panel of low tiles (name left, picture right, no descriptions: more effects will come) that opens to the lower right of the mouse and slides
  back where the screen ends (`TileMenu`, `WaveMenu` is the same for waves); right-click on a block's background opens it to insert after that block.
  Modulation amounts are progress bars (`AmountBar`). Trim brackets, fade squares and the ADSR's squares (decay/sustain alone sits in the plot) are on the strip above the waveform,
  not on it, because pitch envelopes start in that corner. The edit bar (selected control, envelope, modulation)
  sits between the waveform and the blocks, near what it edits. Drawn curves take the left part of the big display, with the
  waveform still following next to them (`UiState::drawing`),
  opened by "Draw..." in the block's menu; reuse that for any control that needs a curve. The EQ's Draw button opens its
  response there with three points to drag (frequency and gain, wheel = Q); it only moves the same knobs.
- Waveform mouse: left click/drag = points, right click removes, right-drag frames a selection that then moves as a group
  (also on drawn curves; Delete removes it), middle-drag pans, wheel zooms, Ctrl-drag = start delay, Alt-drag bends
  the line. Points stick to the knob's own value (7 px); Alt on a point moves it freely, Shift in whole units. On knobs Shift is
  finer, Ctrl goes in whole semitones or dB (also with the wheel).
- Hosts throw the editor away with its window, so what it showed (layer, control, zoom of each layer, chain scroll, chaos panel, Both/
  Original/Wet) lives in the processor (`EditorView`, saved as the state child `VIEW`). A layer has a zoom of its own only after the user
  zoomed or moved the view; otherwise, and after Fit or a new sample, the whole sound is shown.
- `HitStack_Tests --window <seconds>` opens the real editor with sound running and prints every patch change: drive it with
  xdotool (needs Xvfb and a window manager such as openbox) to test what synthetic mouse events miss. That is how dropping
  modulation tiles was found to work for Macro 1 only.
- Font: Inter (OFL, `Fonts/`), set as the default look's typeface by `InterLook`. JUCE's default on Windows is Verdana.
- Hosts need a fixed parameter list, so automation goes through the 4 macros; velocity and pitch (the
  played note) are assigned the same way: drag a tile onto a control, or right-click it.
- Files up to 12 MB are saved inside the project; bigger ones by path only. Samples are cut at 60 s, hits at 20 s.
- `HitStack_Tests`: `--bench` (CPU live vs stored), `--gui-only` / `--snapshot <dir>` (editor tests and PNGs). Measured on
  a two-core cloud VM: a patch with every block takes about 10 % of a core live, under 0.02 % stored.
- Prototyping: every push to `hitstack` runs `.github/workflows/hitstack-quick.yml` (Windows VST3 only, no LTO, compiled
  JUCE cached) and puts the result in the draft release `hitstack-dev` (visible to the owner only; never publish it).
  Run `HitStack_Tests` before pushing: the quick build has no tests. `build.yml` (all systems) only before a release.

## Targets
- Systems: Windows, macOS, Linux. DAWs: Logic Pro, Cubase, FL Studio, Ableton Live, Reaper.
- Formats: VST3 everywhere + AU on macOS (Logic). Pass `${KLAUD_PLUGIN_FORMATS}` and `${KLAUD_PLUGIN_COPY_ARGS}`
  to every `juce_add_plugin`.
- There is no local Mac/Linux: `.github/workflows/build.yml` builds all three and runs `auval` on macOS.
  Keep code portable (no Windows-only APIs).

## Releases
- One version for the whole pack: `project(klaudiuszoweVST VERSION x.y.z)` in the root `CMakeLists.txt`
  (`KLAUD_VERSION`, passed to every `juce_add_plugin`). To release: bump it and the version line at the top of
  `docs/INSTALL.md`, merge to `main`, push the tag `v<same version>` (CI fails if the tag doesn't match).
- Pushing a `v*` tag on `main` builds all three systems and publishes a GitHub Release with
  `MakiPlugins-<OS>.zip` files (plugins + INSTALL.md + LICENSE.txt), `MakiPlugins-macOS-Installer.pkg` and
  `MakiPlugins-Windows-Setup.exe`; `docs/INSTALL.md` is the release notes. Asset names carry no version so
  `releases/latest/download/<name>` links always point at the newest one (README and INSTALL.md use them).
  Publishing a release from GitHub's Releases page (which creates the tag) also works: the job then attaches
  the zips to that release and appends the install guide under the notes written there.
  Keep it up to date when plugins are added (also the plugin lists in both installers). Apps (`.exe` / `.app`) are
  picked up by the installers from the same folder as the plugins.
- Windows installer: `installer/windows/build-installer.ps1 [-PluginDir] [-Version]` (Inno Setup 6, installed with
  winget) packs the .vst3 bundles found in `C:\gen plugins` into `installer/windows/output/MakiPlugins-Setup-<v>.exe`
  (installs to Common Files\VST3, per-plugin choice, uninstaller). CI builds it from its own build.
- macOS installer: `installer/macos/build-pkg.sh <plugin dir> <version> <out.pkg>` (pkgbuild + productbuild, CI only)
  installs every plugin's VST3 + AU into `/Library/Audio/Plug-Ins` for all users (shared studio Macs), one choice
  per plugin. Unsigned: only the .pkg needs "Open Anyway" once; Installer-written files carry no quarantine flag.
  Bundles are marked non-relocatable (otherwise Installer updates a hand-copied ~/Library copy instead). CI
  installs the .pkg on the runner and runs auval on the installed AUs.
- Licence: AGPLv3 (`LICENSE`), required because JUCE is used under its open-source licence.

## GitHub
- `gh`/git use a fine-grained token scoped to this repo only. Push or open PRs only when asked.
