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
$sel.TypeText("mu-Tronic")
$sel.TypeParagraph()
$sel.Style = $doc.Styles("Subtitle")
$sel.TypeText("Performance Unit")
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
P "mu-Tronic is a performance unit from Transwarp Development Project. It is a standalone application: there is no VST3 or CLAP version. mu-Tronic is free to download and use, with every feature, and a one-off £30 licence removes the licence reminder (see Supporting mu-Tronic)."
P "mu-Tronic starts empty. It has sixteen layer slots, shown eight at a time on two pages. Into each slot you put one layer, chosen from the instruments of the other mu apps: a Rhythm from mu-Clid, a Pattern from mu-Tant, an Arp from mu-Toni, a Phrase from mu-Tilate (a loop slicer), or one of mu-On's seven engines (Kick, Bass, Hat, Snare, Rumble, FM Perc and Chord). A layer in mu-Tronic is the same instrument you know from its own app, with the same controls, modulators and presets. Mix and match as you like: sixteen layers, any combination."
P "Around the layers is the family you may know from the other apps: the same mixer, effects, modulators, presets and transport bar. mu-Tronic adds three buses to the mixer, so you can group layers and process the group, and scenes, so you can change the clip on every layer with one press."
P "Because mu-Tronic hosts several instruments at once, it can stand in for mu-link as a performance tool: one window, one tempo, one mix."

H2 "The Layer Types"
Bullet "Rhythm (from mu-Clid)  -  a Euclidean sample rhythm. It can also send MIDI notes instead of sound."
Bullet "Pattern (from mu-Tant)  -  a wavetable drone with a gate pattern."
Bullet "Arp (from mu-Toni)  -  a generative arpeggiator."
Bullet "Phrase (from mu-Tilate)  -  a loop slicer: one audio loop cut into slices at its hits, played by a timeline sequencer."
Bullet "Kick, Bass, Hat, Snare, FM Perc and Chord (from mu-On)  -  a 909-style drum, bass, percussion or chord sound with its own row of up to 64 steps (16 by default)."
Bullet "Rumble (from mu-On)  -  a long, dark tail made from another layer's sound, usually a Kick."
P "Each of these is described in the manual of the app it comes from. This manual covers what is different in mu-Tronic."

Pic "The mu-Tronic window: transport bar, layer sidebar with scene pads and page switch, a Bass layer of mu-On in the main area, with its OSC/AMP, Filter, Insert, Layer, Step and Steps boxes and a Stepped modulator below." "main-window.png"

# ── 2. Installation ──────────────────────────────────────────────────────────
H1 "2. Installation"
P "mu-Tronic is a standalone application. Run mu-Tronic.exe from any location."
P "On first launch mu-Tronic creates a content folder at %USERPROFILE%\Documents\TDP\muTronic\. Full mu-Tronic presets (.muTronic) are kept there. Layer presets are not: mu-Tronic reads and writes the preset folders of the other apps (see Presets), so install the apps whose layers you want to use, or at least keep their folders."
P "An Options button at the top left of the window opens the audio and MIDI device settings: the audio output, and the MIDI inputs and outputs (see MIDI In and Out)."

H2 "Supporting mu-Tronic"
P "mu-Tronic is free to download and use, and every feature works for everyone. A copy without a licence shows a polite reminder each time it loads. A one-off licence for £30 removes the reminder: after you pay, a licence key is sent by email from Lemon Squeezy, our payment provider, and entering the key removes the reminder for good. The key changes nothing else; mu-Tronic works the same with or without it."
P "A copy without a key shows a polite 'Support mu-Tronic' window every time you load mu-Tronic: each new instance in your DAW, and each time the standalone app starts. It has three buttons:"
Bullet "Maybe later  —  closes the window for that instance and carries on. It appears again the next time you load mu-Tronic."
Bullet "Enter licence key  -  opens the 'Enter licence key - mu-Tronic' panel, where you type in your key."
Bullet "Get a licence  —  opens the checkout page in your web browser. A licence is a one-off payment of £30, and a key is emailed to you."
P "The reminder cannot be switched off without a licence. To bring the window back at any time, click the Support link at the right of the Status Bar, or the Support button in the About panel."
P "To enter your key, click Enter licence key in the Support window, or click the mu-Tronic logo to open the About panel and click Enter a key. In the 'Enter licence key - mu-Tronic' panel (it reads 'Enter your licence key to remove the support reminder. Everything works either way.'), paste your key into the Licence key box and click Activate (or press Return). If you do not have a key yet, click Get a licence to open the checkout page in your web browser. mu-Tronic needs an internet connection the first time, to register the key. One key can be used on up to 5 machines. When the key is accepted the panel shows a confirmation and closes, the About panel thanks you for your support, and the Support window and Support link no longer appear."
P "A licensed copy shows 'Thank you for supporting mu-Tronic.' in the About panel."
P "Once activated, mu-Tronic checks your key with the server now and then when it starts. If you are offline at that moment it carries on working as normal for up to 30 days."
P "If activation fails, the panel tells you why. Check that you pasted the whole key and that you are online, then try again. A key that has already been used on 5 machines needs one of them released first; use Contact Support at the bottom of the Settings page. If the computer has no internet connection at all, the licence key panel shows a machine code at the bottom. Send that code to Contact Support and you can be sent an offline licence file for that computer, to place in the mu-Tronic content folder."

# ── 3. Interface Overview ─────────────────────────────────────────────────────
H1 "3. Interface Overview"
P "The mu-Tronic window is divided into these regions:"
Bullet "Transport Bar (top)  -  playback, BPM, presets, settings, performance mode and mixer"
Bullet "Layer Sidebar (left)  -  eight slots at a time, the scene pads and the page switch"
Bullet "Layer Editor (centre)  -  the header, the controls and the modulators of the selected layer"
Bullet "Mixer overlay  -  opened from the transport bar, replacing the editor"
Bullet "Status Bar (bottom)  -  the name and value of the control you last touched, a Support link (until a licence key is entered), and the CPU readout at the right-hand end"
P "The window has two sizes, Medium and Large, chosen in Settings (Display, Size). Everything scales with it."
P "The main area takes the colour of the selected layer's type: purple for Rhythm, green for Pattern, blue for Arp and Phrase, and yellow for the seven mu-On layers. The transport bar, sidebar, mixer and settings keep mu-Tronic's own ice-white and steel."
P "Every control reports to the Status Bar: touch any knob, drop-down, switch or button and the bar shows its name and value, so you always see what you last changed."

