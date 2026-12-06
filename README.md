# THPS4 GBA static recompilation

A static recompiler and native runtime for *Tony Hawk's Pro Skater 4* (GBA, USA/Europe,
game code `AT6E`). The game's ARM/Thumb machine code is translated to C ahead of time and
compiled into a native Linux executable. Graphics, audio and the rest of the GBA hardware
are reimplemented in C on top of SDL2.

No game data is included. The ROM is read at runtime, and everything in `generated/`
and `seeds/*.bin` is derived from your own copy. Those files are git-ignored and must not
be redistributed.

## Layout

| Path | What |
|---|---|
| `tools/recomp.py` | The recompiler: discovers code from traces, emits one C function per code region |
| `tools/regen.sh` | Full pipeline: trace → recompile → build |
| `tools/disasm.py` | Debug disassembler (needs `capstone`) |
| `runtime/cpu.c` | ARM7TDMI interpreter: reference semantics plus fallback for untranslated code |
| `runtime/cpu_ops.h` | Instruction semantics shared by the interpreter and generated code |
| `runtime/recomp_stub.c` | Dispatcher lookup, RAM-code verification and miss tracing |
| `runtime/mem.c` | Memory bus, I/O, DMA, timers, IRQs, EEPROM save, frame scheduler |
| `runtime/ppu.c` | Scanline renderer (modes 0–5, sprites, windows, blending) |
| `runtime/apu.c` | Direct Sound FIFOs (GAX) and PSG channels |
| `runtime/bios.c` | High-level BIOS: IRQ dispatch and SWI calls (no Nintendo BIOS needed) |
| `runtime/main.c` | SDL2 front end, input, saves, headless test mode |

## Build and run

Needs gcc, cmake, ninja, SDL2 and python3.

```bash
tools/regen.sh "../Tony Hawk's Pro Skater 4 (USA, Europe).gba"
./build/thps4 "../Tony Hawk's Pro Skater 4 (USA, Europe).gba"
```

### Prebuilt download (runtime only)

Releases include a Linux x86-64 package built with `-DTHPS4_RUNTIME_ONLY=ON`. It contains no
game code: the whole game runs on the built-in interpreter, which is still well above full
speed on a modern PC. Unpack it and start it with your own ROM:

```bash
./play.sh "/path/to/Tony Hawk's Pro Skater 4 (USA, Europe).gba"
```

Or put the `.gba` file in the unpacked folder and run `./play.sh` with no arguments. It needs
SDL2 (`sudo apt install libsdl2-2.0-0` on Debian/Ubuntu). For the faster, recompiled
version, build from source as described above.

To build the runtime-only version yourself:

```bash
cmake -S . -B build-runtime -G Ninja -DTHPS4_RUNTIME_ONLY=ON
cmake --build build-runtime
```

### Controls

| GBA | Keyboard | Controller |
|---|---|---|
| D-pad | Arrow keys | D-pad or left stick (adjustable deadzone) |
| A / B | Z / X | A / B; X is also B |
| L / R | A / S | LB / RB or LT / RT |
| Start / Select | Enter / Backspace | Start / Back |
| Fast-forward (hold) | Tab | Y or right-stick click |
| Options menu | Esc | Guide, or Back + Start |

These are the defaults. Every GBA button and fast-forward can be rebound under
**Esc → Controls → Remap Keyboard / Remap Controller**. Each action has a main and an
alternate binding. Pick a row, then press the key, button, trigger or stick direction you
want. Delete clears a binding and Esc cancels. An input already used elsewhere moves to
the new action. "Reset To Defaults" restores the table above. "Left Stick As D-Pad" can
be turned off if you bind the stick yourself. The menu keys (Esc, Guide, Back + Start)
are fixed.

F5 / F8 save and load the current save-state slot, and F11 toggles fullscreen. Controllers
can be plugged in or out while the game runs. Extra controller mappings can be added in
`gamecontrollerdb.txt` in the project root.

### Options menu (Esc)

Resume; save or load states in slots 1–5; Cheats; Video (window size, fullscreen,
sharp/smooth filter, integer scaling, FPS counter); Audio (volume, mute); Controls
(remap keyboard and controller, left stick as D-pad, stick deadzone); fast-forward speed (2x–8x or max); Reset;
Quit. Settings and enabled cheats are saved in `thps4.cfg`.

### Cheats

`cheats/thps4.cht` holds 35 cheats from
[Almar's Guides](https://almarsguides.com/retro/walkthroughs/GBA/games/TonyHawksProSkater4/CodeBreaker)
in raw CodeBreaker form: score, all movies, decks and gaps, secret skaters, max stats and
unlimited stat points per skater. The same site's GameShark list has the same cheats in
an encrypted form this engine does not decode. You can add your own CodeBreaker codes or
raw `AAAAAAAA:VVVV` writes to the file.

Game saves go next to the ROM as `.sav`, and save states as `.ss1`–`.ss5`.

## How it works

1. **Trace.** The interpreter runs the game headless with scripted input and logs every
   block start address (`--trace-misses`). It also snapshots IWRAM, where the game copies
   its hot code at boot.
2. **Discover.** `recomp.py` follows direct control flow from the traced addresses and
   partitions the code into regions. Every instruction is an entry point of its region,
   so the dispatcher can resume anywhere, for example after an interrupt.
3. **Emit.** Each instruction becomes C using the same helpers as the interpreter.
   Branches inside a region become `goto`s (loops stay native). Literal-pool loads from
   ROM are folded to constants. Calls and indirect jumps return to the dispatcher.
4. **RAM code.** Code that runs from IWRAM is recompiled from the snapshot. Before such a
   block runs, its bytes are checked against a hash. Writes to code pages are tracked, so
   the check is only redone after a write. Instructions the game patches at runtime (the
   GAX mixer and renderer immediates) are decoded live from RAM each time.
5. **Fallback.** Anything not recompiled, or whose RAM bytes don't match, runs on the
   interpreter. The game stays fully playable while coverage grows.

## Growing coverage

The boot trace covers the intros and menus. To cover gameplay, play with tracing on, then
regenerate:

```bash
./build/thps4 --trace-misses "../Tony Hawk's Pro Skater 4 (USA, Europe).gba"
mv recomp_misses.txt seeds/trace_play1.txt
tools/regen.sh "../Tony Hawk's Pro Skater 4 (USA, Europe).gba"
```

## Testing

Headless mode compares the recompiled build against the interpreter frame by frame:

```bash
./build/thps4 --frames 2600 --input seeds/boot_input.txt --dump-every 200 --dump /tmp/rc/fr ROM
./build/thps4 --interp --frames 2600 --input seeds/boot_input.txt --dump-every 200 --dump /tmp/ip/fr ROM
```

## Status

- Boots through the Activision and Vicarious Visions intros to the save-slot, name-entry
  and main menus. Output matches the interpreter pixel for pixel once the menus settle.
- Boot trace: about 49k instructions recompiled (ROM plus 1,039 IWRAM regions). About 99.98%
  of executed ROM code and most IWRAM code runs natively.
- Not yet done: traces of in-level gameplay, EWRAM overlays, mosaic, exact cycle timing,
  and PSG channel accuracy.
