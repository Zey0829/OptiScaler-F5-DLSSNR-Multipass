#include "CompactView.h"
#include "CompactRules.h"
#include "RmlRender.h"
#include "ThemeDecorators.h"
#include "ThemeFonts.h"
#include "ThemeRules.h"
#include "../ThemeStyle.h"
#include "../i18n_tr.h"

#include <imgui/imgui_internal.h>
#include <imgui/imgui_i18n.h>

#include <RmlUi/Core.h>
#include <RmlUi/Core/ElementText.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>

#include <Windows.h>

namespace
{
constexpr size_t kMaxThemeImage = 8u << 20;
constexpr size_t kMaxThemeOther = 256u << 10;

std::function<void(const std::string&)> logLine;
std::filesystem::path themeFolder; // where ReadThemeFile reads: the theme being loaded, else the one shown
std::string themeProblem;
std::string themeName = "Tech"; // of the theme being loaded, else the one shown
std::set<std::string> logged;   // since the theme was loaded

// A theme load changes nothing about the look that is shown until it has passed every check
bool trial = false;
std::string trialFatal, trialWarning;                   // the first of each, since the load began
std::map<std::string, std::string> trialText, goodText; // text files the load read, and those of the look shown
ThemeRules::Budget budget, goodBudget;
std::string failedName;               // of the theme the last failed load was for
std::string noLookName, noLookReason; // why no look at all is shown (not even Tech); empty while there is one
std::string coloursFailure;           // for LoadColours
unsigned loadNumber = 0;              // of the theme load that is running or ran last: part of every picture's path

// fatal: the theme cannot be used. Not fatal: a picture or font is missing, the theme stays without it.
void Note(bool fatal, const std::string& reason, bool log = true)
{
    if (trial)
    {
        std::string& first = fatal ? trialFatal : trialWarning;

        if (first.empty())
            first = reason;
    }
    else if (themeProblem.empty())
        themeProblem = themeName + ": " + reason; // a picture first drawn after the load

    if (log && logLine)
        logLine("Compact view theme " + themeName + ": " + reason);
}

// RmlUi's words about a picture or a font that did not load; anything about a style sheet is a fault
bool MinorMessage(const std::string& message)
{
    if (message.find(".rcss") != std::string::npos)
        return false;

    for (const char* word : { ".png", ".svg", "texture", "SVG", "image", "font face", "decorator element data" })
        if (message.find(word) != std::string::npos)
            return true;

    return false;
}

bool Resource(const char* name, std::string& data)
{
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&Resource), &module);
    const HRSRC found = FindResourceA(module, name, MAKEINTRESOURCEA(10)); // RT_RCDATA
    const HGLOBAL loaded = found != nullptr ? LoadResource(module, found) : nullptr;

    if (loaded == nullptr)
        return false;

    data.assign(static_cast<const char*>(LockResource(loaded)), SizeofResource(module, found));
    return true;
}

bool Refuse(ThemeRules::Kind kind, const std::string& reason)
{
    Note(kind == ThemeRules::Kind::Rcss || kind == ThemeRules::Kind::Ini, reason);
    return false;
}

// Themes come from strangers: a path only ever leads to a file inside the theme's own folder, and what is in the
// file is checked (ThemeRules.h) before RmlUi or the SVG code sees it
bool ReadThemeFile(std::string path, std::string& data)
{
    path.erase(0, std::min(path.find_first_not_of('/'), path.size()));

    if (path == "builtin/reset.svg")
        return Resource("COMPACT_RESET", data);

    if (path == "builtin/arrow.svg")
        return Resource("COMPACT_ARROW", data);

    if (path == "builtin/close.svg")
        return Resource("COMPACT_CLOSE", data);

    if (path == "builtin/forward.svg")
        return Resource("COMPACT_FORWARD", data);

    const auto inside = CompactRules::ThemePath(path);

    if (themeFolder.empty() || !inside)
        return false;

    using ThemeRules::Kind;
    const Kind kind = ThemeRules::KindOf(*inside);
    const bool text = kind == Kind::Ini || kind == Kind::Rcss || kind == Kind::Svg;

    // Between loads the look that is shown reads its own copy: a file saved half-way changes nothing on screen
    if (!trial && text)
    {
        if (const auto copy = goodText.find(*inside); copy != goodText.end())
        {
            data = copy->second;
            return true;
        }
    }

    // 0 for text that is not UTF-8; std::filesystem would throw on it
    std::wstring name(inside->size(), L'\0');
    name.resize(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, inside->data(), static_cast<int>(inside->size()),
                                    name.data(), static_cast<int>(name.size())));

    if (name.empty())
        return false;

    std::error_code error;
    const auto root = std::filesystem::canonical(themeFolder, error);

    if (error)
        return false;

    const auto file = std::filesystem::canonical(root / name, error);

    // Links are followed by canonical, so one that leads out of the folder fails here
    if (error || std::mismatch(root.begin(), root.end(), file.begin(), file.end()).first != root.end() ||
        !std::filesystem::is_regular_file(file, error))
        return false;

    const auto size = std::filesystem::file_size(file, error);
    const size_t limit = kind == Kind::Png    ? kMaxThemeImage
                         : kind == Kind::Ini  ? ThemeRules::kMaxIni
                         : kind == Kind::Rcss ? ThemeRules::kMaxRcss
                         : kind == Kind::Svg  ? ThemeRules::kMaxSvg
                         : kind == Kind::Font ? ThemeRules::kMaxFont
                                              : kMaxThemeOther;

    if (error)
        return false;

    if (size > limit)
        return Refuse(kind, *inside + ": larger than " + std::to_string(limit >> 10) + " KB");

    if (const std::string over = budget.Add(*inside, static_cast<size_t>(size)); !over.empty())
        return Refuse(kind, over);

    std::ifstream stream(file, std::ios::binary);
    data.resize(static_cast<size_t>(size));
    stream.read(data.data(), static_cast<std::streamsize>(size));

    if (static_cast<size_t>(stream.gcount()) != data.size())
        return false;

    std::string cleaned; // RmlUi reads the style sheet as it was checked, without its comments
    const std::string bad = kind == Kind::Rcss   ? ThemeRules::CheckRcss(data, *inside, &cleaned)
                            : kind == Kind::Svg  ? ThemeRules::CheckSvg(data, *inside)
                            : kind == Kind::Font ? ThemeRules::CheckFont(data, *inside)
                                                 : std::string();

    if (!bad.empty())
    {
        data.clear();
        return Refuse(kind, bad);
    }

    if (kind == Kind::Rcss)
        data = std::move(cleaned);

    if (text)
        (trial ? trialText : goodText)[*inside] = data;

    return true;
}

class Files final : public Rml::FileInterface
{
    struct File
    {
        std::string data;
        size_t at = 0;
    };

    static File& Get(Rml::FileHandle handle) { return *reinterpret_cast<File*>(handle); }

  public:
    Rml::FileHandle Open(const Rml::String& path) override
    {
        auto file = std::make_unique<File>();
        return ReadThemeFile(path, file->data) ? reinterpret_cast<Rml::FileHandle>(file.release()) : 0;
    }

    void Close(Rml::FileHandle handle) override { delete reinterpret_cast<File*>(handle); }

    size_t Read(void* buffer, size_t size, Rml::FileHandle handle) override
    {
        File& file = Get(handle);
        size = std::min(size, file.data.size() - file.at);
        std::memcpy(buffer, file.data.data() + file.at, size);
        file.at += size;
        return size;
    }

    bool Seek(Rml::FileHandle handle, long offset, int origin) override
    {
        File& file = Get(handle);
        const size_t from = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? file.at : file.data.size();
        const long long to = static_cast<long long>(from) + offset;

        if (to < 0 || to > static_cast<long long>(file.data.size()))
            return false;

        file.at = static_cast<size_t>(to);
        return true;
    }

    size_t Tell(Rml::FileHandle handle) override { return Get(handle).at; }
};

class System final : public Rml::SystemInterface
{
  public:
    double GetElapsedTime() override
    {
        static const auto start = std::chrono::steady_clock::now();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }

    // Every theme file path gets the number of the load that asked for it (CompactRules::WithLoadNumber)
    void JoinPath(Rml::String& translated, const Rml::String& document, const Rml::String& path) override
    {
        Rml::SystemInterface::JoinPath(translated, document, path);
        translated = CompactRules::WithLoadNumber(std::move(translated), loadNumber);
    }

    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override
    {
        if (type > Rml::Log::LT_WARNING)
            return true;

        // Some problems come back every frame
        if (logged.size() >= 50 || !logged.insert(message).second)
            return true;

        // The first problem is the one to fix; the rest usually follow from it
        Note(!MinorMessage(message), message, false);

        if (logLine)
            logLine("RmlUi: " + message);

        return true; // never break into a debugger
    }
};

// What the panel shows, bound to panel.rml
struct Model
{
    Rml::String realFps, shownFps, notice, nrTip, nrStatus, intensityTip, resolutionLabel, resolutionTip,
        multiplierLabel, sideTitle, fgTip, presetLabel, presetTip, fgStatus, limitText, capLine, runAtTip, lutName,
        lutRest, lutTip, lutStrengthTip, styleLabel, styleTip;
    bool generating = false, nrOn = false, resolutionAuto = false, fgOn = false, fgCanSwitch = false, runAtCan = true,
         lutsOn = false;
    int nrTone = 0, fgTone = 0, preset = 0, multiplier = 0, more = 0, runAt = 0, lutTone = 0, style = 0;
    float lutStrength = 1.0f, intensity = 1.0f, resolution = 100.0f, limit = 0.0f, limitMax = 200.0f;
    Rml::Vector<Rml::String> presets;
    Rml::Vector<int> multipliers;
};

// A control's stamp (checkbox, slider part, button) and what the theme says of its shape
struct ControlStamp
{
    RmlRender::Capture capture;
    ImVec2 origin {}; // where the shape starts in the capture; the replay puts this at the wanted top left
    CompactView::ControlShape shape;
};

