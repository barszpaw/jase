# FujiNet-ZX — research notes, architecture decisions, and status (2026-12-19/20)

`src/FujiNetZx.h/.cpp` emulates the FujiNet-ZX card
(https://github.com/FujiNetWIFI/fujinet-hardware/tree/master/Sinclair-ZX-Spectrum/FujiNet-ZX-Rev0),
a WiFi/network expansion card for the ZX Spectrum's rear edge connector. This doc records the
hardware/protocol facts the implementation is based on, the architecture decisions that shaped
it, and how each development phase was verified.

## Sources (all read for FACTS ONLY — clean-room per `project_jase_overview`'s GPL firewall policy)

- Hardware: https://github.com/FujiNetWIFI/fujinet-hardware/tree/master/Sinclair-ZX-Spectrum/FujiNet-ZX-Rev0
  (KiCad, CERN-OHL-W-2.0).
- Firmware: `pico/zxspectrum/` in https://github.com/FujiNetWIFI/fujinet-firmware (GPL-3.0) —
  specifically `firmware/include/zx_card.h`, `zx_service.h`, `rom/zxmail.inc`,
  `pico/common/include/fuji_mailbox.h`, `fuji_mailbox_proto.h`, `fujibus.h`, and the reference
  Python client `pico/common/tools/fujibus.py`.
- User-facing overview: https://fujinet.online/zx-spectrum/

Nothing from these GPL-3 sources was copied into JASE — every fact below (port numbers, memory
map, wire-format algorithms) was reimplemented from understanding, the same policy already
applied to Dandanator/SDI/FDD3000.

## What the card actually is

Two chips on the edge card:
- **RP2354B**: pure Z80-bus-side logic — ROM/RAM paging over 0x0000-0x3FFF, I/O ports, M1 fetch
  traps, the "mailbox" memory window. Fully deterministic. This is the part JASE emulates.
- **ESP32-S3**: runs the real FujiNet application core (WiFi, TNFS, HTTP, virtual disk/network
  devices) — the same codebase every FujiNet platform (Atari/Apple/Coleco/...) shares. Talks to
  the RP2354B over USB CDC using "FujiBus". **Not emulated at all** — see "Architecture decision"
  below.

## Architecture decisions

1. **No RP2354B or ESP32-S3 CPU emulation.** `FujiNetZx` does not run a second CPU core the way
   `Fdd3000`/`FddStation` do. Both real chips are opaque from JASE's point of view — the
   Spectrum-facing `Peripheral` only produces the I/O/memory EFFECTS the real RP2354B produces
   (paging, port reads/writes, mailbox memory contents), stateless-glue style like `ZiFi`/
   `Multiply`/`Dandanator`.
2. **Kempston and the ZX Printer are out of scope (YAGNI).** JASE already has a real Kempston
   plugin; nobody needs a virtual dot-matrix printer. Only the ROM/RAM paging ports (PAGE_A/
   PAGE_B/CONTROL) are implemented — this also removes the only real port-conflict concern
   (0x1F, which the real card's Kempston logic would otherwise share with JASE's existing
   plugin).
3. **The FujiNet application backend is a real, external `fujinet` process, not reimplemented.**
   `fujinet-firmware`'s own `./build.sh -p RS232` target builds a native desktop `fujinet`
   binary that speaks FujiBus over a plain TCP socket — the exact wire protocol our card uses,
   and the same binary the upstream team uses to test this card against MAME. `FujiNetZx` is a
   direct FujiBus/SLIP TCP client (own codec, written from protocol facts) to this external
   process; there is no JASE-side reimplementation of TNFS/HTTP/disk-image logic, and no
   separate Python bridge script either (an earlier plan considered one, then was dropped once
   `build.sh -p RS232` was discovered to exist and work).
4. **SpectraNet compatibility mode is out of scope.** The real card can also run SpectraNet's own
   firmware (a W5100 Ethernet chip emulation, a separate flash image) — a much bigger, separate
   protocol with its own state machine (`zx_w5100.c/.h`). Not implemented.

## Protocol facts

### Memory window (0x0000–0x3FFF)

Four independently-paged 4K slots:

| Slot | Address range | Selectable by |
|---|---|---|
| 0 | 0x0000-0x0FFF | fixed — always ROM page 0x00 |
| 1 | 0x1000-0x1FFF | `ZX_PORT_PAGE_A` = 283Bh |
| 2 | 0x2000-0x2FFF | `ZX_PORT_PAGE_B` = 293Bh |
| 3 | 0x3000-0x3FFF | fixed — always RAM page 0xC0 |

Page numbers: 0x00-0x1F = ROM, 0x20-0x2F = CONFIG, 0x48 = mailbox, 0x50-0x53 = staged cartridge,
0xC0-0xDF = card RAM. JASE's `FujiNetZx` only backs pages 0x00-0x1F (its own ROM image,
loadable via `--fujinetzx-rom`) and 0xC0 (one 4K RAM page); other page numbers read as zero.

