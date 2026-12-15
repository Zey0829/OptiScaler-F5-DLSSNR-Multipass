// PyPI answers with JSON. The kit needs one thing from it: the address of one named wheel file. This reads just enough
// JSON for that, and checks the address before anything is fetched from it. Pure functions, host-tested.
#pragma once

#include <string>
#include <string_view>

namespace nrkit
{

namespace pypi_detail
{

struct Reader
{
    const std::string& s;
    size_t i = 0;
    bool ok = true;

    void Ws()
    {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
            i++;
    }
    bool Take(char c)
    {
        Ws();
        if (i < s.size() && s[i] == c)
        {
            i++;
            return true;
        }
        return false;
    }
    // A JSON string; escapes are decoded only as far as the characters the kit compares (anything else becomes '?')
    bool Str(std::string& out)
    {
        Ws();
        if (i >= s.size() || s[i] != '"')
            return ok = false;
        i++;
        out.clear();
        while (i < s.size() && s[i] != '"')
        {
            char c = s[i++];
            if (c == '\\')
            {
                if (i >= s.size())
                    return ok = false;
                const char e = s[i++];
                if (e == 'u')
                {
                    if (i + 4 > s.size())
                        return ok = false;
                    i += 4;
                    c = '?';
                }
                else
                    c = (e == '/' || e == '"' || e == '\\') ? e : '?';
            }
            out += c;
        }
        if (i >= s.size())
            return ok = false;
        i++;
        return true;
    }
    bool Skip(int depth)
    {
        Ws();
        if (depth > 32 || i >= s.size())
            return ok = false;
        const char c = s[i];
        if (c == '"')
        {
            std::string t;
            return Str(t);
        }
        if (c == '{' || c == '[')
        {
            const char close = c == '{' ? '}' : ']';
            i++;
            if (Take(close))
                return true;
            do
            {
                if (c == '{')
                {
                    std::string k;
                    if (!Str(k) || !Take(':'))
                        return ok = false;
                }
                if (!Skip(depth + 1))
                    return false;
            } while (Take(','));
            return Take(close) ? true : (ok = false);
        }
        // number, true, false, null
        const size_t start = i;
        while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && s[i] != ' ' && s[i] != '\n' && s[i] != '\r' &&
               s[i] != '\t')
            i++;
        return i > start ? true : (ok = false);
    }
};

} // namespace pypi_detail

// The "url" of the entry of the "urls" list whose "filename" is exactly `filename`; empty when there is none
inline std::string FindWheelUrl(const std::string& json, const std::string& filename)
{
    using namespace pypi_detail;
    Reader r { json };
    if (!r.Take('{'))
        return {};
    do
    {
        std::string key;
        if (!r.Str(key) || !r.Take(':'))
            return {};
        if (key != "urls")
        {
            if (!r.Skip(1))
                return {};
            continue;
        }
        if (!r.Take('['))
            return {};
        if (r.Take(']'))
            return {};
        do
        {
            if (!r.Take('{'))
                return {};
            std::string name, url;
            bool more = !r.Take('}');
            while (more)
            {
                std::string k;
                if (!r.Str(k) || !r.Take(':'))
                    return {};
                r.Ws();
                if ((k == "filename" || k == "url") && r.i < json.size() && json[r.i] == '"')
                {
                    if (!r.Str(k == "filename" ? name : url))
                        return {};
                }
                else if (!r.Skip(2))
                    return {};
                more = r.Take(',');
                if (!more && !r.Take('}'))
                    return {};
            }
            if (name == filename)
                return url;
        } while (r.Take(','));
        return {};
    } while (r.Take(','));
    return {};
}

struct HttpsUrl
{
    std::string host, path;
};

// Only https, only the host that serves PyPI's files, only a plain path that ends in the wheel's own name
inline bool ParseWheelUrl(const std::string& url, const std::string& filename, HttpsUrl& out)
{
    constexpr std::string_view scheme = "https://";
    if (url.size() <= scheme.size() || url.compare(0, scheme.size(), scheme) != 0)
        return false;
    const size_t slash = url.find('/', scheme.size());
    if (slash == std::string::npos)
        return false;
    const std::string host = url.substr(scheme.size(), slash - scheme.size());
    const std::string path = url.substr(slash);
    if (host != "files.pythonhosted.org" || path.size() > 512 || path.size() < filename.size() + 2 ||
        path.compare(path.size() - filename.size() - 1, std::string::npos, "/" + filename) != 0)
        return false;
    for (char c : path)
        if (!(isalnum((unsigned char) c) || c == '/' || c == '_' || c == '.' || c == '-' || c == '+'))
            return false;
    if (path.find("..") != std::string::npos)
        return false;
    out.host = host, out.path = path;
    return true;
}

} // namespace nrkit