struct View
{
    System system;
    Files files;
    RmlRender render { [](const std::string& path, std::string& data) { return ReadThemeFile(path, data); } };
    std::vector<Rml::byte> fonts[2];
    Rml::Context* context = nullptr;
    Rml::ElementDocument* document = nullptr;
    Rml::ElementDocument* side = nullptr; // the More page's frame
    // The full menu: its window (full.rml) in a context of its own, and the one-part document (parts.rml) the page
    // list rows and card headers are drawn from, in another. Both at Menu Scale.
    Rml::Context* fullContext = nullptr;
    Rml::Context* partsContext = nullptr;
    Rml::ElementDocument* full = nullptr;
    Rml::ElementDocument* parts = nullptr;
    bool broken = false; // a call failed in the middle of the Compact view: nothing is drawn until a theme is loaded
    bool fullBroken = false; // a call failed in the middle: no frame until the theme is loaded again
    bool fullOn = false;     // BeginFull gave a frame this frame
    float fullScale = 0.0f;
    std::string fullTitle, fullInfo;
    CompactView::Look look; // of the last BeginFull or Draw, for the stamps
    FullRules::StampCache<RmlRender::Capture> stamps;
    FullRules::StampCache<ControlStamp> controls;
    // The stamps a page asked for lately, by a number instead of a name: a page asks 100 times a frame. Good while the
    // cache has freed nothing and the generation is the same, and the pictures are looked at once per ImGui frame.
    struct Hot
    {
        uint64_t id = 0;
        ControlStamp* stamp = nullptr;
        unsigned rev = 0;        // the cache's Erasures() when the slot was filled
        unsigned generation = 0; // StampGeneration() then
        int frame = -1;
    };
    Hot hot[256];
    std::set<std::string> failedControls; // keys of control stamps that could not be made, for the epoch below
    unsigned failedEpoch = 0;
    unsigned epoch = 1; // changes with everything that makes the stamps stale but is not a texture
    Rml::DataModelHandle handle;
    Model model;
    Model sent; // values last taken from State, to tell the player's changes from everyone else's
    const CompactView::Actions* actions = nullptr;
    std::filesystem::path shownTheme;  // the folder asked for
    std::filesystem::path loadedTheme; // the folder the documents came from; empty for Tech (also after a fallback)
    std::string shownName = "Tech";
    uint64_t stamp = 0; // of the theme folder's files, to see a saved change
    std::chrono::steady_clock::time_point looked;
    bool followAccent = true; // the theme's follow_accent
    ImU32 shownAccent = 0;
    ThemeColours colours; // of the look shown, read again after a load or an accent change
    bool coloursStale = true;
    bool reload = true;
    bool placed = false;
    bool dragging = false;
    bool pressed = false;
    bool edited = false;    // the player used the panel since the last GiveBack
    bool byKey = false;     // the action now running came from a key or the gamepad
    bool enterSide = false; // the side panel was opened that way: the keys go on in it
    float scale = 0.0f;
    float tallest = 0.0f; // the panel's largest height so far, at scale 1
    ImVec2 position {}, size {};
    ImVec2 origin {}; // screen position of the RmlUi context's corner
};

View* view = nullptr; // never freed: RmlUi must not clean up while the game's process ends
bool startFailed = false;
CompactView::Failure forced = CompactView::Failure::None;
std::string fullReason; // why the last BeginFull gave no frame

void SetPixels(Rml::Element* element, Rml::PropertyId id, float value);

template <class T> void Set(const char* name, T& shown, const T& value)
{
    if (shown == value)
        return;

    shown = value;
    view->handle.DirtyVariable(name);
}

bool LoadFont(const char* compressed, std::vector<Rml::byte>& data, const char* family, bool fallback)
{
    // ImGui unpacks the font; the atlas is only a way to get at the result
    ImFontAtlas atlas;
    ImFontConfig config;
    atlas.AddFontFromMemoryCompressedBase85TTF(compressed, 13.0f, &config);

    if (atlas.Sources.empty())
        return false;

    const auto* bytes = static_cast<const Rml::byte*>(atlas.Sources[0].FontData);
    data.assign(bytes, bytes + atlas.Sources[0].FontDataSize);
    return Rml::LoadFontFace({ data.data(), data.size() }, family, Rml::Style::FontStyle::Normal,
                             Rml::Style::FontWeight::Normal, fallback);
}

// A raw TTF the caller keeps alive for the whole run: RmlUi reads the face from these bytes. Loaded as a fallback
// face only, so it never replaces `ui` or `mono`; it answers for the glyphs they do not have (the Chinese labels)
bool LoadFallbackFont(const CompactView::Fonts& fonts)
{
    if (fonts.fallback == nullptr || fonts.fallbackSize == 0)
        return true;

    return Rml::LoadFontFace({ fonts.fallback, fonts.fallbackSize }, "zh-fallback", Rml::Style::FontStyle::Normal,
                             Rml::Style::FontWeight::Normal, true);
}

bool BindModel()
{
    Rml::DataModelConstructor c = view->context->CreateDataModel("panel");

    if (!c)
        return false;

    Model& m = view->model;
    c.RegisterArray<Rml::Vector<Rml::String>>();
    c.RegisterArray<Rml::Vector<int>>();
    c.Bind("real_fps", &m.realFps);
    c.Bind("shown_fps", &m.shownFps);
    c.Bind("generating", &m.generating);
    c.Bind("notice", &m.notice);
    c.Bind("nr_on", &m.nrOn);
    c.Bind("nr_tip", &m.nrTip);
    c.Bind("nr_status", &m.nrStatus);
    c.Bind("intensity_tip", &m.intensityTip);
    c.Bind("resolution_label", &m.resolutionLabel);
    c.Bind("resolution_tip", &m.resolutionTip);
    c.Bind("multiplier_label", &m.multiplierLabel);
    c.Bind("fg_tip", &m.fgTip);
    c.Bind("fps_limit_max", &m.limitMax);
    c.Bind("side_title", &m.sideTitle);
    c.Bind("nr_tone", &m.nrTone);
    c.Bind("preset_label", &m.presetLabel);
    c.Bind("preset_tip", &m.presetTip);
    c.Bind("presets", &m.presets);
    c.Bind("preset", &m.preset);
    c.Bind("intensity", &m.intensity);
    c.Bind("resolution", &m.resolution);
    c.Bind("resolution_auto", &m.resolutionAuto);
    c.Bind("fg_on", &m.fgOn);
    c.Bind("fg_can_switch", &m.fgCanSwitch);
    c.Bind("fg_status", &m.fgStatus);
    c.Bind("fg_tone", &m.fgTone);
    c.Bind("multipliers", &m.multipliers);
    c.Bind("multiplier", &m.multiplier);
    c.Bind("fps_limit", &m.limit);
    c.Bind("fps_limit_text", &m.limitText);
    c.Bind("cap_line", &m.capLine);
    c.Bind("more", &m.more);
    c.Bind("style", &m.style);
    c.Bind("style_label", &m.styleLabel);
    c.Bind("style_tip", &m.styleTip);
    c.Bind("run_at", &m.runAt);
    c.Bind("run_at_can", &m.runAtCan);
    c.Bind("run_at_tip", &m.runAtTip);
    c.Bind("luts_on", &m.lutsOn);
    c.Bind("lut_strength", &m.lutStrength);
    c.Bind("lut_strength_tip", &m.lutStrengthTip);
    c.Bind("lut_name", &m.lutName);
    c.Bind("lut_rest", &m.lutRest);
    c.Bind("lut_tip", &m.lutTip);
    c.Bind("lut_tone", &m.lutTone);

    using CompactView::Actions;

    const auto on = [&c](const char* name, void (*act)(const Actions&, int))
    {
        c.BindEventCallback(name,
                            [act](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
                            {
                                if (view->actions != nullptr)
                                    act(*view->actions, arguments.empty() ? 0 : arguments[0].Get<int>());
                            });
    };

    on("toggle_nr", [](const Actions& a, int) { a.setNr(!view->model.nrOn); });
    on("pick_run_at",
       [](const Actions& a, int value)
       {
           if (view->model.runAtCan && value != view->model.runAt)
               a.setRunAt(value);
       });
    on("pick_style",
       [](const Actions& a, int value)
       {
           if (value != view->model.style)
               a.setStyle(value);
       });
    on("toggle_luts", [](const Actions& a, int) { a.setLuts(!view->model.lutsOn); });
    on("toggle_fg",
       [](const Actions& a, int)
       {
           if (view->model.fgCanSwitch)
               a.setFg(!view->model.fgOn);
       });
    on("pick_multiplier", [](const Actions& a, int value) { a.setMultiplier(value); });
    on("toggle_more",
       [](const Actions& a, int value)
       {
           view->enterSide = view->byKey;
           a.toggleMore(static_cast<CompactView::More>(value));
       });
    on("close_side", [](const Actions& a, int) { a.closeSide(); });
    on("reset",
       [](const Actions& a, int value)
       {
           (value == 0   ? a.resetIntensity
            : value == 1 ? a.resetResolution
            : value == 3 ? a.resetLutStrength
                         : a.resetFpsLimit)();
       });
    on("command", [](const Actions& a, int value) { (value == 0 ? a.fullMenu : value == 1 ? a.save : a.close)(); });

    view->handle = c.GetModelHandle();
    return true;
}

// One line of a composed text: translated on its own when it is still English. In the default
// en/auto mode this is a straight copy, so the English path allocates nothing for the lookup.
Rml::String TrLine(const std::string& line)
{
    if (line.empty() || !ImGuiI18n_Enabled() || HasCjkIdeograph(line))
        return Rml::String(line);

    return Rml::String(Tr(line.c_str()));
}

// Composed help text ("help line\nToggle key: X", a LUT name per line): a whole-text entry covers
// only the sample it was written from, so each line is looked up on its own.
Rml::String TrLines(const std::string& text)
{
    Rml::String out;
    size_t start = 0;

    while (true)
    {
        const size_t end = text.find('\n', start);
        out += TrLine(text.substr(start, end == std::string::npos ? std::string::npos : end - start));

        if (end == std::string::npos)
            break;

        out += '\n';
        start = end + 1;
    }

    return out;
}

// Strings the Compact view builds in C++ (status lines, "+ 1 more", preset names): look them up before
// they go into the model. Tr's pointer is only valid this frame, so copy into an Rml::String.
Rml::String TrText(const std::string& text)
{
    if (text.empty() || !ImGuiI18n_Enabled() || HasCjkIdeograph(text))
        return Rml::String(text);

    // A single line logs a miss as usual; only the whole-text probe of a multi-line text is
    // quiet, because its lines are looked up next and they decide whether anything is missing.
    if (text.find('\n') == std::string::npos)
        return Rml::String(Tr(text.c_str()));

    const char* whole = TrQuiet(text.c_str());

    if (whole == text.c_str())
        return TrLines(text);

    // A whole-text match can still leave a line in English (the table covered a sample name, not
    // every name); those lines get their own lookup.
    return TrLines(std::string(whole));
}

// A text field of the view: translated when the Chinese UI is on, and forwarded by reference when
// it is off (the default en/auto), so the English path keeps the old zero-copy behaviour.
void SetTranslated(const char* name, std::string& shown, const std::string& text)
{
    if (!ImGuiI18n_Enabled())
    {
        Set(name, shown, text);
        return;
    }

    Set(name, shown, TrText(text));
}

// Translates the text written into a document. Text nodes holding a data binding ("{{...}}") are left
// alone: DataViewText parses the expression on load and writes the model value over them on Update.
void TranslateText(Rml::Element* element)
{
    if (element == nullptr)
        return;

    for (int i = 0; i < element->GetNumChildren(); i++)
    {
        Rml::Element* child = element->GetChild(i);

        if (child == nullptr)
            continue;

        if (Rml::ElementText* text = rmlui_dynamic_cast<Rml::ElementText*>(child))
        {
            const Rml::String& raw = text->GetText();

            if (raw.find("{{") == Rml::String::npos && raw.find("}}") == Rml::String::npos &&
                raw.find_first_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != Rml::String::npos)
            {
                const Rml::String translated = TrText(raw);

                // SetText only replaces the string and dirties layout; SetInnerRML would re-parse the RML
                if (translated != raw)
                    text->SetText(translated);
            }
        }

        TranslateText(child);
    }
}

Rml::ElementDocument* Load(const char* resource, const std::string& head, Rml::Context* context = nullptr)
{
    std::string text;

    if (!Resource(resource, text))
        return nullptr;

    text.replace(text.find("<head>"), 6, head);
    Rml::ElementDocument* document =
        (context != nullptr ? context : view->context)->LoadDocumentFromMemory(text, "builtin/panel.rml");

    if (document != nullptr)
        TranslateText(document); // before Show/Update/CheckControls: sizes are checked on the Chinese text

    return document;
}

std::string FolderName(const std::filesystem::path& folder)
{
    const auto text = folder.filename().u8string();
    return std::string(text.begin(), text.end());
}

// What an element draws as its decorator, as text (the value after var() is filled in)
bool DrawsSvg(Rml::Element* element, bool themeOnly = false)
{
    const Rml::Property* decorator = element->GetProperty(Rml::PropertyId::Decorator);

    if (decorator == nullptr)
        return false;

    const std::string text = decorator->ToString();
    const size_t at = text.find("svg(");

    // The arrow of a list is one of OptiScaler's own pictures, and the same size always
    return at != std::string::npos && (!themeOnly || text.find("/builtin/") == std::string::npos);
}

// A picture of an element is drawn at its size, and text at its size: a theme must not ask for the moon. The area only
// counts where an SVG is drawn at that size; the window and its panes get the size we give them.
std::string CheckSizes(Rml::Element* element)
{
    const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);

    if (ThemeRules::TooLarge(size.x, size.y, false))
        return "an element is larger than 4096 px";

    if (ThemeRules::TooLarge(size.x, size.y, true) && DrawsSvg(element))
        return "an element with an SVG picture covers more than 6 million pixels";

    if (element->GetComputedValues().font_size() > 1024.0f)
        return "text is larger than 1024 px";

    // Also the parts RmlUi makes itself (a slider's track and handle, the arrow of a list)
    for (int i = 0; i < element->GetNumChildren(true); i++)
        if (std::string bad = CheckSizes(element->GetChild(i)); !bad.empty())
            return bad;

    return {};
}