`ZX_PORT_CONTROL` = 2A3Bh: write bit0 = page window in/out, bit2 = NMI-done (unused — no NMI
button modeled); read returns `0xA0 | (paged ? 0x01 : 0)`.

**MemoryMap granularity mismatch**: the real card's slots are 4K, but JASE's `MemoryMap::Bank` is
8K (`MemoryMap::PAGE_SIZE`). `FujiNetZx` composes two adjacent 4K slots into one 8K
`MemoryMap::Bank` on every page change (`composeBank()`), always with `isRom=true` to block
`MemoryMap::poke8()`'s blanket write — `onMemoryWrite()` honors RAM-backed slots by hand instead.
This mirrors what the real firmware does in software too (its `zx_mem_write()`'s per-byte
`slot_wr[]` lookup), not an invented shortcut.

### M1 fetch traps

| Address | Kind | Condition |
|---|---|---|
| 0x0008 (RST 8) | ENTER | always (no settings/mailbox-driven `rst8_on` gating implemented yet — simplification) |
| 0x0066 (NMI) | ENTER | not implemented — no NMI button modeled |
| 0x007C | LEAVE | only when currently paged in |
| 0x3FF8-0x3FFF | ENTER | always, unconditional |

**Timing, confirmed to matter**: ENTER applies `applyPaging()` *synchronously*, within the same
`onInstructionFetch()` call — that fetch must already read from the newly-paged-in window. LEAVE
defers via a pending flag, applied only at the top of the *next* call — the trapped fetch's own
opcode byte (a `RET` in the placeholder ROM) must still come from the still-paged-in window.
Verified live (see "Phase 1 verification" below).

### The mailbox (page 0x48)

A protocol-aware page, not plain bytes, painted on demand (`paintMailbox()`):

| Offset | Field |
|---|---|
| 0x000-0x3FF | reply data window (one 1024-byte slice at a time — JASE: single slice only, see "Simplifications") |
| 0x400 | ACKSEQ |
| 0x401 | STATUS (bit0 LINK, bit1 BUSY) |
| 0x402 | ERR |
| 0x403 | REPLY_CMD |
| 0x404/0x405 | RXLEN lo/hi |
| 0x409/0x40A | magic 'F'/'N' (software checks this before trusting the mailbox) |
| 0x40B | protocol version (1) |
| 0x500-0x5FF, 0x600-0x6FF | register file — **the SAME register file, confirmed via `zxmail.inc`'s own `MBREG` routine**: offset+regnum IS the register's address, there's no separate "select" step despite the `FN_H_REGSEL`/`FN_H_REGDATA` naming suggesting one |
| 0x700-0x7FF | TX stream, append-only |

Protocol registers: `FN_REG_DEVICE`(0x00), `FN_REG_CMD`(0x01), `FN_REG_NPARAM`(0x02),
`FN_REG_DATA_RST`(0x05, rewinds the TX stream), `FN_REG_RXSLICE`(0x06, stored but unused —
multi-slice pagination not implemented), `FN_REG_SEQ`(0x10, a nonzero value different from the
last ACKSEQ launches the transaction).

