#include "host/overlay.h"

#include "host/combo_gate.h"
#include "host/gamepad.h"
#include "host/input.h"
#include "host/color_presets.h"
#include "host/recomp_options.h"
#include "host/settings.h"
#include "host/aspect.h"
#include "host/launcher_link.h"
#include "host/menu_look.h"
#include "host/update_check.h"
#include "host/touch_pad.h"
#include "gpu/d3d11/texture_replace.h"
#include "kernel/kernel.h"
#include "kernel/network.h"
#include "net/config.h"
#include "net/identity.h"
#include "net/presence.h"
#include "net/steam.h"
#include "kernel/cheats.h"
#include "kernel/control.h"
#include "kernel/mod_manager.h"
#include "kernel/play_as.h"

#include <imgui.h>
#include <backends/imgui_impl_dx11.h>
#ifdef _WIN32
#include <backends/imgui_impl_win32.h>
#include <commdlg.h>
#include <shellapi.h>
#else
#include <SDL3/SDL.h>
#include <backends/imgui_impl_sdl3.h>
#include "platform/window_sdl.h"
#endif

#ifdef _WIN32
#include <SDL3/SDL.h>
#endif
#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
#endif

namespace tz::audio {
void setOutputVolume(float volume);
void applySpeakers();
uint32_t outputChannels();
}

extern const unsigned char kCoffeeMugPng[];  // assets/ko-fi/rainbow-mug.png, built in by CMakeLists.txt
extern const size_t kCoffeeMugPngSize;

namespace tz::host::overlay {
namespace {

// ImGui is driven from two threads: the window thread feeds it messages, the
// command processor thread builds and draws frames. This lock serializes them. It is
// recursive: ImGui's message handler re-enters the window procedure (ReleaseCapture on a
// mouse button release sends WM_CAPTURECHANGED), which locked it twice and threw.
std::recursive_mutex g_mutex;
std::atomic<bool> g_open{false};
std::atomic<uint32_t> g_openings{0};
std::atomic<bool> g_holdInput{false};  // after closing: pads stay away from the game until released
// Opened by Back+Start on the title's thread: the menu's own pad poll (command processor
// thread) may see that same press as new, so closing waits until the combo is released.
std::atomic<bool> g_comboLatched{false};
std::atomic<bool> g_paused{false};  // the menu paused the game since the last frame time
std::atomic<bool> g_initialized{false};
std::atomic<bool> g_hudHidden{false};
std::atomic<int64_t> g_hudNoteAt{0};  // GetTickCount64 of the last Hide HUD change (short note)
HWND g_window = nullptr;
ID3D11DeviceContext* g_context = nullptr;

// Key capture for rebinding: the control waiting for a key (-1 none).
std::atomic<int> g_capture{-1};
// Controller capture: the game control waiting for a controller button (-1 none). The
// button that chose "Change" must be released first; Esc or 8 seconds cancel.
std::atomic<int> g_padCapture{-1};
bool g_padCaptureArmed = false;
ULONGLONG g_padCaptureSince = 0;
std::atomic<bool> g_popupOpen{false};

enum Section {
    kDisplay, kGraphics, kRemastered, kWeather, kColor, kAudio, kGame, kMultiplayer, kControls, kMissions, kCheats, kMods, kExtras, kUpdate, kAbout,
    kSectionCount
};
const char* kSectionNames[kSectionCount] = {"Display",  "Graphics", "Remastered Graphics", "Sky & Weather", "Color",  "Audio", "Game",   "Multiplayer",
                                            "Controls", "Missions", "Cheats", "Mods",  "Extras", "Update", "About"};
int g_section = 0;
// Two panes: choosing a section moves the highlight into its options; B
// (Backspace) moves it back to the list. Only Esc or Back+Start close the menu.
enum class Focus { None, Sections, Content };
Focus g_focusTo = Focus::Sections;

// Recomp Hub's look for this game (host/menu_look.h): its palette, rounded corners, the disc's
// logo and menu lettering. kGold = the accent (values, highlights), kCrimson = problems.
ImVec4 rgb(uint32_t color, float alpha = 1.0f) {
    return ImVec4(((color >> 16) & 255) / 255.0f, ((color >> 8) & 255) / 255.0f, (color & 255) / 255.0f, alpha);
}
const ImVec4 kGold = rgb(menu_look::kAccent);
const ImVec4 kCrimson = rgb(menu_look::kDanger);
const ImVec4 kSteel = rgb(menu_look::kFocusSurface);
ImFont* g_fontBody = nullptr;
ImFont* g_fontTitle = nullptr;
ID3D11Device* g_device = nullptr;
ID3D11ShaderResourceView* g_logo = nullptr;  // the disc's logo, once read
float g_logoAspect = 0;
ID3D11ShaderResourceView* g_mug = nullptr;  // the coffee button's picture
bool g_lookApplied = false;
constexpr float kFontPx = 40.0f;  // rasterized large, scaled down to the window (stays sharp)

void setOpen(bool open) {
    if (g_open.exchange(open) == open) return;
    if (open && !net::enabled()) g_paused = true;
    if (open) ++g_openings;
    if (!open) net::presence::setFast(false);
    logf("[menu] %s", open ? "opened" : "closed");
    g_focusTo = Focus::Sections;
    g_capture = -1;
    g_padCapture = -1;
    g_holdInput = true;  // the game gets the pads back once everything is released
    if (g_initialized) {
        std::lock_guard lock(g_mutex);
        ImGui::GetIO().ClearInputKeys();
        ImGui::GetIO().ClearInputMouse();
    }
    if (g_window) PostMessageW(g_window, kMessageMenu, open, 0);
}

void applyStyle() {
    using namespace menu_look;
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowBorderSize = 0;
    s.ChildBorderSize = 1;
    s.PopupBorderSize = 1;
    s.FrameBorderSize = 1;
    s.WindowPadding = ImVec2(18, 16);
    s.FramePadding = ImVec2(12, 8);
    s.ItemSpacing = ImVec2(10, 10);
    s.ScrollbarSize = 10;
    s.GrabMinSize = 14;
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = rgb(kBg, 0.94f);
    c[ImGuiCol_ChildBg] = rgb(kSurface);
    c[ImGuiCol_PopupBg] = rgb(kSurface, 0.99f);
    c[ImGuiCol_ModalWindowDimBg] = rgb(kBg, 0.6f);
    c[ImGuiCol_Border] = rgb(kBorder);
    c[ImGuiCol_Text] = rgb(kText);
    c[ImGuiCol_TextDisabled] = rgb(kMuted);
    c[ImGuiCol_FrameBg] = rgb(kSurface2);
    c[ImGuiCol_FrameBgHovered] = rgb(kFocusSurface);
    c[ImGuiCol_FrameBgActive] = rgb(kFocusSurface);
    c[ImGuiCol_CheckMark] = rgb(kAccent);
    c[ImGuiCol_SliderGrab] = rgb(kAccent);
    c[ImGuiCol_SliderGrabActive] = rgb(kAccentFocus);
    c[ImGuiCol_Button] = rgb(kSurface2);
    c[ImGuiCol_ButtonHovered] = rgb(kFocusSurface);
    c[ImGuiCol_ButtonActive] = rgb(kFocusSurface);
    c[ImGuiCol_Header] = rgb(kSurface2);
    c[ImGuiCol_HeaderHovered] = rgb(kFocusSurface);
    c[ImGuiCol_HeaderActive] = rgb(kFocusSurface);
    c[ImGuiCol_Separator] = rgb(kBorder);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = rgb(kFocusSurface);
    c[ImGuiCol_ScrollbarGrabHovered] = rgb(kMuted);
    c[ImGuiCol_ScrollbarGrabActive] = rgb(kMuted);
    c[ImGuiCol_NavCursor] = rgb(0xFFFFFF);  // the launcher's white focus ring
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.03f);
    c[ImGuiCol_TableHeaderBg] = rgb(kSurface2);
    c[ImGuiCol_TableBorderLight] = rgb(kBorder);
    c[ImGuiCol_TableBorderStrong] = rgb(kBorder);
}

// The launcher's rounded corners, which grow with the window (`u` is the launcher's unit).
void applyRounding(float u) {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = s.ChildRounding = 24 * u;
    s.FrameRounding = 16 * u;
    s.PopupRounding = 14 * u;
    s.GrabRounding = 10 * u;
    s.ScrollbarRounding = 5 * u;
}

// The system UI font (nothing to ship), else ImGui's built-in one.
void loadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    auto load = [&](std::initializer_list<const char*> paths, float px) -> ImFont* {
        for (const char* path : paths)
            if (std::filesystem::exists(path))
                if (ImFont* font = io.Fonts->AddFontFromFileTTF(path, px)) return font;
        return nullptr;
    };
#ifdef _WIN32
    g_fontBody = load({"C:/Windows/Fonts/segoeui.ttf"}, kFontPx);
#else
    g_fontBody = load({"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                       "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                       "/usr/share/fonts/dejavu/DejaVuSans.ttf"},
                      kFontPx);
#endif
    if (!g_fontBody) {
        ImFontConfig config;
        config.SizePixels = 13;
        g_fontBody = io.Fonts->AddFontDefault(&config);
    }
#ifdef _WIN32
    g_fontTitle = load({"C:/Windows/Fonts/seguibl.ttf", "C:/Windows/Fonts/segoeuib.ttf"}, kFontPx * 1.4f);
#else
    g_fontTitle = load({"/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf",
                        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
                        "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf"},
                       kFontPx * 1.4f);
#endif
    if (!g_fontTitle) g_fontTitle = g_fontBody;
    io.FontDefault = g_fontBody;
}

ID3D11ShaderResourceView* makeTexture(const void* rgba, int width, int height, int pitch) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(width);
    desc.Height = UINT(height);
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{rgba, UINT(pitch), 0};
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* view = nullptr;
    if (SUCCEEDED(g_device->CreateTexture2D(&desc, &data, &texture))) {
        g_device->CreateShaderResourceView(texture, nullptr, &view);
        texture->Release();
    }
    return view;
}

// ---- Discord and Buy me a coffee ------------------------------------------------------
// The launcher's two buttons: a speech bubble (drawn here, not Discord's logo) and Ko-fi's mug
// (assets/ko-fi/README.md). Both show the address with its QR code before anything opens.
constexpr int kMugFrames = 29, kMugColumns = 6, kMugFrame = 72, kMugFrameMs = 40;
constexpr int kQrSide = 29;
struct Link {
    const char* label;       // the button and the title of its step
    const char* shortLabel;  // where the label does not fit
    const char* url;
    const char* note;
    // The address as a QR code: one row per value, the leftmost module in the highest of kQrSide bits.
    uint32_t qr[kQrSide];
};
constexpr Link kCoffee = {"Buy me a coffee", "Coffee", "https://ko-fi.com/8bitninja64", "Voluntary: the game is complete\nwithout it.", {
    0x1FD0E47F, 0x1051EB41, 0x1753C75D, 0x1744685D, 0x1754A65D, 0x1047CD41,
    0x1FD5557F, 0x00014300, 0x13F5F897, 0x180E4E36, 0x065641E4, 0x1BB46ED9,
    0x07D3C3E1, 0x002C0C7F, 0x12E36E35, 0x06B2D525, 0x0F632228, 0x1A810E36,
    0x1AF0DEC9, 0x180AB0EC, 0x1DC78DFE, 0x001C9118, 0x1FD0B358, 0x10539D13,
    0x1751B7F8, 0x175F5182, 0x174D11B7, 0x1047A4AD, 0x1FDE4F60}};
constexpr Link kDiscord = {"Join 8bitninja64 on Discord", "Discord", "https://discord.gg/sQuA4pDQE3", "The developer's Discord server.", {
    0x1FDAEE7F, 0x10492141, 0x175B8A5D, 0x174C395D, 0x1749385D, 0x1053D541,
    0x1FD5557F, 0x00008000, 0x1462B225, 0x0A2A1563, 0x01D2DE0D, 0x112B72C8,
    0x0367CA61, 0x062BC3E3, 0x10CE2AC1, 0x0D0E8340, 0x114FB941, 0x06071667,
    0x1B5ADE59, 0x04137710, 0x195ECBFA, 0x0014C11D, 0x1FDB2951, 0x104D8712,
    0x174AB7F8, 0x1747171E, 0x175F1593, 0x104575C8, 0x1FD19D99}};

void loadMug() {
    static bool tried = false;
    if (tried || !g_device) return;
    tried = true;
    SDL_Surface* surface = SDL_LoadPNG_IO(SDL_IOFromConstMem(kCoffeeMugPng, kCoffeeMugPngSize), true);
    SDL_Surface* rgba = surface ? SDL_ConvertSurface(surface, SDL_PIXELFORMAT_ABGR8888) : nullptr;  // bytes R, G, B, A
    if (rgba) g_mug = makeTexture(rgba->pixels, rgba->w, rgba->h, rgba->pitch);
    SDL_DestroySurface(rgba);
    SDL_DestroySurface(surface);
}

