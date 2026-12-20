#pragma once
#include "Peripheral.h"
#include "MemoryMap.h"
#include <cstdint>
#include <string>
#include <vector>

// FujiNet-ZX (RP2354B + ESP32-S3 WiFi/FujiNet card for the Spectrum's rear
// edge, https://github.com/FujiNetWIFI/fujinet-hardware/tree/master/
// Sinclair-ZX-Spectrum/FujiNet-ZX-Rev0). Phase 1 only (see auto-memory
// project_jase_fujinet_zx.md for the full plan): the RP2354B's own
// Z80-bus-side contract -- ROM/RAM paging over 0x0000-0x3FFF, its three
// native ports, the M1 fetch traps that move the window -- with no
// mailbox/network bridge yet (Phase 2/3) and no second CPU emulated
// anywhere (the ESP32-S3's real job stays entirely external, see that
// memory file's "big architectural insight").
//
// Kempston and the ZX Printer are explicitly OUT OF SCOPE (user decision
// 2026-12-19, "YAGNI"): JASE already has a real Kempston plugin, and
// nobody needs a virtual dot-matrix printer. Only PAGE_A/PAGE_B/CONTROL
// are implemented; the PRINTER port is dropped too.
//
// Facts below are read from fujinet-firmware's own
// pico/zxspectrum/firmware/include/zx_card.h and rom/zxmail.inc (GPL-3,
// read for FACTS ONLY -- clean-room per project_jase_overview's policy,
// nothing copied, same as Dandanator/SDI/FDD3000).
//
// The real card's window is FOUR independently-paged 4K slots
// (0x0000-0x0FFF, 0x1000-0x1FFF, 0x2000-0x2FFF, 0x3000-0x3FFF), but
// MemoryMap's own Bank granularity is 8K (MemoryMap::PAGE_SIZE) -- so
// two adjacent slots have to be composed into one MemoryMap::Bank on
// every page change (composeBank()). This mirrors what the real chip's
// own firmware does in software too (zx_mem_write()'s bus->slot_wr[slot]
// per-byte lookup) -- a RAM slot sitting next to a ROM slot in the same
// 8K region is the real card's own problem to solve, not an emulation
// shortcut invented here.
class FujiNetZx : public Peripheral
{
public:
	FujiNetZx();

	const char* name() const override { return "FUJINETZX"; }
	bool in(uint16_t port, uint8_t& value) override;
	bool out(uint16_t port, uint8_t value) override;
	void onInstructionFetch(uint16_t pc, MemoryMap& memory, uint32_t tstates) override;
	void onMemoryWrite(uint16_t addr, uint8_t value, MemoryMap& memory) override;
	void onReset(bool hard) override;
	std::string debugCommand(const std::vector<std::string>& toks) override;

	// --fujinetzx on the command line -- off by default, same convention
	// as --multiface1/--divide/--dandanator.
	void setEnabled(bool on) { enabled_ = on; }
	bool isEnabled() const { return enabled_; }

	// A real ROM dump (pages 0x00-0x1F, up to 128K, a multiple of 4096
	// bytes) instead of the built-in placeholder stub -- same "bring
	// your own, none bundled" convention as Dandanator::loadRom(). Not
	// needed for Phase 1's own bus-logic tests, but wired now so Phase
	// 2/3 don't need to revisit this class just to add it.
	bool loadRom(const char* path);

	// Last successfully loaded ROM path, "" if only the built-in
	// placeholder is active -- same convention as Dandanator::getRomPath().
	const std::string& getRomPath() const { return romPath_; }

private:
	static const unsigned kSlotSize = 0x1000;     // 4K, real hardware's own slot size
	static const unsigned kNumSlots = 4;          // 0x0000-0x3FFF
	static const unsigned kRomPages = 0x20;       // ZX_ROM_PAGES: pages 0x00-0x1F
	static const uint8_t kRamPage = 0xC0;         // ZX_PAGE_RAM
	static const uint16_t kPortPageA = 0x283B;    // ZX_PORT_PAGE_A -- selects slot 1's page
	static const uint16_t kPortPageB = 0x293B;    // ZX_PORT_PAGE_B -- selects slot 2's page
	static const uint16_t kPortControl = 0x2A3B;  // ZX_PORT_CONTROL
	static const uint16_t kTrapRst8 = 0x0008;     // RST 8 -- BASIC's "%" statements
	static const uint16_t kTrapExit = 0x007C;     // the window leaves after this fetch
	static const uint16_t kTrapEntryLo = 0x3FF8;  // CALL entry points, 0x3FF8-0x3FFF
	static const uint16_t kTrapEntryHi = 0x3FFF;
	static const uint8_t kStatusId = 0xA0;        // ZX_STS_ID -- "a FujiNet card answers here"
	static const uint8_t kStatusPaged = 0x01;     // ZX_STS_PAGED
	static const uint8_t kCtlPaged = 0x01;        // ZX_CTL_PAGED -- CONTROL write, bit0

	void initPlaceholderRom();
	void applyPaging(MemoryMap& memory);
	void composeBank(MemoryMap::Bank& bank, unsigned slotLo, unsigned slotHi);
	const uint8_t* pageReadPtr(uint8_t page) const;
	uint8_t* pageWritePtr(uint8_t page);

	bool enabled_ = false;

	std::vector<uint8_t> rom_;    // kRomPages * kSlotSize bytes at most, pages 0x00-0x1F
	uint8_t ram_[kSlotSize] = {}; // the one RAM page, 0xC0
	std::string romPath_;

	uint8_t slotPage_[kNumSlots] = {}; // current page number per slot, see onReset()
	bool paged_ = false;                // the window is in, internal ROM held off
	bool rst8On_ = true;                 // ZX_SET_RST8 -- no settings/mailbox yet, so always on

	// out()/onMemoryWrite() never receive a MemoryMap&, so a page-select
	// write can't call applyPaging() itself -- deferred to the very next
	// onInstructionFetch() instead, same one-instruction-later pattern
	// Dandanator's own bankChangePending_ uses. The kTrapExit "leave" case
	// reuses this too (see onInstructionFetch()'s own comment): paged_ is
	// set to false immediately, but applyPaging() -- which is what
	// actually moves the mapping -- only runs on the NEXT call, so the
	// kTrapExit fetch itself still reads its own RET byte from the
	// still-paged-in window.
	bool pendingApply_ = false;

	// Real hardware composes these on every zx_select() call (a fresh
	// pointer swap -- page_rd[]/page_wr[] already hold whole pages); here
	// the two 4K halves have to be copied together since MemoryMap can
	// only map one contiguous 8K Bank at a time. Always isRom==true (see
	// composeBank()): MemoryMap::poke8()'s blanket write is never the
	// right answer for a possibly-mixed ROM+RAM bank, so onMemoryWrite()
	// honors RAM-backed slots by hand instead, the same split real
	// hardware's own bus->slot_wr[]/page_wr[] tables make.
	MemoryMap::Bank bank0_{}; // 0x0000-0x1FFF = slot0 + slot1
	MemoryMap::Bank bank1_{}; // 0x2000-0x3FFF = slot2 + slot3
};
