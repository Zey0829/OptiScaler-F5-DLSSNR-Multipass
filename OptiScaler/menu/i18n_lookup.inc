// Shared lookup rules for the Chinese overlay. Included by menu/i18n.cpp right after LookupExact()
// and kPrefixes are defined, so every user of the rules resolves text exactly the same way.
//
// The table only holds whole strings that exist in the source. This fork also builds text at run
// time, in shapes no static table can hold:
//   "Active: " + name + " on " + gpu         -> a known prefix (kPrefixes) plus a value
//   "低延迟：" + mode + "，" + reason          -> a translated template plus English values
//   "Status: [%s]: %s" already formatted      -> only splittable here
// Every rule replaces the part it recognises and hands the rest back to the same rules, with a
// hard depth limit. All intermediate text lives in locals: an earlier version reused one ring of
// buffers for the outer and the inner call, and the pieces overwrote each other.
//
// Every shape the table itself can match lives in one index (TableIndex below): the fixed prefixes,
// the fragment pieces (a row that opens or closes on a separator), and the templates (a row holding a
// number or a printf conversion). One lookup reaches all of them. The remaining rules are structural
// (a bracket, a head/tail separator, a parenthetical, a list) and each hands its pieces back to that
// same index exactly once — never to another structural rule — which is what bounds the depth at two.

// Lets tests/i18n_lookup_smoke.cpp report how much of the per-lookup budget a line spent.
#define I18N_LOOKUP_HAS_BUDGET 1
#define I18N_LOOKUP_ARENA 1

namespace
{
// The project does not set /utf-8, so a plain narrow literal holding a full-width character is
// re-encoded to the ANSI code page at compile time: the separator a rule inserts would reach ImGui
// as invalid UTF-8 and draw as "??" (a real build showed "光学 F5Low??copies"), and a separator it
// searches for would never match the UTF-8 text. Every non-ASCII byte in this file goes through
// u8"" and these casts, so the project's lack of /utf-8 cannot change it.
static const char* const kZhColon = reinterpret_cast<const char*>(u8"：");
static const char* const kZhComma = reinterpret_cast<const char*>(u8"，");

// Where a translated string lives until the frame ends.
//
// It used to be a ring of eight, handed out round-robin: a pointer stayed valid for eight further
// translations and nothing enforced that. ImGui keeps a translated span across a draw call (the
// format string, the formatted result, the measurement and the drawing are four translations of
// one Text call), so "eight" was a count nobody could keep in their head, and one held pointer
// too long reads freed memory. The arena hands out a new slot per translation and is only reset
// at the start of the next frame, so anything used within a frame is safe by construction.
//
// A deque, not a vector: growing it must not move the strings already handed out. Slots are
// reused across frames (assign keeps their capacity), so a steady menu allocates nothing after
// the first frames.
struct TranslationArena
{
    std::deque<std::string> slots;
    size_t cursor = 0;

    std::string& Next()
    {
        if (cursor == slots.size())
            slots.emplace_back();
        return slots[cursor++];
    }