H2 "CPU Readout"
P "At the right-hand end of the Status Bar, mu-Tronic shows CPU followed by a percentage. It is how hard the audio engine is working, with all sixteen layers, the buses and the effects counted. The figure is the worst moment of the last second, because it is the brief spike that causes clicks. The number turns amber from 70 percent and red from 90 percent. If it goes red, remove a layer or a heavy effect. The readout stays visible in Performance mode."

# ── 4. Transport Bar ──────────────────────────────────────────────────────────
H1 "4. Transport Bar"
P "The transport bar is the same as in the other mu apps. From left to right:"
Bullet "mu-Tronic logo  -  click to open the About panel."
Bullet "Play / Stop  -  starts and stops every layer together. Locked while an external MIDI clock controls play."
Bullet "BPM display  -  tempo from 20.0 to 300.0 BPM with one decimal. Click the arrows to step one whole BPM (Shift+click steps a tenth). Double-click to type a value. Locked while an external MIDI clock sets the tempo."
Bullet "Clock lamp or Tap button  -  the lamp shows the state of an incoming MIDI clock (dim amber waiting, green locked, red lost); Tap sets the tempo from your taps. You see one or the other, never both."
Bullet "Nudge buttons (- and +)  -  hold to run the groove 4 percent slower or faster to line up by ear; the set tempo returns when you let go."
Bullet "Position  -  bar, beat and sixteenth readout."
Bullet "Key  -  the master key and scale for every layer, in its own box to the right of the tempo and position. One small display reads the pair, for example C Minor. Click it to open a panel with a one-octave keyboard for the key and the list of twelve scales below it; a click applies at once and the panel stays open, so you can set both in one visit. Click outside the panel, press Esc or click the display again to close it. The mouse wheel over the closed display steps through the scales. Pattern and mu-On layers play in this key, and Arp layers follow it (see The Layers)."
Bullet "Preset dropdown / New / Save  -  load and save full .muTronic presets. The dropdown also holds the Import and Performances entries (see Presets)."
Bullet "Settings (gear) icon  -  opens Settings."
Bullet "Perf button  -  turns on Performance mode (also Ctrl+P). See Performance Mode."
Bullet "Mixer button  -  opens the mixer. The label changes to Sequencer while the mixer is open."
Pic "Transport Bar - full width view." "transport-bar.png"

# ── 5. Slots and the Layer Sidebar ───────────────────────────────────────────
H1 "5. Slots and the Layer Sidebar"
P "mu-Tronic has sixteen slots, numbered 1 to 16. The sidebar shows eight of them at a time. Each item shows the slot number, a small picture of the layer's type with a letter on it, and the layer's colour. A new mu-Tronic holds no layers at all: every slot is empty, and the first thing you see is the layer chooser (see Adding a Layer)."
Bullet "Select  -  click an item to select that slot. The selected slot is outlined and shown in the main area."
Bullet "Empty slots  -  shown with a + sign. They stay in the list, so the slots never move or renumber."
Bullet "Colour  -  each layer has its own colour. Within one page no two layers share a colour; slot 1 and slot 9 may both be red."
Bullet "Reorder  -  drag an item onto another slot on the same page to swap the two. Dragging onto an empty slot moves the layer there. The layer keeps its mixer strip, clips, modulators and colour. Moving a layer to the other page is not yet possible."
Bullet "Delete  -  the Delete (x) button in the layer header empties the slot, after a confirmation. No other slot moves. The layer's mixer strip, clips and modulators go with it."
Bullet "Names  -  every layer has a name that you can change: click the name in the layer header and type. The default is the type and the slot number, for example Kick 3 or Rhythm 12. Delete the text to return to the default. Names are saved, and they appear in the mixer and in the sidechain lists."
Pic "Layer Sidebar with a mix of layer types, one selected, empty slots shown with a plus sign." "sidebar.png"

H2 "Pages"
P "The page switch sits at the foot of the sidebar, under the engraved word Page. Click 1 for slots 1 to 8 or 2 for slots 9 to 16. You can also press Page Up and Page Down to move between pages; they stop at the first and last page. The keys work when no text box is being edited. While the mixer is open they change the mixer's page instead."
P "Switching page selects the slot at the same position on the new page, so slot 3 goes to slot 11. Selecting a slot on the other page by any other route also switches the page to follow it."

H2 "Scene Pads"
P "Above the page switch is the Scene block: eight numbered pads in two columns. Each pad launches clip n on every layer that stores one, across both pages. See Scenes and Clips."

# ── 6. Adding a Layer ────────────────────────────────────────────────────────
H1 "6. Adding a Layer"
P "Select an empty slot and the main area shows the layer chooser, titled Add a layer to slot n. It is a set of cards, one for each layer type:"
Bullet "mu-Clid  -  Rhythm: Euclidean sample rhythm."
Bullet "mu-Tant  -  Pattern: wavetable drone, gate pattern."
Bullet "mu-Toni  -  Arp: generative arpeggiator."
Bullet "mu-Tilate  -  Phrase: loop slicer with a timeline sequencer."
Bullet "mu-On  -  a framed group of seven cards: Kick (909 kick drum), Bass (bass line), Hat (hi-hat), Snare (snare), Rumble (rumble tail from a kick), FM Perc (FM toms and percussion) and Chord (a chord player for dub-techno stabs)."
P "The cards run in that order: the four products first, then the mu-On group. Click a card, or its Add button, to put that layer in the slot. The new layer starts from the default for its type (see Presets). The status bar confirms with Added followed by the layer's name."
P "You can also load a layer preset into an empty slot: open the preset dropdown in the layer header and choose any layer preset. The slot takes the type of the preset you chose."
P "Rumble works on the sound of another layer, called its Source. A new Rumble listens to the first Kick layer if there is one. If there is no Kick yet, the Rumble is added with no Source and the status bar says Source needed: add a Kick layer. Choose a Source in the Rumble's own Source dropdown. A Rumble can listen to any other layer that is not a Rumble."
Pic "The layer chooser for an empty slot: four product cards (mu-Clid, mu-Tant, mu-Toni and mu-Tilate) and the mu-On group of seven engine cards (Kick, Bass, Hat, Snare, Rumble, FM Perc and Chord)." "chooser.png"

