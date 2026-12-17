# Zederia 1.1.0 release notes

Zederia, a wavetable synthesizer for Windows (VST3, CLAP and a Standalone application) with a
local bridge for AI agents. Please report what does not work.

## Changes since 1.0.2

- **The clip player opens to full screen.** **Full screen** in the clip player's header shows it
  over the whole window below the header (the page, the modulation dock and the keyboard) with a
  large piano roll: an overview of the clip to move along and zoom with, bar numbers, a keyboard
  beside the rows that plays the key you click (Zederia's own keys, as under the dock, also in
  small beside the piano roll on the page), a scroll bar for the keys, a velocity lane under
  a splitter, a **Snap** menu and note names in the notes. **Exit full screen** or Esc comes
  back. The wheel scrolls the rows; with Shift, Ctrl and Alt it moves in time, zooms and sizes
  the rows.
- **A click adds a note.** In both piano rolls a click on empty space adds a note and a drag
  places it; the right button removes notes and Ctrl+drag selects. The arrow keys move the
  selected notes. A double-click still adds one note, and removes one it lands on.
- **Play and Stop, and a playhead to place, as in FL Studio.** The yellow line in the piano roll
  marks where Play starts; a click or a drag in the ruler moves it (on the Snap grid, anywhere with
  Alt), also while the clip plays. **Play** (large in full screen) plays the clip from it, and
  pressed again stops it with the line back where playing began, as FL Studio's Space does; Stop
  pressed again puts the line at the clip's start. **Alt**, pressed and let go on its own, plays
  and stops on the PLAY page (in a host, after a click in Zederia's window; the host still gets
  Alt).
- **The clip plays only from Play.** The clip player's power switch, its Transport and Key
  triggers and Latch are gone: the host's transport and notes never start the clip, and the keys
  always play the sound. A preset that used them loads, and its clip plays from Play.
- **One transport at a time.** While the host's transport plays, Play and Alt do not start the
  clip (Zederia says so), and the host starting stops the clip. While the clip plays, Space stops
  it and does not reach the host, so a Space pressed by mistake does not start FL Studio as well.
- **Copy, cut, paste and duplicate notes.** In the piano roll Ctrl+C copies the selected notes
  (all of them when none is selected), Ctrl+X cuts them, Ctrl+V pastes them at the playhead, and
  Ctrl+B duplicates the selection a bar on; full screen has **Copy notes** and **Paste notes**.
  Notes travel between slots and between the Zederias in one host. In a host the piano roll's
  keys work from a click in it; Space stays the host's, but for stopping a playing clip.
- **Ctrl+Z in the piano roll inside FL Studio.** After a click in the clip player's piano roll,
  Ctrl+Z undoes the note edit and Ctrl+Shift+Z or Ctrl+Y redoes it, as in the Standalone. FL
  Studio took these keys for its own undo before, so the notes stayed as they were.
- **The clip's length follows its notes.** Notes past the end make it longer, and when the last
  notes go it gets shorter again, but not below the length set in **Bars** (or brought by its MIDI
  file), so rests at the end of a loop stay.
- **A clip's own BPM and length.** **BPM** and **Bars** set the clip's tempo and length, and the
  BPM goes out with the MIDI file. In the Standalone the clip now plays at its own BPM (it played
  at 120), and the factory clips carry the tempo they were written at.
  In a host, the new **Sync** switch (on by default) follows the host's tempo; switch it off to
  play the clip at its own.
- **Copy to DAW** puts the clip in the host: in FL Studio into the piano roll of Zederia's own
  channel, which it opens or turns to (FL adds the notes to the pattern it shows), and on the
  clipboard everywhere, as a MIDI file to paste into a host that takes pasted files, or into a
  folder. **Drag to host** works in every host. A build before the final 1.1.0 could crash FL
  Studio here (FL handles its messages while it takes the notes, and Zederia's timer ran the
  paste again inside itself); the paste now runs once, out of the timer.
- **Copy clip** puts the clip on the clipboard for **Paste clip** (another slot, another Zederia),
  and in FL Studio **Ctrl+V** in the piano roll pastes its notes while Zederia's window is open.
  The clipboard also holds the notes as a Standard MIDI File, FL's MIDI clipboard.
