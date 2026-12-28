# arqPSX

A PlayStation emulator for ARM and x86 handhelds and desktops. It aims for Mednafen's accuracy at a
speed that suits low-end ARM devices. Work in progress.

It has three modes: Fast (the default, timing like PCSX-ReARMed's), Balanced (like SwanStation's) and
Exact (Mednafen's). The CPU runs in an interpreter or, on x86-64 and AArch64, a recompiler. The
picture comes from the software renderer, at up to 4 times the resolution, or from the GPU renderer,
on Vulkan or OpenGL, at up to 8 times. Upscaled, they draw the picture only; the emulation's VRAM stays
the software renderer's, at the console's resolution. The software renderer upscaled can show each
picture one frame late (One Frame Late), drawing it while the next frame runs.

## What comes from where

- The GPU, GTE, CD-ROM controller, SPU, MDEC, timers and the controller and memory card protocols
  are C ports of Mednafen 1.32.1's PS1 module (GPL-2.0-or-later), with its notices kept.
- The open BIOS (`bios/`, built into the core) is arqPSX's own, written from public hardware
  documentation and from what games do with a console's BIOS, taking notes from PCSX-Redux's
  OpenBIOS (MIT; its notice is kept in the files that follow it). Its kanji font is the Shinonome
  font (public domain) as OpenBIOS ships it, in `bios/font`. Its intro's logo is set in Chakra Petch
  (SIL Open Font License 1.1), from the arqulators submodule; Fast Boot skips the intro.
- The CPU, bus, DMA, scheduler and disc reader (.cue/.bin, .chd with its recorded subchannel,
  CloneCD .ccd (after Mednafen's), unencrypted PSP .pbp (after Beetle PSX's, with PSXPackager's
  track addresses), .ecm (after unecm), Alcohol 120% .mds/.mdf (after libmirage's), .m3u, with
  LibCrypt .sbi and .ppf patches beside them) are arqPSX's own. CPU timing follows Mednafen's model.
- Where hardware tests ([ps1-tests](https://github.com/JaCzekanski/ps1-tests)) show Mednafen
  differs from a real console, arqPSX follows the hardware.
- PGXP (precise geometry for the GPU renderer) is Beetle PSX's `pgxp/` (by iCatButler and the Beetle
  PSX team, GPL-2.0-or-later) in `src/pgxp`, with its GTE, CPU and GPU hooks ported from Beetle PSX.
- Discs and archives are read with Arqulators' disc and archive code (from the `arqulators` submodule;
  `disc.h`, `archive.h`), with libchdr (BSD-3-Clause) for CHDs and its miniz (MIT) for PBP blocks.
- The GLES context code (`src/gles.c`) comes from arqN64.
- The GPU renderer (`src/glr.c`) draws with Arqulators' gfx, from the `arqulators` submodule, on Vulkan
  or OpenGL. Its shaders (`src/shaders`) are compiled as it builds with glslang (Khronos; licenses in
  `arqulators/deps/glslang`), and turned into GLSL for OpenGL with SPIRV-Cross (Apache-2.0). The
  Vulkan headers in `arqulators/deps/vulkan` are Apache-2.0 OR MIT, and gfx's memory comes from AMD's
  Vulkan Memory Allocator (MIT).

## Arcade boards

Konami's System 573 runs, with its CD drive, security cartridges, flash cards, digital sound board and
dance stage. The board was worked out from MAME's descriptions of the hardware and is arqPSX's own code;
its MP3 decoder is dr_mp3 (public domain or MIT-0). It takes MAME's sets: the set's zip with, for a game on disc, the
CHD in a folder of the set's name beside it, and the parent's zip where the set needs it. `sys573.zip` (the
board's BIOS) goes beside them or in the system folder, as does `k573_dio.zip` for games with the digital
sound board. Open the zip with the arqPSX Archives core (RetroArch unpacks zips for the other), or the
CHD with either.

A game on disc installs itself into the board's flash the first time, for some minutes. Press the test
switch when it asks, and Restart when it says to turn the power off. The install and the machine's
settings are kept in the save folder (`<set>.flash`, `<set>.nv`). A few games ask for the test switch
once more after installing.

Some games install from one disc and run from another. The next one goes in by itself at the Restart after
installing, and RetroArch's Disc Control menu changes discs too. On cabinets with a memory card reader, its two
slots are the core's two memory cards.

Namco's System 11 runs too, from the set's zip (and its parent's, where the set needs it), with `namcoc76.zip`,
the program inside its sound processor, beside it or in the system folder. That processor and the sound
chip are Arqulators' shared ones, after MAME's; the rest is arqPSX's own, from MAME's descriptions. The operator's
settings and scores are kept in `<set>.nv`. The wheel is the left stick, the pedal R2 and the brake L2; a light gun aims,
or the left stick in its place. In `fambowl` button 2 rolls the ball: the left stick aims it (up to 100 mm either side of
the middle) and sets its speed (up for faster), and the right stick curves it. When it asks for the ball back, roll it in. Two
coins start a game; the D-pad picks and button 1 decides. Its lane board's program runs too (`fb1_spr0.ic5` in the set, which
MAME has as the sound program: the two are the other way round); the lane, its sensors and the ball return are arqPSX's own,
from where the board's sums put the sensors.

Namco's System 12 runs from the set's zip (and its parent's, where the set needs it), and keeps its settings the
same way. Its H8/3002 and sound chip are Arqulators' shared ones, after MAME's; the rest is arqPSX's own. The brake is
L2; the sniper games' rifle aims as a light gun does, with the sensor at its scope on a button. The kart game runs
as a cabinet by itself. `truckk` and `ujlnow` have a board with a CD-ROM drive, whose CHD goes in a folder of the set's name beside the
zip; `truckk` shows colour bars for half a minute while it tries its controls. `technodr` and `aplarail` have their controls on a serial line: the
first is a wheel, a pedal (R2) and a brake (L2), the second a lever, the left stick, pulled towards you to go. Two early versions,
`tektagtja3` and `tektagtjb`, stop as they start.

Sony's ZN-1 and ZN-2 boards run with Tecmo's, Capcom's, Taito's, Raizing's, Atlus's, Video System's, Acclaim's and Atari's ROM boards, from the set's zip with its parent's
and its board's BIOS set (`coh1002m`, `coh1000c`, `coh3002c`, `coh1000t`, `coh1002e`, `coh1001l`, `coh1002v`, `coh1000a` or `coh1000w`), where the security chips' keys are. Capcom's have
their own sound (Arqulators' shared Z80 and QSound, after ares's and MAME's): put `qsound.zip` beside them or in the system folder for its wide sound; without it a plainer
stand-in is used. Some of Taito's start in their test menu the first
time, as their settings are empty: choose EXIT there, and wait for the board to restart. Acclaim's `jdredd` and Atari's
`primrag2` run from a hard disk: put its `.chd` in a folder with the set's name beside the zip. What they write to it goes to the settings' file, not
to the disk's. The first time, `jdredd` says its settings can't be read: press START.
It is played with light guns, and reloads with a shot beside the screen (or a gun's Reload button). `nbajamex` runs from its ROMs, with its own sound board. `bam2` and `beastrzrb` aren't there yet.

Taito's G-NET runs from its card: open the CHD in the folder with the set's name, with `coh3002t.zip` (or `coh1002t.zip` for the oldest) beside
that folder or in the system folder. The first time, the game copies itself from the card into the board's flash, for a minute or two; that's kept
in `<set>.flash`, and the settings in `<set>.nv`. The board and its flash are arqPSX's own, from MAME's descriptions; the sound board's chips are
Arqulators' shared ones, after MAME's. The wheel is the left stick, its trigger R2 (and L2 the other way), and a handle is its player's left stick. The first time, the two games with
a wheel ask for its range: press Start, move the wheel and the trigger as far as they go both ways, press Start twice, and choose EXIT
with the wheel.
A mahjong cabinet's panel is on the keyboard (A to N, Left Ctrl for Kan, Left Alt for Pon, Space for Chi, Left Shift for Reach, Z for Ron), and on
the pad: left and right go along the keys, B presses the one shown, A is Ron, Y Chi, X Pon, L Kan and R Reach.

Konami's Twinkle runs from the set's zip with, in a folder of the set's name beside it, the CHDs of its program's CD-ROM
and of its sound board's hard disk (a clone takes its parent's disk from the parent's folder); a set with no zip of its own is opened
by its CHD. `gq863.zip`, the board's BIOS, goes beside them or in the system folder. The keys are the buttons, and the turntable is
the D-pad's left and right or the left stick; VEFX is R2 and Effect L3. The first time, press Start when it offers
BACKUP CLEAR; the oldest sets have that in their test menu (R3), where key 6 chooses and key 7 leaves.
The 68000 is Arqulators' shared one, after ares's; the rest is arqPSX's own, from MAME's descriptions. The film that an
external DVD player showed behind the picture isn't there.

Konami's GV runs from the set's zip with, in a folder of the set's name beside it, its CD-ROM's CHD. `konamigv.zip`, the board's BIOS, goes beside
them or in the system folder. The settings are kept in `<set>.nv`. `simpbowl` and `btchamp` have flash to fill the first time: hold the
test switch (R3) from the start until the game says it's writing, and let it finish; that's kept in `<set>.flash`. Their trackballs are the left stick or a mouse. `kdeadeye`
is played with light guns or the left stick, and reloads with a shot beside the screen, a gun's Reload button or the pad's A. The `tmosh` games
feel the player's pulse and sweat: the pulse is 80 beats a minute, L2 slows it to 50 and R2 takes it to 150, and pushing the right stick up sweats. What their printer would
print isn't shown. The board is arqPSX's own, from MAME's descriptions.

Konami's GQ is one game, `cryptklr`: the set's zip with, in a folder of the set's name beside it, its hard disk's CHD. Up to three play, with light guns or
the left stick, and Reload is a button. The first time, hold the test switch (R3) from the start until the game says RELEASE TEST SW, about a minute, which fills
its settings; they're kept in `<set>.nv`, and what it writes to its disk in `<set>.flash`. Its sound board's chips are Arqulators' shared ones, after ares's and MAME's; the rest is
arqPSX's own, from MAME's descriptions.

Namco's System 10 runs from the set's zip, and its settings are kept in `<set>.nv`. The two `gahaha` games have two sticks for each player: the pad's.
`ptblank3` and `gunbalina` are played with light guns or the left stick, and `g13jnr`'s rifle with either, too; its Scope Sensor button is
for taking the eye off the scope. In `ippo` and `ippo2` three buttons punch the pad hard, medium or light once it stands up, and the D-pad's
left and right are the cabinet's Select button. In `kd2001` the same three buttons punch its pad once the motor has brought it to
the front: about 200, 130 and 70 kg. Its motor board's program runs too (`kd11-dr0-ic10.bin` in the set); the pad it moves, how far it goes
and where its sensors are, are arqPSX's own, made to fit what the game checks. `nflclsfb` is for up to four, each with a trackball: the left stick, a mouse or the D-pad;
L, R and Y pick teams and plays. The drum games (`taiko2` to `taiko6`, `taikort`) need their disc's CHD in a folder of the set's name beside the zip;
their songs stream from it. Buttons 1 to 4 are a drum's right rim, right surface, left surface and left rim (player 2 has a drum of its own); a hit starts a
game once it has its credits. As in MAME, the right rim's button is also the test menu's Enter. A first start takes about two minutes before the title.
The games with music in MP3 (`g13jnr`, `nicetsuk` and `squizchs`) have their second processor and decoder. How the games are
scrambled is after MAME's BSD-licensed code (by Andreas Naive, smf and windyfairy), its keys included; the keys of `slotouji`, `gegemdb`
and `kd2001`, which MAME doesn't have, are arqPSX's own, found from the games' own data. The rest is arqPSX's own, from MAME's
descriptions, with Arqulators' shared TLCS-900 and H8. What doesn't play there: `sekaikha` (a bad dump), and the `medalnt` sets, which are one player's place at a machine whose centre was never dumped.

The medal games there have no field of real medals: Coin puts one in, and buttons 1 to 6 are the sensors it would fall through. The first time, most stop at
"BACKUP MEMORY": press the test switch (R3). `puzzball`, `pacmball`, `sugorotc` and their versions then stay in a menu: choose OTHERS, BACKUP MEMORY
INITIALIZE and YES (buttons 5 and 6 move, button 1 enters), and start the game again. It's kept in `<set>.nv`.

The later drum sets need the unit that links cabinets, on the board's serial port. It has a disc of its own (the second
CHD in MAME's list), and one cabinet with its unit is what's emulated. Where a set's unit disc was never dumped, another
version's of the same game stands in for it: keep that set's folder beside the zip. The martial arts game's sensors
(`mrtlbeat`) and the punch pads (`pnchmn`, `fghtmn`) are the shoulder buttons for the top, Y and X for the middle and
B and A for the bottom; the martial arts game's sides are the D-pad's left and right.

The two dance conversions (`dsfdct`, `dsfdcta`) install in three starts. Answer each question with the menu's left
button (A) for yes and Start, and Restart when told to turn the power off; the right cartridge goes in by itself.
`dsfdcta` first asks which game is converted: it's the second one down the list, two presses of A.

What doesn't play on the 573: `gunmania`, whose card's dump fails the game's own checksum, `mamboagga`, which wants a rental
network, and `ddrja`, never fully dumped. The gun game's aim isn't emulated, and cabinets can't be linked with each other.

Coin is Select, the test switch is R3 and Service is L3; the cabinet's own controls are on the
D-pad and buttons in the order MAME has them, named in RetroArch's controls menu. The left stick works as the D-pad too
(Left Stick as D-Pad), unless it's a wheel, a rod or a gun there. The boards draw with any of the renderers and at
any internal resolution, as discs do, including the boards with 2 MB of VRAM.

## Building

    git submodule update --init
    cmake -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build

The GPU renderer takes gfx from the `arqulators` submodule, and needs a C++ compiler as well as C (for
the Vulkan Memory Allocator).

This builds `psxrun`, a command-line runner, `lrshot` (Arqulators' runner for any libretro core), and two
libretro cores. The core
uses a BIOS from the system folder when there is one: `scph5501.bin` (USA), `scph5502.bin` (Europe)
or `scph5500.bin` (Japan). Without one, or with the BIOS option set to Open BIOS, it runs its own.
`bios/build.sh` rebuilds that (with Docker) into `bios/arq_psx-bios.bin` and `src/bios-image.c`.
See [the BIOS documentation](bios/README.md) for source provenance, bundled notices, card tests and
[the compatibility audit](docs/openbios-compatibility.md).

- `arq_psx_libretro.so` leaves `.zip` and `.7z` files to RetroArch, which unpacks them, so
  achievements identify the disc inside (a `.chd` or `.pbp`; RetroArch unpacks only one file, so a
  zipped `.cue` loses its `.bin`).
- `arq_psx_archives_libretro.so` takes `.zip` and `.7z` unopened, and as its Archives option says
  reads the disc in place (a `.zip`'s; a `.7z` goes to RAM) or unpacks it into RAM (optionally
  LZ4-compressed) or storage. Achievements can't identify a disc in an archive.

    ./build/psxrun scph5501.bin 3600 game.chd
    ./build/psxrun open 3600 game.chd

The standalone app (an SDL2 program around the core, from the `arqulators` submodule) builds with
`-DARQ_PSX_APP=ON`; its AppImages with `arqulators/package/appimage/build.sh`, then `package.sh`.

## CD speed options

CD Read Speed offers up to 16x; CD Seek Speed offers up to 16x or Instant. Instant
removes the mechanical seek delay while preserving sector acquisition and the
controller's command acknowledgment/completion sequence. Audio and raw-sector streaming
retain their normal pacing. Both options default to 1x and apply when
loading the next game. Older 10x read values returned by a frontend map to 16x.

The generated-disc regression checks actual payload bytes, sector order, 16x
throughput, audio-stream pacing and delayed command acknowledgments:

    cmake --build build --target cd-speed-test
    ./build/cd-speed-test

## License

GNU General Public License, version 2 or (at your option) any later version.
