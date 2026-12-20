#include "FujiNetZx.h"
#include <cstdio>
#include <cstring>

FujiNetZx::FujiNetZx()
{
	initPlaceholderRom();
	onReset(true); // same defaults a power-on would set
}

// Hand-assembled, clean-room (same idea as Dandanator::initPlaceholderRom()
// -- not a dump of any real FujiNet ROM, no copyrighted content): exercises
// the bus logic alone -- the CONTROL port's status byte, PAGE_A/PAGE_B slot
// switching, a RAM page shown consistently through two different windows,
// ROM write-protection, and the kTrapExit "leave" M1 trap -- without any
// mailbox/network protocol (that's Phase 2/3). Lives entirely in page 0
// (slot 0, fixed at 0x0000-0x0FFF); pages 1/2 stay all-zero (NOP), same
// "harmless if ever shown" convention Dandanator's other banks use.
//
//   0000: 3E 04         LD A,4            ; border = green ("alive, window paged in")
//   0002: D3 FE         OUT (0xFE),A
//   0004: 3E 20         LD A,0x20         ; BORDCR mirror, colour<<3 (see Dandanator.cpp)
//   0006: 32 48 5C      LD (0x5C48),A
//   0009: 01 3B 2A      LD BC,0x2A3B      ; CONTROL port
//   000C: ED 78         IN A,(C)          ; expect 0xA1 (ID 0xA0 | paged bit)
//   000E: 32 00 C0      LD (0xC000),A     ; stash for MEM-based verification
//   0011: 01 3B 28      LD BC,0x283B      ; PAGE_A -> slot 1
//   0014: 3E C0         LD A,0xC0         ; select the RAM page
//   0016: ED 79         OUT (C),A
//   0018: 3E AA         LD A,0xAA         ; marker byte
//   001A: 32 00 10      LD (0x1000),A     ; write into slot 1 (now RAM)
//   001D: 3A 00 10      LD A,(0x1000)     ; read back
//   0020: 32 01 C0      LD (0xC001),A     ; stash (expect 0xAA)
//   0023: 01 3B 29      LD BC,0x293B      ; PAGE_B -> slot 2
//   0026: 3E C0         LD A,0xC0         ; the SAME physical RAM page into slot 2 too
//   0028: ED 79         OUT (C),A
//   002A: 3A 00 20      LD A,(0x2000)     ; slot 2's view of that same page
//   002D: 32 02 C0      LD (0xC002),A     ; stash (expect 0xAA: one page, two windows)
//   0030: 3E 02         LD A,2            ; PAGE_B -> ROM page 2 (read-only)
//   0032: 01 3B 29      LD BC,0x293B
//   0035: ED 79         OUT (C),A
//   0037: 3E 55         LD A,0x55
//   0039: 32 00 20      LD (0x2000),A     ; write into ROM -- must be silently dropped
//   003C: 3E C0         LD A,0xC0         ; PAGE_B -> RAM again, to check the drop held
//   003E: 01 3B 29      LD BC,0x293B
//   0041: ED 79         OUT (C),A
//   0043: 3A 00 20      LD A,(0x2000)     ; expect 0xAA again, NOT 0x55
//   0046: 32 03 C0      LD (0xC003),A     ; stash
//   0049: 21 00 80      LD HL,0x8000      ; build a landing pad in host RAM (outside our window)
//   004C: 36 3E         LD (HL),0x3E      ; 'LD A,n' opcode
//   004E: 23            INC HL
//   004F: 36 03         LD (HL),3         ; operand: border = magenta ("leave trap worked")
//   0051: 23            INC HL
//   0052: 36 D3         LD (HL),0xD3      ; 'OUT (n),A' opcode
//   0054: 23            INC HL
//   0055: 36 FE         LD (HL),0xFE      ; operand: port 0xFE
//   0057: 23            INC HL
//   0058: 36 18         LD (HL),0x18      ; 'JR' opcode
//   005A: 23            INC HL
//   005B: 36 FE         LD (HL),0xFE      ; displacement -2 ("JR $")
//   005D: 31 FF FF      LD SP,0xFFFF      ; a safe stack -- top of the 48K RAM
//   0060: 21 00 80      LD HL,0x8000
//   0063: E5            PUSH HL           ; RET at the leave trap lands here
//   0064: C3 7C 00      JP 0x007C         ; this fetch triggers the LEAVE trap
//   007C: C9            RET               ; poked in separately below -- the trapped fetch
void FujiNetZx::initPlaceholderRom()
{
	rom_.assign(kRomPages * kSlotSize, 0x00);
	static const uint8_t code[] = {
		0x3E, 0x04, 0xD3, 0xFE, 0x3E, 0x20, 0x32, 0x48, 0x5C,
		0x01, 0x3B, 0x2A, 0xED, 0x78, 0x32, 0x00, 0xC0,
		0x01, 0x3B, 0x28, 0x3E, 0xC0, 0xED, 0x79,
		0x3E, 0xAA, 0x32, 0x00, 0x10, 0x3A, 0x00, 0x10, 0x32, 0x01, 0xC0,
		0x01, 0x3B, 0x29, 0x3E, 0xC0, 0xED, 0x79,
		0x3A, 0x00, 0x20, 0x32, 0x02, 0xC0,
		0x3E, 0x02, 0x01, 0x3B, 0x29, 0xED, 0x79,
		0x3E, 0x55, 0x32, 0x00, 0x20,
		0x3E, 0xC0, 0x01, 0x3B, 0x29, 0xED, 0x79,
		0x3A, 0x00, 0x20, 0x32, 0x03, 0xC0,
		0x21, 0x00, 0x80,
		0x36, 0x3E, 0x23, 0x36, 0x03, 0x23, 0x36, 0xD3, 0x23,
		0x36, 0xFE, 0x23, 0x36, 0x18, 0x23, 0x36, 0xFE,
		0x31, 0xFF, 0xFF, 0x21, 0x00, 0x80, 0xE5,
		0xC3, 0x7C, 0x00
	};
	memcpy(rom_.data(), code, sizeof(code));
	rom_[kTrapExit] = 0xC9; // RET
}

