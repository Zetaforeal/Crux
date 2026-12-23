#include "crux/Ascii_Art.hpp"

#include <algorithm>
#include <array>

namespace crux {

namespace {

constexpr std::size_t kGlyphHeight = 6;
constexpr std::size_t kMaxBannerChars = 64;
using Glyph = std::array<std::string_view, kGlyphHeight>;

// ANSI Shadow 3D block glyphs (6 rows each).
const Glyph* lookup_glyph(char c) noexcept {
    if (c >= 'a' && c <= 'z') {
        c = static_cast<char>(c - ('a' - 'A'));
    }

    static constexpr Glyph kSpace = {"   ", "   ", "   ", "   ", "   ", "   "};
    static constexpr Glyph kDash  = {"      ", "      ", "█████╗", "╚════╝", "      ", "      "};
    static constexpr Glyph kUnder = {"      ", "      ", "      ", "      ", "█████╗", "╚════╝"};
    static constexpr Glyph kDot   = {"   ", "   ", "   ", "██╗", "╚═╝", "   "};

    static constexpr std::array<Glyph, 26> kLetters = {{
        // A
        {" █████╗ ", "██╔══██╗", "███████║", "██╔══██║", "██║  ██║", "╚═╝  ╚═╝"},
        // B
        {"██████╗ ", "██╔══██╗", "██████╔╝", "██╔══██╗", "██████╔╝", "╚═════╝ "},
        // C
        {" ██████╗", "██╔════╝", "██║     ", "██║     ", "╚██████╗", " ╚═════╝"},
        // D
        {"██████╗ ", "██╔══██╗", "██║  ██║", "██║  ██║", "██████╔╝", "╚═════╝ "},
        // E
        {"███████╗", "██╔════╝", "█████╗  ", "██╔══╝  ", "███████╗", "╚══════╝"},
        // F
        {"███████╗", "██╔════╝", "█████╗  ", "██╔══╝  ", "██║     ", "╚═╝     "},
        // G
        {" ██████╗ ", "██╔════╝ ", "██║  ███╗", "██║   ██║", "╚██████╔╝", " ╚═════╝ "},
        // H
        {"██╗  ██╗", "██║  ██║", "███████║", "██╔══██║", "██║  ██║", "╚═╝  ╚═╝"},
        // I
        {"██╗", "██║", "██║", "██║", "██║", "╚═╝"},
        // J
        {"     ██╗", "     ██║", "     ██║", "██   ██║", "╚█████╔╝", " ╚════╝ "},
        // K
        {"██╗  ██╗", "██║ ██╔╝", "█████╔╝ ", "██╔═██╗ ", "██║  ██╗", "╚═╝  ╚═╝"},
        // L
        {"██╗     ", "██║     ", "██║     ", "██║     ", "███████╗", "╚══════╝"},
        // M
        {"███╗   ███╗", "████╗ ████║", "██╔████╔██║", "██║╚██╔╝██║", "██║ ╚═╝ ██║", "╚═╝     ╚═╝"},
        // N
        {"███╗   ██╗", "████╗  ██║", "██╔██╗ ██║", "██║╚██╗██║", "██║ ╚████║", "╚═╝  ╚═══╝"},
        // O
        {" ██████╗ ", "██╔═══██╗", "██║   ██║", "██║   ██║", "╚██████╔╝", " ╚═════╝ "},
        // P
        {"██████╗ ", "██╔══██╗", "██████╔╝", "██╔═══╝ ", "██║     ", "╚═╝     "},
        // Q
        {" ██████╗ ", "██╔═══██╗", "██║   ██║", "██║▄▄ ██║", "╚██████╔╝", " ╚══▀▀═╝ "},
        // R
        {"██████╗ ", "██╔══██╗", "██████╔╝", "██╔══██╗", "██║  ██║", "╚═╝  ╚═╝"},
        // S
        {"███████╗", "██╔════╝", "███████╗", "╚════██║", "███████║", "╚══════╝"},
        // T
        {"████████╗", "╚══██╔══╝", "   ██║   ", "   ██║   ", "   ██║   ", "   ╚═╝   "},
        // U
        {"██╗   ██╗", "██║   ██║", "██║   ██║", "██║   ██║", "╚██████╔╝", " ╚═════╝ "},
        // V
        {"██╗   ██╗", "██║   ██║", "██║   ██║", "╚██╗ ██╔╝", " ╚████╔╝ ", "  ╚═══╝  "},
        // W
        {"██╗    ██╗", "██║    ██║", "██║ █╗ ██║", "██║███╗██║", "╚███╔███╔╝", " ╚══╝╚══╝ "},
        // X
        {"██╗  ██╗", "╚██╗██╔╝", " ╚███╔╝ ", " ██╔██╗ ", "██╔╝ ██╗", "╚═╝  ╚═╝"},
        // Y
        {"██╗   ██╗", "╚██╗ ██╔╝", " ╚████╔╝ ", "  ╚██╔╝  ", "   ██║   ", "   ╚═╝   "},
        // Z
        {"███████╗", "╚══███╔╝", "  ███╔╝ ", " ███╔╝  ", "███████╗", "╚══════╝"},
    }};

    static constexpr std::array<Glyph, 10> kDigits = {{
        // 0
        {" ██████╗ ", "██╔═████╗", "██║██╔██║", "████╔╝██║", "╚██████╔╝", " ╚═════╝ "},
        // 1
        {" ██╗", "███║", "╚██║", " ██║", " ██║", " ╚═╝"},
        // 2
        {"██████╗ ", "╚════██╗", " █████╔╝", "██╔═══╝ ", "███████╗", "╚══════╝"},
        // 3
        {"██████╗ ", "╚════██╗", " █████╔╝", " ╚═══██╗", "██████╔╝", "╚═════╝ "},
        // 4
        {"██╗  ██╗", "██║  ██║", "███████║", "╚════██║", "     ██║", "     ╚═╝"},
        // 5
        {"███████╗", "██╔════╝", "███████╗", "╚════██║", "███████║", "╚══════╝"},
        // 6
        {" ██████╗ ", "██╔════╝ ", "███████╗ ", "██╔═══██╗", "╚██████╔╝", " ╚═════╝ "},
        // 7
        {"███████╗", "╚════██║", "    ██╔╝", "   ██╔╝ ", "   ██║  ", "   ╚═╝  "},
        // 8
        {" █████╗ ", "██╔══██╗", "╚█████╔╝", "██╔══██╗", "╚█████╔╝", " ╚════╝ "},
        // 9
        {" █████╗ ", "██╔══██╗", "╚██████║", " ╚═══██║", " █████╔╝", " ╚════╝ "},
    }};

    if (c >= 'A' && c <= 'Z') return &kLetters[static_cast<std::size_t>(c - 'A')];
    if (c >= '0' && c <= '9') return &kDigits[static_cast<std::size_t>(c - '0')];
    if (c == ' ') return &kSpace;
    if (c == '-') return &kDash;
    if (c == '_') return &kUnder;
    if (c == '.') return &kDot;
    return nullptr;
}

std::size_t utf8_codepoints(std::string_view s) noexcept {
    std::size_t count = 0;
    for (char c : s) {
        if ((static_cast<unsigned char>(c) & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

} // namespace

BannerArt render_3d_banner(std::string_view text) {
    BannerArt art;
    art.lines.resize(kGlyphHeight);
    const std::size_t capped_chars = std::min(text.size(), kMaxBannerChars);
    for (auto& line : art.lines) {
        line.reserve(capped_chars * 34);
    }

    std::size_t rendered = 0;
    for (char c : text) {
        if (rendered >= kMaxBannerChars) break;
        const Glyph* g = lookup_glyph(c);
        if (!g) continue;
        for (std::size_t r = 0; r < kGlyphHeight; ++r) {
            if (rendered > 0) art.lines[r].push_back(' ');
            art.lines[r].append((*g)[r]);
        }
        ++rendered;
    }

    if (rendered == 0) {
        art.lines.clear();
        return art;
    }

    art.height = kGlyphHeight;
    for (const auto& line : art.lines) {
        art.width = std::max(art.width, utf8_codepoints(line));
    }
    return art;
}

} // namespace crux