constexpr const char* kPartIds[] = { "p-nav", "p-head", "p-check", "p-range", "p-btn", "p-select" };

// A theme must not draw its own SVG on the shapes that are stamped: a stamp keeps RmlUi's picture by name, and RmlUi
// frees it whenever the part changes its state or size, so every state change would draw the picture again
std::string StampedSvg(Rml::Element* element)
{
    if (DrawsSvg(element, true))
        return "a button, checkbox, slider or list draws an SVG picture; use drawn shapes (frame, glow) or a PNG there";

    for (int i = 0; i < element->GetNumChildren(true); i++)
        if (std::string bad = StampedSvg(element->GetChild(i)); !bad.empty())
            return bad;

    return {};
}

// Each sample of a part, in the states it takes (checked, hovered, pressed, open): none may grow beyond what a picture
// may be, which is looked at here, before anything is drawn at that size
std::string CheckStates(Rml::ElementDocument* parts)
{
    struct State
    {
        bool on, hoverClass, hover, active, focus;
    };

    const State states[] = { { false, false, false, false, false }, { true, false, false, false, false },
                             { false, true, false, false, false },  { false, false, true, false, false },
                             { false, false, false, true, false },  { false, false, false, false, true },
                             { true, true, true, true, true } };

    for (const char* id : kPartIds)
    {
        Rml::Element* sample = parts->GetElementById(id);

        if (sample == nullptr)
            continue;

        for (const char* other : kPartIds)
            if (Rml::Element* element = parts->GetElementById(other); element != nullptr)
                element->SetClass("show", element == sample);

        const bool stamped = std::string_view(id) != "p-nav" && std::string_view(id) != "p-head";
        std::string reason;

        for (const State& state : states)
        {
            sample->SetClass("on", state.on);
            sample->SetClass("hover", state.hoverClass);
            sample->SetPseudoClass("hover", state.hover);
            sample->SetPseudoClass("active", state.active);
            sample->SetPseudoClass("focus-visible", state.focus);
            view->partsContext->Update();
            reason = CheckSizes(parts);

            if (reason.empty() && stamped)
                reason = StampedSvg(sample);

            if (!reason.empty())
                break;
        }

        sample->SetClass("on", false);
        sample->SetClass("hover", false);
        sample->SetPseudoClass("hover", false);
        sample->SetPseudoClass("active", false);
        sample->SetPseudoClass("focus-visible", false);
        sample->SetClass("show", false);

        if (!reason.empty())
            return reason;
    }

    view->partsContext->Update();
    return {};
}

// The controls a player cannot do without must be on the panel, shown and big enough
std::string CheckControls(Rml::ElementDocument* panel)
{
    const float scale = view->context->GetDensityIndependentPixelRatio();
    const Rml::Vector2f at = panel->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f extent = panel->GetBox().GetSize(Rml::BoxArea::Border);
    const ThemeRules::Rect inside { at.x, at.y, extent.x, extent.y };

    const auto check = [&](const std::string& what, Rml::Element* element) -> std::string
    {
        if (element == nullptr)
            return what + " is missing";

        float opacity = 1.0f;

        for (const Rml::Element* up = element; up != nullptr; up = up->GetParentNode())
            opacity *= up->GetComputedValues().opacity();

        const Rml::Vector2f offset = element->GetAbsoluteOffset(Rml::BoxArea::Border);
        const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
        return ThemeRules::ControlFault(what, element->IsVisible(true) && opacity >= 0.1f,
                                        { offset.x, offset.y, size.x, size.y }, inside, scale);
    };

    const std::pair<const char*, const char*> one[] = { { "Full menu", "#full" },
                                                        { "Close", "#close" },
                                                        { "Save", "#save" },
                                                        { "The Neural Rendering switch", "#nr .check" },
                                                        { "The Frame generation switch", "#fg .check" } };

    for (const auto& [what, selector] : one)
        if (std::string bad = check(what, panel->QuerySelector(selector)); !bad.empty())
            return bad;

    Rml::ElementList more;
    panel->QuerySelectorAll(more, ".btn.more");

    for (Rml::Element* button : more)
        if (std::string bad = check("A More button", button); !bad.empty())
            return bad;

    return {};
}

// Closes the documents of the look that is shown
void CloseShown()
{
    for (Rml::ElementDocument** document : { &view->document, &view->side, &view->full, &view->parts })
    {
        if (*document != nullptr)
            (*document)->Close();

        *document = nullptr;
    }

    view->context->Update();
    view->fullContext->Update();
    view->partsContext->Update();
}

