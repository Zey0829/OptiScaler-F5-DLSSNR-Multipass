// The theme preview compiles the overlay's ImGui sources, which call the Chinese UI hooks
// (include/imgui/imgui_i18n.h) from TextV, CalcTextSizeA and RenderText. The preview has no
// translation table (OptiScaler/menu/i18n.cpp is not part of this project), so the hooks are
// no-ops here and every string stays as written.

#include <imgui/imgui_i18n.h>
#include "menu/i18n_tr.h"

const char* Tr(const char* text) { return text; }
const char* TrQuiet(const char* text) { return text; }

extern "C"
{
    const char* ImGuiI18n_Translate(const char* text) { return text; }

    const char* ImGuiI18n_TranslateRange(const char* begin, const char*, int* out_len)
    {
        if (out_len != nullptr)
            *out_len = 0;
        return begin;
    }

    bool ImGuiI18n_Enabled() { return false; }

    void ImGuiI18n_BeginFrame() {}
}