# ── 7. The Layers ────────────────────────────────────────────────────────────
H1 "7. The Layers"
P "A layer in mu-Tronic has the controls of its type, in the same place as in the app it comes from. See that app's manual for the details of each control. This chapter lists what is different in mu-Tronic."

H2 "The Layer Header"
P "The strip across the top of the layer editor holds:"
Bullet "Layer colour dot and a small type tag naming the app the layer comes from: mu-Clid, mu-Tant, mu-Toni, mu-Tilate or mu-On."
Bullet "Layer name  -  click to edit."
Bullet "Layer preset dropdown  -  lists the layer presets for this layer's type only (see Presets). An empty slot lists every type."
Bullet "Notes In  -  for Arp and Pattern layers only. See below."
Bullet "Clip strip  -  eight numbered pads. See Scenes and Clips. A Rumble layer has no clip strip."
Bullet "Save  -  saves the layer as a layer preset of its type."
Bullet "Reset (circular arrow) / Delete (x)  -  reset the layer to its defaults, or empty the slot. Both ask first. Reset also clears the layer's clips."

H2 "Notes In (MIDI channel per layer)"
P "Arp and Pattern layers can be played from a MIDI keyboard. Each of these layers has its own Notes In setting in the header, so different layers can listen to different channels. Choose Omni (every channel, the default) or Channel 1 to Channel 16. The setting is saved with the layer and with the full preset. Loading a layer preset or a clip never changes it, because it describes your MIDI setup rather than the sound. A Pattern layer shows the control in Free mode too; it takes effect when you switch that layer to Note mode. Rhythm, Phrase and the mu-On layers do not read notes and show no Notes In control."

H2 "Rhythm"
Bullet "The Save button opens the same Save Rhythm Preset card as in mu-Clid: Name, Description, Category and Embed sample in file. Tick Embed sample in file if you will open the preset on another computer."
Bullet "A new Rhythm layer starts with no sample if its default sample cannot be found, and shows the normal empty sample bar (drop a sample here or click to browse). A Missing warning appears only for a sample that a loaded preset or saved session names and that has gone."
Bullet "A Rhythm set to send MIDI instead of sound makes no audio. Its mixer strip is drawn dimmed. The notes go out through the MIDI output device chosen in the standalone's settings."

H2 "Pattern"
P "The Key selector at the top of a Pattern layer is the same master key as the one in the transport bar: change it in either place and both follow. On the Key row, at the right, is a MIDI switch with two choices, Free and Note. In Free, the drone plays on its own. In Note, it sounds while a key is held, at the key's pitch. Each Pattern layer has its own setting; it is saved with the layer but is not part of a layer preset. Free is the default."

H2 "Arp"
P "An Arp layer follows the master Key in the transport bar. Its own Key selector shows the master key and scale; set the key in the transport bar, because a change made in the Arp layer goes back to the master key straight away."

H2 "Phrase"
P "A Phrase layer is mu-Tilate's loop slicer. Load a loop into the layer; mu-Tilate finds the hits in it, cuts the loop into slices at those points, and its timeline sequencer places the slices as blocks so you can rearrange, repeat, reverse or thin out the loop. The layer has its own sound controls, mixer strip and modulators like every other layer. Loops are taken from mu-Tilate's own sample folder and are shared with it, never copied. See the mu-Tilate manual for the loop editor, the slices and the timeline."

H2 "mu-On Layers (Kick, Bass, Hat, Snare, FM Perc and Chord)"
P "These are mu-On's engines, each with its own row of steps. Because the layer is one of them, there is no Engine selector: to change the sound family, empty the slot and add a different layer. The Layer box holds this layer's own Length, Speed, Play Mode, Swing and Accent. Right-click a knob that has a locked value on the selected step and choose Remove p-lock to remove the lock. The step row shows 16 steps at a time; click a step to turn it on or off, right-click for an accent. Drag a step that is on sideways to another step to move it there, with all its settings, replacing whatever was on that step; hold Ctrl as you drag to copy it instead. On a Bass layer a plain sideways drag ties notes, so hold Shift to move a step. While you drag, the target step is outlined and the status bar reads Move to step or Copy to step and its number."
P "A row can be up to 128 steps long. Under the row, Prev and Next show the previous or next sixteen steps, a label such as Page 2 / 4 says where you are, and the Length control in the Layer box (1 to 128, default 16) sets how many steps the row plays before it starts again. Speed (1/4 to 1/64, with triplets; default 1/16) sets how long each step lasts, and Play Mode chooses Forwards, Backwards or Random; Play Mode is a modulation target. Use its arrows to change it by one, or double-click it and type a number. Steps past the Length are shaded with diagonal hatching and do not play; they keep their settings if you lengthen the row again. A tie that crosses a page edge shows as a short stub at the start of the next page. If you shorten the row past the selected step, the selection moves back to the last step, so the Step panel always edits a step you can see. The Layer box is narrow, leaving room for a wide Steps box. Paging and Length work the same way as in mu-On."
H3 "The Step Panel"
P "These layers share mu-On's Step panel, which edits the selected step (the one you last clicked). Everything in it belongs to that one step."
Bullet "Prob and Level (knobs)  -  Prob is the chance that the step plays, 0 to 100 percent (default 100). Level is the step's own volume, 0 to 100 percent (default 100)."
Bullet "Plays on Loop  -  let a step play only on some loops of a longer cycle, where a loop is one pass through the whole row. Length (1 to 8, default 1) is how many loops make the cycle. Loops is a drop-down where you tick which of them the step plays on; its box shows the ticked loops, or All, or None."
Bullet "Repeat, Rate and Fade  -  repeat the step's note quickly, like a roll. Repeat (0 to 16, default 0 = off) is how many extra hits follow the first, Rate is the time between hits, and Fade shapes their level: Flat, Out 50, Out, In 50 or In."
Bullet "Condition  -  a rule the step must also pass: Always play (the default), Play on Fill, Play if previous played, or Play if previous didn't play."
P "Fill is a press-and-hold button under the step rows. While you hold it, steps set to Play on Fill play; let go and they stop. Fill is also a modulation target, so a modulator can press it for you. A Chord step has Prob, Plays on Loop and Condition but no Level, Repeat, Rate or Fade. Details are in the mu-On manual."
H3 "Sound Panels"
Bullet "Bass  -  two panels, OSC/AMP (oscillator, sub and amp envelope) and Filter, which has its own attack, decay, sustain and release envelope."
Bullet "Filters  -  Kick, Hat, Snare and FM Perc have a Filter panel, and the Bass and Chord have filters of their own. All offer the same sixteen filter types."
Bullet "Hat tune link  -  a lamp under the Hat's Cl.Tune and Op.Tune. When on, the two tune knobs move together."
P "The insert knobs in each layer show a live arc when a modulator is moving them."