// Loads the theme's documents next to the ones shown and checks them, so that nothing is lost when they fail.
// Empty: they passed and are now the ones shown. Otherwise the reason, and the documents shown are as they were. An
// exception leaves it the same way.
std::string OpenTheme(const std::filesystem::path& theme)
{
    struct Scope
    {
        Scope() { trial = true; }
        ~Scope() { trial = false; }
    } scope;

    struct Attempt
    {
        Rml::ElementDocument* document[4] = {}; // panel, side, full, parts
        bool kept = false;

        ~Attempt()
        {
            if (kept)
                return;

            // Whatever happened, the look shown is as it was
            ThemeFonts::Abandon();
            budget = goodBudget;
            trialText.clear();

            if (view != nullptr)
            {
                themeFolder = view->loadedTheme;
                themeName = view->shownName;
            }

            try
            {
                for (Rml::ElementDocument* made : document)
                    if (made != nullptr)
                        made->Close();

                view->context->Update();
                view->fullContext->Update();
                view->partsContext->Update();
                Rml::ReleaseFontResources(); // the letters of a font that was tried
            }
            catch (const std::exception&)
            {
            }
        }
    } attempt;

    Rml::ElementDocument *&panel = attempt.document[0], *&side = attempt.document[1], *&full = attempt.document[2],
                         *&parts = attempt.document[3];

    ++loadNumber;
    ThemeFonts::BeginTrial();
    trialFatal.clear();
    trialWarning.clear();
    trialText.clear();
    logged.clear();
    budget = {};
    themeFolder = theme;
    themeName = theme.empty() ? "Tech" : ThemeRules::CleanName("", FolderName(theme));

    ThemeRules::Info info;
    info.followAccent = true; // Tech's own theme.ini says so
    std::string reason;

    if (!theme.empty())
    {
        std::string ini;

        if (!ReadThemeFile("theme/theme.ini", ini))
            reason = trialFatal.empty() ? "theme.ini is missing" : trialFatal;
        else
            reason = ThemeRules::ReadIni(ini, FolderName(theme), info);

        if (!info.name.empty())
            themeName = info.name;
    }

    std::string base, tech;

    if (reason.empty() && (!Resource("COMPACT_BASE", base) || !Resource("COMPACT_TECH", tech)))
        reason = "the Compact view's own files are missing";

    if (reason.empty())
    {
        // Every theme sits on the layout and on Tech's colours and shapes
        std::string head = "<head><style>" + base + tech + "</style>";

        if (!theme.empty())
            head += "<link type=\"text/rcss\" href=\"/theme/theme.rcss\"/>";

        Rml::Factory::ClearStyleSheetCache();
        side = Load("COMPACT_SIDE", head);
        panel = side != nullptr ? Load("COMPACT_PANEL", head) : nullptr;
        full = panel != nullptr ? Load("COMPACT_FULL", head, view->fullContext) : nullptr;
        parts = full != nullptr ? Load("COMPACT_PARTS", head, view->partsContext) : nullptr;

        if (parts == nullptr)
            reason = trialFatal.empty() ? "the panel could not be loaded" : trialFatal;
        else
        {
            panel->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
            view->context->Update();
            reason = !trialFatal.empty() ? trialFatal : CheckControls(panel);

            if (reason.empty())
                reason = CheckSizes(panel);

            // The full menu's window at its usual size, and both its documents as they are first drawn
            full->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
            parts->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
            const float ratio = std::max(view->fullScale, 1.0f);
            SetPixels(full, Rml::PropertyId::Width, 960.0f * ratio);
            SetPixels(full, Rml::PropertyId::Height, 680.0f * ratio);

            // The page list row, the card header and the control samples, all shown once so that their sizes and
            // pictures are looked at with the rest
            for (const char* id : kPartIds)
                if (Rml::Element* shown = parts->GetElementById(id); shown != nullptr)
                    shown->SetClass("show", true);

            view->fullContext->Update();
            view->partsContext->Update();

            if (reason.empty())
                reason = !trialFatal.empty() ? trialFatal : CheckSizes(full);

            if (reason.empty())
                reason = CheckSizes(parts);

            // Every sample again in the states it takes, one at a time
            if (reason.empty())
                reason = CheckStates(parts);
        }
    }

    if (!reason.empty())
    {
        failedName = themeName;
        return reason;
    }

    // Both look and the old documents are closed by the document they are, never by what is left of an earlier failure
    CloseShown();

    Rml::ReleaseTextures(); // a picture may have changed under the same name
    goodText = std::move(trialText);
    trialText.clear();
    goodBudget = budget;
    view->document = panel;
    view->side = side;
    view->full = full;
    view->parts = parts;
    view->broken = false;
    view->fullBroken = false;
    view->fullTitle.clear();
    view->fullInfo.clear();
    view->stamps.Clear();
    view->controls.Clear();
    view->epoch++;
    view->loadedTheme = theme;
    view->shownName = themeName;
    view->followAccent = info.followAccent;
    view->shownAccent = 0;
    view->coloursStale = true;
    view->tallest = 0.0f;
    noLookName.clear();
    noLookReason.clear();
    themeProblem = trialWarning.empty() ? std::string() : themeName + ": " + trialWarning;
    ThemeFonts::Commit();
    attempt.kept = true;
    return {};
}

// Makes `wanted` the look. A reload (keep) that fails leaves the last good look; a new choice that fails shows Tech.
void ApplyTheme(const std::filesystem::path& wanted, bool keep)
{
    const std::string reason = OpenTheme(wanted);

    if (reason.empty())
        return;

    const std::string name = failedName;

    if (logLine)
        logLine("Compact view theme " + name + ": " + reason);

    if (keep && view->document != nullptr)
    {
        themeProblem = ThemeRules::Problem(name, reason, "Keeping the last good look.");
        return;
    }

    if (!wanted.empty() && OpenTheme({}).empty())
        themeProblem = ThemeRules::Problem(name, reason, "Showing Tech.");
    else
    {
        CloseShown(); // not even Tech: the full menu takes over
        noLookName = name;
        noLookReason = reason;
    }
}

// The look of the files in the theme folder (names, sizes, write times), to see that one was saved
uint64_t FolderStamp(const std::filesystem::path& folder)
{
    constexpr uint64_t prime = 1099511628211ull;
    uint64_t stamp = 14695981039346656037ull;
    unsigned count = 0;
    std::error_code error;
    std::filesystem::recursive_directory_iterator it(folder, std::filesystem::directory_options::skip_permission_denied,
                                                     error);

    for (; !error && it != std::filesystem::recursive_directory_iterator() && count < 512; it.increment(error), count++)
    {
        std::error_code ignored;
        const auto time = it->last_write_time(ignored).time_since_epoch().count();
        const auto size = it->is_regular_file(ignored) ? it->file_size(ignored) : 0;
        stamp = (stamp ^ static_cast<uint64_t>(time)) * prime;
        stamp = (stamp ^ static_cast<uint64_t>(size)) * prime;

        for (const auto c : it->path().native())
            stamp = (stamp ^ static_cast<uint64_t>(c)) * prime;
    }

    return stamp ^ count;
}

void TakeState(const CompactView::State& s)
{
    Model& m = view->model;
    Model& last = view->sent;
    Set("real_fps", m.realFps, s.realFps);
    Set("shown_fps", m.shownFps, s.shownFps);
    Set("generating", m.generating, s.generating);
    SetTranslated("notice", m.notice, s.notice);
    Set("nr_on", m.nrOn, s.nrOn);
    SetTranslated("nr_tip", m.nrTip, s.nrTip);
    SetTranslated("nr_status", m.nrStatus, s.nrStatus);
    SetTranslated("intensity_tip", m.intensityTip, s.intensityTip);
    SetTranslated("resolution_label", m.resolutionLabel, s.resolutionLabel);
    SetTranslated("resolution_tip", m.resolutionTip, s.resolutionTip);
    SetTranslated("multiplier_label", m.multiplierLabel, s.multiplierLabel);
    SetTranslated("fg_tip", m.fgTip, s.fgTip);
    Set("fps_limit_max", m.limitMax, std::max(200.0f, s.fpsLimit)); // an ini value above the slider stays as it is
    SetTranslated("side_title", m.sideTitle, s.sideTitle);
    Set("nr_tone", m.nrTone, static_cast<int>(s.nrTone));
    SetTranslated("preset_label", m.presetLabel, s.presetLabel);
    SetTranslated("preset_tip", m.presetTip, s.presetTip);

    if (!ImGuiI18n_Enabled())
        Set("presets", m.presets, s.presets);
    else
    {
        Rml::Vector<Rml::String> presets;
        presets.reserve(s.presets.size());
        for (const std::string& name : s.presets)
            presets.push_back(TrText(name));
        Set("presets", m.presets, presets);
    }

    Set("resolution_auto", m.resolutionAuto, s.resolutionAuto);
    Set("fg_on", m.fgOn, s.fgOn);
    Set("fg_can_switch", m.fgCanSwitch, s.fgCanSwitch);
    SetTranslated("fg_status", m.fgStatus, s.fgStatus);
    Set("fg_tone", m.fgTone, static_cast<int>(s.fgTone));
    Set("multipliers", m.multipliers, s.multipliers);
    Set("multiplier", m.multiplier, s.multiplier);
    SetTranslated("cap_line", m.capLine, s.capLine);
    Set("more", m.more, static_cast<int>(s.more));
    Set("style", m.style, s.style);
    SetTranslated("style_label", m.styleLabel, s.styleLabel);
    SetTranslated("style_tip", m.styleTip, s.styleTip);
    Set("run_at", m.runAt, s.runAt);
    Set("run_at_can", m.runAtCan, s.runAtCan);
    SetTranslated("run_at_tip", m.runAtTip, s.runAtTip);
    Set("luts_on", m.lutsOn, s.lutsOn);
    SetTranslated("lut_strength_tip", m.lutStrengthTip, s.lutStrengthTip);
    SetTranslated("lut_name", m.lutName, s.lutName);
    SetTranslated("lut_rest", m.lutRest, s.lutRest);
    SetTranslated("lut_tip", m.lutTip, s.lutTip);
    Set("lut_tone", m.lutTone, static_cast<int>(s.lutTone));

    // Values the player can drag: only a change from outside replaces what the panel holds
    const auto shared = [](const char* name, auto& shown, auto& lastSent, auto value)
    {
        if (lastSent != value)
        {
            lastSent = value;
            Set(name, shown, value);
        }
    };

    shared("preset", m.preset, last.preset, s.preset);
    shared("intensity", m.intensity, last.intensity, s.intensity);
    shared("lut_strength", m.lutStrength, last.lutStrength, s.lutStrength);
    shared("resolution", m.resolution, last.resolution, s.resolution);
    shared("fps_limit", m.limit, last.limit, s.fpsLimit);

    const int limit = static_cast<int>(std::lround(m.limit));
    const std::string limitText = limit > 0 ? std::to_string(limit) : std::string("Off");
    SetTranslated("fps_limit_text", m.limitText, limitText);
}

constexpr struct
{
    ImGuiKey from;
    Rml::Input::KeyIdentifier to;
    bool repeats; // a held Enter must not flip a switch twenty times a second
} kKeys[] = { { ImGuiKey_UpArrow, Rml::Input::KI_UP, true },
              { ImGuiKey_DownArrow, Rml::Input::KI_DOWN, true },
              { ImGuiKey_LeftArrow, Rml::Input::KI_LEFT, true },
              { ImGuiKey_RightArrow, Rml::Input::KI_RIGHT, true },
              { ImGuiKey_Tab, Rml::Input::KI_TAB, true },
              { ImGuiKey_GamepadDpadUp, Rml::Input::KI_UP, true },
              { ImGuiKey_GamepadDpadDown, Rml::Input::KI_DOWN, true },
              { ImGuiKey_GamepadDpadLeft, Rml::Input::KI_LEFT, true },
              { ImGuiKey_GamepadDpadRight, Rml::Input::KI_RIGHT, true },
              { ImGuiKey_Enter, Rml::Input::KI_RETURN, false },
              { ImGuiKey_Space, Rml::Input::KI_SPACE, false },
              { ImGuiKey_GamepadFaceDown, Rml::Input::KI_RETURN, false } };

