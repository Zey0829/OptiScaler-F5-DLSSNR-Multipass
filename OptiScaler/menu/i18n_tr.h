#pragma once

#include <cstdint>
#include <string_view>

// Translate a string that is about to be passed as a printf argument.
//
// ImGui translates the format string of ImGui::Text, and the joined result is looked up again when
// it is drawn, but a value that is built in C++ and handed in as a %s stays exactly as it was
// written. Where a status line mixes a translated template with English values
// (Text("Status: [%s]: %s", StatusLabel(...), ReasonText(...))), the values go through this first.
//
// It is the same lookup the overlay uses for everything else, so a value that has no translation
// comes back unchanged. The returned pointer is valid until the next ImGuiI18n_BeginFrame(): a
// table hit is static storage, but a rule hit lives in the per-frame arena.
const char* Tr(const char* text);

// The same lookup without the missing-text log. For a caller that probes a composed text as a
// whole and then looks its lines up one by one: a failed whole probe is not a missing line when
// the lines translate.
const char* TrQuiet(const char* text);

// True when `text` holds a Chinese ideograph (U+4E00..U+9FFF). Multi-byte UTF-8 that is not an
// ideograph (arrows U+2190.., ellipsis U+2026, bullets, full-width punctuation) does not count:
// English text with a single arrow or ellipsis in it is still English. Invalid or truncated
// sequences are skipped, not treated as ideographs.
inline bool HasCjkIdeograph(std::string_view text)
{
    for (size_t i = 0; i < text.size(); ++i)
    {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        if (lead < 0xE0)
            continue;

        if (i + 2 >= text.size())
            return false; // nothing after a truncated 3-byte lead can be a complete ideograph

        const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
        const unsigned char b2 = static_cast<unsigned char>(text[i + 2]);
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80)
            continue; // not a valid 3-byte sequence; try the next byte

        if (lead >= 0xE4 && lead <= 0xE9)
        {
            const std::uint32_t code = (static_cast<std::uint32_t>(lead & 0x0F) << 12) |
                                       (static_cast<std::uint32_t>(b1 & 0x3F) << 6) |
                                       static_cast<std::uint32_t>(b2 & 0x3F);
            if (code >= 0x4E00 && code <= 0x9FFF)
                return true;
        }

        i += 2; // skip the continuation bytes of the sequence just checked
    }

    return false;
}