void openPage(const char* url) {
#ifdef _WIN32
    ShellExecuteA(nullptr, "open", url, nullptr, nullptr, SW_SHOWNORMAL);
#else
    if (!SDL_OpenURL(url)) logf("[menu] cannot open %s: %s", url, SDL_GetError());
#endif
}

void drawMug(ImVec2 at, float side) {
    loadMug();
    if (!g_mug) return;
    const int frame = int(SDL_GetTicks() / kMugFrameMs % kMugFrames);
    const float w = float(kMugColumns * kMugFrame), h = float((kMugFrames + kMugColumns - 1) / kMugColumns * kMugFrame);
    const float x = float(frame % kMugColumns * kMugFrame), y = float(frame / kMugColumns * kMugFrame);
    ImGui::GetWindowDrawList()->AddImage(ImTextureID(g_mug), at, ImVec2(at.x + side, at.y + side), ImVec2((x + 0.5f) / w, (y + 0.5f) / h),
                                         ImVec2((x + kMugFrame - 0.5f) / w, (y + kMugFrame - 0.5f) / h));
}

void drawBubble(ImVec2 at, float side) {
    const float k = side / 32;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 fill = ImGui::GetColorU32(rgb(0x5865F2));
    draw->AddRectFilled(ImVec2(at.x + 3 * k, at.y + 4 * k), ImVec2(at.x + 29 * k, at.y + 23 * k), fill, 6 * k);
    draw->AddTriangleFilled(ImVec2(at.x + 9 * k, at.y + 22 * k), ImVec2(at.x + 9 * k, at.y + 28.5f * k), ImVec2(at.x + 17 * k, at.y + 22 * k), fill);
    for (int i = 0; i < 3; ++i) draw->AddCircleFilled(ImVec2(at.x + (10 + 6 * i) * k, at.y + 13.5f * k), 1.7f * k, IM_COL32_WHITE);
}

float linkWidth(const char* label, float u) { return (50 + 14) * u + ImGui::CalcTextSize(label).x; }

