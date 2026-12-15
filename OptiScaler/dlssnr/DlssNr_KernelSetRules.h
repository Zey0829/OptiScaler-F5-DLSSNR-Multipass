#pragma once
// Live kernel sets: [DlssNr] KernelSet = the folder name of a set in OptiScaler\nr_kernels, empty or
// "auto" = Base, the model DLL's own kernels. Plain rules, no config and no ImGui, so tests/nr_kernel_set_smoke.cpp
// runs them: which folder names are accepted, which folders are listed, when the Kernels page shows, the rebuild key
// and the status text.
//
// The set can only be changed while Neural Rendering is off: it is latched when the player's switch is flipped (or the
// switch is seen off), so every pass and every DLSS feature built after that uses the same one.

#include "DlssNr_EngineRules.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace DlssNr::KernelSetRules
{
inline bool EqualsNoCase(std::string_view a, std::string_view b)
{
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char l, char r)
                      { return std::tolower((unsigned char) l) == std::tolower((unsigned char) r); });
}

// Only a plain folder name: no separators or drive colon, no "..", nothing a path could be built from
inline bool ValidName(std::string_view name)
{
    if (name.empty() || name.size() > 64 || name == "." || name.find("..") != std::string_view::npos)
        return false;
    if (name.find_first_of("\\/:*?\"<>|") != std::string_view::npos)
        return false;
    return std::none_of(name.begin(), name.end(), [](char c) { return (unsigned char) c < 32; }) &&
           name.front() != ' ' && name.back() != ' ' && name.back() != '.';
}

// "Base" in the ini means Base too, unless the player has an ordinary set folder of that name (set by whoever looks at
// the folders: the Base pack of the DLL's own kernels is not an ordinary set)
inline std::atomic<bool> g_baseNameMeansBase { true };

// The ini value says Base: empty, "auto", or "Base" (see above)
inline bool IsBase(std::string_view value)
{
    return value.empty() || EqualsNoCase(value, "auto") || (EqualsNoCase(value, "Base") && g_baseNameMeansBase.load());
}

// The folder the forwarder is asked for: empty for Base, and for a value that is not a plain folder name
inline std::string Effective(const std::string& configured)
{
    if (IsBase(configured) || !ValidName(configured))
        return {};
    return configured;
}

struct Folder
{
    std::string name;
    bool hasManifest = false; // set.txt is in it
    bool hostPack = false;    // set.txt says host_kernels=1: the Parts table of Base, not a set to choose
};

// The sets the dropdown lists: valid folder names that hold a manifest, sorted. Base is the empty choice, so its pack
// (host_kernels) is not listed; "My Base", the copy an edit writes, is.
inline std::vector<std::string> List(const std::vector<Folder>& folders)
{
    std::vector<std::string> names;
    for (const auto& f : folders)
        if (f.hasManifest && !f.hostPack && ValidName(f.name))
            names.push_back(f.name);
    std::sort(names.begin(), names.end());
    return names;
}

// The folder called Base is the pack of the DLL's own kernels when its set.txt says host_kernels=1, and also when it
// cannot be read: a damaged pack never shows up as a second "Base" in the list. An ordinary set of that name is listed.
inline bool IsHostPack(std::string_view name, bool parsed, bool hostKernels)
{
    return EqualsNoCase(name, "Base") && (!parsed || hostKernels);
}

inline bool HasHostPack(const std::vector<Folder>& folders)
{
    return std::any_of(folders.begin(), folders.end(),
                       [](const Folder& f) { return f.hasManifest && f.hostPack && ValidName(f.name); });
}

// What PageVisible counts as a set: the listed ones, and the Base pack (its table is on the page)
inline size_t PageSetCount(const std::vector<Folder>& folders)
{
    return List(folders).size() + (HasHostPack(folders) ? 1 : 0);
}

// The listed folder a chosen name means (folders are compared the way Windows does), or empty
inline std::string Listed(const std::vector<std::string>& sets, const std::string& chosen)
{
    for (const auto& s : sets)
        if (EqualsNoCase(s, chosen))
            return s;
    return {};
}

