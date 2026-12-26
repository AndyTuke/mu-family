$ErrorActionPreference = "Stop"
$word = New-Object -ComObject Word.Application
$word.Visible = $false
$doc = $word.Documents.Add()
$doc.PageSetup.TopMargin    = $word.InchesToPoints(1.0)
$doc.PageSetup.BottomMargin = $word.InchesToPoints(1.0)
$doc.PageSetup.LeftMargin   = $word.InchesToPoints(1.25)
$doc.PageSetup.RightMargin  = $word.InchesToPoints(1.25)

$sel = $word.Selection

function H1($t)  { $sel.Style = $doc.Styles("Heading 1");  $sel.TypeText($t); $sel.TypeParagraph() }
function H2($t)  { $sel.Style = $doc.Styles("Heading 2");  $sel.TypeText($t); $sel.TypeParagraph() }
function H3($t)  { $sel.Style = $doc.Styles("Heading 3");  $sel.TypeText($t); $sel.TypeParagraph() }
function P($t)   { $sel.Style = $doc.Styles("Normal");      $sel.TypeText($t); $sel.TypeParagraph() }
function Br()    { $sel.InsertBreak(7) }   # wdPageBreak
function Bullet($t) { $sel.Style = $doc.Styles("List Bullet"); $sel.TypeText($t); $sel.TypeParagraph() }