H2 "Rumble"
P "Rumble has an envelope and a Source dropdown instead of a step row. The envelope curve shows a baseline, level lines at 25, 50 and 75 percent, and beat lines that follow its loop length."

H2 "Effect Send Names"
P "The mixer's Effect return is named after its algorithm, for example Chorus or Echo. The Effect send knob in each layer, and the modulation target for it, carry the same name."

H2 "Modulators"
P "Every layer has its own modulators exactly as in its own app. A Step panel's Fill button is a target too. Modulators can only move the controls of their own layer. See the manual of the layer's app."

# ── 8. Scenes and Clips ──────────────────────────────────────────────────────
H1 "8. Scenes and Clips"
H2 "Clips"
P "A clip is a stored copy of one layer's current state, ready to recall while the music plays. Every layer, except Rumble, has up to eight clips in the Clip strip in its header: the word Clip followed by pads numbered 1 to 8. A clip is saved in the layer's own type, so it carries that type with it."
P "Each pad is lit in the layer's colour:"
Bullet "Bright and steady  -  the clip that is playing."
Bullet "Dim  -  a clip is stored here."
Bullet "Unlit, with just its number  -  the pad is empty."
Bullet "Pulsing  -  the clip is queued and will start at the next bar."
Bullet "Flashing on and off  -  the playing clip belongs to a muted layer."
P "How to use the pads:"
Bullet "Click a stored pad to launch it. While playing it waits for the next bar and the pad pulses; when stopped it starts at once."
Bullet "Click the playing pad to mute the layer; click again to unmute."
Bullet "Click an empty pad to store the layer's current state there."
Bullet "Shift+click any pad to store the current state in it. If the pad holds a different clip from the one playing, mu-Tronic asks you to confirm with Replace."
Bullet "Right-click a pad (or Ctrl+click) for a menu with Store here, Copy, Cut, Paste and Clear. Copy and Cut put the clip on a clipboard; Paste puts it in another pad, or in a pad of another layer of the same type, and asks first if the pad already holds a clip. Paste is greyed, with the reason in its text, when nothing has been copied or the copied clip is for a different layer type."
P "Auto-save: by default, edits you make to a layer while one of its clips is playing are written back into that clip a moment after you stop moving the control, so the clip you launch next time is the one you left. Switch this off with Auto-save clip edits in Settings (General, Clips); with it off, turning a knob changes only the playing layer, not the stored clip, and you keep a tweak by storing it again with Shift+click. Auto-save does nothing in Performance mode. Resetting a layer clears its clips; deleting a layer removes them with it. Clips are saved with the full preset and your session, but not in layer presets. A clip of a different layer type is never launched: the status bar says that the clip is for a different layer type."

H2 "Scenes"
P "A scene launches clip n on every layer at once. It replaces the Scene buttons of mu-link. The eight Scene pads sit in the sidebar, under the layers and above the page switch, and they always act on all sixteen slots, whichever page you are looking at."
Bullet "Click pad n to launch clip n on every layer that has a clip n. Layers that have no clip n, empty slots, and layers whose clip n belongs to a different type keep playing as they are."
Bullet "All the layers switch together, at the next bar line."
Bullet "A pad is unlit when no layer stores that clip, dim when at least one does, bright when every layer that stores it is playing it, and pulsing while any layer is waiting to start it."
Bullet "The status bar reads Clip n on N layers when a scene launches, or Clip n is empty when no layer has that clip."
P "In Performance mode the pads cannot be clicked, but they keep moving so that you can see what the control surface is doing."
Pic "The Scene pads and page switch at the foot of the sidebar, with scene 1 playing and scene 3 queued." "scene-pads.png"
Pic "Clip strip at the right of the layer header: pad 3 is the playing clip, pad 1 is queued, pad 2 holds a stored clip, the others are empty." "clip-strip.png"

# ── 9. Modulators ────────────────────────────────────────────────────────────
H1 "9. Modulators"
P "Each layer has eight independent modulators (Mod A to Mod H) plus a Matrix tab, the same shared engine as the other mu apps, in the lower part of the layer editor. Each has a Stepped or Smooth mode, a polarity, a loop length, and its own targets with a depth from -100 to +100 percent. Which controls can be targets depends on the layer's type; see that app's manual."
Pic "Modulator panel with the Stepped editor and the target list." "modulators.png"

