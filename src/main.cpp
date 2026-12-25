#include <iostream>
#include <iomanip>
#include <vector>
#include <fstream>
#include <csignal>

#ifdef _MSC_VER
#pragma comment(lib, "SDL2.lib")
#pragma comment(lib, "SDL2main.lib")
#endif

#include "SDL.h"
#include "minzx.h"
#include "filemgr.h"
#include "debugserver.h"
#include "ZiFi.h"
#include "Multiface.h"
#include "DivIde.h"
#include "Dandanator.h"
#include "Multiply.h"
#include "SDI_8255.h"
#include "Fdd3000.h"
#include "FujiNetZx.h"
#include "OsdMenu.h"
#include <nlohmann/json.hpp> // nlohmann-json3-dev (apt) -- see Makefile's INCLUDES comment
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <cctype>
#include <sys/stat.h>

// PROTOTYPE (claude/imgui-options-prototype branch only -- see that
// branch's own commit): feasibility check for replacing OsdMenu's own
// hand-rolled per-mode enum/switch/render triplication with an immediate-
// mode UI. Not meant to coexist with OsdMenu long-term -- this is a
// throwaway side-by-side screen, F2 toggles it, OsdMenu itself is
// untouched.
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"
#include "OsdFont.h"
#include "Tnfs.h"

using json = nlohmann::json;

// Helpers for settingsToArgs() below: nlohmann::json's own .value(key,
// default) throws if the key IS present but holds `null` (our schema's
// convention for "not set" -- e.g. "rom": null), not just when it's
// absent -- these treat missing-or-null identically, returning `def`
// for both, which is what every call site below actually wants.
static std::string jStr(const json& j, const char* key)
{
	if (!j.contains(key) || j[key].is_null()) return "";
	return j[key].get<std::string>();
}
static bool jBool(const json& j, const char* key)
{
	if (!j.contains(key) || j[key].is_null()) return false;
	return j[key].get<bool>();
}
static const json& jObj(const json& j, const char* key)
{
	static const json kEmpty = json::object();
	if (!j.contains(key) || !j[key].is_object()) return kEmpty;
	return j[key];
}

// Default --settings/--config target when NEITHER flag was passed on the
// command line -- $XDG_CONFIG_HOME/jase/settings.json, falling back to
// $HOME/.config/jase/settings.json, creating both directories if they
// don't exist yet. Mirrors fusex's own compat_get_config_path() exactly
// (XDG_CONFIG_HOME-or-~/.config, plus a per-app subdirectory) -- see
// ~/src/fusex/compat/unix/paths.c. Deliberately NOT the repo-root
// settings.json (that file stays a checked-in documentation template,
// loaded only via an explicit --settings/--config) -- autosaving over a
// git-tracked file just because `./jase` happened to be launched from
// the repo root would be a nasty surprise (user, 2026-12-25).
static std::string defaultConfigPath()
{
	const char* xdgConfigHome = getenv("XDG_CONFIG_HOME");
	std::string base;
	if (xdgConfigHome && xdgConfigHome[0])
		base = xdgConfigHome;
	else {
		const char* home = getenv("HOME");
		if (!home) return "settings.json"; // no $HOME at all -- same CWD fallback as before
		base = std::string(home) + "/.config";
	}
	mkdir(base.c_str(), 0700); // ignore EEXIST, same as fusex's own compat_get_config_path()
	std::string dir = base + "/jase";
	mkdir(dir.c_str(), 0700);
	return dir + "/settings.json";
}

// --settings PATH: reads a settings.json (see that file's own
// "_description" fields for the schema) and expands it into the exact
// same flags the rest of this file already parses from argv --
// deliberately NOT a separate code path, so settings.json can never
// drift out of sync with what --help documents. Returned args are
// prepended to the real argv (settings.json first, real CLI flags
// after), so an explicit flag on the command line always overrides the
// matching settings.json value -- every parsing loop below takes the
// LAST matching occurrence for value flags, and repeating a boolean
// flag is harmless.
static std::vector<std::string> settingsToArgs(const json& root)
{
	std::vector<std::string> args;
	auto flag = [&](bool cond, const char* f) { if (cond) args.push_back(f); };
	auto valFlag = [&](const json& section, const char* key, const char* f) {
		std::string s = jStr(section, key);
		if (!s.empty()) { args.push_back(f); args.push_back(s); }
	};
	auto hostPort = [&](const json& section, const char* hostKey, const char* portKey, const char* f) {
		std::string h = jStr(section, hostKey);
		if (!h.empty() && section.contains(portKey) && !section[portKey].is_null()) {
			args.push_back(f);
			args.push_back(h + ":" + std::to_string(section[portKey].get<int>()));
		}
	};

	const json& machine = jObj(root, "machine");
	valFlag(machine, "machine", "--machine");
	valFlag(machine, "rom", "--rom");
	flag(jBool(machine, "turbosound"), "--turbosound");
	flag(jBool(machine, "timexHires"), "--timex-hires");
	flag(jBool(machine, "pcKeys"), "--pc-keys");

	const json& ui = jObj(root, "ui");
	flag(jBool(ui, "showIndicators"), "--show-indicators");
	flag(jBool(ui, "showFps"), "--show-fps");
	flag(jBool(ui, "autosaveSettings"), "--autosave-settings");

	const json& media = jObj(root, "media");
	valFlag(media, "tape", "--tape");
	valFlag(media, "loadTape", "--load-tape");
	valFlag(media, "loadSna", "--load-sna");
	valFlag(media, "loadZ80", "--load-z80");
	flag(jBool(media, "tapeFastload"), "--tape-fastload");
	valFlag(media, "dockCartridge", "--dock-cartridge");

	const json& periph = jObj(root, "peripherals");
	hostPort(jObj(periph, "zifi"), "host", "port", "--zifi");

	const json& mf1 = jObj(periph, "multiface1");
	flag(jBool(mf1, "enabled"), "--multiface1");
	valFlag(mf1, "rom", "--multiface1-rom");

	const json& divide = jObj(periph, "divide");
	flag(jBool(divide, "enabled"), "--divide");
	valFlag(divide, "rom", "--divide-rom");
	valFlag(divide, "disk", "--divide-disk");

	const json& dandanator = jObj(periph, "dandanator");
	flag(jBool(dandanator, "enabled"), "--dandanator");
	valFlag(dandanator, "rom", "--dandanator-rom");

	const json& multiply = jObj(periph, "multiply");
	flag(jBool(multiply, "enabled"), "--multiply");
	hostPort(multiply, "bridgeHost", "bridgePort", "--multiply-bridge");

	const json& sdi = jObj(periph, "sdi8255");
	flag(jBool(sdi, "enabled"), "--sdi8255");
	valFlag(sdi, "rom", "--sdi8255-rom");
	hostPort(sdi, "bridgeHost", "bridgePort", "--sdi8255-bridge");

	const json& fdd3000 = jObj(periph, "fdd3000");
	flag(jBool(fdd3000, "enabled"), "--fdd3000");
	valFlag(fdd3000, "rom", "--fdd3000-rom");
	valFlag(fdd3000, "stationRom", "--fdd3000-station-rom");
	valFlag(fdd3000, "diskA", "--fdd3000-disk-a");
	valFlag(fdd3000, "diskB", "--fdd3000-disk-b");
	valFlag(fdd3000, "diskC", "--fdd3000-disk-c");
	valFlag(fdd3000, "diskD", "--fdd3000-disk-d");
	hostPort(fdd3000, "bridgeHost", "bridgePort", "--fdd3000-bridge");
	if (fdd3000.contains("serial1Port") && !fdd3000["serial1Port"].is_null()) {
		args.push_back("--fdd3000-serial1-port");
		args.push_back(std::to_string(fdd3000["serial1Port"].get<int>()));
	}
	if (fdd3000.contains("serial2Port") && !fdd3000["serial2Port"].is_null()) {
		args.push_back("--fdd3000-serial2-port");
		args.push_back(std::to_string(fdd3000["serial2Port"].get<int>()));
	}
	if (fdd3000.contains("monitorPort") && !fdd3000["monitorPort"].is_null()) {
		args.push_back("--fdd3000-monitor-port");
		args.push_back(std::to_string(fdd3000["monitorPort"].get<int>()));
	}
	flag(jBool(fdd3000, "serialAutoXon"), "--serial-auto-xon");

	const json& fujinetzx = jObj(periph, "fujinetzx");
	flag(jBool(fujinetzx, "enabled"), "--fujinetzx");
	valFlag(fujinetzx, "rom", "--fujinetzx-rom");
	valFlag(fujinetzx, "config", "--fujinetzx-config");
	hostPort(fujinetzx, "bridgeHost", "bridgePort", "--fujinetzx-bridge");

	const json& dbg = jObj(root, "debugging");
	if (dbg.contains("debugPort") && !dbg["debugPort"].is_null()) {
		args.push_back("--debug-port");
		args.push_back(std::to_string(dbg["debugPort"].get<int>()));
	}
	if (dbg.contains("poke") && dbg["poke"].is_array())
		for (const auto& p : dbg["poke"]) { args.push_back("--poke"); args.push_back(p.get<std::string>()); }
	valFlag(dbg, "pc", "--pc");
	if (dbg.contains("out") && dbg["out"].is_array())
		for (const auto& o : dbg["out"]) { args.push_back("--out"); args.push_back(o.get<std::string>()); }
	valFlag(dbg, "tracePort", "--trace-port");

	const json& trace = jObj(dbg, "instrtrace");
	if (jBool(trace, "enabled")) {
		args.push_back("--debug-instrtrace");
		std::string lo = jStr(trace, "rangeLow"), hi = jStr(trace, "rangeHigh");
		if (!lo.empty() && !hi.empty()) args.push_back(lo + "-" + hi);
	}
	flag(jBool(dbg, "iectrace"), "--debug-iectrace");
	flag(jBool(dbg, "iotrace"), "--debug-iotrace");
	flag(jBool(dbg, "fdd3000LinkTrace"), "--debug-fdd3000-linktrace");
	flag(jBool(dbg, "fdd3000WdTrace"), "--debug-fdd3000-wdtrace");

	return args;
}

bool isLittleEndian()
{
	uint16_t val16 = 0x1;
	uint8_t* ptr8 = (uint8_t*)(&val16);
	return (*ptr8 == 1);
}

