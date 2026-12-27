# PokeyMAX MOD Player

A ProTracker 4-channel `.MOD` player for the Atari 8-bit family (800XL/XE),
using the **PokeyMAX v1.31** sample player hardware (yet to be released).

Written in **cc65 C** with a small 6502 assembly VBI/IRQ stub.

Current architecture is split into a **loader stage** (`modload.xex`) and **player stage** (`modply.xex`), chained into `modplay.xex`.

---

## Hardware Requirements

- Atari 800XL / 130XE (or compatible)
- **PokeyMAX** installed with sample player support (`CAPABILITY` bit 5 = SAMPLE)
- PAL or NTSC (automatically detected via GTIA `$D014` PAL register)
- 64KiB machines are supported (patterns can live in normal RAM and/or banked windows depending on mapping)
- 130XE/expanded RAM is recommended for large pattern sets

---

## How It Works

### Memory / Storage Strategy

```
PokeyMAX block RAM: `$0000–$A7FF` (42KB = 43,008 bytes)
  Used for sample payloads only (PCM / ADPCM / downsampled as needed).

Pattern data: loaded into 4KiB slices (`mod.pattern_portb[]` + `mod.pattern_bank_addr[]`)
and read row-by-row by the player via bank-aware copies when needed.

Linker configs now use `__RESERVED_MEMORY__` (default `$4000`) with a `$BC00` top boundary so the top 16KiB (`$7C00-$BC00`) stays out of general placement while avoiding a large mid-memory hole.

PokeyMAX registers used:
  $D284–$D293  SAMPLE player (DMA, IRQ, period, volume, format)
  $D280–$D283  COVOX manual volume (silencing)
  $D20C        CONFIG unlock / ID detect
  $D014        GTIA PAL register (PAL/NTSC VBI-rate detection)
```

### Loading through the SIO FIFO

On a core with the copper, 64 KB of sample RAM and the SIO receive FIFO, the samples don't go through the
6502. The copper (`copper/modload.cop`) receives each disk sector from the FIFO, verifies its checksum, and
turns the sector before into PCM, averaged PCM or ADPCM in sample RAM at the same time. The 6502 sends the
command frames, finds the next sector and shows the progress.

- It reads the sectors itself, past the DOS, at the speed the drive asks for (SIO command `$3F`; divisor 0
  is 127 kbps). It finds the file on SpartaDOS disks with 128 or 256-byte sectors, and on DOS 2 and
  MyDOS disks (through NOTE when another DOS than SpartaDOS runs).
  It compares the first 256 pattern bytes with what the DOS reads before it goes on.
- A PC folder that AspeQt or RespeQt shows as a disk works too. Such a folder keeps one place in each file for
  all readers, so the loader goes on in the file where the DOS is.
- In every other case (another core, PCLink, a hard disk, 512-byte sectors, read errors), the CIO loader
  loads the samples as before, and the reason is on the screen.
- The first 2 KB of sample RAM are for the copper: its context area, the program and two sector buffers.
  Samples start at `$0800`, and a MOD with more than 62 KB of samples gets ADPCM. `/S` loads and plays without
  the copper and leaves samples all 64 KB.
- It needs a core with the shared bus fixes (atari_xl_fpga PR 23, December 2026), and with
  reads of RAMDATAINC that step the address. Older ones give wrong bytes.
- The patterns come first in the file. The 6502 copies them from the sector buffer to the RAM banks or the RAM
  under the OS, through `$D287` (RAMDATAINC), which steps the address for reads, too. The first 12K of them
  belong in main RAM, where the loader still is, so they wait at the end of sample RAM until it is done. If the
  samples leave no room there, the patterns go to other RAM, or else the DOS loads them as before.
- At the end it says how many commands it had to send again and why, and the first 8 of those sectors.
- The speed set-up is in one place, `serial_on()` in `src/fifo_sio.c`.

`make copper` assembles the copper program after a change. `make test-fifo` compares its sample data with
the 6502 encoder's, on the core's copper model and VHDL (needs atari_xl_fpga beside this repo, and GHDL);
`tests/fifo/test_loader.py` runs `modload.xex` on a simulated Atari with a disk drive,
and `tests/fifo/test_patterns.py` checks where the patterns go.

### Playing with the copper

On a core with the copper and 64 KB of sample RAM, the copper plays the MOD (`copper/modplay.cop`), whichever way
the samples were loaded. In simulation, agend.mod takes 0.4% of the 6502's time with it, and 15.3% without.