# ── 10. Mixer ────────────────────────────────────────────────────────────────
H1 "10. Mixer"
P "Click the Mixer button in the transport bar to open the mixer. It is the same shared mixer and effects rack as the other mu apps, with room for sixteen channels and three buses. The mixer has its own page selector at the top right: 1-8, 9-16 and Buses. When you open the mixer it shows the page that the sidebar is on; after that the two pages are independent, so you can adjust a bus while the editor stays on a layer. Page Up and Page Down move between the channel pages while the mixer is open; click Buses to reach the bus page."

H2 "Channel Strips"
P "Each slot has a channel strip with a fader and meter, pan, mute and solo, sidechain ducking (source, amount, attack and release) and Effect, Delay and Reverb sends. The strip shows the layer's name in its colour. An empty slot's strip is dimmed but can still be set. A Rhythm layer set to send MIDI has a dimmed strip, because it makes no sound."
P "The sidechain source list holds all the other layers by slot and name, the External input, and the buses. A layer can duck from any other layer."

H2 "Out: Main or a Bus"
P "At the foot of each channel strip, the Out selector chooses where the channel goes: Main (the master output, the default), Bus 1, Bus 2 or Bus 3. A channel set to a bus shows the bus name lit. The channel's sends to the Effect, Delay and Reverb returns do not depend on its Out setting. A bus always goes to Main. A bus cannot be routed to another bus."

H2 "The Buses Page"
P "Click Buses in the mixer's page selector. The page shows three bus units, then the Master. Each bus unit is a strip with its own insert column beside it, built like the Master:"
Bullet "Name  -  Bus 1, Bus 2 or Bus 3."
Bullet "Sidechain  -  the same source, amount, attack and release as a channel. A bus can duck from any layer and from any earlier bus (Bus 2 can use Bus 1; Bus 3 can use Bus 1 and Bus 2), never from itself or a later bus."
Bullet "Sends  -  Effect, Delay and Reverb sends, as on a channel, taken after the bus fader."
Bullet "Pan, fader with meter, level readout, mute and solo."
Bullet "Insert 1 and Insert 2  -  two insert effects, in that order, with the same list of algorithms and four knobs each as the Master inserts."
P "The three FX returns appear on both channel pages and are unaffected by which page you view. The Effect, Delay and Reverb rows below the strips are the same on every page."
Pic "The Buses page: three bus units each with two inserts, and the Master." "mixer-buses.png"
Pic "Mixer overlay, channel page 1-8, with the page selector at the top right and the Out selector at the foot of each strip." "mixer.png"

H2 "Insert Effects"
P "Every layer, every bus and the Master has insert effects. The algorithm dropdown lists None, 3-Band EQ, Bitcrusher, Chorus, Clipper, Compressor, Flanger, Fold, Hard Clip, Karplus, Limiter, Overdrive, Phaser, Ring Mod, Soft Clip, Tape Sat, Vocoder and Vocoder St, then the newer Auto Pan, Comb, Formant, Freq Shift, Gate, Lo-Fi, Pitch Delay, Stutter, Tape Delay, Tape Spring, Tremolo and Waveshaper: 29 effects plus None. Four knobs appear and are labelled to match the algorithm."
H3 "Overdrive"
P "Overdrive is a warm, tube-style saturation that also adds a little even-harmonic body. Its four knobs:"
Bullet "Drive (0 to 100, default 0)  -  how hard the signal is pushed. At 0 it passes unchanged."
Bullet "Output (-24 to 0 dB, default 0 dB)  -  the level after the saturation, to match the loudness before and after."
Bullet "Bias (0 to 100 percent, default 25)  -  how asymmetrically the signal is clipped. More Bias adds more even harmonics and a thicker sound."
Bullet "Tone (200 Hz to 20 kHz, default 20 kHz)  -  a low-pass filter on the result. Turn it down to soften the top end."

H3 "Tape Sat"
P "Tape Sat gives the soft, dense squash of a tape machine. As you turn Drive up, the highs compress and soften first, a little even-harmonic warmth is added, and small signals stay clean. Its four knobs:"
Bullet "Drive (0 to 100, default 30)  -  how hard the signal is pushed into the tape."
Bullet "Output (-24 to 0 dB, default 0 dB)  -  the level after the saturation, to match the loudness before and after."
Bullet "Head Bump (0 to 100 percent, default 30)  -  a gentle lift of up to 4 dB in the low end around 75 Hz, like the bass swell of a tape head. At 0 it is off."
Bullet "Tone (200 Hz to 20 kHz, default 20 kHz)  -  a low-pass filter on the result. Turn it down to soften the top end."

H3 "Chorus, Flanger and Phaser"
P "Chorus, Flanger and Phaser are also available as insert effects. They use the same sound as the Effect send of the same name, with a Mix knob to blend with the unprocessed signal. Inserts saved before this change may sound wider and thicker now. Flanger and Phaser can also follow the tempo with the insert's Sync switch, on the same scale as Tremolo (1/64 up to four bars)."
Bullet "Chorus  -  Rate (default 0.8 Hz), Depth (50 percent), Delay (5 to 30 ms, default 15) and Mix (50 percent). A three-voice chorus spread across the stereo field."
Bullet "Flanger  -  Rate (default 0.3 Hz), Depth (70 percent), Feedback (-95 to 95 percent, default 50) and Mix (50 percent). Left and right sweep a quarter of a cycle apart."
Bullet "Phaser  -  Rate (default 0.4 Hz), Depth (80 percent), Feedback (0 to 90 percent, default 40) and Mix (50 percent). Six stages, left and right a quarter of a cycle apart."