// The player's changes
void GiveBack(const CompactView::Actions& a)
{
    Model& m = view->model;
    Model& last = view->sent;

    // A slider also rounds or limits a value by itself when it is shown; that must not end up in the settings
    const auto give = [](const char* name, float& shown, float& lastSent, float step, const auto& action)
    {
        if (!CompactRules::PlayerChanged(shown, lastSent, step))
            return;

        if (view->edited || view->pressed)
        {
            lastSent = shown;
            action(shown);
        }
        else
            Set(name, shown, lastSent);
    };

    // These cost nothing to change, so they follow the slider
    give("lut_strength", m.lutStrength, last.lutStrength, 0.01f, a.setLutStrength);
    give("intensity", m.intensity, last.intensity, 0.01f, a.setIntensity);

    // The rest once the mouse or key is let go: a new model resolution rebuilds the model
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) || std::any_of(std::begin(kKeys), std::end(kKeys), [](const auto& key)
                                                                 { return key.repeats && ImGui::IsKeyDown(key.from); }))
        return;

    give("resolution", m.resolution, last.resolution, 1.0f, a.setResolution);
    give("fps_limit", m.limit, last.limit, 1.0f, a.setFpsLimit);

    if (m.preset != last.preset)
    {
        if (view->edited)
        {
            last.preset = m.preset;
            a.setPreset(m.preset);
        }
        else
            Set("preset", m.preset, last.preset);
    }

    view->edited = false;
}

bool OnControl(const Rml::Element* element)
{
    for (; element != nullptr; element = element->GetParentNode())
        if (const Rml::String& tag = element->GetTagName(); tag == "button" || tag == "input" || tag == "select")
            return true;

    return false;
}

void FeedInput(bool hovered)
{
    const ImGuiIO& io = ImGui::GetIO();
    Rml::Context& context = *view->context;

    if (hovered || ImGui::IsMouseDown(ImGuiMouseButton_Left))
        context.ProcessMouseMove(static_cast<int>(io.MousePos.x - view->origin.x),
                                 static_cast<int>(io.MousePos.y - view->origin.y), 0);
    else
        context.ProcessMouseLeave();

    // The menu was closed while the button was held, so its release never came: end the drag, change nothing
    if (view->pressed && !ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        context.ProcessMouseLeave(); // or the release counts as a click
        context.ProcessMouseButtonUp(0, 0);
        view->pressed = view->dragging = view->edited = false;
    }

    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        view->dragging = false;

        if (hovered)
        {
            Rml::Element* under = context.GetHoverElement();
            // Anywhere but on a control, so nobody has to find the right spot
            view->dragging = !OnControl(under);
            view->pressed = true;
            context.ProcessMouseButtonDown(0, 0);
        }
        else if (Rml::Element* focus = context.GetFocusElement(); focus != nullptr)
        {
            focus->Blur(); // closes an open list
        }
    }

    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        view->dragging = false;
        context.ProcessMouseButtonUp(0, 0);
        view->edited |= view->pressed;
        view->pressed = false;
    }

    if (hovered && io.MouseWheel != 0.0f)
        context.ProcessMouseWheel(-io.MouseWheel, 0);

    if (!ImGui::IsWindowFocused())
        return;

    const int shift = io.KeyShift ? Rml::Input::KM_SHIFT : 0;
    view->byKey = true;

    for (const auto& key : kKeys)
    {
        if (ImGui::IsKeyPressed(key.from, key.repeats))
        {
            const Rml::Element* focus = context.GetFocusElement();

            // Nothing picked yet (just opened, or a click beside the controls): the first key picks the first control
            if (focus == nullptr || focus->GetOwnerDocument() == nullptr || !focus->IsVisible(true) ||
                focus->GetComputedValues().tab_index() != Rml::Style::TabIndex::Auto)
            {
                if (Rml::Element* first = view->document->QuerySelector("#nr .check"); first != nullptr)
                    first->Focus(true);

                continue;
            }

            view->edited = true;
            context.ProcessKeyDown(key.to, shift);
        }

        if (ImGui::IsKeyReleased(key.from))
            context.ProcessKeyUp(key.to, shift);
    }

    view->byKey = false;
}

// RmlUi and the SVG code may throw (out of memory, a theme's broken file): the game must not get that
template <class F> bool Guard(const F& run)
{
    try
    {
        run();
        return true;
    }
    catch (const std::exception& e)
    {
        if (logLine)
            logLine(std::string("Compact view: ") + e.what());
    }

    view->broken = true; // the full menu takes over
    return false;
}

// The theme's colours, from the elements at the end of panel.rml
void ReadColours()
{
    const auto read = [](const char* id, ImU32 fallback)
    {
        const Rml::Element* element = view->document->GetElementById(id);

        if (element == nullptr)
            return fallback;

        const Rml::Colourb c = element->GetComputedValues().color();
        return IM_COL32(c.red, c.green, c.blue, c.alpha);
    };

    const ThemeColours tech;
    ThemeColours& colours = view->colours;
    colours.bg = read("c-bg", tech.bg);
    colours.text = read("c-text", tech.text);
    colours.dim = read("c-dim", tech.dim);
    colours.accent = read("c-accent", tech.accent);
    colours.accentText = read("c-accent-text", tech.accentText);
    colours.track = read("c-track", tech.track);
    colours.line = read("c-line", tech.line);
    colours.edge = read("c-edge", tech.edge);
    colours.ok = read("c-ok", tech.ok);
    colours.warn = read("c-warn", tech.warn);
    colours.error = read("c-error", tech.error);
}

// Brings the look up to date: a new choice or a ReloadTheme call, or (twice a second at most) a saved change, then the
// accent and the colours. False: there is no look at all, not even Tech.
bool Refresh(const CompactView::Look& look)
{
    const bool chosen = view->shownTheme != look.theme;
    bool again = view->reload || chosen;

    if (!again && !look.theme.empty() &&
        std::chrono::steady_clock::now() - view->looked > std::chrono::milliseconds(500))
    {
        view->looked = std::chrono::steady_clock::now();
        const uint64_t stamp = FolderStamp(look.theme);
        again = stamp != view->stamp;
    }

    if (again)
    {
        view->reload = false;
        view->shownTheme = look.theme;
        view->looked = std::chrono::steady_clock::now();

        Guard(
            [&look, chosen]
            {
                view->stamp = look.theme.empty() ? 0 : FolderStamp(look.theme); // before the files are read
                ApplyTheme(look.theme, !chosen);
            });
    }

    if (view->document == nullptr || view->broken)
        return false;

    const bool followAccent = look.accent && view->followAccent;

    if (const ImU32 accent = followAccent ? look.accentColour | 0xff000000u : 1u; accent != view->shownAccent)
    {
        view->shownAccent = accent;
        view->coloursStale = true;

        view->epoch++;

        for (Rml::ElementDocument* document : { view->document, view->side, view->full, view->parts })
        {
            if (followAccent)
                document->SetProperty("--accent", Rml::CreateString("#%02x%02x%02x", accent & 255, accent >> 8 & 255,
                                                                    accent >> 16 & 255));
            else
                document->RemoveProperty("--accent");
        }
    }

    if (view->coloursStale)
    {
        view->coloursStale = false;

        // The values are only worked out by an update
        if (!Guard(
                []
                {
                    view->context->Update();
                    ReadColours();
                }))
            return false;
    }

    return true;
}

void SetPixels(Rml::Element* element, Rml::PropertyId id, float value)
{
    const Rml::Property* now = element->GetLocalProperty(id);

    if (now == nullptr || now->unit != Rml::Unit::PX || now->Get<float>() != value)
        element->SetProperty(id, Rml::Property(value, Rml::Unit::PX));
}

// The More page's ImGui controls, in the theme's colours, inside the frame side.rml drew
void DrawSide(const CompactView::Actions& actions, const CompactView::Look& look)
{
    const auto colour = [&look](ImU32 straight) { return look.mapColour ? look.mapColour(straight) : straight; };

    Rml::Element* page = view->side->GetElementById("side-page");

    if (page == nullptr)
        return;

    const Rml::Vector2f at = page->GetAbsoluteOffset(Rml::BoxArea::Content);
    const Rml::Vector2f size = page->GetBox().GetSize();

    if (size.x < 1.0f || size.y < 1.0f)
        return;

    // The same table as the full menu's, with the frame (not the window) as the background
    ThemeStyle::Options options;
    options.embedded = true;
    ThemeStyle::Table table;
    ThemeStyle::Palette palette;
    ThemeStyle::Fill(view->colours, options, table, palette);
    int pushed = 0;

    for (int slot = 0; slot < ImGuiCol_COUNT; slot++)
    {
        if (!table.used[slot])
            continue;

        ImGui::PushStyleColor(slot, colour(ImGui::ColorConvertFloat4ToU32(table.colour[slot])));
        pushed++;
    }

    ImGui::SetCursorScreenPos({ view->origin.x + at.x, view->origin.y + at.y });

    if (view->enterSide)
        ImGui::SetNextWindowFocus(); // B or Escape leads back

    view->enterSide = false;

    if (ImGui::BeginChild("side", { size.x, size.y }))
        actions.drawSide();

    // The page moves the panel as well where it has no control
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
        !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive())
        view->dragging = true;

    ImGui::EndChild();
    ImGui::PopStyleColor(pushed);
}