    void Reset() { cursor = 0; }
};

TranslationArena& Arena()
{
    static thread_local TranslationArena arena;
    return arena;
}

std::string& NextBuffer() { return Arena().Next(); }

// Called from ImGui::NewFrame(): everything handed out last frame may be reused from here on.
void ResetArena() { Arena().Reset(); }

bool LookupInto(std::string_view text, std::string& out, int depth);

// Joins two pieces with a space where a Latin word and a Chinese one meet; defined with the
// table-driven rules below, used by them.
void AppendPiece(std::string& out, std::string_view piece);

// Which rule produced the last result, and at what depth. Diagnostics: menu/i18n.cpp writes a
// line that came out half translated to OptiScaler.missing.txt together with the rule that made
// it, so the next one is found from the log instead of from a screenshot in a game.
static const char* gLastRule = "";
static int gLastRuleDepth = -1;

bool RuleHit(const char* name, int depth)
{
    if (depth >= gLastRuleDepth)
    {
        gLastRuleDepth = depth;
        gLastRule = name;
    }
    return true;
}

// ---- entries that are pieces or templates -------------------------------------------------
//
// The table is not all whole sentences. Translating the source produced three other shapes, and
// each one is only usable if the lookup treats it as such:
//   "No pass runs Preset A: "           ends with a separator - the code appends a value to it
//   " is not used", ", the DLL's own ke..." begins with a separator - the code appends it to a value
//   "reading %s (%s)", "Pass 2 uses Pr..." holds a conversion or a number - the code fills it in
// The values a template holds are put back where the translated entry has its own placeholders,
// so numbers keep their new place in the sentence ("第 2 通道" becomes "第 1 通道").

// One entry split into literal pieces with a slot between each pair of them. A slot is a printf
// conversion or a run of digits; `numeric` says which, because a number must be matched as a
// number and a %s must not.
struct Slots
{
    // Owned, not views: an entry may hold "%%", which stands for one percent sign in the text it
    // was made from, and the pieces have to be flattened before they can be compared.
    std::vector<std::string> literals; // slots + 1 pieces
    std::vector<bool> numeric;         // per slot: true = number, false = free text
};

// Debug and lab readouts carry a dozen numbers of their own; the digit runs are matched left to
// right with no free-text backtracking between them, so a larger cap costs little.
constexpr size_t kMaxSlots = 24;

// Caps on the work one lookup may do, per lookup rather than per rule: the rules call each other (a
// list split looks every part up again), so a per-rule cap multiplied out. They are separate on
// purpose — a long line spends the template budget on matching and must still have lookup budget
// left for the rules that run after it.
thread_local int gMatchBudget = 0;  // steps inside the template matcher
thread_local int gLookupBudget = 0; // calls to LookupInto
constexpr int kMatchBudget = 8000;
constexpr int kLookupBudget = 400;

// How many times a rule may hand a piece back to the rules. The engine used to allow six. A
// measured corpus of 1,745 replayable lines shows exactly two lines that need a third level:
// a line that is already Chinese and gets re-split, and "皮肤柔化：…（当前遮罩：colour）", where the
// deepest value ("colour") is the translation that finishes the line. At two levels that value
// stayed English, which is a text regression, so three is the bound: enough for every real shape,
// and it removes the "rule calls rule calls rule" chains that cost 1,367 lookups on one line.
constexpr int kMaxDepth = 3;

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

bool IsLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Splits `text` at its conversions and digit runs. False when there is nothing to split, when a
// conversion is not one this rule can put a value into, or when there are too many of them: the
// entry then simply stays a whole-string entry.
bool ParseSlots(std::string_view text, Slots& out)
{
    out.literals.clear();
    out.numeric.clear();
    std::string piece;

    size_t i = 0;
    while (i < text.size())
    {
        if (text[i] == '%' && i + 1 < text.size() && text[i + 1] == '%')
        {
            piece.push_back('%'); // an escaped percent is one literal sign in the drawn text
            i += 2;
            continue;
        }

        if (text[i] == '%')
        {
            // flags, width, precision, length modifier, conversion
            size_t j = i + 1;
            while (j < text.size() &&
                   (text[j] == '-' || text[j] == '+' || text[j] == ' ' || text[j] == '#' || text[j] == '0'))
                ++j;
            while (j < text.size() && IsDigit(text[j]))
                ++j;
            if (j < text.size() && text[j] == '.')
            {
                ++j;
                while (j < text.size() && IsDigit(text[j]))
                    ++j;
            }
            while (j < text.size() && (text[j] == 'h' || text[j] == 'l' || text[j] == 'j' || text[j] == 'z' ||
                                       text[j] == 't' || text[j] == 'L'))
                ++j;
            if (j >= text.size())
                return false;

            const char conversion = text[j];
            const bool numeric = conversion == 'd' || conversion == 'i' || conversion == 'u' || conversion == 'o' ||
                                 conversion == 'x' || conversion == 'X' || conversion == 'f' || conversion == 'e' ||
                                 conversion == 'E' || conversion == 'g' || conversion == 'G' || conversion == 'a' ||
                                 conversion == 'A' || conversion == 'p';
            if (!numeric && conversion != 's' && conversion != 'c')
                return false; // %n, %ls and the like: leave the entry alone

            if (out.numeric.size() >= kMaxSlots)
                return false;
            out.literals.push_back(piece);
            piece.clear();
            out.numeric.push_back(numeric);
            i = j + 1;
            continue;
        }

        if (IsDigit(text[i]))
        {
            size_t j = i;
            while (j < text.size() && IsDigit(text[j]))
                ++j;
            if (out.numeric.size() >= kMaxSlots)
                return false;
            out.literals.push_back(piece);
            piece.clear();
            out.numeric.push_back(true);
            i = j;
            continue;
        }

        piece.push_back(text[i]);
        ++i;
    }

    if (out.numeric.empty())
        return false;
    out.literals.push_back(piece);
    return true;
}

size_t LiteralChars(const Slots& slots)
{
    size_t total = 0;
    for (const std::string& piece : slots.literals)
        total += piece.size();
    return total;
}

// Length of the run of characters that could be a number, sign, unit suffix or hex digits, starting
// at `at`. It is only the outer bound: the matcher walks shorter lengths of it until the literal
// that follows lines up, so "0x1F" and "D3D12" both resolve to the right pieces.
size_t NumberRunLength(std::string_view text, size_t at)
{
    size_t i = at;
    while (i < text.size())
    {
        const char c = text[i];
        if (IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '.' || c == '+' || c == '-' ||
            c == 'x' || c == 'X' || c == 'e' || c == 'E')
            ++i;
        else
            break;
    }
    return i - at;
}

bool HasDigit(std::string_view text)
{
    for (const char c : text)
        if (IsDigit(c))
            return true;
    return false;
}

// Leftmost match. `caps` receives one view per slot.
//
// A free-text slot is placed by finding where the literal that follows it occurs, not by trying
// every length: the old loop tried text.size() - at lengths and recursed into each, which is
// O(n^2) per slot and turned one long help paragraph into seconds. A drawn line has few
// occurrences of the next literal, so this is a handful of string searches.
bool MatchFrom(const Slots& pattern, size_t slot, size_t at, std::string_view text, std::vector<std::string_view>& caps,
               size_t capSize)
{
    if (--gMatchBudget < 0)
        return false;

    const std::string& literal = pattern.literals[slot];
    if (at + literal.size() > text.size() || text.compare(at, literal.size(), literal) != 0)
        return false;
    at += literal.size();

    if (slot == pattern.numeric.size())
        return at == text.size();
    if (at >= text.size())
        return false;

    if (caps.size() <= slot)
        caps.resize(slot + 1);

    if (pattern.numeric[slot])
    {
        // Longest run first, then shorter ones until the literal that follows lines up. "0x1F"
        // needs the long one, "D3D12" the short one; both are bounded by the digits there.
        const size_t run = NumberRunLength(text, at);
        for (size_t length = run; length >= 1; --length)
        {
            if (!HasDigit(text.substr(at, length)))
                continue;
            caps[slot] = text.substr(at, length);
            if (MatchFrom(pattern, slot + 1, at + length, text, caps, capSize))
                return true;
        }
        return false;
    }

    // A free-text slot runs up to the next literal. Where that literal does not occur again, the
    // slot takes the rest of the text (only possible for the last slot).
    const std::string& next = pattern.literals[slot + 1];
    if (next.empty())
    {
        // Two or more free slots in a row ("%s%s", "skipped: %s%s%s"): nothing anchors them, and
        // the values are spliced back in the same order, so any split draws the same text. They
        // get an equal share of the text up to the next literal. (Trying every length instead is
        // what made such an entry cost seconds on a long line.)
        size_t consecutive = 1;
        while (slot + consecutive < pattern.numeric.size() && pattern.literals[slot + consecutive].empty() &&
               !pattern.numeric[slot + consecutive])
            ++consecutive;

        // A number right after the free run ("Input latency: %s%.2f ms"): the free text stops where
        // the number starts, and nothing says where that is, so the split has to be tried. Bounded
        // — this is the shape that used to run for seconds.
        if (slot + consecutive < pattern.numeric.size() && pattern.numeric[slot + consecutive])
        {
            const size_t available = text.size() - at;
            for (size_t length = (available < 24 ? available : 24); length >= 1; --length)
            {
                caps[slot] = text.substr(at, length);
                if (MatchFrom(pattern, slot + 1, at + length, text, caps, capSize))
                    return true;
            }
            return false;
        }

        size_t end = text.size();
        for (size_t i = slot + consecutive; i < pattern.literals.size(); i++)
        {
            if (pattern.literals[i].empty())
                continue;
            end = text.find(pattern.literals[i], at);
            if (end == std::string_view::npos)
                return false;
            break;
        }

        const size_t available = end - at;
        if (available < consecutive)
            return false;

        size_t cursor = at;
        for (size_t i = 0; i < consecutive; i++)
        {
            const size_t length = i + 1 == consecutive ? end - cursor : available / consecutive;
            if (caps.size() <= slot + i)
                caps.resize(slot + i + 1);
            caps[slot + i] = text.substr(cursor, length);
            cursor += length;
        }
        return MatchFrom(pattern, slot + consecutive, end, text, caps, capSize);
    }

    size_t search = at;
    while (true)
    {
        const size_t found = text.find(next, search);
        if (found == std::string_view::npos || found == at)
            return false;
        caps[slot] = text.substr(at, found - at);
        if (MatchFrom(pattern, slot + 1, found, text, caps, capSize))
            return true;
        search = found + 1;
    }
}

struct TableTemplate
{
    std::string_view en;
    std::string_view zh;
    Slots pattern;
    Slots translation;
    size_t literalChars = 0;
    unsigned long long anchor = 0; // first 4 bytes of the leading literal piece, 0 when it is empty
};

struct TableFragment
{
    std::string_view en;
    std::string_view zh;
    unsigned long long anchor = 0; // first 4 bytes (prefix) or last 4 bytes (suffix) of the piece
};

// A row of the fixed prefix table (kPrefixes): "Active: " + value.
struct TablePrefix
{
    std::string_view en;
    std::string_view zh;
    size_t length = 0;
};

// One index for every shape the table itself can match: the fixed prefixes, the fragment pieces
// (a row that opens or closes on a separator), the templates (a row with a conversion or a digit
// run), and — in the includer — the exact rows. They used to be five separate structures, each
// with its own lookup and its own rule that called back into the others; keeping them together is
// what lets the depth limit drop from six to two.
struct TableIndex
{
    std::vector<TablePrefix> prefixes;

