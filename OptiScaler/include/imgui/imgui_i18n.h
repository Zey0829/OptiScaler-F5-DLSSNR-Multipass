#pragma once
// Chinese localization hooks for the OptiScaler overlay.
//
// The overlay draws through Dear ImGui, whose sources are compiled into this DLL. Rather than
// rewriting several thousand call sites, the text API of ImGui asks these two functions for a
// display translation and falls back to the original English when there is none. Implemented in
// OptiScaler/menu/i18n.cpp; the table itself is generated into i18n_strings.inc.
//
// Both functions are read-only after first use and safe to call from the render thread. A returned
// pointer stays valid until the next ImGuiI18n_BeginFrame(): an exact table hit points into static
// storage, while a rule hit lives in the per-frame arena, whose slots are reused at the next frame
// start. Do not hold a translated pointer across ImGui::NewFrame(); copy it if it must outlive the
// frame.

#ifdef __cplusplus
extern "C"
{
#endif

    // Translation for a NUL-terminated string, or `text` itself when the table has no entry.
    const char* ImGuiI18n_Translate(const char* text);

    // Translation for a [begin, end) span (end may be NULL, meaning "to the NUL"), or `begin`
    // itself when the table has no entry. On a hit, *out_len receives the translated length.
    const char* ImGuiI18n_TranslateRange(const char* begin, const char* end, int* out_len);

    // True only when the ini asks for the Chinese UI (Menu -> Language=zh; the default, auto,
    // is English so nothing changes for existing players).
    bool ImGuiI18n_Enabled();

    // Called once per frame from ImGui::NewFrame(). A translated string stays valid until the next
    // frame starts; before this existed the lookup handed out a ring of eight and a pointer held
    // across more translations than that read freed memory.
    void ImGuiI18n_BeginFrame();

#ifdef __cplusplus
}
#endif