// The look the full menu's stamps are made at: Menu Scale and the colour mode. A new scale makes RmlUi forget its
// glyphs once (they are global): both contexts change together, and nothing drops them while the scale stays.
void UseLook(const CompactView::Look& look)
{
    view->look = look;

    if (look.scale <= 0.0f || look.scale == view->fullScale)
        return;

    view->fullScale = look.scale;
    view->fullContext->SetDensityIndependentPixelRatio(look.scale);
    view->partsContext->SetDensityIndependentPixelRatio(look.scale);
    view->epoch++;

    try
    {
        Rml::ReleaseFontResources();
    }
    catch (const std::exception& e)
    {
        view->fullBroken = true;

        if (logLine)
            logLine(std::string("Full menu: ") + e.what());
    }
}

// A failure in the full menu's frame turns the frame off (the menu shows today's window) until the theme is loaded
// again; the Compact view is not touched by it
template <class F> bool GuardFull(const F& run)
{
    try
    {
        run();
        return true;
    }
    catch (const std::exception& e)
    {
        if (logLine)
            logLine(std::string("Full menu: ") + e.what());
    }

    view->fullBroken = true;
    view->fullOn = false;
    return false;
}

// What the stamps and the frame are valid for; a texture a stamp draws that was released is the renderer's to say
unsigned StampGeneration() { return view->epoch; }

void ShowTip()
{
    for (Rml::Element* e = view->context->GetHoverElement(); e != nullptr; e = e->GetParentNode())
    {
        const auto tip = e->GetAttribute<Rml::String>("tip", "");

        if (tip.empty())
            continue;

        // A written tip="..." attribute is still English here; a data-attr-tip value came from the
        // model, which TakeState already put through Tr, and TrText leaves Chinese alone (no second
        // lookup). Tr's pointer is valid this frame, which is all the tooltip needs.
        const Rml::String shown = TrText(tip);

        if (ImGui::BeginTooltip())
        {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
            ImGui::TextUnformatted(shown.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }

        return;
    }
}
} // namespace

bool CompactView::Start(const Fonts& fonts, std::function<void(const std::string&)> log)
{
    if (view != nullptr || startFailed)
        return view != nullptr;

    startFailed = true;
    logLine = std::move(log);

    if (forced == Failure::Start)
    {
        if (logLine)
            logLine("Compact view: RmlUi could not start (forced for a test)");

        return false;
    }

    auto* made = new View;
    Rml::SetSystemInterface(&made->system);
    Rml::SetFileInterface(&made->files);
    Rml::SetRenderInterface(&made->render);

    if (Rml::Initialise())
    {
        ThemeDecorators::Register();
        ThemeFonts::Install();
        view = made;

        if (LoadFont(fonts.ui, made->fonts[0], "ui", true) && LoadFont(fonts.mono, made->fonts[1], "mono", false) &&
            LoadFallbackFont(fonts))
        {
            made->context = Rml::CreateContext("compact", { 4096, 4096 });
            made->fullContext = Rml::CreateContext("full", { 4096, 4096 });
            made->partsContext = Rml::CreateContext("parts", { 4096, 4096 });
        }

        startFailed =
            made->context == nullptr || made->fullContext == nullptr || made->partsContext == nullptr || !BindModel();
    }

    if (startFailed)
    {
        view = nullptr;

        if (logLine)
            logLine("Compact view: RmlUi could not start");
    }

    return !startFailed;
}

bool CompactView::Draw(const State& state, const Actions& actions, const Look& look)
{
    if (view == nullptr)
        return false;

    if (!Refresh(look))
        return false;

    const ImGuiIO& io = ImGui::GetIO();

    // 588: with every line in use. Only ever grows, so a line that comes and goes does not change the size.
    const float scale = CompactRules::FitScale(look.scale, std::max(588.0f, view->tallest), io.DisplaySize.y);
    const float margin = 16.0f * scale;

    if (scale != view->scale)
    {
        view->scale = scale;
        view->context->SetDensityIndependentPixelRatio(scale);

        // RmlUi keeps the glyphs of every size it has ever drawn
        if (!Guard([] { Rml::ReleaseFontResources(); }))
            return false;
    }

    view->actions = &actions;
    UseLook(look);
    TakeState(state);
    if (!view->placed && view->size.x > 0.0f)
    {
        view->placed = true;
        view->position = { io.DisplaySize.x - view->size.x - margin, margin };
    }

    if (view->dragging && ImGui::IsMouseDown(ImGuiMouseButton_Left))
        view->position = { view->position.x + io.MouseDelta.x, view->position.y + io.MouseDelta.y };

    // Stays on screen
    view->position.x = std::round(std::clamp(view->position.x, 0.0f, std::max(0.0f, io.DisplaySize.x - view->size.x)));
    view->position.y = std::round(std::clamp(view->position.y, 0.0f, std::max(0.0f, io.DisplaySize.y - view->size.y)));

    // One window holds the panel and, next to it, the side panel
    const bool sideOpen = state.more != More::None && view->placed;
    view->enterSide &= sideOpen;
    // Its page is drawn by ImGui at the full Menu Scale
    const float sideWidth = std::min(std::round(460.0f * look.scale), io.DisplaySize.x);
    const float gap = 8.0f * scale;

    if (sideOpen)
        view->position.x =
            std::round(CompactRules::PanelX(view->position.x, view->size.x, sideWidth, gap, io.DisplaySize.x));

    ImVec2 min = view->position;
    ImVec2 max { min.x + std::max(view->size.x, 1.0f), min.y + std::max(view->size.y, 1.0f) };

    if (sideOpen)
    {
        if (!view->side->IsVisible())
            view->side->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);

        const float height = std::round(std::min(std::max(view->size.y, 440.0f * look.scale), io.DisplaySize.y));
        const float x =
            std::round(CompactRules::SideX(view->position.x, view->size.x, sideWidth, gap, io.DisplaySize.x));
        const float y = std::round(std::max(0.0f, std::min(view->position.y, io.DisplaySize.y - height)));
        min = { std::min(min.x, x), std::min(min.y, y) };
        max = { std::max(max.x, x + sideWidth), std::max(max.y, y + height) };
        SetPixels(view->side, Rml::PropertyId::Left, x - min.x);
        SetPixels(view->side, Rml::PropertyId::Top, y - min.y);
        SetPixels(view->side, Rml::PropertyId::Width, sideWidth);
        SetPixels(view->side, Rml::PropertyId::Height, height);
    }
    else if (view->side->IsVisible())
        view->side->Hide();

    view->origin = min;
    SetPixels(view->document, Rml::PropertyId::Left, view->position.x - min.x);
    SetPixels(view->document, Rml::PropertyId::Top, view->position.y - min.y);

    ImGui::SetNextWindowPos(min);
    ImGui::SetNextWindowSize({ max.x - min.x, max.y - min.y });
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
    ImGui::Begin("CompactView", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(3);

    // Keys and gamepad go to the panel until the player picks another window
    if (state.takeFocus && !ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow))
        ImGui::SetWindowFocus();

    const bool hovered = ImGui::IsWindowHovered();
    const bool updated = Guard(
        [&]
        {
            FeedInput(hovered);
            GiveBack(actions);
            view->context->Update();

            // A theme can change a size by hover or focus too: Tech takes over before a huge picture is drawn
            if (!view->loadedTheme.empty())
            {
                std::string big = CheckSizes(view->document);

                if (big.empty() && view->side->IsVisible())
                    big = CheckSizes(view->side);

                if (!big.empty())
                {
                    const std::string name = view->shownName;

                    if (OpenTheme({}).empty())
                        themeProblem = ThemeRules::Problem(name, big, "Showing Tech.");
                }
            }
        });

    if (!updated)
    {
        ImGui::End();
        view->actions = nullptr;
        return false;
    }

    const Rml::Vector2f size = view->document->GetBox().GetSize(Rml::BoxArea::Border);
    view->size = { std::ceil(size.x), std::ceil(size.y) };
    view->tallest = std::max(view->tallest, size.y / scale);

    ImDrawList* list = ImGui::GetWindowDrawList();
    list->PushClipRectFullScreen(); // a theme's glow may reach over the panel's edge
    view->render.Begin(list, view->origin, look.colourMode, look.mapColour);

    const bool drawn = !view->placed || Guard([] { view->context->Render(); });
    view->render.End();
    list->PopClipRect();

    if (drawn && sideOpen && view->side->IsVisible())
        DrawSide(actions, look);

    ImGui::End();

    if (drawn && hovered)
        ShowTip();

    view->actions = nullptr;
    return drawn;
}

bool CompactView::LoadColours(const Fonts& fonts, std::function<void(const std::string&)> log, const Look& look,
                              ThemeColours& out)
{
    std::string name = "Tech";

    try
    {
        if (!look.theme.empty())
            name = ThemeRules::CleanName("", FolderName(look.theme));

        if (!Start(fonts, std::move(log)))
        {
            coloursFailure = ThemeRules::Problem(name, "RmlUi could not start", "Showing the normal menu.");
            return false;
        }

        if (Refresh(look))
        {
            out = view->colours;
            coloursFailure.clear();
            return true;
        }

        coloursFailure = ThemeRules::Problem(noLookName.empty() ? name : noLookName,
                                             noLookReason.empty() ? "it could not be loaded" : noLookReason,
                                             "Showing the normal menu.");
    }
    catch (const std::exception& e)
    {
        if (logLine)
            logLine(std::string("Compact view: ") + e.what());

        coloursFailure = ThemeRules::Problem(name, "it could not be loaded", "Showing the normal menu.");
    }

    return false;
}

const std::string& CompactView::ColoursFailure() { return coloursFailure; }

ThemeColours CompactView::Colours() { return view != nullptr ? view->colours : ThemeColours {}; }

bool CompactView::ThemeFollowsAccent() { return view != nullptr && view->document != nullptr && view->followAccent; }

ImVec2 CompactView::Size() { return view != nullptr ? view->size : ImVec2 {}; }

void CompactView::ReloadTheme()
{
    if (view != nullptr)
        view->reload = true;
}

const std::string& CompactView::ThemeProblem() { return themeProblem; }

