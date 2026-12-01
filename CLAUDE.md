@.claude/recall-context.md

# CRITICAL SYSTEM INSTRUCTION: MEMORY RECOVERY
- After any context compaction, session reset, or when starting a complex task, ALWAYS read `MEMORY.md` before taking action.
- `MEMORY.md` contains the active state of the architecture (addresses, CBM IEC protocol state, SDI ROM hooks).
- Never guess state variables if they can be verified in `MEMORY.md`.


## Context & Memory Preservation Rules
1. **Memory Auto-Reload**: Whenever context compaction occurs, or if you feel you lack context about past architectural decisions, addresses, or bridge specifications, IMMEDIATELY read `MEMORY.md` before generating your response.
2. **Post-Compaction Check**: Always verify variables, Z80 memory addresses (e.g. $3500, $31B5), and SDI bridge specifications against `MEMORY.md` after any system summary.

## Custom Commands
- `restore-context`: Execute command to read `MEMORY.md`, read current `git diff`, and print current operational status of the SDI bridge work.

## FDD3000 — GPL firewall RE-CLOSED (scope: FDD3000 only, user decision 2026-11-13)
- Was explicitly **lifted for FDD3000 emulation work only**, 2026-11-04
  ("na potrzeby emulacji fdd3000 zewalam na zdjęcie 'firewall license'"),
  permitting Fuse's real FDD3000-related GPL-3 sources
  (`peripherals/disk/ti397.c`, `peripherals/disk/fdd3000.c`,
  `peripherals/disk/wd_fdc.c`, `peripherals/disk/fdd.c`,
  `peripherals/disk/z80free/*` in
  `~/src/Fuse_FDD3000/build/fuse-1.10.1/`) to be directly ported, adapted,
  or copied into `src/Fdd3000.h/.cpp`/`src/Wd1772.h/.cpp`, not just read
  for facts. The ONE place that actually used this (beyond the
  project-wide default clean-room "facts not code" policy) was
  `src/Wd1772.cpp`'s Type II/III BUSY-delay timing, ported from Fuse's
  `wd_fdc.c`.
- **Re-closed 2026-11-13, user decision**, after the user's own
  `Wd1772Fsm` (a from-scratch State/SubState FSM model, two real status-
  bit bugs fixed via differential testing, boots real CP/M 2.2) replaced
  `Wd1772` as the FDC both `FddStation` (in-process `Fdd3000` AND the
  standalone `fdd3000_station` process) actually uses. Confirmed via grep
  that nothing in the tree still `#include`s `Wd1772.h` or references
  `Wd1772` (not `Wd1772Fsm`) — the GPL-ported BUSY-delay logic was
  genuinely dead code, STILL being compiled and statically linked into
  the distributed `jase` binary via the Makefile's `src/*.cpp` wildcard
  despite being unreachable at runtime (GPL copyleft concerns attach to
  what's linked/distributed, not just what executes). **`src/Wd1772.cpp`
  and `src/Wd1772.h` were deleted** (not just unwired) to actually remove
  the GPL-3-derived code from the tree and the binary, verified live
  afterward: in-process boot to the real "1 - system TOS / 2 - system
  CP/M" station menu is byte-identical (8/8 dispatcher successes, same
  screenshot) with `Wd1772Fsm` alone.
- **Practical effect of this closure**: the default project-wide clean-room
  policy (read GPL reference projects for protocol FACTS, never copy
  their code — see auto-memory `project_jase_overview.md`) now applies to
  FDD3000 again, same as every other peripheral (SDI/VC1541, Dandanator,
  Multiply, ZiFi, Gopher/Tnfs). Any future FDD3000 work should NOT port
  Fuse source directly without the user explicitly re-opening this
  exception first.
