#include "OsdMenu.h"
#include "OsdFont.h"
#include "minzx.h"
#include "filemgr.h"
#include "ZiFi.h"
#include "Multiface.h"
#include "DivIde.h"
#include "Dandanator.h"
#include "Multiply.h"
#include "SDI_8255.h"
#include "Fdd3000.h"
#include "TosFs.h"
#include "imgui.h"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <strings.h>
#include <fstream>
#include <unistd.h>

namespace fs = std::filesystem;
// ordered_json, not plain json -- saveConfig() read-modify-writes the
// user's own settings.json, and plain nlohmann::json re-serializes
// object keys alphabetically (its underlying std::map), which would
// needlessly reshuffle every key on the very first save even where
// nothing actually changed. ordered_json preserves insertion order
// (existing keys keep their original position; saveConfig()'s own new
// assignments land in the order it makes them), keeping a save's diff
// limited to what actually changed.
using json = nlohmann::ordered_json;

OsdMenu::OsdMenu(MinZX* minZX) : minZX_(minZX)
{
	// Seed the next-boot shadow preferences from MinZX's actual current
	// state (see OsdMenu.h's own comment) -- so a value already set via
	// --machine/--turbosound shows correctly the first time OPTIONS is
	// opened, not just after the user picks it through the menu.
	switch (minZX_->getMachine()) {
		case MachineType::TimexTC2048:  prefMachineIdx_ = 1; break;
		case MachineType::Spectrum128K: prefMachineIdx_ = 2; break;
		default:                        prefMachineIdx_ = 0; break; // Spectrum48K
	}
	prefTurboSound_ = minZX_->isTurboSound();
}

static bool hasExt(const std::string& name, const char* ext)
{
	size_t nlen = name.size(), elen = strlen(ext);
	return nlen > elen && 0 == strcasecmp(name.c_str() + nlen - elen, ext);
}

void OsdMenu::toggle()
{
	if (mode_ == Mode::Closed)
	{
		mode_ = Mode::TopMenu;
		topSel_ = 0;
	}
	else
	{
		close();
	}
}

void OsdMenu::openStorage()
{
	// Only meaningful from Closed -- main.cpp's own F5 handler already
	// guards on !isOpen(), same as toggle()'s F1 caller does.
	mode_ = Mode::StorageMenu;
	storageSel_ = 0;
	topSel_ = 0; // so Esc-ing back out of Storage lands on TopMenu's first row, not a stale cursor
}

void OsdMenu::setStatus(const std::string& s, bool ok)
{
	status_ = s;
	statusOk_ = ok;
	statusFramesLeft_ = 100; // ~2s at the ~50fps main loop cadence
}

// ---- local filesystem browser (Load Snapshot / Load Tape) -------------

bool OsdMenu::matchesFilter(const std::string& name) const
{
	switch (browseAction_)
	{
		case Action::LoadSnapshot: return hasExt(name, ".sna") || hasExt(name, ".z80");
		case Action::LoadTape:     return hasExt(name, ".tap") || hasExt(name, ".tzx");
		case Action::LoadMultiface1Rom:
		case Action::LoadDandanatorRom:
		case Action::LoadSdi8255Rom:
		case Action::LoadFdd3000Rom:
		case Action::LoadFdd3000StationRom:
		case Action::LoadDivideRom:  return hasExt(name, ".rom") || hasExt(name, ".bin");
		case Action::LoadFdd3000Disk: return hasExt(name, ".dsk");
		case Action::LoadDivideDisk: return hasExt(name, ".hdf") || hasExt(name, ".img") || hasExt(name, ".raw");
		default: return true;
	}
}

void OsdMenu::rescan()
{
	entries_.clear();
	std::error_code ec;
	fs::path dir(cwd_);
	if (dir.has_parent_path() || dir != dir.root_path())
		entries_.push_back({ "..", true });
	std::vector<Entry> dirs, files;
	for (auto& de : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec))
	{
		std::string name = de.path().filename().string();
		if (name.empty() || name[0] == '.')
			continue;
		bool isDir = de.is_directory(ec);
		if (isDir)
			dirs.push_back({ name, true });
		else if (matchesFilter(name))
			files.push_back({ name, false });
	}
	std::sort(dirs.begin(), dirs.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
	std::sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
	entries_.insert(entries_.end(), dirs.begin(), dirs.end());
	entries_.insert(entries_.end(), files.begin(), files.end());
	fileSel_ = 0;
	fileScroll_ = 0;
}

void OsdMenu::openBrowser(Action action)
{
	browseAction_ = action;
	// Must be an ABSOLUTE path, not textual ".": fs::path(".").parent_path()
	// is empty, so activateFile()'s ".." handling (which falls back to "."
	// on an empty parent_path()) immediately bounced right back to the
	// starting directory on every "go up" -- never able to climb past it,
	// confirmed as the bug Pawel hit. fs::current_path() resolves to the
	// real absolute directory, whose parent_path() walks correctly all
	// the way up to the filesystem root.
	cwd_ = fs::current_path().string();
	mode_ = Mode::FileBrowser;
	rescan();
}

void OsdMenu::doSave(bool asZ80)
{
	time_t t = time(nullptr);
	struct tm tmv;
	localtime_r(&t, &tmv);
	char name[64];
	snprintf(name, sizeof(name), "jase_%04d%02d%02d_%02d%02d%02d.%s",
		tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
		asZ80 ? "z80" : "sna");

	FileMgr fileMgr;
	bool ok = asZ80 ? fileMgr.saveZ80(name, minZX_) : fileMgr.saveSNA(name, minZX_);
	setStatus(ok ? (std::string("Saved: ") + name) : (std::string("Save FAILED: ") + name), ok);
}

void OsdMenu::activateTop()
{
	switch (topSel_)
	{
		case 0: mode_ = Mode::StorageMenu; storageSel_ = 0; break;
		case 1: mode_ = Mode::OptionsMenu; optionsSel_ = 0; break;
		case 2: mode_ = Mode::ResetMenu; resetSel_ = 0; break;
		case 3: activateNetwork(); break;
		case 4: mode_ = Mode::ZxKeyboard; break;
		case 5: close(); break;
	}
}

void OsdMenu::activateStorage()
{
	switch (storageSel_)
	{
		case 0: openBrowser(Action::LoadSnapshot); break;
		case 1: openBrowser(Action::LoadTape); break;
		case 2: doSave(false); break;
		case 3: doSave(true); break;
		case 4: openPeriphDetail(PeriphId::Multiface1); break;
		case 5: openPeriphDetail(PeriphId::DivIde); break;
		case 6: openPeriphDetail(PeriphId::Dandanator); break;
		case 7: openPeriphDetail(PeriphId::Sdi8255); break;
		case 8: openPeriphDetail(PeriphId::Fdd3000); break;
	}
}

// ---- OPTIONS / MACHINE PICKER / RESET ----------------------------------

static const char* kMachineNames[3] = { "48K", "TC2048", "128K" };
static const char* kMachineSettingsValues[3] = { "48k", "tc2048", "128k" };

void OsdMenu::activateOptions()
{
	switch (optionsSel_)
	{
		case 0: mode_ = Mode::MachinePicker; machinePickerSel_ = prefMachineIdx_; break;
		case 1: prefTurboSound_ = !prefTurboSound_; break; // next-boot only, see OsdMenu.h
		case 2: minZX_->setTimexVideo(!minZX_->isTimexVideo()); break;    // live
		case 3: minZX_->setPcKeys(!minZX_->isPcKeys()); break;             // live
		case 4: minZX_->setTapeFastload(!minZX_->isTapeFastload()); break; // live
		case 5: showIndicators_ = !showIndicators_; break; // live, this class's own state
		case 6: showFps_ = !showFps_; break;               // live, this class's own state
		case 7: autosaveSettings_ = !autosaveSettings_; break; // live, this class's own state
	}
}

void OsdMenu::activateMachinePicker()
{
	prefMachineIdx_ = machinePickerSel_;
	mode_ = Mode::OptionsMenu;
}

void OsdMenu::activateReset()
{
	switch (resetSel_)
	{
		case 0: minZX_->reset(); close(); break;
		case 1: saveConfig(); break; // stays in ResetMenu -- see its own comment
	}
}