// Agent/debug-driven testing support: instead of synthesizing SDL input
// events (fragile — depends on X11 window focus, which isn't reliable in
// headless/VNC-less sessions) or recompiling with one-off test hooks,
// poke memory and set PC directly from the command line. Lets any new
// peripheral be exercised with a tiny hand-assembled loop, no keyboard/
// window-manager path required at all.
//
//   --poke ADDR=B1,B2,B3,...   (hex address, comma-separated hex bytes; repeatable)
//   --pc ADDR                  (hex address; applied after all --poke args)
//
// Example: test the Kempston port without a working keyboard matrix —
//   --poke 8000=DB,1F,18,FC --pc 8000
// (IN A,(0x1F) ; JR 0x8000 — an infinite loop re-reading the port)
// Every flag name main.cpp's various parsing loops recognize ANYWHERE
// (applyDebugArgs() + every loop inside main() below, including whatever
// --settings expands into via settingsToArgs() -- that function only
// ever emits names from this exact list, by construction). Used solely
// by validateArgs() below to catch a misspelled/unknown flag up front
// instead of it being silently ignored by every one of those loops in
// turn (none of them has an else-branch for "I don't recognize this" --
// each only cares about its own subset, by design, since several passes
// share the same argv). User, 2026-11-01: "walidacja parametrów
// wejściowych na CLI" -- this was the concrete gap behind that ask: a
// typo like "--fdd3000-rm" previously produced no error at all.
static const char* const kKnownFlags[] = {
	"--help", "-h",
	"--settings", "--config",
	"--machine", "--rom", "--turbosound", "--timex-hires", "--pc-keys",
	"--show-indicators", "--show-fps", "--autosave-settings", "--no-autosave-settings",
	"--tape", "--load-tape", "--load-sna", "--load-z80", "--tape-fastload", "--dock-cartridge",
	"--zifi",
	"--multiface1", "--multiface1-rom",
	"--divide", "--divide-rom", "--divide-disk",
	"--dandanator", "--dandanator-rom",
	"--multiply", "--multiply-bridge",
	"--sdi8255", "--sdi8255-rom", "--sdi8255-bridge",
	"--fdd3000", "--fdd3000-rom", "--fdd3000-station-rom",
	"--fdd3000-disk-a", "--fdd3000-disk-b", "--fdd3000-disk-c", "--fdd3000-disk-d",
	"--fdd3000-bridge", "--fdd3000-serial1-port", "--fdd3000-serial2-port", "--fdd3000-monitor-port",
	"--serial-auto-xon",
	"--fujinetzx", "--fujinetzx-rom", "--fujinetzx-config", "--fujinetzx-bridge",
	"--debug-port", "--poke", "--pc", "--out", "--trace-port",
	"--debug-instrtrace", "--debug-iectrace", "--debug-iotrace", "--debug-fdd3000-linktrace",
	"--debug-fdd3000-wdtrace",
};

static bool isKnownFlag(const char* s)
{
	for (const char* f : kKnownFlags)
		if (0 == strcmp(s, f)) return true;
	return false;
}

// Called once, on the FINAL argv (after any --settings expansion has
// already been spliced in -- see main(), this runs right after that
// merge) -- rejects anything that LOOKS like a flag (starts with '-')
// but isn't in kKnownFlags above. Deliberately does NOT try to track
// which flags consume a following value (that bookkeeping would have to
// exactly mirror every parsing loop's own i++ logic, a second place to
// keep in sync and get subtly wrong) -- a flag's VALUE token (e.g. a
// hex address, a HOST:PORT, a bare file path) essentially never starts
// with '-' in practice, so skipping that tracking entirely still catches
// the real failure mode (a misspelled/unknown FLAG) without false
// positives on legitimate values. argv[1] is exempt when it doesn't
// start with '-' -- the one positional-argument fallback (a bare
// snapshot/tape path, see the bottom of main()) -- every single
// argument after FORCES normal flag form.
static void validateArgs(int argc, char* argv[])
{
	int start = (argc > 1 && argv[1][0] != '-') ? 2 : 1;
	for (int i = start; i < argc; i++)
	{
		if (argv[i][0] == '-' && !isKnownFlag(argv[i]))
		{
			std::cerr << "FATAL: unrecognized option '" << argv[i] << "' -- see --help" << std::endl;
			exit(1);
		}
	}
}

