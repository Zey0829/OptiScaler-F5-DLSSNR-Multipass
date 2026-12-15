// x64 MSVC: cl /std:c++20 /EHsc /W4 /WX /O2 tests/nr_kernel_set_smoke.cpp
// Live kernel sets (OptiScaler/dlssnr/DlssNr_KernelSetRules.h): folder name rules, which folders are listed, when the
// Kernels page shows, the rebuild key and the status text in the menu's words (never "Active" unless the last create
// was for the latched set, succeeded and the forwarder says it applied it).
#include "../OptiScaler/dlssnr/DlssNr_KernelSetRules.h"

#include <cstdio>

using namespace DlssNr::KernelSetRules;

static int failures = 0;
#define CHECK(c)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(c))                                                                                                      \
        {                                                                                                              \
            printf("FAIL line %d: %s\n", __LINE__, #c);                                                                \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

// A Neural Rendering that is on and built with V7b on an RTX 3070
static StatusInput Active()
{
    StatusInput in;
    in.configured = "V7b";
    in.latched = "V7b";
    in.nrOn = true;
    in.state = 1;
    in.sm = 86;
    in.gpu = "RTX 3070";
    in.builtWith = "V7b";
    in.featureBuilt = true;
    return in;
}

int main()
{
    // Plain folder names only
    CHECK(ValidName("V7"));
    CHECK(ValidName("my set-2"));
    CHECK(!ValidName(""));
    CHECK(!ValidName(".."));
    CHECK(!ValidName("a..b"));
    CHECK(!ValidName("a/b"));
    CHECK(!ValidName("a\\b"));
    CHECK(!ValidName("C:x"));
    CHECK(!ValidName(" lead"));
    CHECK(!ValidName("trail."));
    CHECK(!ValidName(std::string(65, 'a')));

    // Base: empty or auto, any case; a bad name is Base for the forwarder
    CHECK(IsBase("") && IsBase("auto") && IsBase("AUTO") && !IsBase("V7"));
    CHECK(Effective("").empty() && Effective("Auto").empty());
    CHECK(Effective("V7") == "V7");
    CHECK(Effective("..\\x").empty());

    // Listing: manifest needed, valid names, sorted; a chosen name finds its folder whatever the case
    std::vector<Folder> folders { { "V8", true }, { "V7", true }, { "empty", false }, { "bad/name", true } };
    const auto names = List(folders);
    CHECK(names.size() == 2 && names[0] == "V7" && names[1] == "V8");
    CHECK(Listed(names, "v8") == "V8" && Listed(names, "V7") == "V7" && Listed(names, "V9").empty());

    // The Base pack (host_kernels) is the page's own table of Base's kernels, not a set the list offers; with only it the
    // page still shows (the table of Base is on it)
    {
        std::vector<Folder> withBase { { "V8", true }, { "Base", true, true }, { "My Base", true } };
        const auto listed = List(withBase);
        CHECK(listed.size() == 2 && listed[0] == "My Base" && listed[1] == "V8");
        CHECK(HasHostPack(withBase) && !HasHostPack(folders));
        CHECK(PageSetCount(withBase) == 3 && PageSetCount(folders) == 2);
        const std::vector<Folder> only { { "Base", true, true } };
        CHECK(List(only).empty() && PageSetCount(only) == 1 && PageVisible(true, PageSetCount(only), ""));
        CHECK(!PageVisible(true, PageSetCount({}), ""));
    }

    // Page visibility: needs the exports and a set, but a chosen set keeps it even with an old forwarder
    CHECK(!PageVisible(false, 3, ""));
    CHECK(!PageVisible(true, 0, ""));
    CHECK(PageVisible(true, 1, ""));
    CHECK(PageVisible(true, 0, "V7"));
    CHECK(PageVisible(false, 0, "V7"));
    // Engine sets need none of the forwarder's exports: a page that has one shows without asking the forwarder, and
    // the forwarder is asked only when an ordinary set could use the answer
    {
        int probes = 0;
        const auto probe = [&](bool answer)
        {
            return [&probes, answer]
            {
                ++probes;
                return answer;
            };
        };
        CHECK(PageVisibleFor(3, 0, "", probe(false)) &&
              probes == 0); // engine sets only, older forwarder: shows, no probe
        CHECK(!PageVisibleFor(0, 0, "", probe(true)) && probes == 0);  // nothing listed: no page, no probe
        CHECK(!PageVisibleFor(0, 2, "", probe(false)) && probes == 1); // ordinary sets: the probe decides
        CHECK(PageVisibleFor(0, 2, "", probe(true)) && probes == 2);
        CHECK(PageVisibleFor(0, 0, "V7", probe(false)) && probes == 2); // a set chosen keeps the page
    }
    // The weights card is on exactly one page, whatever hides or shows the Kernels page or greys the sets in it
    for (const bool visible : { false, true })
        for (const size_t usable : { size_t(0), size_t(2) })
            for (const char* configured : { "", "V7" })
                CHECK(WeightsCardOnKernelsPage(visible, usable, configured) !=
                      WeightsCardOnPassesPage(visible, usable, configured));
    CHECK(WeightsCardOnPassesPage(PageVisible(false, 3, ""), 3, "")); // no forwarder exports: the Passes page has it
    CHECK(WeightsCardOnPassesPage(PageVisible(true, 0, ""), 0, ""));  // no sets: the Passes page has it
    CHECK(WeightsCardOnKernelsPage(PageVisible(true, 1, ""), 1, ""));
    // A page that only holds engine sets nobody chose (the folder may be missing, the GPU refused): the card stays
    // where it was, the page is still there to say why
    CHECK(PageVisible(true, 3, "") && WeightsCardOnPassesPage(true, 0, ""));
    // A set already chosen keeps the card on the page (the player may be about to go back to Base there)
    CHECK(WeightsCardOnKernelsPage(true, 0, "NVFP4 (RTX 50)"));
    CHECK(WeightsCardOnKernelsPage(true, 1, ""));

    // Rebuild key follows the latched set
    CHECK(BuiltKey("w", "") == BuiltKey("w", "auto"));
    CHECK(BuiltKey("w", "") != BuiltKey("w", "V7"));
    CHECK(BuiltKey("w", "V7") != BuiltKey("w", "V8"));

    // The latch: first look takes the setting, then it holds while on, follows while off, and a flip of the switch (even
    // off and on inside one frame) takes the setting at once
    Latch latch;
    auto first = LatchStep(latch, true, 0, "V7");
    CHECK(first.switched && !first.setChanged && latch.set == "V7");
    auto held = LatchStep(latch, true, 0, "V8"); // on, nobody flipped: a profile load does not move it
    CHECK(!held.switched && !held.setChanged && latch.set == "V7");
    auto off = LatchStep(latch, false, 0, "V8"); // seen off: follows the setting
    CHECK(!off.switched && off.setChanged && latch.set == "V8");
    auto again = LatchStep(latch, false, 0, "V8");
    CHECK(!again.setChanged && latch.set == "V8");
    auto quick = LatchStep(latch, true, 2, "V7"); // off, changed, on inside one frame: epoch moved twice
    CHECK(quick.switched && quick.setChanged && latch.set == "V7");
    auto same = LatchStep(latch, true, 4, "V7"); // flipped, same set: failed create forgotten, nothing parked
    CHECK(same.switched && !same.setChanged);
    auto toBase = LatchStep(latch, false, 4, ""); // off: going back to Base always works
    CHECK(toBase.setChanged && latch.set.empty());

    // The same name with another recipe is another set: the latch follows a changed hash while Neural Rendering is off,
    // the built key carries it, and a held-back set says so
    {
        Latch l;
        LatchStep(l, false, 0, "My V8b", "aa");
        CHECK(l.set == "My V8b" && l.hash == "aa");
        auto next = LatchStep(l, false, 0, "My V8b", "bb");
        CHECK(next.setChanged && l.hash == "bb");
        auto stay = LatchStep(l, true, 0, "My V8b", "cc"); // on: held, nothing moves
        CHECK(!stay.setChanged && l.hash == "bb");
        CHECK(BuiltKey("w", "My V8b", "aa") != BuiltKey("w", "My V8b", "bb"));
        CHECK(BuiltKey("w", "V8b", "") == BuiltKey("w", "V8b"));
        // Try again gives a new key for the same set and recipe (the refused build is made again), none for Base
        CHECK(BuiltKey("w", "My V8b", "aa", 1) != BuiltKey("w", "My V8b", "aa", 0));
        CHECK(BuiltKey("w", "My V8b", "aa", 2) != BuiltKey("w", "My V8b", "aa", 1));
        CHECK(BuiltKey("w", "", "", 3) == BuiltKey("w", ""));
        CHECK(BuiltKey("w", "My V8b", "aa", 0) == BuiltKey("w", "My V8b", "aa"));
        StatusInput held = Active();
        held.heldBack = true;
        const auto s = StatusFor(held);
        CHECK(s.retry && s.text.find("did not start properly") != std::string::npos);
    }

    // The lock is the player's switch
    CHECK(Locked(true) && !Locked(false));

    // Generations
    CHECK(GpuGeneration(75) == "RTX 20" && GpuGeneration(86) == "RTX 30" && GpuGeneration(89) == "RTX 40" &&
          GpuGeneration(120) == "RTX 50" && GpuGeneration(61).empty());

    // Reasons in the menu's words
    CHECK(PlainReason("set V7 has no code for this GPU (sm_89)", 89).text ==
          "this GPU has no kernels in this set (RTX 40)");
    CHECK(PlainReason("the loaded model DLL is not the known base", 86).text ==
          "kernel sets need a model DLL with plain FP16 kernels (used by some modified DLSS-NR DLLs), version 310.9.16");
    CHECK(PlainReason("this set was made for another model DLL build", 86).text.find("another build") !=
          std::string::npos);
    CHECK(PlainReason("this set was made for another model DLL build: it needs the ShortFuse compat FP16 model DLL (the "
                      "signed NVIDIA DLL runs the Base kernels only)",
                      120)
              .text.find("compat FP16 model DLL") != std::string::npos);
    CHECK(PlainReason("this Base pack does not say which model DLL it was made from; make it again with the Kernels kit", 120)
              .text.find("Kernels kit") != std::string::npos);
    const Reason damaged = PlainReason("module3.bin is damaged (CRC32 does not match its manifest)", 86);
    CHECK(damaged.text == "module3.bin is damaged. Copy the nr_kernels folder again" && damaged.retry);
    CHECK(PlainReason("module3.bin is missing", 86).retry);
    CHECK(PlainReason("set.txt is not a usable manifest", 86).retry);
    CHECK(PlainReason("not enough memory for this set", 86).text == "not enough free memory for this set");
    CHECK(PlainReason("Vulkan is not supported yet", 86).text == "Kernel sets work in DirectX 12 games only");

    // Status
    StatusInput in;
    CHECK(StatusFor(in).text == "Base: the DLL's own kernels");
    in.configured = "V7b"; // Neural Rendering off, a set chosen
    CHECK(StatusFor(in).text == "Chosen: V7b. Turn on Neural Rendering to use it.");
    // A saved set that cannot run (card or folder) is not offered as one to turn on
    in.greyReason = "NVFP4 needs an RTX 50 GPU (this is RTX 40)";
    CHECK(StatusFor(in).text == "Chosen: V7b. NVFP4 needs an RTX 50 GPU (this is RTX 40). Base runs instead." &&
          StatusFor(in).text.find("Turn on") == std::string::npos);
    in.greyReason.clear();
    in = Active();
    CHECK(StatusFor(in).text == "Active: V7b on RTX 3070" && StatusFor(in).severity == Severity::Good);
    CHECK(StatusFor(in).note.empty());
    in.sm = 120; // RTX 50 runs FP8 natively
    CHECK(StatusFor(in).note == "This set is slower than Base on RTX 50");
    in.hostKernels = true; // "My Base" runs the DLL's own kernels: nothing slower than Base to say
    CHECK(StatusFor(in).note.empty() && StatusFor(in).severity == Severity::Good);
    in = Active();
    in.builtWith = "V8"; // the last create was for another set: not "Active"
    CHECK(StatusFor(in).severity != Severity::Good && StatusFor(in).text == "Restarting Neural Rendering");
    in = Active();
    in.featureBuilt = false;
    CHECK(StatusFor(in).text == "Restarting Neural Rendering");
    in = Active();
    in.state = 0; // Base ran although a set was latched: never "Active"
    CHECK(StatusFor(in).severity != Severity::Good);
    in = Active();
    in.createFailed = true; // the create returned nothing: never "Active" whatever the forwarder says
    CHECK(StatusFor(in).severity == Severity::Error && StatusFor(in).text.find("did not start") != std::string::npos);
    in = Active();
    in.configured = "V8"; // changed behind the lock (a profile load): said, and not applied
    CHECK(StatusFor(in).text == "Chosen: V8. Turn Neural Rendering off and on to use it.");
    in = Active();
    in.configured = "";
    CHECK(StatusFor(in).text.find("Turn Neural Rendering off and on") != std::string::npos);
    in = Active();
    in.state = -1;
    in.reason = "set V7b has no code for this GPU (sm_89; it has sm_86)";
    in.sm = 89;
    CHECK(StatusFor(in).text == "Base is running: this GPU has no kernels in this set (RTX 40)" &&
          StatusFor(in).severity == Severity::Warning && !StatusFor(in).retry);
    in.reason = "module1.bin is damaged (CRC32 does not match its manifest)";
    CHECK(StatusFor(in).retry && StatusFor(in).text.find("module1.bin is damaged") != std::string::npos);
    in.state = -3; // held back: the forwarder's reason when it gave one, else plain words (no count of starts)
    CHECK(StatusFor(in).retry && StatusFor(in).text.find("module1.bin is damaged") != std::string::npos);
    in.reason.clear();
    CHECK(StatusFor(in).text == "Base is running: this set did not start properly." && StatusFor(in).retry);
    in.state = -2;
    CHECK(StatusFor(in).severity == Severity::Error);
    in = Active();
    in.state = -1;
    in.reason = "Vulkan is not supported yet";
    CHECK(StatusFor(in).text == "Kernel sets work in DirectX 12 games only; Base is running");
    in = Active();
    in.reachesModel = false;
    CHECK(StatusFor(in).text == "Kernel sets work in DirectX 12 games only; Base is running");
    in = Active();
    in.forwarderOld = true;
    CHECK(StatusFor(in).text.find("too old") != std::string::npos);
    in = Active();
    in.configured = "a/b";
    CHECK(StatusFor(in).severity == Severity::Warning);

    // G7: "Base" in the ini means Base, unless the player has an ordinary set folder of that name
    {
        CHECK(IsBase("Base") && IsBase("base") && Effective("Base").empty());
        g_baseNameMeansBase = false;
        CHECK(!IsBase("Base") && Effective("Base") == "Base" && IsBase("auto") && IsBase(""));
        g_baseNameMeansBase = true;
    }
    // G9: a damaged Base pack is not listed as a second "Base"; an ordinary set of that name is
    {
        CHECK(IsHostPack("Base", true, true));
        CHECK(IsHostPack("base", false, false)); // set.txt cannot be read
        CHECK(!IsHostPack("Base", true, false)); // an ordinary set that happens to be called Base
        CHECK(!IsHostPack("V8", false, false));
        std::vector<Folder> folders { { "Base", true, IsHostPack("Base", false, false) }, { "V8", true, false } };
        CHECK(List(folders) == std::vector<std::string> { "V8" });
        CHECK(!HasHostPack({ { "Base", false, false } }));
    }
    // G2: the answer about edited kernels belongs to the set the last create was built with
    {
        CHECK(RegsStatusShown(1, "", "", false));
        CHECK(!RegsStatusShown(2, "", "My Base", true)); // the Base table after My Base ran
        CHECK(!RegsStatusShown(3, "", "My Base", false));
        CHECK(RegsStatusShown(3, "My Base", "my base", false));
        CHECK(!RegsStatusShown(2, "My Base", "My Base", false)); // running is said only while Neural Rendering is on
        CHECK(RegsStatusShown(2, "My Base", "My Base", true));
        CHECK(!RegsStatusShown(2, "My V8", "My Base", true));
        CHECK(RegsStatusShown(4, "My V8", "My V8", false));
    }
    // G6: a forwarder without the host_kernels export cannot edit Base
    {
        StatusInput h = Active();
        h.configured = "My Base";
        h.latched = "My Base";
        h.hostKernels = true;
        h.hostForwarderOld = true;
        CHECK(StatusFor(h).text.find("too old to edit Base") != std::string::npos);
        h.hostForwarderOld = false;
        CHECK(StatusFor(h).text.find("too old") == std::string::npos);
    }

    printf(failures ? "FAILED\n" : "OK\n");
    return failures ? 1 : 0;
}
