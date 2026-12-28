// The files of DipTrace (.dip, .dch) as the program keeps them: no signs between the values, every one in its fixed place.
// Whole numbers have three bytes and lengths four, the highest byte first, each with an offset; 30 000 of a length are a
// millimetre. Y goes down.
//
// The first description of the format is that of the authors of the importer of KiCad (GPL v3), who look the records up by
// their signs. The order of the records here, so that a file is read from its beginning on, was found out from files of
// versions 37 to 60.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ctrleda/core/Geometry.h"

namespace ctrleda::io::diptrace {

using core::Coord;
using core::Point;

struct Damaged : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Place {
    int x = 0, y = 0;
};

class Reader {
public:
    // `wide`: the first version whose texts have two bytes for a letter.
    Reader(const std::string& bytes, const char* magic, int wide) : m_bytes(bytes), m_wide(wide) {
        const std::string head = magic;
        if (bytes.compare(0, 1 + head.size(), static_cast<char>(head.size()) + head) == 0) {
            m_at = 1 + head.size();
            version = whole();
        } else if (bytes.size() > 12 && static_cast<std::size_t>(bytes[0]) == head.size() + 4 && bytes.compare(1, head.size(), head) == 0 && bytes[head.size() + 2] == '.') {
            old = true;   // "DTBOARD1.35"
            m_at = head.size() + 5;
            const auto digit = [&](std::size_t i) { return bytes[i] >= '0' && bytes[i] <= '9' ? bytes[i] - '0' : 0; };
            version = 10 * digit(head.size() + 3) + digit(head.size() + 4);
        } else {
            throw std::runtime_error("This is no file of DipTrace");
        }
    }

    int version = 0;
    bool old = false;   // the head of files before version 2

    std::size_t at() const { return m_at; }
    void to(std::size_t at) { m_at = at; }
    std::size_t size() const { return m_bytes.size(); }
    const std::string& bytes() const { return m_bytes; }

    int byte() { return need(1), one(m_at - 1); }
    int whole() {
        need(3);
        return ((one(m_at - 3) << 16) | (one(m_at - 2) << 8) | one(m_at - 1)) - 1'000'000;
    }
    int length() {
        need(4);
        const std::int64_t raw = (static_cast<std::int64_t>(one(m_at - 4)) << 24) | (one(m_at - 3) << 16) | (one(m_at - 2) << 8) | one(m_at - 1);
        const std::int64_t value = raw - 1'000'000'000;
        // Two kilometres are no board: here something else was taken for a length.
        if (value < -600'000'000 || value > 1'200'000'000) throw Damaged("a length");
        return static_cast<int>(value);
    }
    Place place() {
        Place made;
        made.x = length();
        made.y = length();
        return made;
    }
    std::vector<Place> places() {
        const int n = count(8);
        std::vector<Place> made;
        for (int i = 0; i < n; ++i) made.push_back(place());
        return made;
    }
    // How many things follow, each of at least `each` bytes.
    int count(std::size_t each = 1) {
        const int n = whole();
        if (n < 0 || static_cast<std::size_t>(n) * each > m_bytes.size() - m_at) throw Damaged("a count");
        return n;
    }
    std::string text() {   // as UTF-8
        std::string made;
        if (version < m_wide) {
            const std::size_t n = static_cast<std::size_t>(count());
            need(n);
            return m_bytes.substr(m_at - n, n);   // in a code page of Windows
        }
        need(2);
        const std::size_t n = static_cast<std::size_t>((one(m_at - 2) << 8) | one(m_at - 1));
        need(2 * n);
        const std::size_t from = m_at - 2 * n;
        for (std::size_t i = 0; i < n; ++i) {
            unsigned code = static_cast<unsigned>((one(from + 2 * i) << 8) | one(from + 2 * i + 1));
            if (code >= 0xD800 && code < 0xDC00 && i + 1 < n) {
                const unsigned low = static_cast<unsigned>((one(from + 2 * i + 2) << 8) | one(from + 2 * i + 3));
                if (low >= 0xDC00 && low < 0xE000) code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00), ++i;
            }
            if (code >= 0xD800 && code < 0xE000) code = 0xFFFD;
            if (code < 0x80) made += static_cast<char>(code);
            else if (code < 0x800) made += static_cast<char>(0xC0 | (code >> 6)), made += static_cast<char>(0x80 | (code & 0x3F));
            else if (code < 0x10000) made += static_cast<char>(0xE0 | (code >> 12)), made += static_cast<char>(0x80 | ((code >> 6) & 0x3F)), made += static_cast<char>(0x80 | (code & 0x3F));
            else made += static_cast<char>(0xF0 | (code >> 18)), made += static_cast<char>(0x80 | ((code >> 12) & 0x3F)), made += static_cast<char>(0x80 | ((code >> 6) & 0x3F)), made += static_cast<char>(0x80 | (code & 0x3F));
        }
        return made;
    }
    // Values nothing is made of: b a byte, i a whole number, L a length, s a text.
    void skip(const char* kinds) {
        for (; *kinds; ++kinds) {
            if (*kinds == 'b') byte();
            else if (*kinds == 'i') whole();
            else if (*kinds == 'L') length();
            else text();
        }
    }

private:
    const std::string& m_bytes;
    std::size_t m_at = 0;
    int m_wide;

    int one(std::size_t i) const { return static_cast<unsigned char>(m_bytes[i]); }
    void need(std::size_t n) {
        if (n > m_bytes.size() - m_at) throw Damaged("the end of the file");
        m_at += n;
    }
};

// A title block of a sheet; nothing is made of it.
inline void skipTitle(Reader& in) {
    in.skip("sLL");
    const int columns = in.count(), rows = in.count();
    if (columns > 1000 || rows > 1000) throw Damaged("a title block");
    for (int i = 0; i < columns + rows; ++i) in.skip("L");
    for (int i = 0; i < columns * rows; ++i) in.skip("ibbbb");
    for (int i = in.count(40); i > 0; --i) in.skip("biiibbbssLLLLbLL");
}
// A drawing of a footprint: its place in a board and in the pattern a part of a schematic brings along.
struct Drawn {
    int kind = 0, layer = 0, width = 0, size = 0;
    std::array<Place, 3> at;
    std::string text;
    std::vector<Place> points;
};
inline Drawn readDrawn(Reader& in) {
    Drawn made;
    made.kind = in.whole();
    for (Place& one : made.at) one = in.place();
    in.skip("b");
    made.layer = in.whole(), made.text = in.text();
    in.skip("sb");
    made.size = in.whole();
    in.skip("LLii");
    made.width = in.length(), made.points = in.places();
    return made;
}
constexpr const char* kDimension = "bbiiiiiiiiiiLLLLLLLibsiLLbLiibb";
constexpr const char* kModel = "sLLLLLLLLLbb";

// The nets by their number; one without a name gets one, and none has that of another.
inline std::map<int, std::string> netNames(const std::vector<std::pair<int, std::string>>& nets) {
    std::map<int, std::string> made;
    std::set<std::string> taken;
    for (const auto& [index, called] : nets) {
        std::string name = called.empty() ? "Net " + std::to_string(index) : called;
        if (!taken.insert(name).second) name += " (" + std::to_string(index) + ")", taken.insert(name);
        made[index] = name;
    }
    return made;
}

inline Coord toCoord(double value) { return static_cast<Coord>(value * 100 / 3 + (value < 0 ? -0.5 : 0.5)); }

}  // namespace ctrleda::io::diptrace