- Each channel is a copper thread, and a copper tick is a MOD tick. The threads do the notes, finetune, loops, and
  the effects on pitch and volume, and write to the sample engine.
- The 6502 has one short IRQ a row (`src/cop_row.s`). It copies the 16 bytes of the next row and the speed
  into sample RAM, a whole row ahead. It also looks after the song's position and the tempo
  (effects B, D, E6, EE and F; `src/cop_player.c`). There is no VBI work and there are no sample-end IRQs.
  The background colour changes while the IRQ runs, as in the 6502 player.
- The program and its tables are in the first 2 KB of sample RAM, so samples start at `$0800`.
- It needs the copper's `SPLIT` and `MUL` (copper spec v0.14, December 2026, with its regrouped opcodes). With an older
  copper nothing plays: use `/6` there.
- `/6` plays with the 6502 as before, and so does `/T`. `/S` does without the copper altogether and has all
  64 KB for samples. Without a copper the 6502 plays.

`make test-player` compares it, tick by tick, with a player in Python (`tests/player/test_player.py`: needs py65
and atari_xl_fpga beside this repo), and runs the copper program on the core's VHDL (needs GHDL, too).

### FIFO.XEX: the SIO FIFO for all programs

`fifo.xex` turns the receive FIFO on for the DOS and everything else that reads at high speed, so that low
POKEY divisors work with the screen on. The setting stays through a cold reboot until the power goes off.

```
FIFO        on for divisors 0-15
FIFO n      on for divisors below n (1-63)
FIFO OFF    off
```

`fifotest.xex D1:` looks for faults: it reads sector 1 through the FIFO with the 6502 and with the copper, and
compares the bytes with the ones that the OS reads. It writes nothing to the disk.

`fifotest.xex D1: S` counts the commands that the drive misses with gaps of 0 to 12 ms after its last answer.
RespeQt can miss a command that comes too soon. The loader starts with a gap of 2 ms and adds 2 ms each time a
command isn't heard; it prints the gap it ended with.

To boot SpartaDOS X at divisor 0: start with a divisor that works, run `FIFO`, set the drive (RespeQt) to
divisor 0, and cold reboot without switching off. The MOD loader leaves the setting as it was.

### Channel Mapping

| MOD Channel | PokeyMAX HW Channel | Audio Output |
|-------------|---------------------|-------------|
| 1 (left)    | Channel 1           | Left         |
| 2 (right)   | Channel 2           | Right        |
| 3 (left)    | Channel 3           | Left         |
| 4 (right)   | Channel 4           | Right        |

### Sample Formats

The loader automatically chooses:

| Condition | Format | Quality |
|-----------|--------|---------|
| Total samples ≤ 42KB | 8-bit signed | Full 8-bit |
| Total samples > 42KB | IMA ADPCM | ~12-bit (4:1 compression) |
| Individual sample ≤ 512 bytes | Always 8-bit | Full 8-bit |

ADPCM is generated by the loader at load time using an IMA ADPCM encoder
(compatible with `sox -e ima-adpcm` output that PokeyMAX expects).

### Period Conversion

Amiga Paula clock ≈ PAL_PAULA_CLOCK Hz for the current sample-period mapping.
PokeyMAX core clock = 2 × φ2 ≈ PAL_PAULA_CLOCK.

Therefore:  
```
hw_period = amiga_period
```

This is exact for PAL (both clocks derive from the same crystal).

### Timing Model

Uses ProTracker BPM model:
- **Ticks per row** = speed (set by `Fx`, x < 32), default 6
- **Ticks per second** = BPM × 24 / 60
- **VBI per tick** = VBI_Hz / ticks_per_second

With the copper, its tick period is one MOD tick: 39000 / BPM scan lines on PAL, 39250 / BPM on NTSC.

With the 6502, the player detects PAL/NTSC at start-up and an 8.8 fixed-point accumulator fires ticks at the correct sub-VBI rate for non-standard BPMs.

At 125 BPM / speed 6 / PAL 50Hz: exactly 1 VBI per tick (classic ProTracker timing). For speed-only legacy modules, the loader defaults to PAL tempo; pass `/N` if the module was authored for NTSC VBlank timing.

---

## Effects Supported