// The Kernels page: shows with the forwarder's exports and at least one set. A set already chosen keeps it visible
// (the player can still go back to Base), also when the forwarder is too old to use it (the page says so).
inline bool PageVisible(bool exportsAvailable, size_t listedSets, const std::string& configured)
{
    if (!IsBase(configured))
        return true;
    return exportsAvailable && listedSets > 0;
}

// The same with the engine sets told apart: they run on their own plugin and need none of the forwarder's exports, so a
// page that has one shows without asking the forwarder (which would load its DLL for every player, as every release
// carries three engine sets). `probe` asks the forwarder and is only called when an ordinary set could use the answer.
template <class Probe>
inline bool PageVisibleFor(size_t engineSets, size_t ordinarySets, const std::string& configured, Probe probe)
{
    if (!IsBase(configured) || engineSets > 0)
        return true;
    return ordinarySets > 0 && probe();
}

// The Model weights card has one home: the Kernels page when that page shows and has a set that moves it (`usableSets`:
// the ordinary sets and the Base pack, not the engine sets that every release carries), or a set is already chosen;
// else the Passes page. A page that only holds engine sets that are not chosen (their folder may be missing, the GPU
// may be refused) is there to say why; the weights card stays where a player without kernel sets, with an older
// forwarder or on native Vulkan finds it.
inline bool WeightsCardOnKernelsPage(bool pageVisible, size_t usableSets, const std::string& configured)
{
    return pageVisible && (usableSets > 0 || !IsBase(configured));
}
inline bool WeightsCardOnPassesPage(bool pageVisible, size_t usableSets, const std::string& configured)
{
    return !WeightsCardOnKernelsPage(pageVisible, usableSets, configured);
}

// The set Neural Rendering is latched to. It follows the setting whenever the switch is off or was flipped since the
// last look (also when it went off and on again within one frame), and stays put while it is on.
struct Latch
{
    bool valid = false;
    std::string set;  // effective name, empty = Base
    std::string hash; // the recipe the set had when it was latched ("" for Base)
    unsigned seenEpoch = 0;
};

struct LatchResult
{
    bool setChanged = false; // the latched set is not the one it was: what was built with the old one must go
    bool switched = false;   // the switch was flipped (or the first look): a failed create is forgotten
};

// False while the step would do nothing (Neural Rendering on, switch not flipped): the caller then need not read the
// recipe file for it.
inline bool LatchDue(const Latch& latch, bool nrOn, unsigned switchEpoch)
{
    return !(latch.valid && nrOn && switchEpoch == latch.seenEpoch);
}

// `recipeHash` is the hash of the set's own set.txt as read now: the same name with another recipe (the player edited
// "My V8b" a second time) is another set, built again.
inline LatchResult LatchStep(Latch& latch, bool nrOn, unsigned switchEpoch, const std::string& configured,
                             const std::string& recipeHash = std::string())
{
    LatchResult r;
    if (!LatchDue(latch, nrOn, switchEpoch))
        return r;
    r.switched = !latch.valid || switchEpoch != latch.seenEpoch;
    latch.seenEpoch = switchEpoch;
    const std::string want = Effective(configured);
    const std::string hash = want.empty() ? std::string() : recipeHash;
    r.setChanged = latch.valid && (want != latch.set || hash != latch.hash);
    latch.set = want;
    latch.hash = hash;
    latch.valid = true;
    return r;
}

// The key the renderers compare to know when to rebuild: weights sets and the kernel set (with its recipe) the features
// were latched with
// `retries`: how many times the player pressed Try again; a set that was refused built Base, and the same name and
// recipe must still give a new build the next time it is tried
inline std::string BuiltKey(const std::string& weightsKey, const std::string& latched,
                            const std::string& recipeHash = std::string(), unsigned retries = 0)
{
    const std::string set = Effective(latched);
    return weightsKey + "|k=" + set + (set.empty() || recipeHash.empty() ? std::string() : "|r=" + recipeHash) +
           (set.empty() || retries == 0 ? std::string() : "|t=" + std::to_string(retries));
}

// Looks for the GPU generation of a CUDA architecture number (10 * major + minor)
inline std::string GpuGeneration(int sm)
{
    switch (sm)
    {
    case 75:
        return "RTX 20";
    case 86:
    case 87:
        return "RTX 30";
    case 89:
        return "RTX 40";
    case 100:
    case 101:
    case 120:
        return "RTX 50";
    default:
        return {};
    }
}

