#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "Gopher.h"
#include "Tnfs.h"

class MinZX;

// JASE-native on-screen menu/OSD -- inspired by fusex's ui/widget/ (SDL-
// only, own bitmap font drawn straight into the display buffer, a
// paginated directory browser) and pico-spec's OSDMain.cpp, but a fresh
// implementation against the same idea, not a port of either (both GPL).
//
// Owns its own small amount of state (which screen is showing, the file
// browser's cwd/cursor) and draws directly into the same ARGB8888 pixel
// buffer main.cpp hands to SDL_UpdateTexture -- there's no separate
// window/renderer/texture of its own. While open, it owns ALL keyboard
// input and main.cpp skips calling MinZX::update() (see main.cpp) so the
// emulated machine is effectively paused and the last rendered frame
// stays on screen underneath the overlay, exactly like a real emulator's
// pause-menu look.
class OsdMenu
{
public:
	explicit OsdMenu(MinZX* minZX);

	bool isOpen() const { return mode_ != Mode::Closed; }

	// Public entry point for an EXTERNALLY-triggered status message --
	// e.g. main.cpp's unsaved-FDD3000-disk exit guard -- as opposed to
	// setStatus() (private), which is this class's own internal
	// bookkeeping for actions IT just performed (Save/Load/etc).
	void showWarning(const std::string& msg) { setStatus(msg, false); }

	// The settings.json path peripheral/machine config screens read from
	// and "RESET > SAVE CONFIG" writes to -- whatever --settings/--config
	// named, or main.cpp's own defaultConfigPath() (a fixed, per-user XDG
	// location, NOT the repo-root template) if the process was started
	// without one. main.cpp calls this once, right after parsing argv,
	// before the main loop. A read-modify-write (not a from-scratch
	// rebuild) -- see saveConfig() -- so an explicitly-loaded file's own
	// "_description"/"_examples" fields survive every save.
	void setSettingsPath(const std::string& path) { settingsPath_ = path; }

	// F1: opens to the top-level menu if closed, closes outright if
	// already open (same effect as Esc at the top level). Reopening
	// always starts back at the top -- no "resume where I left off".
	void toggle();

	// F5 (main.cpp, only while closed -- see its own comment): jumps
	// straight into STORAGE, skipping TopMenu entirely. Used to be a
	// second "also opens the menu" binding identical to F1 (stale --
	// user, 2026-11-01: "miałby być tylko dla storage"), now genuinely
	// distinct from F1. F5's OTHER job (context-specific action inside
	// an open menu, e.g. "save a copy locally" in the remote file
	// browser) is unrelated and still lives entirely in renderImGui().
	void openStorage();

	// ImGui replacement for the old pixel-drawn render()/handleKey() pair
	// (2026-12-25 full integration -- see the ImGui context/retro-skin
	// setup in main.cpp). One floating window whose title/content follow
	// `mode_`; owns its own Esc/Up/Down/Enter handling internally via
	// ImGui's own keyboard nav (ImGuiConfigFlags_NavEnableKeyboard, set
	// once in main.cpp) instead of a separate handleKey() dispatch --
	// mouse clicks on a row do the same thing a focused Enter does. Calls
	// straight into the SAME private action methods
	// (activateTop()/activateStorage()/etc.) the old handleKey() used, so
	// no business logic changed, only how it's triggered and drawn.
	// No-op if closed. main.cpp calls this once per frame, inside its own
	// ImGui NewFrame()/Render() block, instead of the old render().
	void renderImGui();

	// Persistent on-screen indicators (2026-11-14, user-directed) -- a
	// disk-activity LED (bottom-right, lit while Fdd3000::
	// isRecentlyActive()) and/or a short FPS readout, each independently
	// toggleable (OPTIONS screen rows below, or --show-indicators/
	// --show-fps on the command line). Unlike render(), this draws EVERY
	// frame regardless of isOpen() -- real disk activity lights/FPS
	// counters are meant to be visible with the menu closed, same as
	// real Fuse's own always-on indicators. `fps` is the caller's own
	// current estimate (main.cpp already computes one for its console
	// print every ~2s; this just redraws the last value every frame).
	void renderHud(uint8_t* pixels, int texW, int texH, double fps);
	void setShowIndicators(bool on) { showIndicators_ = on; }
	void setShowFps(bool on) { showFps_ = on; }