void OsdMenu::activateFile()
{
	if (entries_.empty())
		return;
	const Entry e = entries_[fileSel_];

	if (e.name == "..")
	{
		fs::path dir(cwd_);
		cwd_ = dir.parent_path().empty() ? "." : dir.parent_path().string();
		rescan();
		return;
	}
	if (e.isDir)
	{
		cwd_ = (fs::path(cwd_) / e.name).string();
		rescan();
		return;
	}

	std::string fullPath = (fs::path(cwd_) / e.name).string();

	// Peripheral ROM/disk pickers: load into the peripheral, enable it if
	// it's a ROM (same "implies enable" convention main.cpp's own CLI
	// flags use), and return to that peripheral's detail screen instead
	// of closing the whole menu -- there's usually more to set (e.g.
	// FDD3000's other 3 drives) right after picking one file.
	if (browseAction_ == Action::LoadMultiface1Rom || browseAction_ == Action::LoadDivideRom ||
	    browseAction_ == Action::LoadDivideDisk || browseAction_ == Action::LoadDandanatorRom ||
	    browseAction_ == Action::LoadSdi8255Rom || browseAction_ == Action::LoadFdd3000Rom ||
	    browseAction_ == Action::LoadFdd3000StationRom || browseAction_ == Action::LoadFdd3000Disk)
	{
		bool ok = false;
		switch (browseAction_)
		{
			case Action::LoadMultiface1Rom:
				ok = minZX_->getMultiface()->loadRom(fullPath.c_str());
				if (ok) minZX_->getMultiface()->setEnabled(true);
				break;
			case Action::LoadDivideRom:
				ok = minZX_->getDivIde()->loadRom(fullPath.c_str());
				if (ok) minZX_->getDivIde()->setEnabled(true);
				break;
			case Action::LoadDivideDisk:
				ok = minZX_->getDivIde()->insertDisk(fullPath.c_str());
				break;
			case Action::LoadDandanatorRom:
				ok = minZX_->getDandanator()->loadRom(fullPath.c_str());
				if (ok) minZX_->getDandanator()->setEnabled(true);
				break;
			case Action::LoadSdi8255Rom:
				ok = minZX_->getSDI8255()->loadRom(fullPath.c_str());
				if (ok) minZX_->getSDI8255()->setEnabled(true);
				break;
			case Action::LoadFdd3000Rom:
				ok = minZX_->getFdd3000()->loadInterfaceRom(fullPath.c_str());
				if (ok) minZX_->getFdd3000()->setEnabled(true);
				break;
			case Action::LoadFdd3000StationRom:
				ok = minZX_->getFdd3000()->loadStationBootRom(fullPath.c_str());
				break;
			case Action::LoadFdd3000Disk:
				ok = minZX_->getFdd3000()->insertDisk(fdd3000DriveSlot_, fullPath.c_str());
				break;
			default: break;
		}
		setStatus(ok ? (std::string("Loaded: ") + e.name) : (std::string("Load FAILED: ") + e.name), ok);
		// LoadFdd3000Disk ("Insert Dsk") came from the per-drive submenu --
		// see the matching Esc-handling comment in renderImGui().
		mode_ = (browseAction_ == Action::LoadFdd3000Disk) ? Mode::Fdd3000DriveMenu : Mode::PeriphDetail;
		return;
	}

	FileMgr fileMgr;
	bool ok = false;
	if (browseAction_ == Action::LoadSnapshot)
		ok = hasExt(e.name, ".z80") ? fileMgr.loadZ80(fullPath.c_str(), minZX_)
		                            : fileMgr.loadSNA(fullPath.c_str(), minZX_);
	else if (browseAction_ == Action::LoadTape)
		ok = hasExt(e.name, ".tzx") ? fileMgr.loadTZX(fullPath.c_str(), minZX_)
		                            : fileMgr.loadTAP(fullPath.c_str(), minZX_);

	if (ok)
		close(); // load succeeded -- resume play immediately, same as a real emulator's file menu
	else
		setStatus(std::string("Load FAILED: ") + e.name, false);
}

// ---- Peripheral detail screens (Storage > */Network > ZiFi) -----------

static std::string pathOrNone(const std::string& p) { return p.empty() ? std::string("(not set)") : p; }
static std::string rawHostPort(const std::string& h, int p) { return h.empty() ? std::string() : (h + ":" + std::to_string(p)); }
static std::string hostPortOrNone(const std::string& h, int p) { std::string r = rawHostPort(h, p); return r.empty() ? std::string("(not set)") : r; }

void OsdMenu::openPeriphDetail(PeriphId id)
{
	detailPeriphId_ = id;
	periphDetailSel_ = 0;
	mode_ = Mode::PeriphDetail;
}

int OsdMenu::periphDetailRowCount(PeriphId id) const
{
	switch (id)
	{
		case PeriphId::Multiface1: return 2; // Enabled, ROM
		case PeriphId::DivIde:     return 3; // Enabled, ROM, Disk
		case PeriphId::Dandanator: return 4; // Enabled, ROM, Multiply Enabled, Multiply Bridge
		case PeriphId::Sdi8255:    return 3; // Enabled, ROM, Bridge
		case PeriphId::Fdd3000:    return 8; // Enabled, ROM, Station ROM, Disk A-D, Reset FDD3000
		case PeriphId::ZiFi:       return 2; // Host:Port, Reconnect
	}
	return 0;
}

void OsdMenu::periphDetailRows(PeriphId id, std::vector<std::string>& rows) const
{
	rows.clear();
	switch (id)
	{
		case PeriphId::Multiface1:
		{
			Multiface* p = minZX_->getMultiface();
			rows.push_back(std::string("ENABLED: ") + (p->isEnabled() ? "YES" : "NO"));
			rows.push_back("ROM: " + pathOrNone(p->getRomPath()));
			break;
		}
		case PeriphId::DivIde:
		{
			DivIde* p = minZX_->getDivIde();
			rows.push_back(std::string("ENABLED: ") + (p->isEnabled() ? "YES" : "NO"));
			rows.push_back("ROM: " + pathOrNone(p->getRomPath()));
			rows.push_back("DISK: " + pathOrNone(p->getDiskPath()));
			break;
		}
		case PeriphId::Dandanator:
		{
			Dandanator* p = minZX_->getDandanator();
			Multiply* m = minZX_->getMultiply();
			rows.push_back(std::string("ENABLED: ") + (p->isEnabled() ? "YES" : "NO"));
			rows.push_back("ROM: " + pathOrNone(p->getRomPath()));
			rows.push_back(std::string("MULTIPLY: ") + (m->isEnabled() ? "YES" : "NO"));
			rows.push_back("MULTIPLY BRIDGE: " + hostPortOrNone(m->getBridgeHost(), m->getBridgePort()));
			break;
		}
		case PeriphId::Sdi8255:
		{
			SDI_8255* p = minZX_->getSDI8255();
			rows.push_back(std::string("ENABLED: ") + (p->isEnabled() ? "YES" : "NO"));
			rows.push_back("ROM: " + pathOrNone(p->getRomPath()));
			rows.push_back("BRIDGE: " + hostPortOrNone(p->getBridgeHost(), p->getBridgePort()));
			break;
		}
		case PeriphId::Fdd3000:
		{
			Fdd3000* p = minZX_->getFdd3000();
			rows.push_back(std::string("ENABLED: ") + (p->isEnabled() ? "YES" : "NO"));
			rows.push_back("ROM: " + pathOrNone(p->getRomPath()));
			// SEPARATE real chip from the interface ROM above -- see
			// Fdd3000::loadStationBootRom()'s own comment.
			rows.push_back("STATION ROM: " + pathOrNone(p->getStationRomPath()));
			static const char* kDriveLetter[4] = { "A", "B", "C", "D" };
			for (int i = 0; i < 4; i++)
				rows.push_back(std::string("DISK ") + kDriveLetter[i] + " >: " + pathOrNone(p->getDiskPath(i)));
			// FDD3000's OWN physical reset button, separate from F11/
			// MinZX::reset() -- see Fdd3000::stationReset()'s own
			// comment: the real workflow is "swap which disk image is in
			// drive A, THEN press this", not the main machine reset. Also
			// bound directly to F8 (main.cpp) since this menu path is
			// long for something meant to be pressed often -- shown here
			// so it's discoverable from inside the menu too.
			rows.push_back("RESET FDD3000 (F8)");
			break;
		}
		case PeriphId::ZiFi:
		{
			ZiFi* z = minZX_->getZiFi();
			rows.push_back("HOST:PORT: " + hostPortOrNone(z->getLastHost(), z->getLastPort()));
			rows.push_back("RECONNECT");
			break;
		}
	}
}

void OsdMenu::openPeriphFileBrowser(Action action, int driveSlot)
{
	fdd3000DriveSlot_ = driveSlot;
	openBrowser(action);
}

