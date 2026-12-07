#pragma once
// F1 settings menu (Dear ImGui), modeled on the Blitz 2003 port's: sections on the
// left, options on the right, keyboard/mouse and controller navigation. While it is
// open the game is paused (its frame thread waits in VdSwap) and gets no input.
#include <windows.h>
#include <d3d11.h>
#include <cstdint>

namespace tz::host::overlay {

// Window thread. True when the message was the menu's (F1, or input while open).
bool handleMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

// Command processor thread (renderer).
void initialize(HWND window, ID3D11Device* device, ID3D11DeviceContext* context);
// Draws the menu and the FPS counter into the back buffer before Present.
// `fps` is the rate of new game frames.
void render(ID3D11RenderTargetView* target, float fps);

// Any thread.
bool isOpen();
// Testing (control file "menu <section>"): opens the menu on that page (-1 closes it).
void openSection(int section);
// Esc > Mods > Add mod (.zip): opens the file chooser (control file "mods pick").
void pickModZip();
bool pausesGame();  // experimental network sessions keep simulating under the menu
// True once after the menu paused the game (the next frame's time excludes the pause).
bool takePause();
// Counts the menu's openings; the game pauses from the frame after an opening (null_gpu.cpp).
uint32_t openings();
// The game resumes after a pause: the next frame's time excludes it (see takePause).
void notePauseEnded();
bool ownsInput();  // the game sees neutral controls (open, or buttons still held from closing)
// Game's controller read: opens the menu on Back + Start; true when the game must
// see neutral controls instead (the combo itself never reaches it).
// A lone Back or Start is held back briefly (ComboGate), so the combo's first button never
// reaches the game on its own: `buttons` may change.
bool filterGamePad(uint16_t& buttons);

// Hide HUD (issue #18): F9 or Esc > Display. While set, the renderer skips what the game draws
// after its 3D scene (health, items, captions). Not saved; Start or Back (the game's pause menu
// and mission map) show the HUD again so the game's own menus are never invisible.
bool hudHidden();
void setHudHidden(bool hidden);

// Window messages the menu posts to the window thread.
constexpr UINT kMessageMenu = WM_APP + 2;        // menu opened or closed
constexpr UINT kMessageFullscreen = WM_APP + 3;  // wParam: fullscreen on/off

}  // namespace tz::host::overlay
