# JASE Keyboard Shortcuts

Source of truth: [`src/main.cpp`](../src/main.cpp) (window-level hotkeys) and
[`src/OsdMenu.cpp`](../src/OsdMenu.cpp) (`renderImGui()`, in-menu navigation --
2026-12-25 full ImGui integration, replacing the old pixel-drawn
render()/handleKey() pair). Regenerate this list from those two files if the
key handling changes.

## Window hotkeys (menu closed)

| Key | Action | Notes |
|---|---|---|
| F1 | Toggle the on-screen menu | Matches pico-spec-drewpo's `HK_MAIN_MENU`. |
| F5 | Jump straight into Storage | Only fires while the menu is closed; skips TopMenu. |
| F8 | FDD3000 station reset | `Fdd3000::stationReset()`, **not** a Z80 reset. No-op if FDD3000 isn't enabled. |
| F9 | Dandanator button | Presses the cart button **and** resets the Z80 (real-hardware behavior). No-op if Dandanator isn't enabled. |
| F10 | Hard reset | Full power-cycle: clears floating-bus port state and peripheral RAM that a plain Z80 reset leaves alone (e.g. FDD3000 interface RAM). Moved here from F11 (2026-12-25) to free F11 up for fullscreen. |
| Alt+F10 | NMI (Multiface) | Unchanged. |
| F11 | Toggle fullscreen | `SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP)` / `0` — borderless at desktop resolution, no video mode switch. Chosen over staying aligned with pico-spec-drewpo's own F11=hard-reset binding, since F11-for-fullscreen is the near-universal convention (browsers, VLC, most emulators). The video blit already stretches to fill the render target, so no extra viewport handling was needed. |
| Esc | Quit immediately | Closing the window (SDL_QUIT) instead prompts "Unsaved FDD3000 disk! Close again to quit anyway." if a disk is dirty — Esc itself does **not** go through that confirmation. |
| L | Toggle `SDL_LockTexture()` vs `SDL_UpdateTexture()` | Perf-comparison debug toggle, not user-facing. |

These are skipped entirely while the OSD menu is open — the menu owns all keyboard input in that state (see below).

## OSD menu navigation (menu open — opened via F1 or F5)

ImGui's own keyboard nav (`ImGuiConfigFlags_NavEnableKeyboard`, set once in
`main.cpp`) drives Up/Down/Enter; mouse clicks on a row do the exact same
thing. Every row/checkbox/button also still has a real underlying action
method (`activateTop()`, `activateStorage()`, ...) — renderImGui() just
draws + dispatches, same as the old render()/handleKey() pair did.

| Key / action | Effect | Where it applies |
|---|---|---|
| Up / Down | Move nav focus between rows | Every list-based menu/submenu. |
| Enter / Numpad Enter / click | Activate the focused/clicked row | Same menus; also confirms the field in TextInput. |
| Esc | Back out one level | Goes to the logical parent mode (see `renderImGui()`'s Esc switch for the exact per-mode mapping); closes the menu entirely from TopMenu. |
| Backspace | Delete last character | TextInput only (ImGui's own `InputText` handles this). |
| F2 / "RELOAD" button | Reload remote file listing | RemoteBrowser only. |
| F5 / "SAVE COPY" button | Save a copy locally | RemoteBrowser only (context-specific here, unlike the window-level F5 above). |
| F8 / "FORGET" button (one per row) | Forget that saved remote | RemoteList only — both still work: F8 acts on whichever row has nav focus, or click that row's own button directly. |

## Not covered here

- The emulated ZX Spectrum keyboard matrix (physical keys mapped to Spectrum keys) reads `SDL_GetKeyboardState()` directly in `minzx.cpp` and is unrelated to these hotkeys — it keeps working even while window hotkeys are suppressed by the open menu.
- `--debug-port` text commands (`RESET`, `FDD3000 LINKTRACE ON`, `LIVEDISASM ...`, etc.) are not keyboard shortcuts; see `--help` output in `main.cpp` for those.