    std::vector<TableTemplate> templates;
    std::unordered_multimap<unsigned long long, size_t> templateByAnchor;
    std::vector<TableTemplate> templatesWithLeadingSlot;
    // Entries whose slots are all free text ("%s: waiting for the first frame"): the only ones a
    // line with no digit in it can match, so they are tried alone for such a line.
    std::vector<TableTemplate> freeSlotTemplates;

    std::vector<TableFragment> prefixFragments;
    std::unordered_multimap<unsigned long long, size_t> prefixFragmentByAnchor;
    std::vector<TableFragment> suffixFragments;
    std::unordered_multimap<unsigned long long, size_t> suffixFragmentByAnchor;
};

// The anchor is the first (or last) `length` bytes, with `length` in the top bits so a 2-byte
// piece never collides with a 4-byte one. Only the bytes and their count go in: mixing in the
// whole string's length made a piece and a line that starts with it hash differently, and the
// rule then never fired (a table entry for "No pass runs Preset A: " was unreachable that way).
unsigned long long AnchorFirst(std::string_view text, size_t length)
{
    if (text.size() < length || length == 0)
        return 0;
    unsigned long long value = 0;
    for (size_t i = 0; i < length; i++)
        value = (value << 8) | static_cast<unsigned char>(text[i]);
    return value | (static_cast<unsigned long long>(length) << 56);
}

unsigned long long AnchorLast(std::string_view text, size_t length)
{
    if (text.size() < length || length == 0)
        return 0;
    unsigned long long value = 0;
    for (size_t i = text.size() - length; i < text.size(); i++)
        value = (value << 8) | static_cast<unsigned char>(text[i]);
    return value | (static_cast<unsigned long long>(length) << 56);
}

bool EndsWith(const std::string_view text, const std::string_view tail)
{
    return text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0;
}

bool StartsWith(const std::string_view text, const std::string_view head)
{
    return text.size() >= head.size() && text.compare(0, head.size(), head) == 0;
}

// A piece is usable as a fragment when it opens or closes on a separator the code joins on, is
// long enough that it cannot be a coincidence, and actually says something in Chinese.
bool OpensFragment(std::string_view en)
{
    if (en.size() < 6)
        return false;
    const char first = en.front();
    return first == ' ' || first == ',' || first == ';' || first == ':' || first == '|' || first == ')' || first == '.';
}

bool ClosesFragment(std::string_view en)
{
    if (en.size() < 6)
        return false;
    return EndsWith(en, ": ") || EndsWith(en, reinterpret_cast<const char*>(u8"：")) || EndsWith(en, " | ") ||
           EndsWith(en, " |") || EndsWith(en, ", ") || EndsWith(en, "; ");
}

// A piece whose Chinese is the piece itself (" F5LUT") adds nothing and would only make the
// suffix rule fire on text it cannot improve.
bool SameUpToSpaces(std::string_view a, std::string_view b)
{
    const auto trim = [](std::string_view v)
    {
        while (!v.empty() && v.front() == ' ')
            v.remove_prefix(1);
        while (!v.empty() && v.back() == ' ')
            v.remove_suffix(1);
        return v;
    };
    return trim(a) == trim(b);
}

const TableIndex& Table()
{
    static const TableIndex index = []
    {
        TableIndex built;
        for (size_t i = 0; i < kPairCount; i++)
        {
            const std::string_view en(kPairs[i].en);
            const std::string_view zh(reinterpret_cast<const char*>(kPairs[i].zh));
            if (en.empty() || zh.empty() || en == zh)
                continue;

            Slots pattern;
            if (ParseSlots(en, pattern))
            {
                Slots translation;
                // A translator may reorder or drop a placeholder; then the values cannot be put
                // back, and the entry stays a whole-string entry.
                if (ParseSlots(zh, translation) && translation.numeric == pattern.numeric)
                {
                    // An entry that is only placeholders and a separator ("%s: %s", "%s") is the
                    // translation of a printf argument, not a sentence: as a template it would
                    // match any line with a colon in it and put a Chinese colon inside English.
                    // A usable template has at least one piece of four letters.
                    size_t longestPiece = 0;
                    for (const std::string_view piece : pattern.literals)
                        if (piece.size() > longestPiece)
                            longestPiece = piece.size();
                    const size_t literalChars = LiteralChars(pattern);
                    if (longestPiece >= 4 && literalChars >= 8)
                    {
                        TableTemplate entry;
                        entry.en = en;
                        entry.zh = zh;
                        entry.pattern = pattern;
                        entry.translation = translation;
                        entry.literalChars = literalChars;
                        const std::string_view lead = pattern.literals.front();
                        const size_t anchorLength = lead.size() < 4 ? lead.size() : 4;
                        entry.anchor = anchorLength >= 2 ? AnchorFirst(lead, anchorLength) : 0;
                        const size_t at = built.templates.size();
                        built.templates.push_back(entry);
                        bool anyNumeric = false;
                        for (const bool numeric : entry.pattern.numeric)
                            anyNumeric = anyNumeric || numeric;
                        if (!anyNumeric)
                            built.freeSlotTemplates.push_back(entry);
                        if (entry.anchor == 0)
                            built.templatesWithLeadingSlot.push_back(entry);
                        else
                            built.templateByAnchor.emplace(entry.anchor, at);
                    }
                }
            }

            if (SameUpToSpaces(en, zh))
                continue;

            // A piece is usable as a fragment whether or not it also holds a slot (" cannot be
            // rewritten for sm_75: " is both). Not when its Chinese keeps a conversion: a
            // fragment splices the rest of the line after the stored text, so a stored "%llu"
            // would reach the screen as those five characters.
            if (zh.find('%') != std::string_view::npos)
                continue;

            if (ClosesFragment(en))
            {
                TableFragment fragment;
                fragment.en = en;
                fragment.zh = zh;
                fragment.anchor = AnchorFirst(en, 4);
                built.prefixFragments.push_back(fragment);
            }
            else if (OpensFragment(en))
            {
                TableFragment fragment;
                fragment.en = en;
                fragment.zh = zh;
                fragment.anchor = AnchorLast(en, 4);
                built.suffixFragments.push_back(fragment);
            }
        }

        // Longest piece first: " is not used: " must win over " is not used".
        const auto longestFirst = [](const TableFragment& a, const TableFragment& b)
        { return a.en.size() > b.en.size(); };
        std::sort(built.prefixFragments.begin(), built.prefixFragments.end(), longestFirst);
        std::sort(built.suffixFragments.begin(), built.suffixFragments.end(), longestFirst);
        // The anchors are built after the sort so the stored positions match the sorted vectors.
        built.prefixFragmentByAnchor.clear();
        built.suffixFragmentByAnchor.clear();
        for (size_t i = 0; i < built.prefixFragments.size(); i++)
            built.prefixFragmentByAnchor.emplace(built.prefixFragments[i].anchor, i);
        for (size_t i = 0; i < built.suffixFragments.size(); i++)
            built.suffixFragmentByAnchor.emplace(built.suffixFragments[i].anchor, i);

        // The fixed prefix table, in declaration order (its entries do not overlap, so first match
        // and longest match are the same entry).
        for (const PrefixRule& rule : kPrefixes)
        {
            const std::string_view en(rule.en);
            const std::string_view zh(reinterpret_cast<const char*>(rule.zh));
            if (en.empty() || zh.empty() || en == zh)
                continue;
            built.prefixes.push_back({ en, zh, en.size() });
        }
        return built;
    }();
    return index;
}

// "Active: " + value. The fixed prefix table is read from the same index as the rest now; it used
// to be an inline loop in LookupInto. Same rule, same output (no boundary space here, the stored
// Chinese already ends on a full-width colon).
bool TryPrefix(std::string_view text, std::string& out, int depth)
{
    const TableIndex& index = Table();
    for (const TablePrefix& entry : index.prefixes)
    {
        if (text.size() <= entry.length || text.compare(0, entry.length, entry.en) != 0)
            continue;

        const std::string_view rest = text.substr(entry.length);
        std::string translatedRest;
        if (!LookupInto(rest, translatedRest, depth + 1))
            translatedRest.assign(rest);

        out.assign(entry.zh);
        out.append(translatedRest);
        return true;
    }
    return false;
}

// "No pass runs Preset A: " + value: the table's own entry, used as a prefix.
bool TryPrefixFragment(std::string_view text, std::string& out, int depth)
{
    const TableIndex& index = Table();
    if (text.size() < 4)
        return false;
    const auto range = index.prefixFragmentByAnchor.equal_range(AnchorFirst(text, 4));

    // The most specific piece wins: hash-map order is not length order, and " (Preset A)" was
    // taken over " engine (Preset A)" purely because it came first in the bucket.
    const TableFragment* best = nullptr;
    for (auto it = range.first; it != range.second; ++it)
    {
        const TableFragment& fragment = index.prefixFragments[it->second];
        if (text.size() <= fragment.en.size() || !StartsWith(text, fragment.en))
            continue;
        if (best == nullptr || fragment.en.size() > best->en.size())
            best = &fragment;
    }
    if (best == nullptr)
        return false;

    const std::string_view rest = text.substr(best->en.size());
    std::string translatedRest;
    if (!LookupInto(rest, translatedRest, depth + 1))
        translatedRest.assign(rest);

    out.assign(best->zh);
    AppendPiece(out, translatedRest);
    return true;
}

// value + " is not used": the table's own entry, used as a suffix.
bool TrySuffixFragment(std::string_view text, std::string& out, int depth)
{
    const TableIndex& index = Table();
    if (text.size() < 4)
        return false;
    const auto range = index.suffixFragmentByAnchor.equal_range(AnchorLast(text, 4));

    const TableFragment* best = nullptr;
    for (auto it = range.first; it != range.second; ++it)
    {
        const TableFragment& fragment = index.suffixFragments[it->second];
        if (text.size() <= fragment.en.size() || !EndsWith(text, fragment.en))
            continue;
        if (best == nullptr || fragment.en.size() > best->en.size())
            best = &fragment;
    }
    if (best == nullptr)
        return false;

    const std::string_view head = text.substr(0, text.size() - best->en.size());
    std::string translatedHead;
    if (!LookupInto(head, translatedHead, depth + 1))
        translatedHead.assign(head);

    out.assign(translatedHead);
    AppendPiece(out, best->zh);
    return true;
}

// "reading Model B (stock)" against the entry "reading %s (%s)": the values go back into the
// translated entry's own placeholders. The most literal (most specific) entry wins.
bool TryTemplate(std::string_view text, std::string& out, int depth)
{
    // Most template entries hold a number, and a drawn line only reaches one of those when it has a
    // digit in it. Scanning the whole template table for a label with no digit in it was what made an
    // untranslated line expensive; entries whose slots are all free text are few and are tried alone.
    if (text.size() < 4)
        return false;

    const TableIndex& index = Table();
    const TableTemplate* best = nullptr;
    std::vector<std::string_view> bestValues;

    const auto consider = [&](const TableTemplate& entry)
    {
        // A full-coverage match has to start where the entry starts and end where it ends, so the
        // entry's own ends decide almost every candidate for the price of one compare. Without
        // this, an English help paragraph paid the full backtracking cost of every template in
        // the table before failing.
        const std::string& first = entry.pattern.literals.front();
        const std::string& last = entry.pattern.literals.back();
        if (!first.empty() && !StartsWith(text, first))
            return;
        if (!last.empty() && !EndsWith(text, last))
            return;
        if (entry.literalChars > text.size())
            return;

        std::vector<std::string_view> values;
        if (!MatchFrom(entry.pattern, 0, 0, text, values, entry.pattern.numeric.size()))
            return;
        if (values.size() != entry.pattern.numeric.size())
            return;
        if (best == nullptr || entry.literalChars > best->literalChars)
        {
            best = &entry;
            bestValues = values;
        }
    };

    if (!HasDigit(text))
    {
        // A line with no digit in it can only match an entry whose slots are all free text.
        for (const TableTemplate& entry : index.freeSlotTemplates)
            consider(entry);
    }
    else
    {
        for (size_t anchorLength = 4; anchorLength >= 2; --anchorLength)
        {
            if (text.size() < anchorLength)
                continue;
            const auto range = index.templateByAnchor.equal_range(AnchorFirst(text, anchorLength));
            for (auto it = range.first; it != range.second; ++it)
                consider(index.templates[it->second]);
        }
        for (const TableTemplate& entry : index.templatesWithLeadingSlot)
            consider(entry);
        // Every entry is reachable through the anchor of its first piece (2, 3 or 4 bytes) or,
        // when that piece is shorter than two bytes, through the leading-slot list. No full scan.
    }

    if (best == nullptr)
        return false;

    // Build the Chinese from the translated entry's pieces and the values that were captured.
    out.assign(best->translation.literals.front());
    for (size_t i = 0; i < bestValues.size(); i++)
    {
        std::string_view value = bestValues[i];
        std::string translatedValue;
        if (!best->pattern.numeric[i] && value.size() >= 3 && value.size() <= 120)
        {
            bool hasLetter = false;
            for (const char c : value)
                if (IsLetter(c))
                {
                    hasLetter = true;
                    break;
                }
            if (hasLetter && LookupInto(value, translatedValue, depth + 1))
                value = translatedValue;
        }
        out.append(value);
        out.append(best->translation.literals[i + 1]);
    }
    return true;
}

bool ContainsCjk(std::string_view text) { return HasCjkIdeograph(text); }

bool IsAsciiWord(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

// A Chinese ideograph, as opposed to full-width punctuation: U+4E00..U+9FFF are the three-byte
// sequences that begin with 0xE4..0xE9, while "：" and "，" begin with 0xEF. The boundary rule
// wants a space next to a word, not after a colon.
bool IsIdeograph(char lead)
{
    return static_cast<unsigned char>(lead) >= 0xE4 && static_cast<unsigned char>(lead) <= 0xE9;
}

bool EndsWithCjk(std::string_view text)
{
    if (text.empty())
        return false;
    size_t at = text.size() - 1;
    while (at > 0 && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80)
        --at;
    return IsIdeograph(text[at]);
}

bool StartsWithCjk(std::string_view text) { return !text.empty() && IsIdeograph(text.front()); }

// Latin and Chinese set against each other read as one word ("FP8未被使用速"). The table puts a
// space at that boundary everywhere else ("第 2 通道", "写作 %s"), so a piece the rules glue on
// gets one as well.
void AppendPiece(std::string& out, std::string_view piece)
{
    if (!out.empty() && !piece.empty())
    {
        const bool latinThenCjk = IsAsciiWord(out.back()) && StartsWithCjk(piece);
        const bool cjkThenLatin = EndsWithCjk(out) && IsAsciiWord(piece.front());
        if (latinThenCjk || cjkThenLatin)
            out.push_back(' ');
    }
    out.append(piece);
}

// "标签：value": the label before the full-width colon is already Chinese, so what is left to do
// is the value after it. Finishing the value first beats every rule below, which would translate
// a piece of it and leave the rest English ("reading Model B（原版）" instead of
// "正在读取 模型 B（原版）").
bool TryTranslatedHead(std::string_view text, std::string& out, int depth)
{
    const size_t separator = text.find(kZhColon);
    if (separator == std::string_view::npos || separator == 0 || separator + 3 >= text.size())
        return false;
    if (!ContainsCjk(text.substr(0, separator)))
        return false;

    std::string translatedTail;
    if (!LookupInto(text.substr(separator + 3), translatedTail, depth + 1))
        return false;

    out.assign(text.substr(0, separator));
    out.append(kZhColon);
    out.append(translatedTail);
    return true;
}

// "[Standing aside]" is a status label the rules wrap in brackets; the table holds the bare form.
bool TryBracketed(std::string_view text, std::string& out, int depth)
{
    if (text.size() < 3 || text.front() != '[' || text.back() != ']')
        return false;

    std::string inner;
    if (!LookupInto(text.substr(1, text.size() - 2), inner, depth + 1))
        return false;
    // "[Vulkan]" against an entry that says "Vulkan" would drop the brackets the menu draws.
    // Only a translation that says something different is worth losing them for.
    if (inner == text.substr(1, text.size() - 2))
        return false;
    out.assign(inner);
    return true;
}

// "head<sep>tail": translate both halves when they are known, keep the localised separator.
bool TryHeadAndTail(std::string_view text, std::string_view asciiSep, std::string_view localizedSep, std::string& out,
                    int depth)
{
    const size_t pos = text.rfind(asciiSep);
    if (pos == std::string_view::npos || pos == 0 || pos + asciiSep.size() >= text.size())
        return false;

    const std::string_view head = text.substr(0, pos);
    const std::string_view tail = text.substr(pos + asciiSep.size());

    std::string translatedHead;
    std::string translatedTail;
    if (!LookupInto(tail, translatedTail, depth + 1))
    {
        // The head may be the only English left ("Model gets：色调 皮肤 0.00 ...", a translated
        // format string filled with a value): then the tail is already the finished Chinese and
        // only the head has to be put right.
        if (!ContainsCjk(tail))
            return false;
        if (!LookupInto(head, translatedHead, depth + 1))
            return false;
        out.assign(translatedHead);
        out.append(localizedSep);
        out.append(tail);
        return true;
    }

    if (!LookupInto(head, translatedHead, depth + 1))
        translatedHead.assign(head);

    out.assign(translatedHead);
    out.append(localizedSep);
    out.append(translatedTail);
    return true;
}

// "head (inner)": the fork builds a whole family this way, e.g. "Native swapchain" + " (Neural
// Rendering on D3D12)" from DlssNrVulkanRoute::StatusText, where both halves are in the table and
// the joined string is not. The inner text has to resolve (that is what makes the rule safe:
// "Auto (over 12 frames)" has an unknown inner and stays as it is); the head may stay English.
bool TryParentheticalWith(std::string_view text, std::string_view openBracket, std::string_view closeBracket,
                          std::string& out, int depth)
{
    if (text.size() < 4 || !EndsWith(text, closeBracket))
        return false;

    const size_t open = text.rfind(openBracket);
    if (open == std::string_view::npos || open == 0 || open + openBracket.size() >= text.size() - closeBracket.size())
        return false;

    const std::string_view head = text.substr(0, open);
    const std::string_view inner =
        text.substr(open + openBracket.size(), text.size() - open - openBracket.size() - closeBracket.size());

    std::string translatedHead;
    const bool headKnown = LookupInto(head, translatedHead, depth + 1);

    // The table holds these brackets with their leading space (" (Neural Rendering on D3D12)"), and
    // the stored Chinese already carries the full-width brackets: look that up first, whole.
    std::string translatedTail;
    if (LookupInto(text.substr(open), translatedTail, depth + 1))
    {
        out.assign(headKnown ? translatedHead : std::string(head));
        out.append(translatedTail);
        return true;
    }

    // Otherwise translate head and inner separately, e.g. "Use the Vulkan upscaler (FSR)" with only
    // the head in the table.
    std::string translatedInner;
    if (LookupInto(inner, translatedInner, depth + 1))
    {
        out.assign(headKnown ? translatedHead : std::string(head));
        out.append(reinterpret_cast<const char*>(u8"（"));
        out.append(translatedInner);
        out.append(reinterpret_cast<const char*>(u8"）"));
        return true;
    }

    // The bracket holds a value, not a sentence ("(FSR)", "(dlss_12)"): translating the head alone is
    // still better than the whole line in English. Only for a short bracket, so a long English clause
    // in brackets is not glued onto a Chinese head.
    if (headKnown && inner.size() <= 40)
    {
        out.assign(translatedHead);
        out.append(text.substr(open));
        return true;
    }

    return false;
}

// The fork composes both brackets: "(Neural Rendering on D3D12)" from an English piece, and
// "皮肤柔化：...（当前遮罩：colour）" once a template has already been translated. The full-width
// one is what a translated format string leaves behind, so it has to be a bracket here too.
bool TryParenthetical(std::string_view text, std::string& out, int depth)
{
    if (TryParentheticalWith(text, " (", ")", out, depth))
        return true;
    return TryParentheticalWith(text, reinterpret_cast<const char*>(u8"（"), reinterpret_cast<const char*>(u8"）"), out,
                                depth);
}

// A list joined by one separator: every part must be short, and at least one must resolve.
int TryParts(std::string_view text, std::string_view sep, std::string_view localizedSep, size_t maxPartLength,
             std::string& out, int depth)
{
    // No separator at all: this is not a list. Without this the one "part" is the whole text, and
    // looking it up re-enters this rule — four separators times six levels of depth, which is
    // what made one short line cost 1,367 lookups.
    if (text.find(sep) == std::string_view::npos)
        return 0;

    std::string built;
    size_t start = 0;
    size_t parts = 0;
    int translatedParts = 0;

    while (true)
    {
        const size_t next = text.find(sep, start);
        const std::string_view part =
            next == std::string_view::npos ? text.substr(start) : text.substr(start, next - start);
        if (part.empty() || part.size() > maxPartLength)
            return 0;

        if (parts > 0)
            built.append(localizedSep);

        std::string translated;
        if (LookupInto(part, translated, depth + 1))
        {
            built.append(translated);
            translatedParts++;
        }
        else
        {
            built.append(part);
        }
        parts++;

        if (next == std::string_view::npos)
            break;
        start = next + sep.size();
    }

    if (translatedParts == 0 || parts < 2)
        return 0;

    out.assign(built);
    return static_cast<int>(parts);
}

// Fills `out` with the translation of `text`; false when no rule applies.
bool LookupInto(std::string_view text, std::string& out, int depth)
{
    if (depth > kMaxDepth || text.empty())
        return false;

    // A list split looks every part up again and a head/tail split recurses, so a long English
    // paragraph multiplied out into thousands of lookups before failing (40 ms for one line).
    if (--gLookupBudget < 0)
        return false;

    if (const char* exact = LookupExact(text))
    {
        out.assign(exact);
        return RuleHit("exact", depth);
    }

    if (TryBracketed(text, out, depth))
        return RuleHit("bracketed", depth);

    // A formatted line against a table entry that holds conversions or numbers ("Pass 1 uses
    // Preset B: ..." against "Pass 2 uses Preset B: ...", "Active: FP8 (RTX 30+) on RTX 4070
    // SUPER" against "Active: %s on %s"). Tried before the fixed prefixes: when the whole line
    // has an entry, that entry says more than a prefix plus an unresolved rest.
    if (TryTemplate(text, out, depth))
        return RuleHit("template", depth);

    if (TryPrefix(text, out, depth))
        return RuleHit("prefix", depth);

    // A table entry that ends with a separator, e.g. "No pass runs Preset A: " + the kind that is
    // not used. Runs before the sentence rules: the piece is an exact match, not a guess.
    if (TryPrefixFragment(text, out, depth))
        return RuleHit("prefix-fragment", depth);

    if (TryTranslatedHead(text, out, depth))
        return RuleHit("translated-head", depth);

    // value + a table entry that begins with a separator, e.g. "FP8" + " is not used", or
    // "... engine" + " (Preset A)". Before the bracket and separator rules: the piece is exact
    // and runs to the end of the line, where those only cover part of it.
    if (TrySuffixFragment(text, out, depth))
        return RuleHit("suffix-fragment", depth);

    if (TryParenthetical(text, out, depth))
        return RuleHit("parenthetical", depth);

    if (TryHeadAndTail(text, ": ", kZhColon, out, depth) || TryHeadAndTail(text, kZhColon, kZhColon, out, depth))
        return RuleHit("head-tail", depth);

    // A line can hold more than one separator ("低延迟：X，Y" with commas in Y). Splitting on the
    // wrong one leaves a half-translated result, so every candidate is measured and the split
    // that resolves the most parts wins.
    struct SplitRule
    {
        const char* sep;
        const char* localized;
    };
    // Not constexpr: the localized separators come from u8 literals through a cast at run time.
    static const SplitRule kSplits[] = {
        { kZhComma, kZhComma }, { ", ", kZhComma }, { " -> ", " -> " }, { " | ", " | " }
    };

    int bestParts = 0;
    std::string best;
    for (const SplitRule& rule : kSplits)
    {
        std::string candidate;
        const int parts = TryParts(text, rule.sep, rule.localized, 240, candidate, depth);
        if (parts > bestParts)
        {
            bestParts = parts;
            best = candidate;
        }
    }
    if (bestParts > 0)
    {
        out.assign(best);
        return RuleHit("split", depth);
    }

    return false;
}

// A remembered answer: the translated text, or an empty one meaning "no rule applies". The overlay
// draws the same few thousand strings every frame, and it asks for each of them every frame; without
// this the rules ran again on every draw call (a menu frame hit the template rule thousands of times
// and the overlay stopped being usable in a game).
struct CachedAnswer
{
    std::string text;
    const char* rule = "";
};

using AnswerCache = std::map<std::string, CachedAnswer, std::less<>>;

AnswerCache& Cache()
{
    // Per thread: the overlay is drawn from one, and a lock on this path would be worse than the
    // lookup. Owned strings, so a caller's temporary is a safe key.
    static thread_local AnswerCache cache;
    return cache;
}

constexpr size_t kMaxCachedAnswers = 8192;

// Exact entry or a rule; the result lives in the per-frame arena (see TranslationArena above), so the
// caller may hold it until the next ImGuiI18n_BeginFrame.
const char* LookupWithRules(std::string_view text, int* outLen, int depth)
{
    if (depth == 0)
    {
        gLastRule = "";
        gLastRuleDepth = -1;
        gMatchBudget = kMatchBudget;
        gLookupBudget = kLookupBudget;

        AnswerCache& cache = Cache();
        const auto found = cache.find(text);
        if (found != cache.end())
        {
            if (found->second.text.empty())
                return nullptr;

            gLastRule = found->second.rule;
            std::string& buffer = NextBuffer();
            buffer.assign(found->second.text);
            if (outLen != nullptr)
                *outLen = static_cast<int>(buffer.size());
            return buffer.data();
        }
    }

    if (const char* exact = LookupExact(text))
    {
        gLastRule = "exact";
        if (outLen != nullptr)
            *outLen = static_cast<int>(strlen(exact));
        return exact;
    }

    std::string& buffer = NextBuffer();
    const bool resolved = LookupInto(text, buffer, depth);

    if (depth == 0 && text.size() <= 4096)
    {
        AnswerCache& cache = Cache();
        if (cache.size() >= kMaxCachedAnswers)
            cache.clear();
        CachedAnswer& entry = cache[std::string(text)];
        entry.text = resolved ? buffer : std::string();
        entry.rule = resolved ? gLastRule : "";
    }

    if (!resolved)
        return nullptr;

    if (outLen != nullptr)
        *outLen = static_cast<int>(buffer.size());
    return buffer.data();
}
} // namespace