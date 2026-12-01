# mu-Tilate: engine, detection and tempo

Status: design only, nothing built (seeded 2026-10-30 from the first wireframe). Product overview: [design.md](design.md); panels: [design-ui.md](design-ui.md). Shared pieces named here are built in `mu-core` (see design.md, "Shared pieces").

### Transient detection ★

**Research summary (to be re-checked at design time).**
- *Detection function:* spectral flux (Bello et al. 2005, "A Tutorial on Onset Detection in Music Signals"; Dixon 2006, "Onset Detection Revisited") is the standard general-purpose choice. **SuperFlux** (Böck and Widmer 2013) adds a max-filter over the frequency axis and a lag, which suppresses false onsets from vibrato and tonal material. An optional cheap **energy-envelope** mode suits pure drum loops.
- *Adaptive threshold:* a moving median or mean of the detection function plus an offset, so quiet and loud passages are judged relatively.
- *Peak picking:* local maxima above the threshold, with a minimum gap between picks.
- *Slice start:* placed slightly before the peak (pre-roll) and snapped to the nearest zero crossing, so the attack is kept and the cut does not click.

**Controls** (all shared knobs / segment controls):
- *Method:* Transients (spectral flux), Soft-tonal (SuperFlux), Even divisions of N (no analysis); manual editing is always available on top.
- *Sensitivity:* the threshold offset.
- *Min gap:* no slices closer than this.
- *Low-cut / High-cut:* the frequency band the detector looks at (for example ignore sub bass, or listen to hats only).
- *Pre-roll:* how far before the peak each slice starts.

**Behaviour.**
- Detection runs on a **worker thread** (never on the audio thread) when the loop loads or a control changes.
- The **detection curve is cached**: moving Sensitivity (and Min gap) only re-picks peaks from the cached curve, so markers update live while the knob moves. Changing Method, band or loop re-computes the curve.
- Manually moved or added markers are pinned and stay put on re-detect; auto markers are replaced.
- **Implementation plan:** write the detector in-house on `juce::dsp::FFT` (about 200 lines), no new dependency.

### Tempo matching and time-stretch
- **Modes (per layer):** Off, Re-pitch (varispeed, cheap, pitch moves with tempo), Stretch (pitch preserved).
- **Library for Stretch: Signalsmith Stretch (MIT, header-only), decided (Andy, 2026-10-30).** Rubber Band (GPL / commercial) and SoundTouch (LGPL, weaker on drums) are rejected. The only licence obligation is to include Signalsmith Stretch's copyright and MIT notice. The family already ships third-party notices in `THIRD_PARTY_NOTICES.txt` (copied into every release package and installer) and credits them in the About overlay; the Signalsmith reverb headers live in `ThirdParty/signalsmith-basics/`. Add Signalsmith Stretch to `THIRD_PARTY_NOTICES.txt` and the About credits, and keep its headers beside the others in `ThirdParty/`. Andy's own licence is unaffected. The stretch engine is product-independent and lives in `mu-core`.
- **Scaling:** whatever the mode, slice start / end positions are multiplied by the tempo ratio so slices remain on the grid. For Stretch each slice is stretched as its own short segment, never the whole loop in one go, and inside the segment the stretch is transient-weighted (next item).
- **Transient-protected stretch (DECIDED, Andy, 2026-10-31, after the stretch prototype).** The stretch is not applied to a slice's attack. Each slice starts with a **dry head** (the source itself at rate 1.0, so the transient stays sharp) for the *Transient hold* period (a few ms to a few tens of ms), then a short cross-fade into a **constant-rate stretch** for the rest of the slice. There is no Curve control, no curve preview and no varying-rate drive: the prototype showed the varying rate gives no better start than a uniform stretch ([stretch-prototype-results.md](stretch-prototype-results.md)). The earlier warp-map design, kept here only so the history reads, was: hold at rate 1.0, a ramp shaped by a Curve control, then a plateau.
  1. **Hold:** local rate 1.0 for the *Transient hold* period (a few ms to a few tens of ms).
  2. **Ramp:** a smooth transition whose shape is the *Curve* control (linear to eased, for example an ease-in-out) from rate 1.0 to the plateau rate.
  3. **Plateau:** a constant rate for the rest of the slice.
  The plateau rate is **solved** so the slice's total output length equals the tempo-matched length (output length = input length x tempo ratio): the hold and ramp consume known output time and input span, and the plateau takes the remainder. Edge cases: a slice shorter than the hold plays at rate 1.0 for the hold's worth and the remaining difference is absorbed by the plateau or, if there is no room, by a plain uniform rate; ratio 1.0 is a pass-through (all rates 1.0); **compression** (ratio below 1) works the same way, the plateau rate then being above 1.0; if the solve has no positive plateau (extreme compression of a short slice) the hold is shortened until it does.