void OsdMenu::openFdd3000DriveMenu(int driveSlot)
{
	fdd3000DriveSlot_ = driveSlot;
	fdd3000DriveMenuSel_ = 0;
	fdd3000PendingConfirm_ = false;
	mode_ = Mode::Fdd3000DriveMenu;
}

void OsdMenu::activateFdd3000DriveMenuRow(int row)
{
	Fdd3000* p = minZX_->getFdd3000();
	bool hasDisk = !p->getDiskPath(fdd3000DriveSlot_).empty();
	// Guard only the three actions that can actually discard something
	// (Eject/Insert New/Insert Dsk all REPLACE or REMOVE whatever's
	// currently in the drive) -- Save Disk never destroys anything, no
	// guard needed there. See the class comment on fdd3000PendingConfirm_.
	bool destructive = (row == 0 || row == 1 || row == 2);
	if (destructive && hasDisk && p->isDiskTemporary(fdd3000DriveSlot_) && !fdd3000PendingConfirm_)
	{
		fdd3000PendingConfirm_ = true;
		setStatus("Unsaved disk! Press again to confirm.", false);
		return;
	}
	fdd3000PendingConfirm_ = false;

	switch (row)
	{
		case 0: // EJECT
			if (!hasDisk) { setStatus("Drive is already empty", false); break; }
			{
				bool ok = p->ejectDisk(fdd3000DriveSlot_);
				setStatus(ok ? "Ejected" : "Eject FAILED", ok);
			}
			break;
		case 1: // INSERT NEW
			openNewDiskFormatPicker(fdd3000DriveSlot_);
			break;
		case 2: // INSERT DSK
			openPeriphFileBrowser(Action::LoadFdd3000Disk, fdd3000DriveSlot_);
			break;
		case 3: // SAVE DISK
			if (!hasDisk) { setStatus("Drive is empty", false); break; }
			textPurpose_ = TextPurpose::Fdd3000SaveAs;
			textLabel_ = "SAVE DISK AS";
			// Pre-fill with the current real path (lets Enter alone
			// re-save/overwrite in place) -- but NOT when it's still the
			// throwaway temp path (isDiskTemporary()), which isn't a
			// sensible save target to suggest; that case stays empty so
			// the user has to actually pick a real name, same as the
			// prompt insertNewDisk() itself triggers.
			setTextBuf(p->isDiskTemporary(fdd3000DriveSlot_) ? "" : p->getDiskPath(fdd3000DriveSlot_));
			mode_ = Mode::TextInput;
			break;
	}
}

void OsdMenu::openNewDiskFormatPicker(int driveSlot)
{
	fdd3000DriveSlot_ = driveSlot;
	newDiskFormatSel_ = 0;
	mode_ = Mode::Fdd3000NewDiskFormat;
}

void OsdMenu::activateNewDiskFormat()
{
	static const TosFs::Preset kPresets[4] = {
		TosFs::Preset::TosTimex, TosFs::Preset::TosTimex640,
		TosFs::Preset::TosTimex320, TosFs::Preset::TosTimex320Alt,
	};
	TosFs::Preset preset = kPresets[newDiskFormatSel_];
	int tracks, sides;
	TosFs::presetGeometry(preset, tracks, sides);

	Fdd3000* p = minZX_->getFdd3000();
	bool ok = p->insertNewDisk(fdd3000DriveSlot_, tracks, sides);
	if (!ok)
	{
		setStatus("New disk FAILED", false);
		mode_ = Mode::Fdd3000DriveMenu;
		return;
	}
	// Same throwaway-temp-path convention every "Insert New" disk has
	// always used (FddStation::insertNewDisk()'s own comment) -- prompt
	// for a real destination right away instead of leaving the user to
	// discover saveDiskAs() only exists via the exit-time unsaved-disk
	// guard.
	textPurpose_ = TextPurpose::Fdd3000SaveAs;
	textLabel_ = "SAVE NEW DISK AS";
	setTextBuf("");
	mode_ = Mode::TextInput;
}

void OsdMenu::activatePeriphDetailRow(PeriphId id, int row)
{
	switch (id)
	{
		case PeriphId::Multiface1:
		{
			Multiface* p = minZX_->getMultiface();
			if (row == 0) p->setEnabled(!p->isEnabled());
			else if (row == 1) openPeriphFileBrowser(Action::LoadMultiface1Rom);
			break;
		}
		case PeriphId::DivIde:
		{
			DivIde* p = minZX_->getDivIde();
			if (row == 0) p->setEnabled(!p->isEnabled());
			else if (row == 1) openPeriphFileBrowser(Action::LoadDivideRom);
			else if (row == 2) openPeriphFileBrowser(Action::LoadDivideDisk);
			break;
		}
		case PeriphId::Dandanator:
		{
			Dandanator* p = minZX_->getDandanator();
			Multiply* m = minZX_->getMultiply();
			if (row == 0) p->setEnabled(!p->isEnabled());
			else if (row == 1) openPeriphFileBrowser(Action::LoadDandanatorRom);
			else if (row == 2) m->setEnabled(!m->isEnabled());
			else if (row == 3) startHostPortField("MULTIPLY BRIDGE HOST:PORT", rawHostPort(m->getBridgeHost(), m->getBridgePort()));
			break;
		}
		case PeriphId::Sdi8255:
		{
			SDI_8255* p = minZX_->getSDI8255();
			if (row == 0) p->setEnabled(!p->isEnabled());
			else if (row == 1) openPeriphFileBrowser(Action::LoadSdi8255Rom);
			else if (row == 2) startHostPortField("SDI8255 BRIDGE HOST:PORT", rawHostPort(p->getBridgeHost(), p->getBridgePort()));
			break;
		}
		case PeriphId::Fdd3000:
		{
			Fdd3000* p = minZX_->getFdd3000();
			if (row == 0) p->setEnabled(!p->isEnabled());
			else if (row == 1) openPeriphFileBrowser(Action::LoadFdd3000Rom);
			else if (row == 2) openPeriphFileBrowser(Action::LoadFdd3000StationRom);
			else if (row >= 3 && row <= 6) openFdd3000DriveMenu(row - 3);
			else if (row == 7) { p->stationReset(); setStatus("FDD3000 station reset", true); }
			break;
		}
		case PeriphId::ZiFi:
		{
			ZiFi* z = minZX_->getZiFi();
			if (row == 0) startHostPortField("ZIFI HOST:PORT", rawHostPort(z->getLastHost(), z->getLastPort()));
			else if (row == 1) reconnectZiFi();
			break;
		}
	}
}

void OsdMenu::startHostPortField(const std::string& label, const std::string& initial)
{
	textPurpose_ = TextPurpose::PeriphHostPort;
	textLabel_ = label;
	setTextBuf(initial);
	mode_ = Mode::TextInput;
}

// ---- RESET > SAVE CONFIG: settings.json read-modify-write --------------
//
// Two callers: this menu row (manual, any time), and main.cpp's own
// end-of-run autosave (only if isAutosaveSettings(), right after the main
// loop exits normally) -- same function either way, see
// setAutosaveSettings()'s own comment in OsdMenu.h for why there's no
// separate "what actually changed" tracking.

static json jopt(const std::string& s) { return s.empty() ? json(nullptr) : json(s); }
static json joptPort(int v) { return v == 0 ? json(nullptr) : json(v); }

