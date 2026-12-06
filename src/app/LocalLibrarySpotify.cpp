// Local audio indexing is disabled in Spotify Desktop; this URL helper is retained for user-selected cover files.
#include "app/LocalLibrary.h"
#include "core/Utf.h"

#include <algorithm>
#include <cctype>

namespace st::app::local {

std::string fileUrl(const std::wstring& path) {
    std::string p = toUtf8(path);
    std::replace(p.begin(), p.end(), '\\', '/');
    std::string out = "file:///";
    static constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : p) {
        if (std::isalnum(c) || c == '/' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

} // namespace st::app::local