- **Note names as FL Studio writes them.** Inside FL Studio, Zederia's piano rolls and keyboard
  call middle C (MIDI note 60) C5, as FL Studio's piano roll does, so a C8 in Zederia is a C8 in
  FL's piano roll after Copy to DAW, Copy clip or Drag to host. Zederia called middle C C4 before:
  a C7 there came into FL as C8. It was always the same note (the same MIDI note, sounding the
  same); only the names differed. In Ableton Live, Bitwig Studio, Cubase, Nuendo, Studio One and
  Logic Zederia names it C3 as they do by default; in the Standalone and other hosts, and for
  agents, middle C stays C4.
- **Your files in one folder.** The presets you save, the agents' presets and renders, and every
  other file of yours now go to `Documents\Zederia` in Windows' Documents folder, which is
  `OneDrive\Documents` while OneDrive keeps your Documents: the folder the installer copies the
  factory presets to and the file dialogs open in. Until now they went to
  `%USERPROFILE%\Documents\Zederia` (`C:\Users\<you>\Documents\Zederia`), another folder once
  OneDrive keeps Documents. The first start of 1.1.0 (the plug-in, the Standalone or
  `zederia-mcp`) moves what that folder holds into the one used now, and the default preset and
  the recent presets follow; a file never replaces another of the same name there, and such a file
  stays where it was.
- **No Default size in the preferences.** A new window opens at 100 % (smaller when the screen
  needs it), and each instance keeps the size you give it with the host's window corner or the
  command palette's Size items.