void OsdMenu::saveConfig()
{
	json j;
	std::ifstream in(settingsPath_);
	if (in) { try { in >> j; } catch (...) { j = json::object(); } }
	in.close();

	j["machine"]["machine"] = kMachineSettingsValues[prefMachineIdx_];
	j["machine"]["turbosound"] = prefTurboSound_;
	j["machine"]["timexHires"] = minZX_->isTimexVideo();
	j["machine"]["pcKeys"] = minZX_->isPcKeys();
	j["media"]["tapeFastload"] = minZX_->isTapeFastload();
	j["ui"]["showIndicators"] = showIndicators_;
	j["ui"]["showFps"] = showFps_;
	j["ui"]["autosaveSettings"] = autosaveSettings_;

	Multiface* mf = minZX_->getMultiface();
	j["peripherals"]["multiface1"]["enabled"] = mf->isEnabled();
	j["peripherals"]["multiface1"]["rom"] = jopt(mf->getRomPath());

	DivIde* di = minZX_->getDivIde();
	j["peripherals"]["divide"]["enabled"] = di->isEnabled();
	j["peripherals"]["divide"]["rom"] = jopt(di->getRomPath());
	j["peripherals"]["divide"]["disk"] = jopt(di->getDiskPath());

	Dandanator* da = minZX_->getDandanator();
	j["peripherals"]["dandanator"]["enabled"] = da->isEnabled();
	j["peripherals"]["dandanator"]["rom"] = jopt(da->getRomPath());

	Multiply* mu = minZX_->getMultiply();
	j["peripherals"]["multiply"]["enabled"] = mu->isEnabled();
	j["peripherals"]["multiply"]["bridgeHost"] = jopt(mu->getBridgeHost());
	j["peripherals"]["multiply"]["bridgePort"] = joptPort(mu->getBridgePort());

	SDI_8255* sdi = minZX_->getSDI8255();
	j["peripherals"]["sdi8255"]["enabled"] = sdi->isEnabled();
	j["peripherals"]["sdi8255"]["rom"] = jopt(sdi->getRomPath());
	j["peripherals"]["sdi8255"]["bridgeHost"] = jopt(sdi->getBridgeHost());
	j["peripherals"]["sdi8255"]["bridgePort"] = joptPort(sdi->getBridgePort());

	Fdd3000* fd = minZX_->getFdd3000();
	j["peripherals"]["fdd3000"]["enabled"] = fd->isEnabled();
	j["peripherals"]["fdd3000"]["rom"] = jopt(fd->getRomPath());
	j["peripherals"]["fdd3000"]["stationRom"] = jopt(fd->getStationRomPath());
	static const char* kDiskKeys[4] = { "diskA", "diskB", "diskC", "diskD" };
	for (int i = 0; i < 4; i++)
		j["peripherals"]["fdd3000"][kDiskKeys[i]] = jopt(fd->getDiskPath(i));

	ZiFi* zf = minZX_->getZiFi();
	j["peripherals"]["zifi"]["host"] = jopt(zf->getLastHost());
	j["peripherals"]["zifi"]["port"] = joptPort(zf->getLastPort());

	std::ofstream out(settingsPath_, std::ios::trunc);
	if (!out) { setStatus("Save FAILED: " + settingsPath_, false); return; }
	out << j.dump(2) << "\n";
	setStatus("Saved to " + settingsPath_, true);
}

// ---- NETWORK -> REMOTE (Gopher/TNFS) -----------------------------------

static std::string remotesFilePath()
{
	const char* home = getenv("HOME");
	return std::string(home ? home : ".") + "/.jase_remotes.tsv";
}

void OsdMenu::loadRemotes()
{
	remotes_.clear();
	std::ifstream f(remotesFilePath());
	std::string line;
	while (std::getline(f, line))
	{
		std::vector<std::string> cols;
		size_t start = 0;
		for (size_t i = 0; i <= line.size(); i++)
			if (i == line.size() || line[i] == '\t') { cols.push_back(line.substr(start, i - start)); start = i + 1; }
		if (cols.size() < 4)
			continue;
		RemoteConfig rc;
		rc.proto = atoi(cols[0].c_str());
		rc.host = cols[1];
		rc.port = (uint16_t)atoi(cols[2].c_str());
		rc.path = cols[3];
		rc.alias = cols.size() > 4 ? cols[4] : "";
		remotes_.push_back(rc);
	}
}

void OsdMenu::saveRemotes() const
{
	std::ofstream f(remotesFilePath(), std::ios::trunc);
	for (const auto& rc : remotes_)
		f << rc.proto << '\t' << rc.host << '\t' << rc.port << '\t' << rc.path << '\t' << rc.alias << '\n';
}

void OsdMenu::activateNetwork()
{
	mode_ = Mode::NetworkMenu;
	netSel_ = 0;
}

void OsdMenu::reconnectZiFi()
{
	ZiFi* zifi = minZX_->getZiFi();
	if (zifi && zifi->reconnect())
		setStatus("ZIFI: RECONNECTED", true);
	else
		setStatus("ZIFI: RECONNECT FAILED", false);
}

bool OsdMenu::connectActive(const RemoteConfig& rc)
{
	activeProto_ = (rc.proto == 0) ? Proto::Gopher : Proto::Tnfs;
	return (activeProto_ == Proto::Gopher) ? gopher_.connect(rc.host, rc.port)
	                                        : tnfs_.connect(rc.host, rc.port);
}

bool OsdMenu::remoteList(std::vector<Entry>& out)
{
	out.clear();
	if (activeProto_ == Proto::Gopher)
	{
		bool addUp = gopher_.cwdPath() != "/";
		std::vector<Gopher::Entry> ge;
		if (!gopher_.list(ge)) return false;
		if (addUp) out.push_back({ "..", true });
		for (const auto& e : ge) out.push_back({ e.display, e.isDir });
	}
	else
	{
		bool addUp = tnfs_.cwdPath() != "/";
		std::vector<Tnfs::Entry> te;
		if (!tnfs_.list(te)) return false;
		if (addUp) out.push_back({ "..", true });
		for (const auto& e : te) out.push_back({ e.name, e.isDir });
	}
	return true;
}

bool OsdMenu::remoteCwd(const std::string& name)
{
	return (activeProto_ == Proto::Gopher) ? gopher_.cwd(name) : tnfs_.cwd(name);
}

bool OsdMenu::remoteCwdUp()
{
	return (activeProto_ == Proto::Gopher) ? gopher_.cwdUp() : tnfs_.cwd("..");
}

std::string OsdMenu::remoteCwdPath() const
{
	return (activeProto_ == Proto::Gopher) ? gopher_.cwdPath() : tnfs_.cwdPath();
}

void OsdMenu::remoteDisconnect()
{
	if (activeProto_ == Proto::Gopher) gopher_.disconnect(); else tnfs_.disconnect();
}

bool OsdMenu::remoteLoadFile(const std::string& name)
{
	// Gopher's display text is a human description, not necessarily a
	// filename -- the real name with extension lives in the entry's
	// selector (Gopher::downloadBasename resolves that). TNFS entries
	// already are real filesystem names.
	std::string realName = (activeProto_ == Proto::Gopher) ? gopher_.downloadBasename(name) : name;

	bool isSna = hasExt(realName, ".sna");
	bool isZ80 = hasExt(realName, ".z80");
	bool isTap = hasExt(realName, ".tap");
	bool isTzx = hasExt(realName, ".tzx");
	if (!isSna && !isZ80 && !isTap && !isTzx)
	{
		setStatus(std::string("Unsupported: ") + realName, false);
		return false;
	}

	std::string tmpPath = "/tmp/jase_netload_" + std::to_string((long)getpid()) +
		(isSna ? ".sna" : isZ80 ? ".z80" : isTap ? ".tap" : ".tzx");
	bool dlOk = (activeProto_ == Proto::Gopher) ? gopher_.getToFile(name, tmpPath)
	                                             : tnfs_.getToFile(name, tmpPath);
	if (!dlOk)
	{
		setStatus(std::string("Download FAILED: ") + realName, false);
		return false;
	}

	FileMgr fileMgr;
	bool ok = false;
	if (isSna) ok = fileMgr.loadSNA(tmpPath.c_str(), minZX_);
	else if (isZ80) ok = fileMgr.loadZ80(tmpPath.c_str(), minZX_);
	else if (isTap) ok = fileMgr.loadTAP(tmpPath.c_str(), minZX_);
	else if (isTzx) ok = fileMgr.loadTZX(tmpPath.c_str(), minZX_);
	unlink(tmpPath.c_str()); // loaders read everything up front -- not needed after
	if (!ok)
		setStatus(std::string("Load FAILED: ") + realName, false);
	return ok;
}

void OsdMenu::activateRemote()
{
	int n = (int)remotes_.size();
	if (remoteSel_ == n) { beginAddRemote(); return; } // trailing "[ADD REMOTE]" row
	if (remoteSel_ < 0 || remoteSel_ >= n) return;

	const RemoteConfig rc = remotes_[remoteSel_];
	if (!connectActive(rc))
	{
		setStatus(std::string("Connect FAILED: ") + rc.host, false);
		mode_ = Mode::RemoteList;
		return;
	}
	if (!rc.path.empty())
		remoteCwd(rc.path);
	if (!remoteList(entries_))
	{
		setStatus("Listing FAILED", false);
		remoteDisconnect();
		mode_ = Mode::RemoteList;
		return;
	}
	fileSel_ = 0;
	fileScroll_ = 0;
	mode_ = Mode::RemoteBrowser;
}

