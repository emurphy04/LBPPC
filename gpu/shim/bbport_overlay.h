// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: in-game settings menu (Dear ImGui), drawn by the presenter into the swapchain image
// after the game frame, at display resolution. Insert (keyboard) or L3+R3 (gamepad) opens it;
// while it is open the game gets no pad/keyboard input. Settings live in bbport_settings.h.

#pragma once

#include <string>
#include <vector>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

union SDL_Event;
struct SDL_Window;

namespace Vulkan {
class Instance;
}

namespace BbOverlay {

/// Present thread, once: the ImGui context and its Vulkan backend.
void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count);

/// Window thread, for every SDL event: true when the menu consumed it.
bool HandleEvent(const SDL_Event& event);
/// Turns SDL text input on while the menu edits a value or the on-screen keyboard is up (window thread, once per poll).
void UpdateTextInput(SDL_Window* window);

/// Whether anything is drawn this frame (menu open or FPS counter on).
bool Visible();

/// Present thread: draws into `view` (layout ColorAttachmentOptimal).
void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent);
/// Every presented image, generated frames included (FPS readout; BB_FPS_LOG=1 prints the rate
/// every 5 seconds).
void NotePresent();
/// lbppc: every frame the game itself finishes (its flip, GPU thread), for the graph of game frames.
void NoteGameFrame();

/// The menu is open or the on-screen keyboard is up: the game's input is held neutral. No lock (the pad thread asks it
/// under its own).
bool CapturesInput();
/// rexyness/LBPPC#11: the on-screen keyboard (osk_overlay.h) is up; and with no menu over it. Any thread, no lock.
bool KeyboardUp();
/// Any thread: the overlay is set up and draws (the keyboard needs it).
bool Ready();
bool KeyboardOnTop();
/// Window thread: a mouse event the Create-mode mouse must not see: the keyboard is up, or it is the release of the
/// click that closed it.
bool KeyboardHasMouse(const SDL_Event& event);

/// lbp3 (merge M-R6; the menu file, window.cpp): 1 opens the menu, 0 closes it, -1 toggles.
void SetMenuOpen(int open);
/// lbp3 (merge M-R6): selects a page on the next menu frame. M-R13: the seven pages ("frame_rate", "display",
/// "controls", "counter", "game", "capture", "about", a title or a number 0..6); the old pages' names ("picture",
/// "camera", "players", "trophies", "recording") open the page that now holds their rows. False: no such page.
bool ShowTab(const std::string& name);

/// lbp3 (merge M-R7): window thread, once per poll: the menu's button mapping wrote input.ini, reload it (as F8).
bool TakeInputReload();
/// lbp3 (merge M-R7; their ShowTrophy, lbp3gpu_trophy_notice): a trophy unlock notice in the corner for a few
/// seconds, queued after one still shown. icon: a PNG path or empty; grade 1 platinum .. 4 bronze, 0 unknown.
void ShowTrophy(const std::string& icon, const std::string& name, int grade);
/// lbppc: the same corner notice with a heading and a line of its own (local co-op: how to join). Any thread.
void ShowNotice(const std::string& title, const std::string& text);

/// lbp3 (merge M-R8; their BeginChoice / PollChoice, lbp3gpu_choice_*): any thread: shows a list to choose from
/// (the save list), each entry with a PNG picture (path, or empty). False while another list is open.
bool BeginChoice(const std::string& title, std::vector<std::string> items, std::vector<std::string> pictures,
                 int initial);
/// -1 while the list is open, -2 cancelled (Circle / Esc), else the chosen index (once; then -2 until the next list).
int PollChoice();
/// A list is being shown (the game's input is held neutral while it is).
bool ChoiceActive();

/// lbp3 (merge M-R8; their bug report toast): window thread, F12 / the About page's button: a report was asked for.
void RequestBugReport(const char* trigger);

/// Any thread: an amber banner at the top of the screen for ten seconds: `headline` in the
/// highlight colour, a bar filled to `used_fraction` (0..1; negative draws no bar) and `detail`
/// under it. Drawn by the present thread; replaces a banner still showing.
void Warn(const std::string& headline, const std::string& detail, float used_fraction);

/// Any thread: video memory in use, the limit it is compared against (0: no limit known), the
/// collector's pressure and critical marks (0: none) and what the card can still give this
/// process beyond that limit, all shown in the FPS counter. The collector calls it once per pass.
void SetVramUsage(u64 used_bytes, u64 limit_bytes, u64 pressure_bytes, u64 critical_bytes,
                  u64 card_free_bytes);

} // namespace BbOverlay