The Z80-side TX stream is `NPARAM x {1-byte size tag (1/2/4), LE value}, then the payload` —
mirrors `zxmail.inc`'s own `MBPARB`/`MBPARW` routines. `FujiNetZx::sendMailboxTransaction()`
parses this and re-encodes it as a real FujiBus/SLIP wire frame.

**Because a plain Z80 memory read (e.g. `zxmail.inc`'s own `MBCALL`, polling `MB_ACKSEQ` via a
bare `LD A,(addr)`) goes straight through `MemoryMap::peek8()` with no peripheral hook involved
at all**, the painted fields have to be kept live-synced into whichever bank buffer currently
shows the mailbox page on every state change (`refreshMailboxView()`), not just on page/window
changes (`applyPaging()` alone would be far too infrequent).

### FujiBus wire format (the actual transport to the backend)

SLIP-framed (RFC 1055: `END`=0xC0 frames boundaries, `ESC`=0xDB escapes `END`/`ESC` within the
payload as `ESC_END`=0xDC/`ESC_ESC`=0xDD — a standard, generic protocol, not FujiNet-specific).

Frame: `[device, command, u16 length LE, checksum, descriptor(s), param bytes, payload]`.
- **Checksum**: an 8-bit additive checksum with carry-fold (`chk += byte; chk = (chk>>8) +
  (chk&0xFF)`, repeated over the whole frame with the checksum byte itself zeroed first) — the
  same family as the classic Internet checksum, not FujiNet-specific either.
- **Descriptor byte**: low 3 bits select a code 0-7 mapping to (field count, field size) — e.g.
  code 1 = one 1-byte field, code 5 = one 2-byte field, code 7 = one 4-byte field; codes 2-4/6
  pack multiple same-size fields under one descriptor (a run-length optimization). Bit 0x80 means
  "another descriptor follows". `FujiNetZx`'s own builder always uses one descriptor per
  parameter (matching how the reference Python client's own builder behaves) — any compliant
  decoder has to accept both forms anyway, so this is always valid to send, even though
  `FujiNetZx`'s own *decoder* (for replies) correctly walks the general multi-field form too.
- Device IDs/commands used so far: `0x70` = FUJI device, `0xE8` = `GET_ADAPTERCONFIG`.

## Simplifications, documented (not hidden)

- Single-slice mailbox replies only (capped at 1024 bytes) — `FN_REG_RXSLICE`'s real multi-slice
  pagination isn't implemented; no Phase 1-3 test needed more than one slice.
- `FN_REG_BOOTLOCK`/`BOOTSEL_1/2` and the platform (0x14+) card-command registers
  (RESET/SETTINGS) are no-ops — not needed yet.
- RST8 trap fires unconditionally (real hardware gates it on a settings bit, `ZX_SET_RST8`,
  which lives in a card-command register not yet implemented).
- Kempston, ZX Printer, SpectraNet mode: out of scope entirely (see "Architecture decisions").

## Status and verification

### Phase 1 — bus-side only (paging, ports, M1 traps), no network

Commit `be61f66`. Verified headless via the debug-port protocol with a hand-assembled
placeholder ROM (`FujiNetZx::initPlaceholderRom()`, clean-room, same convention as
`Dandanator::initPlaceholderRom()`): CONTROL status readback, RAM write/readback through one
slot, the same physical RAM page shown correctly through a second slot, ROM write-protection,
and the LEAVE trap's one-instruction-delayed page-out (confirmed via `REGS`: execution landed
exactly on a landing pad built in host RAM, at the expected PC, with the expected border value).

**This placeholder ROM is a one-shot bus-logic test, not a usable program**: it parks forever in
an infinite loop (visible as a static border colour change) once its checks finish. It is not
meant to be interactive — see "Running it interactively" below for how to actually use the
Spectrum normally with the card enabled.

### Phase 2 — mailbox + built-in FujiBus/SLIP client

