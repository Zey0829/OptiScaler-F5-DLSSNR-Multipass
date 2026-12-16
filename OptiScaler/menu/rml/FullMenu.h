#pragma once

#include "CompactView.h"

#include "../i18n_tr.h"

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <string>

// The ImGui side of the themed full menu: the main window's flags, padding and draw list while the theme's frame is on,
// and the page list rows and card headers drawn as stamps. One place for the menu and for tools/theme_preview, so that
// what the preview shows is what the menu does. Every call is for one frame and leaves ImGui's stacks as it found them.
namespace FullMenu
{
struct State
{
    bool on = false;     // the frame is on this frame (Before said yes, End not yet called)
    bool split = false;  // the main window's draw list is split: frame behind (channel 0), content (channel 1)
    bool pushed = false; // the style vars of the window are pushed, until Opened
    CompactView::FullFrame metrics;
    CompactView::Rect nav, page, notice;
    float footIn = 0.0f; // the bottom bar is held in by this much on both sides (FootBegin)
    bool panes = false;  // the page list and the page told where they are
    float scale = 1.0f;
    bool side = false; // the Compact view's side page is being drawn: its controls are the theme's too
    ImVec4 text {};    // the text colour the window starts with, to tell a colour a page pushed
};

inline State state;

inline bool Framed() { return state.on; }

// The window being drawn is themed: the full menu's frame, or the side page of the Compact view
inline bool Themed() { return state.on || state.side; }

// Set by whoever hosts a page in the Compact view's side window, for the time it draws it, with the menu scale
struct SideHost
{
    bool wasSide;
    float wasScale;
    ImVec4 wasText;

    explicit SideHost(float scale) : wasSide(state.side), wasScale(state.scale), wasText(state.text)
    {
        state.text = ImGui::GetStyleColorVec4(ImGuiCol_Text);
        state.side = true;
        state.scale = scale;
    }

    ~SideHost()
    {
        state.side = wasSide;
        state.scale = wasScale;
        state.text = wasText;
    }

    SideHost(const SideHost&) = delete;
    SideHost& operator=(const SideHost&) = delete;
};

// Before ImGui::Begin of the main window. True: the frame is on, and `flags` and the style are ready for it. False: the
// window is as it was. `size` is the window's size last frame.
inline bool Before(bool wanted, const CompactView::Look& look, ImVec2 size, const std::string& title,
                   const std::string& info, ImGuiWindowFlags& flags)
{
    state = State {};
    state.scale = look.scale;
    state.text = ImGui::GetStyleColorVec4(ImGuiCol_Text);

    if (!wanted || !CompactView::BeginFull(look, size, title, info, state.metrics))
        return false;

    flags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBackground;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, state.metrics.padding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    state.on = state.pushed = true;
    return true;
}

// Right after ImGui::Begin, whatever it said
inline void Opened(bool open)
{
    if (state.pushed)
        ImGui::PopStyleVar(2);

    state.pushed = false;

    if (!state.on)
        return;

    if (!open)
    {
        state.on = false;
        return;
    }

    ImGui::SetCursorPosY(state.metrics.top);
    ImGui::GetWindowDrawList()->ChannelsSplit(2); // the frame is made after the content, and goes behind it
    ImGui::GetWindowDrawList()->ChannelsSetCurrent(1);
    state.split = true;
}

// The page list and the page, from the code that makes them (their child windows' rectangles)
inline void NotePanes(ImVec2 navMin, ImVec2 navMax, ImVec2 pageMin, ImVec2 pageMax)
{
    state.nav = { navMin, navMax };
    state.page = { pageMin, pageMax };
    state.panes = true;
}

// The header messages (the notice line above the page list): a window behind it, when there is something in it. The
// line can be there with no text (`shown` false): its room is kept, so the panes do not move, but it gets no window.
inline void NoteNotice(float top, float bottom, bool shown = true)
{
    if (!state.on || bottom - top < 2.0f)
        return;

    const ImVec2 pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    if (shown)
        state.notice = { { pos.x + state.metrics.padding.x, top },
                         { pos.x + size.x - state.metrics.padding.x, bottom } };

    // The panes below reach a little above their content: keep their edge off the text
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6.0f * state.scale);
}

// Room inside the bottom bar's pane: its items start and end a little inside the pane's edge
inline void FootBegin()
{
    if (!state.on)
        return;

    const float in = 8.0f * state.scale;
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImGui::Dummy({ 0.0f, 4.0f * state.scale });
    ImGui::Indent(in);
    window->WorkRect.Max.x -= in;
    state.footIn = in;
}

inline void FootEnd()
{
    if (state.footIn <= 0.0f)
        return;

    ImGuiWindow* window = ImGui::GetCurrentWindow();
    window->WorkRect.Max.x += state.footIn;
    ImGui::Unindent(state.footIn);
    ImGui::Dummy({ 0.0f, 4.0f * state.scale });
    state.footIn = 0.0f;
}

// Colours that make a pane's own background and border clear while the theme draws the pane
inline void PushPaneColours()
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
}

inline void PopPaneColours() { ImGui::PopStyleColor(2); }