- **Controls (per layer, shown under Stretch, in the Source area beside Tempo):** *Transient hold* (ms) and *Strength* (0 = uniform stretch, 1 = full transient protection; it scales the dry head down to 0 so the user can fade the effect out; judged useful because slices with soft starts, such as pads and vocals, want it low). Both are shared `KnobWithLabel` controls and APVTS-backed layer parameters; Tempo mode, Hold and Strength are `ModTarget` candidates. (The Curve control and curve preview were dropped, 2026-10-31.)
- **How the stretcher is driven (unproven, prototype required).** Signalsmith Stretch's process call takes an input sample count and an output sample count per call, so a varying local rate should be reachable by feeding it a varying input count per output block, following the warp map (about rate 1.0 in the hold, then the ramp, then the plateau). This is **not proven**: it must be confirmed in a prototype that the stretcher's internal analysis follows such a rate change without artefacts (smeared attacks, phase flutter at the hold-to-ramp join), and what block size works. If it does not, fall back to a uniform plateau stretch of the tail with the first few ms played unstretched and cross-faded in. The `dsp-steward` must review it before adoption. **Prototype result (2026-10-31): the varying-rate drive gives no better start than a uniform stretch, so it is not to be built; the fallback (dry head, cross-fade into a constant-rate stretch) is the design. Numbers, costs and open points: [stretch-prototype-results.md](stretch-prototype-results.md).**
- **Real time:** Stretch runs per voice on the audio thread only with preallocated state (no allocation in `processBlock`); the per-slice stretch rate is a single division done on the audio thread at slice start (the tempo ratio is latched then; see the rulings in [design.md](design.md#rulings-architecture-steward-2026-10-30)). Never call `outputSeek` inline at a note-on for aligned voices (prime it later or stagger; see the prototype results). How this is met (2026-12-01, following the `dsp-steward`'s option A ruling of 2026-12-01):
  - **Stretchers:** each `SlicePlayer` holds three Signalsmith stretchers: the sounding one, the one fading out, and a spare.
  - **Split computation** is on at every sample rate (it was on only at 88.2 kHz and above).
  - **Window above 96 kHz:** the short window is forced, overriding the layer's *Window* setting (ruled by the `dsp-steward`, 2026-12-01).
  - **No `outputSeek`:** the prime uses only the public API: `reset`, then `seek` over `inputLatency`, then `process` of the surplus input in fixed 64-sample pre-roll chunks. Our own overlay (the pre-roll reversed and negated) is added to the first `outputLatency` output samples.
  - **Priming ahead:** `PhrasePlayback::primeNext` hands the next hit within a sixteenth to `SlicePlayer::primeAhead`, which primes the spare stretcher a share per call, keyed on source, slice, ratio, pitch and hold. A key must be steady for two calls before priming starts, and priming never starts on the last call before the hit; each slot staggers its start over the first half of the lead. The trigger adopts a matching prime, or primes inline as before with the same result. With a dry head the prime is spread over the hold. Pending primes are dropped on reset and cut (a loop swap reaches this through `hardReset`).
  - **Invariant:** priming early moves only when the work happens, never the output. The exception is ratios above 2, where Signalsmith randomises phases from each stretcher's private RNG.
  - **Known limits:** modulated pitch, hold or tempo primes at the trigger; with two hits inside one sixteenth, the second primes at the trigger.
  - **Scheduler:** a continuing call looks back just under one sample, so a hit whose beat falls in the previous call's last sample fires on this call's first sample.

## Real-time and engine notes

- Transient analysis (detection function, cache and peak picking, as in "Transient detection") runs on a worker thread; never on the audio thread. The audio thread only reads the finished slice list.
- Slice playback reuses `SamplePlayer` and the shared retire-tail mechanism (so a slice that is cut off by the next one fades, no click), on top of the automatic few-millisecond declick fade.
- Boundary edits (moving a marker while playing) use the same hot-swap approach as other products: staged on the message thread, applied at a loop boundary.

## JUCE building blocks

Verified in the JUCE 9.0.4 source (2026-10-30). **Each is approved for implementation (Andy, 2026-10-30), not yet scheduled.** The family-wide ones are in [JUCE features to adopt](../design-plugin-family.md#juce-features-to-adopt).

- **Detection worker: `juce::ThreadPool`** (`juce_core/threads/juce_ThreadPool.h`). Since JUCE 9.0.2 `addJob` takes one callable returning exactly `void` or `ThreadPoolJob::JobStatus` (BREAKING_CHANGES.md, 9.0.2); write for that signature, not the old `ThreadPoolJob*` form. This is the worker for "Transient detection" and "Tempo analysis"; it ties into the open shared detection worker pool architecture item, so the pool lives in `mu-core`, not in mu-Tilate.
- **Detector windows: `juce::dsp::WindowingFunction`** (`rectangular`, `triangular`, `hann`, `hamming`, `blackman`, `blackmanHarris`, `flatTop`, `kaiser`) with `juce::dsp::FFT` for the spectral-flux frames, instead of hand-written windows. The family uses `dsp::FFT` today (`mu-core/Audio/Wavetable/WavetableBank.cpp`, mu-Tant `PatternMiniVisual.h`) but has no use of `WindowingFunction`.
- **Re-pitch (varispeed) resampling: `juce::Interpolators`** (`juce_audio_basics/utilities/juce_Interpolators.h`): `WindowedSinc` (memory size 200), `Lagrange` (5), `CatmullRom` (4), `Linear`, `ZeroOrderHold`; the aliases `juce::WindowedSincInterpolator` and `juce::LagrangeInterpolator` exist. The family uses only `LagrangeInterpolator` (one place). `WindowedSinc` is the highest quality but costs more per sample than Lagrange, so the `dsp-steward` must review the CPU cost for 8 layers (16 in mu-Tronic) before adoption; choose per use (for example quality at rest, cheaper while modulated).
- **Timeline scrolling: `juce_animation`** (see the family list above).

## Tempo analysis ★ (research, 2026-10-30; decided: metadata first, then analysis)

Used for library rows, for loading a loop into a layer, and for the Source `Set` control.

**Order of trust.**
1. **File metadata:** WAV `acid` chunk (beats, tempo) and `smpl` chunk, and AIFF / Apple Loops chunks. If present and plausible (inside the range prior), use it with full confidence. *JUCE building block (approved for implementation, Andy, 2026-10-30, not yet scheduled):* `juce::WavAudioFormat` exposes the acid-chunk keys `acidBeats` and `acidTempo` (`juce_WavAudioFormat.h`, about lines 97 to 100) plus `aswgIsLoop` and `tracktionLoopInfo`; read them from `AudioFormatReader::metadataValues`. AIFF / Apple Loops chunks have **not yet been checked** against JUCE's readers; check before promising them.
2. **Analysis** ("Method" below).
3. **Filename hint** such as `120bpm`, lowest priority, used only when analysis confidence is low.

**Why loops are a special case.** A loop is normally an exact whole number of beats (usually bars), so the tempo is `60 x beats / duration_seconds`. The problem reduces to finding the beat count, not tracking a drifting tempo.

**Method.**
1. Trim leading and trailing silence first (length must be the musical length).
2. For each candidate beat count (for example 1 to 64), compute the implied BPM and **discard anything outside about 60 to 200 BPM**.
3. Score each remaining candidate by how well the **onset detection curve** (the same cached spectral-flux curve as transient detection, so nothing is analysed twice) fits a beat grid of that tempo, using a comb-filter / autocorrelation / tempogram score. References: Scheirer 1998 (comb filters), Ellis 2007 (dynamic-programming beat tracking), Davies and Plumbley (beat tracking and tempo), and librosa's `beat_track` as a readable reference implementation.
4. Pick the best score. The **range prior plus the loop length** resolves half-tempo and double-tempo errors (both candidates are whole beat counts; the range and the grid fit choose).
5. Find the **downbeat offset** by correlating the curve with the beat grid, so beat 1 lines up with the first strong hit.
6. Keep a **confidence value** (best score against the runner-up) and show it next to the tempo. Low confidence is shown plainly, never hidden.

**Override.** The existing `Set` control in Source lets the user correct tempo and length; the override is **saved with the layer** and beats any later analysis.

**Implementation.** Written in-house on the existing detection curve, about 150 lines, no new dependency. aubio is GPL and Essentia is AGPL, which do not suit a closed product. Runs on the same worker thread as detection, never on the audio thread; results are cached per file for the library list.