	// --autosave-settings/--no-autosave-settings (fusex's own
	// autosave_settings, same idea: whatever the CURRENT run's settings
	// ended up being -- CLI flags, --settings/--config, OSD toggles --
	// gets written back to settingsPath_ on a clean exit, with no
	// separate tracking of which source a value came from. Off by
	// default, unlike fusex -- matches every other JASE behavior-changing
	// flag's own "opt in" convention, and avoids silently overwriting a
	// hand-edited settings/config file nobody asked to have rewritten.
	void setAutosaveSettings(bool on) { autosaveSettings_ = on; }
	bool isAutosaveSettings() const { return autosaveSettings_; }

	// The read-modify-write that persists ALL current config into
	// settingsPath_: machine.{machine,turbosound,timexHires,pcKeys},
	// media.tapeFastload, ui.{showIndicators,showFps,autosaveSettings},
	// and one peripherals.<name> object per peripheral (enabled +
	// whatever paths/bridge targets it has -- read back from each
	// peripheral's own getRomPath()/getDiskPath()/getBridgeHost()/
	// getBridgePort(), see those classes). A plain nlohmann::json
	// read+merge+dump(2), not a from-scratch rebuild, so unrelated keys
	// (_description, _examples) survive untouched. Sets status_ with the
	// result either way. Public: called both from OPTIONS > RESET > SAVE
	// CONFIG (this class's own menu) and from main.cpp's end-of-run
	// autosave (see isAutosaveSettings()).
	void saveConfig();

private:
	enum class Mode { Closed, TopMenu, StorageMenu, FileBrowser, NetworkMenu, RemoteList, ProtoPicker, TextInput, RemoteBrowser, ZxKeyboard,
	                   OptionsMenu, MachinePicker, ResetMenu, PeriphDetail, Fdd3000NewDiskFormat, Fdd3000DriveMenu };
	enum class Action { None, LoadSnapshot, LoadTape,
	                     LoadMultiface1Rom, LoadDivideRom, LoadDivideDisk, LoadDandanatorRom, LoadSdi8255Rom,
	                     LoadFdd3000Rom, LoadFdd3000StationRom, LoadFdd3000Disk };
	enum class Proto { Gopher, Tnfs };

	MinZX* minZX_;
	Mode mode_ = Mode::Closed;
	Mode lastRenderedMode_ = Mode::Closed; // renderImGui()'s own "just switched screens" detector (e.g. to focus the TextInput field once)
	// TextInput reuses the SAME mode_ across its own internal steps
	// (Host -> Port -> Path -> Alias), so lastRenderedMode_ alone can't
	// detect "the field just changed" there -- textLabel_ changes on
	// every step (see startTextField()/startHostPortField()), so track
	// it too, for the same auto-focus purpose.
	std::string lastRenderedTextLabel_;

	// Top-level categories mirror pico-spec's own real OSD structure
	// (messages.h's MENU_MAIN: Volume/Storage/Audio/Video/Machine/Reset/
	// Options/Debug/Hardware/Network/ZX Keyboard/Help/About -- read for
	// this category breakdown only, no code copied, same policy as
	// everywhere else in this GPL-adjacent reading) -- kept only the
	// categories that correspond to something JASE actually has: no
	// Volume/Audio/Video (no mixer), Debug/Hardware (ESP32-specific, no
	// JASE analog), Help/About (not written yet). "Machine" is folded
	// into Options (see below) rather than kept as its own top entry,
	// since JASE's machine type is fixed at construction (MinZX::
	// setMachine() must run before init()) -- unlike pico-spec, which
	// really can hot-swap architecture, so there's nothing live for a
	// standalone "Machine" entry to DO here beyond what Options already
	// covers as a next-boot preference. ZX Keyboard IS kept, as a
	// read-only Symbol Shift legend -- even with a real SDL keyboard,
	// finding which PC key types which punctuation symbol isn't obvious
	// (Pawel's point: the keyboard view helps locate multi-symbol keys).
	//
	// STORAGE folds in every disk/ROM-cartridge peripheral as its own
	// sub-row, matching pico-spec's real Storage submenu shape exactly
	// (Tape>/Betadisk>/esxDOS>/MB-02+>/Z-Controller>/IDE-HDD>/Snapshot>
	// -- one row per storage-capable piece of hardware, not a separate
	// top-level "Peripherals" category). FDD3000 specifically has no
	// pico-spec analog at all (it's Fuse's own peripheral, not
	// pico-spec's) -- its drive A-D row shape instead matches Fuse's own
	// real `ui/options.dat` entries for it (Checkbox "FDD(3)000
	// interface" + per-drive Combo rows), found while reading Fuse's GPL
	// patch for the emulation itself (see Fdd3000.h) -- same "facts not
	// code" policy once again.
	int topSel_ = 0;
	static const int kTopItemCount = 6; // Storage, Options, Reset, Network, ZX Keyboard, Close

