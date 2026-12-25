# iDEATH REPL — Command Reference

## Quick Start

```bash
make repl
```

```
ideath[1]> preset acid
ideath[1]> seq C3 C3 - E3 G3! - C4! - 140
ideath[1]> track 2
ideath[2]> preset hihat
ideath[2]> seq C4 C4 C4 C4 200
ideath[2]> track
```

## Editor Integration (TCP)

The REPL listens on `127.0.0.1:7777` for TCP connections, enabling
Cmd+Enter style workflows from any editor (like TidalCycles / SuperCollider).

```bash
# Send a single command
echo "osc saw 440" | nc localhost 7777

# Send multiple commands at once
printf "preset acid\nnote C3\n" | nc localhost 7777
```

Write commands in your editor, select them, and send with a keybinding.
See the project wiki for VSCode / Vim integration examples.

## Signal Chain

```
Source (osc | wt | multiwt | harmwt | bank | noise | fm | dxfm | mfm | unison
        | pluck | modal | harmonic | bowed | ping)
  → Filter
  → FormantFilter
  → AdsrEnvelope
  → Compressor
  → MultibandDynamics
  → BitCrusher
  → Saturation
  → Wavefolder
  → Waveshaper
  → Distortion
  → Crossover (band solo)
  → Chorus
  → Phaser
  → DelayLine
  → TapeDelay
  → CombFilter
  → AllpassFilter
  → Looper (FeedbackBuffer)
  → GranularProcessor
  → Reverb (stereo)
  → master volume
  → output (stereo)
```

Output is stereo. The chain is mono up to the TapeDelay; a stereo TapeDelay
(`tape stereo offset|pingpong`) adds a side signal that rides alongside the
mono effects after it (scaled by their dry gain) into the stereo reverb.
With the delay in mono and no reverb, left and right are identical.

Each stage can be independently enabled/disabled. LFO and Portamento act as modulators.
8 independent tracks, each with its own signal chain and sequencer.

## Commands

### Source

