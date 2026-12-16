// The Chinese lookup rules (OptiScaler/menu/i18n_lookup.inc): exact rows, templates, fragments,
// structural rules, budgets, depth limit and the arena lifetime. No GPU, no Windows.
#include "menu/i18n_tr.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct Pair
{
    const char* en;
    const char8_t* zh;
};

constexpr Pair kPairs[] = {
    { "Exact row", u8"精确行" },
    { "Pass %s uses Preset %s: %s", u8"通道 %s 使用预设 %s：%s" },
    { "Pass %d uses Preset A", u8"第 %d 通道使用预设 A" },
    { "reading %s (%d)", u8"正在读取 %s（%d）" },
    { "No pass runs Preset A: ", u8"没有通道运行预设 A：" },
    { " is not used", u8"未被使用" },
    { "Standing aside", u8"让位" },
    { "Latency", u8"延迟" },
    { "Reflex", u8"Reflex" },
    { "Use the Vulkan upscaler", u8"使用 Vulkan 超分器" },
    { "FSR", u8"FSR" },
    { "Base", u8"底" },
    // Kept last so the array stays valid; the lookup skips it.
    { "", u8"" },
};

constexpr size_t kPairCount = sizeof(kPairs) / sizeof(kPairs[0]);

const char* LookupExact(std::string_view text)
{
    for (size_t i = 0; i < kPairCount; i++)
        if (kPairs[i].en[0] != '\0' && text == kPairs[i].en)
            return reinterpret_cast<const char*>(kPairs[i].zh);
    return nullptr;
}

struct PrefixRule
{
    const char* en;
    const char8_t* zh;
};

static const PrefixRule kPrefixes[] = {
    { "Active: ", u8"生效：" },
    { "", u8"" },
};

#include "menu/i18n_lookup.inc"

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
    if (!ok)
    {
        std::printf("FAIL: %s\n", what.c_str());
        failures++;
    }
}

static std::string Translate(std::string_view text, const char* wantRule = nullptr, bool expectHit = true)
{
    int length = 0;
    const char* out = LookupWithRules(text, &length, 0);
    if (!expectHit)
    {
        expect(out == nullptr, "no translation expected for: " + std::string(text));
        return {};
    }

    if (out == nullptr)
    {
        expect(false, "translation expected for: " + std::string(text));
        return {};
    }

    std::string result(out, static_cast<size_t>(length));
    if (wantRule != nullptr)
        expect(std::string(gLastRule) == wantRule,
               std::string("rule for '") + std::string(text) + "' is '" + gLastRule + "', wanted '" + wantRule + "'");
    return result;
}

static void ExpectTranslation(std::string_view text, const char8_t* expected, const char* rule = nullptr)
{
    const std::string got = Translate(text, rule);
    if (!got.empty())
        expect(got == reinterpret_cast<const char*>(expected),
               std::string("'") + std::string(text) + "' -> '" + got + "', wanted '" +
                   reinterpret_cast<const char*>(expected) + "'");
}

