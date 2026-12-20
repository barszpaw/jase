#include "FujiNetZx.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>

FujiNetZx::FujiNetZx()
{
	initPlaceholderRom();
	onReset(true); // same defaults a power-on would set
}

FujiNetZx::~FujiNetZx()
{
	if (sockFd_ >= 0)
		close(sockFd_);
}

// Same shape as ZiFi::connectTo(): a plain blocking connect() to get a
// clear failure at startup, then non-blocking for every pump() afterward.
bool FujiNetZx::connectTo(const char* host, int port)
{
	if (sockFd_ >= 0) {
		close(sockFd_);
		sockFd_ = -1;
	}
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return false;
	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
		close(fd);
		return false;
	}
	if (connect(fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
		fprintf(stderr, "FujiNetZx: connect to %s:%d failed\n", host, port);
		close(fd);
		return false;
	}
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	fcntl(fd, F_SETFL, O_NONBLOCK);
	sockFd_ = fd;
	lastHost_ = host;
	lastPort_ = port;
	printf("FujiNetZx: connected to %s:%d\n", host, port);
	return true;
}

bool FujiNetZx::reconnect()
{
	if (lastHost_.empty() || lastPort_ <= 0)
		return false;
	txQueue_.clear();
	rxBuf_.clear();
	return connectTo(lastHost_.c_str(), lastPort_);
}