// Before the window's End, while it is the current one. `footTop` is the screen y where the bottom bar starts.
inline void Closing(float footTop)
{
    if (!state.split)
    {
        state.on = false;
        return;
    }

    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    const ImGuiStyle& style = ImGui::GetStyle();

    // ImGui's own corner grip is under the frame now: a plain one on top, with its own colours
    const float edge = std::max(ImGui::GetFontSize() * 1.1f, 6.0f);
    const ImVec2 corner { pos.x + size.x - 2.0f * state.scale, pos.y + size.y - 2.0f * state.scale };
    const bool over = ImGui::IsMouseHoveringRect({ corner.x - edge, corner.y - edge }, corner, false);
    const bool held = over && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    list->AddTriangleFilled({ corner.x - edge, corner.y }, corner, { corner.x, corner.y - edge },
                            ImGui::GetColorU32(held   ? ImGuiCol_ResizeGripActive
                                               : over ? ImGuiCol_ResizeGripHovered
                                                      : ImGuiCol_ResizeGrip));

    list->ChannelsSetCurrent(0);

    const CompactView::Rect foot { { pos.x + state.metrics.padding.x, std::max(footTop, state.nav.max.y) },
                                   { pos.x + size.x - state.metrics.padding.x,
                                     pos.y + size.y - state.metrics.padding.y } };
    const CompactView::Rect none {};

    // The panes are where the page list and the page were put; before they were, nowhere
    const bool drawn = CompactView::DrawFull(list, pos, size, state.panes ? state.nav : none,
                                             state.panes ? state.page : none, foot, state.notice);

    // Today's window, in the frame that failed: its background and border
    if (!drawn)
    {
        list->AddRectFilled(pos, { pos.x + size.x, pos.y + size.y }, ImGui::GetColorU32(ImGuiCol_WindowBg),
                            style.WindowRounding);
        list->AddRect(pos, { pos.x + size.x, pos.y + size.y }, ImGui::GetColorU32(ImGuiCol_Border),
                      style.WindowRounding, 0, 1.0f);
    }

    list->ChannelsMerge();
    state = State {};
}

// Hides what ImGui draws of an item itself (its text and the highlights of a tree row or header) while a stamp takes
// its place. Keeps the colours, for the plain look when the stamp cannot be made.
class Hidden
{
  public:
    explicit Hidden(bool use) : _use(use)
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        _text = ImGui::GetColorU32(ImGuiCol_Text);
        _lit[0] = ImGui::GetColorU32(ImGuiCol_Header);
        _lit[1] = ImGui::GetColorU32(ImGuiCol_HeaderHovered);
        _lit[2] = ImGui::GetColorU32(ImGuiCol_HeaderActive);
        _pad = style.FramePadding;

        if (!_use)
            return;

        for (const ImGuiCol slot : { ImGuiCol_Text, ImGuiCol_Header, ImGuiCol_HeaderHovered, ImGuiCol_HeaderActive })
            ImGui::PushStyleColor(slot, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    }

    ~Hidden()
    {
        if (_use)
            ImGui::PopStyleColor(4);
    }

    Hidden(const Hidden&) = delete;
    Hidden& operator=(const Hidden&) = delete;

    // Draws the stamp over the item just submitted (its text and highlight are clear), or, when the stamp cannot be
    // made, what ImGui would have drawn. The nav cursor is drawn again on top of the stamp.
    void Stamp(CompactView::Part part, const std::string& label, CompactView::States states) const
    {
        if (!_use)
            return;

        const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        states.hover = ImGui::IsItemHovered();
        states.active = ImGui::IsItemActive();

        if (!CompactView::DrawPart(part, label, states, min, max))
        {
            ImDrawList* list = ImGui::GetWindowDrawList();
            const ImU32 fill = states.active ? _lit[2] : states.hover ? _lit[1] : states.on ? _lit[0] : 0;

            if (fill != 0)
                list->AddRectFilled(min, max, fill);

            list->AddText({ min.x + _pad.x * 4.0f, min.y + (max.y - min.y - ImGui::GetFontSize()) * 0.5f }, _text,
                          label.c_str());
        }

        ImGui::RenderNavCursor(ImRect(min, max), ImGui::GetItemID());
    }

  private:
    bool _use;
    ImU32 _text = 0, _lit[3] {};
    ImVec2 _pad {};
};

// The padding that makes an item `dp` high at the menu's scale: a tree row or header is its text plus twice this
inline ImVec2 PaddingFor(float dp, float scale)
{
    return { ImGui::GetStyle().FramePadding.x, std::max(0.0f, std::round((dp * scale - ImGui::GetFontSize()) * 0.5f)) };
}

// A card header (ImGui::CollapsingHeader) in the theme's shape when `stamped`; the keyboard, mouse and ids stay ImGui's
inline bool Header(const char* label, ImGuiTreeNodeFlags flags, bool stamped, float scale)
{
    if (!stamped)
        return ImGui::CollapsingHeader(label, flags);

    const Hidden hidden(true);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, PaddingFor(FullRules::kHeadDp, scale));
    const bool open = ImGui::CollapsingHeader(label, flags);
    ImGui::PopStyleVar();

    CompactView::States states;
    states.on = open;
    states.fold = open ? 2 : 1;
    // The stamp draws the label with RmlUi (its own text, and the theme may capitalise it), so the translation is
    // asked for here; ImGui's hidden CollapsingHeader text never reaches the ImGui hook
    hidden.Stamp(CompactView::Part::Head, Tr(FullRules::VisibleLabel(label).c_str()), states);
    return open;
}
} // namespace FullMenu
