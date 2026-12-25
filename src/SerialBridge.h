#pragma once
#include "Wd2123.h"
#include <cstdint>
#include <cstdio>
#include <string>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <fcntl.h>

// Shared TCP transport for one WD2123 serial channel (src/Wd2123.h) --
// extracted after the identical accept/recv/push/pop/send/drop shape was
// independently hand-written twice: Fdd3000.cpp's own SerialListener/
// acceptSerialIfIdle()/dropSerialClient()/pumpSerial() (in-process) and
// fdd3000_station/main.cpp's own Listener/pumpSerialSocket() (standalone).
// Both now share this one class -- see Fdd3000::pumpSerial() and
// fdd3000_station/main.cpp's main loop for the two call sites.
//
// Deliberately NOT used for the link/debug/monitor ports -- those have
// their own per-mode constraints that don't fit this shape: link needs a
// single-byte-only desync guard (pumpLinkSocket()'s own comment), debug
// needs line buffering, monitor goes through MonitorLink + a VT52 filter
// instead of a Wd2123 channel.
class SerialBridge {
public:
	~SerialBridge()
	{
		if (clientFd_ >= 0) close(clientFd_);
		if (listenFd_ >= 0) close(listenFd_);
	}

	bool listenOn(int port, const char* label)
	{
		label_ = label;
		listenFd_ = socket(AF_INET, SOCK_STREAM, 0);
		if (listenFd_ < 0) return false;
		int opt = 1;
		setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
		sockaddr_in addr{};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = INADDR_ANY;
		addr.sin_port = htons((uint16_t)port);
		if (bind(listenFd_, (sockaddr*)&addr, sizeof(addr)) < 0) { close(listenFd_); listenFd_ = -1; return false; }
		if (listen(listenFd_, 1) < 0) { close(listenFd_); listenFd_ = -1; return false; }
		fcntl(listenFd_, F_SETFL, O_NONBLOCK);
		port_ = port;
		return true;
	}

	bool isBound() const { return listenFd_ >= 0; }
	int port() const { return port_; }

	// --serial-auto-xon (see Fdd3000.h's own comment for the full
	// rationale, shared verbatim by both the in-process and standalone
	// callers): makes a connecting TCP client look like an always-ready
	// real RS232 device by injecting a synthetic XON (0x11) into the
	// station's RX once the channel is actually open for reading. OFF by
	// default.
	void setAutoXon(bool on) { autoXon_ = on; }

	// Accepts a pending client if idle, sets/clears carrier-detect on
	// connect/disconnect, drains its socket into serial.pushRxByte(channel,
	// ...), then drains serial.popTxByte(channel, ...) out to the socket.
	// Call once per pacing tick -- per-frame in-process
	// (Fdd3000::pumpSerial(), 50Hz), per-batch standalone (fdd3000_station's
	// main loop) -- the cadence is the caller's own concern, not this
	// class's.
	void pump(Wd2123& serial, int channel)
	{
		bool wasConnected = clientFd_ >= 0;
		acceptIfIdle();
		if (clientFd_ >= 0 && !wasConnected) {
			serial.setCarrierPresent(channel, true);
			if (autoXon_) pendingAutoXon_ = true;
		}
		if (clientFd_ < 0) return;

		// Fire the pending auto-xon as soon as (not before) the channel is
		// actually open for reading -- see Wd2123::isRxEnabled()'s own
		// comment for why this can't just happen once, right at accept
		// time.
		if (pendingAutoXon_ && serial.isRxEnabled(channel)) {
			serial.pushRxByte(channel, 0x11);
			pendingAutoXon_ = false;
		}

		uint8_t buf[256];
		ssize_t n = recv(clientFd_, buf, sizeof(buf), 0);
		if (n == 0) {
			dropClient();
			serial.setCarrierPresent(channel, false);
			pendingAutoXon_ = false;
		} else if (n > 0) {
			for (ssize_t i = 0; i < n; i++) serial.pushRxByte(channel, buf[i]);
		}

		uint8_t out[256];
		size_t outLen = 0;
		uint8_t b;
		while (outLen < sizeof(out) && serial.popTxByte(channel, b)) out[outLen++] = b;
		if (outLen > 0) {
			if (send(clientFd_, out, outLen, 0) < 0) {
				dropClient();
				serial.setCarrierPresent(channel, false);
				pendingAutoXon_ = false;
			}
		}
	}

private:
	void acceptIfIdle()
	{
		if (clientFd_ >= 0 || listenFd_ < 0) return;
		int fd = accept(listenFd_, nullptr, nullptr);
		if (fd >= 0) {
			fcntl(fd, F_SETFL, O_NONBLOCK);
			int one = 1;
			setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
			clientFd_ = fd;
			fprintf(stderr, "SerialBridge[%s]: client connected\n", label_.c_str());
		}
	}

	void dropClient()
	{
		if (clientFd_ >= 0) {
			close(clientFd_);
			clientFd_ = -1;
			fprintf(stderr, "SerialBridge[%s]: client disconnected\n", label_.c_str());
		}
	}

	int listenFd_ = -1;
	int clientFd_ = -1;
	int port_ = 0;
	std::string label_;
	bool autoXon_ = false;
	bool pendingAutoXon_ = false; // see setAutoXon()'s own comment
};