void OsdMenu::activateRemoteFile()
{
	if (entries_.empty())
		return;
	const Entry e = entries_[fileSel_];

	if (e.name == "..")
	{
		remoteCwdUp();
		if (!remoteList(entries_)) setStatus("Listing FAILED", false);
		fileSel_ = 0; fileScroll_ = 0;
		return;
	}
	if (e.isDir)
	{
		if (!remoteCwd(e.name)) { setStatus("CWD FAILED", false); return; }
		if (!remoteList(entries_)) setStatus("Listing FAILED", false);
		fileSel_ = 0; fileScroll_ = 0;
		return;
	}

	if (remoteLoadFile(e.name))
	{
		remoteDisconnect();
		close(); // load succeeded -- resume play immediately
	}
	// on failure remoteLoadFile() already set a status message; stay put
}

void OsdMenu::forgetSelectedRemote()
{
	int n = (int)remotes_.size();
	if (remoteSel_ < 0 || remoteSel_ >= n)
		return; // on the "[ADD REMOTE]" row, or the list is empty
	remotes_.erase(remotes_.begin() + remoteSel_);
	saveRemotes();
	if (remoteSel_ > (int)remotes_.size())
		remoteSel_ = (int)remotes_.size();
}

void OsdMenu::reloadRemoteBrowser()
{
	if (!remoteList(entries_))
	{
		setStatus("Reload FAILED", false);
		return;
	}
	if (entries_.empty())
		fileSel_ = 0;
	else if (fileSel_ >= (int)entries_.size())
		fileSel_ = (int)entries_.size() - 1;
	if (fileScroll_ > fileSel_)
		fileScroll_ = fileSel_;
	setStatus("Reloaded", true);
}

void OsdMenu::saveSelectedRemoteFile()
{
	if (entries_.empty())
		return;
	const Entry e = entries_[fileSel_];
	if (e.name == "..")
		return;
	if (e.isDir)
	{
		setStatus("Can't save a directory", false);
		return;
	}

	std::string realName = (activeProto_ == Proto::Gopher) ? gopher_.downloadBasename(e.name) : e.name;
	std::string destPath = "./" + realName;
	bool ok = (activeProto_ == Proto::Gopher) ? gopher_.getToFile(e.name, destPath)
	                                           : tnfs_.getToFile(e.name, destPath);
	setStatus(ok ? (std::string("Saved: ") + realName) : (std::string("Save FAILED: ") + realName), ok);
}

void OsdMenu::beginAddRemote()
{
	mode_ = Mode::ProtoPicker;
	protoSel_ = 0;
}

void OsdMenu::activateProto()
{
	pendingProto_ = (protoSel_ == 0) ? Proto::Gopher : Proto::Tnfs;
	pendingHost_.clear(); pendingPort_.clear(); pendingPath_.clear(); pendingAlias_.clear();
	startTextField(TextField::Host);
}

void OsdMenu::startTextField(TextField f)
{
	pendingField_ = f;
	textPurpose_ = TextPurpose::AddRemote;
	mode_ = Mode::TextInput;
	switch (f)
	{
		case TextField::Host:
			textLabel_ = "HOST"; setTextBuf(pendingHost_);
			break;
		case TextField::Port:
			textLabel_ = "PORT";
			setTextBuf(pendingPort_.empty() ? (pendingProto_ == Proto::Gopher ? "70" : "16384") : pendingPort_);
			break;
		case TextField::Path:
			textLabel_ = "START PATH (OPTIONAL)"; setTextBuf(pendingPath_);
			break;
		case TextField::Alias:
			textLabel_ = "ALIAS (OPTIONAL)"; setTextBuf(pendingAlias_);
			break;
	}
}

void OsdMenu::advanceTextField()
{
	if (textPurpose_ == TextPurpose::Fdd3000SaveAs)
	{
		if (textBuf_.empty())
		{
			setStatus("Expected a filename", false);
			return;
		}
		bool ok = minZX_->getFdd3000()->saveDiskAs(fdd3000DriveSlot_, textBuf_.c_str());
		setStatus(ok ? "Disk saved" : "Save FAILED", ok);
		mode_ = Mode::Fdd3000DriveMenu;
		return;
	}

	if (textPurpose_ == TextPurpose::PeriphHostPort)
	{
		size_t colon = textBuf_.rfind(':');
		if (colon == std::string::npos || colon == 0 || colon == textBuf_.size() - 1)
		{
			setStatus("Expected HOST:PORT", false);
			return;
		}
		std::string host = textBuf_.substr(0, colon);
		int port = atoi(textBuf_.substr(colon + 1).c_str());
		bool ok = false;
		switch (detailPeriphId_)
		{
			case PeriphId::ZiFi:       ok = minZX_->getZiFi()->connectTo(host.c_str(), port); break;
			case PeriphId::Dandanator: ok = minZX_->getMultiply()->connectTo(host.c_str(), port); break;
			case PeriphId::Sdi8255:    ok = minZX_->getSDI8255()->connectBridge(host.c_str(), port); break;
			default: break;
		}
		setStatus(ok ? "Connected" : "Connect FAILED", ok);
		mode_ = Mode::PeriphDetail;
		return;
	}

	switch (pendingField_)
	{
		case TextField::Host:
			if (textBuf_.empty())
				return; // required -- stay in this field
			pendingHost_ = textBuf_;
			startTextField(TextField::Port);
			return;
		case TextField::Port:
			pendingPort_ = textBuf_;
			startTextField(TextField::Path);
			return;
		case TextField::Path:
			pendingPath_ = textBuf_;
			startTextField(TextField::Alias);
			return;
		case TextField::Alias:
		{
			pendingAlias_ = textBuf_;
			RemoteConfig rc;
			rc.proto = (pendingProto_ == Proto::Gopher) ? 0 : 1;
			rc.host = pendingHost_;
			rc.port = (uint16_t)atoi(pendingPort_.c_str());
			if (rc.port == 0) rc.port = (pendingProto_ == Proto::Gopher) ? 70 : 16384;
			rc.path = pendingPath_;
			rc.alias = pendingAlias_;
			remotes_.push_back(rc);
			saveRemotes();
			remoteSel_ = (int)remotes_.size() - 1;
			mode_ = Mode::RemoteList;
			return;
		}
	}
}


// ---- ImGui menu (2026-12-25 full integration) --------------------------
//
// One floating ImGui window per frame while isOpen(), title/content keyed
// off mode_, same state machine the old handleKey()/render() pair drove.
// Esc/back-navigation is handled right here (verbatim copy of the old
// handleKey() Esc switch); Up/Down/Enter navigation between rows comes
// from ImGui's own keyboard nav (ImGuiConfigFlags_NavEnableKeyboard, set
// once in main.cpp) instead of the old topSel_-style manual index
// tracking -- a click (or nav-focus + Enter) on a row calls the SAME
// activateX() methods the old code did, just triggered differently.

// Draws `items` as Selectables; returns the index clicked (or
// nav-activated via Enter/Space) this frame, -1 if none.
static int imguiActivatableList(const std::vector<std::string>& items)
{
	int activated = -1;
	for (int i = 0; i < (int)items.size(); i++)
	{
		ImGui::PushID(i);
		if (ImGui::Selectable(items[i].c_str()))
			activated = i;
		ImGui::PopID();
	}
	return activated;
}