	int storageSel_ = 0;
	static const int kStorageItemCount = 9; // Load Snapshot/Tape, Save SNA/Z80, then one row per disk/cartridge peripheral

	// ---- OPTIONS (next-boot machine preference + live-applicable toggles) --

	// Preferred machine/turbosound are next-BOOT preferences, never
	// applied live (MinZX::setMachine()/setTurboSound() must run before
	// init() -- see their own comments) -- shadowed here, seeded from
	// MinZX's actual current state at construction (so a value passed
	// via --machine/--turbosound already shows correctly before the user
	// ever touches this menu), only ever changed by the picker/toggle
	// below, and written out by saveConfig() -- never applied to the
	// running machine. Timex Hires/PC Keys/Tape Fastload DO have live
	// setters (MinZX::setTimexVideo()/setPcKeys()/setTapeFastload(), see
	// their own comments -- callable any time) and need no shadow: the
	// Options screen toggles them immediately AND reads them back
	// straight from MinZX for both display and saveConfig().
	int optionsSel_ = 0;
	static const int kOptionsItemCount = 8; // Preferred Machine, Turbosound, Timex Hires, PC Keys, Tape Fastload, Show Indicators, Show FPS, Autosave Settings
	int prefMachineIdx_ = 0; // 0=48k, 1=tc2048, 2=128k
	bool prefTurboSound_ = false;
	int machinePickerSel_ = 0;

	// ---- persistent HUD (2026-11-14) -- see renderHud()'s own comment ----
	bool showIndicators_ = true;  // disk-activity LED, on by default (non-intrusive, matches real hardware)
	bool showFps_ = false;        // short FPS readout, off by default (debug/performance info, not everyone wants it)
	bool autosaveSettings_ = false; // see setAutosaveSettings()'s own comment

	int resetSel_ = 0;
	static const int kResetItemCount = 2; // Reset, Save Config

	// ---- peripheral detail screens (reached from Storage or Network) ----

	// One id per peripheral with a detail screen; ZiFi (5) is reached
	// from NETWORK, not STORAGE (it's not a disk/cartridge device -- see
	// class comment), everything else (0-4) from STORAGE.
	enum class PeriphId { Multiface1, DivIde, Dandanator, Sdi8255, Fdd3000, ZiFi };
	PeriphId detailPeriphId_ = PeriphId::Multiface1;
	int periphDetailSel_ = 0;
	int fdd3000DriveSlot_ = 0; // which of A-D the file browser/new-disk picker/save-as is currently targeting

	void openPeriphDetail(PeriphId id);
	int periphDetailRowCount(PeriphId id) const;
	void periphDetailRows(PeriphId id, std::vector<std::string>& rows) const;
	void activatePeriphDetailRow(PeriphId id, int row);
	void openPeriphFileBrowser(Action action, int driveSlot = 0);

	// Per-drive FDD3000 submenu (2026-11-25, user-directed redesign --
	// replaces the old "Enter on DISK X: = load a file" flat row with a
	// drill-down, same ">" convention every other multi-action peripheral
	// row already uses): EJECT / INSERT NEW / INSERT DSK / SAVE DISK.
	// fdd3000DriveSlot_ (above) says which drive; fdd3000PendingConfirm_
	// guards the three destructive actions (Eject/Insert New/Insert Dsk)
	// against silently discarding an unsaved "New Disk" still at its
	// throwaway temp path (Fdd3000::isDiskTemporary()) -- same real risk
	// the exit-time guard already catches, just checked earlier, per
	// drive, before the disk is actually replaced/removed instead of only
	// at whole-program quit. First press on an at-risk drive arms the
	// guard and shows a warning instead of acting; a second press (same
	// row) goes through. Any navigation away from the row, or leaving the
	// submenu, disarms it -- a stale "confirmed" state must never silently
	// apply to a LATER, different action.
	int fdd3000DriveMenuSel_ = 0;
	bool fdd3000PendingConfirm_ = false;
	void openFdd3000DriveMenu(int driveSlot);
	void activateFdd3000DriveMenuRow(int row); // Enter in Fdd3000DriveMenu