| Code | Effect | Notes |
|------|--------|-------|
| `0xy` | Arpeggio | Approximate semitone calculation |
| `1xx` | Slide up (portamento up) | Per-tick period decrease |
| `2xx` | Slide down (portamento down) | Per-tick period increase |
| `3xx` | Tone portamento | Slide to target note |
| `4xy` | Vibrato | Sine table, speed x, depth y |
| `5xy` | Tone portamento + volume slide | |
| `6xy` | Vibrato + volume slide | |
| `Axy` | Volume slide | |
| `Bxx` | Position jump | |
| `Cxx` | Set volume | 0–64 |
| `Dxx` | Pattern break | Jump to next order, row xx |
| `E1x` | Fine slide up | |
| `E2x` | Fine slide down | |
| `E6x` | Pattern loop | Loop within pattern |
| `E9x` | Retrigger note | Every x ticks |
| `EAx` | Fine volume up | |
| `EBx` | Fine volume down | |
| `ECx` | Note cut | Silence at tick x |
| `EDx` | Note delay | Trigger at tick x |
| `EEx` | Pattern delay | Delay row advance by x rows |
| `Fxx` | Set speed/BPM | x<32 = speed, x≥32 = BPM |

**Not yet implemented** (future work):
- `7xx` Tremolo
- `8xx` Set panning (not applicable to PokeyMAX fixed stereo)
- `9xx` Set sample offset

---

## Building

### Prerequisites

```bash
# Install cc65
# Ubuntu/Debian:
sudo apt install cc65

# macOS (Homebrew):
brew install cc65

# Or build from source: https://github.com/cc65/cc65
```

### Compile

```bash
cd pokeymod
make
```

Output: `modplay.xex`

### Build Atari diagnostic tests

```bash
make -C tests test2 test3 test4 test5 test6
```

New diagnostics to isolate interrupt issues:

- `test5.xex`: installs the same deferred VBI hook as the player and
  increments a counter in `mod_vbi_tick()`. If this hangs or the counter
  stalls, the VBI integration path is suspect.
- `test6.xex`: installs the same IRQ hook as the player and generates
  repeated PokeyMAX sample-end IRQs on channel 1, counting calls to
  `pokeymax_loop_handler()`. If this stalls while `test5` works, the IRQ
  path is suspect.

### Optional: Create ATR disk image

```bash
make atr    # Requires mkatr or similar tool
```

---

## Usage

Copy `modplay.xex` to your Atari (via SIO2PC, AtariMax, etc.) or include in an ATR image.

**Run from SpartaDOS X or MyDOS:**
```
X modplay.xex myfile.mod
X modplay.xex /N myfile.mod       # speed-only legacy module authored for NTSC VBlank timing
X modplay.xex /T myfile.mod       # use POKEY timer IRQ for BPM ticks instead of VBI
X modplay.xex /6 myfile.mod       # play with the 6502 instead of the copper
X modplay.xex /S myfile.mod       # load with plain SIO and play with the 6502, without FIFO and copper
X modplay.xex /W myfile.mod       # wait for a key after loading, to read the loading time
X modplay.xex /?                  # show option help

```

**Default (if no argument given):**
Loads `D1:MOD.DAT` from drive 1.


**Controls:**
- `SPACE` – Pause / Resume
- Any other key – Stop and exit

**Status display:**
```
Order:   3 / 16   Row: 42/64   BPM: 125  Speed: 6
```

---

## File Size Limits


### 64KiB vs 48KiB status

Patterns are 1 KiB each and go to these places, in this order:

- 12 KiB of main RAM above the program.
- 12 KiB under the OS ROM (64 KiB machines).
- The 16 KiB banks at `$4000-$7FFF` (extended RAM, PORTB bits 2, 3, 5 and 6), up to 80 slots of 4 KiB in all.

The loader checks which of them the machine has (`src/ram_check.s`), and leaves out RAM that changes while the
DOS reads the file, as the DOS has its buffers there. SpartaDOS X uses the RAM under the OS with `USE OSRAM`, and
a bank with `USE BANKED`. If the patterns don't fit, it says so and goes back to the DOS. It can't see a RAM disk.

Sample data is streamed to PokeyMAX RAM during load and not kept in 6502 RAM,
so sample data size is limited only by the 42KB PokeyMAX block RAM.

For very large MODs (>42KB samples), ADPCM compression is applied automatically,
giving effective capacity of ~84KB of original 8-bit sample data.
For more than that we start to downsample.

