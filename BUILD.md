# Build and install, step by step

Every step is typed by hand, in the **devkitPro MSys2** terminal.
You need to have devkitPro for DSI installed on your computer and you have to own a copy of Undertale of Steam.

Windows paths are written `/c/...` in MSys2 (`C:\undertale-ds` → `/c/undertale-ds`).

## Step 0: Set up (once)

1. Buy and install Undertale (If you own and have the game already install go on the 2.).
2. Install [devkitPro](https://devkitpro.org/wiki/Getting_Started) with the **NDS Development** component.
3. Open **MSys2** (Start menu, devkitPro folder), then install the PC compiler:

```
pacman -S --needed gcc
```

4. To test: [melonDS](https://melonds.kuribo64.net/) (set to **DSi mode**, with an SD card enabled)(need the firmware, nand, etc ~ of a real console 
not included in repo), or a real DSi.

## Step 1: get the code

On MSys2 type this command to access to the director and list the items of this one (make sure to put the project in root of C:\ for MSys2 access):

```
cd /c/undertale-dsi-pages
ls
```

You should see: `BUILD.md  LICENSE  Makefile  README.md  docs  include  source  tools`.

## Step 2: build the engine (the ROM, without the game)

```
make
```

Result: a file `undertale-ds-pages.nds` (the name follows the folder name). It should
be a few MegaBytes: if it is over 20 MB, game data probably got into it, make sure to not share it.

```
ls -lh *.nds
```

This ROM contains **only code**. It can be published as is.

## Step 3: copy YOUR `data.win` from the copy of Undertale you OWN.

Create the folder that will go on the SD card (root of SD card), then copy the game file into it.
The path below is the Steam one, adapt it to yours:

```
cd /[your SD card letter]/
mkdir -p sd/undertale
cp "/c/Program Files (x86)/Steam/steamapps/common/Undertale/data.win" sd/undertale/
ls -lh sd/undertale/data.win
```
(sd/ is the folder that contains the folder undertale/, the term of sd is not used to define the SD card, the folder sd is on the root of the SD card)

The file is about 60 MB. (On Steam: right-click the game, *Manage*,
*Browse local files* to find the data.wim file.)

## Step 4: build the image conversion tool

The console is not fast enough to decompress the game's textures and images.
This small program converts them once, on the PC, on MSys2 type :

```
cd /c/undertale-dsi-pages (to be on the root of the Undertale DSI Pages
gcc -std=gnu2x -w -O2 -DENABLE_WAD16 -DUSE_FLOAT_REALS -iquote include -Itools -o tools/dstex tools/dstex.c source/data_win.c source/binary_reader.c source/log.c source/platform_log.c source/stb_ds.c -lm
```

What this command does: it builds `tools/dstex.c` with the engine's `data.win`
reader (`source/data_win.c` and its neighbors) to produce `tools/dstex`. If an
error appears, copy it into an issue.

## Step 5: convert the images with the tool

```
./tools/dstex sd/undertale/data.win sd/undertale/textures.bin
```

Some `Unknown chunk: ...` lines appear: this is normal (the tool skips
everything except images). You should then see
`Jeu : UNDERTALE | 26 pages de textures, 6550 images`, then
`Termine : 6550 images, 71.1 Mo` (the tool's messages are in French). It takes
one to two minutes. `textures.bin` contains images from the game: **never share it**.

## Step 6: copy to the SD card 

- **Real console**: copy the `sd/undertale` folder and the `undertale-ds.nds`
  file to the root of the SD card.
- **melonDS**: copy them into the folder synced with the SD card
  (*Config > Emu settings > DSi-mode*: tick *Enable DSi SD card* and
  *Sync SD to folder* with `C:/sd_dsi`, image size 1 GB or Maximum Size, *Read-only SD*
  unticked; DSi BIOS, firmware and NAND files are required; restart melonDS
  after any change), for example:

```
cp -r sd/undertale /c/sd_dsi/
cp undertale-ds.nds /c/sd_dsi/
```

The card must contain:

```
undertale/data.win
undertale/textures.bin
undertale-ds.nds
```

## Step 7: run

Open `undertale-ds.nds` in **DSi mode**. Check the bottom screen (messages are
in French):

| Line | Expected |
|---|---|
| `Mode DSi : ...` | `oui` (yes); otherwise only 4 MB of memory: the game will not fit |
| `Jeu : fat:/undertale/data.win` | the file was found on the SD card |
| `image N: ... Ko, ... ms` | memory used and time per frame |
| `textures: ... hits ...` | without `(PNG lent!)` ("slow PNG") |

A log is also written to `test2-debug.txt` at the folder sd/ on your SD card.

## Test in melonDS without an SD card

If melonDS cannot mount the SD card (`SD mount failed`), put both files inside
the ROM, **for your own testing only**:

```
mkdir -p nitrofiles
cp sd/undertale/data.win nitrofiles/
cp sd/undertale/textures.bin nitrofiles/
sed -i 's/^NITRO    :=.*/NITRO    := nitrofiles/' Makefile
make clean
make
```

The ROM is about 130 MB and shows `Jeu : nitro:/data.win`. **Never share it**:
it contains the game. Before any publication, set `NITRO :=` back to empty in
the `Makefile`. This mode does not work on a real console.

## Common problems

| Message | Likely cause |
|---|---|
| `data.win introuvable` ("data.win not found") | `undertale/data.win` is not at the root of the SD card |
| `(PNG lent!)` ("slow PNG") | `textures.bin` is missing, or was made from a different `data.win` |
| `SD mount failed` | melonDS is not providing an SD card: check step 6, delete `sd_dsi.bin` and restart, or use the no-SD test |
| `Mode DSi : NON` | ROM started in DS mode (4 MB) |
| red "Guru Meditation" screen | crash: note the `pc:` line and open an issue |

To find the source line of a crash:

```
$DEVKITARM/bin/arm-none-eabi-addr2line -f -i -e undertale-ds.elf PC_ADDRESS
```