std::vector<CompactView::ThemeEntry> CompactView::ListThemes(const std::filesystem::path& folder)
{
    std::vector<ThemeEntry> list;
    std::error_code error;

    for (std::filesystem::directory_iterator it(folder, error);
         !error && it != std::filesystem::directory_iterator() && list.size() < 256; it.increment(error))
    {
        std::error_code ignored;

        if (!it->is_directory(ignored))
            continue;

        // u8string throws on a folder name that is not valid text, and the menu calls this unguarded
        try
        {
            const auto u8 = it->path().filename().u8string();
            const std::string name(u8.begin(), u8.end());

            if (!ThemeRules::ValidFolderName(name) || ThemeRules::Lower(name) == "tech")
                continue;

            std::ifstream ini(it->path() / "theme.ini", std::ios::binary);

            if (!ini)
                continue;

            std::string text(ThemeRules::kMaxIni + 1, '\0');
            ini.read(text.data(), static_cast<std::streamsize>(text.size()));
            text.resize(static_cast<size_t>(ini.gcount()));

            ThemeRules::Info info;
            ThemeRules::ReadIni(text, name, info); // the name is set even when the theme will be refused
            list.push_back({ name, info.name });
        }
        catch (const std::exception&)
        {
        }
    }

    std::sort(list.begin(), list.end(),
              [](const ThemeEntry& a, const ThemeEntry& b)
              {
                  const std::string x = ThemeRules::Lower(a.name), y = ThemeRules::Lower(b.name);
                  return x != y ? x < y : a.folder < b.folder;
              });

    if (list.size() > 64)
        list.resize(64);

    return list;
}

bool CompactView::BeginFull(const Look& look, ImVec2 windowSize, const std::string& title, const std::string& info,
                            FullFrame& out)
{
    std::string why;

    if (view == nullptr)
        why = "RmlUi is not running";
    else
    {
        view->fullOn = false;

        GuardFull(
            [&]
            {
                if (view->fullBroken)
                    why = "the frame failed and stays off until the theme is loaded again";
                else if (!Refresh(look) || view->full == nullptr)
                    why = "the theme could not be loaded";
                else if (windowSize.x > FullRules::kMostWindow || windowSize.y > FullRules::kMostWindow)
                    why = "the window is larger than 4096 px";
                else
                {
                    UseLook(look);

                    if (title != view->fullTitle)
                    {
                        view->fullTitle = title;
                        view->full->GetElementById("title-text")->SetInnerRML(FullRules::EscapeRml(title, 64));
                    }

                    if (info != view->fullInfo)
                    {
                        view->fullInfo = info;
                        view->full->GetElementById("title-info")->SetInnerRML(FullRules::EscapeRml(info, 256));
                    }

                    SetPixels(view->full, Rml::PropertyId::Width, windowSize.x);
                    SetPixels(view->full, Rml::PropertyId::Height, windowSize.y);
                    view->fullContext->Update();

                    // How much the theme's frame takes of the window: from its edges to #full-content
                    Rml::Element* content = view->full->GetElementById("full-content");
                    const Rml::Vector2f at = content->GetAbsoluteOffset(Rml::BoxArea::Border);
                    const Rml::Vector2f size = content->GetBox().GetSize(Rml::BoxArea::Border);
                    const FullRules::Insets insets { std::round(at.x), std::round(windowSize.x - at.x - size.x),
                                                     std::round(at.y), std::round(windowSize.y - at.y - size.y) };

                    if (!FullRules::FrameFits(windowSize.x, windowSize.y, insets))
                        why = "the frame leaves too little room for the pages";
                    else
                    {
                        const FullRules::Padding padding = FullRules::PaddingOf(insets);
                        out.padding = { padding.side, padding.bottom };
                        out.top = padding.top;
                        view->fullOn = true;
                    }
                }
            });
    }

    if (view != nullptr && !view->fullOn && why.empty())
        why = "the frame failed";

    if (why.empty())
        fullReason.clear();
    else if (why != fullReason)
    {
        fullReason = why;

        if (logLine)
            logLine("Full menu: " + why + ", the window is drawn without the theme's frame");
    }

    return why.empty();
}

bool CompactView::DrawFull(ImDrawList* list, ImVec2 windowPos, ImVec2 windowSize, const Rect& nav, const Rect& page,
                           const Rect& foot, const Rect& notice)
{
    if (view == nullptr || !view->fullOn || list == nullptr)
        return false;

    bool drawn = false;

    const bool ran = GuardFull(
        [&]
        {
            if (forced == Failure::Frame)
            {
                forced = Failure::None;
                throw std::runtime_error("the frame failed (forced for a test)");
            }

            SetPixels(view->full, Rml::PropertyId::Width, windowSize.x);
            SetPixels(view->full, Rml::PropertyId::Height, windowSize.y);

            // The panes are placed from the body's padding edge
            const Rml::Vector2f origin = view->full->GetAbsoluteOffset(Rml::BoxArea::Padding);

            for (const auto& [id, rect] : { std::pair<const char*, const Rect&> { "full-nav", nav },
                                            { "full-page", page },
                                            { "full-foot", foot },
                                            { "full-notice", notice } })
            {
                Rml::Element* pane = view->full->GetElementById(id);

                if (pane == nullptr)
                    continue;

                // No rectangle, no pane
                const bool none = rect.max.x <= rect.min.x || rect.max.y <= rect.min.y;
                pane->SetProperty(Rml::PropertyId::Display,
                                  Rml::Property(none ? Rml::Style::Display::None : Rml::Style::Display::Block));

                if (none)
                    continue;

                // A theme's padding on a pane makes it reach out past the items it holds (a bevel needs room)
                const auto& style = pane->GetComputedValues();
                const float outL = std::clamp(style.padding_left().value, 0.0f, 64.0f * view->look.scale),
                            outR = std::clamp(style.padding_right().value, 0.0f, 64.0f * view->look.scale),
                            outT = std::clamp(style.padding_top().value, 0.0f, 64.0f * view->look.scale),
                            outB = std::clamp(style.padding_bottom().value, 0.0f, 64.0f * view->look.scale);

                SetPixels(pane, Rml::PropertyId::Left, rect.min.x - windowPos.x - origin.x - outL);
                SetPixels(pane, Rml::PropertyId::Top, rect.min.y - windowPos.y - origin.y - outT);
                SetPixels(pane, Rml::PropertyId::Width, std::max(rect.max.x - rect.min.x, 0.0f) + outL + outR);
                SetPixels(pane, Rml::PropertyId::Height, std::max(rect.max.y - rect.min.y, 0.0f) + outT + outB);
            }

            view->fullContext->Update();

            // A theme can change a size by hover or by the window's size too: Tech takes over before a huge picture
            if (!view->loadedTheme.empty())
            {
                if (const std::string big = CheckSizes(view->full); !big.empty())
                {
                    const std::string name = view->shownName;

                    if (OpenTheme({}).empty())
                        themeProblem = ThemeRules::Problem(name, big, "Showing Tech.");

                    return; // nothing is drawn this frame, which is not a success
                }
            }

            drawn = true;

            struct Drawing
            {
                ImDrawList* list;
                explicit Drawing(ImDrawList* l) : list(l)
                {
                    list->PushClipRectFullScreen();
                } // a glow may leave the window
                ~Drawing()
                {
                    view->render.End();
                    list->PopClipRect();
                }
            } drawing(list);

            view->render.Begin(list, windowPos, view->look.colourMode, view->look.mapColour);
            view->fullContext->Render();
        });

    return ran && drawn;
}