bool FujiNetZx::loadRom(const char* path)
{
	FILE* pf = fopen(path, "rb");
	if (pf == NULL) {
		fprintf(stderr, "FujiNetZx::loadRom: cannot open %s\n", path);
		return false;
	}
	std::vector<uint8_t> buf;
	uint8_t chunk[4096];
	size_t n;
	while ((n = fread(chunk, 1, sizeof(chunk), pf)) > 0)
		buf.insert(buf.end(), chunk, chunk + n);
	fclose(pf);
	if (buf.empty() || (buf.size() % kSlotSize) != 0 || buf.size() > kRomPages * kSlotSize) {
		fprintf(stderr, "FujiNetZx::loadRom: %s must be a nonzero multiple of %u bytes, up to %u\n",
		        path, kSlotSize, kRomPages * kSlotSize);
		return false;
	}
	rom_ = std::move(buf);
	romPath_ = path;
	printf("FujiNetZx::loadRom: loaded %zu bytes (%zu pages) from %s\n",
	       rom_.size(), rom_.size() / kSlotSize, path);
	return true;
}

const uint8_t* FujiNetZx::pageReadPtr(uint8_t page) const
{
	if (page < kRomPages)
		return &rom_[page * kSlotSize];
	if (page == kRamPage)
		return ram_;
	return nullptr;
}

uint8_t* FujiNetZx::pageWritePtr(uint8_t page)
{
	if (page == kRamPage)
		return ram_;
	return nullptr; // ROM pages: real hardware's own page_wr[] is NULL for these too
}

void FujiNetZx::composeBank(MemoryMap::Bank& bank, unsigned slotLo, unsigned slotHi)
{
	static const uint8_t kUnmapped[kSlotSize] = {}; // no page selected here in Phase 1 -- reads as zero
	const uint8_t* lo = pageReadPtr(slotPage_[slotLo]);
	const uint8_t* hi = pageReadPtr(slotPage_[slotHi]);
	memcpy(bank.data, lo ? lo : kUnmapped, kSlotSize);
	memcpy(bank.data + kSlotSize, hi ? hi : kUnmapped, kSlotSize);
	bank.isRom = true; // see onMemoryWrite()'s own comment for why writes are handled by hand instead
}

void FujiNetZx::applyPaging(MemoryMap& memory)
{
	if (!paged_) {
		memory.setRomcsAsserted(false);
		return;
	}
	composeBank(bank0_, 0, 1);
	composeBank(bank1_, 2, 3);
	memory.mapPage(0, &bank0_);
	memory.mapPage(1, &bank1_);
	memory.setRomcsAsserted(true);
}