H3 "Delay, Echo and Spring Inserts"
P "Three inserts add time-based effects. Tape Delay, Pitch Delay and Tape Spring can follow the tempo: switch the insert's Sync on and the time (or rate) knob steps through 1 to 16 sixteenth notes instead of milliseconds."
Bullet "Tape Delay  -  an echo with the feel of an old tape machine. Each repeat comes back a little darker, thinner in the bass and unsteady, so the echoes sit behind the sound instead of competing with it. Time (20 ms to 1 s, default 350 ms) sets the gap between repeats, and turning it bends the pitch of the repeats like changing the tape speed. Feedback (0 to 110 percent, default 40) sets how many repeats you hear; above 100 percent the echoes build up and swirl but the tape saturation keeps them from running away. Mix (default 30 percent) blends the echoes with the dry sound. Wear (default 40 percent) ages the tape: more wobble, more saturation and a duller top end on every repeat."
Bullet "Pitch Delay  -  an echo where every repeat is shifted in pitch again, so the repeats climb or fall in steps. Pitch (-12 to +12 semitones, default +7) sets the shift per repeat: +7 gives a rising fifth cascade, -12 falling octaves. Time (20 ms to 1 s, default 350 ms) sets the gap between repeats. Feedback (0 to 95 percent, default 40) sets how many repeats you hear. Mix (default 30 percent) blends the echoes with the dry sound. Good for shimmering tails and trails that climb or fall."
Bullet "Tape Spring  -  a multi-head tape echo with a spring reverb, in the style of a classic space echo. Mode (1 to 12, default 7) chooses which of the three tape heads play and whether the spring is added: 1 to 3 are single heads, 4 is heads 2 and 3 together, then the same choices with the spring added, and 12 is the spring alone. Rate (default 50 percent) is the tape speed, from slow with long repeats to fast with short ones; turning it bends the pitch of the repeats. Intensity (default 35 percent) sets how much of the repeats is fed back. Mix (default 50 percent) sets the amount of echo and spring added to the dry sound, which is never touched."
H3 "Tremolo, Auto Pan and Gate Inserts"
P "Three inserts move or shut the level of the sound. Tremolo and Auto Pan can follow the tempo with the insert's Sync switch: the Rate knob then steps through 1/64, 1/32 and 1/16, then 2 to 64 sixteenth notes (up to four bars)."
Bullet "Tremolo  -  a steady wobble in volume. Rate (0.1 to 20 Hz, default 4) is the speed and Depth (default 60 percent) is how deep the dips go. Shape picks the wave (Sine, Triangle or Square; Square is gently rounded so it does not click). Phase (0 to 100 percent, default 0) offsets the left and right channels from each other; at 100 percent they swing in opposition and the sound moves from side to side. Use it for classic amp tremolo or choppy rhythmic pulsing."
Bullet "Auto Pan  -  sweeps the sound from side to side across the stereo field with no change in loudness. Rate (0.1 to 20 Hz, default 0.5) is the speed. Depth (default 60 percent) is how far it swings from the centre; at 100 percent it reaches full left and full right. Shape picks Sine, Triangle or Square. Centre (-100 to +100 percent, default 0) moves the middle of the sweep, and at Depth 0 it works as a plain pan control. It works on stereo sounds; a mono sound passes through unchanged."
Bullet "Gate  -  silences the sound when it falls below a level, to tighten tails and cut noise or ring. Threshold (-80 to 0 dB, default -40) is the level the sound must rise above to open the gate. Range (-80 to 0 dB, default -60) is how far a closed gate turns the sound down: -80 shuts it fully, 0 does nothing. Attack (0.1 to 50 ms, default 1) is how quickly the gate opens, and Release (5 ms to 2 s, default 150 ms) is how quickly it closes again. The gate has no Mix knob. It looks 2 ms ahead, so it is already open when a hit arrives and does not click, even when a new hit comes while it is still closing; the sound comes out 2 ms late. The Threshold knob shows two thin rings on its own -80 to 0 dB scale: the green outer ring grows from the start of the knob's sweep with the incoming level, and the orange inner ring grows back from the end of the sweep with how much the gate is cutting. Set Threshold just above where the green ring sits between hits."
H3 "Waveshaper, Comb, Freq Shift, Formant, Stutter and Lo-Fi Inserts"
Bullet "Waveshaper  -  valve-style distortion that adds warm even harmonics and reacts to how loud the sound is. Drive (default 30) pushes the signal in, Output (-24 to 0 dB) sets the level after it, Bias (default 30 percent) shifts the working point for a more lopsided, richer tone, and Sag (default 30 percent) lets loud passages squash the gain and recover slowly, like a tired valve power supply."
Bullet "Comb  -  a resonator that rings at a pitch you set, colouring whatever passes through it with a metallic or hollow tone. It is tuned by the Freq knob in Hz (20 Hz to 5 kHz, default 220), not by note, and it does not follow the played note; to tune it to a note, set Freq by hand or move it with a modulator. Feedback (-95 to +95 percent, default 70) sets how long it rings; negative values give a hollow tone an octave lower. Damping (default 30 percent) darkens the ringing so it dies away sooner. Mix (default 50 percent) blends with the dry sound."
Bullet "Freq Shift  -  moves every frequency in the sound up or down by the same number of Hz, which makes bell-like, metallic or phasing sounds that are not in tune with the original (unlike a pitch shifter). Shift (-1000 to +1000 Hz, default 60) is the coarse amount and Fine (-20 to +20 Hz) is added to it; small values give slow, swirling beats. Feedback (0 to 80 percent) feeds the result back for rising or falling spirals of repeats. Mix (default 50 percent) blends with the dry sound. Accuracy note: the shifting is cleanest from about 90 Hz upward at 44.1 kHz (about 380 Hz at 192 kHz); content below that low edge leaks a faint copy shifted the opposite way."
Bullet "Formant  -  a vowel filter that makes the sound talk. Vowel (0 to 100 percent, default 0) morphs smoothly through A, E, I, O and U; Shift (-12 to +12 semitones) moves all the vowel peaks up for a smaller, brighter throat or down for a larger one; Resonance (default 40 percent) narrows the peaks from breathy to nasal and ringing; Mix (default 100 percent) blends with the dry sound. It works well on drones, pads and samples, and Vowel is a good knob to modulate."
Bullet "Stutter  -  repeats the last slice of sound, like a glitch or beat-repeat effect. Size (5 to 500 ms, default 125 ms) is the length of the slice; with Sync on it is 1 to 16 sixteenth notes (capped at 2 seconds). Repeat (default 50 percent) is the chance that each slice is repeated: 0 never stutters and 100 stutters constantly; a repeat plays the slice four times, then returns to the live sound. Direction chooses Fwd, Rev or Alt (forwards, then backwards). Mix (default 100 percent) blends with the dry sound. Stutter is locked to the tempo but not to the bar: its slices are counted from when the layer or preset starts, so it cannot be made to start exactly on a bar line."
Bullet "Lo-Fi  -  the sound of a worn record or tape. Wobble (default 25 percent) adds the pitch drift of wow and flutter. Noise adds steady hiss. Crackle adds random vinyl pops. Tone (500 Hz to 20 kHz, default 6 kHz) rolls off the highs of the music itself, not of the added hiss and pops; at 20 kHz it is open. Each knob is an amount that is zero when turned down, so there is no Mix knob: with Wobble, Noise and Crackle at 0 and Tone at 20 kHz the sound passes through unchanged."

