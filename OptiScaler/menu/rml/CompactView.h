#pragma once

#include "../ThemeColours.h"
#include "FullRules.h"

#include <imgui/imgui.h>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// The Compact view: a small panel drawn with RmlUi inside one ImGui window. Knows nothing about OptiScaler's settings:
// the menu (and tools/theme_preview) fills a State each frame and gets the player's changes back through Actions.
// Everything here runs on the thread that draws the menu.
namespace CompactView
{
enum class Tone
{
    Plain,
    Ok,
    Warn,
    Error
};

enum class More
{
    None,
    NeuralRendering,
    FrameGeneration,
    FpsLimit,
    Luts
};

struct State
{
    std::string realFps;
    std::string shownFps;
    bool generating = false;
    std::string notice; // under everything, so that it moves no control; empty for none

    bool nrOn = false;
    std::string nrTip; // help text with the toggle key
    std::string nrStatus;
    Tone nrTone = Tone::Plain;
    int runAt = 0; // 0 after Super Resolution, 1 before it, 2 finished picture
    bool runAtCan = true;
    std::string runAtTip; // what the three are, or why it cannot be changed
    std::string intensityTip;
    std::string resolutionLabel = "Model resolution";
    std::string resolutionTip;
    std::string presetLabel = "Preset";
    std::string presetTip;
    std::vector<std::string> presets;
    int preset = 0;
    int style = 0; // 0 Standard, 1 Natural, 2 Cinematic
    std::string styleLabel = "Style";
    std::string styleTip;
    float intensity = 1.0f;
    float resolution = 100.0f; // percent
    bool resolutionAuto = false;

    bool lutsOn = true;
    float lutStrength = 1.0f; // of all LUTs together
    std::string lutStrengthTip;
    std::string lutName; // the first LUT, or what is wrong
    std::string lutRest; // "+ 1 more"
    std::string lutTip;
    Tone lutTone = Tone::Plain;

    bool fgOn = false;
    bool fgCanSwitch = false;
    std::string fgTip; // what the switch does, or why it cannot be used
    std::string fgStatus;
    Tone fgTone = Tone::Plain;
    std::vector<int> multipliers; // empty: the output has none to pick here
    int multiplier = 0;
    std::string multiplierLabel = "Multiplier";

    float fpsLimit = 0.0f; // 0 = off
    std::string capLine;   // only what the numbers on top do not tell; empty for no line