- **Separate, NOT affected by this closure, pre-existing, project-wide**:
  `include/z80cpp/` (the Z80 CPU core itself, used by BOTH the host CPU
  and `FddStation`'s own station CPU) is independently GPL-3 licensed
  (`jsanchezv/Z80Core` port, see its own header comment) — this predates
  and is unrelated to the FDD3000-specific firewall exception above, and
  closing that exception does not change z80cpp's license status at all.
  `src/z80free/` (an older, now-unreferenced third-party Z80 core import
  with its own bundled `COPYING`/`JASE_PROVENANCE.md`) WAS a separate,
  pre-existing situation not evaluated as part of this closure —
  **now resolved, 2026-12-01**: confirmed via grep (zero `#include
  "Z80free.h"` anywhere in the active tree, zero references in any
  Makefile target's object list) that it was genuinely dead, same
  category as the `Wd1772.cpp` case above (GPL-3 code, superseded by
  JASE's own `z80cpp`/`Wd1772Fsm`, sitting unreferenced in an otherwise-
  MIT tree). User confirmed the project's general pattern explicitly:
  borrowed from Fuse/ZEsarUX/MAME-dev to learn FDD3000 emulation, then
  successively replaced with proprietary code as each piece came
  together. **`src/z80free/` deleted** (12 files, `COPYING`/
  `JASE_PROVENANCE.md` included) and the Makefile's dead `-Isrc/z80free`
  include flag removed from both the `INCLUDES` var and the `%.o: %.c`
  rule (the rule itself stays, kept for a possible future plain-C
  build). Unlike `Wd1772.cpp`, this was never actually compiled into
  the shipped binary (not part of any Makefile target's SRCS/OBJS), so
  there was no live GPL-contamination-of-the-binary risk — this closure
  is about removing stale GPL source from an MIT tree, not an active
  licensing leak into `jase` itself.

## SDI ROM Disassembly Workflow
- Po dokonaniu ostatecznej identyfikacji adresu procedur, skoków, danych lub
  tablic w ROM-ie SDI (np. przez live BREAK/STEP/REGS/MEM), uzupełnij
  tabelę `SYMBOLS` w `tools/sdi_disasm.py` — to jedyne miejsce, z którego
  nazwy symboliczne trafiają do `docs/VC1541/SDI103J_labeled_disasm.asm`
  (regenerowanego tym skryptem z logów INSTRTRACE, nie edytowanego ręcznie).
  Każdy wpis musi mieć komentarz wyjaśniający metodę potwierdzenia (live
  trace vs. statyczna dezasemblacja) i datę/sesję.

## Dandanator / Multiply Peripherals — status (sesja 2026-10-28)
- `src/Dandanator.h/.cpp` (bank-switch + protokół komend 1-49+52,
  `--dandanator`/`--dandanator-rom`, przycisk = F9 / `DANDANATOR BUTTON`
  w protokole debug) i `src/Multiply.h/.cpp` (fundament TX/RX: komenda
  52 Dandanatora + nibble-protokół na porcie 0x1F, `--multiply`) są
  ZAIMPLEMENTOWANE, zbudowane bez nowych warningów i przetestowane
  headless przez `--debug-port` (patrz testy w transkrypcie sesji
  d450f7d9 / memory poniżej — pełny round-trip Z80→Multiply→Z80
  potwierdzony).
- **ZWERYFIKOWANE prawdziwym romsetem** (`dandanator_10.4.3.rom`, nie
  w repo): menu Dandanatora renderuje się poprawnie, klawiatura działa.
  Po drodze znaleziony i naprawiony bug: Dandanator wymagał jawnego
  `pressButton()` zanim cokolwiek się włączyło — to był błąd, prawdziwy
  sprzęt aktywuje się SAM przy starcie (manual: sekcja "During Boot"
  opisuje tylko alternatywy trzymania przycisku, nie wymóg dla
  domyślnego zachowania). ZEsarUX wymaga przycisku z innego powodu —
  to wygoda emulatora do podmiany romsetu w locie, nie odwzorowanie
  sprzętu. Naprawione w konstruktorze `Dandanator()` (auto-engage);
  `pressButton()`/F9 zostaje jako akcja runtime (powrót do menu z
  uruchomionej gry). Commit `619737b`.
- **Multiply przepisany na most TCP** (ten sam dzień): zamiast
  reimplementować prawdziwy zestaw `CMD_ZX2SD_*` (SD, Z80/SNA/TAP) w
  C++, `Multiply.h/.cpp` kopiuje architekturę `ZiFi.h/.cpp` jeden do
  jednego (niezblokowany socket, `txRing_`/`rxRing_`, `pump()` co
  klatkę) i rozmawia z nowym `tools/multiply_bridge/multiply_bridge.py` — ten sam
  podział co SDI (`sdi_bridge.py`/`IecBridgeClient`): C++ to czysty
  bajtowy pipe, cała logika formatów plików ma żyć w Pythonie.
  `--multiply-bridge HOST:PORT` (implikuje `--multiply`). v1 bridge'a
  odpowiada tylko na `CMD_ZX2SD_REQ_ID` — round-trip zweryfikowany
  przez prawdziwy proces. Commit `60947b6`.
- **`tools/multiply_bridge/multiply_bridge.py` ma już realne komendy** (ten sam dzień):
  SETZXTYPE, CD_ROOT/CD/CD_IX/GETDIR, LS_RELATIVE (listing katalogu,
  rekord 34 bajty: typ+30-znakowa nazwa+0x00+uint16 index),
  OFREAD/OFREAD_IX, CMD_ZX2SD_SCR (podgląd ekranu .SCR). Fakty protokołu
  wyciągnięte z pełnego źródła Arduino (Multiply_Arduino.ino,
  libFileList.ino, libSDFiles.ino — nie w repo, CC BY-SA). Każda
  nieobsłużona jeszcze komenda i tak poprawnie konsumuje swój payload
  (patrz `_FIXED_PAYLOAD`) — inaczej desynchronizuje strumień bez
  ramkowania. Zweryfikowane end-to-end na testowym katalogu SD.
  Brakuje: realne wczytanie gry (Z80/SNA/TAP), GETINFO. Commit `4857713`.
- **Pułapka testowa**: `STEP` w protokole debug ustawia `running_=false`
  (`debugserver.cpp:322`), co zatrzymuje `MinZX::update()` i tym samym
  `pump()` (ZiFi/Multiply) na zawsze, dopóki nie przyjdzie `CONT`. Testy
  protokołu Multiply/ZiFi NIE MOGĄ używać `STEP` — niech klatki lecą w
  czasie rzeczywistym (`running_` domyślnie `true`).
- **Znaleziony i naprawiony bug 128K** (2026-10-29): prawdziwy romset
  Dandanatora renderował się na 48K, ale dawał czarny ekran na
  `--machine 128k`. Przyczyna: obsługa portu 0x7FFD w
  `MinZX::processOutputPort()` bezwarunkowo przemapowywała strony 0/1
  przy KAŻDYM zapisie na ten port, ignorując `isRomcsAsserted()` —
  realne oprogramowanie 128K zapisuje na 0x7FFD bez przerwy (wybór
  banku RAM/ekranu), więc pierwszy taki zapis po wstawieniu ROM-u
  Dandanatora cicho go zrywał. **Nie jest to błąd specyficzny dla
  Dandanatora** — ten sam bug psuł też Multiface na 128K (potwierdzone:
  bajt znacznika z handlera NMI nigdy nie lądował). Naprawione:
  przemapowanie stron 0/1 pomijane, gdy ROMCS jest aktywne. Zweryfikowane
  na 48K (bez regresji) i 128K (menu renderuje się poprawnie, Multiface
  też działa). Commit `b94a0f2`.
- **Zaplanowane (user, "na sam koniec wdrożenia")**: zastąpić twardo
  zakodowaną kolejność konstrukcji peryferiów w `MinZX::init()`
  (dziś jedyne, co chroni przed cichym przegrywaniem portu 0x1F przez
  Kempston) jawnym `config.json` z kluczem `interfaces` definiującym
  priorytet/kolejność każdego peryferium. "First wins" zostaje tą samą
  semantyką, tylko konfigurowalną z zewnątrz. Nie zaimplementowane.
- Pełne tło sprzętowe (schematy, protokół, źródła) i aktualny stan
  implementacji: auto-memory
  `project_jase_dandanator_multiply.md` (CZYTAJ PRZED kontynuacją tej
  pracy) + `docs/Dandanator/dandanator_multiply_notes.md` w repo
  (schematy, `reference_src/`).
- **Pułapka architektoniczna do zapamiętania**: peryferium, które musi
  WYGRAĆ wartość na współdzielonym porcie (nie tylko wywołać efekt
  uboczny, jak Multiface na 0x1F), musi być dopisane do `peripherals_`
  w `MinZX::init()` PRZED pluginem Kempston — inaczej Kempston (który
  rości sobie port 0x1F bezwarunkowo) cicho wygrywa każdy odczyt, bez
  błędu kompilacji ani crasha.
- Dwa nowe hooki w `Peripheral.h` powstały przy tej pracy i są dostępne
  dla przyszłych peryferiów: `onMemoryWrite()` (obserwacja zapisów do
  pamięci, której peryferium nie jest właścicielem — potrzebne dla
  Dandanatora) oraz `takeResetRequest()`/`takeNMIRequest()` (peryferium
  samo wyzwala reset/NMI, odpytywane raz na instrukcję).
- Brakuje: prawdziwy zestaw komend `CMD_ZX2SD_*` Multiply (przeglądanie
  katalogów SD, transfer Z80/SNA/TAP/romset — Multiply dziś odpowiada
  tylko na `REQ_ID`), Dan-SNAP (zamrażanie przez NMI), opóźnienie
  T-state'owe potwierdzeń komend, wbudowany Kempston Dandanatora, split
  na osobny plugin `.so`.

## Nowe zadady działania
1. co zrobiłby tu najlepszy fachowiec?
2. od jakiego surowego materiału by zaczął?
3. jakich narzędzi i metod by użył?
4. co poza Tobą i mną pokaże, że wynik jest dobry?
5. Przepisz dokładnie mój prompt tak, żebyś o to poprosił.