void FujiNetZx::pump()
{
	if (sockFd_ < 0)
		return;

	while (!txQueue_.empty()) {
		ssize_t n = send(sockFd_, txQueue_.data(), txQueue_.size(), 0);
		if (n > 0)
			txQueue_.erase(txQueue_.begin(), txQueue_.begin() + n);
		else
			break; // EAGAIN or error -- try again next frame
	}

	uint8_t buf[2048];
	for (;;) {
		ssize_t n = recv(sockFd_, buf, sizeof(buf), 0);
		if (n == 0) {
			close(sockFd_);
			sockFd_ = -1;
			break;
		}
		if (n < 0)
			break;
		rxBuf_.insert(rxBuf_.end(), buf, buf + n);
	}

	std::vector<uint8_t> frame;
	while (tryExtractSlipFrame(rxBuf_, frame))
		handleReplyFrame(frame);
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

bool FujiNetZx::loadConfig(const char* path)
{
	FILE* pf = fopen(path, "rb");
	if (pf == NULL) {
		fprintf(stderr, "FujiNetZx::loadConfig: cannot open %s\n", path);
		return false;
	}
	std::vector<uint8_t> buf;
	uint8_t chunk[4096];
	size_t n;
	while ((n = fread(chunk, 1, sizeof(chunk), pf)) > 0)
		buf.insert(buf.end(), chunk, chunk + n);
	fclose(pf);
	if (buf.empty() || (buf.size() % kSlotSize) != 0 || buf.size() > kConfigPages * kSlotSize) {
		fprintf(stderr, "FujiNetZx::loadConfig: %s must be a nonzero multiple of %u bytes, up to %u\n",
		        path, kSlotSize, kConfigPages * kSlotSize);
		return false;
	}
	cfg_ = std::move(buf);
	configPath_ = path;
	printf("FujiNetZx::loadConfig: loaded %zu bytes (%zu pages) from %s\n",
	       cfg_.size(), cfg_.size() / kSlotSize, path);
	return true;
}

const uint8_t* FujiNetZx::pageReadPtr(uint8_t page) const
{
	if (page < kRomPages)
		return &rom_[page * kSlotSize];
	if (page >= kPageConfig && page < kPageConfig + kConfigPages) {
		unsigned idx = page - kPageConfig;
		unsigned offset = idx * kSlotSize;
		return (offset + kSlotSize <= cfg_.size()) ? &cfg_[offset] : nullptr;
	}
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
	copySlotInto(bank.data, slotPage_[slotLo]);
	copySlotInto(bank.data + kSlotSize, slotPage_[slotHi]);
	bank.isRom = true; // see onMemoryWrite()'s own comment for why writes are handled by hand instead
}

void FujiNetZx::copySlotInto(uint8_t* dst, uint8_t page) const
{
	static const uint8_t kUnmapped[kSlotSize] = {}; // no page selected here -- reads as zero
	if (page == kPageMailbox) {
		// Painted below by refreshMailboxView(), called right after
		// composeBank() in applyPaging() -- this copy is just a safe
		// placeholder for the rare instant between the two.
		memcpy(dst, kUnmapped, kSlotSize);
		return;
	}
	const uint8_t* src = pageReadPtr(page);
	memcpy(dst, src ? src : kUnmapped, kSlotSize);
}

void FujiNetZx::applyPaging(MemoryMap& memory)
{
	if (!paged_) {
		memory.setRomcsAsserted(false);
		return;
	}
	composeBank(bank0_, 0, 1);
	composeBank(bank1_, 2, 3);
	refreshMailboxView(); // paints the mailbox's live state, if any slot selects it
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
	if (slotPage_[slot] == kPageMailbox) {
		mailboxWrite(offset, value);
		return;
	}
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

// --- Phase 2: the mailbox protocol ------------------------------------

void FujiNetZx::mailboxWrite(unsigned offset, uint8_t value)
{
	if (offset >= kMbRegBase1 && offset < kMbRegBase1 + 0x100) {
		mailboxRegWrite((uint8_t)(offset - kMbRegBase1), value);
		return;
	}
	if (offset >= kMbRegBase2 && offset < kMbRegBase2 + 0x100) {
		mailboxRegWrite((uint8_t)(offset - kMbRegBase2), value); // "does the same", per fuji_mailbox.h
		return;
	}
	if (offset >= kMbTxBase && offset < kMbTxBase + 0x100) {
		if (mbTxStream_.size() < kFujiTxMax)
			mbTxStream_.push_back(value);
		return;
	}
	// The reply window (0x000-0x3FF) and status fields (0x400-0x4FF) are
	// read-only from the Z80's own perspective -- same as a real ROM
	// page, a write there is silently dropped.
}

void FujiNetZx::mailboxRegWrite(uint8_t reg, uint8_t value)
{
	if (reg >= kRegCardArg && reg < kRegCardArg + kNumCardArgs) {
		cardArg_[reg - kRegCardArg] = value;
		refreshMailboxView();
		return;
	}
	switch (reg) {
	case kRegDevice: mbDevice_ = value; break;
	case kRegCmd: mbCmd_ = value; break;
	case kRegNParam: mbNParam_ = value; break;
	case kRegDataRst: mbTxStream_.clear(); break; // any value rewinds the TX stream
	case kRegRxSlice: break; // Phase 2: single-slice replies only, see kMbReplySliceLen's own comment
	case kRegSeq:
		if (value != 0 && value != mbAckSeq_)
			sendMailboxTransaction(value);
		break;
	case kRegCardCmd: cardCmd_ = value; break;
	case kRegCardSeq:
		if (value != 0 && value != cmdSeq_)
			handleCardCommand(value);
		break;
	default:
		break; // FN_REG_BOOTLOCK/BOOTSEL_1/2: not needed yet
	}
	refreshMailboxView();
}

// Unlike sendMailboxTransaction()'s FujiBus path, a card command never
// leaves the card -- it's the RP2354B's own settings/reset logic, not the
// ESP32-S3's -- so this completes synchronously, in the same call that
// landed the triggering SEQ write (matching zxmail.inc's own MBCARD,
// which busy-waits for FN_R_CMD_SEQ to echo and gets it near-instantly
// on real hardware too).
void FujiNetZx::handleCardCommand(uint8_t seq)
{
	switch (cardCmd_) {
	case kCardCmdSettings: {
		uint8_t setBits = cardArg_[0];
		uint8_t clearBits = cardArg_[1];
		settings_ = (uint8_t)((settings_ | setBits) & (uint8_t)~clearBits & (uint8_t)~forced_);
		cmdErr_ = kCerrOk;
		break;
	}
	case kCardCmdReset:
		// Real hardware pulses /RESET and reboots into the target in
		// cardArg_[0] (ZX_RESET_BASIC/CONFIG/STAGED). Acknowledged so
		// MBCARD doesn't time out, but FujiNetZx doesn't yet trigger an
		// actual Z80 reset here -- a real gap (the NMI menu's "Reset to
		// BASIC"/"Reset to CONFIG" options silently do nothing useful),
		// documented in docs/FujiNetZx/fujinet_zx_notes.md, not hidden.
		cmdErr_ = kCerrOk;
		break;
	default:
		cmdErr_ = kCerrBadCmd;
		break;
	}
	cmdSeq_ = seq;
	refreshMailboxView();
}

void FujiNetZx::paintMailbox(uint8_t* dst) const
{
	memset(dst, 0x00, kSlotSize);
	size_t n = mbReplyData_.size();
	if (n > kMbReplySliceLen)
		n = kMbReplySliceLen;
	memcpy(dst, mbReplyData_.data(), n);
	dst[kMbAckSeq] = mbAckSeq_;
	dst[kMbStatusByte] = mbStatus_;
	dst[kMbErr] = mbErr_;
	dst[kMbReplyCmd] = mbReplyCmd_;
	dst[kMbRxLenLo] = (uint8_t)(mbRxLen_ & 0xFF);
	dst[kMbRxLenHi] = (uint8_t)(mbRxLen_ >> 8);
	dst[kMbMagic0] = 'F';
	dst[kMbMagic1] = 'N';
	dst[kMbProtoVer] = 1;
	dst[kMbModel] = model_;
	dst[kMbCmdSeq] = cmdSeq_;
	dst[kMbCmdErr] = cmdErr_;
	dst[kMbSettings] = settings_;
	dst[kMbForced] = forced_;
}

void FujiNetZx::refreshMailboxView()
{
	if (sockFd_ >= 0)
		mbStatus_ |= kMbStatusLink;
	else
		mbStatus_ &= (uint8_t)~kMbStatusLink;
	for (unsigned slot = 0; slot < kNumSlots; slot++) {
		if (slotPage_[slot] != kPageMailbox)
			continue;
		MemoryMap::Bank& bank = (slot < 2) ? bank0_ : bank1_;
		paintMailbox(bank.data + (slot & 1) * kSlotSize);
	}
}

// Parses the Z80-side TX stream (NPARAM x {1-byte size tag, LE value},
// then the payload -- mirrors zxmail.inc's own MBPARB/MBPARW, a fact
// about the wire layout, not copied code) and re-encodes it as a real
// FujiBus/SLIP frame for pump() to send.
void FujiNetZx::sendMailboxTransaction(uint8_t seq)
{
	std::vector<std::pair<uint8_t, uint32_t>> params;
	size_t pos = 0;
	bool malformed = false;
	for (uint8_t i = 0; i < mbNParam_ && !malformed; i++) {
		if (pos >= mbTxStream_.size()) { malformed = true; break; }
		uint8_t size = mbTxStream_[pos++];
		if (size != 1 && size != 2 && size != 4) { malformed = true; break; }
		if (pos + size > mbTxStream_.size()) { malformed = true; break; }
		uint32_t value = 0;
		for (uint8_t b = 0; b < size; b++)
			value |= (uint32_t)mbTxStream_[pos++] << (8 * b);
		params.push_back(std::make_pair(size, value));
	}

	if (malformed) {
		mbErr_ = kFujiErrBadFrame;
		mbAckSeq_ = seq;
		mbStatus_ &= (uint8_t)~kMbStatusBusy;
		return;
	}
	if (sockFd_ < 0) {
		mbErr_ = kFujiErrNoLink;
		mbAckSeq_ = seq;
		mbStatus_ &= (uint8_t)~kMbStatusBusy;
		return;
	}

	const uint8_t* payload = mbTxStream_.data() + pos;
	size_t payloadLen = mbTxStream_.size() - pos;
	std::vector<uint8_t> frame = fujiBuildRequest(mbDevice_, mbCmd_, params, payload, payloadLen);
	std::vector<uint8_t> slip = slipEncode(frame);
	txQueue_.insert(txQueue_.end(), slip.begin(), slip.end());
	pendingSeq_ = seq;
	mbStatus_ |= kMbStatusBusy;
}

void FujiNetZx::handleReplyFrame(const std::vector<uint8_t>& frame)
{
	if (frame.size() < 6)
		return; // too short to be a valid header -- drop
	std::vector<uint8_t> z = frame;
	z[4] = 0;
	if (fujiChecksum(z.data(), z.size()) != frame[4])
		return; // bad checksum -- drop
	uint16_t length = (uint16_t)(frame[2] | (frame[3] << 8));
	if (length != frame.size())
		return; // length mismatch -- drop

	uint8_t command = frame[1];
	size_t pos = 6;
	uint8_t desc = frame[5];
	static const uint8_t kFieldSize[8] = {0, 1, 1, 1, 1, 2, 2, 4};
	static const uint8_t kNumFields[8] = {0, 1, 2, 3, 4, 1, 2, 1};
	// Skips any descriptor-encoded params (a real reply never carries
	// any -- fb_reply_t is device+command+payload only -- but a general
	// decoder has to walk the descriptor chain correctly regardless).
	for (;;) {
		unsigned code = desc & 0x07;
		unsigned advance = (unsigned)kFieldSize[code] * kNumFields[code];
		if (pos + advance > frame.size())
			return; // malformed -- drop
		pos += advance;
		if (!(desc & 0x80))
			break;
		if (pos >= frame.size())
			return;
		desc = frame[pos++];
	}

	size_t payloadLen = frame.size() - pos;
	if (payloadLen > kMbReplySliceLen)
		payloadLen = kMbReplySliceLen; // Phase 2: single slice only

	mbReplyData_.assign(frame.data() + pos, frame.data() + pos + payloadLen);
	mbReplyCmd_ = command;
	mbRxLen_ = (uint16_t)payloadLen;
	mbErr_ = kFujiErrOk;
	mbAckSeq_ = pendingSeq_;
	mbStatus_ &= (uint8_t)~kMbStatusBusy;
	refreshMailboxView();
}

bool FujiNetZx::tryExtractSlipFrame(std::vector<uint8_t>& buf, std::vector<uint8_t>& outFrame)
{
	for (;;) {
		auto start = std::find(buf.begin(), buf.end(), kSlipEnd);
		if (start == buf.end())
			return false;
		auto stop = std::find(start + 1, buf.end(), kSlipEnd);
		if (stop == start + 1) {
			buf.erase(buf.begin(), start + 1); // back-to-back ENDs: resync
			continue;
		}
		if (stop == buf.end())
			return false; // incomplete -- wait for more bytes
		outFrame.clear();
		for (auto it = start + 1; it != stop; ++it) {
			if (*it == kSlipEsc && (it + 1) != stop) {
				++it;
				outFrame.push_back(*it == kSlipEscEnd ? kSlipEnd : kSlipEsc);
			} else {
				outFrame.push_back(*it);
			}
		}
		buf.erase(buf.begin(), stop + 1);
		return true;
	}
}

uint8_t FujiNetZx::fujiChecksum(const uint8_t* data, size_t len)
{
	// A standard 8-bit additive checksum with carry fold -- the same
	// family as the classic Internet checksum, not FujiNet-specific.
	unsigned chk = 0;
	for (size_t i = 0; i < len; i++) {
		chk += data[i];
		chk = (chk >> 8) + (chk & 0xFF);
	}
	return (uint8_t)(chk & 0xFF);
}

// One descriptor byte per parameter (size 1/2/4 -> code 0x01/0x05/0x07).
// The wire format also allows packing several same-size params under one
// descriptor (a run-length optimization), but any compliant decoder has
// to accept both forms, so building the simple way is always valid --
// matches how the reference Python client's own builder behaves too.
std::vector<uint8_t> FujiNetZx::fujiBuildRequest(uint8_t device, uint8_t command,
		const std::vector<std::pair<uint8_t, uint32_t>>& params,
		const uint8_t* payload, size_t payloadLen)
{
	std::vector<uint8_t> descs, values;
	for (size_t i = 0; i < params.size(); i++) {
		uint8_t size = params[i].first;
		uint8_t code = (size == 1) ? 0x01 : (size == 2) ? 0x05 : 0x07;
		descs.push_back(code);
		for (uint8_t b = 0; b < size; b++)
			values.push_back((uint8_t)(params[i].second >> (8 * b)));
	}
	if (descs.empty())
		descs.push_back(0x00);
	for (size_t i = 0; i + 1 < descs.size(); i++)
		descs[i] = (uint8_t)(descs[i] | 0x80);

	std::vector<uint8_t> frame;
	frame.push_back(device);
	frame.push_back(command);
	frame.push_back(0); // length lo, patched below
	frame.push_back(0); // length hi
	frame.push_back(0); // checksum, patched below
	frame.insert(frame.end(), descs.begin(), descs.end());
	frame.insert(frame.end(), values.begin(), values.end());
	if (payload && payloadLen)
		frame.insert(frame.end(), payload, payload + payloadLen);

	frame[2] = (uint8_t)(frame.size() & 0xFF);
	frame[3] = (uint8_t)(frame.size() >> 8);
	frame[4] = fujiChecksum(frame.data(), frame.size());
	return frame;
}

std::vector<uint8_t> FujiNetZx::slipEncode(const std::vector<uint8_t>& frame)
{
	std::vector<uint8_t> out;
	out.push_back(kSlipEnd);
	for (size_t i = 0; i < frame.size(); i++) {
		uint8_t b = frame[i];
		if (b == kSlipEnd) { out.push_back(kSlipEsc); out.push_back(kSlipEscEnd); }
		else if (b == kSlipEsc) { out.push_back(kSlipEsc); out.push_back(kSlipEscEsc); }
		else out.push_back(b);
	}
	out.push_back(kSlipEnd);
	return out;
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
		          || (rst8Enabled() && pc == kTrapRst8);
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

	// Mailbox protocol session state doesn't survive either kind of
	// reset -- no documented real-hardware fact says otherwise (unlike
	// Fdd3000's host RAM), and a Z80 reset obviously interrupts whatever
	// BASIC/% session was using it. The TCP connection itself is left
	// alone (a CLI/debug-protocol concern, not a Z80-reset concern).
	mbDevice_ = mbCmd_ = mbNParam_ = 0;
	mbTxStream_.clear();
	mbAckSeq_ = mbErr_ = mbReplyCmd_ = 0;
	mbStatus_ = 0;
	mbRxLen_ = 0;
	mbReplyData_.clear();
	pendingSeq_ = 0;

	// Card-command transaction state is session state too (same reasoning
	// as the mailbox fields above). settings_/forced_ are deliberately NOT
	// touched here -- real hardware keeps them in flash across a reset,
	// and the whole point of this fix was a toggle that's supposed to
	// stick (see handleCardCommand()'s own comment).
	memset(cardArg_, 0, sizeof(cardArg_));
	cardCmd_ = 0;
	cmdSeq_ = 0;
	cmdErr_ = 0;
}

std::string FujiNetZx::debugCommand(const std::vector<std::string>& toks)
{
	if (toks.empty() || toks[0] != "FUJINETZX")
		return std::string();
	if (toks.size() >= 2 && toks[1] == "RECONNECT")
		return reconnect() ? "OK" : "ERR not previously connected";
	if (toks.size() >= 4 && toks[1] == "CONNECT")
		return connectTo(toks[2].c_str(), atoi(toks[3].c_str())) ? "OK" : "ERR connect failed";
	char out[220];
	snprintf(out, sizeof(out),
	         "OK enabled=%d paged=%d slot0=%02X slot1=%02X slot2=%02X slot3=%02X "
	         "link=%d device=%02X cmd=%02X ackseq=%02X status=%02X err=%02X rxlen=%u",
	         enabled_ ? 1 : 0, paged_ ? 1 : 0,
	         slotPage_[0], slotPage_[1], slotPage_[2], slotPage_[3],
	         sockFd_ >= 0 ? 1 : 0, mbDevice_, mbCmd_, mbAckSeq_, mbStatus_, mbErr_,
	         (unsigned)mbRxLen_);
	return out;
}