Pattern data is currently loaded up-front into bank-addressable RAM windows in
4KiB chunks. Row fetches are done from mapped RAM (direct read for main memory
windows, banked copy for switched windows).

---

## Source File Overview

```
include/
  pokeymax.h       Hardware register definitions
  pokeymax_hw.h    Sample player abstraction layer
  mod_format.h     MOD file format structures
  modplayer.h      Player engine API
  adpcm.h          IMA ADPCM encoder API

src/
  loader_main.c     Loader entry (`modload.xex`)
  player_main.c     Player entry (`modply.xex`)
  all_main.c        Monolithic entry (`modplay2.xex`)
  fifo_sio.c        Sample loading through the SIO FIFO and the copper
  cop_player.c      Playing with the copper: start, stop, song position, tempo
  cop_row.s         ... its IRQ, which hands over the rows
  app_loader.c      Loader stage (hardware detect + MOD load + summaries)
  app_player_core.c Core embedding hooks (VBI/IRQ/main service, start/stop)
  app_player.c      Optional full interactive loop wrapper (status/keys/VBI install)
  mod_loader.c      MOD file parser + sample uploader to PokeyMAX RAM
  mod_pattern_bank_loader.c Pattern bulk loader into 4KiB banked slices
  mod_pattern_bank.c Bank-aware row fetch helper for player core
  modplayer.c       MOD player tick engine, effects
  pokeymax_hw.c     PokeyMAX hardware driver
  adpcm.c           IMA ADPCM encoder
  tables.c          Amiga period table, vibrato sine table
  vbi_handler.s     6502 ASM: VBI hook + IRQ chain
```

## Embedding in demo loaders

The app is now split into two callable stages:

- `app_loader_run(filename, show_progress_ui)`
- `app_player_run()`

For custom demo frameworks (own VBI/DLI/IRQ/main loop), use the lower-level
player hooks instead of `app_player_run()`:

- `app_player_start()` once after successful load
- `app_player_vbi_tick()` from your deferred VBI/music tick callback
- `app_player_main_service()` from foreground/main loop
  - call once per frame (`N=1`) for robust pattern streaming
  - does at most one 256-byte chunk per call when prefetch is due
  - rough worst-case on 1050-class drives: ~25ms for an active chunk read
- `app_player_stop(close_file)` when done

Minimal chaining pattern:

```c
void my_deferred_vbi(void) {
    app_player_vbi_tick();
}

void my_main_loop_step(void) {
    (void)app_player_main_service();
}
```

For memory-sensitive demo chains, you can call the loader stage during your
own load/init path, optionally disable the default load-time UI plugin by
passing `show_progress_ui=0`, then call only the player stage from your run
path.

`mod_load()` progress output is pluggable via:

- `mod_set_load_progress_plugin(&mod_default_load_progress_plugin)` (default)
- `mod_set_load_progress_plugin(NULL)` (silent)

---

## Known Limitations / Future Work

1. **Sample offset effect (`9xx`)**: Not implemented. Needed by some MODs.

2. **Volume slide (`Axx`, `5xx`, `6xx`)**: Not implemented. Common effect.

3. **Position jump (`Bxx`)**: Not implemented.

4. **Sample looping ADPCM**: Loop points in ADPCM mode need careful alignment
   to nibble boundaries. Currently the loop start/end may be slightly off for
   ADPCM samples.

5. **SID / PSG mode**: The player could be extended to use SID or PSG chips for
   additional channels (e.g. 8-channel MODs or enhanced music).

---

## Technical Notes

### Why IMA ADPCM?
The PokeyMAX natively decodes IMA ADPCM at ~12-bit quality in 4 bits, giving 2:1
compression vs 8-bit PCM. This means 42KB of block RAM can hold ~84KB of
original sample data — enough for most 4-channel MODs from the Amiga era.

### Finetune
MOD finetune values (-8 to +7) are applied using an 8.8 fixed-point ratio
table that adjusts the Amiga period value before conversion to PokeyMAX register.

### Sample loops
Sample looping is handled via the PokeyMAX sample-end IRQ. When a sample
finishes, the IRQ fires and the loop handler re-arms the channel with the
loop region address/length. Because PokeyMAX buffers these values and applies
them at sample end, the loop is seamless with no gap.

---

## License

This code is placed in the public domain. Use freely for Atari software projects.
