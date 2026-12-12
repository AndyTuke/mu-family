# mu-Clid MIDI: UI layout

Product-specific layout of the mu-Clid MIDI editor. Colours, sizes, controls and the metal style come from [design-ui-family.md](../design-ui-family.md); this file records only what is particular to this product. The rhythm controls (circle, `EuclideanPanel`) are mu-Clid's shared ones, so mu-Clid's [design-ui.md](../mu-clid/design-ui.md) applies to them.

## Window

Top to bottom, at Medium (1110 x 738, which is also the minimum; Large through `mu_ui::s()`):

| Band | Height | Contents |
|---|---|---|
| Transport row | `kTransportH` 40 | shared `TransportBar` (logo, play, master loop; no preset, mixer or settings controls), Size dropdown at the right |
| Rhythm area | `kRhythmAreaH` 358 (fixed) | `RhythmCircle` at `kCircleSize` on the left; `EuclideanPanel` (voice-mode switches hidden) takes the rest; below it the controls row (`kControlsH` 74): Accent knob (Size 1), MIDI Note dropdown, Logic dropdown |
| Modulator panel | `kLayerModulatorH` 318 minimum, inset by `kChannelInset` | the shared `ModulatorPanel` (eight modulators and the matrix), bound to the one rhythm |
| Status bar | `kStatusH` 22 | shared `StatusBar` |

**Resizing (ruled 2026-12-12).** The window follows "Resizable window: scale plus stretch" in [design-ui-family.md](../design-ui-family.md) section 5. Spare **height goes to the modulator panel**, never to the rhythm area (the circle is height-bound at `kCircleSize` and the Euclid rows are fixed, so height given to the rhythm area would only be empty metal). Spare **width goes to the `EuclideanPanel`** (rules 4, 2, 3 as for mu-Clid's circle / Euclid band); the modulator panel spans the full width.

## Modulation (ruled 2026-12-12)

- **Modulator panel at the bottom**, at the family modulator height, the same position as the layer panels' modulator strip in the instrument products and as mu-Toni MIDI's. Its targets are mu-Clid's Euclid rows plus Accent (`Modulation/MuClidMidiModDest.h`).
- **Every target knob shows the live modulation arc** ([design-ui-family.md](../design-ui-family.md) section 6, `KnobWithLabel`, "Live modulation arc"): the Euclid knobs through `EuclideanPanel::modulationSnapshot`, and the **Accent knob** through `bindModulation("midi.accent", matrix, liveFn)`, where `liveFn` returns the modulated accent in parameter units (0 to 100) while the host plays and NaN otherwise.
- **The circle shows the pattern being played**, as mu-Clid's does: the generators' step types with the Euclid overrides the modulation pass last applied (the base pattern when nothing is assigned). It refreshes from the editor timer when those overrides change, and on any pattern edit.