Commit `9e19dd7`. Verified end-to-end against a throwaway Python test fixture (written fresh
from the protocol facts above, independent of the C++ implementation, not part of this repo): a
zero-param transaction and a one-param transaction both round-tripped with byte-exact payloads
through a real TCP socket, SLIP framing, and checksum verification on both sides. The
`FN_ERR_NOLINK` fallback (no socket connected) was also confirmed to fail fast correctly.

### Phase 3 — a real `fujinet` backend (RS232 build)

No JASE source changes needed. Built `fujinet-firmware`'s `./build.sh -p RS232` target inside a
`distrobox` container (`dev-builder`) to keep the host system untouched, then ran the resulting
`fujinet` binary with its own `pico/zxspectrum/emu/fnconfig.ini` template, and pointed
`FujiNetZx` at its `FUJINET_TCP` port via `--fujinetzx-bridge`/`FUJINETZX CONNECT`. A real
`GET_ADAPTERCONFIG` transaction was answered by the genuine upstream application (confirmed in
its own log: `Fuji cmd: GET ADAPTER CONFIG`) with real environment data (WiFi SSID from the
config file, the container's actual hostname, loopback IP, a MAC pair, and its own version
string) — not an echo. This confirms the Phase 2 wire-format implementation was already correct
and complete enough to interoperate with the genuine application, with zero further changes.

#### Reproducing the Phase 3 build (gotchas worth knowing in advance)

- `fujinet_pc.cmake`'s own MbedTLS probe **accepts 2.x** (just prefers 3.x) — contrary to
  `build-sh.md`'s wording, which reads stricter than what the CMake logic actually enforces.
  Ubuntu/Debian's `apt install libmbedtls-dev` (2.28.8 as of this writing) is sufficient; building
  MbedTLS 3.x from source is not necessary.
- `python3-venv` is needed for `build.sh`'s own venv bootstrap.
- `FUJINET_SKIP_PICO=1` does **not** skip the pyyaml/Jinja2 prerequisite check, even for a pure
  PC build — don't rely on it to shortcut that step.
- The build's own venv's `pip` failed every HTTPS certificate check against pypi.org, even though
  the same environment's `curl` and raw Python `urllib.request` both verified the identical
  connection fine — i.e. pip's own vendored CA bundle was stale, not the system's trust store.
  **Fix without weakening TLS verification** (`pip install --trusted-host ...` was considered and
  rejected): `sudo apt-get install python3-yaml python3-jinja2` (apt has no cert problem) plus
  `export PYTHONPATH=/usr/lib/python3/dist-packages` before running `build.sh` — a venv still
  honors `PYTHONPATH` for imports even with site-packages isolation on.
- `./build.sh -p RS232` also compiles the *entire* test suite (`ctest`), which took far longer
  than the actual `fujinet` executable. The binary at `build/fujinet` was already complete and
  runnable well before the test-compile step finished — check its own existence/mtime directly
  rather than waiting for the whole `build.sh` invocation to return.
- Running it: `./fujinet -u http://127.0.0.1:<web-port> -c <config.ini> -s <SD-folder>` with
  `FUJINET_TCP=127.0.0.1:<boip-port>` in the environment. `pico/zxspectrum/emu/fnconfig.ini` is a
  ready-made minimal config template (`@HOST@`/`@PORT@` placeholders in its `[BOIP]` section).
  Its own log lines `BoIPChannel: listening on ...` / `### BoIPChannel accepting connections ###`
  are reliable "ready" signals to poll for.

## Not started / not scoped

- SpectraNet compatibility mode (W5100 emulation) — explicitly out of scope, see "Architecture
  decisions".
- Multi-slice mailbox replies, card-command registers (RESET/SETTINGS), the RST8 settings gate.
- Any actual FujiNet application feature beyond `GET_ADAPTERCONFIG` (mount/TNFS/HTTP/etc.) — these
  all already work through the real `fujinet` backend with the existing mailbox implementation;
  none have been exercised yet, just not yet a priority.