H2 "Effects and Master"
Bullet "Effect  -  Chorus, Flanger, Phaser or Echo. A pure send, with no Mix knob. Echo has the same controls as the Delay."
Bullet "Delay  -  a Time dropdown (Free, 1/32, 1/16, 1/8 or 1/4), Feedback, Tone, Dirt, Spread and Stereo Mode. Tone (500 Hz to 20 kHz, default 20 kHz) darkens each repeat: at 20 kHz the repeats are unchanged; turn it down for darker, tape-like repeats that fade into the background. Stereo Mode is a switch at the end of the row: Stereo (the default) or Ping-Pong, where the repeats bounce between left and right. Spread still offsets the right side's timing in either mode."
Bullet "Reverb  -  Room, Hall, Plate or Spring, with Size, Decay, Pre-delay, Diffusion, Damp, Mod and Dirt. A pure send."
Bullet "Master  -  the master strip has two inserts, Insert 1 and Insert 2, that the summed output passes through in that order."
P "A row of buttons at the top right (Peak, VU, K-12, K-14) chooses the metering standard."

# ── 11. Presets ──────────────────────────────────────────────────────────────
H1 "11. Presets"
H2 "Full Presets (.muTronic)"
P "A full preset saves the whole of mu-Tronic: every slot's layer, its settings, clips and name, the mixer, the buses and the effects. Presets are kept in Documents\TDP\muTronic\Presets. Load from the transport bar's dropdown. Save with the Save button: enter a name, an optional description and a category, and tick Save as Default to make it the preset that loads at startup and when you press New. Loading a preset shows page 1 with slot 1 selected. While the transport is playing, a loaded preset waits and takes over at the next bar."

H2 "Layer Presets and Where They Live"
P "mu-Tronic does not keep a separate set of layer presets. Each layer type reads and writes the preset folder of the app it comes from, in the shared Documents\TDP folder. A layer you save in mu-Tronic appears in the original app, and the other way round."
Bullet "Rhythm  -  Documents\TDP\muClid\Rhythms, files ending .muRhythm."
Bullet "Pattern  -  Documents\TDP\muTant\Voices, files ending .muPattern."
Bullet "Arp  -  Documents\TDP\muToni\Arps, files ending .muArp."
Bullet "Phrase  -  Documents\TDP\muTilate\Phrases, files ending .muPhrase."
Bullet "Kick, Bass, Hat, Snare, Rumble, FM Perc and Chord  -  Documents\TDP\muOn\Tracks, files ending .muTrack. A .muTrack file knows which engine it is for, so a Kick preset shows only in Kick slots."
P "In a slot that holds a layer, the layer preset dropdown lists only presets of that layer's type (for example only .muArp files in an Arp slot). To use a preset of another type, choose it in an empty slot. Presets from the other apps' factory and user folders both appear."

H2 "Defaults for New Layers"
P "A layer added from the chooser starts from the default of its own app: the file named _default in that app's layer preset folder (for example _default.muArp in the Arps folder), which the app writes when you tick Save as Default in a layer preset. If there is no such file the layer starts from the built-in defaults. So a default you set in mu-Toni is the Arp you get in mu-Tronic."

H2 "Import Product Preset"
P "You can bring a whole preset from another mu app into mu-Tronic. Open the transport bar's preset dropdown and choose Import product preset... in the Import section. A file chooser opens, filtered to .muClid, .muTant, .muToni and .muOn files. Choose one."
Bullet "The layers of the preset are laid into the free slots, in order, starting from the first empty slot. Each layer keeps its settings, name, mixer strip (level, pan, mute, sends and sidechain) and, for a Pattern layer, the tonal centre if you have no Pattern yet."
Bullet "Slots that already hold a layer are never touched. If the preset has more layers than there are free slots, nothing is imported and the status bar reads Needs n free slots, m free."
Bullet "Solo is never imported, so it cannot silence the layers already in mu-Tronic. A sidechain or Rumble Source that pointed at another layer of the preset follows that layer to its new slot."
Bullet "The preset's global effects, master settings, clips and layer colours are ignored. mu-Tronic keeps its own."
Bullet "On success the status bar reads Imported n layers from followed by the preset's name. If the file cannot be read, nothing is imported and the status bar says so."
P "Presets saved by an old version of mu-On that predates its variable layer count cannot be imported."

H2 "Performance Mode"
P "Performance mode turns mu-Tronic into a locked gig view. The screen shows what is playing, but you cannot change anything with the mouse or keyboard. A connected control surface switches presets and layers, and the screen follows it. A performance is a saved list of up to eight full presets, stored as a .muPerformance file in the Performances folder in your content folder."
H3 "The Performance Chooser"
P "Open the chooser from the Performances entry at the bottom of the transport bar's preset dropdown, or by clicking the Perf button (or pressing Ctrl+P) when no performance has been chosen yet. On the left is the list of saved performances; on the right are the eight places. Each place has a + Preset button (empty) or Replace, Up, Down and Remove buttons (filled). A preset whose file is missing shows a red lamp. New starts an empty performance; Load opens a .muPerformance file; Save stores it under a name; Rename and Delete do what they say. Use makes this performance the one that Performance mode plays."
H3 "Entering and Leaving"
P "Click the Perf button or press Ctrl+P. The button lights and reads LIVE, and the preset dropdown and New and Save are replaced by a step indicator with a row of eight lamps. Everything is locked, including the sidebar's page switch, the scene pads, the mixer and Settings, but they keep moving so that you can see what the surface is doing. To leave, press and hold the Perf button for one second. A plain click does nothing, so you cannot leave by accident."
Pic "Transport Bar in Performance mode: the Perf button lit and reading LIVE, the step indicator and its row of eight lamps." "performance-transport.png"

