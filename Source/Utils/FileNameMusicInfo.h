#pragma once

#include <cctype>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

/**
 * Key and tempo written into an audio file's name, as sample packs and DAW
 * exports name them: "Pad_Am_120bpm", "Guitar Loop - F# minor - 92.5 BPM",
 * "Keys_Ebmaj_bpm140". The standalone app uses them in place of key and tempo
 * detection on import.
 *
 * The parse is deliberately strict so ordinary words are not read as keys:
 * a bare note letter ("Vocal A") counts only after "key" or before a
 * "major"/"minor" word, and a bare number counts as tempo only next to "bpm".
 */
namespace FileNameMusicInfo
{
struct Info
{
    std::optional<int> keyRoot;   // pitch class, 0 = C
    bool keyMinor = false;
    std::optional<double> bpm;    // quarter notes per minute
};

namespace detail
{
inline std::string lower(std::string s)
{
    for (auto& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline bool isDigit(char c) { return c >= '0' && c <= '9'; }

inline std::string replaceAll(std::string s, const std::string& from, const std::string& to)
{
    for (size_t pos = s.find(from); pos != std::string::npos; pos = s.find(from, pos + to.size()))
        s.replace(pos, from.size(), to);
    return s;
}

// Words are letters, digits and '#'; a '.' between two digits stays inside
// the word so "92.5bpm" is one word.
inline std::vector<std::string> tokenize(const std::string& s)
{
    std::vector<std::string> tokens;
    std::string current;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const bool keep = std::isalnum(static_cast<unsigned char>(c)) || c == '#' ||
                          (c == '.' && i > 0 && i + 1 < s.size() && isDigit(s[i - 1]) &&
                           isDigit(s[i + 1]));
        if (keep) {
            current += c;
        } else if (!current.empty()) {
            tokens.push_back(current);
            current.clear();
        }
    }
    if (!current.empty())
        tokens.push_back(current);
    return tokens;
}

inline std::optional<double> parseNumber(const std::string& s)
{
    if (s.empty() || !isDigit(s.front()) || !isDigit(s.back()))
        return std::nullopt;
    int dots = 0;
    for (char c : s) {
        if (c == '.')
            ++dots;
        else if (!isDigit(c))
            return std::nullopt;
    }
    if (dots > 1)
        return std::nullopt;
    return std::strtod(s.c_str(), nullptr);
}

inline bool plausibleBpm(double bpm) { return bpm >= 40.0 && bpm <= 300.0; }

// 0 = not a quality word, 1 = major, 2 = minor.
inline int qualityWord(const std::string& token)
{
    const auto t = lower(token);
    if (t == "maj" || t == "major")
        return 1;
    if (t == "min" || t == "minor")
        return 2;
    return 0;
}

inline std::optional<double> parseBpm(const std::vector<std::string>& tokens)
{
    for (size_t i = 0; i < tokens.size(); ++i) {
        const auto t = lower(tokens[i]);
        std::optional<double> bpm;
        if (t.size() > 3 && t.compare(t.size() - 3, 3, "bpm") == 0)
            bpm = parseNumber(t.substr(0, t.size() - 3));             // 120bpm
        else if (t.size() > 3 && t.compare(0, 3, "bpm") == 0)
            bpm = parseNumber(t.substr(3));                            // bpm120
        else if (t == "bpm") {
            if (i > 0)
                bpm = parseNumber(tokens[i - 1]);                      // 120 bpm
            if (!(bpm && plausibleBpm(*bpm)) && i + 1 < tokens.size())
                bpm = parseNumber(tokens[i + 1]);                      // bpm 120
        }
        if (bpm && plausibleBpm(*bpm))
            return bpm;
    }
    return std::nullopt;
}

inline bool parseKeyToken(const std::vector<std::string>& tokens, size_t index,
                          int& root, bool& minor)
{
    const std::string& token = tokens[index];
    if (token.empty())
        return false;

    static constexpr int letterPitch[] = {9, 11, 0, 2, 4, 5, 7}; // A..G
    const char letter = token[0];
    const char upperLetter = static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
    if (upperLetter < 'A' || upperLetter > 'G')
        return false;
    const bool upperCase = letter == upperLetter;

    int pitch = letterPitch[upperLetter - 'A'];
    size_t pos = 1;
    bool accidental = false;
    std::string rest = token.substr(pos);
    const auto restLower = lower(rest);
    if (!rest.empty() && rest[0] == '#') {
        pitch += 1; pos += 1; accidental = true;
    } else if (restLower.compare(0, 5, "sharp") == 0) {
        pitch += 1; pos += 5; accidental = true;
    } else if (restLower.compare(0, 4, "flat") == 0) {
        pitch -= 1; pos += 4; accidental = true;
    } else if (!rest.empty() && rest[0] == 'b') {
        pitch -= 1; pos += 1; accidental = true;
    }
    rest = token.substr(pos);

    const auto nextQuality = index + 1 < tokens.size() ? qualityWord(tokens[index + 1]) : 0;
    const bool afterKeyWord = index > 0 && lower(tokens[index - 1]) == "key";

    bool isMinor = false;
    if (const int q = qualityWord(rest); q != 0) {
        isMinor = q == 2;                                   // Amin, F#major
    } else if (rest == "m") {
        if (!upperCase)
            return false;                                   // "am" is a word
        isMinor = true;                                     // Am, Ebm
    } else if (rest.empty()) {
        if (nextQuality != 0)
            isMinor = nextQuality == 2;                     // A minor
        else if (afterKeyWord || (accidental && upperCase))
            isMinor = false;                                // key C, F#, Bb
        else
            return false;                                   // a lone letter
    } else {
        return false;
    }

    root = (pitch + 12) % 12;
    minor = isMinor;
    return true;
}
} // namespace detail

/** Key and tempo found in a file name (without its extension). */
inline Info parse(const std::string& fileNameWithoutExtension)
{
    // Unicode sharp and flat signs, as UTF-8.
    auto s = detail::replaceAll(fileNameWithoutExtension, "\xE2\x99\xAF", "#");
    s = detail::replaceAll(s, "\xE2\x99\xAD", "b");

    const auto tokens = detail::tokenize(s);
    Info info;
    info.bpm = detail::parseBpm(tokens);
    for (size_t i = 0; i < tokens.size(); ++i) {
        int root = 0;
        bool minor = false;
        if (detail::parseKeyToken(tokens, i, root, minor)) {
            info.keyRoot = root;
            info.keyMinor = minor;
            break;
        }
    }
    return info;
}
} // namespace FileNameMusicInfo