void OsdMenu::renderImGui()
{
	if (mode_ == Mode::Closed)
	{
		lastRenderedMode_ = Mode::Closed;
		return;
	}

	if (statusFramesLeft_ > 0)
		statusFramesLeft_--;

	// Esc: same back-navigation table handleKey() used to drive, verbatim.
	if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
	{
		switch (mode_)
		{
			case Mode::StorageMenu:   mode_ = Mode::TopMenu; break;
			case Mode::FileBrowser:
				mode_ = (browseAction_ == Action::LoadSnapshot || browseAction_ == Action::LoadTape) ? Mode::StorageMenu
				      : (browseAction_ == Action::LoadFdd3000Disk) ? Mode::Fdd3000DriveMenu
				      : Mode::PeriphDetail;
				break;
			case Mode::NetworkMenu:   mode_ = Mode::TopMenu; break;
			case Mode::RemoteList:    mode_ = Mode::NetworkMenu; break;
			case Mode::ProtoPicker:   mode_ = Mode::RemoteList; break;
			case Mode::TextInput:
				mode_ = (textPurpose_ == TextPurpose::PeriphHostPort) ? Mode::PeriphDetail
				      : (textPurpose_ == TextPurpose::Fdd3000SaveAs) ? Mode::Fdd3000DriveMenu
				      : Mode::RemoteList;
				break;
			case Mode::Fdd3000NewDiskFormat: mode_ = Mode::Fdd3000DriveMenu; break;
			case Mode::Fdd3000DriveMenu:     mode_ = Mode::PeriphDetail; break;
			case Mode::RemoteBrowser: remoteDisconnect(); mode_ = Mode::RemoteList; break;
			case Mode::ZxKeyboard:    mode_ = Mode::TopMenu; break;
			case Mode::OptionsMenu:   mode_ = Mode::TopMenu; break;
			case Mode::MachinePicker: mode_ = Mode::OptionsMenu; break;
			case Mode::ResetMenu:     mode_ = Mode::TopMenu; break;
			case Mode::PeriphDetail:
				mode_ = (detailPeriphId_ == PeriphId::ZiFi) ? Mode::NetworkMenu : Mode::StorageMenu;
				break;
			default:                  close(); break; // TopMenu
		}
		lastRenderedMode_ = mode_;
		return;
	}
	if (mode_ == Mode::Closed) // Esc above may have called close()
		return;

	// Captured NOW, before this frame's click handlers get a chance to
	// change mode_ (e.g. ProtoPicker's own Selectable click calls
	// activateProto(), which can set mode_ = TextInput mid-frame, same
	// frame ProtoPicker's own content is what actually got drawn) --
	// modeAtEntry is "what this frame actually rendered", which is the
	// correct value for lastRenderedMode_ at the end, and for detecting
	// "just switched into TextInput" below. Comparing against mode_
	// itself (which may already be the NEW mode by then) made the
	// auto-focus below fire one frame too early, never actually landing
	// on the frame that draws the InputText -- confirmed live: typing
	// immediately after opening a text field went nowhere until the
	// field was clicked by hand.
	const Mode modeAtEntry = mode_;

	static const char* kPeriphTitles[] = { "MULTIFACE ONE", "DIVIDE", "DANDANATOR", "SDI8255", "FDD3000", "ZIFI" };
	static const char* kDriveLetter[4] = { "A", "B", "C", "D" };

	std::string title;
	switch (mode_)
	{
		case Mode::TopMenu:       title = "JASE MENU"; break;
		case Mode::StorageMenu:   title = "STORAGE"; break;
		case Mode::OptionsMenu:   title = "OPTIONS"; break;
		case Mode::MachinePicker: title = "PREFERRED MACHINE (RESTART)"; break;
		case Mode::ResetMenu:     title = "RESET"; break;
		case Mode::NetworkMenu:   title = "NETWORK"; break;
		case Mode::RemoteList:    title = remotes_.empty() ? "REMOTE" : "REMOTE (FORGET button per row)"; break;
		case Mode::ProtoPicker:   title = "ADD REMOTE: PROTOCOL"; break;
		case Mode::TextInput:
			title = (textPurpose_ == TextPurpose::PeriphHostPort) ? "CONNECT"
			      : (textPurpose_ == TextPurpose::Fdd3000SaveAs) ? "FDD3000"
			      : "ADD REMOTE";
			break;
		case Mode::RemoteBrowser: title = (activeProto_ == Proto::Gopher) ? "GOPHER" : "TNFS"; break;
		case Mode::ZxKeyboard:    title = "ZX KEYBOARD"; break;
		case Mode::PeriphDetail:  title = kPeriphTitles[(int)detailPeriphId_]; break;
		case Mode::Fdd3000DriveMenu:
			title = std::string("FDD3000 DISK ") + kDriveLetter[fdd3000DriveSlot_] + ": "
			      + pathOrNone(minZX_->getFdd3000()->getDiskPath(fdd3000DriveSlot_));
			break;
		case Mode::Fdd3000NewDiskFormat: title = std::string("NEW DISK ") + kDriveLetter[fdd3000DriveSlot_]; break;
		case Mode::FileBrowser:
			switch (browseAction_)
			{
				case Action::LoadSnapshot: title = "LOAD SNAPSHOT"; break;
				case Action::LoadTape: title = "LOAD TAPE"; break;
				case Action::LoadMultiface1Rom: title = "MULTIFACE ONE ROM"; break;
				case Action::LoadDivideRom: title = "DIVIDE ROM"; break;
				case Action::LoadDivideDisk: title = "DIVIDE DISK"; break;
				case Action::LoadDandanatorRom: title = "DANDANATOR ROM"; break;
				case Action::LoadSdi8255Rom: title = "SDI8255 ROM"; break;
				case Action::LoadFdd3000Rom: title = "FDD3000 ROM"; break;
				case Action::LoadFdd3000StationRom: title = "FDD3000 STATION ROM"; break;
				case Action::LoadFdd3000Disk: title = "FDD3000 DISK"; break;
				default: title = "LOAD FILE"; break;
			}
			break;
		default: title = "JASE MENU"; break;
	}

	// Rows for the simple list-based modes, gathered here (not just inside
	// the render switch below) so their text can ALSO feed the width probe
	// below -- same data either way, built once. FileBrowser/RemoteBrowser
	// are deliberately excluded: their entries_ list can be arbitrarily
	// long/many, and already renders in a fixed-size scrollable child
	// (see the render switch), not something that should stretch the
	// whole window to fit one long filename.
	std::vector<std::string> widthProbeRows;
	switch (mode_)
	{
		case Mode::TopMenu:
			widthProbeRows = { "STORAGE >", "OPTIONS >", "RESET >", "NETWORK >", "ZX KEYBOARD", "CLOSE MENU" };
			break;
		case Mode::StorageMenu:
			widthProbeRows = {
				"LOAD SNAPSHOT (.SNA/.Z80)", "LOAD TAPE (.TAP/.TZX)",
				"SAVE SNAPSHOT AS .SNA", "SAVE SNAPSHOT AS .Z80",
				"MULTIFACE ONE >", "DIVIDE >", "DANDANATOR >", "SDI8255 >", "FDD3000 >",
			};
			break;
		case Mode::OptionsMenu:
			widthProbeRows = {
				std::string("PREFERRED MACHINE: ") + kMachineNames[prefMachineIdx_] + " >",
				"TURBOSOUND (RESTART)", "TIMEX HIRES", "PC KEYS", "TAPE FASTLOAD",
				"SHOW INDICATORS", "SHOW FPS", "AUTOSAVE SETTINGS",
			};
			break;
		case Mode::MachinePicker: widthProbeRows = { kMachineNames[0], kMachineNames[1], kMachineNames[2] }; break;
		case Mode::ResetMenu:     widthProbeRows = { "RESET (F11)", "SAVE CONFIG" }; break;
		case Mode::NetworkMenu:   widthProbeRows = { "REMOTE >", "ZIFI >" }; break;
		case Mode::ProtoPicker:   widthProbeRows = { "GOPHER", "TNFS" }; break;
		case Mode::TextInput:     widthProbeRows = { textLabel_, textBuf_ }; break;
		case Mode::ZxKeyboard:
			widthProbeRows = {
				"SYMBOL SHIFT (ALT) + KEY =",
				"1=! 2=@ 3=# 4=$ 5=% 6=& 7=' 8=( 9=) 0=_",
				"Q=<= W=<> E=>= R=< T=> Y=[ U=] O=; P=\"",
				"A=~ S=| D=\\ F={ G=} H=^ J=- K=+ L==",
				"Z=: X=GBP C=? V=/ B=* N=, M=.",
			};
			break;
		case Mode::PeriphDetail: periphDetailRows(detailPeriphId_, widthProbeRows); break;
		case Mode::Fdd3000DriveMenu: widthProbeRows = { "EJECT", "INSERT NEW", "INSERT DSK", "SAVE DISK" }; break;
		case Mode::Fdd3000NewDiskFormat:
		{
			static const TosFs::Preset kPresets[4] = {
				TosFs::Preset::TosTimex, TosFs::Preset::TosTimex640,
				TosFs::Preset::TosTimex320, TosFs::Preset::TosTimex320Alt,
			};
			for (TosFs::Preset p : kPresets) widthProbeRows.push_back(TosFs::presetName(p));
			break;
		}
		case Mode::RemoteList:
			for (const auto& rc : remotes_)
			{
				if (!rc.alias.empty())
					widthProbeRows.push_back(rc.alias);
				else
				{
					char b[128];
					snprintf(b, sizeof(b), "%s:%u (%s)", rc.host.c_str(), (unsigned)rc.port,
						rc.proto == 0 ? "gopher" : "tnfs");
					widthProbeRows.push_back(b);
				}
			}
			widthProbeRows.push_back("[ADD REMOTE] FORGET"); // FORGET button adds to the row's real width too
			break;
		default: break; // FileBrowser/RemoteBrowser: title alone, see comment above
	}

	// "###jase_menu" is a STABLE id suffix -- without it, every distinct
	// title string (StorageMenu vs PeriphDetail vs...) is a brand new
	// ImGui window as far as ImGui's own bookkeeping is concerned, losing
	// position/size continuity on every single mode transition. The
	// visible label (everything before "###") still updates normally.
	// AlwaysAutoResize sizes to the BODY content only, not the title bar
	// text -- a long dynamic title (e.g. "FDD3000 DISK A: /some/path")
	// or a long row (e.g. a saved remote's host:port) would otherwise get
	// silently clipped if other currently-visible content is narrower, so
	// force a minimum width from the single longest string actually on
	// screen this frame (title included).
	float minWidth = ImGui::CalcTextSize(title.c_str()).x;
	for (const std::string& row : widthProbeRows)
		minWidth = std::max(minWidth, ImGui::CalcTextSize(row.c_str()).x);
	minWidth += 60.0f; // padding for the window border/close button/row margins
	ImGui::SetNextWindowSizeConstraints(ImVec2(minWidth, 0), ImVec2(1.0e9f, 1.0e9f));
	ImGui::SetNextWindowSize(ImVec2(std::max(560.0f, minWidth), 0), ImGuiCond_FirstUseEver);
	ImGui::Begin((title + "###jase_menu").c_str(), nullptr,
		ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);

	switch (mode_)
	{
		case Mode::TopMenu:
		{
			static const char* kItems[kTopItemCount] = {
				"STORAGE >", "OPTIONS >", "RESET >", "NETWORK >", "ZX KEYBOARD", "CLOSE MENU",
			};
			int clicked = imguiActivatableList(std::vector<std::string>(kItems, kItems + kTopItemCount));
			if (clicked >= 0) { topSel_ = clicked; activateTop(); }
			break;
		}
		case Mode::StorageMenu:
		{
			static const char* kItems[kStorageItemCount] = {
				"LOAD SNAPSHOT (.SNA/.Z80)", "LOAD TAPE (.TAP/.TZX)",
				"SAVE SNAPSHOT AS .SNA", "SAVE SNAPSHOT AS .Z80",
				"MULTIFACE ONE >", "DIVIDE >", "DANDANATOR >", "SDI8255 >", "FDD3000 >",
			};
			int clicked = imguiActivatableList(std::vector<std::string>(kItems, kItems + kStorageItemCount));
			if (clicked >= 0) { storageSel_ = clicked; activateStorage(); }
			break;
		}
		case Mode::OptionsMenu:
		{
			std::string machLabel = std::string("PREFERRED MACHINE: ") + kMachineNames[prefMachineIdx_] + " >";
			if (ImGui::Selectable(machLabel.c_str())) { optionsSel_ = 0; activateOptions(); }
			bool v;
			v = prefTurboSound_;
			if (ImGui::Checkbox("TURBOSOUND (RESTART)", &v)) { optionsSel_ = 1; activateOptions(); }
			v = minZX_->isTimexVideo();
			if (ImGui::Checkbox("TIMEX HIRES", &v)) { optionsSel_ = 2; activateOptions(); }
			v = minZX_->isPcKeys();
			if (ImGui::Checkbox("PC KEYS", &v)) { optionsSel_ = 3; activateOptions(); }
			v = minZX_->isTapeFastload();
			if (ImGui::Checkbox("TAPE FASTLOAD", &v)) { optionsSel_ = 4; activateOptions(); }
			v = showIndicators_;
			if (ImGui::Checkbox("SHOW INDICATORS", &v)) { optionsSel_ = 5; activateOptions(); }
			v = showFps_;
			if (ImGui::Checkbox("SHOW FPS", &v)) { optionsSel_ = 6; activateOptions(); }
			v = autosaveSettings_;
			if (ImGui::Checkbox("AUTOSAVE SETTINGS", &v)) { optionsSel_ = 7; activateOptions(); }
			break;
		}
		case Mode::MachinePicker:
		{
			int clicked = imguiActivatableList({ kMachineNames[0], kMachineNames[1], kMachineNames[2] });
			if (clicked >= 0) { machinePickerSel_ = clicked; activateMachinePicker(); }
			break;
		}
		case Mode::ResetMenu:
		{
			int clicked = imguiActivatableList({ "RESET (F11)", "SAVE CONFIG" });
			if (clicked >= 0) { resetSel_ = clicked; activateReset(); }
			break;
		}
		case Mode::NetworkMenu:
		{
			int clicked = imguiActivatableList({ "REMOTE >", "ZIFI >" });
			if (clicked == 0) { loadRemotes(); mode_ = Mode::RemoteList; remoteSel_ = 0; }
			else if (clicked == 1) openPeriphDetail(PeriphId::ZiFi);
			break;
		}
		case Mode::RemoteList:
		{
			std::vector<std::string> items;
			for (const auto& rc : remotes_)
			{
				if (!rc.alias.empty())
					items.push_back(rc.alias);
				else
				{
					char b[128];
					snprintf(b, sizeof(b), "%s:%u (%s)", rc.host.c_str(), (unsigned)rc.port,
						rc.proto == 0 ? "gopher" : "tnfs");
					items.push_back(b);
				}
			}
			items.push_back("[ADD REMOTE]");
			int clickedIdx = -1, forgetIdx = -1, focusedIdx = -1;
			for (int i = 0; i < (int)items.size(); i++)
			{
				ImGui::PushID(i);
				if (ImGui::Selectable(items[i].c_str()))
					clickedIdx = i;
				if (ImGui::IsItemFocused())
					focusedIdx = i; // tracks arrow-key nav focus, for F8 below
				if (i < (int)remotes_.size())
				{
					ImGui::SameLine();
					if (ImGui::SmallButton("FORGET"))
						forgetIdx = i;
				}
				ImGui::PopID();
			}
			// F8 (keyboard muscle memory, same key the old handleKey()-
			// driven menu used) forgets whichever row currently has nav
			// focus -- same effect as clicking that row's own FORGET.
			if (forgetIdx < 0 && focusedIdx >= 0 && focusedIdx < (int)remotes_.size()
			    && ImGui::IsKeyPressed(ImGuiKey_F8, false))
				forgetIdx = focusedIdx;
			if (forgetIdx >= 0) { remoteSel_ = forgetIdx; forgetSelectedRemote(); }
			else if (clickedIdx >= 0) { remoteSel_ = clickedIdx; activateRemote(); }
			break;
		}
		case Mode::ProtoPicker:
		{
			int clicked = imguiActivatableList({ "GOPHER", "TNFS" });
			if (clicked >= 0) { protoSel_ = clicked; activateProto(); }
			break;
		}
		case Mode::TextInput:
		{
			ImGui::TextUnformatted(textLabel_.c_str());
			// Re-focus whenever we just entered TextInput mode OR the
			// field itself changed underneath us (Host -> Port -> Path ->
			// Alias all stay in Mode::TextInput -- see
			// lastRenderedTextLabel_'s own comment). Without the second
			// half of this check, confirmed live: only the FIRST field of
			// a multi-step wizard could be typed into without clicking it
			// by hand first -- Enter still advanced to the next field,
			// but focus was never handed back to the (new) input box, so
			// typing and even a second Enter silently went nowhere.
			if (lastRenderedMode_ != modeAtEntry || lastRenderedTextLabel_ != textLabel_)
				ImGui::SetKeyboardFocusHere();
			bool enterPressed = ImGui::InputText("##textinput", textInputBuf_, sizeof(textInputBuf_),
				ImGuiInputTextFlags_EnterReturnsTrue);
			textBuf_ = textInputBuf_; // keep the std::string mirror current for advanceTextField()
			ImGui::SameLine();
			bool confirmClicked = ImGui::Button("OK");
			lastRenderedTextLabel_ = textLabel_;
			if (enterPressed || confirmClicked)
				advanceTextField();
			break;
		}
		case Mode::ZxKeyboard:
		{
			static const char* kLines[] = {
				"SYMBOL SHIFT (ALT) + KEY =",
				"1=! 2=@ 3=# 4=$ 5=% 6=& 7=' 8=( 9=) 0=_",
				"Q=<= W=<> E=>= R=< T=> Y=[ U=] O=; P=\"",
				"A=~ S=| D=\\ F={ G=} H=^ J=- K=+ L==",
				"Z=: X=GBP C=? V=/ B=* N=, M=.",
			};
			for (const char* l : kLines)
				ImGui::TextUnformatted(l);
			if (ImGui::Button("CLOSE"))
				mode_ = Mode::TopMenu;
			break;
		}
		case Mode::PeriphDetail:
		{
			std::vector<std::string> items;
			periphDetailRows(detailPeriphId_, items);
			int clicked = imguiActivatableList(items);
			if (clicked >= 0) { periphDetailSel_ = clicked; activatePeriphDetailRow(detailPeriphId_, clicked); }
			break;
		}
		case Mode::Fdd3000DriveMenu:
		{
			static const char* kRows[4] = { "EJECT", "INSERT NEW", "INSERT DSK", "SAVE DISK" };
			for (int i = 0; i < 4; i++)
			{
				ImGui::PushID(i);
				bool clicked = ImGui::Selectable(kRows[i]);
				ImGui::PopID();
				if (clicked)
				{
					if (i != fdd3000DriveMenuSel_) fdd3000PendingConfirm_ = false;
					fdd3000DriveMenuSel_ = i;
					activateFdd3000DriveMenuRow(i);
					break;
				}
			}
			break;
		}
		case Mode::Fdd3000NewDiskFormat:
		{
			static const TosFs::Preset kPresets[4] = {
				TosFs::Preset::TosTimex, TosFs::Preset::TosTimex640,
				TosFs::Preset::TosTimex320, TosFs::Preset::TosTimex320Alt,
			};
			std::vector<std::string> items;
			for (TosFs::Preset p : kPresets) items.push_back(TosFs::presetName(p));
			int clicked = imguiActivatableList(items);
			if (clicked >= 0) { newDiskFormatSel_ = clicked; activateNewDiskFormat(); }
			break;
		}
		case Mode::FileBrowser:
		case Mode::RemoteBrowser:
		{
			bool isRemote = (mode_ == Mode::RemoteBrowser);
			std::string path = isRemote ? remoteCwdPath() : cwd_;
			ImGui::TextWrapped("PATH: %s", path.c_str());
			if (isRemote)
			{
				if (ImGui::Button("RELOAD (F2)")) reloadRemoteBrowser();
				ImGui::SameLine();
				if (ImGui::Button("SAVE COPY (F5)")) saveSelectedRemoteFile();
				if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) reloadRemoteBrowser();
				if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) saveSelectedRemoteFile();
			}
			ImGui::BeginChild("entries", ImVec2(520, 420), true);
			for (int i = 0; i < (int)entries_.size(); i++)
			{
				const Entry& e = entries_[i];
				std::string label = e.name + ((e.isDir && e.name != "..") ? "  <DIR>" : "");
				ImGui::PushID(i);
				bool clicked = ImGui::Selectable(label.c_str());
				ImGui::PopID();
				if (clicked)
				{
					fileSel_ = i;
					if (isRemote) activateRemoteFile(); else activateFile();
					break;
				}
			}
			ImGui::EndChild();
			break;
		}
		case Mode::Closed:
			break;
	}

	if (statusFramesLeft_ > 0)
	{
		ImGui::Separator();
		ImGui::TextColored(statusOk_ ? ImVec4(0.0f, 1.0f, 1.0f, 1.0f) : ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
			"%s", status_.c_str());
	}

	ImGui::End();
	lastRenderedMode_ = modeAtEntry;
}

