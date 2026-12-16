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
    { "Active: ", u8"生效：" },
    { "Kernel set: ", u8"内核集：" },
    { "Kernel sets: ", u8"内核集：" },
    { "MFG unlock: ", u8"MFG 解锁：" },
    { "Standing aside: ", u8"让位：" },
    { "Low latency: ", u8"低延迟：" },
    { "Unavailable: ", u8"不可用：" },
    { "Status: ", u8"状态：" },
    { "Applied: ", u8"已应用：" },
    { "Exposure search: ", u8"曝光搜索：" },
    { "Model backend: ", u8"模型后端：" },
    { "Output scaling is ", u8"输出缩放为 " },
    { "Target resolution: ", u8"目标分辨率：" },
    { "Using: ", u8"使用：" },
    { "Skin softening: ", u8"皮肤柔化：" },
    { "XeLL: ", u8"XeLL：" },
    { "RTX 40: ", u8"RTX 40：" },
    { "RTX 20/30: ", u8"RTX 20/30：" },
    // The profile panel builds its result line in C++ ("Saved " + name + "."), so the bare
    // literals sit in the table but the joined sentence was never looked up. The trailing space
    // is part of the Chinese here: what follows is a profile name, not punctuation.
    { "Saved ", u8"已保存 " },
    { "Loaded ", u8"已加载 " },
    { "Deleted ", u8"已删除 " },
    { "Could not save ", u8"无法保存 " },
    { "Could not load ", u8"无法加载 " },
    { "Could not delete ", u8"无法删除 " },
    // Vulkan route page: the row is "Native swapchain, but the upscaler is still <backend>" plus a
    // parenthetical the lookup resolves on its own (i18n_lookup.inc TryParenthetical).
    { "Native swapchain, but the upscaler is still ", u8"原生交换链，但超分器仍是 " },
    // Neural Rendering status page: "Bottleneck reuse: " + DlssNrNative::VitStatus(), whose text is
    // counters and stays as it is.
    { "Bottleneck reuse: ", u8"瓶颈复用：" },
    // DlssNr_Late.inl composes this one with the format name in a bracket:
    // "This screen colour format is not supported (" + name + ")." The closing bracket is an
    // ASCII one that the rule cannot touch, so the opening one stays ASCII too.
    { "This screen colour format is not supported (", u8"不支持这个屏幕颜色格式 (" },
    // Main panel: DlssNrVulkanRoute::PageRunsOnLine() builds "Runs on: " + RunsOnText(...), and the
    // table's exact entry for "Runs on: " is never reached from a joined sentence.
    { "Runs on: ", u8"运行于：" },
};
