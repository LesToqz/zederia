# Zederia 1.1.5 release notes

Zederia, a wavetable synthesizer for Windows (VST3, CLAP and a Standalone application) with a
local bridge for AI agents. Please report what does not work.

## Changes since 1.1.4

This version fixes everything else that a round of testing by hand had found in 1.1.3. (1.1.4 fixed what
could lose or change your work.)

- **Zederia knows which preset is open** after undo, redo, **History**, A/B, a MIDI program change and
  opening a project again. The sound was right before, but the dot marked an unchanged preset as changed,
  and the preset arrows went on from another one. In projects saved with an earlier version the preset is
  found by its name.
- **Default author is used.** A preset saved under a new name is by the Default author of the preferences,
  belongs to the pack whose folder it goes to, and takes no description from a factory preset.
- **Windows that ask for a name** (Save preset, Save table, New folder, Rename macro) take what you type at
  once. Enter takes the name and Escape closes the window, inside a host too, where both did nothing while
  you were typing.
- **Very short notes end** with the arpeggiator, chord memory, scale lock or strum on. They could hang until
  **All notes off**. `zederia-cli render` also ends a MIDI file's note that has no length.
- **Audition in the import wizard stays out of the History.** Going back after **Left to Osc 1, right to
  Osc 2** brings back the table Osc 1 had.
- **Lock rack** on the FX page shows a lock that was set in the menu. The button looked open, and a click on
  it then unlocked the rack.
- **Move to folder refuses a folder outside** `Documents\Zederia\Presets`, where the library would lose sight
  of the preset. Add tag, Remove tag and Move to folder say that factory presets stay as they are.
- **Exporting each frame as a single-cycle file** asks before it replaces files of those names.
- **Replace with** on the FX page is one step to undo, and the right-click menu of an effect in the chain has
  its presets.
- The menus of the TABLE page open at their buttons, no box covers a button in the import wizard any more,
  the texts name what is really there, and the links of the installed README lead somewhere.

**Coming from an older version**: 1.1.1 to 1.1.4 offer 1.1.5 themselves, within a day; from 1.1.2 on, a
click on the icon beside the menu looks at once. 1.1.0 and older do not look for updates: install
1.1.5 by hand, once.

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
- Agent tools: `zederia-mcp` (28 tools over the Model Context Protocol, revisions 2026-07-28,
  2025-11-25 and 2025-06-18, on standard input and output or loopback HTTP) and `zederia-cli`.
  See [AGENT_GUIDE.md](AGENT_GUIDE.md).

## System requirements

Windows 10 or 11, 64-bit, on an x64 processor (AVX2 is used when present). A VST3 or CLAP host,
or the Standalone. About 90 MB of disk space.

## Installing

1. Download `ZederiaSetup-1.1.5.exe`. A browser may say that it is not commonly downloaded:
   choose to keep it.
2. Run it. **The installer is not code-signed** (signing needs a certificate that has not been
   bought for this release), so Windows Defender SmartScreen may stop it first with a blue
   window, **"Windows protected your PC"**: "Microsoft Defender SmartScreen prevented an
   unrecognized app from starting. Running this app might put your PC at risk." To continue,
   click **More info**: the window then shows the app's name (`ZederiaSetup-1.1.5.exe`) and
   **Publisher: Unknown publisher**. Click **Run anyway**.
3. Windows then asks for administrator rights ("Do you want to allow this app from an unknown
   publisher to make changes to your device?"). Click **Yes**. This is the only time the
   installer needs them.
4. Follow the pages: welcome, the licence (GNU AGPL v3), the parts to install (VST3, CLAP,
   Standalone, agent tools; the factory content is always installed), and Install.

Before running an unsigned installer, check that it is the file that was published: in
PowerShell, `Get-FileHash .\ZederiaSetup-1.1.5.exe -Algorithm SHA256` must print the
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

- **Upgrading**: from 1.1.1 on, click the update icon in Zederia's top bar when it lights up. From
  1.1.0 or older run the new installer over the old version yourself. Either
  way it removes the files the earlier version installed (plug-ins, programs, factory content)
  before installing, so no stale files stay, and keeps your own files.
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
- Hosts checked: FL Studio 2026 (26.1.1) with the installed VST3 (loading, playing, two instances at
  once, automating a parameter, saving and reopening a project, rendering it, the clip player and its
  markers, notes to and from FL's piano roll), and the Standalone (loading, playing, the factory
  library, the agent link). The changes in 1.1.4 and 1.1.5 were tried in FL Studio with the CLAP
  plug-in; the VST3 has the same code. No other host was tried.
- The update from inside Zederia was followed to its end once, from 1.1.2 to 1.1.3 with the Standalone.
  In FL Studio it was tried as the CLAP plug-in, up to the installer's window; from the VST3 plug-in it
  has not been tried yet.
- Copy to DAW and Ctrl+V in FL Studio's piano roll were tried in FL Studio 2026 at its scaling of 100
  and 150 %. Another version or theme may draw the import window differently; it then stays open for
  you to answer: switch on **Blend with existing data** in it, which keeps the notes that are there,
  and press **Accept**. The same clip pasted twice is there twice. Ctrl+V needs Zederia's window open,
  and pastes into the channel the piano roll shows. **Drag to host** is FL's own import, which replaces
  the notes of the pattern. In other hosts Copy to DAW pastes only where a host or a folder takes
  pasted files.
- When you close FL Studio while a window of Zederia's (such as Save preset) is open and switch to another
  program and back, FL's question about saving can lie behind that window. A click on FL's empty
  background brings it to the front.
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
`v1.1.5`. Whoever passes this installer on must also offer that source, as the licence's
section 6 requires.
