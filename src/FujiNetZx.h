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
	~FujiNetZx() override;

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

	// ZX_MODEL_UNKNOWN(0)/ZX_MODEL_48K(1)/ZX_MODEL_128K(2) -- the real card
	// has to GUESS this indirectly (fingerprinting the host ROM's first
	// bytes while briefly unpaged at boot, per zx_card.h's own boot_bytes[]
	// logic). JASE already knows the machine type directly (MinZX::
	// getMachine()) -- reporting it straight through FN_R_MODEL is the
	// same observable contract without reimplementing the indirect trick
	// a real card is forced to use for something it can't otherwise know.
	// Called once from MinZX::init(), after construction. No +2A/+3 case:
	// JASE doesn't model that paging (see project memory), so ZX_MODEL_
	// PLUS3 is never reported.
	void setMachineModel(uint8_t model) { model_ = model; refreshMailboxView(); }

	// Phase 2: the mailbox's own TCP peer. A plain socket owned by this
	// class, same shape as ZiFi's connectTo()/reconnect() -- "a separate
	// process either way" (the real ESP32-S3's job stays entirely
	// external; see auto-memory project_jase_fujinet_zx.md's "big
	// architectural insight"). Target is whatever Phase 3 eventually
	// points it at (a real `fujinet` RS232 build, or a throwaway test
	// stub during development) -- this class only ever speaks FujiBus/
	// SLIP over one TCP socket, never a backend-specific protocol.
	bool connectTo(const char* host, int port);
	bool reconnect();
	const std::string& getLastHost() const { return lastHost_; }
	int getLastPort() const { return lastPort_; }

	// Call once per emulated frame (50Hz): drains a pending request to
	// the socket and decodes a reply if one has arrived. Non-blocking,
	// like ZiFi::pump().
	void pump();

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

	// --- Phase 2: the mailbox (ZX_PAGE_MAILBOX), mapped into whichever
	// slot the Z80 selects it into (slot1/slot2, same ports as any other
	// page). Offsets below are absolute within the mailbox's own 4K
	// window, matching fuji_mailbox.h's own FN_R_*/FN_H_* names exactly
	// (facts, not copied code -- see FujiNetZx.cpp's own comments for
	// the wire-format translation this entails).
	static const uint8_t kPageMailbox = 0x48;      // ZX_PAGE_MAILBOX
	static const unsigned kMbReplySliceLen = 0x400; // FN_R_SLICE_LEN -- Phase 2: one slice only, see class comment below
	static const unsigned kMbAckSeq = 0x400;
	static const unsigned kMbStatusByte = 0x401;
	static const unsigned kMbErr = 0x402;
	static const unsigned kMbReplyCmd = 0x403;
	static const unsigned kMbRxLenLo = 0x404;
	static const unsigned kMbRxLenHi = 0x405;
	static const unsigned kMbMagic0 = 0x409;   // 'F' -- zxmail.inc's MBINIT checks this before trusting the mailbox
	static const unsigned kMbMagic1 = 0x40A;   // 'N'
	static const unsigned kMbProtoVer = 0x40B;
	static const unsigned kMbModel = 0x420;    // FN_R_MODEL -- the ZX_MODEL_* the card detected
	static const unsigned kMbRegBase1 = 0x500; // FN_H_REGSEL -- offset+regnum IS the register's address
	static const unsigned kMbRegBase2 = 0x600; // FN_H_REGDATA -- "does the same", per fuji_mailbox.h's own comment
	static const unsigned kMbTxBase = 0x700;   // FN_H_DATA -- append-only TX stream
	static const unsigned kFujiTxMax = 320;    // FN_TX_MAX

	// FN_REG_* -- protocol registers, reached through kMbRegBase1 or kMbRegBase2.
	static const uint8_t kRegDevice = 0x00;
	static const uint8_t kRegCmd = 0x01;
	static const uint8_t kRegNParam = 0x02;
	static const uint8_t kRegDataRst = 0x05;
	static const uint8_t kRegRxSlice = 0x06;
	static const uint8_t kRegSeq = 0x10;

	static const uint8_t kMbStatusLink = 0x01; // FN_R_STATUS_LINK
	static const uint8_t kMbStatusBusy = 0x02; // FN_R_STATUS_BUSY
	// FN_ERR_* -- mirrors fb_status_t in the real fujibus.h.
	static const uint8_t kFujiErrOk = 0;
	static const uint8_t kFujiErrNoLink = 1;
	static const uint8_t kFujiErrBadFrame = 3;

	// constexpr (not plain static const): tryExtractSlipFrame()/slipEncode()
	// bind these by reference (std::find(), equality checks), which ODR-
	// uses them and would otherwise need an out-of-line definition too.
	static constexpr uint8_t kSlipEnd = 0xC0;
	static constexpr uint8_t kSlipEsc = 0xDB;
	static constexpr uint8_t kSlipEscEnd = 0xDC;
	static constexpr uint8_t kSlipEscEsc = 0xDD;

	void initPlaceholderRom();
	void applyPaging(MemoryMap& memory);
	void composeBank(MemoryMap::Bank& bank, unsigned slotLo, unsigned slotHi);
	void copySlotInto(uint8_t* dst, uint8_t page) const;
	const uint8_t* pageReadPtr(uint8_t page) const;
	uint8_t* pageWritePtr(uint8_t page);

	// Mailbox: register writes act immediately (mailboxRegWrite()), and
	// refreshMailboxView() re-paints whichever live bank buffer currently
	// shows the mailbox page right afterward -- needed because a plain
	// LD A,(addr) memory read (e.g. zxmail.inc's own MBCALL polling
	// MB_ACKSEQ) goes straight through MemoryMap::peek8() against
	// bank0_/bank1_'s own data, with no peripheral hook involved at all;
	// unlike applyPaging() (only called on a page change or an M1 trap),
	// this has to happen on every single state change that a Z80 poll
	// loop might observe.
	void mailboxWrite(unsigned offset, uint8_t value);
	void mailboxRegWrite(uint8_t reg, uint8_t value);
	void paintMailbox(uint8_t* dst) const;
	void refreshMailboxView();

	// Builds a FujiBus request from the Z80-side TX stream (NPARAM x
	// {1-byte size tag, LE value}, then the payload -- mirrors
	// zxmail.inc's own MBPARB/MBPARW) and queues it, SLIP-framed, for
	// pump() to send. seq is what mbAckSeq_ becomes once a reply lands.
	void sendMailboxTransaction(uint8_t seq);
	void handleReplyFrame(const std::vector<uint8_t>& frame);
	static bool tryExtractSlipFrame(std::vector<uint8_t>& buf, std::vector<uint8_t>& outFrame);
	static uint8_t fujiChecksum(const uint8_t* data, size_t len);
	static std::vector<uint8_t> fujiBuildRequest(uint8_t device, uint8_t command,
			const std::vector<std::pair<uint8_t, uint32_t>>& params,
			const uint8_t* payload, size_t payloadLen);
	static std::vector<uint8_t> slipEncode(const std::vector<uint8_t>& frame);

	bool enabled_ = false;

	std::vector<uint8_t> rom_;    // kRomPages * kSlotSize bytes at most, pages 0x00-0x1F
	uint8_t ram_[kSlotSize] = {}; // the one RAM page, 0xC0
	std::string romPath_;

	uint8_t model_ = 0; // ZX_MODEL_UNKNOWN until setMachineModel() is called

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

	// Mailbox protocol state (Z80-visible via the painted fields above).
	uint8_t mbDevice_ = 0, mbCmd_ = 0, mbNParam_ = 0;
	std::vector<uint8_t> mbTxStream_;
	uint8_t mbAckSeq_ = 0, mbStatus_ = 0, mbErr_ = 0, mbReplyCmd_ = 0;
	uint16_t mbRxLen_ = 0;
	std::vector<uint8_t> mbReplyData_;
	uint8_t pendingSeq_ = 0; // which SEQ a reply-in-flight will complete

	// The TCP socket to the mailbox's own backend (Phase 3: a real
	// `fujinet` RS232 build; see connectTo()'s own comment).
	int sockFd_ = -1;
	std::vector<uint8_t> txQueue_; // SLIP-framed bytes waiting to go out
	std::vector<uint8_t> rxBuf_;   // raw incoming bytes, not yet split into frames
	std::string lastHost_;
	int lastPort_ = 0;
};