// Palette renderHud()'s own persistent LED/FPS overlay still needs --
// everything else that used this (the old pixel-drawn menu) is gone.
static const uint32_t kOsdBlack    = 0xFF000000;
static const uint32_t kOsdWhiteBri = 0xFFFFFFFF;
static const uint32_t kOsdGreenBri = 0xFF00FF00;

// --- drawing (still needed by renderHud()'s own persistent LED/FPS
// overlay, which draws straight into the Spectrum's own pixel buffer,
// not an ImGui window -- see renderHud()'s own comment) ----------------

void OsdMenu::fillRect(uint8_t* pixels, int texW, int texH, int x, int y, int w, int h, uint32_t argb) const
{
	uint8_t a = (argb >> 24) & 0xFF, r = (argb >> 16) & 0xFF, g = (argb >> 8) & 0xFF, b = argb & 0xFF;
	int x0 = std::max(0, x), y0 = std::max(0, y);
	int x1 = std::min(texW, x + w), y1 = std::min(texH, y + h);
	for (int yy = y0; yy < y1; yy++)
	{
		uint8_t* row = pixels + (size_t)texW * 4 * yy;
		for (int xx = x0; xx < x1; xx++)
		{
			uint8_t* px = row + xx * 4;
			px[0] = b; px[1] = g; px[2] = r; px[3] = a;
		}
	}
}