int main()
{
    // The shared CJK check: ideographs only, not arrows, ellipsis, bullets or full-width punctuation.
    expect(!HasCjkIdeograph(reinterpret_cast<const char*>(u8"→…•±：，")), "arrows and punctuation are not ideographs");
    expect(!HasCjkIdeograph("Hello, world"), "ASCII is not an ideograph");
    expect(HasCjkIdeograph(reinterpret_cast<const char*>(u8"中文")), "Han characters are ideographs");
    expect(HasCjkIdeograph(reinterpret_cast<const char*>(u8"一")), "U+4E00 counts");
    expect(!HasCjkIdeograph("\xE4\xB8"), "a truncated 3-byte sequence is not an ideograph");
    expect(!ContainsCjk(reinterpret_cast<const char*>(u8"→：")), "ContainsCjk rejects non-ideograph UTF-8");
    expect(ContainsCjk(reinterpret_cast<const char*>(u8"标签")), "ContainsCjk accepts ideographs");

    // Exact rows and the table's rule shapes.
    ExpectTranslation("Exact row", u8"精确行", "exact");
    ExpectTranslation("Pass A uses Preset B: C", u8"通道 A 使用预设 B：C", "template");
    ExpectTranslation("Pass 3 uses Preset A", u8"第 3 通道使用预设 A", "template");
    ExpectTranslation("reading Model B (7)", u8"正在读取 Model B（7）", "template");
    ExpectTranslation("Active: Exact row", u8"生效：精确行");
    ExpectTranslation("No pass runs Preset A: Exact row", u8"没有通道运行预设 A：精确行");
    ExpectTranslation("Exact row is not used", u8"精确行未被使用");
    ExpectTranslation("[Standing aside]", u8"让位");
    ExpectTranslation("Latency: Reflex", u8"延迟：Reflex");
    ExpectTranslation("Use the Vulkan upscaler (FSR)", u8"使用 Vulkan 超分器（FSR）");
    ExpectTranslation("Latency, Reflex", u8"延迟，Reflex");

    // A translated head only runs when the part before the full-width colon is Chinese; an arrow is
    // not Chinese, so "→：Exact row" goes through the ordinary head/tail rule instead.
    {
        gLookupBudget = kLookupBudget;
        gMatchBudget = kMatchBudget;
        std::string out;
        expect(!TryTranslatedHead(std::string_view(reinterpret_cast<const char*>(u8"→：Exact row")), out, 0),
               "an arrow before the full-width colon does not trigger the translated-head rule");
        expect(TryTranslatedHead(std::string_view(reinterpret_cast<const char*>(u8"标签：Exact row")), out, 0) &&
                   out == reinterpret_cast<const char*>(u8"标签：精确行"),
               "Chinese before the full-width colon translates the tail");
    }
    ExpectTranslation("标签：Exact row", u8"标签：精确行");

    // Depth limit: three bracket layers resolve, a fourth runs past kMaxDepth and fails.
    ExpectTranslation("[[[Base]]]", u8"底");
    Translate("[[[[Base]]]]", nullptr, false);

    // Lookup budget: a long list of unknown parts must stop spending and return no translation.
    {
        std::string many = "unknown";
        for (int i = 0; i < 600; i++)
            many += ", unknown";
        const auto start = std::chrono::steady_clock::now();
        Translate(many, nullptr, false);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        expect(gLookupBudget < 0, "the list exhausted the lookup budget");
        expect(elapsed.count() < 2000, "an exhausted lookup returns promptly");
    }

    // Match budget: a template with many possible separator positions stops at kMatchBudget.
    {
        std::string many = "Pass X";
        for (int i = 0; i < 12000; i++)
            many += " uses Preset X";
        const auto start = std::chrono::steady_clock::now();
        Translate(many, nullptr, false);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        expect(gMatchBudget < 0, "the template search exhausted the match budget");
        expect(elapsed.count() < 2000, "an exhausted template search returns promptly");
    }

    // The arena keeps every one of this frame's rule hits intact while many more are made, and the
    // next frame starts from the first slot again without freeing the storage.
    {
        ResetArena();
        struct Held
        {
            const char* pointer;
            std::string expected;
        };
        std::vector<Held> held;
        std::set<const char*> addresses;
        for (int i = 0; i < 600; i++)
        {
            const std::string input = "No pass runs Preset A: item " + std::to_string(i);
            const std::string expected = reinterpret_cast<const char*>(u8"没有通道运行预设 A：") + std::string("item ") +
                                         std::to_string(i);
            int length = 0;
            const char* out = LookupWithRules(input, &length, 0);
            expect(out != nullptr, "arena lookup " + std::to_string(i));
            if (out == nullptr)
                continue;
            expect(std::string(out, static_cast<size_t>(length)) == expected, "arena lookup content " + std::to_string(i));
            held.push_back({ out, expected });
            addresses.insert(out);
        }
        expect(held.size() == 600, "all 600 arena lookups returned");
        expect(addresses.size() == held.size(), "each lookup gave its own arena slot");
        for (const Held& entry : held)
            expect(entry.pointer != nullptr && std::strcmp(entry.pointer, entry.expected.c_str()) == 0,
                   "an earlier pointer is unchanged after later translations");

        ResetArena();
        ExpectTranslation("[Standing aside]", u8"让位");
    }

    if (failures != 0)
    {
        std::printf("FAILED: %d\n", failures);
        return 1;
    }
    std::printf("OK\n");
    return 0;
}