| Command | Description |
|---------|-------------|
| `osc <saw\|square> <freq>` | Oscillator source |
| `wt <square\|saw\|tri\|sine> <freq>` | Wavetable source (Game Boy 4-bit, chiptune) |
| `multiwt <shape\|pos> <freq>` | MultiShapeWavetable source (multi-shape, mipmap anti-aliased). Shape names: `sine`, `square`, `saw`, `tri`, `pulse`, `super`, `metal`, `spec`, `formA`, `formO`. Numeric arg = morph position 0-9 (fractional crossfades between shapes). |
| `multiwt xfade <on\|off>` | Fractional crossfade between adjacent mipmap levels, so a pitch sweep across a level boundary has no spectral step (off: the hard level switch). The REPL reads `multiwt` with `readAt` on its own double-precision phase through the sync corrector (one sample of latency), so its output is not sample-identical with REPL builds before `bank` / `tpm` / `tsync` existed even with the crossfade off; the library's `process()` is. |
| `harmwt <morph> <freq>` | HarmonicWavetable source: 128 tables, table n holding the first n harmonics at amplitude 1/h, crossfaded by morph 0-1 (0 = sine, 1 = all 128, saw-like). The tables are not chosen by pitch, so harmonics above Nyquist alias. Between two tables the upper one sounds too, so the highest harmonic at morph `m` is floor(127·m) + 2 and none folds up to about 22050 / (floor(127·m) + 2) Hz (170 Hz at morph 1; 440 Hz at morph 0.38). Below that, reading 256-sample tables with linear interpolation still leaves inharmonic residue, about −34 dB re the fundamental in all at 172 Hz and morph 1. For clean high notes use `multiwt` or `bank`. |
| `bank <harm\|drawn> [freq]` | WavetableBank source, 8 frames. `harm`: frames from harmonic amplitudes, ≈ sine → saw (alternating-sign series, so the wrap at phase 0 is continuous); `drawn`: frames from 2048 samples of a phase-distorted sine, smooth → sharp. Each call rebuilds the bank on the audio thread in bounded steps (one per block) while the old bank keeps playing, then crossfades into it over 10 ms. |
| `bankpos <pos>` | Bank frame position 0-7; fractional values crossfade adjacent frames. |
| `tpm <index> [ratio]` | Phase modulation of the table sources (`multiwt`, `bank`): a sine at `ratio` × the note frequency (default 1, 0.01-16), peak phase deviation `index` radians (0-25, 0 = off). Above index 1 at ratio 1 the read runs backwards through zero; the mipmap follows the instantaneous increment either way. |
| `tsync <ratio\|off>` | Hard sync of the table sources (`off` or `0` turns it off): the table runs at `ratio` (1-16) × the note frequency and restarts at every cycle of a master at the note frequency. Each restart is band-limited with a PolyBLEP step and a PolyBLAMP slope correction (one sample of latency). |
| `noise` | White noise source |
| `fm <algo> [r1:l1] [r2:l2] [r3:l3] [r4:l4]` | FMSynth source (YM2612 chiptune, 4 op × 8 algo) |
| `fmfb <op 0-3> <amount>` | Set FMSynth operator feedback |
| `dxfm <algo 1-32> [r1:l1 ... r6:l6]` | DXFMSynth source (DX7-style, 6 op × 32 algo). Left-to-right slots map to OP1..OP6. |
| `dxfb <amount>` | dxfm feedback amount (applies to the algorithm's feedback operator) |
| `mfm [freq] [r1 ... r6]` | Matrix source (MatrixSynth6): 6 operators whose routing is a modulation matrix — any wiring, loops included. Operators are numbered 1-6; op 1 is the only carrier until `mfout` changes it. Every operator is a sine until `mfkind` / `mfshape` change it; while all are, it plays exactly what MatrixFM6 plays. Matrix entries, outputs and levels glide over 10 ms (`mfglide` sets the time), so the patch can be rewired while it plays. Pitch follows `porta`, `lfo … pitch`, `fg … pitch` and `penv` every sample (e.g. a kick's pitch drop). |
| `mfmod <src> <dst> <amount>` | Edge amount 0-1, mapped by the kind of `dst`: tone — phase deviation, 1 = 4π rad (the FM index × 1/4π: index 5 ≈ 0.4); noise — linear deviation of the centre, 1 = ±100 %; ring — modulation depth (0 plain wave, 1 full ring modulation); fold / filter — input gain (1 = unity). `src = dst` is self-feedback, on tone / ring / fold only (saw-like up to ≈ 0.24, mostly noise from ≈ 0.32). Modulation from a higher-numbered op arrives one sample late, which is what makes loops computable. An amount above 1 (an index in radians from an older script) is clamped to 1 with a note. `mfmod clear` zeroes the matrix. |
| `mfkind <op\|all> <tone\|noise\|ring\|fold\|filter>` | What an operator is. `tone` a wave whose inputs modulate its phase; `noise` a band of noise around ratio × base whose inputs move the centre; `ring` the wave times its inputs; `fold` the wave plus its inputs through a wavefolder; `filter` its inputs through a resonant filter at ratio × base (silent with nothing routed). A change while a note sounds lands on the next note. |
| `mfshape <op\|all> <0-1>` | Wave of tone / ring / fold: 0 sine, 0.33 triangle, 0.67 saw, 1 square, crossfading in between; band-limited (glides over the `mfglide` time, 10 ms by default) |
| `mfnoise <op> <width>` | Noise band width as a fraction of its centre, 0.01-4 (2 and up is close to white) |
| `mffold <op> <gain> [bias]` | Fold gain 1-16 (more folds), bias -1..1 (adds even harmonics) |
| `mffilt <op> <low\|band\|high> [res]` | Filter response and resonance 0-1 (Q 0.5-20). Cutoff is the operator's ratio × base frequency (`mfop`), so it tracks the note; `mfpenv` sweeps it |
| `mfloop <op\|all> <on\|off>` | Loop the operator's envelope attack → decay while the note is held: an LFO between sustain and 1 with period ≈ attack·(1 − sustain) + decay; release as usual at note off |
| `mfpenv <op\|all> <ratio> [fall_s]` | Per-operator pitch envelope: each note starts at ratio × the operator's frequency (1/16-16, decimal or a fraction such as `1/4`; 1 = off) and falls back, 60 dB in `fall_s` (default 0.05 s) |
| `mfout <o1> [o2 ... o6]` | How much of each operator is heard, 0-1 (0 = modulator only). Several carriers are normalised by `max(1, Σ outputs)`. |
| `mfop <op> <ratio> [cents] [level]` | Operator frequency ratio (0.5-32), fine detune (±100 cents), level 0-1 (scales it as carrier and as modulator) |
| `mfenv <op\|all> <A> <D> <S> <R>` | Operator ADSR in seconds (each ≤ 30), sustain 0-1. Modulator envelopes shape the index over the note (decaying brightness on drums). |
| `mfvel <op\|all> <sens>` | Operator velocity sensitivity 0-1 (sequencer accents); taken at the next note |
| `mfglide <seconds>` | Glide time of live changes on a sounding note, 0-30 s (default 0.01): matrix entries, outputs, levels, shapes, fold gain / bias, filter resonance and mode — and ratios / detunes with `mfglide ratio on`. Move a held note to another patch over seconds by setting a long glide and then the new values (`mfglide 2`, `mfop 2 3.5`, `mfmod 2 1 0.6`, `mfshape 1 0.67`). Each glide keeps the end it started with; a new value mid-glide glides on from where it is. A new note starts on the values (no glide). |
| `mfglide ratio <on\|off>` | Ratio and detune changes (`mfop`) glide over the glide time at a constant rate in octaves (ratio 1 → 4 passes 2 half-way). Default off: they jump. |
| `mfglide freq <seconds>` | Base frequency glide in octaves, 0-30 s (default 0 = at once). The REPL sets the frequency every sample (`porta`, `lfo … pitch`, `penv`), so a non-zero time smooths those too: leave it at 0 when they should act at their own speed. |
| `mfreset <on\|off>` | Reset every operator phase on each note start (default on: identical attack on every hit) |
| `mfos <on\|off>` | 2× oversampling: operators at 2·sr through the halfband decimator — 9-34 dB less alias for high-index / high-ratio patches, 11-sample delay, twice the CPU. Taken when the voice is silent. |
| `unison <saw\|square> <freq> [voices] [detune_cents]` | Unison oscillator (default 5 voices, 15 cents) |
| `pluck [freq] [decay_sec] [damping] [exciter] [tone]` | Karplus-Strong plucked string (defaults: 220 Hz, 1 s, 0.3, 1.0, 0.5). Re-plucks on every `note` / sequencer step. `tone` is the brightness of the pluck itself, taken per pluck: 0 soft finger (burst low-passed, corner ≈ 318 Hz), 0.5 the raw noise burst, 1 hard pick (shelf from ≈ 2 kHz, +3.5 dB there rising to +5.4 dB at Nyquist; low partials ≈ 5 dB lower at full exciter). Decay length is the same for every tone. |
| `modal <fund> [partials] [decay] [inharm]` | Bell / chime engine. `partials` 1-16, `decay` seconds (uniform across partials), `inharm` 0-1 stretches upper partials. Struck on every note-on / sequencer step. e.g. `modal 220 12 1.5 0.4` then `note C3`. |
| `partialgain <idx> <value>` | Modal per-partial output gain (Rings-style Position knob). `idx` 0-15 targets a single partial; `value` 0-4 (default 1.0). `value=0` mutes that partial audibly but preserves its BP state so it can be reintroduced without a fresh strike. Shape which modes ring loudest without changing pitch or decay. e.g. `modal 220 8 0.7 0.2`, then `partialgain 0 0` `partialgain 3 2` to emphasise the 4th partial. |
| `harmonic <fund> [low] [mid] [high] [shape] [partials]` | Plaits-style additive engine (sum of up to 32 sines). Band levels are 0-1 (`low` = partials 1-3, `mid` = 4-7, `high` = 8-32); `shape` 0-1 linearly tapers amplitude within each band; `partials` 1-32 caps the active count (CPU knob). Defaults: `1 0.5 0.25 0` (balanced spectrum, flat) at 32 partials. e.g. `harmonic 110 1 0.5 0.25 0.3` then `note C2`. |
| `bowed <fund> [pressure] [position] [damping]` | Bowed-string physical model (continuous-excitation sibling of `pluck`): two-segment waveguide split at the bow, Helmholtz motion. `pressure` 0-1 is bow force relative to bow speed — the command prints the minimum pressure that speaks for the current settings (Schelleng); below it the bow just slides. `position` 0.02-0.45 is the bow distance from the bridge as a fraction of the string (small = bright, needs more pressure; bowing at 1/n of the string drops harmonic n). `damping` 0-1 sets the ring-out after release from 10 s to 1 s and darkens the bridge. Bow engages on `note` and releases on `release` (or sequencer gate). e.g. `bowed 110 0.6 0.1 0.2` then `note C2`. |
| `ping <fund> [tone] [damping] [brightness]` | West Coast Low-Pass Gate (Buchla 292-style) + saw/square morph carrier. `tone` 0-1 morphs square↔saw; `damping` 0-1 maps the LPG fall time exponentially from 80 ms (snappy) to 600 ms (sustained); `brightness` 0-1 maps the peak cutoff exponentially from 50 Hz (always dark) to 6 kHz (fully open). Re-pings on every `note` / sequencer step. e.g. `ping 220 1 0.2 0.8` then `note A3`. |

FM operator format is `ratio:level` (e.g., `fm 0 1:1 2:0.5 3:0.3 4:0.2`).
`fm` and `dxfm` have no operator envelopes of their own. Without `env` a note is gated:
5 ms attack, full level, 0.2 s release (a sequencer step fades over 5 ms instead). With
`env` it follows that envelope alone. A changed `fm` patch is taken at the next note or
step, a `dxfm` one at once.
Algorithms 0-7 define how the 4 operators modulate each other (YM2612-style).

Matrix FM kick, e.g.: `mfm 55 1 2`, `mfmod 2 1 0.4`, `mfenv 1 0 0.4 0 0.2`,
`mfenv 2 0 0.05 0 0.05`, `penv 24 0.04`, `note C2` — operator 2 (ratio 2)
modulates the carrier with a fast-decaying index while the pitch drops two
octaves.  Metallic hat: `mfm 300 1 3.5 1.41`, `mfmod 2 1 0.64`, `mfmod 3 2 0.32`,
`mfmod 3 3 0.16`, `mfenv all 0 0.08 0 0.05`, `mfos on`.  Two three-operator
stacks side by side: `mfm 220 1 2 3 1 3.5 2`, `mfmod 2 1 0.16`, `mfmod 3 2 0.12`,
`mfmod 5 4 0.16`, `mfmod 6 5 0.12`, `mfout 1 0 0 1`, `note A3` — operators 3 → 2
→ 1 and 6 → 5 → 4, carriers 1 and 4.  A patch that leaves operators 5 and 6
unrouted sounds exactly as it did with four operators, but they still cost
their sines while their envelopes run; `mfop 5 1 0 0` and `mfop 6 1 0 0`
(level 0) skip them.

One of each kind, by ear:
- Shapes: `mfm 110`, `mfshape 1 0.67`, `note A2` (saw); sweep `mfshape 1 0` …
  `mfshape 1 1` while it holds.
- Noise: `mfm 220`, `mfkind 1 noise`, `mfnoise 1 0.1`, `mfop 1 8`, `note A3` —
  a whistle-like band around 8 × the note; `mfnoise 1 2` opens it to a hiss.
- Ring: `mfm 220 1 1.5`, `mfkind 1 ring`, `mfmod 2 1 1`, `note A3` — sum and
  difference tones, no fundamental; `mfmod 2 1 0.3` brings the plain wave
  back underneath.
- Fold: `mfm 110 1 1`, `mfkind 1 fold`, `mffold 1 6 0.2`, `mfmod 2 1 0.5`,
  `mfenv 2 0 0.3 0 0.2`, `note A2` — the input's decay sweeps the folds.
- Filter: `mfm 110 4 8`, `mfkind 2 noise`, `mfnoise 2 4`, `mfkind 1 filter`,
  `mffilt 1 band 0.9`, `mfmod 2 1 1`, `note A2` — noise through a resonant
  band-pass at 4 × the note (pitched noise); `mfpenv 1 4 0.2` sweeps it down.
- Loop: `mfm 220 1 3`, `mfmod 2 1 0.2`, `mfenv 2 0.05 0.2 0 0.2`, `mfloop 2 on`,
  `note A3` — the modulator's envelope cycles, a timbre LFO.
- Per-operator pitch drop: `mfm 55 1 7`, `mfmod 2 1 0.3`, `mfpenv 2 4 0.03`,
  `mfenv all 0 0.3 0 0.2`, `note C2` — only the modulator falls.

### Effects

| Command | Description |
|---------|-------------|
| `filter <lp\|hp\|bp> <freq> <Q>` | Biquad filter |
| `formant <morph> [shift_st] [res] [mix]` | Formant filter: three band-passes at a vowel's formants. `morph` 0–10 = A, E, I, O, U, ʊ (book), ʌ (but), æ (bat), ɛ (bet), ɪ (bit), ɝ (bird); fractions interpolate between neighbours. `shift` −12…+12 semitones multiplies every formant by 2^(s/12), whatever the note (+5 ≈ an adult-to-child vocal tract). `res` 0–1 (default 0.5), `mix` 0–1 (default 1). Out-of-range values are clamped and the echo shows what is in effect. `formant shift <st>` changes the shift alone; `formant off` to disable. Sweep by sending steps over TCP: `for m in 0 0.5 1 1.5 2 2.5 3 3.5 4 4.5 5 5.5 6 6.5 7 7.5 8 8.5 9 9.5 10; do echo "formant $m" \| nc localhost 7777; sleep 0.15; done` (one connection a step: the lines of a connection run when it closes) |
| `crush <bits> <downsample_rate>` | BitCrusher |
| `sat <drive> [off\|adaa\|2x]` | Saturation (tanh drive). Third word picks anti-aliasing: `off` (default, plain tanh), `adaa` (first-order ADAA, ≈ 8–12 dB less alias, half-sample delay, −11.7 dB at 20 kHz), `2x` (ADAA at 2× between halfband filters, ≈ 15–22 dB less alias, −2.2 dB at 20 kHz, 22.75-sample delay). The mode word may come in any position after the drive and stays set until changed |
| `fold <drive> [mix] [off\|adaa\|2x]` | Wavefolder (sine-based, `fold off` to disable). An `off`/`adaa`/`2x` word anywhere after the drive picks anti-aliasing as for `sat` (`fold 3 2x` keeps the mix); dry and wet stay time-aligned at every mix |
| `shape <hard\|asym> [drive] [bias] [deadzone] [off\|adaa\|2x]` | Waveshaper (`shape off` to disable). `hard` = clamp(drive·x) between the two ceilings; `asym` = soft clip into them. `bias` (−1..1) lowers one ceiling by up to 12 dB (0 = symmetric, odd harmonics only); a 5 Hz DC blocker runs on `asym` and on a hard clip once biased. `deadzone` (0–1, in units of drive·x, where the unbiased knee is 1): smaller signals drop out. Drive 1–64. Words after the mode: numbers in order drive, bias, dead zone; an `off`/`adaa`/`2x` word anywhere picks anti-aliasing as for `sat` (default `adaa`) |
| `dist <od\|fuzz>` | Distortion with a voiced preset (`dist off` to disable). `od`: soft clip, drive 18 dB, bias 0.25, tight 12 dB at 200 Hz, tone 5 kHz, bloom 0.5, sag 3 dB, `adaa`. `fuzz`: hard clip, drive 30 dB, bias 0.5, starve 0.2, tone 6 kHz, bloom 0.3, `2x`. Level-compensated at bias 0: a −18 dBFS sine comes out 0 to +2.1 dB above −18 dBFS at any drive (bias and starve change that) |
| `dist drive <0-36>` / `dist bias <-1..1>` | Drive (dB) and per-side ceilings as for `shape` |
| `dist tight <Hz> <0-24 dB>` | Emphasis pair around the clipper: lows below the corner (20–1000 Hz) reach the knee later by the amount; flat while nothing clips |
| `dist tone <Hz>` | First-order low-pass after the clipper, 1 kHz to 0.45·sr (the top = open) |
| `dist bloom <0-1> [recovery_s]` | The operating point drops while the signal drives past the positive ceiling (1 ms), recovering over 0.01–1 s (default 0.1): loud notes go lopsided, then clean up |
| `dist sag <0-12 dB>` | Supply sag: a fully clipped output lowers the drive by this much (10 ms in, 100 ms out) |
| `dist starve <0-1>` | Fuzz only: dead zone, the decay sputters out |
| `dist level <dB>` / `dist mix <0-1>` / `dist aa <off\|adaa\|2x>` | Output level (±24 dB), dry/wet (dry time-aligned at every anti-aliasing mode), anti-aliasing |
| `xover <low\|mid\|high\|sum> [lowHz] [highHz]` | Linkwitz–Riley 4th-order crossover: hear one band (`sum` = all bands, an allpass: flat). Splits default 200 / 2000 Hz. `xover bands <2\|3>` (2 bands: `low`/`high` only; also turns the crossover on, soloing whatever was soloed last — `sum` at first), `xover off`. The echo shows the splits in effect (at least 20 Hz, upper raised to the lower) |
| `delay <time_sec> <feedback>` | Delay line |
| `tape <time_sec> <feedback> [wowDepth] [wowRate] [flutterDepth] [flutterRate] [lp] [hp] [drive]` | Tape delay |
| `tape stereo <mono\|offset\|pingpong> [offset_sec]` | Stereo repeats. `offset`: right side read later (0–0.05 s, default 0.012). `pingpong`: echoes alternate L, R, L. Wow/flutter run in quadrature on the right |
| `tape diffusion <0-1>` | Smear each repeat (four in-loop allpasses); echo time unchanged |
| `tape sat <on\|off>` | `off` = clean digital repeats (transparent below 0.8, soft ceiling at 1). For a DIGITAL-style delay: `tape 0.3 0.5 0 0.3 0 4 20000 20 1` then `tape sat off` |
| `comb <time_sec> <feedback> [damp] [mix]` | Comb filter / resonator |
| `allpass <time_sec> <g>` | Schroeder allpass diffusor (flat magnitude). `g` clamped to ±0.99. Typical diffusion coefficient 0.5–0.7. `allpass off` to disable. |
| `chorus <rate_hz> <depth_ms> [voices] [spread] [feedback] [mix]` | Multi-voice bucket-brigade chorus. `voices` 1–8 (default 3), `spread` 0–1 (voice-to-voice LFO phase offset, drives stereo decorrelation), `feedback` ±0.9 (negative = flanger flavour with short depth), `mix` 0–1. Base delay fixed at ~12 ms (ambient chorus territory). `chorus off` to disable. |
| `phaser <rate_hz> <depth> [stages] [center_hz] [feedback] [mix]` | Serial first-order allpass phaser. `stages` 2–8 (even preferred, default 4), `depth` 0–1 (± octaves around centre; 1 = ±2 oct), `center_hz` 50–8000 (default 800), `feedback` ±0.95 (tanh-limited on the feedback tap for op-amp-style saturation), `mix` 0–1. Notches at ~0.414·centre and ~2.414·centre for a 4-stage cascade. `phaser off` to disable. |
| `granular <rate_hz> <size_sec> [pitchSpread_st] [scatter] [mix] [pitchOffset_st]` | Granular cloud (2 s ring buffer). `pitchOffset` shifts the random spread window's centre (bipolar transposition, 0 = unity, clamped ±24 st) |
| `granular freeze [on\|off]` | Freeze granular ring buffer (no on/off arg toggles). `granular off` and `stop` end it, and granular never starts frozen |
| `granular sos <0-1>` | Sound-on-sound: each write is `input·(1−amount) + existing·amount`. 0 overwrites (default), 1 keeps the buffer and holds the write head, same as freeze |
| `granular reverse [on\|off]` | New grains read backwards; sounding grains keep their direction (no on/off arg toggles). Grain length does not change |
| `granular seed <n>` | Grain RNG seed, decimal or `0x` hex (default `0x9E3779B9`). A new value applies at once; the same value does nothing |
| `granular keepphase [on\|off]` | Rate changes keep the spawn phase (`setGrainRateKeepingPhase`): the part of the current grain period still to go is kept, so a rate rise is heard at once instead of after the old period. Off (default) uses `setGrainRate`, which finishes the old period first (no on/off arg toggles) |
| `loop <rec\|stop\|play\|dub\|off>` | Looper (record/overdub/play, up to 30s) |
| `loop feedback <0-1>` | Looper overdub feedback |
| `loop mix <0-1>` | Looper dry/wet mix |
| `comp <thresh_dB> <ratio> [attack] [release] [makeup_dB]` | Compressor |
| `comp off` | Disable compressor |
| `mbd <on\|off>` | Multiband dynamics: 3-band LR4 split, per band an RMS detector and attack/release on the gain, downward compression above an upper threshold and upward compression below a lower one. Any `mbd` setting turns it on |
| `mbd depth <0-1>` | Wet/dry. Dry is the crossover's band sum (same phase as the bands, so any depth mixes without the two notches the raw input would leave next to the splits); depth 0 is that sum exactly |
| `mbd time <0.1-10>` | Multiplies every band's RMS window (10 ms), attack and release (scaled attack / release stay ≥ 0.1 ms / 1 ms) |
| `mbd xover <lowHz> <highHz>` | Split frequencies (default 200 / 2000) |
| `mbd <low\|mid\|high\|all> down <thresh_dB> [ratio]` | Downward compression above the threshold (default −12 dBFS, 4:1). Thresholds −120…0 dBFS, ratios ≥ 1 |
| `mbd <low\|mid\|high\|all> up <thresh_dB> [ratio] [cap_dB] [floor_dB]` | Upward compression below the threshold (default −40 dBFS, 4:1), boost at most `cap` (default 21.4 dB) and withdrawn 1 dB per dB toward the floor (default −90 dBFS); nothing at or under the floor is boosted. A lower threshold above the upper one acts as the upper one, a floor above the lower threshold as the lower threshold; cap 0–60 dB, floor −150…0 dBFS. The echo shows the values in effect |
| `mbd <low\|mid\|high\|all> ar <attack_s> <release_s>` | Gain ballistics: attack while the gain falls (more cut / less boost), release while it rises (default 0.01 / 0.1) |
| `mbd <low\|mid\|high\|all> gain <dB>` | Band output gain (processed part), ±40 dB |
| `reverb <room\|hall\|shimmer\|spring> [size] [damp] [mix]` | Reverb effect |
| `reverb hall <size> <damp> <mix> <predelay> <moddepth> [modrate]` | Hall with extra params. Size → T60 = 0.5 s · 60^size |
| `reverb spring <size> <damp> <mix> <predelay> <moddepth> [modrate]` | Spring with extra params (same size → T60 map as hall; above size ≈ 0.6 the tail is a dense wash) |
| `reverb shimmer <size> <damp> <mix> <shimmer_amount>` | Shimmer with extra params (same size → T60 map as hall) |
| `reverb predelay <sec>` | Hall / shimmer / spring pre-delay (0–0.12 s) |
| `reverb mod <depth> [rate]` | Hall / shimmer / spring modulation: depth 0–1 (0–1 ms), rate 0.05–5 Hz. Depth also detunes the shimmer voices (up to ±8 cents) |
| `reverb voice <1\|2> <semitones> [level]` | Shimmer voice interval (−24…+24, fractional OK) and level (0–1). Defaults: voice 1 = +12 @ 1, voice 2 = +19 @ 0 |
| `reverb mode <feedback\|input>` | Shimmer: `feedback` shifts inside the tank (climbs each pass); `input` shifts once before the tank (no stacking) |
| `reverb freeze` | Toggle reverb freeze. `reverb off`, another type and `stop` end it |
| `reverb off` | Disable reverb |

Any effect can be disabled with `<command> off` (e.g., `filter off`).

### Modulation

| Command | Description |
|---------|-------------|
| `lfo <sine\|tri\|square\|saw\|sh> <rate> <pitch\|filter\|vol> <depth>` | LFO modulation |
| `fg <rise> <fall> <curve> <oneshot\|cycle> <pitch\|filter\|vol> <depth>` | West Coast function generator (0-Coast Contour, MATHS) |
| `fg off` | Disable function generator |
| `penv <semitones> <decay_sec>` | Pitch envelope sweep (e.g., `penv 36 0.04` for kicks) |
| `penv off` | Disable pitch envelope |
| `porta <time_sec>` | Portamento glide time |
| `env <attack> <decay> <sustain> <release>` | ADSR envelope |

LFO depth units: cents for pitch/filter targets, percentage for volume.
Function generator: `rise`/`fall` in seconds, `curve` in [-1, +1] (negative = log-ish
pluck, positive = exponential swell), `oneshot` re-fires on every note-on, `cycle`
free-runs as a shaped LFO. Depth: cents for pitch/filter, percent for volume.
Output is unipolar [0, 1] so pitch/filter targets always sweep upward from base
by `depth` cents at peak.
Pitch envelope sweeps frequency up by N semitones at note-on, then decays back to base pitch.
Essential for kick drums (e.g., `penv 36 0.04` = 3 octaves, 40ms decay).

### Presets

| Command | Description |
|---------|-------------|
| `preset <name>` | Load voice preset |
| `preset list` | Show available presets |

Available presets: `acid`, `chiptune`, `pad`, `kick`, `perc`, `bass`, `lead`, `hihat`, `ambient`, `lofi`,
`shimmer-octave`, `shimmer-fifth`, `shimmer-span`.

Shimmer audition presets (slow triangle pad into the shimmer reverb, size 0.75):

| Preset | Voices | Mode | Amount |
|--------|--------|------|--------|
| `shimmer-octave` | +12 | feedback | 0.7 |
| `shimmer-fifth` | +12 and +19 (level 0.7) | feedback | 0.6 |
| `shimmer-span` | +12 and −12 (level 0.8) — three octaves | input | 0.8 |

e.g. `preset shimmer-fifth` then `note C3`, `release`; `reverb freeze` to hold.

`kick` uses pitch envelope (sine + 2-octave sweep + saturation).

Presets set source, envelope, filter, and effects. Current volume is preserved.

### Sequencer

| Command | Description |
|---------|-------------|
| `seq <notes...> [bpm]` | Start step sequencer |
| `seq bpm <bpm>` | Change tempo while running (20–999) |
| `seq gate <percent>` | Gate length (1-100, default 80) |
| `seq reverse` | Reverse pattern |
| `seq shuffle` | Randomize step order |
| `seq rotate [n]` | Rotate pattern by n steps (default 1) |
| `seq stop` | Stop sequencer |

Notes can be note names (`C4`, `C#4`, `Bb3`) or frequencies (`440`).
Use `-` or `.` for rests. Append `!` for accent (e.g., `C4!`).
BPM is the last argument if it's a number > 20.

### Tracks

| Command | Description |
|---------|-------------|
| `track <n>` | Switch active track (1-8) |
| `track <n> mute` | Toggle track mute |
| `track <n> solo` | Toggle track solo |
| `track <n> vol <0.0-1.0>` | Set track volume |
| `track` | Show track status |

Each track has its own signal chain, presets, and sequencer.
All commands apply to the active track. Solo overrides mute.

### Limiter

| Command | Description |
|---------|-------------|
| `limiter` | Show limiter status and gain reduction |
| `limiter <dB>` | Set limiter threshold (e.g., `limiter -6`) |
| `limiter on` | Enable limiter |
| `limiter off` | Disable limiter (hard clamp fallback) |

Brickwall peak limiter on the master output (default: ON, 0 dB threshold, 5ms lookahead).

### Playback

| Command | Description |
|---------|-------------|
| `note <C4\|C#4\|Bb3\|freq>` | Trigger note (sets frequency + noteOn) |
| `release` | Release current note (noteOff) |
| `vol <0.0-1.0>` | Master volume (per-track) |
| `stop` | Stop the source and the sequencer with a 5 ms fade; reverbs, echoes and the other effects behind the source ring out, whatever is played next (`reverb off`, `delay off` … cut them). Ends a reverb or granular freeze, `granular sos 1` included, and lets a self-sustaining `tape` (feedback × drive of 1 or more) die away. The looper stops too and keeps its recording (`loop play`). Commands sent behind it wait for the fade |

### Scope

| Command | Description |
|---------|-------------|
| `scope` | Show oscilloscope snapshot (one-shot, Braille rendering) |
| `scope on` | Auto-refresh scope every 500ms (ANSI overwrite) |
| `scope off` | Stop auto-refresh scope |

Renders the master output waveform using Unicode Braille characters (2x4 dots per char).
`scope on` continuously updates in-place using ANSI cursor movement — useful for
monitoring sequencer output or tweaking parameters in real time.

### Spectrum

| Command | Description |
|---------|-------------|
| `spectrum` | Show FFT spectrum snapshot (one-shot, Braille rendering, log freq scale) |
| `spectrum on` | Auto-refresh spectrum every 500ms |
| `spectrum off` | Stop auto-refresh spectrum |

Renders the master output frequency spectrum using Unicode Braille characters.
Log frequency scale (20 Hz – Nyquist), dB magnitude (auto-scaled, 90 dB range).
Reference lines at 100 Hz, 1 kHz, 10 kHz. Can run simultaneously with `scope on`.

### System

| Command | Description |
|---------|-------------|
| `help` | Show available commands |
| `quit` / `exit` | Exit the REPL |

## Examples

```bash
# Acid bass line
ideath[1]> preset acid
ideath[1]> seq C3 C3 - Eb3 C3 F3! - C3 140

# Drum pattern on track 2
ideath[1]> track 2
ideath[2]> preset kick
ideath[2]> seq C2 - - - C2 - - - 140

# Hi-hat on track 3
ideath[2]> track 3
ideath[3]> preset hihat
ideath[3]> seq C4 C4 C4 C4 C4 C4 C4 C4 280

# Check all tracks
ideath[3]> track

# Mute the drums
ideath[3]> track 2 mute

# Reverse the bass pattern
ideath[3]> track 1
ideath[1]> seq reverse

# Chiptune square wave with bitcrusher
ideath[1]> wt square 440
ideath[1]> crush 4 8000
ideath[1]> vol 0.3

# Filtered saw with vibrato
ideath[1]> osc saw 440
ideath[1]> filter lp 2000 0.7
ideath[1]> lfo sine 5 pitch 50

# Bass with envelope and portamento
ideath[1]> osc square 110
ideath[1]> env 0.01 0.2 0.6 0.5
ideath[1]> porta 0.1
ideath[1]> note C2
ideath[1]> note E2
ideath[1]> release

# Arpeggio with accents
ideath[1]> wt sine 440
ideath[1]> env 0.01 0.1 0.0 0.05
ideath[1]> seq C4 E4! G4 C5! 180

# Short gate staccato
ideath[1]> preset chiptune
ideath[1]> seq C4 E4 G4 C5 160
ideath[1]> seq gate 30

# Visualize current waveform
ideath[1]> osc saw 440
ideath[1]> scope

# Plucked string melody (Karplus-Strong)
ideath[1]> pluck 220 1.5 0.25 1.0
ideath[1]> seq C3 E3 G3 B3 C4 B3 G3 E3 110

# Granular cloud over a held pad
ideath[1]> preset pad
ideath[1]> note C3
ideath[1]> granular 40 0.08 5 0.5 0.7    # 40 grains/sec, 80 ms, ±5 st, mid scatter, 70% wet
ideath[1]> granular 40 0.08 3 0.5 0.7 12 # same, centred an octave up (bipolar transposition)
ideath[1]> granular freeze on            # capture current buffer, keep scrubbing
ideath[1]> granular freeze off
ideath[1]> granular reverse on           # grains read backwards
ideath[1]> granular sos 0.8              # overdub onto the buffer instead of replacing it
```

## Note Names

Standard notation: letter + optional `#`/`b` + octave (0-9).

| Note | Frequency |
|------|-----------|
| C4 | 261.63 Hz |
| A4 | 440.00 Hz |
| C#4 | 277.18 Hz |
| Bb3 | 233.08 Hz |

Alternatively, pass a frequency directly: `note 440`.
