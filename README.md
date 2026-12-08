# Undertale on DSi (prototype)

An attempt to run **the real Undertale** on the Nintendo DSi, by executing its
original `data.win` with a GameMaker-compatible engine.

**Status:** prototype. The intro shows in melonDS Emulator (Not Playable). Nothing has been tested on
a real Nintendo DSI console: memory (16 MB ) and speed remain the hardest passthrough. Music is still
not supported.
Project for Nintendo DSI, i am not about to test any versions for the original Nintendo DS because of the lack of memory (RAM 4 MB, VRAM 656KB, WRAM 96KB (64KB for Arm7 and 32KB for shared Arm7 and Arm9).

## What this repository contains, and does not contain

- Contains: reprogrammed engine code based on Butterscotch (under AGPL-3.0 License) and the image/textures conversion tool.
- Contains **no game file**: no `data.win`, no images, no sounds. Each player
  must own Undertale on Steam so the can follow [BUILD.md](BUILD.md) and build their own copy. Never
  publish `data.win`, `textures.bin` or a ROM that contains them.
- Unofficial project, not made by the creator of Undertale.

## Licenses

- The engine is derived from [Butterscotch](https://github.com/ButterscotchRunner/Butterscotch),
  under **AGPL-3.0** (see `LICENSE`): if you distribute this project, publish
  its source code under the same license.
- `miniz` (MIT) and `stb_image` (public domain / MIT) are included with their
  own licenses. Check them before any redistribution: this is not legal advice.

## Build your own version

Check [BUILD.md](BUILD.md): Contains 7 steps, all typed by hand. Messages shown on the
console screen are in French and English (if you translate via Google Translation System or your browser's translation tool).

## Documentation site

The `docs/` folder contains a web version of `BUILD.md`, free and open-source for evryone (GitHub Pages:
Settings > Pages > branch `main`, folder `/docs`).

## Warning

This project contains AI code, assisted by Claude Sonnet 5.5 Medium and ChatGPT 6 Luna, for this project you must own your own
legit copy of Undertale (found on Steam), any issue piracy because of suspicous "Undertale Free copies"
is in any case not my fault, all of this project is safe and cannot contain any viruses that can break your Nintendo DSI or computer.

This code is licensed from AGPL-3.0 and MIT

MoonstrProg ~ 2026 @ Undertale DSI Open-Source Project
Not affiliated with Toby Fox or Undertale