// Returns the --debug-port value, or -1 if not given.
static int applyDebugArgs(int argc, char* argv[], MinZX& minZX)
{
	int pcAddr = -1;
	int debugPort = -1;
	for (int i = 1; i < argc; i++)
	{
		if (0 == strcmp(argv[i], "--poke") && i + 1 < argc)
		{
			char* eq = strchr(argv[++i], '=');
			if (!eq) { std::cerr << "--poke expects ADDR=B1,B2,..." << std::endl; continue; }
			*eq = '\0';
			uint16_t addr = (uint16_t)strtoul(argv[i], nullptr, 16);
			char* tok = strtok(eq + 1, ",");
			while (tok)
			{
				minZX.poke8(addr++, (uint8_t)strtoul(tok, nullptr, 16));
				tok = strtok(nullptr, ",");
			}
		}
		else if (0 == strcmp(argv[i], "--pc") && i + 1 < argc)
		{
			pcAddr = (int)strtoul(argv[++i], nullptr, 16);
		}
		else if (0 == strcmp(argv[i], "--trace-port") && i + 1 < argc)
		{
			g_tracePort = (int)strtoul(argv[++i], nullptr, 16);
		}
		else if (0 == strcmp(argv[i], "--debug-port") && i + 1 < argc)
		{
			debugPort = atoi(argv[++i]);
		}
		else if (0 == strcmp(argv[i], "--out") && i + 1 < argc)
		{
			// PORT=VALUE, hex -- drives a port write directly, without the
			// Z80 executing an OUT instruction. For test bootstrap (e.g.
			// paging in a DOCK bank before execution starts), same spirit
			// as --poke/--pc below.
			char* eq = strchr(argv[++i], '=');
			if (!eq) { std::cerr << "--out expects PORT=VALUE" << std::endl; continue; }
			*eq = '\0';
			uint16_t port = (uint16_t)strtoul(argv[i], nullptr, 16);
			uint8_t value = (uint8_t)strtoul(eq + 1, nullptr, 16);
			minZX.poke_out(port, value);
		}
		else if (0 == strcmp(argv[i], "--dock-cartridge") && i + 1 < argc)
		{
			if (!minZX.loadDockCartridge(argv[++i])) {
				std::cerr << "FATAL: --dock-cartridge: failed to load " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if (0 == strcmp(argv[i], "--zifi") && i + 1 < argc)
		{
			// HOST:PORT for the ZiFi peripheral's TCP connection — either a
			// real ESP-01/Wemos D1 bridged onto TCP via socat, or
			// tools/virtual_esp01's standalone daemon. JASE only ever
			// speaks one TCP byte-stream protocol; which of those is on
			// the other end is entirely outside this process.
			char* arg = argv[++i];
			char* colon = strrchr(arg, ':');
			if (!colon) { std::cerr << "--zifi expects HOST:PORT" << std::endl; continue; }
			*colon = '\0';
			minZX.getZiFi()->connectTo(arg, atoi(colon + 1));
		}
	}
	if (pcAddr >= 0)
		minZX.getCPU()->setRegPC((uint16_t)pcAddr);
	return debugPort;
}

// Dispatches by extension: .tzx gets the richer per-block TZX parser,
// everything else (notably .tap) goes through the plain-TAP loader.
static bool loadTapeFile(FileMgr& fileMgr, const char* path, MinZX* minZX)
{
	size_t len = strlen(path);
	bool isTzx = len > 4 && (0 == strcasecmp(path + len - 4, ".tzx"));
	return isTzx ? fileMgr.loadTZX(path, minZX) : fileMgr.loadTAP(path, minZX);
}

static void printUsage(const char* argv0)
{
	std::cout <<
		"Usage: " << argv0 << " [options]\n"
		"\n"
		"Config file:\n"
		"  --settings PATH        load a settings JSON file (see\n"
		"                         settings.json's own \"_description\" fields)\n"
		"                         and expand it into the exact same flags\n"
		"                         listed below -- an explicit flag on the\n"
		"                         real command line always overrides the\n"
		"                         matching settings.json value. This file\n"
		"                         also becomes the target of OPTIONS >\n"
		"                         AUTOSAVE SETTINGS and OSD's own RESET >\n"
		"                         SAVE CONFIG (see --autosave-settings\n"
		"                         below).\n"
		"  --config PATH          alias for --settings -- same loader, same\n"
		"                         save-back target; reads better for a\n"
		"                         persistent per-peripheral config, e.g.\n"
		"                         \"--config ~/fdd3000.json\".\n"
		"                         Neither flag given: falls back to\n"
		"                         $XDG_CONFIG_HOME/jase/settings.json (or\n"
		"                         ~/.config/jase/settings.json), creating\n"
		"                         that directory if needed -- NOT the\n"
		"                         repo-root settings.json template, which\n"
		"                         is only ever loaded by an explicit flag.\n"
		"\n"
		"Machine selection:\n"
		"  --machine NAME         48k (default), tc2048, or 128k\n"
		"  --rom PATH             override the ROM --machine picked (e.g. a\n"
		"                         standalone diagnostic ROM that replaces it\n"
		"                         outright)\n"
		"  --turbosound           two AY-3-8912 chips instead of one, selected\n"
		"                         via the NedoPC convention real clones use\n"
		"                         (write 0xFF/0xFE as the \"register\" to\n"
		"                         0xFFFD to pick chip A/B -- see TurboSound.h).\n"
		"                         Replaces the plain single-chip AY outright,\n"
		"                         not an addition to it.\n"
		"  --timex-hires          enables the Timex SCLD video mode register\n"
		"                         (port 0xFF, modes 0-2/6) on ANY --machine,\n"
		"                         not just tc2048 -- matches pico-spec's own\n"
		"                         Config::timex_video, a toggle independent\n"
		"                         of the machine model. DOCK paging (port\n"
		"                         0xF4) stays tc2048-only; hi-res itself\n"
		"                         only ever touches ordinary RAM banks 0/1.\n"
		"  --pc-keys              type Spectrum punctuation directly from\n"
		"                         the matching PC key, via SYMBOL SHIFT,\n"
		"                         instead of having to hold Symbol Shift\n"
		"                         yourself: , - . / ; = [ ] \\ ' unshifted;\n"
		"                         RIGHT SHIFT + key for * + : < > ? @ ^ _\n"
		"                         { | } ~ and $ (-> £). LEFT shift keeps\n"
		"                         its normal job (off by default --\n"
		"                         unmodified matrix matches real hardware).\n"
		"  --show-indicators      persistent disk-activity LED, bottom-right\n"
		"                         corner (small square, lit while FDD3000's\n"
		"                         own Fdd3000::isRecentlyActive() is true) --\n"
		"                         drawn every frame regardless of the OSD\n"
		"                         menu's own open/closed state. ON by\n"
		"                         default already; same toggle lives in\n"
		"                         OPTIONS > SHOW INDICATORS.\n"
		"  --show-fps             short \"NN FPS\" readout, top-right corner,\n"
		"                         same always-on-screen convention as\n"
		"                         --show-indicators. Off by default; same\n"
		"                         toggle lives in OPTIONS > SHOW FPS.\n"
		"  --autosave-settings    on a clean exit, write the CURRENT settings\n"
		"                         (CLI flags, --settings/--config, OSD\n"
		"                         toggles -- whatever this run ended up\n"
		"                         with, no separate tracking of source) back\n"
		"                         to the --settings/--config file (or\n"
		"                         \"settings.json\" if neither was passed) --\n"
		"                         same read-modify-write OPTIONS > RESET >\n"
		"                         SAVE CONFIG already does by hand, just\n"
		"                         automatic. Off by default, unlike fusex's\n"
		"                         own autosave_settings -- matches every\n"
		"                         other JASE opt-in flag's own convention.\n"
		"                         --no-autosave-settings turns it back off\n"
		"                         for one run even if a loaded settings file\n"
		"                         already set it on.\n"
		"\n"
		"Media:\n"
		"  --tape PATH            stage a .tap/.tzx; LOAD \"\" loads it normally\n"
		"  --load-tape PATH       stage a .tap/.tzx AND resume instantly via\n"
		"                         the bundled mid-LOAD snapshot (48K ROM only --\n"
		"                         doesn't work on tc2048/128k, use --tape there)\n"
		"  --load-sna PATH        load a .sna snapshot directly\n"
		"  --load-z80 PATH        load a .z80 snapshot directly (v1/v2/v3,\n"
		"                         compressed or not; 48K/128K only -- the\n"
		"                         snapshot's machine must match --machine,\n"
		"                         since that can't change after startup)\n"
		"  --tape-fastload        restore the old instant-delivery shortcut\n"
		"                         at PC==0x0556 on top of the real tape\n"
		"                         engine (default off -- the pure pulse\n"
		"                         engine alone has to get a tape through)\n"
		"  --dock-cartridge PATH  load a TS2068 .dck cartridge into the DOCK\n"
		"                         bank pool (tc2048 only; doesn't page it in --\n"
		"                         pair with --out F4=MASK and --pc)\n"
		"\n"
		"Peripherals:\n"
		"  --zifi HOST:PORT       connect to a real ESP-01/Wemos D1 bridged\n"
		"                         over TCP, or tools/virtual_esp01's daemon\n"
		"  --multiface1           enable the Multiface ONE stand-in (red\n"
		"                         button = Alt+F10 window hotkey / NMI\n"
		"                         debug command; ports 0x9F/0x1F page its\n"
		"                         8K ROM+RAM in/out over 0x0000-0x3FFF).\n"
		"                         Off by default -- with no card \"installed\"\n"
		"                         NMI still reaches the CPU, it just has\n"
		"                         nothing to page in. Without a real ROM\n"
		"                         (see below) this just proves the paging/\n"
		"                         NMI mechanism works -- no actual menu.\n"
		"  --multiface1-rom PATH  load a real, legally-dumped Multiface ONE\n"
		"                         ROM (exactly 8192 bytes) instead of the\n"
		"                         built-in placeholder; implies --multiface1.\n"
		"                         Copyrighted like the system ROMs -- bring\n"
		"                         your own dump, none is bundled.\n"
		"  --divide               enable the DivIDE stand-in (esxDOS over a\n"
		"                         minimal ATA/IDE register interface --\n"
		"                         ports 0xA3/A7/AB/AF/B3/B7/BB/BF/E3, 8K\n"
		"                         ROM + 4x8K banked RAM over 0x0000-0x3FFF,\n"
		"                         paged in by PC, not NMI). Needs both\n"
		"                         --divide-rom and --divide-disk to do\n"
		"                         anything -- off by default, no ROM/disk\n"
		"                         bundled.\n"
		"  --divide-rom PATH      esxDOS ROM for the IDE variant (exactly\n"
		"                         8192 bytes, e.g. ESXIDE.BIN from an\n"
		"                         esxdos release archive); implies --divide.\n"
		"  --divide-disk PATH     the \"hard disk\" backing store -- a raw\n"
		"                         sector image or a standard .hdf (RS-IDE\n"
		"                         signature), sniffed automatically.\n"
		"  --dandanator           enable the ZX Dandanator! Mini stand-in (a\n"
		"                         real, still-sold ROM/RAM cartridge, see\n"
		"                         docs/Dandanator/ -- NOT a Multiface clone):\n"
		"                         32x16K banks over 0x0000-0x3FFF, switched\n"
		"                         by a write-trap command channel (ROM-space\n"
		"                         writes to addr 0-3), button = F9 window\n"
		"                         hotkey (also resets the Z80, like real\n"
		"                         hardware). Without a real romset (see\n"
		"                         below) this uses a tiny built-in\n"
		"                         placeholder in bank 0 only -- no actual menu.\n"
		"  --dandanator-rom PATH  a real 512KB romset dump (produced by the\n"
		"                         Dandanator PC/Mac tool) instead of the\n"
		"                         built-in placeholder; implies --dandanator.\n"
		"                         Copyrighted game content -- bring your own,\n"
		"                         none is bundled.\n"
		"  --multiply             enable the Multiply stand-in (an Arduino+\n"
		"                         microSD addon for the Dandanator, see\n"
		"                         docs/Dandanator/ -- rides on --dandanator's\n"
		"                         own command 52, needs it to do anything).\n"
		"                         Does nothing on its own without a bridge\n"
		"                         connected (see --multiply-bridge) -- all the\n"
		"                         real CMD_ZX2SD_* logic (SD browsing, Z80/\n"
		"                         SNA/TAP) lives in that companion process,\n"
		"                         not in JASE itself.\n"
		"  --multiply-bridge HOST:PORT connect to tools/multiply_bridge/multiply_bridge.py\n"
		"                         (or an equivalent companion) for the real\n"
		"                         file-serving logic; implies --multiply.\n"
		"  --sdi8255              enable the SDI board's 8255 PPI + ROM/ROMCS\n"
		"                         decode layer (see docs/VC1541/VC1541.md) --\n"
		"                         just the hardware-decode layer so far, no\n"
		"                         IEC bus protocol yet.\n"
		"  --sdi8255-rom PATH     the real SDI103J ROM (exactly 4096 bytes);\n"
		"                         implies --sdi8255.\n"
		"  --sdi8255-bridge HOST:PORT connect to tools/sdi_bridge/sdi_bridge.py\n"
		"                         (or an equivalent companion) for OPEN/CLOSE.\n"
		"  --fdd3000               enable the Timex FDD 3000 disk station\n"
		"                         stand-in: interface ROMCS + link port +\n"
		"                         a real second Z80 + WD1772 driving real\n"
		"                         CPCEMU/Extended DSK disk images.\n"
		"  --fdd3000-rom PATH     the real INTERFACE ROM -- 8192 bytes\n"
		"                         preferred (the real full ROMCS window),\n"
		"                         32768 accepted (a full 27C256 EPROM dump,\n"
		"                         only its first 8K is used), or 4096 (older\n"
		"                         fdd3stavi.rom/fdd3timex.rom dumps, mirrored\n"
		"                         -- a known-approximate fallback). Implies\n"
		"                         --fdd3000.\n"
		"  --fdd3000-station-rom PATH  the real STATION's own internal boot\n"
		"                         ROM (exactly 2048 bytes) -- a SEPARATE real\n"
		"                         chip from the interface ROM above; without\n"
		"                         it the station CPU just idles. Implies\n"
		"                         --fdd3000.\n"
		"  --fdd3000-disk-a/b/c/d PATH  a real .dsk image for that station\n"
		"                         drive (CPCEMU/Extended DSK); implies\n"
		"                         --fdd3000.\n"
		"  --fdd3000-bridge HOST:LINKPORT[:DEBUGPORT]  run the station in a\n"
		"                         SEPARATE, real-time-paced process\n"
		"                         (fdd3000_station) instead of in-process --\n"
		"                         connects to its link-byte stream and command\n"
		"                         channel (RESET/CHANGEDISK/REGS/.../WDTRACE,\n"
		"                         DEBUGPORT defaults to LINKPORT+1). Implies\n"
		"                         --fdd3000; --fdd3000-station-rom is not\n"
		"                         meaningful here (the station loads its own\n"
		"                         boot ROM at its own process startup instead).\n"
		"  --fdd3000-serial1-port PORT  WD2123 CH1 (src/Wd2123.h) as a local\n"
		"                         TCP listener -- byte-level test\n"
		"                         passthrough, no framing. In-process mode\n"
		"                         only (no effect under --fdd3000-bridge).\n"
		"                         Implies --fdd3000.\n"
		"  --fdd3000-serial2-port PORT  same, for WD2123 CH2.\n"
		"  --fdd3000-monitor-port PORT  src/MonitorLink.h as a local TCP\n"
		"                         listener -- a native reimplementation of\n"
		"                         the real Monitor Emulator's host-link\n"
		"                         protocol, so a telnet client can act as\n"
		"                         CP/M's console with no ZX Spectrum Z80\n"
		"                         code or screen involved. Don't also run a\n"
		"                         real Monitor program on the host CPU at\n"
		"                         the same time -- both drive the same\n"
		"                         link-byte latch. In-process mode only.\n"
		"                         Implies --fdd3000.\n"
		"  --serial-auto-xon      make a client connecting to\n"
		"                         --fdd3000-serial1/2-port look like an\n"
		"                         always-ready RS232 device: once the\n"
		"                         station actually opens the channel for\n"
		"                         reading, inject a synthetic XON (0x11)\n"
		"                         automatically. Off by default -- plain\n"
		"                         telnet/nc has no XON/XOFF handling of its\n"
		"                         own (unlike PuTTY's serial mode), so a\n"
		"                         real client must send XON itself to\n"
		"                         unblock a transmit otherwise.\n"
		"  --fujinetzx            enable the FujiNet-ZX stand-in (the\n"
		"                         RP2354B bus-chip side only -- ROM/RAM\n"
		"                         paging over 0x0000-0x3FFF, its PAGE_A/\n"
		"                         PAGE_B/CONTROL ports; no Kempston, no ZX\n"
		"                         Printer -- see auto-memory\n"
		"                         project_jase_fujinet_zx.md). Phase 1 only:\n"
		"                         no mailbox/network bridge yet. Without a\n"
		"                         real ROM (see below) this uses a tiny\n"
		"                         built-in placeholder that exercises the\n"
		"                         paging/port logic alone.\n"
		"  --fujinetzx-rom PATH   a real FujiNet ROM dump (pages 0x00-0x1F,\n"
		"                         a multiple of 4096 bytes, up to 128K)\n"
		"                         instead of the built-in placeholder;\n"
		"                         implies --fujinetzx.\n"
		"  --fujinetzx-config PATH  the CONFIG image (pages 0x20-0x2F, a\n"
		"                         multiple of 4096 bytes, up to 64K) the\n"
		"                         real ROM's NMI menu runs for on-card\n"
		"                         settings -- a separate image from the ROM\n"
		"                         itself, baked into the real card's own\n"
		"                         flash (fujinet-firmware's pico/roms/\n"
		"                         config-zxspectrum.bin), not sent over the\n"
		"                         network; implies --fujinetzx.\n"
		"  --fujinetzx-bridge HOST:PORT  connect the mailbox's FujiBus/SLIP\n"
		"                         client to a listener there (Phase 3: a\n"
		"                         real `fujinet` RS232 build -- see\n"
		"                         auto-memory project_jase_fujinet_zx.md);\n"
		"                         implies --fujinetzx. Without this, every\n"
		"                         mailbox transaction fails with\n"
		"                         FN_ERR_NOLINK immediately.\n"
		"\n"
		"Debugging:\n"
		"  --debug-port PORT      listen for the line-based debug protocol:\n"
		"                           REGS, MEM addr len, POKE addr b1,b2,...,\n"
		"                           PORT addr, OUT addr val, STATE, STEP [n],\n"
		"                           CONT, STOP, RESET, HARDRESET, NMI,\n"
		"                           BREAK/UNBREAK addr,\n"
		"                           BREAKS, PRESSKEYS chord,chord,..., TYPE text,\n"
		"                           TYPEBASIC text (K/L/E-aware BASIC line entry,\n"
		"                           {KEYWORD} escapes SS/EXTENDED-mode words),\n"
		"                           SAVESNA path, LOADZ80 path, SAVEZ80 path,\n"
		"                           SCREENSHOT path\n"
		"                         plus one per peripheral (each device owns its\n"
		"                         own command, see Peripheral.h): KEMPSTON, AY,\n"
		"                         ZIFI, MULTIFACE1, DIVIDE, DANDANATOR, MULTIPLY\n"
		"                         (see debugserver.cpp for exact syntax)\n"
		"  --poke ADDR=B1,B2,...  write bytes to memory before execution starts\n"
		"                         (hex address, comma-separated hex bytes)\n"
		"  --pc ADDR              set the initial PC (hex; applied after all\n"
		"                         --poke args)\n"
		"  --out PORT=VALUE       write a port before execution starts (hex)\n"
		"  --trace-port PORT      log every IN from this port when it changes\n"
		"  --debug-instrtrace [LOW-HIGH]\n"
		"                         log every instruction (raw bytes + registers,\n"
		"                         not decoded -- see tools/instrtrace_decode.py)\n"
		"                         while PC is in [LOW,HIGH] hex, default SDI's ROM\n"
		"                         window ($3000-$3FFF); toggle live via \"INSTRTRACE\n"
		"                         ON\"/\"OFF\" over the debug protocol\n"
		"  --debug-iectrace       log every access to SDI's 8255 Port C (the IEC\n"
		"                         bus lines) with the resolved bus state (atn/clk/\n"
		"                         dat per side, role, rxPhase/txPhase) and the\n"
		"                         current PC; toggle live via \"IECTRACE ON\"/\"OFF\"\n"
		"  --debug-fdd3000-linktrace  log every host<->station link-byte\n"
		"                         exchange (port 0xEF on the host, I/O block 1\n"
		"                         on the station) with both CPUs' PC and the\n"
		"                         raw/binary byte value; toggle live via\n"
		"                         \"FDD3000 LINKTRACE ON\"/\"OFF\" (see\n"
		"                         tools/fdd3000_linktrace_decode.py to pretty-print)\n"
		"  --debug-fdd3000-wdtrace  log every WD1772 command issued (track/\n"
		"                         sector/side/density) and its eventual outcome\n"
		"                         (busy/drq/intrq/crcError/recordNotFound); toggle\n"
		"                         live via \"FDD3000 WDTRACE ON\"/\"OFF\"\n"
		"  (no flag) POC live/JIT disassembler -- a Z80-CORE-level feature\n"
		"                         (include/z80cpp/LiveDisasm.h/z80.h), not\n"
		"                         specific to any peripheral: OFF by default,\n"
		"                         toggle via \"LIVEDISASM ON\"/\"OFF\" over the\n"
		"                         debug port, operating on THIS process's own\n"
		"                         host CPU -- covers whatever ROM/peripheral\n"
		"                         window happens to be paged in while it runs,\n"
		"                         FDD3000's interface ROM included, with no\n"
		"                         FDD3000-specific wiring. \"LIVEDISASM DUMP\n"
		"                         <path>\" writes the current map to a file;\n"
		"                         \"LIVEDISASM CLEAR\" resets it. The STATION's\n"
		"                         own equivalent (its own, separate Z80) is\n"
		"                         \"FDD3000 LIVEDISASM ON\"/\"OFF\"/\"<path>\"/\n"
		"                         \"CLEAR\" (forwarded to the external process\n"
		"                         in bridge mode). \"FDD3000 DUMPBIN <path>\n"
		"                         <hexaddr> <len>\" is a raw-bytes binary dump\n"
		"                         of station RAM/ROM -- the only way to\n"
		"                         extract the program loaded from disk into\n"
		"                         station RAM as a real file.\n"
		"\n"
		"Window hotkeys:\n"
		"  F1                     toggle the on-screen menu -- Storage (load/\n"
		"                         save snapshot, load tape), Machine (info),\n"
		"                         Reset, Network (Gopher/TNFS), ZX Keyboard\n"
		"                         (Symbol Shift legend). Matches pico-spec-\n"
		"                         drewpo's own HK_MAIN_MENU. This is JASE's\n"
		"                         own OSD, not a card -- see Peripherals.\n"
		"  F5                     opens straight into STORAGE when closed;\n"
		"                         once open, it's context-specific inside a\n"
		"                         remote file browser (Save a copy locally),\n"
		"                         matching pico-spec's own F2 Reload/F5 Save/\n"
		"                         F8 Forget file-browser convention (also\n"
		"                         F2 Reload, F8 Forget-connection in the\n"
		"                         Network menus).\n"
		"  F8                     FDD3000 station reset (see --fdd3000 above\n"
		"                         -- NOT a Z80 reset; only while the menu is\n"
		"                         closed, it's \"forget remote\" inside the\n"
		"                         Network > Remote list when the menu is open)\n"
		"  F9                     Dandanator button (see --dandanator above;\n"
		"                         also resets the Z80, like real hardware)\n"
		"  F10                    HARD RESET (full power-cycle -- clears\n"
		"                         floating-bus port state and any\n"
		"                         peripheral RAM documented to survive a\n"
		"                         plain Z80 reset, e.g. FDD3000's interface\n"
		"                         RAM; see RESET in --debug-port above for a\n"
		"                         plain Z80 reset instead)\n"
		"  Alt+F10                NMI (see --multiface1 above)\n"
		"  F11                    toggle fullscreen (SDL_WINDOW_FULLSCREEN_\n"
		"                         DESKTOP -- borderless at desktop\n"
		"                         resolution, no video mode switch)\n"
		"  Esc                    quit (or back out of the on-screen menu,\n"
		"                         if it's open)\n"
		"  L                      toggle SDL_LockTexture() vs\n"
		"                         SDL_UpdateTexture() for the video blit\n"
		"                         (perf comparison, not user-facing)\n"
		"\n"
		"  --help, -h             show this message and exit\n";
}

int main(int argc, char *argv[])
{
	// Every TCP-bridge peripheral in this codebase (ZiFi, Multiply,
	// SDI_8255, Fdd3000, ...) makes raw send() calls with no per-call
	// SIGPIPE handling -- found live, 2026-11-11: if the REMOTE side of
	// any one of those connections closes first, the NEXT send() on that
	// now-dead socket raises SIGPIPE, whose default disposition kills the
	// entire process outright (confirmed via gdb backtrace: a routine
	// Fdd3000::out() -> send() on a station that had already dropped the
	// link). Ignoring SIGPIPE process-wide is the standard fix for
	// exactly this (same as e.g. Python's socket module does implicitly,
	// or most other PTY/socket-heavy daemons) -- send() then just returns
	// -1/EPIPE like any other socket error instead of raising a signal,
	// which every one of these bridge clients already needs to tolerate
	// anyway (the OTHER failure modes -- connection refused, peer never
	// started -- were already handled by checking return values).
	signal(SIGPIPE, SIG_IGN);

	for (int i = 1; i < argc; i++)
		if (0 == strcmp(argv[i], "--help") || 0 == strcmp(argv[i], "-h"))
		{
			printUsage(argv[0]);
			return 0;
		}

	// --settings PATH (alias: --config PATH, same thing under a name that
	// reads better for a persistent per-peripheral config, e.g.
	// "--config ~/fdd3000.json" -- see autosave-settings below for why
	// that distinction actually matters now): expand into equivalent
	// flags and splice them in right after argv[0], ahead of the real CLI
	// args -- every parsing loop below is a plain left-to-right scan that
	// keeps overwriting value flags and no-ops on repeated boolean flags,
	// so putting the real args LAST means they always win over
	// settings.json on any conflict. ownedArgs/argvStorage own the merged
	// argument strings for the rest of main()'s lifetime; argc/argv are
	// reassigned below, so every later argv[i] use in this function
	// automatically sees the merged list.
	std::vector<std::string> ownedArgs;
	std::vector<char*> argvStorage;
	// Whatever --settings/--config named, so the OSD menu's "RESET > SAVE
	// CONFIG" (see OsdMenu::setSettingsPath()) and the end-of-run autosave
	// (see --autosave-settings below) write back to the SAME file this
	// run was configured from -- falls back to defaultConfigPath()'s own
	// fixed, per-user XDG location if neither flag was passed, NOT the
	// repo-root settings.json template (see defaultConfigPath()'s own
	// comment for why).
	std::string settingsJsonPath = defaultConfigPath();
	for (int i = 1; i < argc; i++)
	{
		if ((0 == strcmp(argv[i], "--settings") || 0 == strcmp(argv[i], "--config")) && i + 1 < argc)
		{
			std::ifstream f(argv[i + 1]);
			if (!f) {
				std::cerr << "FATAL: " << argv[i] << ": failed to open " << argv[i + 1] << std::endl;
				return 1;
			}
			json settings;
			try {
				f >> settings;
			} catch (const json::parse_error& e) {
				std::cerr << "FATAL: " << argv[i] << ": " << argv[i + 1] << ": " << e.what() << std::endl;
				return 1;
			}
			ownedArgs = settingsToArgs(settings);
			settingsJsonPath = argv[i + 1];
			break; // only one --settings/--config; first match wins
		}
	}
	if (ownedArgs.empty())
	{
		// No EXPLICIT --settings/--config PATH -- silently try
		// defaultConfigPath()'s fixed per-user location (already resolved
		// into settingsJsonPath above) if it happens to exist, so
		// "configure once via the OSD menu, just relaunch later" actually
		// works without remembering to type --settings/--config by hand
		// every time (user, 2026-11-01: "ustawienia fdd3000 nie
		// zachowują się między uruchomieniami JASE"), regardless of which
		// directory JASE was launched from (2026-12-25: moved off the
		// repo-root settings.json / CWD for exactly that reason). Unlike
		// an EXPLICIT --settings/--config, a missing file here is simply
		// not there yet (every first run starts with no peripherals
		// enabled, same as always) and a malformed one is a warning, not
		// a FATAL exit -- this path is a convenience default, not a
		// user-requested, must-succeed load.
		std::ifstream f(settingsJsonPath);
		if (f)
		{
			json settings;
			try {
				f >> settings;
				ownedArgs = settingsToArgs(settings);
			} catch (const json::parse_error& e) {
				std::cerr << "WARNING: " << settingsJsonPath << " exists but failed to parse (" << e.what()
				          << ") -- starting with defaults instead" << std::endl;
			}
		}
	}
	if (!ownedArgs.empty())
	{
		ownedArgs.insert(ownedArgs.begin(), argv[0]);
		for (int i = 1; i < argc; i++)
		{
			if (0 == strcmp(argv[i], "--settings") || 0 == strcmp(argv[i], "--config")) { i++; continue; } // drop the flag and its path, already consumed
			ownedArgs.push_back(argv[i]);
		}
		argvStorage.reserve(ownedArgs.size() + 1);
		for (auto& a : ownedArgs) argvStorage.push_back(const_cast<char*>(a.c_str()));
		argvStorage.push_back(nullptr);
		argc = (int)ownedArgs.size();
		argv = argvStorage.data();
	}

	// On the FINAL argv -- after any --settings expansion -- so a typo
	// inside settings.json would be caught too, not just real CLI flags.
	validateArgs(argc, argv);

	if (isLittleEndian()) std::cout << "Running on little endian machine" << std::endl;
	else                  std::cout << "Running on big endian machine"    << std::endl;

	// SDL must be initialized before MinZX::init(), which opens the audio
	// device for the beeper (SDL_OpenAudioDevice needs SDL_INIT_AUDIO up
	// front — it silently fails if called before SDL_Init()).
	SDL_Init(SDL_INIT_EVERYTHING);

	MinZX minZX;
	// --machine must be applied before init() -- it picks the ROM that
	// loadROM() reads during init().
	for (int i = 1; i < argc; i++)
	{
		if (0 == strcmp(argv[i], "--machine") && i + 1 < argc)
		{
			const char* m = argv[++i];
			if (!minZX.setMachine(m))
				std::cerr << "--machine: unknown value '" << m << "' (expected 48k, tc2048, 128k)" << std::endl;
		}
		else if (0 == strcmp(argv[i], "--rom") && i + 1 < argc)
		{
			minZX.setRomOverride(argv[++i]);
		}
		else if (0 == strcmp(argv[i], "--turbosound"))
		{
			minZX.setTurboSound(true);
		}
		else if (0 == strcmp(argv[i], "--timex-hires"))
		{
			minZX.setTimexVideo(true);
		}
		else if (0 == strcmp(argv[i], "--pc-keys"))
		{
			minZX.setPcKeys(true);
		}
	}

	// Constructed AFTER the --machine/--turbosound loop above, not right
	// after `MinZX minZX;` -- OsdMenu's constructor seeds its own OPTIONS
	// shadow preferences (see OsdMenu.h) straight from minZX.getMachine()/
	// isTurboSound(), which only reflect what the command line actually
	// asked for once that loop has run.
	OsdMenu osdMenu(&minZX);
	osdMenu.setSettingsPath(settingsJsonPath);

	minZX.init();

	int debugPort = applyDebugArgs(argc, argv, minZX);
	DebugServer debugServer;
	if (debugPort >= 0 && !debugServer.init(debugPort))
		std::cerr << "DebugServer: failed to listen on port " << debugPort << std::endl;

	FileMgr fileMgr;

	// Explicit, named media flags — preferred over the positional-argument
	// fallback below (kept for convenience/backward compat with existing
	// test scripts). Space-separated like the rest of this program's flags
	// (--poke ADDR=..., not --poke=ADDR=...).
	//   --tape PATH       stage the tape (fast-load hook armed), wait for
	//                     LOAD "" to be typed/entered normally.
	//   --load-tape PATH  stage AND resume straight into the ROM's
	//                     LD-BYTES call via a bundled .sna snapshot
	//                     (assets/tape_load_point.sna) — pico-spec style:
	//                     no keyboard/BASIC path at all, instant. A
	//                     register-only version of this was tried first
	//                     and reset the machine (no valid stack beneath
	//                     the jump) — see project memory for why the full
	//                     snapshot (real stack + memory, not just
	//                     registers) is what actually makes this work.
	//   --load-sna PATH   snapshots have no "wait for a command" concept
	//                     (loadSNA already pokes state + sets PC directly),
	//                     so there's only one form.
	const char* tapePath = nullptr;
	const char* autoTapePath = nullptr;
	const char* snaPath = nullptr;
	const char* z80Path = nullptr;
	for (int i = 1; i < argc; i++)
	{
		if (0 == strcmp(argv[i], "--tape") && i + 1 < argc)
			tapePath = argv[++i];
		else if (0 == strcmp(argv[i], "--load-tape") && i + 1 < argc)
			autoTapePath = argv[++i];
		else if (0 == strcmp(argv[i], "--load-sna") && i + 1 < argc)
			snaPath = argv[++i];
		else if (0 == strcmp(argv[i], "--load-z80") && i + 1 < argc)
			z80Path = argv[++i];
		else if (0 == strcmp(argv[i], "--tape-fastload"))
			minZX.setTapeFastload(true);
		else if (0 == strcmp(argv[i], "--show-indicators"))
			osdMenu.setShowIndicators(true);
		else if (0 == strcmp(argv[i], "--show-fps"))
			osdMenu.setShowFps(true);
		else if (0 == strcmp(argv[i], "--autosave-settings"))
			osdMenu.setAutosaveSettings(true);
		else if (0 == strcmp(argv[i], "--no-autosave-settings"))
			osdMenu.setAutosaveSettings(false);
		else if (0 == strcmp(argv[i], "--multiface1"))
			minZX.getMultiface()->setEnabled(true);
		else if (0 == strcmp(argv[i], "--multiface1-rom") && i + 1 < argc) {
			// Implies --multiface1 -- supplying a real ROM dump only
			// makes sense if you also want the card active.
			minZX.getMultiface()->setEnabled(true);
			if (!minZX.getMultiface()->loadRom(argv[++i]))
				std::cerr << "--multiface1-rom: failed to load, falling back to the built-in placeholder" << std::endl;
		}
		else if (0 == strcmp(argv[i], "--divide"))
			minZX.getDivIde()->setEnabled(true);
		else if (0 == strcmp(argv[i], "--divide-rom") && i + 1 < argc) {
			minZX.getDivIde()->setEnabled(true);
			if (!minZX.getDivIde()->loadRom(argv[++i])) {
				std::cerr << "FATAL: --divide-rom: failed to load " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if (0 == strcmp(argv[i], "--divide-disk") && i + 1 < argc) {
			minZX.getDivIde()->setEnabled(true);
			if (!minZX.getDivIde()->insertDisk(argv[++i])) {
				std::cerr << "FATAL: --divide-disk: failed to load " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if (0 == strcmp(argv[i], "--dandanator"))
			minZX.getDandanator()->setEnabled(true);
		else if (0 == strcmp(argv[i], "--dandanator-rom") && i + 1 < argc) {
			// Implies --dandanator, same reasoning as --multiface1-rom.
			minZX.getDandanator()->setEnabled(true);
			if (!minZX.getDandanator()->loadRom(argv[++i]))
				std::cerr << "--dandanator-rom: failed to load, falling back to the built-in placeholder" << std::endl;
		}
		else if (0 == strcmp(argv[i], "--multiply"))
			minZX.getMultiply()->setEnabled(true);
		else if (0 == strcmp(argv[i], "--multiply-bridge") && i + 1 < argc) {
			// Implies --multiply, same reasoning as --divide-rom implying
			// --divide: supplying a bridge target only makes sense if you
			// also want the addon active.
			minZX.getMultiply()->setEnabled(true);
			char* arg = argv[++i];
			char* colon = strrchr(arg, ':');
			if (!colon) { std::cerr << "--multiply-bridge expects HOST:PORT" << std::endl; continue; }
			*colon = '\0';
			if (!minZX.getMultiply()->connectTo(arg, atoi(colon + 1)))
				std::cerr << "--multiply-bridge: failed to connect to " << arg << ":" << (colon + 1) << std::endl;
		}
		else if (0 == strcmp(argv[i], "--sdi8255"))
			minZX.getSDI8255()->setEnabled(true);
		else if (0 == strcmp(argv[i], "--sdi8255-rom") && i + 1 < argc) {
			minZX.getSDI8255()->setEnabled(true);
			if (!minZX.getSDI8255()->loadRom(argv[++i])) {
				std::cerr << "FATAL: --sdi8255-rom: failed to load " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if (0 == strcmp(argv[i], "--sdi8255-bridge") && i + 1 < argc) {
			char* arg = argv[++i];
			char* colon = strrchr(arg, ':');
			if (!colon) { std::cerr << "--sdi8255-bridge expects HOST:PORT" << std::endl; continue; }
			*colon = '\0';
			minZX.getSDI8255()->connectBridge(arg, atoi(colon + 1));
		}
		else if (0 == strcmp(argv[i], "--fdd3000"))
			minZX.getFdd3000()->setEnabled(true);
		else if (0 == strcmp(argv[i], "--fdd3000-rom") && i + 1 < argc) {
			// Implies --fdd3000, same reasoning as --sdi8255-rom implying
			// --sdi8255.
			minZX.getFdd3000()->setEnabled(true);
			if (!minZX.getFdd3000()->loadInterfaceRom(argv[++i])) {
				std::cerr << "FATAL: --fdd3000-rom: failed to load " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if (0 == strcmp(argv[i], "--fdd3000-station-rom") && i + 1 < argc) {
			minZX.getFdd3000()->setEnabled(true);
			if (!minZX.getFdd3000()->loadStationBootRom(argv[++i])) {
				std::cerr << "FATAL: --fdd3000-station-rom: failed to load " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if ((0 == strcmp(argv[i], "--fdd3000-disk-a") || 0 == strcmp(argv[i], "--fdd3000-disk-b") ||
		          0 == strcmp(argv[i], "--fdd3000-disk-c") || 0 == strcmp(argv[i], "--fdd3000-disk-d")) &&
		         i + 1 < argc) {
			int drive = argv[i][strlen(argv[i]) - 1] - 'a';
			minZX.getFdd3000()->setEnabled(true);
			if (!minZX.getFdd3000()->insertDisk(drive, argv[++i])) {
				std::cerr << "FATAL: " << argv[i - 1] << ": failed to load " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if (0 == strcmp(argv[i], "--fdd3000-bridge") && i + 1 < argc) {
			// HOST:LINKPORT[:DEBUGPORT] -- same shape as --sdi8255-bridge's
			// own HOST:PORT, with an optional second port since the station
			// process (fdd3000_station) exposes two separate TCP channels
			// (the real link-byte stream and the text command channel, see
			// Fdd3000.h's class comment), not just one.
			minZX.getFdd3000()->setEnabled(true);
			char* arg = argv[++i];
			char* firstColon = strchr(arg, ':');
			if (!firstColon) { std::cerr << "--fdd3000-bridge expects HOST:LINKPORT[:DEBUGPORT]" << std::endl; continue; }
			*firstColon = '\0';
			char* linkPortStr = firstColon + 1;
			char* secondColon = strchr(linkPortStr, ':');
			int bridgeDebugPort = 0;
			if (secondColon) {
				*secondColon = '\0';
				bridgeDebugPort = atoi(secondColon + 1);
			}
			if (!minZX.getFdd3000()->connectBridge(arg, atoi(linkPortStr), bridgeDebugPort)) {
				std::cerr << "--fdd3000-bridge: failed to connect to " << arg << std::endl;
			}
		}
		else if (0 == strcmp(argv[i], "--fdd3000-serial1-port") && i + 1 < argc) {
			minZX.getFdd3000()->setEnabled(true);
			if (!minZX.getFdd3000()->setSerialPort(0, atoi(argv[++i]))) {
				std::cerr << "FATAL: --fdd3000-serial1-port: failed to listen on " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if (0 == strcmp(argv[i], "--fdd3000-serial2-port") && i + 1 < argc) {
			minZX.getFdd3000()->setEnabled(true);
			if (!minZX.getFdd3000()->setSerialPort(1, atoi(argv[++i]))) {
				std::cerr << "FATAL: --fdd3000-serial2-port: failed to listen on " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if (0 == strcmp(argv[i], "--fdd3000-monitor-port") && i + 1 < argc) {
			minZX.getFdd3000()->setEnabled(true);
			if (!minZX.getFdd3000()->setMonitorPort(atoi(argv[++i]))) {
				std::cerr << "FATAL: --fdd3000-monitor-port: failed to listen on " << argv[i] << std::endl;
				exit(1);
			}
		}
		else if (0 == strcmp(argv[i], "--serial-auto-xon")) {
			minZX.getFdd3000()->setSerialAutoXon(true);
		}
		else if (0 == strcmp(argv[i], "--fujinetzx"))
			minZX.getFujiNetZx()->setEnabled(true);
		else if (0 == strcmp(argv[i], "--fujinetzx-rom") && i + 1 < argc) {
			// Implies --fujinetzx, same reasoning as --dandanator-rom.
			minZX.getFujiNetZx()->setEnabled(true);
			if (!minZX.getFujiNetZx()->loadRom(argv[++i]))
				std::cerr << "--fujinetzx-rom: failed to load, falling back to the built-in placeholder" << std::endl;
		}
		else if (0 == strcmp(argv[i], "--fujinetzx-config") && i + 1 < argc) {
			minZX.getFujiNetZx()->setEnabled(true);
			if (!minZX.getFujiNetZx()->loadConfig(argv[++i]))
				std::cerr << "--fujinetzx-config: failed to load" << std::endl;
		}
		else if (0 == strcmp(argv[i], "--fujinetzx-bridge") && i + 1 < argc) {
			// Implies --fujinetzx, same reasoning as --multiply-bridge.
			minZX.getFujiNetZx()->setEnabled(true);
			char* arg = argv[++i];
			char* colon = strrchr(arg, ':');
			if (!colon) { std::cerr << "--fujinetzx-bridge expects HOST:PORT" << std::endl; continue; }
			*colon = '\0';
			if (!minZX.getFujiNetZx()->connectTo(arg, atoi(colon + 1)))
				std::cerr << "--fujinetzx-bridge: failed to connect to " << arg << ":" << (colon + 1) << std::endl;
		}
		else if (0 == strcmp(argv[i], "--debug-instrtrace")) {
			minZX.setInstrTraceEnabled(true);
			// Optional "LOW-HIGH" hex range right after the flag (e.g.
			// "3000-3fff"); without it, defaults to SDI's own ROM window
			// (see MinZX.h). Only consume the next arg if it actually
			// looks like a range, so a bare --debug-instrtrace followed
			// by some other flag doesn't accidentally eat it.
			// A real range looks like "3000-3fff": starts with a hex
			// digit, not "--" (every other flag's own leading dashes
			// otherwise false-positive as a "range" argument here --
			// found live when --debug-iotrace right after this flag got
			// misparsed as a 0000-0000 range instead of being treated as
			// the next, separate flag).
			if (i + 1 < argc && isxdigit((unsigned char)argv[i + 1][0])) {
				char* dash = strchr(argv[i + 1], '-');
				if (dash) {
					uint16_t lo = (uint16_t)strtoul(argv[i + 1], nullptr, 16);
					uint16_t hi = (uint16_t)strtoul(dash + 1, nullptr, 16);
					minZX.setInstrTraceRange(lo, hi);
					++i;
				}
			}
		}
		else if (0 == strcmp(argv[i], "--debug-iectrace")) {
			minZX.getSDI8255()->setIectraceEnabled(true);
		}
		else if (0 == strcmp(argv[i], "--debug-iotrace")) {
			minZX.getSDI8255()->setIotraceEnabled(true);
		}
		else if (0 == strcmp(argv[i], "--debug-fdd3000-linktrace")) {
			minZX.getFdd3000()->setLinkTraceEnabled(true);
		}
		else if (0 == strcmp(argv[i], "--debug-fdd3000-wdtrace")) {
			minZX.getFdd3000()->setWdTraceEnabled(true);
		}
	}

	// FileMgr's load* functions already print exactly which path failed
	// (see filemgr.cpp's WARN calls) -- what was missing was main.cpp ever
	// checking the bool they return. Silently continuing past a failed
	// load left the machine running with whatever was already in memory
	// (usually nothing), indistinguishable from a real hang.
	if (autoTapePath)
	{
		if (!loadTapeFile(fileMgr, autoTapePath, &minZX)) {
			std::cerr << "FATAL: --load-tape: failed to load " << autoTapePath << std::endl;
			exit(1);
		}
		fileMgr.loadSNA(MinZX::resolveAssetPath("assets/tape_load_point.sna").c_str(), &minZX);
	}
	else
	{
		// --tape and --load-sna are independent and can combine (e.g. to
		// resume a captured "mid LD-BYTES call" snapshot with a tape
		// staged so the fast-load hook is armed when it lands on 0x0556)
		// — NOT an if/else chain like --load-tape's own exclusive path.
		if (tapePath && !loadTapeFile(fileMgr, tapePath, &minZX)) {
			std::cerr << "FATAL: --tape: failed to load " << tapePath << std::endl;
			exit(1);
		}
		if (snaPath && !fileMgr.loadSNA(snaPath, &minZX)) {
			std::cerr << "FATAL: --load-sna: failed to load " << snaPath << std::endl;
			exit(1);
		}
		if (z80Path && !fileMgr.loadZ80(z80Path, &minZX)) {
			std::cerr << "FATAL: --load-z80: failed to load " << z80Path << std::endl;
			exit(1);
		}
		if (!tapePath && !snaPath && !z80Path && argc > 1 && argv[1][0] != '-')
		{
			const char* path = argv[1];
			size_t len = strlen(path);
			bool isTape = len > 4 && (0 == strcasecmp(path + len - 4, ".tap") || 0 == strcasecmp(path + len - 4, ".tzx"));
			bool isZ80 = len > 4 && 0 == strcasecmp(path + len - 4, ".z80");
			bool ok = isTape ? loadTapeFile(fileMgr, path, &minZX)
			        : isZ80 ? fileMgr.loadZ80(path, &minZX)
			        : fileMgr.loadSNA(path, &minZX);
			if (!ok) {
				std::cerr << "FATAL: failed to load " << path << std::endl;
				exit(1);
			}
		}
	}

	unsigned vsyncFlag = 0;
//	unsigned vsyncFlag = SDL_RENDERER_PRESENTVSYNC;

	SDL_Window* window = SDL_CreateWindow
		(
		"JASE",
		SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
//		960, 720,
		1280, 960,
//		2560, 1920,
		SDL_WINDOW_SHOWN
		);

	SDL_Renderer* renderer = SDL_CreateRenderer
		(
		window,
		-1,
		SDL_RENDERER_ACCELERATED | vsyncFlag
		);

	SDL_RendererInfo info = {};
	if (0 == SDL_GetRendererInfo(renderer, &info))
	{
		std::cout << "Renderer name: " << info.name << std::endl;
		std::cout << "Texture formats: " << std::endl;
		// info.texture_formats is a fixed 16-entry array (SDL2's own
		// SDL_RendererInfo layout) -- num_texture_formats SHOULD never
		// exceed that, but under SDL_VIDEODRIVER=dummy (no real
		// acceleration, used for headless debug-protocol testing) it's
		// been observed garbage/huge, walking this loop straight past
		// the array into an intermittent segfault.
		Uint32 count = info.num_texture_formats;
		if (count > SDL_arraysize(info.texture_formats))
			count = SDL_arraysize(info.texture_formats);
		for (Uint32 i = 0; i < count; i++)
			std::cout << SDL_GetPixelFormatName(info.texture_formats[i]) << std::endl;
	}
	else
	{
		std::cerr << "SDL_GetRendererInfo failed: " << SDL_GetError() << std::endl;
	}

	const unsigned int texWidth = MinZX::SCREEN_W;
	const unsigned int texHeight = MinZX::SCREEN_H;
	SDL_Texture* texture = SDL_CreateTexture
		(
		renderer,
		SDL_PIXELFORMAT_ARGB8888,
		SDL_TEXTUREACCESS_STREAMING,
		texWidth, texHeight
		);

	std::vector< unsigned char > pixels(texWidth * texHeight * 4, 0);

	// PROTOTYPE: ImGui context on the SAME window/renderer JASE already
	// owns -- no separate window, same composited frame. See the
	// top-of-file comment for scope. Gated on `renderer` being non-null:
	// SDL_VIDEODRIVER=dummy (headless debug-port testing, used throughout
	// this project) makes SDL_CreateRenderer() fail and return NULL --
	// ImGui_ImplSDLRenderer2_Init() asserts on that, so skip ImGui
	// entirely rather than crash a mode this project actively relies on.
	bool imguiAvailable = (renderer != nullptr);
	if (imguiAvailable)
	{
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGui::GetIO().IniFilename = nullptr; // no imgui.ini -- this is a throwaway screen, not a real app
	ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
	ImGui_ImplSDLRenderer2_Init(renderer);

	// PROTOTYPE: ZX Spectrum retro skin -- flat 8-color palette (matching
	// OsdMenu.cpp's own kOsdBlack/kOsdWhiteBri/kOsdCyanBri constants, same
	// black-box/white-text/cyan-selection look as the rest of JASE's own
	// OSD) and zero rounding/anti-aliasing so it reads as "blocky 8-bit",
	// not "modern app with a dark theme".
	{
		ImGuiStyle& style = ImGui::GetStyle();
		style.WindowRounding = style.FrameRounding = style.ChildRounding =
			style.PopupRounding = style.ScrollbarRounding = style.GrabRounding = style.TabRounding = 0.0f;
		style.WindowBorderSize = style.FrameBorderSize = 1.0f;
		style.AntiAliasedLines = false;
		style.AntiAliasedFill = false;

		const ImVec4 zxBlack(0.0f, 0.0f, 0.0f, 1.0f);
		const ImVec4 zxWhite(1.0f, 1.0f, 1.0f, 1.0f);
		const ImVec4 zxCyan(0.0f, 1.0f, 1.0f, 1.0f);
		const ImVec4 zxCyanDim(0.0f, 0.4f, 0.4f, 1.0f);
		ImVec4* colors = style.Colors;
		colors[ImGuiCol_Text]           = zxWhite;
		colors[ImGuiCol_WindowBg]       = zxBlack;
		colors[ImGuiCol_ChildBg]        = zxBlack;
		colors[ImGuiCol_PopupBg]        = zxBlack;
		colors[ImGuiCol_Border]         = zxWhite;
		colors[ImGuiCol_FrameBg]        = zxBlack;
		colors[ImGuiCol_FrameBgHovered] = zxCyanDim;
		colors[ImGuiCol_FrameBgActive]  = zxCyan;
		colors[ImGuiCol_TitleBg]        = zxBlack;
		colors[ImGuiCol_TitleBgActive]  = zxBlack;
		colors[ImGuiCol_CheckMark]      = zxCyan;
		colors[ImGuiCol_Button]         = zxBlack;
		colors[ImGuiCol_ButtonHovered]  = zxCyanDim;
		colors[ImGuiCol_ButtonActive]   = zxCyan;
		colors[ImGuiCol_Header]         = zxCyan;
		colors[ImGuiCol_HeaderHovered]  = zxCyanDim;
		colors[ImGuiCol_HeaderActive]   = zxCyan;
		colors[ImGuiCol_Separator]      = zxWhite;
	}

	// PROTOTYPE: bake JASE's own bitmap font (src/OsdFont.h -- the EXACT
	// same glyph data OsdMenu.cpp's own drawText() already uses, same bit
	// convention: bit (width-1-col) is the leftmost pixel) into a custom
	// ImGui font atlas via AddCustomRectFontGlyph(), instead of ImGui's
	// built-in proggy-clean font. Custom rect glyphs are appended to
	// ImFont::Glyphs AFTER the built-in font's own glyphs during Build()
	// (see ImFontAtlasBuildFinish() in imgui_draw.cpp), and
	// BuildLookupTable() keeps the LAST glyph registered per codepoint --
	// so our glyphs correctly shadow the built-in ones for the exact
	// codepoints we supply (0x20-0x7E), with no visible trace of the
	// built-in font ever appearing.
	{
		ImGuiIO& io = ImGui::GetIO();
		ImFont* zxFont = io.Fonts->AddFontDefault();
		const int kZxFontScale = 3;
		struct PendingGlyph { int rectId; int glyphIndex; };
		std::vector<PendingGlyph> pending;
		for (int i = 0; i < kOsdFontCharCount; i++)
		{
			const OsdGlyph& g = kOsdFont[i];
			int w = g.width * kZxFontScale;
			int h = kOsdFontHeight * kZxFontScale;
			int rectId = io.Fonts->AddCustomRectFontGlyph(
				zxFont, (ImWchar)(kOsdFontFirstChar + i), w, h, (float)(w + kZxFontScale));
			pending.push_back({ rectId, i });
		}
		io.Fonts->Build();
		unsigned char* texPixels; int texW, texH;
		io.Fonts->GetTexDataAsRGBA32(&texPixels, &texW, &texH);
		for (const PendingGlyph& pg : pending)
		{
			const ImFontAtlasCustomRect* rect = io.Fonts->GetCustomRectByIndex(pg.rectId);
			const OsdGlyph& g = kOsdFont[pg.glyphIndex];
			for (int row = 0; row < kOsdFontHeight; row++)
			{
				uint8_t bits = g.rows[row];
				for (int col = 0; col < g.width; col++)
				{
					bool on = 0 != (bits & (1 << (g.width - 1 - col)));
					for (int sy = 0; sy < kZxFontScale; sy++)
						for (int sx = 0; sx < kZxFontScale; sx++)
						{
							int px = rect->X + col * kZxFontScale + sx;
							int py = rect->Y + row * kZxFontScale + sy;
							unsigned char* p = texPixels + ((size_t)py * texW + px) * 4;
							p[0] = p[1] = p[2] = 255; p[3] = on ? 255 : 0;
						}
				}
			}
		}
		zxFont->FontSize = (float)(kOsdFontHeight * kZxFontScale);
		io.FontDefault = zxFont;
	}
	} // if (imguiAvailable)

	bool showImguiPrototype = false;
	// A few OPTIONS-screen rows wired straight to real, live state
	// (Timex Hires/PC Keys/Tape Fastload/Autosave Settings -- same
	// getters/setters OsdMenu's own OPTIONS screen uses); the rest
	// (Preferred Machine/Turbosound/Show Indicators/Show FPS) are
	// prototype-local only, since OsdMenu keeps those private with no
	// public getter -- wiring them for real would mean adding getters to
	// OsdMenu.h just for this throwaway screen.
	int protoMachineIdx = (int)minZX.getMachine();
	bool protoTurboSound = minZX.isTurboSound();
	bool protoShowIndicators = true;
	bool protoShowFps = false;

	// PROTOTYPE: bigger/busier screen -- a TNFS remote browser (Tnfs.h,
	// the SAME client class OsdMenu's own NETWORK > REMOTE already uses),
	// to stress-test a scrollable, selectable, navigable list instead of
	// just static checkboxes. F3 toggles it, independent of F2's OPTIONS
	// screen. tnfs.markround.com:16 is a real public test server (plain
	// TNFS default port 16) -- see project memory for prior verification
	// against it.
	bool showImguiRemoteBrowser = false;
	Tnfs protoTnfs;
	char protoHost[128] = "tnfs.markround.com";
	int protoPort = 16;
	std::vector<Tnfs::Entry> protoEntries;
	std::string protoStatus;
	bool protoStatusOk = true;

	SDL_Event event;
	bool running = true;
	bool useLocktexture = false;
	// Unsaved-FDD3000-disk exit guard (2026-11-14, user-directed: "trzeba
	// pilnować przy wychodzeniu z JASE czy zapisać stworzony dysk") --
	// "Insert New" disks start life at a throwaway temp path (see
	// Fdd3000::isDiskTemporary()'s own comment); closing the window
	// while one is still there would silently lose it. First close
	// attempt with an unsaved disk blocks the quit, opens the OSD menu,
	// and shows a warning instead -- a second close attempt (the user
	// explicitly insisting) goes through.
	bool quitConfirmPending = false;
	double currentFps = 50.0; // osdMenu.renderHud()'s own display value -- updated every ~2s below, drawn every frame

	unsigned int frames = 0;
	Uint64 start = SDL_GetPerformanceCounter();

	while (running)
	{
		const Uint64 frameStart = SDL_GetPerformanceCounter();

		SDL_SetRenderDrawColor(renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
		SDL_RenderClear(renderer);

		while (SDL_PollEvent(&event))
		{
			if (imguiAvailable) ImGui_ImplSDL2_ProcessEvent(&event); // PROTOTYPE -- see top-of-file comment

			if (SDL_QUIT == event.type)
			{
				if (!quitConfirmPending && minZX.getFdd3000()->isEnabled() &&
				    minZX.getFdd3000()->hasAnyUnsavedDisk()) {
					quitConfirmPending = true;
					if (!osdMenu.isOpen()) osdMenu.toggle();
					osdMenu.showWarning("Unsaved FDD3000 disk! Close again to quit anyway.");
					break;
				}
				running = false;
				break;
			}

			// F1 is pico-spec's own HK_MAIN_MENU binding -- the one key
			// that always opens/closes the menu outright.
			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_F1 == event.key.keysym.scancode)
			{
				osdMenu.toggle();
				continue;
			}
			// F2: PROTOTYPE ImGui OPTIONS-screen replica, independent of
			// OsdMenu/F1 -- see top-of-file comment.
			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_F2 == event.key.keysym.scancode)
			{
				showImguiPrototype = !showImguiPrototype;
				continue;
			}
			// F3: PROTOTYPE ImGui TNFS remote browser -- see top-of-file
			// comment and showImguiRemoteBrowser's own declaration.
			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_F3 == event.key.keysym.scancode)
			{
				showImguiRemoteBrowser = !showImguiRemoteBrowser;
				continue;
			}
			// F5 jumps straight into STORAGE (skips TopMenu entirely) --
			// used to just reopen the menu identically to F1, which had
			// gone stale as a second binding for the exact same thing
			// (user, 2026-11-01). Still must NOT fire while the menu is
			// already open: once open, F5 is a DIFFERENT, context-specific
			// action key (pico-spec's own convention: F2 Reload/F5 Save/
			// F8 Forget inside a file browser), handled entirely inside
			// osdMenu.handleKey().
			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_F5 == event.key.keysym.scancode && !osdMenu.isOpen())
			{
				osdMenu.openStorage();
				continue;
			}

			// While the menu is open it owns all keyboard input -- Esc backs
			// out of it instead of quitting, arrows/Enter navigate, and none
			// of the hotkeys below (L/F11/Alt+F10) fire. The Spectrum's own
			// keyboard matrix keeps reading SDL_GetKeyboardState() live
			// regardless (see minzx.cpp), but that's harmless: main.cpp
			// skips calling minZX.update() for every frame the menu is open
			// (see below), so nothing ever acts on it.
			if (osdMenu.isOpen())
			{
				if (SDL_KEYDOWN == event.type)
					osdMenu.handleKey(event.key.keysym.scancode);
				else if (SDL_TEXTINPUT == event.type)
					osdMenu.handleTextInput(event.text.text);
				continue;
			}

			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_ESCAPE == event.key.keysym.scancode)
			{
				running = false;
				break;
			}
			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_L == event.key.keysym.scancode)
			{
				useLocktexture = !useLocktexture;
				std::cout << "Using " << (useLocktexture ? "SDL_LockTexture() + memcpy()" : "SDL_UpdateTexture()") << std::endl;
			}
			// F10 = HARD RESET, Alt+F10 = NMI. F11 is deliberately freed up
			// as a placeholder for a future fullscreen toggle (user,
			// 2026-12-25) -- F11-for-fullscreen is the near-universal
			// convention (browsers, VLC, most emulators), which beat out
			// staying aligned with pico-spec-drewpo's own binding
			// (Config.cpp: HK_HARD_RESET on plain F11, HK_NMI on Alt+F10,
			// plain F10 there is volume). Genuinely calls hardReset() (not
			// reset()) as of 2026-11-08 -- see MinZX::hardReset()'s own
			// comment for what that actually changes (floating-bus ports[]
			// + a peripheral-level onReset(true) hook, e.g. FDD3000's
			// interface RAM).
			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_F10 == event.key.keysym.scancode
				&& (event.key.keysym.mod & KMOD_ALT))
			{
				minZX.triggerNMI();
				std::cout << "NMI" << std::endl;
			}
			else if (SDL_KEYDOWN == event.type && SDL_SCANCODE_F10 == event.key.keysym.scancode)
			{
				minZX.hardReset();
				std::cout << "HARD RESET" << std::endl;
			}
			// F11 = fullscreen toggle. SDL_WINDOW_FULLSCREEN_DESKTOP (not
			// plain SDL_WINDOW_FULLSCREEN) -- borderless at the current
			// desktop resolution, no video mode switch, so it works the
			// same regardless of what the window manager does with
			// exclusive fullscreen. No extra viewport handling needed:
			// the video blit already stretches to fill the render target
			// (SDL_RenderCopy(renderer, texture, NULL, NULL) below), which
			// tracks the window's size automatically.
			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_F11 == event.key.keysym.scancode)
			{
				bool isFullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
				if (0 != SDL_SetWindowFullscreen(window, isFullscreen ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP))
					std::cerr << "SDL_SetWindowFullscreen failed: " << SDL_GetError() << std::endl;
			}
			// F9 = Dandanator button. Real hardware resets the Z80 the
			// instant the button is pressed (the ROM just changed out
			// from under the running program) -- same two-calls-together
			// split main.cpp already uses for F11/Alt+F10 above, since
			// Peripheral itself never calls back into MinZX directly.
			// Gated on isEnabled() -- pressButton() itself already no-ops
			// while disabled (see Dandanator.cpp), but minZX.reset() is a
			// FULL machine reset and must not fire just because someone
			// hit F9 with no cartridge "installed" at all.
			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_F9 == event.key.keysym.scancode
				&& minZX.getDandanator()->isEnabled())
			{
				minZX.getDandanator()->pressButton();
				minZX.reset();
				std::cout << "DANDANATOR BUTTON" << std::endl;
			}
			// F8 = FDD3000's OWN physical reset button -- deliberately NOT
			// minZX.reset() (unlike F9 above): see Fdd3000::stationReset()'s
			// own comment, the real workflow is "swap which disk image is
			// in drive A, THEN press this" to switch the station between
			// booting TOS and CP/M, leaving the host Z80 (and whatever
			// terminal/monitor program is running on it) untouched. Added
			// as a direct hotkey because the OSD menu path to it (F1 >
			// STORAGE > FDD3000 > down to the last row) is long enough to
			// be annoying for something meant to be pressed often.
			// Gated on isEnabled() -- same reasoning as F9/Dandanator above:
			// a peripheral-specific button shouldn't do anything at all
			// when that peripheral was never "installed" in the first
			// place (user, 2026-11-01).
			if (SDL_KEYDOWN == event.type && SDL_SCANCODE_F8 == event.key.keysym.scancode
				&& minZX.getFdd3000()->isEnabled())
			{
				minZX.getFdd3000()->stationReset();
				std::cout << "FDD3000 STATION RESET" << std::endl;
			}
		}

		// splat down some random pixels
		if (!osdMenu.isOpen())
		{
			for (unsigned int i = 0; i < 1000; i++)
			{
				const unsigned int x = rand() % texWidth;
				const unsigned int y = rand() % texHeight;

				const unsigned int offset = (texWidth * 4 * y) + x * 4;
				pixels[offset + 0] = rand() % 256;        // b
				pixels[offset + 1] = rand() % 256;        // g
				pixels[offset + 2] = rand() % 256;        // r
				pixels[offset + 3] = SDL_ALPHA_OPAQUE;    // a
			}
		}

		// Menu open == emulation paused: skip minZX.update() so the last
		// rendered Spectrum frame stays in `pixels` underneath the overlay,
		// same "frozen picture behind the menu" look fusex/pico-spec have.
		if (debugServer.isRunning() && !osdMenu.isOpen())
			minZX.update(&pixels[0]);
		debugServer.poll(minZX);

		osdMenu.render(&pixels[0], texWidth, texHeight);
		osdMenu.renderHud(&pixels[0], texWidth, texHeight, currentFps);

		if (useLocktexture)
		{
			unsigned char* lockedPixels = nullptr;
			int pitch = 0;
			SDL_LockTexture
				(
				texture,
				NULL,
				reinterpret_cast< void** >(&lockedPixels),
				&pitch
				);
			std::memcpy(lockedPixels, pixels.data(), pixels.size());
			SDL_UnlockTexture(texture);
		}
		else
		{
			SDL_UpdateTexture
				(
				texture,
				NULL,
				pixels.data(),
				texWidth * 4
				);
		}

		SDL_RenderCopy(renderer, texture, NULL, NULL);

		// PROTOTYPE: drawn on top of the emulator's own texture, same
		// composited frame -- see top-of-file comment.
		if (imguiAvailable && (showImguiPrototype || showImguiRemoteBrowser))
		{
			ImGui_ImplSDLRenderer2_NewFrame();
			ImGui_ImplSDL2_NewFrame();
			ImGui::NewFrame();

			if (showImguiPrototype)
			{
				ImGui::Begin("OPTIONS (ImGui prototype -- F2 to close)", &showImguiPrototype);
				static const char* kMachineNames[3] = { "48K", "TC2048", "128K" };
				ImGui::Combo("Preferred Machine (next boot)", &protoMachineIdx, kMachineNames, 3);
				ImGui::Checkbox("Turbosound (restart)", &protoTurboSound);
				bool timexHires = minZX.isTimexVideo();
				if (ImGui::Checkbox("Timex Hires", &timexHires)) minZX.setTimexVideo(timexHires);
				bool pcKeys = minZX.isPcKeys();
				if (ImGui::Checkbox("PC Keys", &pcKeys)) minZX.setPcKeys(pcKeys);
				bool tapeFastload = minZX.isTapeFastload();
				if (ImGui::Checkbox("Tape Fastload", &tapeFastload)) minZX.setTapeFastload(tapeFastload);
				if (ImGui::Checkbox("Show Indicators", &protoShowIndicators)) osdMenu.setShowIndicators(protoShowIndicators);
				if (ImGui::Checkbox("Show FPS", &protoShowFps)) osdMenu.setShowFps(protoShowFps);
				bool autosave = osdMenu.isAutosaveSettings();
				if (ImGui::Checkbox("Autosave Settings", &autosave)) osdMenu.setAutosaveSettings(autosave);
				ImGui::Separator();
				ImGui::TextDisabled("Preferred Machine/Turbosound/Show Indicators/Show\nFPS are prototype-local only (OsdMenu keeps those\nprivate) -- everything else above is live, real state.");
				ImGui::End();
			}

			if (showImguiRemoteBrowser)
			{
				ImGui::SetNextWindowSize(ImVec2(1100, 700), ImGuiCond_FirstUseEver);
				ImGui::Begin("NETWORK > REMOTE -- TNFS (ImGui prototype -- F3 to close)", &showImguiRemoteBrowser);

				ImGui::BeginDisabled(protoTnfs.isConnected());
				ImGui::SetNextItemWidth(400);
				ImGui::InputText("Host", protoHost, sizeof(protoHost));
				ImGui::SameLine();
				ImGui::SetNextItemWidth(220);
				ImGui::InputInt("Port", &protoPort);
				ImGui::SameLine();
				if (ImGui::Button("Connect"))
				{
					if (protoTnfs.connect(protoHost, (uint16_t)protoPort) && protoTnfs.list(protoEntries))
					{
						protoStatus = "Connected: " + std::string(protoHost);
						protoStatusOk = true;
					}
					else
					{
						protoStatus = "Connect/list FAILED: " + std::string(protoHost);
						protoStatusOk = false;
						protoTnfs.disconnect();
					}
				}
				ImGui::EndDisabled();

				if (protoTnfs.isConnected())
				{
					ImGui::SameLine();
					if (ImGui::Button("Disconnect"))
					{
						protoTnfs.disconnect();
						protoEntries.clear();
						protoStatus = "Disconnected";
						protoStatusOk = true;
					}
					ImGui::Text("Path: %s", protoTnfs.cwdPath().c_str());

					ImGui::BeginChild("tnfs_list", ImVec2(0, 560), true);
					bool atRoot = (protoTnfs.cwdPath() == "/");
					if (!atRoot && ImGui::Selectable("[..]"))
					{
						if (protoTnfs.cwd("..")) protoTnfs.list(protoEntries);
					}
					for (const auto& e : protoEntries)
					{
						std::string label = (e.isDir ? "[DIR] " : "      ") + e.name +
							(e.isDir ? "" : " (" + std::to_string(e.size) + " bytes)");
						if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick))
						{
							if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
							{
								if (e.isDir)
								{
									if (protoTnfs.cwd(e.name)) protoTnfs.list(protoEntries);
								}
								else
								{
									std::string dest = "/tmp/jase_imgui_proto_" + e.name;
									protoStatusOk = protoTnfs.getToFile(e.name, dest);
									protoStatus = protoStatusOk ? "Downloaded to " + dest : "Download FAILED: " + e.name;
								}
							}
						}
					}
					ImGui::EndChild();
				}

				if (!protoStatus.empty())
				{
					ImGui::TextColored(protoStatusOk ? ImVec4(0, 1, 1, 1) : ImVec4(1, 0.3f, 0.3f, 1), "%s", protoStatus.c_str());
				}
				ImGui::End();
			}

			ImGui::Render();
			ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
		}

		SDL_RenderPresent(renderer);

		// Pace the loop off the audio queue's real depth, not a fixed
		// wall-clock delay — a fixed SDL_Delay(17) drifts from the audio
		// device's exact 44100 Hz consumption rate (observed ~47-48 FPS in
		// practice, not 50), so the queue slowly starves and the beeper
		// crackles. Let ~3 frames build up, then block until it's down to
		// ~2 — audio becomes the clock, video rides along with it (same
		// principle pico-spec uses via its blocking I2S/PWM write).
		const Uint32 samplesPerFrame = (Uint32)MinZX::kAudioSamplesPerFrame;
		while (minZX.getQueuedAudioBytes() > samplesPerFrame * 3)
			SDL_Delay(1);
		// Menu open means minZX.update() isn't running, so the audio queue
		// drains and the loop above never blocks -- without this it busy-
		// spins the render loop as fast as the GPU allows for no reason.
		if (osdMenu.isOpen())
			SDL_Delay(10);

		// Wall-clock fallback for when the audio device never opened at
		// all (getQueuedAudioBytes() always returns 0 then, e.g. "ALSA:
		// Couldn't open audio device" in a sandboxed/headless-ish
		// environment) -- the queue-depth wait above has nothing to block
		// on in that case, so the loop free-runs as fast as the GPU
		// allows (observed ~16x real speed, 800+ FPS instead of ~50,
		// which also runs every frame-counted thing in the Spectrum ROM
		// itself that fast -- e.g. its own keyboard auto-repeat threshold
		// gets hit from a single real keypress). Harmless when audio IS
		// working: that path already lands close to the 20ms target, so
		// this just clamps the rare remainder instead of actively pacing.
		{
			static const Uint64 freqForPacing = SDL_GetPerformanceFrequency();
			const double frameSeconds =
				(SDL_GetPerformanceCounter() - frameStart) / static_cast<double>(freqForPacing);
			const double targetFrameSeconds = 1.0 / 50.0;
			if (frameSeconds < targetFrameSeconds)
				SDL_Delay((Uint32)((targetFrameSeconds - frameSeconds) * 1000.0));
		}

		frames++;
		const Uint64 end = SDL_GetPerformanceCounter();
		const static Uint64 freq = SDL_GetPerformanceFrequency();
		const double seconds = (end - start) / static_cast< double >(freq);
		if (seconds > 2.0)
		{
			currentFps = frames / seconds;
			std::cout
				<< frames << " frames in "
				<< std::setprecision(1) << std::fixed << seconds << " seconds = "
				<< std::setprecision(1) << std::fixed << currentFps << " FPS ("
				<< std::setprecision(3) << std::fixed << (seconds * 1000.0) / frames << " ms/frame)"
				<< std::endl;
			start = end;
			frames = 0;
		}
	}

	// --autosave-settings (off by default -- see OsdMenu::
	// setAutosaveSettings()'s own comment): the SAME read-modify-write
	// OsdMenu::saveConfig() the OSD's own "RESET > SAVE CONFIG" row calls
	// by hand, just invoked once more automatically here, on the way out
	// of a normal (non-crash) exit, so a hotkey/menu toggle made during
	// this run doesn't need a manual save to survive the next launch.
	if (osdMenu.isAutosaveSettings())
		osdMenu.saveConfig();

	// PROTOTYPE -- see top-of-file comment.
	if (imguiAvailable)
	{
		ImGui_ImplSDLRenderer2_Shutdown();
		ImGui_ImplSDL2_Shutdown();
		ImGui::DestroyContext();
	}

	SDL_DestroyRenderer(renderer);
	SDL_DestroyWindow(window);
	SDL_Quit();

	return 0;
}