	// "New Disk" -- Mode::Fdd3000NewDiskFormat picks a geometry (same 4
	// TosFs presets dsk_browser's own format-choice dialog offers; no
	// RAW/CP-M-specific entry needed here since createBlank() only cares
	// about geometry, not filesystem -- see tools/dsk_browser.cpp's own
	// FormatOption for the read-side equivalent), then Fdd3000::
	// insertNewDisk() creates it at its usual throwaway temp path (same
	// flow real "Insert New" always used, see FddStation::insertNewDisk()'s
	// own comment) and a Fdd3000SaveAs TextInput prompt immediately
	// follows so the result is actually keepable instead of a dead end
	// only the exit-guard notices.
	int newDiskFormatSel_ = 0;
	void openNewDiskFormatPicker(int driveSlot);
	void activateNewDiskFormat(); // Enter in Fdd3000NewDiskFormat

	void activateOptions();   // Enter in OptionsMenu
	void activateMachinePicker(); // Enter in MachinePicker
	void activateReset();     // Enter in ResetMenu

	// Settings.json path, see setSettingsPath().
	std::string settingsPath_ = "settings.json";

	Action browseAction_ = Action::None;
	std::string cwd_ = ".";
	struct Entry { std::string name; bool isDir; };
	std::vector<Entry> entries_;
	int fileSel_ = 0;
	int fileScroll_ = 0;

	std::string status_;
	bool statusOk_ = false;
	int statusFramesLeft_ = 0;

	// mago1 (see OsdFont.h), scaled by this integer factor when drawn --
	// only drawText()/renderHud() still use this, for the persistent
	// disk-activity LED/FPS overlay drawn straight into the Spectrum's
	// own pixel buffer (not an ImGui window).
	static const int kFontScale = 1;

	// Every path that closes the menu (Esc from the top, a successful
	// load, "CLOSE MENU") goes through this instead of a raw mode_
	// assignment -- single choke point if closing ever needs to do
	// something else later.
	void close() { mode_ = Mode::Closed; }

	void openBrowser(Action action);
	void rescan();
	void activateTop();
	void activateStorage(); // Enter in StorageMenu
	void activateFile();
	bool matchesFilter(const std::string& name) const;
	void doSave(bool asZ80);
	void setStatus(const std::string& s, bool ok);

	// Still needed by renderHud()'s own persistent LED/FPS overlay (draws
	// straight into the Spectrum's own pixel buffer, not an ImGui window)
	// -- see that method's own comment. Everything else that used to need
	// these (the old pixel-drawn menu) is gone; mago1 (OsdFont.h) is
	// PROPORTIONAL, not fixed-width, hence glyphWidth()/textWidth() at all.
	void drawText(uint8_t* pixels, int texW, int texH, int x, int y, const std::string& text, uint32_t argb) const;
	void fillRect(uint8_t* pixels, int texW, int texH, int x, int y, int w, int h, uint32_t argb) const;
	int glyphWidth(unsigned char ch) const;
	int textWidth(const std::string& text) const; // includes the 1px inter-glyph gap drawText() advances by

	// ---- NETWORK -> REMOTE (Gopher/TNFS), matching pico-spec's OSD shape ----

	// One saved connection (host/port/protocol/start path/display alias).
	// Persisted as a tab-separated line in ~/.jase_remotes.tsv -- plain
	// text, no NVS/flash involved (unlike pico-spec's Config::Remote).
	struct RemoteConfig { int proto; std::string host; uint16_t port; std::string path; std::string alias; };
	std::vector<RemoteConfig> remotes_;
	int netSel_ = 0;     // NetworkMenu cursor (only one row for now: "REMOTE")
	int remoteSel_ = 0;  // RemoteList cursor
	int protoSel_ = 0;   // ProtoPicker cursor

	void loadRemotes();
	void saveRemotes() const;
	int networkMenuItemCount() const { return 2; } // "REMOTE", "ZIFI"

	// Re-dials ZiFi's last --zifi target -- lets killing/restarting the
	// bridge or virtual_esp01 mock on the other end be recovered from
	// without restarting JASE. Sets status_/statusOk_ with the result.
	// Exposed both as ZiFi's own detail-screen "RECONNECT" row and kept
	// as a standalone method (not folded into activatePeriphDetailRow())
	// since it's also reachable with zero setup, unlike every other
	// peripheral's rows.
	void reconnectZiFi();