namespace
{
using CompactView::Control;
using CompactView::ControlStates;

// parts.rml holds one sample of every part; a stamp is made with only its own shown
void ShowOnly(Rml::Element* shown)
{
    for (const char* id : kPartIds)
        if (Rml::Element* element = view->parts->GetElementById(id); element != nullptr)
            element->SetClass("show", element == shown);
}

ImU32 TextColourOf(Rml::Element* element)
{
    const Rml::Colourb c = element->GetComputedValues().color();
    ImU32 colour = IM_COL32(c.red, c.green, c.blue, c.alpha);

    if (view->look.mapColour)
        colour = view->look.mapColour(colour);

    return colour;
}

// A slider's parts (track, handle) are children RmlUi makes itself, outside the document's own tree
Rml::Element* ChildWithTag(Rml::Element* parent, const char* tag)
{
    for (int i = 0; i < parent->GetNumChildren(true); i++)
        if (Rml::Element* child = parent->GetChild(i); child != nullptr && child->GetTagName() == tag)
            return child;

    return nullptr;
}

// A shape that is not a size a menu can use (a theme that makes a checkbox 5000 px wide) is not made
// The same limit as the size asked for (FullRules::kMostWindow), so that what ControlFor accepts is what it can make
bool UsableSize(ImVec2 size)
{
    return size.x >= 2.0f && size.y >= 2.0f && size.x <= FullRules::kMostWindow && size.y <= FullRules::kMostWindow;
}

// Says once per loaded theme why a control could not be made; the page draws ImGui's own control then
void ControlFailed(const char* what)
{
    static unsigned told = 0;

    if (told == view->epoch)
        return;

    told = view->epoch;

    if (logLine)
        logLine(std::string("Full menu: a control could not be made in the theme's shape (") + what +
                "), ImGui's own is drawn");
}

// The stamp for a control and its state at this size, made if it is not there; null when it cannot be made
ControlStamp* ControlFor(Control control, const ControlStates& states, ImVec2 want)
{
    if (view == nullptr || view->parts == nullptr || view->fullBroken || ImGui::GetCurrentContext() == nullptr)
        return nullptr;

    // A button, a list box and a field have a size of their own asked for; a slider has a width only
    const bool boxy = control == Control::Button || control == Control::Select || control == Control::Field;
    const float width = control == Control::Box ? 0.0f : FullRules::Quantize(want.x);
    const float height = boxy ? FullRules::Quantize(want.y) : 0.0f;

    if (control != Control::Box && !(width >= 2.0f && width <= FullRules::kMostWindow))
        return nullptr;

    if (boxy && !(height >= 2.0f && height <= FullRules::kMostWindow))
        return nullptr;

    // Quick way: the same stamp as a moment ago
    const int frameNow = ImGui::GetFrameCount();
    const uint64_t id = (static_cast<uint64_t>(control) << 61) | (static_cast<uint64_t>(states.on) << 60) |
                        (static_cast<uint64_t>(states.hover) << 59) | (static_cast<uint64_t>(states.active) << 58) |
                        (static_cast<uint64_t>(view->look.colourMode & 0xff) << 50) |
                        (static_cast<uint64_t>(std::lround(width * 8.0f) & 0x1ffff) << 33) |
                        (static_cast<uint64_t>(std::lround(height * 8.0f) & 0x1ffff) << 16) | 1u;
    View::Hot& hot = view->hot[(id ^ (id >> 29) ^ (id >> 13)) & 255];

    if (hot.id == id && hot.stamp != nullptr &&
        FullRules::HotSlotValid(hot.generation, hot.rev, StampGeneration(), view->controls.Erasures()))
    {
        if (hot.frame == frameNow)
            return hot.stamp;

        if (view->render.Valid(hot.stamp->capture))
        {
            hot.frame = frameNow;
            view->controls.Touch(FullRules::ControlKey(control, states, view->look.colourMode, width, height),
                                 static_cast<uint64_t>(frameNow));
            return hot.stamp;
        }
    }

    ControlStamp* found = nullptr;

    const bool ran = GuardFull(
        [&]
        {
            const std::string key = FullRules::ControlKey(control, states, view->look.colourMode, width, height);
            const uint64_t now = static_cast<uint64_t>(ImGui::GetFrameCount());

            // One that could not be made is not tried every frame: not until the theme, scale or colours change
            if (view->failedEpoch != StampGeneration())
            {
                view->failedControls.clear();
                view->failedEpoch = StampGeneration();
            }

            if (view->failedControls.count(key) != 0)
                return;

            const auto fail = [&](const char* what)
            {
                view->failedControls.insert(key);
                ControlFailed(what);
            };

            found = view->controls.Find(key, width, height, StampGeneration(), now);

            if (found != nullptr && !view->render.Valid(found->capture))
                found = nullptr;

            if (found != nullptr)
                return;

            const char* id = control == Control::Box      ? "p-check"
                             : control == Control::Button ? "p-btn"
                             : boxy                       ? "p-select"
                                                          : "p-range";
            Rml::Element* element = view->parts->GetElementById(id);

            if (element == nullptr)
                return fail("no sample in parts.rml");

            ShowOnly(element);
            element->SetClass("on", states.on);
            element->SetPseudoClass("hover", states.hover);
            element->SetPseudoClass("active", states.active);
            element->SetClass("no-arrow", control == Control::Field);

            // An open list looks like a focused one
            if (control == Control::Select || control == Control::Field)
                element->SetPseudoClass("focus-visible", states.active);

            if (boxy)
            {
                SetPixels(element, Rml::PropertyId::Width, width);
                SetPixels(element, Rml::PropertyId::Height, height);
            }
            else if (control != Control::Box)
            {
                // One of the slider's three parts at a time: the others are hidden, the value is 0 or all
                element->SetClass("only-track", control == Control::Track);
                element->SetClass("only-progress", control == Control::Progress);
                element->SetClass("only-bar", control == Control::Bar);
                element->SetAttribute("value", control == Control::Progress ? "1" : "0");
                SetPixels(element, Rml::PropertyId::Width, width);
            }

            view->partsContext->Update();

            // The state may make a part grow past what a picture may be: looked at before anything is drawn
            if (!CheckSizes(view->parts).empty())
                return fail("it grows too large in this state");

            ControlStamp made;
            const Rml::Vector2f corner = view->parts->GetAbsoluteOffset(Rml::BoxArea::Padding);

            if (control == Control::Box)
            {
                Rml::Element* box = element->QuerySelector(".box");

                if (box == nullptr)
                    return fail("no box in the sample");

                const Rml::Vector2f at = box->GetAbsoluteOffset(Rml::BoxArea::Border) - corner,
                                    size = box->GetBox().GetSize(Rml::BoxArea::Border);
                made.origin = { at.x, at.y };
                made.shape.size = { size.x, size.y };
            }
            else if (boxy)
            {
                made.shape.size = { width, height };
                made.shape.text = TextColourOf(element);

                if (control == Control::Select)
                {
                    // Where the arrow's room starts, so the text a page draws stays clear of it
                    if (Rml::Element* arrow = ChildWithTag(element, "selectarrow"))
                    {
                        const float left = arrow->GetAbsoluteOffset(Rml::BoxArea::Margin).x -
                                           element->GetAbsoluteOffset(Rml::BoxArea::Border).x;
                        made.shape.barLeft = std::clamp(left, 0.0f, width);
                        made.shape.barWidth = std::max(width - made.shape.barLeft, 0.0f);
                    }
                }
            }
            else
            {
                Rml::Element* bar = ChildWithTag(element, "sliderbar");

                if (bar == nullptr)
                    return fail("no handle in the sample");

                const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border),
                                    barAt = bar->GetAbsoluteOffset(Rml::BoxArea::Border) -
                                            element->GetAbsoluteOffset(Rml::BoxArea::Border),
                                    barSize = bar->GetBox().GetSize(Rml::BoxArea::Border);
                made.shape.size = { size.x, size.y };
                made.shape.barLeft = barAt.x;
                made.shape.barWidth = barSize.x;
            }

            if (!UsableSize(made.shape.size))
                return fail("its size is not usable");

            struct Capturing
            {
                ~Capturing() { view->render.End(); }
            } capturing;

            view->render.BeginCapture(made.capture, view->look.colourMode, view->look.mapColour);
            view->partsContext->Render();

            // The sample goes back to its plain state for the next one
            element->SetPseudoClass("hover", false);
            element->SetPseudoClass("active", false);
            element->SetPseudoClass("focus-visible", false);
            found = &view->controls.Put(key, std::move(made), width, height, StampGeneration(), now);
        });

    if (ran && found != nullptr)
    {
        hot.id = id;
        hot.stamp = found;
        hot.rev = view->controls.Erasures();
        hot.generation = StampGeneration();
        hot.frame = frameNow;
    }

    return ran ? found : nullptr;
}
} // namespace

bool CompactView::ControlShapeOf(Control control, ImVec2 want, ControlShape& out)
{
    const ControlStamp* stamp = ControlFor(control, ControlStates {}, want);

    if (stamp == nullptr)
        return false;

    out = stamp->shape;
    return true;
}

bool CompactView::DrawControl(Control control, const ControlStates& states, ImVec2 want, ImVec2 topLeft,
                              ControlShape* out)
{
    const ControlStamp* stamp = ControlFor(control, states, want);

    // A state that cannot be made shows the normal one
    if (stamp == nullptr)
        stamp = ControlFor(control, ControlStates {}, want);

    if (stamp == nullptr)
        return false;

    RmlRender::Replay(ImGui::GetWindowDrawList(), stamp->capture,
                      { topLeft.x - stamp->origin.x, topLeft.y - stamp->origin.y }, ImGui::GetStyle().Alpha);

    if (out != nullptr)
        *out = stamp->shape;

    return true;
}

bool CompactView::DrawPart(Part part, const std::string& label, const States& states, ImVec2 min, ImVec2 max)
{
    if (view == nullptr || view->parts == nullptr || view->fullBroken || ImGui::GetCurrentContext() == nullptr)
        return false;

    const float width = max.x - min.x, height = max.y - min.y;

    if (!(width >= 2.0f && height >= 2.0f && width <= FullRules::kMostWindow && height <= FullRules::kMostWindow))
        return false;

    bool drawn = false;

    GuardFull(
        [&]
        {
            const std::string key = FullRules::StampKey(part, states, view->look.colourMode, label,
                                                        FullRules::Quantize(width), FullRules::Quantize(height));
            const uint64_t now = static_cast<uint64_t>(ImGui::GetFrameCount());
            RmlRender::Capture* stamp = view->stamps.Find(key, width, height, StampGeneration(), now);

            if (stamp != nullptr && !view->render.Valid(*stamp))
                stamp = nullptr;

            if (stamp == nullptr)
            {
                Rml::Element* nav = view->parts->GetElementById("p-nav");
                Rml::Element* head = view->parts->GetElementById("p-head");
                Rml::Element* shown = part == Part::NavRow ? nav : head;
                ShowOnly(shown);
                shown->SetClass("hover", states.hover);
                shown->SetClass("active", states.active);
                shown->SetClass("on", states.on);
                shown->SetClass("indent", states.indent);
                shown->SetClass("open", states.fold == 2);
                shown->SetClass("shut", states.fold == 1);
                shown->QuerySelector(part == Part::NavRow ? ".text" : ".name")
                    ->SetInnerRML(FullRules::EscapeRml(label, 128));
                SetPixels(shown, Rml::PropertyId::Width, width);
                SetPixels(shown, Rml::PropertyId::Height, height);
                view->partsContext->Update();

                if (!CheckSizes(view->parts).empty())
                    return; // too large in this state: the row is drawn plain

                RmlRender::Capture capture;

                struct Capturing
                {
                    ~Capturing() { view->render.End(); }
                } capturing;

                view->render.BeginCapture(capture, view->look.colourMode, view->look.mapColour);
                view->partsContext->Render();

                stamp = &view->stamps.Put(key, std::move(capture), width, height, StampGeneration(), now);
            }

            RmlRender::Replay(ImGui::GetWindowDrawList(), *stamp, min, ImGui::GetStyle().Alpha);
            drawn = true;
        });

    return drawn;
}

const std::string& CompactView::FullReason() { return fullReason; }

int CompactView::TexturesInUse() { return view != nullptr ? view->render.TexturesInUse() : 0; }

int CompactView::TexturesTotal() { return view != nullptr ? view->render.TexturesTotal() : 0; }

int CompactView::StampCount() { return view != nullptr ? static_cast<int>(view->stamps.Size()) : 0; }

int CompactView::ControlStampCount() { return view != nullptr ? static_cast<int>(view->controls.Size()) : 0; }

void CompactView::ForceFailure(Failure what) { forced = what; }

void CompactView::OnImGuiContextLost()
{
    if (view != nullptr)
    {
        view->render.OnImGuiContextLost();
        view->stamps.Clear(); // they name textures of the lost context
        view->controls.Clear();
        view->epoch++;
    }
}