bool FujiNetZx::in(uint16_t port, uint8_t& value)
{
	if (!enabled_ || port != kPortControl)
		return false;
	value = (uint8_t)(kStatusId | (paged_ ? kStatusPaged : 0));
	return true;
}

bool FujiNetZx::out(uint16_t port, uint8_t value)
{
	if (!enabled_)
		return false;
	switch (port) {
	case kPortPageA:
		slotPage_[1] = value;
		pendingApply_ = true; // applied on the next onInstructionFetch(), see FujiNetZx.h
		return true;
	case kPortPageB:
		slotPage_[2] = value;
		pendingApply_ = true;
		return true;
	case kPortControl:
		paged_ = (value & kCtlPaged) != 0;
		pendingApply_ = true;
		// bit2 (ZX_CTL_NMI_DONE) is a no-op here -- no NMI button modeled in Phase 1
		return true;
	default:
		return false;
	}
}

void FujiNetZx::onMemoryWrite(uint16_t addr, uint8_t value, MemoryMap& memory)
{
	(void)memory;
	if (!enabled_ || !paged_ || addr >= 0x4000)
		return;
	unsigned slot = addr >> 12;
	unsigned offset = addr & (kSlotSize - 1);
	uint8_t* wr = pageWritePtr(slotPage_[slot]);
	if (!wr)
		return; // ROM-backed slot: real hardware drops this write too
	wr[offset] = value;
	// Keep the live composite bank in sync so an immediate peek8() sees it --
	// MemoryMap::poke8() itself never touches bank0_/bank1_'s data here,
	// since composeBank() always sets isRom=true (see its own comment).
	MemoryMap::Bank& bank = (slot < 2) ? bank0_ : bank1_;
	unsigned bankOffset = (slot & 1) * kSlotSize + offset;
	bank.data[bankOffset] = value;
}

void FujiNetZx::onInstructionFetch(uint16_t pc, MemoryMap& memory, uint32_t tstates)
{
	(void)tstates;
	if (!enabled_)
		return;

	if (pendingApply_) {
		pendingApply_ = false;
		applyPaging(memory);
	}

	if (!paged_) {
		// ENTER applies synchronously, right here: THIS fetch (at pc) must
		// already read from the freshly paged-in window, unlike the LEAVE
		// case below. Matches the real chip's own zx_m1_take() timing.
		bool enter = (pc >= kTrapEntryLo && pc <= kTrapEntryHi)
		          || (rst8On_ && pc == kTrapRst8);
		if (enter) {
			paged_ = true;
			applyPaging(memory);
		}
		return;
	}

	if (pc == kTrapExit) {
		// Deferred: THIS fetch's own opcode byte (the RET the placeholder
		// ROM puts at kTrapExit) still has to come from the still-paged-in
		// window -- applyPaging() only runs at the top of the NEXT call,
		// once pendingApply_ is picked up there. Matches the real chip's
		// own zx_read_done(), which flips paged off only once the fetch's
		// byte has already been read.
		paged_ = false;
		pendingApply_ = true;
	}
}

void FujiNetZx::onReset(bool hard)
{
	if (hard)
		memset(ram_, 0x00, sizeof(ram_)); // power-cycle only -- a plain Z80 reset leaves the RAM page alone
	slotPage_[0] = 0x00;
	slotPage_[1] = 0x01;
	slotPage_[2] = 0x02;
	slotPage_[3] = kRamPage;
	paged_ = true; // Phase 1 simplification: boot straight into the stub ROM, see FujiNetZx.h
	pendingApply_ = true; // picked up by the very next onInstructionFetch()
}

std::string FujiNetZx::debugCommand(const std::vector<std::string>& toks)
{
	if (toks.empty() || toks[0] != "FUJINETZX")
		return std::string();
	char out[160];
	snprintf(out, sizeof(out),
	         "OK enabled=%d paged=%d slot0=%02X slot1=%02X slot2=%02X slot3=%02X",
	         enabled_ ? 1 : 0, paged_ ? 1 : 0,
	         slotPage_[0], slotPage_[1], slotPage_[2], slotPage_[3]);
	return out;
}
