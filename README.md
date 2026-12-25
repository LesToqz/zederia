<p align="center">
  <a href="https://lestoqz.github.io/zederia/assets/video/zederia-promo-1440p60.mp4"><img src="website/assets/img/zederia-promo.webp" alt="Highlights of the Zederia video: the synth, Claude Code writing a song preset and its clips, the AGENT page's log, Copy to DAW, and the song playing in FL Studio"></a>
</p>

<p align="center"><a href="https://lestoqz.github.io/zederia/assets/video/zederia-promo-1440p60.mp4"><b>Watch the full video</b></a> (1 minute, with sound)</p>

<h1 align="center">Zederia</h1>

<p align="center">
  <b>Download</b>: <a href="https://github.com/LesToqz/zederia/releases/download/v1.1.5/ZederiaSetup-1.1.5.exe">ZederiaSetup-1.1.5.exe</a>
  &nbsp;|&nbsp;
  <b>Website</b>: <a href="https://lestoqz.github.io/zederia/">lestoqz.github.io/zederia</a>
  &nbsp;|&nbsp;
  <b>User manual</b>: <a href="docs/MANUAL.md">docs/MANUAL.md</a>
</p>

<p align="center">Zederia 1.1.5 · <a href="https://github.com/LesToqz/zederia/releases/tag/v1.1.5">Release notes</a> · <a href="https://github.com/LesToqz/zederia/releases">All versions</a></p>

> [!WARNING]
> **Not code-signed.** Windows may say "Windows protected your PC": click **More info**, then **Run anyway**.
> [Learn more](https://lestoqz.github.io/zederia/download.html#not-signed): why Windows shows this, and how to check the file.

<h3 align="center">A wavetable synthesizer for Windows, with a bridge for AI agents</h3>

<p align="center"><b>VST3 · CLAP · Standalone · MCP server for Claude Code, Codex and Antigravity</b></p>

<p align="center">Design sounds yourself, or let an AI agent shape the patch, write clips and render audio with you.</p>

## What is in it

- Three wavetable oscillators (up to 256 frames, five morph modes, two warp slots, 16-voice
  unison) or a low-cost classic engine, a Sub and a Texture sample player.
- Two filters per voice with 70 types in 16 families, serial to parallel.
- Four envelopes, eight drawn LFOs, two random generators, eight macros and a 64-route
  modulation matrix: drag a source onto any control.
- Three effect lanes of up to eight effects each, from thirteen effects.
- An arpeggiator with a step lane, chord memory, scale lock, strum, and a clip player with a
  full-screen piano roll and Copy to DAW (straight into FL Studio's piano roll).
- A wavetable workshop: draw, import audio or images, process, morph, sort and resynthesize.
- Factory content: 184 presets, 62 wavetables, 21 textures, 24 LFO shapes, 16 clips and 20
  effect rack presets.
- `zederia-mcp`, a Model Context Protocol server for AI agents, and `zederia-cli` for
  rendering, analysis and the wavetable toolkit.

## Install

Run `ZederiaSetup-<version>.exe` (administrator rights once). It puts the plug-ins in the
standard folders under `C:\Program Files\Common Files`, the Standalone and the tools in
`C:\Program Files\Zederia` and the factory content in `%PROGRAMDATA%\Zederia\Factory`, with a
copy of the factory presets in `Documents\Zederia\Presets`. The
installer is not code-signed; [docs/RELEASE_NOTES.md](docs/RELEASE_NOTES.md) says what Windows
shows and how to continue.

**Updates.** Zederia asks GitHub (`api.github.com`) for the newest version at most once a day, and
whenever you click the update icon in its top bar. The icon lights up when there is a newer one;
Zederia then downloads the installer, checks it and starts it when you say so. Switch the daily
check off with **Updates** in the preferences. Without an internet connection everything else works
the same. Versions before 1.1.1 do not look for updates: install the newest by hand once.

## Documents

- [docs/MANUAL.md](docs/MANUAL.md): the manual, page by page.
- [docs/AGENT_GUIDE.md](docs/AGENT_GUIDE.md): the guide for AI agents, with a cookbook.
- [docs/RELEASE_NOTES.md](docs/RELEASE_NOTES.md): this release, installing and known issues.
- [docs/PARAMETERS.md](docs/PARAMETERS.md): every parameter (generated).
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/STATUS.md](docs/STATUS.md),
  [docs/ENVIRONMENT.md](docs/ENVIRONMENT.md) and [BUILD.md](BUILD.md): for development.

## Build from source

Windows 11 with Visual Studio 2022 Build Tools (MSVC v143), CMake and Ninja; dependencies are
fetched at pinned versions ([docs/ENVIRONMENT.md](docs/ENVIRONMENT.md)).

```powershell
scripts\build.ps1                  # Release build in build\release
scripts\test.ps1                   # build and run every test
scripts\install-dev.ps1            # per-user development install (no administrator rights)
scripts\package.ps1                # the installer, with Inno Setup 7
```

## Licence

Zederia is free software under the GNU Affero General Public License, version 3 or later
([LICENSE](LICENSE)). Third-party components and their licences are listed in [NOTICE](NOTICE).