inline bool IsRtx50(int sm) { return sm >= 100; }

enum class Severity
{
    Normal,
    Good,
    Warning,
    Error
};

// The forwarder's reason for a refusal, in plain words (the words after "Base is running: ")
struct Reason
{
    std::string text;
    bool retry = false; // reading the files again may help
};

inline Reason PlainReason(const std::string& raw, int sm)
{
    auto has = [&](const char* text) { return raw.find(text) != std::string::npos; };
    // Which file: the reason starts with its name ("module3.bin is damaged ...")
    const std::string file = raw.substr(0, raw.find(' '));
    if (has("no code for this GPU"))
    {
        const std::string gen = GpuGeneration(sm);
        return { "this GPU has no kernels in this set" + (gen.empty() ? std::string() : " (" + gen + ")"), false };
    }
    if (has("needs the ShortFuse compat"))
        return { "this set needs the compat FP16 model DLL; the signed NVIDIA DLL runs the Base kernels only", false };
    if (has("another model DLL build"))
        return { "this set was made for another build of the model DLL", false };
    if (has("not the known base") || has("unexpected bytes") || has("SizeofResource") || has("weights hook"))
        return { "kernel sets need a model DLL with plain FP16 kernels (used by some modified DLSS-NR DLLs), version "
                 "310.9.16",
                 false };
    if (has("is damaged") || has("has the wrong size") || has("is missing") || has("could not be read"))
        return { file + " is damaged. Copy the nr_kernels folder again", true };
    if (has("set.txt") || has("manifest") || has("outside the pack") || has("not a kernel container") ||
        has("not usable"))
        return { "the set's files are damaged. Copy the nr_kernels folder again", true };
    if (has("Vulkan") || has("D3D11"))
        return { "Kernel sets work in DirectX 12 games only", false };
    if (has("not enough memory") || has("within 2 GB"))
        return { "not enough free memory for this set", false };
    if (has("CUDA") || has("adapter is not"))
        return { "the GPU's architecture could not be read", false };
    return { raw.empty() ? std::string("the set could not be applied") : raw, false };
}

struct Status
{
    std::string text;
    Severity severity = Severity::Normal;
    bool retry = false; // show [ Try again ]
    std::string note;   // a second line, empty for none (RTX 50)
};

struct StatusInput
{
    std::string configured;    // [DlssNr] KernelSet as the player has it
    std::string latched;       // the set the features are latched to (empty = Base)
    bool nrOn = false;         // the player's Neural Rendering switch
    bool forwarderOld = false; // the forwarder has no kernel set exports
    bool reachesModel = true;  // D3D12 path (native, or bridged); false on native Vulkan or plain D3D11
    int state =
        0; // dlssnr_kernels_state after the last create: 0 Base, 1 applied, -1 refused, -2 stuck, -3 refused earlier
    std::string reason;              // the forwarder's reason for a refusal
    int sm = 0;                      // the GPU architecture the forwarder checked (0 = not yet)
    std::string gpu;                 // the adapter's name, for "Active: V8b on <gpu>"
    std::string builtWith;           // the kernel set the last create was asked for (empty = Base)
    bool hostKernels = false;        // the latched set runs the DLL's own kernels ("My Base")
    bool featureBuilt = false;       // a create has run since the game started
    bool createFailed = false;       // the last create returned no feature
    bool engineSet = false;          // the latched set is an engine set (its own plugin, DlssNr_EngineRules.h)
    EngineRules::EngineInput engine; // what the engine set reports, used when engineSet
    bool heldBack = false;           // a dead session did not get through this set's safe start: Base runs
    bool hostForwarderOld = false;   // the forwarder cannot run "My Base" (no host_kernels export)
    std::string greyReason; // the chosen engine set is greyed in the list (card or folder): why, in the page's words
};

// What the Parts card says about the forwarder's last answer (dlssnr_kernels_regs_status): 1 building, 2 the edited
// kernels run, 3 / 4 the old value was kept. 2, 3 and 4 only for the set the last create was built with (not for Base
// after "My Base" ran), and 2 only while Neural Rendering is on.
inline bool RegsStatusShown(int code, const std::string& shownSet, const std::string& builtWith, bool nrOn)
{
    if (code == 1)
        return true;
    if (code < 2 || code > 4 || shownSet.empty() || !EqualsNoCase(shownSet, builtWith))
        return false;
    return code != 2 || nrOn;
}

