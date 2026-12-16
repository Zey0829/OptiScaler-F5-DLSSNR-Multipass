// Shared prefix rules for status lines composed in C++ ("Active: " + name + " on " + gpu).
// Included by menu/i18n.cpp and by the render-check harness. Values are u8 literals: the
// project does not set /utf-8, so a plain narrow literal with a full-width character would be
// re-encoded to the ANSI code page at compile time and reach the overlay as invalid UTF-8.
struct PrefixRule
{
    const char* en;
    const char8_t* zh;
};

static const PrefixRule kPrefixes[] = {
    // Empty row keeps the array valid while no prefix rules are defined; the lookup skips it.
    { "", u8"" },
};