int OsdMenu::glyphWidth(unsigned char ch) const
{
	int rel = (int)ch - kOsdFontFirstChar;
	if (rel < 0 || rel >= kOsdFontCharCount) rel = '?' - kOsdFontFirstChar;
	return kOsdFont[rel].width;
}

int OsdMenu::textWidth(const std::string& text) const
{
	int w = 0;
	for (unsigned char ch : text)
		w += glyphWidth(ch) * kFontScale + kFontScale; // glyph + 1px inter-glyph gap
	return w;
}

void OsdMenu::drawText(uint8_t* pixels, int texW, int texH, int x, int y, const std::string& text, uint32_t argb) const
{
	uint8_t a = (argb >> 24) & 0xFF, r = (argb >> 16) & 0xFF, g = (argb >> 8) & 0xFF, b = argb & 0xFF;
	int cx = x;
	for (unsigned char ch : text)
	{
		int rel = (int)ch - kOsdFontFirstChar;
		if (rel < 0 || rel >= kOsdFontCharCount) rel = '?' - kOsdFontFirstChar;
		const OsdGlyph& glyph = kOsdFont[rel];
		for (int row = 0; row < kOsdFontHeight; row++)
		{
			uint8_t bits = glyph.rows[row];
			for (int col = 0; col < glyph.width; col++)
			{
				if (!(bits & (1 << (glyph.width - 1 - col))))
					continue;
				int px0 = cx + col * kFontScale;
				int py0 = y + row * kFontScale;
				for (int dy = 0; dy < kFontScale; dy++)
				{
					int yy = py0 + dy;
					if (yy < 0 || yy >= texH) continue;
					uint8_t* rowPtr = pixels + (size_t)texW * 4 * yy;
					for (int dx = 0; dx < kFontScale; dx++)
					{
						int xx = px0 + dx;
						if (xx < 0 || xx >= texW) continue;
						uint8_t* px = rowPtr + xx * 4;
						px[0] = b; px[1] = g; px[2] = r; px[3] = a;
					}
				}
			}
		}
		cx += glyph.width * kFontScale + kFontScale; // glyph width + 1px gap
	}
}

void OsdMenu::renderHud(uint8_t* pixels, int texW, int texH, double fps)
{
	const int kPad = 2;

	// Disk-activity LED, bottom-right -- small square, GREEN while
	// active, drawn NOT AT ALL while idle (user's own call, 2026-11-14:
	// "w stanie spoczynku powinien mieć kolor transparentny - lepiej
	// wtedy widać" -- a solid idle-color square was more visual clutter
	// than signal; skipping the draw entirely is simpler and more
	// correct than attempting real alpha blending into this ARGB8888
	// buffer). Not a copy of any specific icon shape (see CLAUDE.md's
	// GPL firewall note) -- this is original.
	if (showIndicators_ && minZX_->getFdd3000()->isEnabled() && minZX_->getFdd3000()->isRecentlyActive())
	{
		const int kLedSize = 4 * kFontScale;
		int x = texW - kLedSize - kPad;
		int y = texH - kLedSize - kPad;
		fillRect(pixels, texW, texH, x, y, kLedSize, kLedSize, kOsdGreenBri);
	}

	// Short FPS readout, top-right -- deliberately terse (just the
	// number, per the user's own request: "napis skrócony to tylko FPS
	// -- więcej nie trzeba"), with a solid background so it stays
	// legible over any live Spectrum picture underneath.
	if (showFps_)
	{
		char buf[16];
		snprintf(buf, sizeof(buf), "%.0f FPS", fps);
		int w = textWidth(buf);
		int x = texW - w - kPad - kFontScale;
		int y = kPad;
		fillRect(pixels, texW, texH, x - kFontScale, y - kFontScale,
		         w + 2 * kFontScale, kOsdFontHeight * kFontScale + 2 * kFontScale, kOsdBlack);
		drawText(pixels, texW, texH, x, y, buf, kOsdWhiteBri);
	}
}