// The set can only be changed while Neural Rendering is off
inline bool Locked(bool nrOn) { return nrOn; }

// Decided by what the forwarder reported for the last create, never by the setting. "Active" only when the create was
// for the latched set, succeeded, and the forwarder says it applied the set.
inline Status StatusFor(const StatusInput& in)
{
    const std::string want = Effective(in.configured);
    if (!IsBase(in.configured) && want.empty())
        return { "'" + in.configured + "' is not a plain folder name. Base is running.", Severity::Warning };
    // An engine set needs none of the forwarder's kernel set exports (Preset B passes still use the forwarder as it is)
    if (in.forwarderOld && !want.empty() && !in.engineSet)
        return { "Base is running: the forwarder (nvngx.dll_dlssnr.dll) is too old for kernel sets. Copy the one from "
                 "this build.",
                 Severity::Warning };
    if (in.hostForwarderOld && in.hostKernels && !want.empty())
        return {
            "Base is running: the forwarder (nvngx.dll_dlssnr.dll) is too old to edit Base. Copy the one from this "
            "build.",
            Severity::Warning
        };
    if (!in.reachesModel && !want.empty())
        return { "Kernel sets work in DirectX 12 games only; Base is running", Severity::Warning };
    // A set a dead session did not get through (DlssNr_SafeStart.h): only Try again (or another recipe) lets it run
    if (in.heldBack && !want.empty())
        return { "Base is running: " + want + " did not start properly. Pick Try again to run it once more.",
                 Severity::Warning, true };
    if (!in.nrOn)
    {
        if (want.empty())
            return { "Base: the DLL's own kernels", Severity::Normal };
        // A set that cannot run here (its folder is missing, the card is too old) must not be offered as one to turn on
        if (!in.greyReason.empty())
            return { "Chosen: " + want + ". " + in.greyReason + ". Base runs instead.", Severity::Warning };
        return { "Chosen: " + want + ". Turn on Neural Rendering to use it.", Severity::Normal };
    }
    const std::string latched = Effective(in.latched);
    if (want != latched)
        return { "Chosen: " + want + ". Turn Neural Rendering off and on to use it.", Severity::Normal };
    if (latched.empty())
        return { "Base: the DLL's own kernels", Severity::Normal };
    if (in.engineSet)
    {
        const EngineRules::EngineStatus e = EngineRules::StatusFor(in.engine);
        return { e.text, (Severity) e.severity, e.retry };
    }
    if (!in.featureBuilt || in.builtWith != latched)
        return { "Restarting Neural Rendering", Severity::Normal };
    if (in.createFailed)
        return { "Neural Rendering did not start with " + latched +
                     ". Turn it off, choose another set or Base, and turn it on again.",
                 Severity::Error };
    if (in.state == 1)
    {
        Status s { "Active: " + latched + (in.gpu.empty() ? std::string() : " on " + in.gpu), Severity::Good };
        if (IsRtx50(in.sm) && !in.hostKernels)
            s.note = "This set is slower than Base on RTX 50";
        return s;
    }
    if (in.state == -2)
        return { "Base is running: the model DLL could not be put back after an earlier set. Restart the game.",
                 Severity::Error };
    if (in.state == -3)
    {
        // The forwarder's own words for why this set did not start, when it gave any
        if (!in.reason.empty())
        {
            const Reason r = PlainReason(in.reason, in.sm);
            return { "Base is running: " + r.text, Severity::Warning, true };
        }
        return { "Base is running: this set did not start properly.", Severity::Warning, true };
    }
    if (in.state == -1)
    {
        const Reason r = PlainReason(in.reason, in.sm);
        const bool api = r.text.rfind("Kernel sets work", 0) == 0;
        return { api ? r.text + "; Base is running" : "Base is running: " + r.text, Severity::Warning, r.retry };
    }
    return { "Restarting Neural Rendering", Severity::Normal };
}
} // namespace DlssNr::KernelSetRules