// A button with its left edge at `x`, centered on `middle`, and the step behind it.
void drawLink(const Link& link, const char* label, void (*picture)(ImVec2, float), float x, float middle, float u) {
    const float height = 44 * u, side = 32 * u;
    ImGui::PushID(link.url);
    ImGui::SetCursorScreenPos(ImVec2(x, middle - height * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(50 * u, 0));
    const std::string title = std::string(link.label) + "###" + link.url;
    if (ImGui::Button(label, ImVec2(linkWidth(label, u), height))) ImGui::OpenPopup(title.c_str());
    ImGui::PopStyleVar(2);
    picture(ImVec2(x + 10 * u, middle - side * 0.5f), side);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_TitleBgActive, rgb(menu_look::kSurface2));
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::TextUnformatted("This opens the following address in your web browser:");
        ImGui::TextColored(kGold, "%s", link.url);
        ImGui::Spacing();
        // Black on white with the standard's border of four modules, on whole pixels: phone cameras read that best.
        const float module = (std::max)(2.0f, std::floor(150 * u / (kQrSide + 8)));
        const float code = module * (kQrSide + 8);
        const ImVec2 corner(std::floor(ImGui::GetCursorScreenPos().x), std::floor(ImGui::GetCursorScreenPos().y));
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(corner, ImVec2(corner.x + code, corner.y + code), IM_COL32_WHITE);
        for (int row = 0; row < kQrSide; ++row)
            for (int column = 0; column < kQrSide; ++column)
                if (link.qr[row] >> (kQrSide - 1 - column) & 1) {
                    const ImVec2 p(corner.x + module * (column + 4), corner.y + module * (row + 4));
                    draw->AddRectFilled(p, ImVec2(p.x + module, p.y + module), IM_COL32_BLACK);
                }
        ImGui::Dummy(ImVec2(code, code));
        ImGui::SameLine(0, 16 * u);
        ImGui::BeginGroup();
        ImGui::TextDisabled("Or scan this code with your phone\nto open the page there.");
        ImGui::Spacing();
        ImGui::TextDisabled("%s", link.note);
        ImGui::EndGroup();
        ImGui::Spacing();
        if (ImGui::Button("Open in your browser")) {
            openPage(link.url);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        const bool back = ImGui::Button("Back", ImVec2(140 * u, 0));
        ImGui::SetItemDefaultFocus();  // opening the page takes a deliberate move, as in the launcher
        if (back || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopID();
}

// Once the disc's lettering and logo are read (host/menu_look.h): the menu font becomes the
// game's, with the system font filling in the characters the game's alphabet lacks.
void applyLook() {
    const menu_look::Art* art = menu_look::art();
    if (g_lookApplied || !art) return;
    g_lookApplied = true;
    if (!art->font.empty()) {
        ImGuiIO& io = ImGui::GetIO();
        io.Fonts->Clear();
        auto add = [&](float px, std::initializer_list<const char*> fallbacks) {
            ImFontConfig config;
            config.FontDataOwnedByAtlas = false;
            ImFont* font = io.Fonts->AddFontFromMemoryTTF(const_cast<uint8_t*>(art->font.data()), int(art->font.size()), px,
                                                          &config);
            ImFontConfig merge;
            merge.MergeMode = true;
            for (const char* path : fallbacks)
                if (std::filesystem::exists(path) && io.Fonts->AddFontFromFileTTF(path, px, &merge)) break;
            return font;
        };
#ifdef _WIN32
        g_fontBody = add(kFontPx, {"C:/Windows/Fonts/segoeui.ttf"});
        g_fontTitle = add(kFontPx * 1.4f, {"C:/Windows/Fonts/segoeuib.ttf", "C:/Windows/Fonts/segoeui.ttf"});
#else
        g_fontBody = add(kFontPx, {"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                                   "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf"});
        g_fontTitle = add(kFontPx * 1.4f, {"/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
                                           "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                                           "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"});
#endif
        if (!g_fontBody || !g_fontTitle) {  // the file did not load: the system font again
            io.Fonts->Clear();
            loadFonts();
        }
        io.FontDefault = g_fontBody;
        ImGui_ImplDX11_InvalidateDeviceObjects();  // the font texture is made again at the next frame
    }
    if (!art->logo.empty() && g_device) {
        g_logo = makeTexture(art->logo.data(), art->logoWidth, art->logoHeight, art->logoWidth * 4);
        if (g_logo) g_logoAspect = float(art->logoWidth) / float(art->logoHeight);
    }
}

// ---- Controllers --------------------------------------------------------------------
// Pads drive the menu as ImGui keyboard navigation; Back + Start toggles it.
constexpr uint16_t kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kStart = 0x0010, kBack = 0x0020,
                   kShoulderL = 0x0100, kShoulderR = 0x0200, kA = 0x1000, kB = 0x2000;
uint16_t g_padHeld = 0, g_padPressed = 0;

// Assigns a controller button to a game control; the control that had it takes the old one.
void assignPadButton(int control, int input) {
    int count = 0;
    const char* const* names = controllerControls(count);
    if (control < 0 || control >= count || input < 0 || input >= count) return;
    auto& pad = editableSettings().pad;
    auto current = [&](int c) {
        const auto it = pad.find(names[c]);
        return it != pad.end() ? it->second : std::string(names[c]);
    };
    const std::string previous = current(control);
    for (int other = 0; other < count; ++other)
        if (other != control && current(other) == names[input]) pad[names[other]] = previous;
    pad[names[control]] = names[input];
    reloadControllerMapping();
    saveSettings();
}

// While capturing, the first controller button pressed after all were released.
void pollPadCapture(uint32_t pressedInputs) {
    const int control = g_padCapture;
    if (control < 0) return;
    if (GetTickCount64() - g_padCaptureSince > 8000) {
        g_padCapture = -1;
        return;
    }
    if (!g_padCaptureArmed) {
        g_padCaptureArmed = pressedInputs == 0;
        return;
    }
    for (int input = 0; input < 32; ++input)
        if (pressedInputs & (1u << input)) {
            assignPadButton(control, input);
            g_padCapture = -1;
            return;
        }
}

void pollPads() {
    uint16_t held = 0;
    // Automated runs drive controller 1 from the control file.
    if (control::active()) {
        const auto pad = control::pad();
        held = pad.buttons;
        if (pad.thumbs[1] > 16000) held |= kUp;
        if (pad.thumbs[1] < -16000) held |= kDown;
        if (pad.thumbs[0] < -16000) held |= kLeft;
        if (pad.thumbs[0] > 16000) held |= kRight;
    }
    // The menu reads the physical buttons: a remapping cannot lock it out.
    uint32_t inputs = 0;
    if (control::active()) {
        const auto pad = control::pad();
        VirtualPad scripted;
        scripted.buttons = pad.buttons;
        scripted.leftTrigger = pad.leftTrigger;
        scripted.rightTrigger = pad.rightTrigger;
        inputs |= controllerInputs(scripted);
    }
    for (uint32_t user = 0; user < 4; ++user) {
        VirtualPad pad;
        if (!gamepadRawState(user, pad)) continue;
        inputs |= controllerInputs(pad);
        uint16_t buttons = pad.buttons;
        // The left stick navigates like the D-pad.
        if (pad.thumbs[1] > 16000) buttons |= kUp;
        if (pad.thumbs[1] < -16000) buttons |= kDown;
        if (pad.thumbs[0] < -16000) buttons |= kLeft;
        if (pad.thumbs[0] > 16000) buttons |= kRight;
        held |= buttons;
    }
    // A button being assigned does not navigate, nor does it after the assignment until
    // every button is released (else the press also counted as B = back).
    static bool waitRelease = false;
    if (g_padCapture >= 0) {
        pollPadCapture(inputs);
        if (g_padCapture < 0) waitRelease = true;
        held = 0;
    } else if (waitRelease) {
        if (!held && !inputs) waitRelease = false;
        held = 0;
    }
    static uint16_t last = 0;
    const uint16_t pressed = held & ~last;
    last = held;
    if (g_holdInput && !held) g_holdInput = false;
    // Opening is handled where the game reads the pads (filterGamePad): the game must
    // not see the Start of the combo. Closing happens here, while the game is paused.
    if (g_comboLatched && !(held & (kBack | kStart))) g_comboLatched = false;
    if (g_open && !g_comboLatched && (held & (kBack | kStart)) == (kBack | kStart) && (pressed & (kBack | kStart))) {
        setOpen(false);
        g_padHeld = 0;
        return;
    }
    g_padPressed = g_open ? pressed : 0;
    g_padHeld = g_open ? held : 0;
}

void feedNavigation() {
    static uint16_t previous = 0;
    ImGuiIO& io = ImGui::GetIO();
    const uint16_t changed = g_padHeld ^ previous;
    auto key = [&](uint16_t bit, ImGuiKey imguiKey) {
        if (changed & bit) io.AddKeyEvent(imguiKey, (g_padHeld & bit) != 0);
    };
    key(kUp, ImGuiKey_UpArrow);
    key(kDown, ImGuiKey_DownArrow);
    key(kLeft, ImGuiKey_LeftArrow);
    key(kRight, ImGuiKey_RightArrow);
    key(kA, ImGuiKey_Space);   // activate / toggle
    key(kB, ImGuiKey_Escape);  // cancel
    previous = g_padHeld;
}

// ---- Sections ------------------------------------------------------------------------
// Entering a section's options focuses its first control: called right before it (text
// cannot take focus, so a request at the top of a page that starts with text was lost).
void focusFirstOption() {
    if (g_focusTo != Focus::Content) return;
    ImGui::SetKeyboardFocusHere();
    g_focusTo = Focus::None;
}
void drawFps(float fps) {
    ImGui::SetNextWindowPos(ImVec2(8, 8), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.45f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##fps", nullptr, flags)) ImGui::Text("%.0f fps", fps);
    ImGui::End();
}

bool drawGame(Settings& st) {
    bool changed = false;
    focusFirstOption();
    if (ImGui::BeginCombo("Language", languageOption(st.language).name)) {
        for (const auto& option : kLanguages) {
            const bool selected = st.language == option.value;
            if (ImGui::Selectable(option.name, selected)) {
                st.language = option.value;
                changed = true;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::TextWrapped("Game text language. Restart the game to apply changes.");
    return changed;
}

bool drawDisplay(Settings& st) {
    bool changed = false;
    bool fullscreen = st.fullscreen;
    focusFirstOption();
    if (ImGui::Checkbox("Fullscreen (Alt+Enter / F11)", &fullscreen)) {
        st.fullscreen = fullscreen;
        PostMessageW(g_window, kMessageFullscreen, fullscreen, 0);
        changed = true;
    }
    static const std::pair<int, const char*> rates[] = {{30, "30 (original)"}, {60, "60"},   {120, "120"},
                                                        {144, "144"},          {165, "165"}, {240, "240"},
                                                        {0, "Unlimited"}};
    const char* current = "Custom";
    for (const auto& [value, label] : rates)
        if (value == st.frameRateLimit) current = label;
    static const int startRate = st.frameRateLimit;
    // Multiplayer holds every player at 30 fps; the player's own choice comes back without it.
    const bool held = net::resolved().requested;
    ImGui::BeginDisabled(held);
    if (ImGui::BeginCombo("Frame rate limit", held ? "30 (multiplayer)" : current)) {
        for (const auto& [value, label] : rates)
            if (ImGui::Selectable(label, value == st.frameRateLimit)) {
                st.frameRateLimit = value;
                changed = true;
            }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (held)
        ImGui::TextDisabled("Multiplayer runs at 30 fps for everyone; your limit (%d) returns when it is off.",
                            chosenFrameRateLimit());
    else if ((startRate == 30) != (st.frameRateLimit == 30))
        ImGui::TextColored(kGold, "Switching to or from 30 fps applies on the next start.");
    changed |= ImGui::Checkbox("VSync", &st.vsync);
    changed |= ImGui::Checkbox("Show FPS counter", &st.showFps);
    bool hideHud = g_hudHidden;
    if (ImGui::Checkbox("Hide the game's HUD (F9)", &hideHud)) setHudHidden(hideHud);
    if (hideHud) ImGui::TextDisabled("Start or Back shows it again.");
    // HDR10: switches live; needs Windows HDR ("Use HDR" in Display settings) on this monitor.
    changed |= ImGui::Checkbox("HDR", &st.hdr);
    if (st.hdr && !hdrAvailable())
        ImGui::TextColored(kGold, "This monitor is not in HDR mode: turn on \"Use HDR\" in Windows display settings.");
    if (st.hdr) {
        // 0 = auto: the display's peak and Windows' "SDR content brightness" (renderer.cpp).
        bool autoPeak = st.hdrPeakNits == 0;
        if (ImGui::Checkbox("Auto peak brightness", &autoPeak)) {
            st.hdrPeakNits = autoPeak ? 0 : std::clamp(hdrAutoPeakNits(), 400, 4000);
            changed = true;
        }
        if (autoPeak) {
            ImGui::SameLine();
            ImGui::TextDisabled("(display: %d nits)", hdrAutoPeakNits());
        } else {
            changed |= ImGui::SliderInt("Peak brightness (nits)", &st.hdrPeakNits, 400, 4000);
        }
        bool autoPaperWhite = st.hdrPaperWhiteNits == 0;
        if (ImGui::Checkbox("Auto paper white", &autoPaperWhite)) {
            st.hdrPaperWhiteNits = autoPaperWhite ? 0 : std::clamp(hdrAutoPaperWhiteNits(), 80, 400);
            changed = true;
        }
        if (autoPaperWhite) {
            ImGui::SameLine();
            ImGui::TextDisabled("(Windows SDR brightness: %d nits)", hdrAutoPaperWhiteNits());
        } else {
            changed |= ImGui::SliderInt("Paper white (nits)", &st.hdrPaperWhiteNits, 80, 400);
        }
        if (st.hdrPeakNits && st.hdrPaperWhiteNits > st.hdrPeakNits) st.hdrPaperWhiteNits = st.hdrPeakNits;
        // The 3D scene only: the HUD, menus and movies stay at paper white.
        changed |= ImGui::SliderInt("Highlights", &st.hdrHighlights, 0, 200, "%d%%");
    }
    // Enlarging the image to a bigger window (an internal resolution above it is averaged).
    static const char* const filters[] = {"Bicubic (sharper)", "Bilinear", "FSR 1 (AMD)"};
    if (ImGui::BeginCombo("Upscaling filter", filters[int(st.upscaleFilter)])) {
        for (int i = 0; i < 3; ++i)
            if (ImGui::Selectable(filters[i], int(st.upscaleFilter) == i)) {
                st.upscaleFilter = UpscaleFilter(i);
                changed = true;
            }
        ImGui::EndCombo();
    }
    if (st.upscaleFilter == UpscaleFilter::Fsr)
        ImGui::TextDisabled("For an internal resolution below the window size. The HUD stays bicubic.");
    // The display ramp the game loads into the video output (gpu::displayRamp): shadows as on a console.
    changed |= ImGui::Checkbox("Console gamma (as on a TV; black turns grey)", &st.consoleGamma);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("Applied on the next start:");
    static const std::pair<float, const char*> scales[] = {
        {0.5f, "360p (0.5x, fastest)"}, {0.75f, "540p (0.75x, faster)"}, {1.0f, "720p (1x)"}, {1.5f, "1080p (1.5x)"}, {2.0f, "1440p (2x)"}, {3.0f, "4K (3x)"}, {4.0f, "5K (4x)"}};
    const char* scale = scales[2].second;  // 720p for a value not in the list
    for (const auto& [value, label] : scales)
        if (value == st.resolutionScale) scale = label;
    if (ImGui::BeginCombo("Internal resolution", scale)) {
        for (const auto& [value, label] : scales)
            if (ImGui::Selectable(label, value == st.resolutionScale)) {
                st.resolutionScale = value;
                changed = true;
            }
        ImGui::EndCombo();
    }
    // Ultrawide (host/aspect.h): wider shapes show more at the sides; HUD and menus stay 16:9.
    static const std::pair<float, const char*> aspects[] = {
        {16.0f / 9.0f, "16:9 (original)"}, {21.0f / 9.0f, "21:9 (ultrawide)"}, {32.0f / 9.0f, "32:9 (super ultrawide)"},
        {0.0f, "Fit to screen"}};
    std::string aspectLabel = aspectRatioText(st.aspectRatio);
    for (const auto& [value, label] : aspects)
        if (aspectRatioText(value) == aspectLabel) aspectLabel = label;
    if (ImGui::BeginCombo("Aspect ratio", aspectLabel.c_str())) {
        for (const auto& [value, label] : aspects)
            if (ImGui::Selectable(label, aspectRatioText(value) == aspectRatioText(st.aspectRatio))) {
                st.aspectRatio = value;
                changed = true;
            }
        ImGui::EndCombo();
    }
    if (st.aspectRatio <= 0.0f) {
        const float monitor = monitorAspect();
        if (monitor > 0.0f) ImGui::TextDisabled("This screen: %.2f:1 (%s)", monitor,
                                                monitor > 16.0f / 9.0f + 0.01f ? "wider than 16:9" : "16:9 picture");
    }
    static const int levels[] = {1, 2, 4, 8, 16};
    char anisotropy[16];
    snprintf(anisotropy, sizeof(anisotropy), st.anisotropy <= 1 ? "Off" : "%dx", st.anisotropy);
    if (ImGui::BeginCombo("Anisotropic filtering", anisotropy)) {
        for (int level : levels) {
            char label[16];
            snprintf(label, sizeof(label), level <= 1 ? "Off" : "%dx", level);
            if (ImGui::Selectable(label, level == st.anisotropy)) {
                st.anisotropy = level;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

// Effects the original does not have (gpu/d3d11/post_effects.h): on the 3D scene only,
// before the HUD is drawn; they apply live.
bool drawGraphics(Settings& st) {
    bool changed = false;
    focusFirstOption();
    changed |= ImGui::Checkbox("Ambient occlusion", &st.ambientOcclusion);
    if (st.ambientOcclusion) {
        changed |= ImGui::SliderInt("Occlusion strength", &st.aoStrength, 0, 200, "%d%%");
        changed |= ImGui::SliderInt("Occlusion radius", &st.aoRadius, 10, 400, "%d units");
        changed |= ImGui::Checkbox("Indirect light (experimental)", &st.indirectLight);
    }
    ImGui::TextDisabled("Soft shadows in corners, under eaves and around objects on the ground.");
    int postAntialiasing = st.smaa ? 1 : 0;
    if (ImGui::Combo("Post anti-aliasing", &postAntialiasing, "Off\0SMAA\0")) {
        st.smaa = postAntialiasing == 1;
        changed = true;
    }
    ImGui::TextDisabled("Smooths the edges left in the 3D scene, alone or on top of MSAA.");
    changed |= ImGui::SliderInt("Sharpening", &st.sharpening, 0, 100, st.sharpening ? "%d%%" : "Off");
    changed |= ImGui::Checkbox("Stable bloom", &st.stableBloom);
    ImGui::TextDisabled("Above 720p internal resolution: bloom from the original footprint, no sparkle.");
    changed |= ImGui::SliderInt("Bloom strength", &st.bloomStrength, 0, 150, st.bloomStrength ? "%d%%" : "Off");
    changed |= ImGui::SliderInt("Motion blur", &st.motionBlur, 0, 100, st.motionBlur ? "%d%%" : "Off");
    ImGui::TextDisabled("The game's own glow around bright light and blur of kills and effects (100%% = the original).");
    changed |= ImGui::Checkbox("Character shadows", &st.characterShadows);
    ImGui::TextDisabled("Off is faster on integrated graphics.");
    if (st.characterShadows) {
        static const char* const kQualities[] = {"Original", "High", "Very High"};
        changed |= ImGui::Combo("Shadow quality", &st.shadowQuality, kQualities, 3);
        ImGui::TextDisabled("High and Very High (about 200 MB of video memory) meet the feet. Applied on the next start.");
        ImGui::BeginDisabled(st.shadowQuality == 0);
        changed |= ImGui::SliderInt("Shadow darkness", &st.shadowDarkness, 30, 90, "%d%%");
        ImGui::EndDisabled();
        ImGui::TextDisabled("30%% = the original. Not with the Original quality.");
    }
    changed |= ImGui::Checkbox("Depth of field", &st.depthOfField);
    ImGui::TextDisabled("The original blurs distant scenery slightly; off keeps everything sharp.");
    if (st.depthOfField) changed |= ImGui::SliderInt("Depth of field strength", &st.depthOfFieldStrength, 0, 100, "%d%%");
    ImGui::BeginDisabled(st.msaa < 2);
    changed |= ImGui::Checkbox("Smooth cut-out edges", &st.smoothCutouts);
    ImGui::EndDisabled();
    ImGui::TextDisabled("Leaves, fences and cloth without jagged edges. Needs anti-aliasing (MSAA), best at 4x or 8x.");
    changed |= ImGui::Checkbox("Smooth water caustics", &st.smoothCaustics);
    ImGui::TextDisabled("The moving light of water on walls fades from picture to picture. Shows above 30 fps.");
    ImGui::Spacing();
    // Two clicks: it changes many settings.
    static double armedUntil = 0.0;
    const bool armed = ImGui::GetTime() < armedUntil;
    if (ImGui::Button(armed ? "Click again to confirm###original" : "Original look and rules###original")) {
        if (armed) recomp_options::restoreOriginal();
        armedUntil = armed ? 0.0 : ImGui::GetTime() + 4.0;
    }
    ImGui::TextDisabled("Picture and gameplay changes off, as on the Xbox 360. Resolution, frame rate, controls,\n"
                        "mods and cheats stay. Some of it applies on the next start.");
    ImGui::Spacing();
    ImGui::Separator();
    // Texture packs: DDS files in mods/textures (gpu/d3d11/texture_replace.h).
    if (ImGui::Checkbox("Texture packs", &st.texturePacks)) {
        changed = true;
        gpu::texture_replace::reload();
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload")) gpu::texture_replace::reload();
    ImGui::TextDisabled("Replacement textures (DDS) from the mods/textures folder next to TenchuZ.ini.");
    changed |= ImGui::Checkbox("Dump textures", &st.dumpTextures);
    ImGui::TextDisabled("Saves each new game texture to mods/dump/textures, to make packs from.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("Applied on the next start:");
    static const std::pair<int, const char*> msaa[] = {
        {1, "Off (fastest)"}, {2, "2x (original)"}, {4, "4x"}, {8, "8x"}};
    const char* samples = msaa[1].second;
    for (const auto& [value, label] : msaa)
        if (value == st.msaa) samples = label;
    if (ImGui::BeginCombo("Anti-aliasing (MSAA)", samples)) {
        for (const auto& [value, label] : msaa)
            if (ImGui::Selectable(label, value == st.msaa)) {
                st.msaa = value;
                changed = true;
            }
        ImGui::EndCombo();
    }
    if (st.msaa == 8 && st.resolutionScale >= 3) ImGui::TextDisabled("4x at internal resolutions of 4K and above.");
    return changed;
}

// The new layers on top of the title's own picture (gpu/d3d11/surface_maps.h, shader_cache.cpp); they apply live.
bool drawRemastered(Settings& st) {
    bool changed = false;
    focusFirstOption();
    // No typing: a slider that is focused first would open as a text field.
    changed |= ImGui::SliderInt("Remastered surfaces", &st.remasteredSurfaces, 0, 100, st.remasteredSurfaces ? "%d%%" : "Off", ImGuiSliderFlags_NoInput);
    ImGui::TextDisabled("Fine wood, plaster, stone and earth with relief and shine. Off: the original.");
    changed |= ImGui::SliderInt("Wet floors", &st.wetFloors, 0, 100, st.wetFloors ? "%d%%" : "Off", ImGuiSliderFlags_NoInput);
    ImGui::TextDisabled("Ground and floors look wet and mirror what stands on them, with puddles outside. Off: the original.");
    changed |= ImGui::SliderInt("Character detail", &st.characterDetail, 0, 100, st.characterDetail ? "%d%%" : "Off", ImGuiSliderFlags_NoInput);
    ImGui::TextDisabled("Folds, weave and armor on characters catch the light. Off: the original.");
    changed |= ImGui::Checkbox("Smoother character outlines", &st.smoothOutlines);
    ImGui::TextDisabled("Heads, shoulders and limbs are round instead of angular. Off: the original.");
    changed |= ImGui::Combo("Real-time light", &st.realTimeLight, "Off\0Low\0High\0");
    ImGui::TextDisabled("Lanterns and fires cast soft shadows. High: light also bounces; for strong graphics cards. Off: the original.");
    ImGui::BeginDisabled(st.realTimeLight == 0);
    changed |= ImGui::SliderInt("Light strength", &st.realTimeLightStrength, 10, 100, "%d%%", ImGuiSliderFlags_NoInput);
    ImGui::EndDisabled();
    ImGui::Spacing();
    ImGui::TextDisabled("Each works alone. The first time, a surface keeps its original look for some seconds.");
    return changed;
}

// Skies and weather made by this port (gpu/d3d11/night_sky.h, weather.h); they apply live.
bool drawWeather(Settings& st) {
    bool changed = false;
    focusFirstOption();
    changed |= ImGui::Combo("Sky", &st.sky, "Original\0Starry\0Full moon\0Stormy\0");
    ImGui::TextDisabled("The stage keeps its own light. Stormy has lightning.");
    changed |= ImGui::Combo("Weather", &st.weather, "None\0Rain\0Snow\0Storm\0");
    ImGui::TextDisabled("Guards see and hear as always. It stays dry under roofs.");
    ImGui::BeginDisabled(st.weather == 0);
    changed |= ImGui::SliderInt("Amount", &st.weatherAmount, 10, 100, "%d%%", ImGuiSliderFlags_NoInput);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(st.weather != 3 && st.sky != 3);
    changed |= ImGui::SliderInt("Lightning", &st.lightning, 0, 100, st.lightning ? "%d%%" : "Off", ImGuiSliderFlags_NoInput);
    ImGui::EndDisabled();
    ImGui::TextDisabled("How bright the flashes are. Turn it off if flashing light is a problem for you.");
    ImGui::BeginDisabled(st.weather == 0 && st.sky != 3);
    changed |= ImGui::SliderInt("Weather sound", &st.weatherSound, 0, 100, st.weatherSound ? "%d%%" : "Off", ImGuiSliderFlags_NoInput);
    ImGui::EndDisabled();
    return changed;
}

// Color & lighting ([color]): graded at presentation on the 3D scene only, so changes show
// at once over the paused game.
bool drawColor(Settings& st) {
    bool changed = false;
    focusFirstOption();
    const char* current = "Custom";
    for (const auto& preset : kColorPresets)
        if (matches(st, preset)) current = preset.name;
    if (ImGui::BeginCombo("Preset", current)) {
        for (const auto& preset : kColorPresets)
            if (ImGui::Selectable(preset.name, preset.name == current)) {
                applyPreset(st, preset);
                changed = true;
            }
        ImGui::EndCombo();
    }
    ImGui::TextDisabled("The 3D scene only: the HUD and menus keep their colors.");
    ImGui::Spacing();
    changed |= ImGui::SliderFloat("Exposure", &st.exposure, -2.0f, 2.0f, "%+.2f stops");
    changed |= ImGui::SliderInt("Temperature", &st.temperature, -100, 100, st.temperature < 0 ? "%d (cool)" : st.temperature > 0 ? "+%d (warm)" : "0");
    changed |= ImGui::SliderInt("Tint", &st.tint, -100, 100, st.tint < 0 ? "%d (green)" : st.tint > 0 ? "+%d (magenta)" : "0");
    changed |= ImGui::SliderInt("Contrast", &st.contrast, 50, 150, "%d%%");
    changed |= ImGui::SliderInt("Saturation", &st.saturation, 0, 200, "%d%%");
    changed |= ImGui::SliderInt("Vibrance", &st.vibrance, 0, 100, "%d%%");
    ImGui::TextDisabled("Vibrance saturates muted colors more than vivid ones.");
    changed |= ImGui::SliderInt("Highlight roll-off", &st.highlightRolloff, 0, 100, st.highlightRolloff ? "%d%%" : "Off");
    ImGui::TextDisabled("Bright light fades softly toward white. Not used with HDR.");
    ImGui::Spacing();
    changed |= ImGui::SliderInt("Atmospheric haze", &st.haze, 0, 100, st.haze ? "%d%%" : "Off");
    if (st.haze) {
        changed |= ImGui::SliderInt("Haze distance", &st.hazeDistance, 500, 30000, "%d units");
        changed |= ImGui::SliderInt("Haze height falloff", &st.hazeHeightFalloff, 0, 100,
                                    st.hazeHeightFalloff ? "%d%%" : "Off");
        float color[3] = {float((st.hazeColor >> 16) & 0xFF) / 255.0f, float((st.hazeColor >> 8) & 0xFF) / 255.0f,
                          float(st.hazeColor & 0xFF) / 255.0f};
        if (ImGui::ColorEdit3("Haze color", color)) {
            auto channel = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
            st.hazeColor = channel(color[0]) << 16 | channel(color[1]) << 8 | channel(color[2]);
            changed = true;
        }
    }
    ImGui::TextDisabled("Distant scenery fades into the haze color (moonlight blue by default).");
    if (st.haze) ImGui::TextDisabled("The height falloff keeps it near the ground, below roofs and a clear sky.");
    ImGui::Spacing();
    changed |= ImGui::SliderInt("Light sources", &st.lightSources, 0, 300, st.lightSources ? "%d%%" : "Off");
    ImGui::TextDisabled("Light that lanterns, candles and lamps cast on walls and floors (100%% = the original).\n"
                        "Drawn by the game, not graded: the change shows once the game runs again.");
    ImGui::Spacing();
    if (ImGui::Button("Reset to original")) {
        applyPreset(st, kColorPresets[0]);
        st.lightSources = 100;
        changed = true;
    }
    return changed;
}

bool drawAudio(Settings& st) {
    bool changed = false;
    focusFirstOption();
    if (ImGui::SliderInt("Volume", &st.volume, 0, 100, "%d%%")) changed = true;
    if (ImGui::Checkbox("Mute", &st.mute)) changed = true;
    if (changed) audio::setOutputVolume(st.mute ? 0.0f : st.volume / 100.0f);
    static const char* const kSpeakers[] = {"Auto (the sound device's layout)", "Stereo", "5.1 surround"};
    if (ImGui::Combo("Speakers", &st.speakers, kSpeakers, 3)) {
        audio::applySpeakers();
        changed = true;
    }
    if (const uint32_t channels = audio::outputChannels())
        ImGui::TextDisabled(channels >= 6   ? "Playing the game's 5.1 mix on %u channels."
                            : channels == 1 ? "Playing in mono (%u channel)."
                                            : "Playing on %u channels, the 5.1 mix folded down.",
                            channels);
    ImGui::TextDisabled("For 5.1 speakers, set them up as 5.1 in your system's sound settings.");
    return changed;
}

const char* controlLabel(const char* name) {
    static const std::pair<const char*, const char*> labels[] = {
        {"move_up", "Move forward"}, {"move_down", "Move back"}, {"move_left", "Move left"},
        {"move_right", "Move right"}, {"walk", "Walk (hold)"}, {"a", "A (jump)"}, {"b", "B (draw sword)"},
        {"x", "X (attack)"}, {"y", "Y (reset view)"}, {"lb", "LB (item)"}, {"rb", "RB (crouch)"},
        {"lt", "LT (aid)"}, {"rt", "RT (strafe)"}, {"start", "Start"}, {"back", "Back"},
        {"dpad_up", "D-pad up"}, {"dpad_down", "D-pad down"}, {"dpad_left", "D-pad left"},
        {"dpad_right", "D-pad right"}, {"ls", "Left stick click"}, {"rs", "Right stick click"}};
    for (const auto& [key, label] : labels)
        if (!std::strcmp(key, name)) return label;
    return name;
}

bool drawControls(Settings& st) {
    bool changed = false;
    bool anyPad = false;
    for (uint32_t i = 0; i < 4; ++i) {
        const std::string name = gamepadName(i);
        if (name.empty()) continue;
        ImGui::Text("Controller %u: %s", i + 1, name.c_str());
        anyPad = true;
    }
    if (!anyPad) ImGui::TextDisabled("No controller connected (Xbox, PlayStation, Switch and most others work).");
    // Controller buttons (all controllers), by position on an Xbox pad.
    ImGui::TextUnformatted("Controller buttons:");
    int padCount = 0;
    const char* const* padControls = controllerControls(padCount);
    // Tables without their own scrolling: the pane scrolls, and every Change button is
    // a plain D-pad stop (a scrolling table is a child window the pad must enter first).
    if (ImGui::BeginTable("pad", 3, ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("control", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("button", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("change", ImGuiTableColumnFlags_WidthFixed);
        for (int i = 0; i < padCount; ++i) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(controlLabel(padControls[i]));
            ImGui::TableSetColumnIndex(1);
            if (g_padCapture == i) {
                ImGui::TextColored(kGold, "press a controller button (Esc cancels)");
            } else {
                const auto it = st.pad.find(padControls[i]);
                const std::string input = it != st.pad.end() ? it->second : padControls[i];
                int index = i;
                for (int j = 0; j < padCount; ++j)
                    if (input == padControls[j]) index = j;
                ImGui::TextUnformatted(controllerInputName(index));
            }
            ImGui::TableSetColumnIndex(2);
            ImGui::PushID(1000 + i);
            if (i == 0) focusFirstOption();
            if (ImGui::SmallButton("Change") && g_padCapture < 0) {
                g_padCaptureArmed = false;
                g_padCaptureSince = GetTickCount64();
                g_padCapture = i;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Reset controller to defaults")) {
        resetControllerDefaults();
        reloadControllerMapping();
        changed = true;
    }
    changed |= ImGui::SliderInt("Vibration", &st.rumble, 0, 100, st.rumble ? "%d%%" : "off");
    {
        // Same key as Options > Recomp Settings > Controls (gpu/d3d11/button_prompts.cpp redraws the icons).
        static const char* const kPromptStyles[] = {"Auto (the controller in use)", "Xbox", "PlayStation", "Nintendo"};
        changed |= ImGui::Combo("Button prompts", &st.buttonPrompts, kPromptStyles, 4);
    }
    // Same keys as Options > Recomp Settings > Controls (host/stick_shape.h, issue #30).
    changed |= ImGui::SliderInt("Left stick dead zone", &st.leftStickDeadzone, 0, 50, "%d%%");
    changed |= ImGui::SliderInt("Left stick sensitivity", &st.leftStickSensitivity, 50, 200, "%d%%");
    changed |= ImGui::SliderInt("Right stick dead zone", &st.rightStickDeadzone, 0, 50, "%d%%");
    changed |= ImGui::SliderInt("Right stick sensitivity", &st.rightStickSensitivity, 50, 200, "%d%%");
    ImGui::TextDisabled("Dead zone 0%% and sensitivity 100%% = the original feel. The game keeps its own dead zone too.");
#ifdef __ANDROID__
    {
        // Same keys as Options > Recomp Settings > Controls and the Android launcher.
        static const char* const kTouchModes[] = {"Auto (until a controller is used)", "On", "Off"};
        bool touchChanged = ImGui::Combo("Touch controls", &st.touchControls, kTouchModes, 3);
        touchChanged |= ImGui::SliderInt("Touch controls opacity", &st.touchOpacity, 20, 100, "%d%%");
        if (touchChanged) applyTouchSettings();
        changed |= touchChanged;
    }
#endif
    ImGui::Separator();
    ImGui::TextUnformatted("Keyboard and mouse (player 1):");
    int count = 0;
    const char* const* controls = keyboardControls(count);
    if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("control", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("keys", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("change", ImGuiTableColumnFlags_WidthFixed);
        for (int i = 0; i < count; ++i) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(controlLabel(controls[i]));
            ImGui::TableSetColumnIndex(1);
            const auto it = st.keys.find(controls[i]);
            if (g_capture == i) ImGui::TextColored(kGold, "press a key (Esc cancels)");
            else ImGui::TextUnformatted(it != st.keys.end() && !it->second.empty() ? it->second.c_str() : "-");
            ImGui::TableSetColumnIndex(2);
            ImGui::PushID(i);
            if (ImGui::SmallButton("Change")) g_capture = i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Reset keyboard to defaults")) {
        resetKeyboardDefaults();
        reloadKeyBindings();
        changed = true;
    }
    changed |= ImGui::SliderFloat("Mouse sensitivity", &st.mouseSensitivity, 0.2f, 3.0f, "%.2f");
    changed |= ImGui::Checkbox("Invert mouse Y", &st.invertMouseY);
    ImGui::TextDisabled("Esc: this menu   Alt+Enter / F11: fullscreen   Controller: Back + Start");
    ImGui::TextDisabled("The menu itself always uses the controller's own buttons.");
    return changed;
}

// Missions: the same edit as tools/save_unlock.py, on the save the game uses.
std::string g_missionMessage;

// Colored text that wraps at the pane's edge (long mod names and messages).
void wrappedText(const ImVec4& color, const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

// A checkbox whose label wraps at the pane's edge (ImGui's own label never wraps). Clicking the
// text toggles it too.
bool wrappedCheckbox(const char* id, const std::string& label, bool* value) {
    ImGui::PushID(id);
    bool changed = ImGui::Checkbox("##box", value);
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextWrapped("%s", label.c_str());
    if (ImGui::IsItemClicked()) {
        *value = !*value;
        changed = true;
    }
    ImGui::PopID();
    return changed;
}

// SameLine when an item `width` wide still fits on the current line.
void sameLineIfFits(float width) {
    ImGui::SameLine();
    if (ImGui::GetContentRegionAvail().x < width) ImGui::NewLine();
}

// ---- Multiplayer (net/config.h, net/presence.h, net/steam.h) ----------------------------

constexpr int64_t kNoticeMs = 8000;

// Invites and answers while the menu is closed: a line at the top of the screen.
void drawNotice(const std::string& text) {
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.04f), ImGuiCond_Always, ImVec2(0.5f, 0));
    ImGui::SetNextWindowBgAlpha(0.8f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##notice", nullptr, flags)) {
        ImGui::TextColored(kGold, "Multiplayer");
        ImGui::SameLine();
        ImGui::TextUnformatted(text.c_str());
    }
    ImGui::End();
}

// A text field bound to a std::string (ImGui edits a fixed buffer).
bool inputText(const char* label, std::string& value, size_t capacity, ImGuiInputTextFlags flags = 0) {
    std::vector<char> buffer(capacity + 1, 0);
    std::memcpy(buffer.data(), value.data(), (std::min)(value.size(), capacity));
    const bool entered = ImGui::InputText(label, buffer.data(), buffer.size(), flags);
    value = buffer.data();
    return entered;
}

std::string endpointsText(const net::presence::Player& p) {
    std::string text;
    for (const auto& e : p.endpoints) {
        if (!text.empty()) text += ", ";
        text += net::presence::viaName(e.via);
        if (e.via != net::presence::Via::Steam) text += " " + net::addressText(e.address);
    }
    return text.empty() ? "-" : text;
}

// The [multiplayer] settings (applied at the next start).
bool drawMultiplayerSettings(Settings& st, const net::Resolved& r) {
    namespace update = tz::host::update;
    bool changed = false;
    focusFirstOption();
    changed |= ImGui::Checkbox("Play with other PCs (System Link)", &st.multiplayer);
    ImGui::BeginDisabled(!st.multiplayer);
    const char* networks[] = {"LAN or VPN", "Steam"};
    int network = st.multiplayerSteam ? 1 : 0;
    if (ImGui::Combo("Network", &network, networks, 2)) {
        st.multiplayerSteam = network == 1;
        changed = true;
    }
    if (!st.multiplayerSteam) {
        static std::vector<net::Adapter> adapters;
        static ULONGLONG listedAt = 0;
        if (GetTickCount64() - listedAt > 5000) {  // the adapters, refreshed while the page shows
            adapters = net::adapters();
            listedAt = GetTickCount64();
        }
        auto label = [](const net::Adapter& a) {
            return net::addressText(a.address) + "  " + a.name + (a.vpn ? "  (VPN)" : "");
        };
        std::string current = st.multiplayerAddress == "auto" ? "Automatic" : st.multiplayerAddress;
        for (const auto& a : adapters)
            if (net::addressText(a.address) == st.multiplayerAddress) current = label(a);
        if (ImGui::BeginCombo("This PC's address", current.c_str())) {
            if (ImGui::Selectable("Automatic (a VPN if there is one, else the LAN)", st.multiplayerAddress == "auto")) {
                st.multiplayerAddress = "auto";
                changed = true;
            }
            for (const auto& a : adapters) {
                const std::string text = net::addressText(a.address);
                if (ImGui::Selectable(label(a).c_str(), text == st.multiplayerAddress)) {
                    st.multiplayerAddress = text;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
    } else {
        changed |= ImGui::Checkbox("Players who know my friend code can find me", &st.steamFindable);
    }
    static std::string name = st.onlineName;
    inputText("Online name", name, 15);
    if (ImGui::IsItemDeactivatedAfterEdit() && name != st.onlineName) {
        st.onlineName = name;
        changed = true;
    }
    ImGui::EndDisabled();
    // Settings apply at the next start: offer it.
    const bool pending = !r.fromEnvironment &&
                         (st.multiplayer != r.requested ||
                          (st.multiplayer && ((st.multiplayerSteam != (r.mode == net::Mode::Steam)) ||
                                              (!st.multiplayerSteam && st.multiplayerAddress != "auto" &&
                                               net::parseAddress(st.multiplayerAddress) != r.bindAddress))));
    if (pending) {
        ImGui::TextColored(kGold, "Restart the game to apply this.");
        sameLineIfFits(ImGui::CalcTextSize("Restart now").x + ImGui::GetStyle().FramePadding.x * 2);
        if (ImGui::Button("Restart now")) ImGui::OpenPopup("Restart?");
    }
    if (ImGui::BeginPopupModal("Restart?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::Text("Restart Tenchu Z now?");
        ImGui::TextDisabled("Progress since your last save is lost.");
        ImGui::Spacing();
        if (ImGui::Button("Restart")) {
            saveSettings();
            if (update::restart()) ExitProcess(0);
        }
        ImGui::SameLine();
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    return changed;
}

// Friend code, invites, adding players and the players found (multiplayer running).
void drawFriendCode() {
    std::string code;
    try {
        code = net::identity::self().code;
    } catch (const std::exception& error) {
        ImGui::TextColored(kCrimson, "Your player identity could not be saved: %s", error.what());
    }
    if (!code.empty()) {
        ImGui::Text("Your friend code:");
        ImGui::SameLine();
        ImGui::TextColored(kGold, "%s", code.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(code.c_str());
        ImGui::TextDisabled("It stays the same on every network. Friends add you with it.");
    }
}

void drawPlayers(const net::Resolved& r) {
    namespace presence = net::presence;
    namespace update = tz::host::update;
    const ImVec4 kGreen(0.4f, 0.9f, 0.5f, 1);

    if (net::steam::running()) {
        const net::steam::Status steam = net::steam::status();
        ImGui::Text("Steam: signed in as %s%s; %d player%s connected through Steam.", steam.persona.c_str(),
                    steam.fake ? " (test transport)" : "", steam.friendsPlaying, steam.friendsPlaying == 1 ? "" : "s");
        if (!steam.lookup.empty()) ImGui::TextDisabled("%s", steam.lookup.c_str());
    }
    presence::Invite invite;
    if (presence::pendingInvite(invite)) {
        ImGui::Spacing();
        if (!invite.accepted) {
            ImGui::TextColored(kGold, "%s (%s) invites you to a System Link game.", invite.name.c_str(), invite.code.c_str());
            if (ImGui::Button("Accept")) presence::answerInvite(true);
            ImGui::SameLine();
            if (ImGui::Button("Decline")) presence::answerInvite(false);
        } else {
            ImGui::TextColored(kGreen, "Joining %s: choose System Link > Search for Game.", invite.name.c_str());
        }
    }
    std::string noticeText;
    int64_t noticeAge = 0;
    if (presence::notice(noticeText, noticeAge) && noticeAge < 30000) ImGui::TextWrapped("%s", noticeText.c_str());

    ImGui::Spacing();
    static std::string addText, addMessage;
    const bool entered = inputText("##add", addText, 40, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button("Add player") || entered) && !addText.empty()) {
        addMessage = presence::add(addText);
        const std::string friendCode = net::identity::normalizeCode(addText);
        if (!friendCode.empty() && net::steam::running()) net::steam::findByCode(friendCode);
        addText.clear();
    }
    ImGui::TextDisabled(r.mode == net::Mode::Steam ? "A friend code, or nothing: Steam friends running the game appear "
                                                     "by themselves."
                                                   : "A friend code or an IPv4 address (a VPN address over the internet).");
    if (!addMessage.empty()) ImGui::TextWrapped("%s", addMessage.c_str());

    ImGui::Spacing();
    const auto players = presence::players();
    if (players.empty()) {
        ImGui::TextDisabled("No other players found yet. Players on this network appear by themselves.");
    } else if (ImGui::BeginTable("##players", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Player", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Code", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Reached at", ImGuiTableColumnFlags_WidthStretch, 1.8f);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 1.6f);
        ImGui::TableHeadersRow();
        const std::string version = update::version();
        for (size_t i = 0; i < players.size(); ++i) {
            const auto& p = players[i];
            ImGui::PushID(int(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(p.name.c_str());
            if (p.isFriend) {
                ImGui::SameLine();
                ImGui::TextColored(kGold, "*");
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(p.code.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(endpointsText(p).c_str());
            ImGui::TableNextColumn();
            if (!p.online) ImGui::TextDisabled("offline");
            else if (!p.version.empty() && p.version != version)
                ImGui::TextColored(kCrimson, "version %s", p.version.c_str());
            else if (p.hosting) ImGui::TextColored(kGreen, "hosting a game");
            else ImGui::TextUnformatted(p.invitedThem ? "invited" : "online");
            ImGui::TableNextColumn();
            if (p.online && p.idKnown && ImGui::SmallButton("Invite")) addMessage = presence::invite(p.id);
            if (p.online && p.idKnown) ImGui::SameLine();
            if (ImGui::SmallButton(p.isFriend ? "Unfriend" : "Add friend")) presence::setFriend(p.id, p.code, !p.isFriend);
            ImGui::PopID();
        }
        ImGui::EndTable();
        ImGui::TextDisabled("* friend: remembered with their last addresses, and searched for each time.");
    }
    ImGui::Spacing();
    ImGui::TextWrapped("In the game choose System Link: the host Creates a Game, the others Search for Game: games of "
                       "the players above are searched too. Everyone needs the same version.");
    if (r.mode == net::Mode::Lan)
        ImGui::TextDisabled("Firewall: allow the game on private networks (UDP 11000, 11001, 11004, 11010; TCP 11003).");
}

bool drawMultiplayer(Settings& st) {
    namespace presence = net::presence;
    bool changed = false;
    const net::Resolved& r = net::resolved();
    const ImVec4 kGreen(0.4f, 0.9f, 0.5f, 1);
    const char* modeName = r.mode == net::Mode::Steam ? "Steam" : "LAN/VPN";
    if (net::enabled())
        ImGui::TextColored(kGreen, "On: %s, %s (%s), as \"%s\".", modeName, net::addressText(r.bindAddress).c_str(),
                           r.bindName.c_str(), r.name.c_str());
    else if (r.requested)
        ImGui::TextColored(kCrimson, "Multiplayer could not start: %s", r.problem.c_str());
    else
        ImGui::TextDisabled("Off: the game runs on its own.");
    if (r.fromEnvironment) ImGui::TextDisabled("Started by the Multiplayer launcher: its settings apply this time.");
    ImGui::Spacing();

    if (presence::running()) {
        // Playing: the players first, the settings below.
        focusFirstOption();
        drawFriendCode();
        drawPlayers(r);
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextDisabled("Settings (applied when the game restarts)");
        changed |= drawMultiplayerSettings(st, r);
        return changed;
    }
    changed |= drawMultiplayerSettings(st, r);
    ImGui::Spacing();
    ImGui::Separator();
    if (!r.requested && !st.multiplayer) {
        ImGui::TextWrapped("Turn it on, choose the network, restart, then in the game choose System Link: one player "
                           "Creates a Game, the others Search for Game. Everyone needs the same version of the game.");
        return changed;
    }
    drawFriendCode();
    return changed;
}

std::filesystem::path savePath() {
    return userDataDirectory() / "content" / "00000001" / "TENCHU_Z" / "tenchu.bin";
}

void unlockMissions() {
    const auto path = savePath();
    std::vector<uint8_t> data;
    if (std::ifstream file{path, std::ios::binary}) data.assign(std::istreambuf_iterator<char>(file), {});
    if (data.size() != 0x1460) {
        g_missionMessage = "No save found. Save the game once (finish the first mission), then try again.";
        return;
    }
    auto be32 = [&](size_t offset) {
        return uint32_t(data[offset]) << 24 | uint32_t(data[offset + 1]) << 16 | uint32_t(data[offset + 2]) << 8 |
               data[offset + 3];
    };
    const auto backup = std::filesystem::path(path).concat(".bak");
    std::error_code error;
    if (!std::filesystem::exists(backup)) std::filesystem::copy_file(path, backup, error);
    uint32_t marked = 0;
    // 8 chapters of 488 bytes at +0x500: u32 chapter, u32 count, then 48-byte mission
    // records whose first difficulty status word (+12) gets bits 0|1 (cleared).
    for (size_t chapter = 0; chapter < 8; ++chapter) {
        const size_t base = 0x500 + chapter * 488;
        const uint32_t count = (std::min)(be32(base + 4), uint32_t((488 - 8) / 48));
        for (uint32_t i = 0; i < count; ++i) {
            data[base + 8 + i * 48 + 12 + 3] |= 3;
            ++marked;
        }
    }
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    char message[160];
    snprintf(message, sizeof(message), "Done: %u missions marked cleared. Load the save again (title screen > "
                                       "Continue) to choose any of them.", marked);
    g_missionMessage = message;
}

void drawMissions() {
    ImGui::TextWrapped("Mission Select offers the missions your save has cleared. This marks every one of the 50 "
                       "missions cleared (on the first difficulty), so all of them can be chosen.");
    ImGui::Spacing();
    focusFirstOption();
    if (ImGui::Button("Unlock all missions")) unlockMissions();
    if (!g_missionMessage.empty()) ImGui::TextWrapped("%s", g_missionMessage.c_str());
    ImGui::Spacing();
    ImGui::TextDisabled("The original save is kept next to it as tenchu.bin.bak.");
}

// Cheats (kernel/cheats.h): toggles, then one-time actions, each with its explanation.
void drawCheats() {
    ImGui::TextWrapped("Trainer cheats. They act while you play (a mission or the hideout) and stay on until "
                       "you turn them off; multiplayer starts with all of them off. Actions apply to the current game.");
    ImGui::Spacing();
    bool focused = false;
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < cheats::count(); ++i) {
            const cheats::Info& cheat = cheats::info(i);
            if (cheat.action != (pass == 1)) continue;
            if (!focused) focusFirstOption();
            focused = true;
            ImGui::PushID(i);
            if (cheat.action) {
                if (ImGui::Button(cheat.name)) cheats::choose(i, true);
            } else {
                bool on = cheats::enabled(i);
                if (ImGui::Checkbox(cheat.name, &on)) cheats::choose(i, on);
            }
            ImGui::Indent();
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", cheat.help);
            ImGui::PopStyleColor();
            ImGui::Unindent();
            ImGui::PopID();
        }
        if (pass == 0) {
            ImGui::Spacing();
            ImGui::Separator();
        }
    }
    if (const std::string message = cheats::message(); !message.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(kGold, "%s", message.c_str());
    }
}

// ---- Mods (kernel/mod_manager.h) ---------------------------------------------------------

std::atomic<bool> g_picking{false};  // the file chooser is open
#ifndef _WIN32
SDL_Window* g_sdlWindow = nullptr;
#endif

// The system's file chooser for a .zip; the choice goes to mods::addZip (which copies and
// installs it on its own thread). Never blocks the frame.
void pickModZipNow() {
    if (g_picking.exchange(true)) return;
#ifdef _WIN32
    std::thread([] {
        wchar_t file[MAX_PATH * 4]{};
        OPENFILENAMEW dialog{sizeof(dialog)};
        dialog.lpstrTitle = L"Add a Tenchu Z mod (.zip)";
        dialog.lpstrFilter = L"Zip mods (*.zip)\0*.zip\0All files\0*.*\0";
        dialog.lpstrFile = file;
        dialog.nMaxFile = MAX_PATH * 4;
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
        if (GetOpenFileNameW(&dialog)) tz::mods::addZip(tz::utf8(std::filesystem::path(file)));
        g_picking = false;
    }).detach();
#else
    static const SDL_DialogFileFilter filters[] = {{"Zip mods", "zip"}};
    SDL_ShowOpenFileDialog(
        [](void*, const char* const* files, int) {
            if (files && files[0]) {
                tz::mods::addZip(files[0]);
            } else if (!files) {
                // No desktop portal and no zenity (or the chooser failed): say what to do instead.
                logf("[mods] file chooser: %s", SDL_GetError());
                tz::mods::report("No file chooser is available (it needs zenity or a desktop portal). Copy the "
                                 "zip into " + tz::utf8(host::modsDirectory() / "files") +
                                     " and press Refresh list.",
                                 true);
            }
            g_picking = false;
        },
        nullptr, g_sdlWindow, filters, 1, nullptr, false);
#endif
}

// Opens mods/files in the system's file manager.
void openModsFolder() {
    std::error_code error;
    const auto folder = host::modsDirectory() / "files";
    std::filesystem::create_directories(folder, error);
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    std::string url = "file://";
    for (unsigned char c : tz::utf8(folder)) {
        if (isalnum(c) || strchr("/-_.~", c)) url += char(c);
        else {
            char hex[4];
            snprintf(hex, sizeof(hex), "%%%02X", c);
            url += hex;
        }
    }
    if (!SDL_OpenURL(url.c_str())) logf("[mods] cannot open %s: %s", url.c_str(), SDL_GetError());
#endif
}

bool drawMods(Settings& st) {
    namespace mods = tz::mods;
    namespace update = tz::host::update;
    bool changed = false;
    ImGui::TextWrapped("Mods replace game files. Add a mod zip as you downloaded it: no unpacking and no ISO "
                       "editing. Mods load when the game starts.");
    ImGui::Spacing();
    focusFirstOption();
    const auto status = mods::status();
    ImGui::BeginDisabled(status.busy || g_picking);
    if (ImGui::Button("Add mod (.zip)...")) pickModZipNow();
    ImGui::EndDisabled();
#ifndef __ANDROID__
    ImGui::SameLine();
    if (ImGui::Button("Open mods folder")) openModsFolder();
#endif
    ImGui::SameLine();
    if (ImGui::Button("Refresh list")) mods::rescan();
    if (!status.message.empty()) wrappedText(status.failed && !status.busy ? kCrimson : kGold, status.message);
    if (mods::restartNeeded()) {
        wrappedText(kGold, "Restart the game to apply mod changes.");
        if (ImGui::Button("Restart now")) ImGui::OpenPopup("Restart for mods?");
    }
    ImGui::Spacing();
    changed |= ImGui::Checkbox("Use mods", &st.fileMods);
    ImGui::Separator();

    const auto list = mods::list();
    if (list.empty()) {
        wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                    "No mods yet. Add a .zip above, or put mod folders and zips in " +
                        tz::utf8(host::modsDirectory() / "files"));
    }
    ImGui::BeginDisabled(!st.fileMods);
    for (size_t m = 0; m < list.size(); ++m) {
        const auto& mod = list[m];
        ImGui::PushID(int(m));
        if (!mod.error.empty()) {
            wrappedText(kCrimson, mod.name);
            ImGui::Indent();
            ImGui::TextWrapped("Could not install this zip: %s", mod.error.c_str());
            ImGui::Unindent();
            ImGui::PopID();
            continue;
        }
        bool on = mod.enabled;
        if (wrappedCheckbox("mod", mod.name, &on)) mods::setEnabled(mod.name, on);
        size_t files = 0;
        for (const auto& part : mod.parts) files += part.enabled ? part.files : 0;
        ImGui::Indent();
        ImGui::TextDisabled("%s, %zu files", mod.source.c_str(), files);
        ImGui::Unindent();
        ImGui::Indent();
        ImGui::BeginDisabled(!mod.enabled);
        if (mod.parts.empty()) ImGui::TextDisabled("It changes no file of this game.");
        if (mod.parts.size() > 1) {
            for (size_t p = 0; p < mod.parts.size(); ++p) {
                const auto& part = mod.parts[p];
                ImGui::PushID(int(p));
                bool partOn = part.enabled;
                if (wrappedCheckbox("part", part.label, &partOn)) mods::setPartEnabled(mod.name, part.key, partOn);
                ImGui::PopID();
            }
        } else if (mod.parts.size() == 1) {
            wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), mod.parts[0].label);
        }
        ImGui::EndDisabled();
        if (!mod.note.empty()) wrappedText(kGold, mod.note);
        ImGui::Unindent();
        ImGui::Spacing();
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    const ImVec4 dim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    if (!list.empty()) wrappedText(dim, "When two mods change the same file, the one lower in the list wins.");
    wrappedText(dim, "Texture packs: Esc > Graphics. Guide: docs/MODDING.md.");

    if (ImGui::BeginPopupModal("Restart for mods?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::Text("Restart Tenchu Z now?");
        ImGui::TextDisabled("Progress since your last save is lost.");
        ImGui::Spacing();
        if (ImGui::Button("Restart")) {
            saveSettings();
            if (update::restart()) ExitProcess(0);
        }
        ImGui::SameLine();
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    return changed;
}

// Extras: changes the game was not made for. Play as puts one of the game's own characters
// (CHAR.bin) on the player's skeleton (kernel/play_as.h).
bool drawExtras(Settings& st) {
    namespace update = tz::host::update;
    namespace playas = tz::playas;
    bool changed = false, playAsChanged = false;
    ImGui::TextWrapped("Extras change the game in ways it was not made for.");
    ImGui::Spacing();
    ImGui::TextColored(kGold, "Enemies");
    focusFirstOption();
    changed |= ImGui::Checkbox("Knocked-out enemies stay down", &st.enemiesStayKnockedOut);
    wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                "Only another enemy wakes them. Off: as in the original, they also wake on their own after about "
                "three minutes, or when you stand on them. Multiplayer always plays as the original.");
    ImGui::Spacing();
    ImGui::TextColored(kGold, "Your ninja");
    changed |= ImGui::Checkbox("Hang from ceilings with no time limit", &st.ceilingNoTimeLimit);
    wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                "Needs the Ceiling skill. Off: as in the original, your ninja lets go after 10, 30 or 90 seconds "
                "(Ceiling 1, 2, 3). Multiplayer always plays as the original.");
    ImGui::Spacing();
    ImGui::TextColored(kGold, "Blood");
    changed |= ImGui::Checkbox("Enhanced blood", &st.enhancedBlood);
    wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                "More and redder blood, and pools that stay as long as the bodies. Off: the original.");
    changed |= ImGui::Checkbox("Blood splatter", &st.bloodSplatter);
    wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                "Hits and kills leave splatters on walls and on the ground. Off: the original, which has none.");
    changed |= ImGui::Checkbox("Bloody footprints", &st.bloodyFootprints);
    wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                "Your ninja leaves footprints for some steps after walking through blood. They fade within 20 seconds.");
    changed |= ImGui::Checkbox("Bloody sword", &st.bloodySword);
    wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                "A killing blow leaves blood on the blade, and the swing that ends the move throws it off. "
                "Off: the original, where the blade stays clean.");
    changed |= ImGui::SliderInt("Combat camera shake", &st.combatShake, 0, 100, st.combatShake ? "%d%%" : "Off");
    wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                "The camera shakes when a fight lands a hit. Only the picture moves. Off: the original, which has none.");
    changed |= ImGui::SliderInt("Impact focus", &st.impactFocus, 0, 100, st.impactFocus ? "%d%%" : "Off");
    wrappedText(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                "The picture pulls towards your ninja for a moment when a fight lands a hit. The game does not slow down. "
                "Off: the original, which has none.");
    ImGui::Spacing();
    ImGui::TextColored(kGold, "Play as");
    ImGui::TextWrapped("Replaces your ninja's model with one of the game's own characters. It moves with your "
                       "ninja's animations and keeps your sword.");
    wrappedText(kCrimson, "Experimental: playing as another character (an NPC) might have glitches.");
    const std::string current = st.playAs;
    std::string preview = "Your ninja (off)";
    for (const auto& c : playas::characters())
        if (c.id == current) preview = c.label;
    ImGui::SetNextItemWidth((std::min)(ImGui::GetContentRegionAvail().x, 22 * ImGui::GetFontSize()));
    if (ImGui::BeginCombo("##playas", preview.c_str())) {
        if (ImGui::Selectable("Your ninja (off)", current.empty())) {
            st.playAs.clear();
            changed = playAsChanged = true;
        }
        for (const auto& c : playas::characters()) {
            ImGui::PushID(c.id.c_str());
            if (ImGui::Selectable(c.label.c_str(), c.id == current)) {
                st.playAs = c.id;
                changed = playAsChanged = true;
            }
            if (c.id == current) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (playAsChanged) playas::prepare();
    const auto status = playas::status();
    if (!st.playAs.empty() && !status.message.empty())
        wrappedText(status.failed ? kCrimson : kGold, status.message);
    const ImVec4 dim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    if (playas::restartNeeded()) {
        wrappedText(kGold, "Restart the game to apply: your ninja's model is loaded once per session.");
        if (ImGui::Button("Restart now")) ImGui::OpenPopup("Restart for Play as?");
    }
    wrappedText(dim, "The game loads your ninja's model once, when a save is loaded: choose before that, or "
                     "restart the game afterwards. Your own outfit returns when you switch it off.");
    wrappedText(dim, "Only characters built on your ninja's own skeleton are listed. Other ninjas in multiplayer "
                     "also look like this character on your screen.");
    if (ImGui::BeginPopupModal("Restart for Play as?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::Text("Restart Tenchu Z now?");
        ImGui::TextDisabled("Progress since your last save is lost.");
        ImGui::Spacing();
        if (ImGui::Button("Restart")) {
            saveSettings();
            if (update::restart()) ExitProcess(0);
        }
        ImGui::SameLine();
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    return changed;
}

// Update: this version, the latest GitHub release, and installing it (update_check.h).
bool drawUpdate(Settings& st) {
    namespace update = tz::host::update;
    bool changed = false;
    const update::Release release = update::checkStatus();
    const update::Install install = update::installStatus();
    const ImVec4 kGreen(0.4f, 0.9f, 0.5f, 1);
    ImGui::Text("This version: %s", update::version());
    ImGui::Spacing();
    if (update::launcherManaged()) {
        ImGui::TextWrapped("RecompLauncher keeps the game up to date: new releases are installed from there.");
        return changed;
    }
    switch (release.state) {
    case update::Release::Idle: ImGui::TextDisabled("Not checked yet."); break;
    case update::Release::Checking: ImGui::Text("Checking GitHub for a new release..."); break;
    case update::Release::UpToDate: ImGui::TextColored(kGreen, "Up to date (latest release: %s).", release.latest.c_str()); break;
    case update::Release::NoReleases: ImGui::TextDisabled("No release has been published yet."); break;
    case update::Release::Failed: ImGui::TextColored(kCrimson, "Could not check: %s", release.error.c_str()); break;
    case update::Release::Available: ImGui::TextColored(kGold, "%s is available.", release.latest.c_str()); break;
    }
    ImGui::Spacing();
    const bool busy = install.state == update::Install::Downloading || install.state == update::Install::Verifying ||
                      install.state == update::Install::Extracting || install.state == update::Install::Installing;
    const bool done = install.state == update::Install::Done;
    // One action button whose label follows the state (one ID, so the controller's highlight
    // stays on it from "Download and install" to "Restart now").
    // canInstall probes the folder with a file: once per release found, not every frame.
    static std::string probedFor, why;
    static bool canInstall = false;
    const bool available = release.state == update::Release::Available && !done;
    if (available && probedFor != release.latest) {
        canInstall = update::canInstall(release, why);
        probedFor = release.latest;
    }
    const bool installable = available && canInstall;
    if (available && !installable) ImGui::TextWrapped("It cannot be installed here (%s).", why.c_str());
    const std::string label = done          ? std::string("Restart now")
                              : installable ? "Download and install " + release.latest
                              : available   ? std::string("Open the release page")
                                            : std::string("Check now");
    const bool disabled = busy || release.state == update::Release::Checking;
    ImGui::BeginDisabled(disabled);
    if (!disabled) focusFirstOption();  // a disabled button cannot take the focus: the checkbox does
    if (ImGui::Button((label + "###update_action").c_str())) {
        if (done) {
            if (update::restart()) ExitProcess(0);
        } else if (installable) {
            update::installStart(release);
        } else if (available) {
            update::openPage(release.page);
        } else {
            update::checkStart();
        }
    }
    ImGui::EndDisabled();
    if (available && !busy) {
        ImGui::SameLine();
        if (ImGui::Button("Check again")) update::checkStart();
    }
    if (busy) {
        const char* step = install.state == update::Install::Downloading  ? "Downloading"
                           : install.state == update::Install::Verifying  ? "Checking the download"
                           : install.state == update::Install::Extracting ? "Unpacking"
                                                                          : "Installing";
        ImGui::Text("%s...", step);
        ImGui::ProgressBar(install.state == update::Install::Downloading ? install.fraction : 1.0f, ImVec2(-1, 0));
    }
    if (install.state == update::Install::Failed) ImGui::TextColored(kCrimson, "The update failed: %s", install.error.c_str());
    if (done) ImGui::TextColored(kGreen, "%s is installed. Restart to play it.", release.latest.c_str());
    ImGui::Spacing();
    ImGui::Separator();
    focusFirstOption();
    changed |= ImGui::Checkbox("Check for updates when the game starts", &st.updateCheck);
    if (!release.notes.empty() && release.state == update::Release::Available) {
        ImGui::Spacing();
        ImGui::TextDisabled("Release notes");
        ImGui::TextWrapped("%s", release.notes.c_str());
    }
    return changed;
}

void drawAbout() {
    ImGui::TextWrapped("Tenchu Z for PC: the Xbox 360 executable from your own disc, statically recompiled to "
                       "native code, with its graphics on Direct3D 11.");
    ImGui::Spacing();
    ImGui::TextWrapped("Settings: %s", settingsFilePath().c_str());
    ImGui::TextWrapped("Save: %s", tz::utf8(savePath()).c_str());
}

void drawMenu() {
    Settings& st = editableSettings();
    ImGuiIO& io = ImGui::GetIO();
    // Any controller button shows the navigation cursor: A only activates where it is
    // visible, and moving focus from code (SetKeyboardFocusHere) does not show it.
    if (g_padPressed) ImGui::SetNavCursorVisible(true);
    // LB/RB switch sections (the highlight follows); B (Backspace) returns to the list.
    if (g_padPressed & (kShoulderL | kShoulderR)) {
        g_section = (g_section + ((g_padPressed & kShoulderL) ? kSectionCount - 1 : 1)) % kSectionCount;
        g_focusTo = Focus::Sections;
    }
    const bool back = (g_padPressed & kB) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false);
    if (back && !g_popupOpen && !ImGui::IsAnyItemActive() && g_capture < 0) g_focusTo = Focus::Sections;

    // Laid out as Recomp Hub: the paused game under a scrim, the logo at the top left, a column
    // with Resume and the sections, the page in a card, the prompt bar at the bottom.
    using namespace menu_look;
    const float u = io.DisplaySize.y / 800.0f;  // the launcher's unit
    const ImVec2 screen = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(screen, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool shown = ImGui::Begin("##settings", nullptr,
                                    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (!shown) {
        ImGui::End();
        return;
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilledMultiColor(ImVec2(0, 0), screen, ImGui::GetColorU32(rgb(kBg, 0.62f)), ImGui::GetColorU32(rgb(kBg, 0.80f)),
                                  ImGui::GetColorU32(rgb(kBg, 0.94f)), ImGui::GetColorU32(rgb(kBg, 0.90f)));
    const float margin = 56 * u;
    const float promptHeight = 56 * u;
    // Header: the disc's logo (or the name in the game's letters) and what this menu is.
    float y = margin * 0.55f;
    const float logoHeight = 64 * u;
    if (g_logo) {
        draw->AddImage(ImTextureID(g_logo), ImVec2(margin, y), ImVec2(margin + logoHeight * g_logoAspect, y + logoHeight));
        y += logoHeight + 6 * u;
    } else {
        ImGui::SetCursorScreenPos(ImVec2(margin, y));
        ImGui::PushFont(g_fontTitle);
        ImGui::TextUnformatted("Tenchu Z");
        ImGui::PopFont();
        y = ImGui::GetCursorScreenPos().y;
    }
    ImGui::SetCursorScreenPos(ImVec2(margin, y));
    ImGui::TextDisabled(net::enabled() ? "Recomp Settings  -  game running (System Link)" : "Recomp Settings  -  game paused");
    const float top = ImGui::GetCursorScreenPos().y + 14 * u;
    const float bottom = screen.y - promptHeight - 8 * u;
    const float columnWidth = std::clamp(screen.x * 0.24f, 240 * u, 400 * u);
    bool changed = false;
    const ImGuiStyle& style = ImGui::GetStyle();
    const bool launcher = launcher_link::available();  // back to Recomp Hub, also when it was skipped
    static bool launcherFailed = false;

    // The column: Resume (the main action, in the accent), the sections, then Launcher and Quit.
    // Both panes take part in the window's navigation, so the pad reaches everything.
    ImGui::SetCursorScreenPos(ImVec2(margin, top));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##sections", ImVec2(columnWidth, bottom - top), ImGuiChildFlags_NavFlattened);
    ImGui::PopStyleColor();
    {
        ImGui::PushStyleColor(ImGuiCol_Button, rgb(kAccent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(kAccentFocus));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(kAccentFocus));
        ImGui::PushStyleColor(ImGuiCol_Text, rgb(kOnAccent));
        ImGui::PushFont(g_fontTitle);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 26 * u);  // a pill, as the launcher's Play
        if (ImGui::Button("Resume", ImVec2(-1, 52 * u))) setOpen(false);
        ImGui::PopStyleVar();
        ImGui::PopFont();
        ImGui::PopStyleColor(4);
    }
    ImGui::Dummy(ImVec2(0, 6 * u));
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));  // drawn below, rounded
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x, 4 * u));
    // Lower entries rather than Quit out of sight below the column.
    const float under = 6 * u + 4 * u + (launcher ? 2.0f : 1.0f) * (ImGui::GetFrameHeight() + style.ItemSpacing.y);
    const float fitting = (ImGui::GetContentRegionAvail().y - under) / float(kSectionCount) - 4 * u;
    const float entryHeight = std::clamp(fitting, ImGui::GetTextLineHeight() * 1.05f, ImGui::GetTextLineHeight() * 1.5f);
    const float entryWidth = ImGui::GetContentRegionAvail().x;  // beside the scroll bar, if there is one
    // Fills go under the entries' words: channel 0 for the fills, 1 for the entries.
    ImDrawList* column = ImGui::GetWindowDrawList();
    column->ChannelsSplit(2);
    for (int i = 0; i < kSectionCount; ++i) {
        column->ChannelsSetCurrent(1);
        const bool selected = g_section == i;
        if (selected && g_focusTo == Focus::Sections) {
            ImGui::SetKeyboardFocusHere();
            g_focusTo = Focus::None;
        }
        // The launcher's menu entries: rounded buttons, the chosen one lighter with an accent
        // border, the one in focus outlined in white.
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(at.x + 18 * u, at.y));
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? rgb(kText) : rgb(kMuted));
        if (ImGui::Selectable(kSectionNames[i], selected, 0, ImVec2(entryWidth - 18 * u, entryHeight))) {
            g_section = i;
            g_focusTo = Focus::Content;
        }
        ImGui::PopStyleColor();
        const bool outlined = ImGui::IsItemFocused() && io.NavVisible;
        const bool lit = outlined || ImGui::IsItemHovered();
        const ImVec2 end(at.x + entryWidth, at.y + entryHeight);
        const float round = (std::min)(16 * u, entryHeight * 0.5f);
        column->ChannelsSetCurrent(0);
        column->AddRectFilled(at, end, ImGui::GetColorU32(selected || lit ? rgb(kFocusSurface) : rgb(kSurface, 0.92f)), round);
        const float line = outlined ? 2.5f * u : (std::max)(1.0f, 1.2f * u);
        column->AddRect(ImVec2(at.x + line * 0.5f, at.y + line * 0.5f), ImVec2(end.x - line * 0.5f, end.y - line * 0.5f),
                        ImGui::GetColorU32(outlined ? rgb(0xFFFFFF) : selected ? rgb(kAccent) : rgb(kBorder)), round, 0, line);
    }
    column->ChannelsMerge();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
    ImGui::Dummy(ImVec2(0, 6 * u));
    if (launcher) {
        if (ImGui::Button("Open Launcher", ImVec2(-1, 0))) {
            launcherFailed = false;
            ImGui::OpenPopup("Launcher?");
        }
    }
    if (ImGui::Button("Quit game", ImVec2(-1, 0))) ImGui::OpenPopup("Quit?");
    auto width = [&](const char* text) { return ImGui::CalcTextSize(text).x + style.FramePadding.x * 2; };
    if (ImGui::BeginPopupModal("Launcher?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::Text(launcherFailed ? "The launcher could not be opened." : "Close the game and open the launcher?");
        ImGui::TextDisabled("Progress since your last save is lost.");
        ImGui::Spacing();
        if (ImGui::Button("Open Launcher")) {
            saveSettings();
            if (launcher_link::open()) ExitProcess(0);
            launcherFailed = true;
        }
        ImGui::SameLine();
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Cancel", ImVec2(width("Cancel") * 1.6f, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopupModal("Quit?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::Text("Quit Tenchu Z?");
        ImGui::TextDisabled("Progress since your last save is lost.");
        ImGui::Spacing();
        if (ImGui::Button("Quit", ImVec2(width("Cancel") * 1.6f, 0))) ExitProcess(0);
        ImGui::SameLine();
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Cancel", ImVec2(width("Cancel") * 1.6f, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    g_popupOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    ImGui::EndChild();

    // The page: a card with the section's heading and what it is about.
    static const char* const kSectionHints[kSectionCount] = {
        "Window, frame rate, picture shape and the HUD.",
        "Effects of the 3D scene. The HUD and menus are not affected.",
        "New surfaces and wet ground on top of the game's own. All off: the original.",
        "New night skies, rain, snow and storms. For the picture and the sound only.",
        "Exposure, colors, haze and the light of lanterns.",
        "Volume and speakers.",
        "Language, updates and the game's own behaviour.",
        "System Link over LAN, VPN or Steam.",
        "Controller and keyboard buttons, sticks, vibration.",
        "Mission Select for every mission.",
        "Help for a tough mission. Off in multiplayer.",
        "Texture packs and file mods.",
        "Knocked-out enemies, ceilings, blood and playing as another character.",
        "Newer versions of the port.",
        "Version, credits and licences."};
    const float cardX = margin + columnWidth + 36 * u;
    const ImVec2 cardEnd(screen.x - margin, bottom);
    const float cardRound = style.ChildRounding, inset = 14 * u;
    draw->AddRectFilled(ImVec2(cardX, top), cardEnd, ImGui::GetColorU32(rgb(kSurface)), cardRound);
    draw->AddRect(ImVec2(cardX, top), cardEnd, ImGui::GetColorU32(rgb(kBorder)), cardRound);
    // The page scrolls inside the card, so its scroll bar stays clear of the round corners.
    ImGui::SetCursorScreenPos(ImVec2(cardX, top + inset));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(32 * u, 12 * u));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##content", ImVec2(cardEnd.x - cardX - 8 * u, bottom - top - inset * 2),
                      ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::PushFont(g_fontTitle);
    ImGui::TextUnformatted(kSectionNames[g_section]);
    ImGui::PopFont();
    ImGui::TextDisabled("%s", kSectionHints[g_section]);
    ImGui::Dummy(ImVec2(0, 8 * u));
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
    switch (g_section) {
    case kDisplay: changed |= drawDisplay(st); break;
    case kGraphics: changed |= drawGraphics(st); break;
    case kRemastered: changed |= drawRemastered(st); break;
    case kWeather: changed |= drawWeather(st); break;
    case kColor: changed |= drawColor(st); break;
    case kAudio: changed |= drawAudio(st); break;
    case kGame: changed |= drawGame(st); break;
    case kMultiplayer: changed |= drawMultiplayer(st); break;
    case kControls: changed |= drawControls(st); break;
    case kMissions: drawMissions(); break;
    case kCheats: drawCheats(); break;
    case kMods: changed |= drawMods(st); break;
    case kExtras: changed |= drawExtras(st); break;
    case kUpdate: changed |= drawUpdate(st); break;
    case kAbout: drawAbout(); break;
    }
    ImGui::PopItemWidth();
    net::presence::setFast(g_section == kMultiplayer);  // the player list refreshes faster while shown
    if (g_focusTo == Focus::Content) g_focusTo = Focus::None;  // a page without controls (About)
    g_popupOpen = g_popupOpen || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    ImGui::EndChild();

    // The prompt bar: key caps as the launcher draws them, the version on the right.
    draw = ImGui::GetWindowDrawList();
    float x = margin;
    const float capY = screen.y - promptHeight * 0.5f;
    auto prompt = [&](const char* cap, const char* action) {
        const ImVec2 capText = ImGui::CalcTextSize(cap);
        const ImVec2 pad(9 * u, 5 * u);
        const ImVec2 a(x, capY - capText.y * 0.5f - pad.y), z(x + capText.x + pad.x * 2, capY + capText.y * 0.5f + pad.y);
        draw->AddRectFilled(a, z, ImGui::GetColorU32(rgb(kText)), 5 * u);
        draw->AddText(ImVec2(a.x + pad.x, a.y + pad.y), ImGui::GetColorU32(rgb(kOnAccent)), cap);
        draw->AddText(ImVec2(z.x + 8 * u, capY - capText.y * 0.5f), ImGui::GetColorU32(rgb(kText)), action);
        x = z.x + 8 * u + ImGui::CalcTextSize(action).x + 30 * u;
    };
    prompt("A", "Select");
    prompt("B", "Back");
    prompt("LB / RB", "Section");
    prompt("Esc", "Close");
    char footer[96];
    std::snprintf(footer, sizeof(footer), "Tenchu Z Recomp %s", update::version());
    const ImVec2 footerSize = ImGui::CalcTextSize(footer);
    // The launcher's two links on the right; a narrow window shortens Discord's label, then both.
    const float gap = 10 * u, right = screen.x - margin;
    const bool shortDiscord = right - linkWidth(kCoffee.label, u) - gap - linkWidth(kDiscord.label, u) < x;
    const bool shortCoffee = shortDiscord && right - linkWidth(kCoffee.label, u) - gap - linkWidth(kDiscord.shortLabel, u) < x;
    const char* coffeeLabel = shortCoffee ? kCoffee.shortLabel : kCoffee.label;
    const char* discordLabel = shortDiscord ? kDiscord.shortLabel : kDiscord.label;
    const float coffee = right - linkWidth(coffeeLabel, u);
    const float discord = coffee - gap - linkWidth(discordLabel, u);
    drawLink(kDiscord, discordLabel, drawBubble, discord, capY, u);
    drawLink(kCoffee, coffeeLabel, drawMug, coffee, capY, u);
    g_popupOpen = g_popupOpen || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (discord - 24 * u - footerSize.x >= x)  // a narrow window has no room for the version
        draw->AddText(ImVec2(discord - 24 * u - footerSize.x, capY - footerSize.y * 0.5f), ImGui::GetColorU32(rgb(kMuted)), footer);
    ImGui::End();
    if (changed) saveSettings();
}

// A key or mouse button for the control waiting in g_capture (window thread).
void finishCapture(int virtualKey) {
    const int control = g_capture.exchange(-1);
    if (control < 0 || virtualKey == VK_ESCAPE) return;
    const std::string name = keyName(virtualKey);
    if (name.empty()) return;
    int count = 0;
    const char* const* controls = keyboardControls(count);
    if (control >= count) return;
    {
        std::lock_guard lock(g_mutex);  // the menu reads the bindings on the other thread
        editableSettings().keys[controls[control]] = name;
    }
    reloadKeyBindings();
    saveSettings();
}

}  // namespace

bool isOpen() { return g_open; }
// Options > Recomp Settings > Display > Fullscreen: the same switch as the Display page's.
void requestFullscreen(bool on) {
    if (g_window) PostMessageW(g_window, kMessageFullscreen, on, 0);
}
// Options > Recomp Settings > Missions (host/recomp_options.cpp): the same unlock as the Missions page.
bool unlockAllMissions() {
    unlockMissions();
    return g_missionMessage.rfind("Done", 0) == 0;
}
void pickModZip() { pickModZipNow(); }
void openSection(int section) {
    if (section < 0 || section >= kSectionCount) {
        setOpen(false);
        return;
    }
    g_section = section;
    setOpen(true);
    g_focusTo = Focus::Content;
}
bool pausesGame() { return g_open && !net::enabled(); }
bool takePause() { return g_paused.exchange(false); }
uint32_t openings() { return g_openings; }
void notePauseEnded() { g_paused = true; }

bool filterGamePad(uint16_t& buttons) {
    static bool comboHeld = false;
    static ComboGate gate;
    // Back + Start on any pad's physical buttons (or the merged, mapped ones).
    bool combo = (buttons & (kBack | kStart)) == (kBack | kStart);
    for (uint32_t user = 0; user < 4 && !combo; ++user) {
        VirtualPad pad;
        if (gamepadRawState(user, pad)) combo = (pad.buttons & (kBack | kStart)) == (kBack | kStart);
    }
    if (combo && !comboHeld && !g_open) {
        g_comboLatched = true;
        setOpen(true);
    }
    comboHeld = combo;
    if (combo || ownsInput()) {
        gate = {};  // the half of the combo still held after closing is not replayed later
        return true;
    }
    buttons = gate.filter(buttons, false, GetTickCount64());
    // Hide HUD: the game's pause menu (Start) and mission map (Back) are drawn like the HUD.
    if ((buttons & (kBack | kStart)) && g_hudHidden) setHudHidden(false);
    return false;
}
bool hudHidden() { return g_hudHidden; }
void setHudHidden(bool hidden) {
    if (g_hudHidden.exchange(hidden) != hidden) g_hudNoteAt = int64_t(GetTickCount64());
}
bool ownsInput() { return g_open || g_holdInput; }

bool handleMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    g_window = window;
    if (message == kMessageMenu) {
        if (wParam) releaseMouse();  // free the cursor for the menu
        return true;
    }
    const bool keyDown = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    const bool repeat = keyDown && (lParam & (1 << 30));    // Esc opens the menu (and frees a captured mouse cursor with it).
    if (keyDown && wParam == VK_ESCAPE && !g_open) {
        if (!repeat) setOpen(true);
        return true;
    }
    if (keyDown && wParam == VK_F1 + 8 && !g_open) {  // F9: Hide HUD
        if (!repeat) setHudHidden(!g_hudHidden);
        return true;
    }
    if (!g_open) return false;
    // Rebinding: the next key or mouse button.
    if (g_capture >= 0) {
        int key = 0;
        if (keyDown && !repeat) key = int(wParam);
        else if (message == WM_LBUTTONDOWN) key = VK_LBUTTON;
        else if (message == WM_RBUTTONDOWN) key = VK_RBUTTON;
        else if (message == WM_MBUTTONDOWN) key = VK_MBUTTON;
        else if (message == WM_XBUTTONDOWN) key = GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
        if (key) {
            // A click on "Change" itself arrives first: only take a click after a short moment.
            static ULONGLONG armedAt = 0;
            static int armedFor = -1;
            if (armedFor != g_capture) {
                armedFor = g_capture;
                armedAt = GetTickCount64();
            }
            if (keyDown || GetTickCount64() - armedAt > 250) {
                finishCapture(key);
                armedFor = -1;
            }
            return true;
        }
    }
    if (keyDown && wParam == VK_ESCAPE && g_padCapture >= 0) {
        g_padCapture = -1;
        return true;
    }
    if (keyDown && wParam == VK_ESCAPE && !repeat && !g_popupOpen) {
        setOpen(false);
        return true;
    }
    if (g_initialized) {
        std::lock_guard lock(g_mutex);
#ifdef _WIN32
        ImGui_ImplWin32_WndProcHandler(window, message, wParam, lParam);
#else
        // The SDL event this message was translated from.
        if (const SDL_Event* event = platform::currentEvent()) ImGui_ImplSDL3_ProcessEvent(event);
#endif
    }
    // Keyboard and mouse belong to the menu while it is open.
    return (message >= WM_KEYFIRST && message <= WM_KEYLAST) || (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST);
}

void initialize(HWND window, ID3D11Device* device, ID3D11DeviceContext* context) {
    std::lock_guard lock(g_mutex);
    g_window = window;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    loadFonts();
    applyStyle();
#ifdef _WIN32
    ImGui_ImplWin32_Init(window);
#else
    ImGui_ImplSDL3_InitForD3D(static_cast<SDL_Window*>(window));
#ifndef _WIN32
    g_sdlWindow = static_cast<SDL_Window*>(window);
#endif
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);  // the menu reads pads itself
#endif
    ImGui_ImplDX11_Init(device, context);
    g_device = device;
    g_context = context;
    g_initialized = true;
}

void render(ID3D11RenderTargetView* target, float fps) {
    if (!g_initialized) return;
    pollPads();
    const bool showFps = settings().showFps;
    std::string noticeText;
    int64_t noticeAge = 0;
    bool notice = !g_open && net::presence::notice(noticeText, noticeAge) && noticeAge < kNoticeMs;
    // A short note when Hide HUD changes (gone after 2 s, so it stays out of screenshots).
    if (!g_open && !notice && g_hudNoteAt && int64_t(GetTickCount64()) - g_hudNoteAt < 2000) {
        noticeText = g_hudHidden ? "HUD hidden (F9 or Start shows it)" : "HUD shown";
        notice = true;
    }
    if (!g_open && !showFps && !notice) return;
    std::lock_guard lock(g_mutex);
    if (g_open) menu_look::start();  // the disc's logo and lettering, read once
    applyLook();
    ImGui_ImplDX11_NewFrame();
#ifdef _WIN32
    ImGui_ImplWin32_NewFrame();
#else
    ImGui_ImplSDL3_NewFrame();
#endif
    // The fonts are rasterized at kFontPx: scale them to the launcher's text, 22 units (a unit is
    // 1/800 of the window's height).
    ImGuiIO& io = ImGui::GetIO();
    float px = 22.0f * io.DisplaySize.y / 800.0f;
    px = px < 15.0f ? 15.0f : px > 72.0f ? 72.0f : px;
    io.FontGlobalScale = px / (g_fontBody && g_fontBody->FontSize > 20 ? kFontPx : 13.0f);
    if (g_open) feedNavigation();
    applyRounding(io.DisplaySize.y / 800.0f);
    ImGui::NewFrame();
    if (showFps) drawFps(fps);
    if (notice) drawNotice(noticeText);
    if (g_open) drawMenu();
    ImGui::Render();
    g_context->OMSetRenderTargets(1, &target, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_padPressed = 0;
}

}  // namespace tz::host::overlay