- **Menus stay open in FL Studio.** Inside FL Studio the dropdowns (Quality, the filter types, an
  effect's mode or filter) and the right-click menus (an effect in the chain, a control) closed
  as soon as they opened: Zederia handed the keyboard back to FL from under the open menu, which
  closes it. It now waits until the menu or dialog has closed, and while one is open Up and Down
  no longer switch the preset behind it.
- While a clip plays, the piano roll redraws only a narrow strip around its playhead; nothing is
  redrawn while it is stopped.
- A clip in a preset may carry `"min_bars"`, the length set for it. The parameters `clip.on`,
  `clip.trigger` and `clip.latch` are retired: they stay so older presets load, do nothing, and
  no longer show to the host or to agents.

## What is in it

- The instrument: three wavetable or classic oscillators with warps and unison, a Sub and a
  Texture player, two filters per voice (70 types), four envelopes, eight LFOs, two random
  generators, eight macros, a 64-route modulation matrix, thirteen effects in three lanes, an
  arpeggiator, chord tools and a clip player. See [MANUAL.md](MANUAL.md).
- Factory content: 184 presets (808, Arp, Bass, FX, Keys, Lead, Pad, Pluck and Synth, and the
  Default preset a new instance starts with), 62 wavetables, 21 textures, 24 LFO shapes, 16
  clips, 12 effect racks and 8 single-effect presets. Every preset passed the content check:
  it loads, plays its audition phrase without clipping or silence, and stays within the CPU
  budget.
- Agent tools: `zederia-mcp` (26 tools over the Model Context Protocol, revisions 2026-07-28,
  2025-11-25 and 2025-06-18, on standard input and output or loopback HTTP) and `zederia-cli`.
  See [AGENT_GUIDE.md](AGENT_GUIDE.md).

## System requirements

Windows 10 or 11, 64-bit, on an x64 processor (AVX2 is used when present). A VST3 or CLAP host,
or the Standalone. About 90 MB of disk space.

## Installing

1. Download `ZederiaSetup-1.1.0.exe`. A browser may say that it is not commonly downloaded:
   choose to keep it.
2. Run it. **The installer is not code-signed** (signing needs a certificate that has not been
   bought for this release), so Windows Defender SmartScreen may stop it first with a blue
   window, **"Windows protected your PC"**: "Microsoft Defender SmartScreen prevented an
   unrecognized app from starting. Running this app might put your PC at risk." To continue,
   click **More info**: the window then shows the app's name (`ZederiaSetup-1.1.0.exe`) and
   **Publisher: Unknown publisher**. Click **Run anyway**.
3. Windows then asks for administrator rights ("Do you want to allow this app from an unknown
   publisher to make changes to your device?"). Click **Yes**. This is the only time the
   installer needs them.
4. Follow the pages: welcome, the licence (GNU AGPL v3), the parts to install (VST3, CLAP,
   Standalone, agent tools; the factory content is always installed), and Install.

Before running an unsigned installer, check that it is the file that was published: in
PowerShell, `Get-FileHash .\ZederiaSetup-1.1.0.exe -Algorithm SHA256` must print the
SHA-256 value published beside the download. If **Smart App Control** is on (Windows 11), it
blocks unsigned installers with no Run anyway button; the installer cannot be run while it is
on.

What goes where:

| Part | Folder |
|---|---|
| VST3 plug-in | `C:\Program Files\Common Files\VST3\Zederia.vst3` |
| CLAP plug-in | `C:\Program Files\Common Files\CLAP\Zederia.clap` |
| Standalone, `zederia-mcp`, `zederia-cli`, documents | `C:\Program Files\Zederia` |
| Factory content | `%PROGRAMDATA%\Zederia\Factory` |
| A copy of the factory presets, for the user who installs | `Documents\Zederia\Presets` |
| Your presets and files (made when first used) | `Documents\Zederia` |

Hosts find the plug-ins in these standard folders. If FL Studio does not list Zederia yet,
choose **ADD > Refresh plugin list (fast scan)** once; Zederia then appears in the ADD menu and
the plug-in database under its own name.

## Upgrading and uninstalling

- **Upgrading**: run the new installer over the old version. It removes the files the earlier
  version installed (plug-ins, programs, factory content) before installing, so no stale files
  stay, and keeps your own files.
- **Uninstalling**: **Settings > Apps > Installed apps > Zederia > Uninstall** (or Apps &
  features on Windows 10). It removes everything the installer put on the computer, including
  the Start menu entry and its registry key. It keeps `Documents\Zederia` (your presets,
  wavetables, clips, renders and packs), your settings and the agent permissions in
  `%APPDATA%\Zederia`, and `%LOCALAPPDATA%\Zederia`. Delete those folders yourself to remove
  every trace.
- **A development install** (`scripts\install-dev.ps1` from the source tree) puts a second copy
  of the plug-ins in the per-user folders `%LOCALAPPDATA%\Programs\Common\VST3` and `CLAP`;
  hosts that scan both list Zederia twice. Remove it with `scripts\install-dev.ps1 -Uninstall`.
  The installer says so when it finds one. While the machine-wide factory folder exists, it is
  used instead of the development install's per-user one.

## Known issues

- The installer and the programs are not code-signed (see Installing).
- Hosts checked for 1.0.0-rc1: FL Studio 2026 (26.1.1) with the installed VST3 (loading,
  playing, two instances at once, automating a parameter, saving and reopening a project,
  rendering it) and the Standalone (loading, playing, the factory library, the agent link).
  The CLAP plug-in passed its validator but was not loaded in a host, and no other host was
  tried.
- The clip player's full screen, its transport and playhead, the copy buttons and the note
  shortcuts are new in 1.1.0, checked by the automated tests and offscreen pictures of the window.
  In FL Studio 2026 (26.1.1) with the installed VST3, Copy to DAW and Copy clip with Ctrl+V put the
  whole clip in the piano roll from bar 1 with its velocities, and FL's Ctrl+Z took it out again;
  how FL selects a plug-in's channel on a click in its window and turns the piano roll to it with
  F7 was tried there by hand too. Ctrl+V in FL's piano roll needs Zederia's window open, and pastes
  into the channel the piano roll shows. In other hosts Copy to DAW pastes only where a host or a
  folder takes pasted files. The fix for the crash on Copy to DAW, one transport at a time and
  Space stopping the clip were checked by the automated tests (with a stand-in for FL Studio that
  handles its messages while it takes the notes, as FL does), not yet in FL Studio itself.
- Nobody has listened to every factory preset in a host; the content check measures them.
- In a host, the computer keys play only while Zederia's window has the keyboard focus, and some
  hosts take letters for their own typing keyboard first.
- The undo history is not saved with the host project.
- Texture samples are not embedded in presets; a preset that uses your own sample needs the file.
- MPE: only the lower zone is handled, and the play features send their notes on channel 1.
- The envelope follower's side-chain source hears silence in a host (there is no side-chain bus
  yet).
- File paths with characters outside the system's code page are not handled for tables,
  textures, tunings and program lists.
- The live link for agents works on Windows only, through named pipes that only the current user
  can open.

## Source code and licence

Zederia is free software: you can redistribute it and modify it under the terms of the GNU
Affero General Public License as published by the Free Software Foundation, version 3 or (at
your option) any later version. It comes with no warranty. The licence is in `LICENSE.txt`
beside the programs, and the third-party components (JUCE, the VST3 SDK, the CLAP SDK and its
JUCE extensions, nlohmann/json, cpp-httplib, and the Inno Setup setup program) are listed with
their licences in `NOTICE.txt`.

The complete corresponding source code of this release is the Zederia source tree at the tag
`v1.1.0`. Whoever passes this installer on must also offer that source, as the licence's
section 6 requires.