	// Add-Remote wizard: ProtoPicker picks pendingProto_, then TextInput
	// walks Host -> Port -> Path -> Alias (pendingField_ tracks which),
	// storing into pending*_ as each is confirmed; Alias confirms -> saved
	// to remotes_ + persisted -> back to RemoteList. Esc at any point
	// (including from ProtoPicker) discards the whole in-progress entry.
	enum class TextField { Host, Port, Path, Alias };
	TextField pendingField_ = TextField::Host;
	Proto pendingProto_ = Proto::Gopher;
	std::string pendingHost_, pendingPort_, pendingPath_, pendingAlias_;
	std::string textBuf_;
	std::string textLabel_;
	// ImGui::InputText() needs a char buffer it owns the editing of --
	// kept in sync with textBuf_ by setTextBuf() (call instead of a bare
	// `textBuf_ = ...` anywhere renderImGui()'s TextInput case might be
	// showing the result) and read back into textBuf_ once per frame
	// while that mode is open, so advanceTextField() keeps working on
	// the std::string exactly as before.
	char textInputBuf_[256] = {};
	void setTextBuf(const std::string& s) {
		textBuf_ = s;
		strncpy(textInputBuf_, s.c_str(), sizeof(textInputBuf_) - 1);
		textInputBuf_[sizeof(textInputBuf_) - 1] = '\0';
	}
	void beginAddRemote();
	void advanceTextField(); // called on Enter in TextInput mode
	void startTextField(TextField f);

	// Mode::TextInput is also reused for every peripheral/ZiFi "HOST:PORT"
	// field (Multiply's bridge, SDI8255's bridge, ZiFi itself) -- a single
	// one-shot field (not the 4-step Add-Remote wizard above), entered
	// via startHostPortField() and completed by the SAME advanceTextField()
	// Enter handler, branching on textPurpose_ at the top. Esc from this
	// purpose returns to PeriphDetail, not RemoteList (see renderImGui()).
	// Fdd3000SaveAs is a third one-shot-field purpose, same shape again --
	// entered right after activateNewDiskFormat() creates a temp disk,
	// confirmed by calling Fdd3000::saveDiskAs(fdd3000DriveSlot_, path).
	enum class TextPurpose { AddRemote, PeriphHostPort, Fdd3000SaveAs };
	TextPurpose textPurpose_ = TextPurpose::AddRemote;
	void startHostPortField(const std::string& label, const std::string& initial);

	// The live connection, if any -- at most one of these is meaningful
	// at a time, selected by activeProto_. Concrete members (not a
	// polymorphic base + pointers): there are exactly two protocols in
	// scope and both are cheap to keep around unconditionally.
	Proto activeProto_ = Proto::Gopher;
	Gopher gopher_;
	Tnfs tnfs_;
	bool connectActive(const RemoteConfig& rc);
	bool remoteList(std::vector<Entry>& out);
	bool remoteCwd(const std::string& name); // "" / ".." handled by the active client
	bool remoteCwdUp();
	std::string remoteCwdPath() const;
	// Downloads `name` to a temp file, dispatches to the right FileMgr
	// loader by extension (.sna/.z80 -> snapshot, .tap/.tzx -> tape), same
	// convention as main.cpp's positional-argument dispatch. Returns false
	// (with a status message already set) for an unrecognized extension
	// or a download/load failure.
	bool remoteLoadFile(const std::string& name);
	void remoteDisconnect();

	void activateNetwork();  // Enter in NetworkMenu
	void activateRemote();   // Enter in RemoteList
	void activateProto();    // Enter in ProtoPicker
	void activateRemoteFile(); // Enter in RemoteBrowser

	// F8 in RemoteList: delete the selected saved connection (no
	// confirmation dialog -- re-adding one is cheap, unlike pico-spec's
	// msgDialog Yes/No, which this doesn't have a widget for).
	void forgetSelectedRemote();
	// F2 in RemoteBrowser: re-fetch the current directory's listing.
	void reloadRemoteBrowser();
	// F5 in RemoteBrowser: download the selected FILE (not a directory)
	// to JASE's own working directory under its real filename, without
	// loading it -- pico-spec's "save a copy locally" action, distinct
	// from Enter (which loads it straight into the emulator).
	void saveSelectedRemoteFile();
};