    More more = More::None;
    std::string sideTitle; // the side panel's, while more is not None
    bool takeFocus = true; // false while another of the menu's windows wants the keys
};

// Sliders report once, when the mouse button or key is let go; intensity and LUT strength report while they move. Every
// action must be set.
struct Actions
{
    std::function<void(bool)> setNr;
    std::function<void(int)> setRunAt;
    std::function<void(int)> setPreset;
    std::function<void(int)> setStyle;
    std::function<void(float)> setIntensity;
    std::function<void(float)> setResolution;
    std::function<void(bool)> setLuts;
    std::function<void(float)> setLutStrength;
    std::function<void(bool)> setFg;
    std::function<void(int)> setMultiplier;
    std::function<void(float)> setFpsLimit;
    std::function<void(More)> toggleMore;
    std::function<void()> closeSide;
    std::function<void()> drawSide; // ImGui controls of the side panel, inside its own child window
    std::function<void()> resetIntensity;
    std::function<void()> resetResolution;
    std::function<void()> resetFpsLimit;
    std::function<void()> resetLutStrength;
    std::function<void()> fullMenu;
    std::function<void()> save;
    std::function<void()> close;
};

struct Look
{
    std::filesystem::path theme; // folder with theme.rcss; empty for the built-in Tech
    float scale = 1.0f;          // Menu Scale
    bool accent = false;         // accentColour is the player's accent; used as --accent by a theme with follow_accent
    ImU32 accentColour = 0;
    int colourMode = 0; // changes when mapColour does
    std::function<ImU32(ImU32)> mapColour;
};

struct Fonts
{
    const char* ui = nullptr; // ImGui compressed base85 data
    const char* mono = nullptr;
    const unsigned char* fallback = nullptr; // raw TTF for glyphs ui and mono lack (Chinese); kept by the caller
    size_t fallbackSize = 0;
};

// False when RmlUi could not start; the reason was logged and later calls answer false at once
bool Start(const Fonts& fonts, std::function<void(const std::string&)> log);

// Between ImGui::NewFrame and EndFrame. False: nothing drawn, show the full menu.
bool Draw(const State& state, const Actions& actions, const Look& look);

// For the full menu: loads the theme if it is not loaded (starting RmlUi if needed), notices saved changes and the
// accent, and gives the theme's colours. Draws nothing, and does not need the Compact view to be open. False when RmlUi
// or even Tech could not be loaded; ColoursFailure says why.
bool LoadColours(const Fonts& fonts, std::function<void(const std::string&)> log, const Look& look, ThemeColours& out);

// Of the look shown
ThemeColours Colours();

// Whether the look shown follows the menu's accent colour (the theme's follow_accent)
bool ThemeFollowsAccent();

// "<name>: <reason>. Showing the normal menu." for the last LoadColours that said false
const std::string& ColoursFailure();

// Size of the panel in pixels, without the side panel
ImVec2 Size();

// Read the theme's files again at the next Draw (a saved change is also noticed by itself, twice a second at most)
void ReloadTheme();

struct ThemeEntry
{
    std::string folder; // the name of the folder, what [Menu] CompactTheme holds
    std::string name;   // from its theme.ini
};

// The folders in `folder` that have a theme.ini, sorted by name, at most 64. Built-in Tech is not in the list.
std::vector<ThemeEntry> ListThemes(const std::filesystem::path& folder);

// What is wrong with the theme in use, empty when nothing is
const std::string& ThemeProblem();

// The themed full menu (D3D12, D3D11, Vulkan alike: ImGui draw lists only). Everything here is for one frame of the
// menu's main window and draws nothing of its own into the game. When any call says false the menu draws today's
// window; none of them throws.
using Part = FullRules::Part;
using States = FullRules::States;

struct FullFrame
{
    ImVec2 padding {}; // the window's padding: the frame's side inset (the larger of left and right), its bottom inset
    float top = 0.0f;  // where the content starts below the window's top edge
};

struct Rect
{
    ImVec2 min {}, max {};
};

// Before ImGui::Begin: makes the frame for a window of this size (full.rml) and tells what it leaves for the content.
// `title` is the product's name, `info` the rest of the window's title (the game). False: no frame this frame (RmlUi
// or the theme failed, the window is over 4096 px on a side, or the frame would eat more than 40 % of it); the reason
// is in FullReason and was logged once.
bool BeginFull(const Look& look, ImVec2 windowSize, const std::string& title, const std::string& info, FullFrame& out);

// After the page list, page and footer are laid out, in the main window's own draw list (the child windows draw above
// it; the footer's own items do not, so the caller puts them in a draw list channel above). Positions are screen
// pixels. False: it failed, and the frame is off from the next BeginFull on.
// `notice` is the line of header messages above the page list; an empty rectangle means there is none.
bool DrawFull(ImDrawList* list, ImVec2 windowPos, ImVec2 windowSize, const Rect& nav, const Rect& page,
              const Rect& foot, const Rect& notice = {});

// A page list row or a card header in the theme's shape, drawn into the current window's draw list over min..max.
// The look is the one of the last BeginFull or Draw. False: the caller draws ImGui's own look.
bool DrawPart(Part part, const std::string& label, const States& states, ImVec2 min, ImVec2 max);

// The controls of a page (checkbox, slider, button) in the theme's shapes. They are made from the Compact panel's own
// classes (parts.rml), as shapes only: the text of a control stays ImGui's. A stamp is kept for a control, its state,
// its size and the colour mode, so equal controls share one.
using Control = FullRules::Control;
using ControlStates = FullRules::ControlStates;

struct ControlShape
{
    ImVec2 size {};        // the shape's own size, px: a box as the theme makes it, a slider's width and height
    float barLeft = 0.0f;  // Bar: the handle's left edge at the start of the track, from the left of the sample;
                           // Select: where the arrow's room starts, from the left of the box
    float barWidth = 0.0f; // Bar: the handle's width, px; Select: the arrow's room (with its margins), px
    ImU32 text = 0;        // Button: the theme's text colour in this state, display-mapped; 0 when it has none
};

// The shape a control has in its normal state, for `want`: a button's size, a slider's track width (a box needs
// none). The stamp is made if there is none. False: the control cannot be themed this frame, draw ImGui's own.
bool ControlShapeOf(Control control, ImVec2 want, ControlShape& out);

// Draws the control into the current window's draw list with the shape's top left at `topLeft` (a Bar: with the
// sample's left edge there). `out` gets the shape of the state drawn. False: nothing was drawn, the caller draws the
// plain look; a state that cannot be made falls back to the normal one first.
bool DrawControl(Control control, const ControlStates& states, ImVec2 want, ImVec2 topLeft,
                 ControlShape* out = nullptr);

// Why the last BeginFull said false; empty after one that said true
const std::string& FullReason();

// Textures in use and in all (waiting to be freed too), and the stamps kept; for the preview and its numbers
int TexturesInUse();
int TexturesTotal();
int StampCount();
int ControlStampCount();

// For tests only: make something fail, to see that the menu shows today's window
enum class Failure
{
    None,
    Start, // RmlUi cannot start
    Frame  // the next DrawFull throws
};
void ForceFailure(Failure what);

// Call before ImGui::DestroyContext
void OnImGuiContextLost();
} // namespace CompactView