# ── 12. Settings ─────────────────────────────────────────────────────────────
H1 "12. Settings"
P "Click the gear icon to open Settings. Click Close to return."
P "General:"
Bullet "Audio, Master Vol  -  overall output level."
Bullet "Display, Size  -  Medium or Large window."
Bullet "Transport, Tempo and Time signature  -  the internal clock's tempo, and the time signature that the Position readout counts in."
Bullet "Clips, Auto-save clip edits  -  a tick box, ticked by default. Whether edits to a playing clip are saved into it (see Clips)."
Bullet "Updates, Check for updates  -  a tick box. When ticked, mu-Tronic asks the transwarp.me website once a day for the latest version number and shows an Update available link in the status bar when there is a newer one. It sends nothing about you. Untick to switch the check off."
P "MIDI:"
Bullet "MIDI Clock, Source  -  Internal, or MIDI In to follow an external MIDI clock. A Messages choice (Clock only, Transport only, Clock + Transport) and a Sync offset appear. They work as in the other mu apps."
Bullet "MIDI Program Change  -  buttons that open the tables mapping incoming program-change messages to presets."
P "At the foot of Settings, Contact Support opens the support page in your web browser. The Settings page also has a Send Feedback link (feedback@transwarp.me) beside Contact Support."
P "Bounce to WAV..., at the bottom right of the Settings page, records what you have built to a WAV file. Set Length (1 to 300 seconds, default 8), Tail (0 to 30 seconds, default 1: extra time at the end so delays and reverbs can ring out) and the sample rate (44100, 48000, 88200 or 96000 Hz; it starts at the rate the app is running at). Choose file... picks where it goes; the default is a file named after the loaded preset with _bounced.wav at the end, in the Bounces folder of the app's content folder. Click Bounce: the app renders from the start, the live transport pauses while it works, and a message tells you where the 24-bit file was saved."
P "Notes In is not in Settings: each Arp and Pattern layer has its own, in the layer header."

# ── 14. Connecting to mu-link ────────────────────────────────────────────────
H1 "13. Connecting to mu-link"
P "mu-link is a companion application from Transwarp Development Project: a local audio hub and master clock for the mu family. When mu-link is running, mu-Tronic connects to it automatically. Its audio is summed into mu-link's mix and its transport locks to mu-link's master clock."
H2 "How to Connect"
Bullet "Launch mu-link, then launch mu-Tronic, in either order. Within about a second the mu-Tronic title bar shows mu-link connected."
Bullet "mu-Tronic's audio plays through mu-link's output device, summed with any other connected mu apps."
Bullet "mu-link is the tempo master. Use mu-link's Play/Stop and tempo while connected."
Bullet "Quit mu-link and mu-Tronic reverts to its own audio device and internal transport, with no restart."
P "Because mu-Tronic holds up to sixteen layers itself, you often do not need mu-link at all. Use mu-link when you want to combine mu-Tronic with other apps or with outboard gear. See the mu-link User Manual for the full picture."

# ── 15. Tips and Workflow ────────────────────────────────────────────────────
H1 "14. Tips and Workflow"
Bullet "Starting out: add a Kick to slot 1 and a Bass to slot 2, press Play, and turn on a few steps."
Bullet "Rumble: add a Kick, then a Rumble, which listens to the Kick by default."
Bullet "Group the drums: send the Kick, Hat and Snare to Bus 1 and put a Compressor in Bus 1's Insert 1 to glue them."
Bullet "Pump the bass: in the Bass layer's channel strip, set the sidechain source to your Kick."
Bullet "Prepare variations: store clip 1 on every layer as your first section, change things, and store clip 2. Then use the Scene pads to switch the whole set at the next bar."
Bullet "Bring in an old idea: use Import product preset to pull a whole mu-Clid or mu-On preset into the free slots."
Bullet "Keep an eye on the CPU readout as you add layers."

# ── 16. Technical Specifications ─────────────────────────────────────────────
H1 "15. Technical Specifications"
Bullet "Format: Standalone (Windows). No VST3 or CLAP. Free to download and use with every feature; a one-off £30 licence removes the licence reminder."
Bullet "Layers: 16 slots on two pages of 8, starting empty"
Bullet "Layer types: Rhythm, Pattern, Arp, Phrase, Kick, Bass, Hat, Snare, Rumble, FM Perc, Chord"
Bullet "Mixer: 16 channel strips, 3 buses with 2 inserts each, Effect / Delay / Reverb returns, master with 2 inserts"
Bullet "Insert effects: 29 plus None, on every layer, bus and the master"
Bullet "Clips: 8 per layer (none for Rumble), with copy, cut, paste and auto-save; scenes 1 to 8"
Bullet "Modulators per layer: 8, plus a matrix view"
Bullet "Full preset format: .muTronic. Layer presets: .muRhythm, .muPattern, .muArp, .muPhrase, .muTrack (shared with the other apps)"
Bullet "Import: .muClid, .muTant, .muToni, .muOn full presets"
Bullet "Third-party libraries: JUCE, Signalsmith Reverb (MIT)"

# ── Save ──────────────────────────────────────────────────────────────────────
$outPath = "d:\Dev\mu\docs\mu-tronic\mu-Tronic User Manual.docx"
$doc.SaveAs([ref]$outPath, [ref]16)
$doc.Close()
$word.Quit()
[System.Runtime.InteropServices.Marshal]::ReleaseComObject($word) | Out-Null
Write-Host "Saved: $outPath"