# Screenshot: when an image file is given and exists in the images folder next to this script, it is
# inserted (full text width) with its caption underneath. Otherwise an italic, centred placeholder
# is written, distinct so it can be located via Find ("[Screenshot:") and replaced by artwork later.
function Pic($caption, $image = "") {
    $path = ""
    if ($image) { $path = Join-Path $PSScriptRoot ("images\" + $image) }
    $sel.Style = $doc.Styles("Normal")
    $sel.ParagraphFormat.Alignment = 1   # wdAlignParagraphCenter
    if ($path -and (Test-Path $path)) {
        $shape = $sel.InlineShapes.AddPicture($path, $false, $true)
        $shape.LockAspectRatio = -1
        if ($shape.Width -gt 432) { $shape.Width = 432 }     # text width in points (6 inches)
        if ($shape.Height -gt 340) { $shape.Height = 340 }   # keep tall crops on the page
        $sel.EndKey(5) | Out-Null   # wdLine: move past the picture
        $sel.TypeParagraph()
        $sel.Font.Italic = $true
        $sel.TypeText($caption)
        $sel.Font.Italic = $false
    } else {
        $sel.Font.Italic = $true
        $sel.TypeText("[Screenshot: $caption]")
        $sel.Font.Italic = $false
    }
    $sel.ParagraphFormat.Alignment = 0   # wdAlignParagraphLeft
    $sel.TypeParagraph()
}

# ── Title page ──────────────────────────────────────────────────────────────
$sel.Style = $doc.Styles("Title")
$sel.TypeText("mu Effects, Mixer and Modulators")
$sel.TypeParagraph()
$sel.Style = $doc.Styles("Subtitle")
$sel.TypeText("The Shared Guide for the mu Family")
$sel.TypeParagraph()
$sel.Style = $doc.Styles("Normal")
$sel.TypeText("User Manual")
$sel.TypeParagraph()
$sel.TypeText("Version 1.2")
$sel.TypeParagraph()
$sel.TypeText("Transwarp Development Project")
$sel.TypeParagraph()
Br

# ── 1. Introduction ──────────────────────────────────────────────────────────
H1 "1. Introduction"
P "The mu instruments share one mixer, one effects rack, one set of insert effects and one modulator panel. Only the sound engine and the sequencer differ from product to product. This guide describes the shared parts once, so you can learn them in one place and find them the same in every app."
P "It covers mu-Clid, mu-Tant, mu-Toni, mu-On, mu-Tilate and mu-Tronic, and the modulators of mu-Clid MIDI. Each product manual covers its own engine, its sequencer and the controls its modulators can reach."
P "The products give their layers different names: a rhythm in mu-Clid, a voice in mu-Tant, a track in mu-On, and a layer in mu-Toni, mu-Tilate and mu-Tronic. This guide says layer for all of them."
P "Every control in the mixer, the effects rack, the inserts and the modulator panel shows its name and value in the Status Bar at the bottom of the window as you hover over it or change it. The knob labels themselves never carry units."

# ── 2. Where the Products Differ ─────────────────────────────────────────────
H1 "2. Where the Products Differ"
P "Everything in this guide works the same way in every product that has it. These are the differences:"
Bullet "mu-Clid, mu-Tant, mu-Toni, mu-On and mu-Tilate — up to eight layers, one channel strip each, and everything in this guide."
Bullet "mu-Tronic — sixteen slots, shown eight at a time on two mixer pages, plus three group buses on a Buses page of their own (see Pages and the Buses Page). A channel's Out selector chooses Main or a bus instead of a DAW output. mu-Tronic is standalone only, so its sidechain lists have no Ext In."
Bullet "mu-Clid in a DAW — the only product with separate plug-in outputs (Out 1 to Out 8), chosen with the Out selector on each channel strip. The mu-Clid standalone app does not have them. See the mu-Clid manual."
Bullet "mu-Clid MIDI — a MIDI effect with no audio, so it has no mixer, no effects and no inserts. It does have the modulator panel described in chapter 6, aimed at its Euclidean controls."
Bullet "mu-Toni MIDI — a MIDI effect with no mixer, no effects, no inserts and no modulators."
Bullet "mu-Link — has its own mixer for the apps it connects. It uses the same faders, meters and master inserts, but its strips and controls are different and are not covered here. See the mu-Link manual."
P "What each layer's modulators can reach (its targets) depends on the product and, in mu-Tronic, on the layer's type. Each product manual lists them."

# ── 3. The Mixer ─────────────────────────────────────────────────────────────
H1 "3. The Mixer"
P "Click the Mixer button in the Transport Bar to open the mixer. It takes the place of the layer editor, and the button's label changes to Sequencer; click it again to go back. In Performance mode the Mixer button is locked."
P "From left to right the mixer shows a strip for each layer, the three return strips (Effect, Delay and Reverb) and the Master strip with its two inserts. The Effect, Delay and Reverb rows sit below the strips (see chapter 4). A narrow panel at the left names the sections of the strips: Side Chain, Sends, Levels and, where the strips have an Out selector, Output."
Pic "The mixer: the layer strips, the Effect, Delay and Reverb returns, and the Master with its two inserts, above the Effect, Delay and Reverb rows." "mixer.png"

H2 "Meter Mode"
P "The buttons at the top right choose how every meter in the mixer reads:"
Bullet "Peak — instant attack with a peak hold and a clip light. Good for catching transients."
Bullet "VU — slower, 300 ms averaging, like a classic VU meter; 0 VU sits at -18 dBFS."
Bullet "K-12 — the K-system scale with 0 at -12 dBFS: green below 0, yellow up to +4, red above."
Bullet "K-14 — the same with 0 at -14 dBFS, for more headroom."
P "Every meter is stereo: two thin bars, left and right, each with its own peak hold and clip light. Click a meter to clear its clip lights."

H2 "Channel Strips"
P "Each layer has one channel strip, in the layer's colour and under its name. A strip for an empty place is dimmed but still works. From top to bottom a strip holds:"
Bullet "Side Chain — the source selector and the Amount, Attack and Release knobs (see Sidechain Ducking)."
Bullet "Sends — the Effect, Delay and Reverb send knobs (see FX Sends)."
Bullet "Pan — from full left through Centre to full right."
Bullet "Fader and meters — the level fader, with the stereo meter beside it and, while the channel is being ducked, a gain-reduction meter between them."
Bullet "Out — where the channel goes; only in mu-Clid in a DAW and in mu-Tronic (see Output: Main, Out or Bus)."
Bullet "Level readout — the fader setting in dB."
Bullet "M and S — Mute and Solo."
P "The fader runs from silence (-inf) up to 0 dB, which is the default. Its cap is a small rectangle with a line across its middle marking the level, in a groove that lights up from the bottom to the cap. Every fader in the mixer looks and works the same way."
Pic "A mixer fader: the knob-style cap with its level line, in a groove lit from the bottom to the cap." "mixer-fader.png"
P "Mute silences the strip. Solo plays only the soloed strips; soloing a channel that feeds a bus keeps that bus playing too."

H2 "FX Sends"
P "The three send knobs feed a copy of the channel into the Effect, Delay and Reverb returns. Each goes from 0 to 100 percent and starts at 0. They are parallel sends: the dry channel always reaches its output at the fader level, and turning a send up never turns the dry signal down. The Effect send is labelled with the name of the current effect, for example Phaser."
P "The sends, and the pan, are the same controls as the sends and pan in the layer's own editor, where a product shows them there. A modulator can move them (see chapter 6)."

H2 "Sidechain Ducking"
P "Ducking turns a strip down while another sound plays, for example a bass that dips under each kick. Nothing is wired in advance: choose the source on the strip that should duck."
Bullet "Source — the dash means off. The list holds the other layers by name, Ext In (the sidechain input your DAW feeds into the plug-in, in VST3 and CLAP) and, in mu-Tronic, the buses. A channel cannot duck from itself."
Bullet "Amount — how far the strip is turned down, 0 to 100 percent (default 0)."
Bullet "Attack — how quickly the ducking takes hold, 0 to 500 ms (default 0)."
Bullet "Release — how quickly the level comes back, 0 ms to 2 s (default 0)."
P "While the strip is being ducked, a gain-reduction meter beside the main meter fills downwards to show by how much. The return strips and the buses can duck too."

H2 "Output: Main, Out or Bus"
P "Where a product has more than one place to send a channel, an Out selector at the foot of each channel strip chooses where its dry sound goes. Main, the default, sends it to the Master. The rest of the list depends on the product:"
Bullet "Out 1 to Out 8 — in mu-Clid in a DAW, a separate plug-in output for the channel. A channel on its own output skips the Master fader and the FX sends. If that output is switched off in the DAW, the channel plays to the Master."
Bullet "Bus 1 to Bus 3 — in mu-Tronic, one of the group buses. The channel's sends still feed the returns whatever its Out setting."
P "Every other product, and the mu-Clid standalone app, has no Out selector: every channel goes to the Master, and the faders are a little longer in its place. If you open a preset or project there that was saved with a channel on Out 1 to Out 8, that channel plays to the Master."

H2 "Return Strips"
P "The Effect, Delay and Reverb returns bring the effects back into the mix. Each return strip has a fader (default -2.5 dB), pan, mute, solo and sidechain ducking, like a channel. The Effect return is named after the current effect."
P "The returns can also feed each other, from left to right only, so a sound can pass from one effect into the next:"
Bullet "Effect return — Delay and Reverb sends: the effect into the delay, the reverb, or both."
Bullet "Delay return — a Reverb send: the echoes into the reverb."
Bullet "Reverb return — no sends; it is the end of the chain."
P "These sends start at 0, so nothing is routed until you turn them up."

H2 "Master Strip and Master Inserts"
P "The Master strip carries the summed mix: a pan knob, the master fader (default 0 dB) and the meter. It has no mute, solo or sends. Beside it, pinned to the right-hand edge, is the master insert column with two boxes, Insert 1 and Insert 2. Each holds an algorithm selector and four knobs with the same choice of effects as a layer's insert (see chapter 5). The mix passes through Insert 1, then Insert 2, after the master fader."

H2 "Pages and the Buses Page"
P "Products with up to eight layers show them all on one page. mu-Tronic shows eight at a time and adds a page selector at the top right, beside the meter buttons: 1-8, 9-16 and Buses. When you open the mixer it shows the page the sidebar is on; after that the two are independent. Page Up and Page Down move between the channel pages while the mixer is open; click Buses to reach the bus page."
P "The Buses page shows the three buses, then the Master. Each bus is a strip with its own insert column beside it, built like the Master:"
Bullet "Sidechain — the same controls as a channel. A bus can duck from any layer and from an earlier bus (Bus 2 from Bus 1; Bus 3 from Bus 1 or Bus 2), never from itself or a later bus."
Bullet "Sends — Effect, Delay and Reverb, as on a channel, taken after the bus fader."
Bullet "Pan, fader with meter, level readout, Mute and Solo."
Bullet "Insert 1 and Insert 2 — two insert effects, in that order."
Pic "The Buses page in mu-Tronic: three buses, each with its two inserts, then the Master." "mixer-buses.png"
P "A bus always goes to the Master; a bus cannot feed another bus. The returns are not shown on the Buses page, and the Effect, Delay and Reverb rows below the strips are the same on every page. Buses have no modulators."

H2 "Stretching with the Window"
P "The mixer fills the window at any size. When the window is wider, every strip on the page, and the Master, gets an equal share of the extra width; the label panel and the insert columns keep their width. Inside a wider strip the knobs, selectors, fader and buttons stay their normal size and are centred. When the window is taller, the faders get longer and the meters with them, so every fader stays level across the mixer. The Effect, Delay and Reverb rows span the width with their controls centred and lined up from row to row."

# ── 4. Effect, Delay and Reverb ──────────────────────────────────────────────
H1 "4. Effect, Delay and Reverb"
P "Three effect units are shared by every layer in the instance. They sit in three rows under the mixer strips: Effect, Delay and Reverb. Each row has an On button at its left, its name, and its controls. A layer reaches a unit through its send knob, and the unit comes back into the mix on its return strip."
P "All three are pure sends: they output only the effected sound, and the dry sound is already in the mix. So the Effect and Reverb have no Mix knob; set how much of each layer goes in with that layer's send, and how loud the effect comes back with the return fader."
P "The effect units belong to the whole instance, not to a layer, so their controls cannot be modulated."

H2 "Effect"
P "The Effect row's selector chooses one of four effects, and the row shows that effect's knobs. The first time you choose an effect it starts from its default settings; switching away and back brings back the settings you left it with."
Bullet "Chorus — thickens and widens the sound with several slightly detuned copies. Rate (0.1 to 8 Hz, default 1) is the speed of the movement, Depth (0 to 100 percent, default 50) how far it swings, Voices (2 to 4, default 2) how many copies play, and Spread (0 to 100 percent, default 50) how far they are spread across the stereo field."
Bullet "Flanger — the sweeping, jet-like whoosh of a very short delay. Rate (0.01 to 20 Hz, default 0.5), Depth (0 to 100 percent, default 50) and Feedback (-100 to +100 percent, default 0). The sweep passes through the dry sound for a through-zero flange. Positive feedback makes the notches sharper and more metallic; negative feedback gives a softer, hollower sound."
Bullet "Phaser — sweeping notches that move up and down between 200 Hz and 4 kHz. Rate (0.1 to 8 Hz, default 0.5), Depth (0 to 100 percent, default 50), Stages (2 to 12, default 6: more stages give more notches) and Feedback (0 to 100 percent, default 50) for a more resonant sweep."
Bullet "Echo — a second delay with exactly the same controls as the Delay row below: the Time selector, Feedback, Tone, Dirt, Spread and the Stereo Mode switch. It starts in Free time at 250 ms with Feedback at 45 percent. Use it when you want two delays at different times."
Bullet "On — switches the Effect unit on or off. When the effect is Echo, the same On button switches the echo."

H2 "Delay"
P "A stereo delay that can follow the tempo or run free."
Bullet "Time selector — Free, or a note value: 1/32, 1/16, 1/8 or 1/4. With a note value, a Straight, Dotted or Triplet switch and a Multiple knob (1 to 8, the number of note values) set the time, which follows the tempo. In Free, a Time knob sets it from 1 ms to 4 s (default 250 ms). The Delay starts at 1/8 Dotted, Multiple 1."
Bullet "Feedback — how many repeats you hear (default 30 percent)."
Bullet "Tone — darkens each repeat, 500 Hz to 20 kHz (default 20 kHz). At 20 kHz the repeats are unchanged; turn it down for darker, tape-like repeats that fade into the background."
Bullet "Dirt — soft saturation on the repeats, which builds up as they go round, for a worn, tape-like character (0 to 100 percent, default 0)."
Bullet "Spread — makes the right side's delay up to 10 percent longer than the left, to widen the stereo image (0 to 100 percent, default 0)."
Bullet "Stereo Mode — a switch at the end of the row: Stereo (the default) keeps each side's repeats on that side; Ping-Pong bounces the repeats between left and right. Spread still offsets the right side's timing in either mode."
P "Changing the time while the delay plays, by hand, by a tempo change or by automation, glides smoothly without clicks."

H2 "Reverb"
P "The selector chooses one of four characters. Choosing one sets Size, Decay, Pre-delay, Diffusion, Damp and Mod to that character's starting values, which you can then change; Dirt keeps its setting. Hall is the default."
Bullet "Room — a short, tight, natural space (decay 0.6 s)."
Bullet "Hall — a long, lush decay (2.5 s)."
Bullet "Plate — bright and dense (1.8 s)."
Bullet "Spring — the bouncy, lo-fi sound of a spring tank (0.35 s)."
P "Its controls:"
Bullet "Size — the size of the space, 0 to 100."
Bullet "Decay — how long the tail rings, 0.1 to 10 seconds: the time it takes to fall by 60 dB. Size does not change the decay time."
Bullet "Pre-delay — a gap before the reverb starts, 0 to 100 ms, which keeps the start of each sound clear of the reverb."
Bullet "Diffusion — 0 to 100: low values keep separate early echoes, high values blur them into a smooth wash."
Bullet "Damp — 0 to 100: how quickly the high frequencies die away in the tail."
Bullet "Mod — 0 to 100: slow movement in the tail, for a richer, less metallic sound."
Bullet "Dirt — 0 to 100: saturation on the reverb input, for a gritty tail (default 0)."
Pic "The Effect, Delay and Reverb rows below the mixer strips." "fx-rows.png"

# ── 5. Insert Effects ────────────────────────────────────────────────────────
H1 "5. Insert Effects"
P "An insert effect sits directly in the path of one sound and changes all of it. Every layer has one insert in its editor, near the end of the layer's sound, before its mixer strip; where it sits on screen is in each product manual. The Master has two more (Insert 1 and Insert 2), and in mu-Tronic each bus has two."
P "Every insert offers the same 29 effects plus None, in the same alphabetical list: None, 3-Band EQ, Auto Pan, Bitcrusher, Chorus, Clipper, Comb, Compressor, Flanger, Fold, Formant, Freq Shift, Gate, Hard Clip, Karplus, Limiter, Lo-Fi, Overdrive, Phaser, Pitch Delay, Ring Mod, Soft Clip, Stutter, Tape Delay, Tape Spring, Tape Sat, Tremolo, Vocoder, Vocoder St and Waveshaper."
P "Choose an effect from the selector and up to four knobs appear, labelled to match it; None hides them and costs nothing. The first time you choose an effect its knobs start from that effect's defaults; switching away and back brings back the settings you left it with. A layer's four insert knobs can be moved by its modulators: in the target list they appear under the effect's name with the knob names (see chapter 6)."
P "Time, rate and cutoff knobs give more of their travel to the short and low settings, so fine adjustments there are easier."

H2 "Sync"
P "Eight effects can follow the tempo. Switch on the insert's Sync and their time or rate knob steps through note lengths instead of milliseconds or hertz:"
Bullet "Tape Delay, Pitch Delay, Tape Spring and Stutter — 1 to 16 sixteenth notes."
Bullet "Flanger, Phaser, Tremolo and Auto Pan — 1/64, 1/32 and 1/16, then 2 to 64 sixteenth notes (up to four bars)."

H2 "Meters on the Knobs"
P "The Clipper, Compressor and Limiter show how much they are turning the sound down as an arc over the Output knob. The Gate shows two thin rings on its Threshold knob (see Gate)."

H2 "Saturation and Distortion"
Bullet "Soft Clip — warm, rounded saturation. Drive (0 to 100, default 0) pushes the signal in, Output (-24 to 0 dB, default 0) sets the level after it, and LPF (20 Hz to 20 kHz, default 20 kHz) softens the top end."
Bullet "Hard Clip — harder, more aggressive clipping, with the same Drive, Output and LPF knobs."
Bullet "Fold — wavefolding: loud peaks fold back on themselves, for bright, metallic harmonics. Drive, Output and LPF as above."
Bullet "Clipper — clips the peaks above a level you set, to shape the sustain or catch peaks. Threshold (0 to 100, default 100, where little is clipped), Output and LPF. Its Output knob shows a gain-reduction arc."
Bullet "Overdrive — the warm, singing distortion of an overdriven valve amplifier. Drive (0 to 100, default 0), Output (-24 to 0 dB), Bias (0 to 100 percent, default 25: more Bias adds even harmonics and a thicker tone) and Tone (200 Hz to 20 kHz, default 20 kHz)."
Bullet "Tape Sat — the soft, dense squash of a tape machine: the highs compress and soften first and small signals stay clean. Drive (0 to 100, default 30), Output (-24 to 0 dB), Head Bump (0 to 100 percent, default 30: a lift of up to 4 dB around 75 Hz) and Tone (200 Hz to 20 kHz, default 20 kHz)."
Bullet "Waveshaper — valve-style distortion that adds warm even harmonics and reacts to how loud the sound is. Drive (default 30), Output (-24 to 0 dB), Bias (default 30 percent) shifts the working point for a more lopsided, richer tone, and Sag (default 30 percent) lets loud passages squash the gain and recover slowly, like a tired valve power supply."
Bullet "Bitcrusher — the grit of early digital audio. Bits (1 to 16, default 16), Rate (100 Hz to 48 kHz, default 48 kHz: lower rates add aliasing tones), Dither (0 to 100 percent, default 0) and LPF (20 Hz to 20 kHz)."
Bullet "Lo-Fi — the sound of a worn record or tape. Wobble (default 25 percent) adds the pitch drift of wow and flutter. Noise adds steady hiss. Crackle adds random vinyl pops. Tone (500 Hz to 20 kHz, default 6 kHz) rolls off the highs of the music itself, not of the added hiss and pops. With Wobble, Noise and Crackle at 0 and Tone at 20 kHz the sound passes through unchanged, so there is no Mix knob."

H2 "Dynamics"
Bullet "Compressor — evens out the level with a 4:1 ratio and a soft knee. Threshold (0 to 100, default 30: higher values compress more, down to 40 dB below full scale), Output (-24 to +24 dB, default 0) to make up the level, Attack (0 to 100 ms, default 5) and Release (20 ms to 2 s, default 200 ms)."
Bullet "Limiter — a brick-wall limiter (100:1) that stops peaks going over its Ceiling. Ceiling (0 to 100, default 30), Output, Attack and Release as on the Compressor."
H3 "Gate"
P "The Gate silences the sound when it falls below a level, to tighten tails and cut noise or ring. Threshold (-80 to 0 dB, default -40) is the level the sound must rise above to open the gate. Range (-80 to 0 dB, default -60) is how far a closed gate turns the sound down: -80 shuts it fully, 0 does nothing. Attack (0.1 to 50 ms, default 1) is how quickly the gate opens, and Release (5 ms to 2 s, default 150 ms) is how quickly it closes again. The gate has no Mix knob. It looks 2 ms ahead, so it is already open when a hit arrives and does not click; the sound comes out 2 ms late."
P "The Threshold knob shows two thin rings on its own -80 to 0 dB scale: the green outer ring grows from the start of the knob's sweep with the incoming level, and the orange inner ring grows back from the end of the sweep with how much the gate is cutting. Set Threshold just above where the green ring sits between hits."

H2 "EQ, Filters and Resonators"
Bullet "3-Band EQ — a low shelf, a mid peak and a high shelf. Low, Mid and High each cut or boost from -18 to +18 dB (default 0), and Mid Hz (200 Hz to 8 kHz, default 1 kHz) moves the mid band."
Bullet "Comb — a resonator that rings at a pitch you set, colouring whatever passes through it with a metallic or hollow tone. It is tuned by the Freq knob in Hz (20 Hz to 5 kHz, default 220), not by note, and does not follow the played note; set Freq by hand or move it with a modulator. Feedback (-95 to +95 percent, default 70) sets how long it rings; negative values give a hollow tone an octave lower. Damping (default 30 percent) darkens the ringing so it dies away sooner. Mix (default 50 percent)."
Bullet "Formant — a vowel filter that makes the sound talk. Vowel (0 to 100 percent, default 0) morphs smoothly through A, E, I, O and U; Shift (-12 to +12 semitones) moves all the vowel peaks up for a smaller, brighter throat or down for a larger one; Resonance (default 40 percent) narrows the peaks from breathy to nasal and ringing; Mix (default 100 percent). Vowel is a good knob to modulate."

H2 "Movement and Modulation"
Bullet "Chorus — a three-voice chorus spread across the stereo field, with the same sound as the Effect unit's Chorus. Rate (0.05 to 8 Hz, default 0.8), Depth (default 50 percent), Delay (5 to 30 ms, default 15) and Mix (default 50 percent)."
Bullet "Flanger — the Effect unit's flanger with a Mix knob, its left and right sweeps a quarter of a cycle apart for width. Rate (0.05 to 5 Hz, default 0.3), Depth (default 70 percent), Feedback (-95 to +95 percent, default 50) and Mix (default 50 percent). Can follow the tempo with Sync."
Bullet "Phaser — six stages, left and right a quarter of a cycle apart. Rate (0.05 to 5 Hz, default 0.4), Depth (default 80 percent), Feedback (0 to 90 percent, default 40) and Mix (default 50 percent). Can follow the tempo with Sync."
Bullet "Tremolo — a steady wobble in volume. Rate (0.1 to 20 Hz, default 4) is the speed and Depth (default 60 percent) how deep the dips go. Shape picks Sine, Triangle or Square (gently rounded so it does not click). Phase (0 to 100 percent, default 0) offsets left and right; at 100 percent they swing in opposition and the sound moves from side to side."
Bullet "Auto Pan — sweeps the sound from side to side with no change in loudness. Rate (0.1 to 20 Hz, default 0.5), Depth (default 60 percent: at 100 percent it reaches full left and full right), Shape (Sine, Triangle or Square) and Centre (-100 to +100 percent, default 0), which moves the middle of the sweep; at Depth 0 it works as a plain pan control. A mono sound passes through unchanged."
Bullet "Ring Mod — multiplies the sound by a sine wave for clangorous, bell-like tones. Freq (10 Hz to 5 kHz, default 440 Hz) is the sine's frequency and Mix (0 to 100 percent, default 50) blends with the dry sound."
Bullet "Freq Shift — moves every frequency in the sound by the same number of Hz, for bell-like, metallic or phasing sounds that are no longer in tune with the original (unlike a pitch shifter). Shift (-1000 to +1000 Hz, default 60) is the coarse amount and Fine (-20 to +20 Hz) is added to it; small values give slow, swirling beats. Feedback (0 to 80 percent) feeds the result back for rising or falling spirals. Mix (default 50 percent). The shift is cleanest from about 90 Hz upward at 44.1 kHz (about 380 Hz at 192 kHz); content below that leaks a faint copy shifted the opposite way."

H2 "Echoes and Repeats"
Bullet "Tape Delay — an echo with the feel of an old tape machine: each repeat comes back a little darker, thinner and unsteady. Time (20 ms to 1 s, default 350 ms), and turning it bends the pitch of the repeats like changing the tape speed. Feedback (0 to 110 percent, default 40): above 100 percent the echoes build up and swirl, but the tape saturation keeps them from running away. Mix (default 30 percent). Wear (default 40 percent) ages the tape: more wobble, more saturation and a duller top end."
Bullet "Pitch Delay — an echo where every repeat is shifted in pitch again, so the repeats climb or fall. Pitch (-12 to +12 semitones, default +7: a rising fifth cascade; -12 gives falling octaves), Time (20 ms to 1 s, default 350 ms), Feedback (0 to 95 percent, default 40) and Mix (default 30 percent)."
Bullet "Tape Spring — a multi-head tape echo with a spring reverb, in the style of a classic space echo. Mode (1 to 12, default 7) chooses which of the three tape heads play and whether the spring is added: 1 to 3 are single heads, 4 is heads 2 and 3 together, then the same choices with the spring added, and 12 is the spring alone. Rate (default 50 percent) is the tape speed, from slow with long repeats to fast with short ones. Intensity (default 35 percent) sets how much of the repeats is fed back. Mix (default 50 percent) adds the echo and spring to the dry sound, which is never touched."
Bullet "Stutter — repeats the last slice of sound, like a glitch or beat-repeat effect. Size (5 to 500 ms, default 125 ms; with Sync, 1 to 16 sixteenth notes) is the slice length. Repeat (default 50 percent) is the chance that a slice is repeated; a repeat plays the slice four times, then returns to the live sound. Direction chooses Fwd, Rev or Alt (forwards, then backwards). Mix (default 100 percent). Its slices are counted from when the layer or preset starts, so it follows the tempo but cannot be made to start exactly on a bar line."

H2 "Sound Generators"
H3 "Karplus"
P "Karplus is a plucked-string model: the incoming sound strikes a tuned string, which rings and decays. Note (C to B, default C) and Octave (0 to 3, default 1) set the pitch, from C1 up to B4. Feedback (0 to 100 percent, default 0) sets how long the string rings; above 95 percent it rings for seconds, and at 100 percent it barely decays. LPF (20 Hz to 20 kHz) darkens the string for a softer, faster-dying tone. The string rings on after the sound that struck it has ended, so a short, percussive hit can bloom into a sustained tone."
H3 "Vocoder and Vocoder St"
P "The Vocoder imprints the incoming sound on its own built-in carrier across 20 bands, so the carrier seems to speak or play the rhythm of the input. Wave picks the carrier: Saw or Square (pitched), or White or Pink noise. For Saw and Square, Note (C to B) and Octave (1 to 5) set the pitch, and Unison (1, 3, 5 up to 13) stacks detuned copies for width. With a noise carrier, Unison, Octave and Note are greyed out, because noise has no pitch. Vocoder St runs the analysis separately on the left and right channels, to keep the stereo width of the input, at some extra CPU cost."

# ── 6. Modulators ────────────────────────────────────────────────────────────
H1 "6. Modulators"
P "Every layer has its own eight modulators, Mod A to Mod H, in the modulator panel of the layer editor. A modulator is a shape that repeats in time with the music, and each one can move any number of the layer's controls. A modulator in one layer can never reach another layer."
P "The tabs along the top of the panel select Mod A to Mod H, and the last tab, Matrix, lists every assignment of the layer in one table. When you open a layer and the tab you were on has no targets in that layer, the panel moves to a modulator that has some."

H2 "The Modulator Header"
P "Across the top of each modulator:"
Bullet "Mode — Smooth draws a continuous curve, like an LFO you draw yourself; Stepped plays a row of bars, one value per step, like a step sequencer."
Bullet "Polarity — Uni moves from 0 up to +1, so it only ever adds to a knob; Bi moves from -1 to +1, so it swings the knob both ways from where you set it."
Bullet "Loop — how long the shape takes to repeat: a note value (1, 1/2, 1/4, 1/8, 1/16 or 1/32, each also as a triplet, T, or dotted) times a multiplier from 1 to 16. For example 1/4 × 4 is one bar of four beats."
Bullet "Step — Stepped mode only: the length of each step, set the same way. The number of steps that fit in the loop is shown beside it."
Bullet "Dice — at the right-hand end: gives every point or bar a new random value, keeping the mode, polarity, lengths and number of points."
P "Modulators always follow the tempo, the host's in a DAW or the app's own in the standalone; there is no free rate in hertz. To go slower, make the loop longer. The loop length is independent of every pattern and sequence length, so a modulator can run against the pattern rather than with it. A line moves across the editor to show where the modulator is."
Pic "The modulator panel: the Mod A to Mod H and Matrix tabs, the header, the editor and the target list." "modulators.png"

H2 "Drawing a Smooth Shape"
Bullet "Click anywhere that is not a point to add a point there."
Bullet "Drag a point to move it. Points snap to the grid across; hold Shift for free placement. The first and last points stay at the start and end of the loop, but can move up and down."
Bullet "Right-click a point to remove it."
Bullet "Hover over a line between two points: a small ring appears at its middle. Drag the ring to bend that line into a curve."
P "The curve passes smoothly through every point and never swings past its neighbours."

H2 "Drawing Steps"
P "In Stepped mode, click or drag across the bars to set their heights. When a Stepped modulator drives a control that moves in whole steps, such as an octave or a scale degree, its bars snap to those steps."

H2 "Targets"
P "The lower part of a modulator lists its targets, the controls it moves. Click + Target to add one, then choose the control from its dropdown, which groups the layer's controls under headings. The targets are shown one at a time: step through them with the up and down arrows, beside the counter (for example 2 / 3). Each target row has:"
Bullet "Destination — the control being moved."
Bullet "Depth — a slider from -100 to +100 percent: how far the modulator moves the control. A negative depth turns the shape upside down."
Bullet "Curve — a small knob from -100 to +100 (default 0, straight) that bends the modulator's response: positive values hold back the low part and rush the top (exponential), negative values do the opposite (logarithmic). Double-click it to return to 0."
Bullet "x — removes the target."
P "When a control is being modulated, an arc around its knob shows the live, moving value."

H2 "Depth Is a Share of the Knob's Range"
P "Depth always means a percentage of the target knob's whole range, whatever its units. At 100 percent depth, a full-height modulator moves the knob across its entire range; at 50 percent, across half of it. For example, on a Pan knob a Bi modulator at 50 percent depth swings the sound halfway from the centre towards each side. The moving value never goes past the ends of the knob."
P "Several modulators can move the same control; their amounts add together."

H2 "The Matrix"
P "The Matrix tab lists every assignment of the layer, from all eight modulators, as rows with a Source (Mod A to Mod H), a Destination and the Depth and Curve controls. Edit them here or in the modulator tabs; both show the same assignments. Click + Assignment and choose a modulator to add a row; the new row starts at 0 percent depth. When there are more rows than fit, arrows and a page counter appear. A layer can hold up to 64 assignments."

H2 "What Can Be a Target"
P "Every continuous control of a layer can be a target: the knobs of its engine, filter, envelopes and insert, as each product manual lists. In the sound products these always include:"
Bullet "The layer's Pan and its Effect, Delay and Reverb sends — the same controls as on its mixer strip. The Effect send appears under the name of the current effect."
Bullet "The four insert knobs — while the layer's insert is set to an effect, listed under that effect with the names of its knobs. With the insert at None they are not shown."
P "A few controls that move in whole steps, such as an octave, are offered only to Stepped modulators. Switches and choice lists are not targets. The Effect, Delay and Reverb units, the return strips, the buses and the Master belong to the whole instance, not to a layer, so they cannot be modulated; neither can a layer's fader."

# ── 7. Tips ──────────────────────────────────────────────────────────────────
H1 "7. Tips"
Bullet "Pumping bass: on the bass layer's strip, set the sidechain Source to the kick layer, Amount to 60 to 80 percent, Attack near 0 and Release around 150 ms."
Bullet "Echoes into a hall: turn up a layer's Delay send, then the Reverb send on the Delay return, so the echoes fade into the reverb while the dry sound stays clear."
Bullet "Two delays: set the Effect to Echo with a short Free time for a slapback, and keep the Delay on a dotted note value for the rhythmic repeats."
Bullet "A sound that breathes: give a Smooth modulator a long loop, such as 1 × 4 (four bars), and aim it at a filter cutoff with a modest depth of 20 to 30 percent."
Bullet "Glue on the master: put the Compressor on Master Insert 1 with a gentle Threshold and the Limiter on Insert 2 to catch the peaks."
Bullet "Start a modulator from chance: click Dice, then shape the result by hand."

# ── Save ──────────────────────────────────────────────────────────────────────
$outPath = "d:\Dev\mu\docs\shared\mu Effects, Mixer and Modulators.docx"
$doc.SaveAs([ref]$outPath, [ref]16)
$doc.Close()
$word.Quit()
[System.Runtime.InteropServices.Marshal]::ReleaseComObject($word) | Out-Null
Write-Host "Saved: $outPath"
