#include "editor_text.hpp"

#include <cctype>

namespace gdcedit {

std::string normalizeNewlines(std::string source) {
    std::string out;
    out.reserve(source.size());
    size_t n = source.size();
    for (size_t i = 0; i < n; i++) {
        unsigned char c = static_cast<unsigned char>(source[i]);
        if (c == '\r') {
            if (i + 1 < n && source[i + 1] == '\n') continue;
            out.push_back('\n');
        } else if (c == 0xE2 && i + 2 < n && static_cast<unsigned char>(source[i + 1]) == 0x80 &&
                   (static_cast<unsigned char>(source[i + 2]) == 0xA8 || static_cast<unsigned char>(source[i + 2]) == 0xA9)) {
            out.push_back('\n');  // U+2028 LINE SEPARATOR / U+2029 PARAGRAPH SEPARATOR
            i += 2;
        } else if (c == 0xE2 && i + 2 < n && static_cast<unsigned char>(source[i + 1]) == 0x80 &&
                   static_cast<unsigned char>(source[i + 2]) == 0x8B) {
            i += 2;  // U+200B ZERO WIDTH SPACE
        } else if (c == 0xEF && i + 2 < n && static_cast<unsigned char>(source[i + 1]) == 0xBB &&
                   static_cast<unsigned char>(source[i + 2]) == 0xBF && i != 0) {
            i += 2;  // stray U+FEFF inside the text
        } else if (c == 0xC2 && i + 1 < n && static_cast<unsigned char>(source[i + 1]) == 0x85) {
            out.push_back('\n');  // U+0085 NEXT LINE
            i += 1;
        } else if (c == 0xC2 && i + 1 < n && static_cast<unsigned char>(source[i + 1]) == 0xA0) {
            out.push_back(' ');  // U+00A0 NO-BREAK SPACE
            i += 1;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string stripUtf8Bom(std::string source) {
    if (source.size() >= 3 && static_cast<unsigned char>(source[0]) == 0xEF &&
        static_cast<unsigned char>(source[1]) == 0xBB && static_cast<unsigned char>(source[2]) == 0xBF) {
        source.erase(0, 3);
    }
    return source;
}

std::vector<std::string> splitLines(std::string const& code) {
    std::vector<std::string> lines;
    if (code.empty()) return lines;
    std::string current;
    for (char c : code) {
        if (c == '\n') {
            lines.push_back(current);
            current.clear();
        } else if (c != '\r') {
            current.push_back(c);
        }
    }
    if (!current.empty() || lines.empty()) lines.push_back(current);
    return lines;
}

std::string joinLines(std::vector<std::string> const& lines) {
    std::string out;
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

bool isMarkdownFenceLine(std::string const& line) {
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
    if (i + 3 > line.size() || line[i] != '`' || line[i + 1] != '`' || line[i + 2] != '`') return false;
    i += 3;
    while (i < line.size()) {
        unsigned char c = static_cast<unsigned char>(line[i]);
        if (std::isalnum(c) || line[i] == '+' || line[i] == '-' || line[i] == '_' || line[i] == '.') i++;
        else break;
    }
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) i++;
    return i == line.size();
}

std::string stripMarkdownCodeFences(std::string source) {
    source = normalizeNewlines(std::move(source));
    if (source.empty()) return source;
    auto lines = splitLines(source);
    if (lines.empty() || !isMarkdownFenceLine(lines.front())) return source;
    lines.erase(lines.begin());
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    if (!lines.empty() && isMarkdownFenceLine(lines.back())) lines.pop_back();
    return joinLines(lines);
}

std::string prepareEditorText(std::string text) {
    return stripMarkdownCodeFences(stripUtf8Bom(normalizeNewlines(std::move(text))));
}

std::string editorPasteRoundTrip(std::string clipboard) {
    return joinLines(splitLines(prepareEditorText(std::move(clipboard))));
}

namespace {

bool hasWord(std::string const& text, char const* word) {
    std::string w(word);
    size_t pos = 0;
    while ((pos = text.find(w, pos)) != std::string::npos) {
        bool startOk = pos == 0 || !(std::isalnum(static_cast<unsigned char>(text[pos - 1])) || text[pos - 1] == '_');
        size_t end = pos + w.size();
        bool endOk = end < text.size() && (text[end] == ' ' || text[end] == '\t' || text[end] == '(' || text[end] == '{' || text[end] == '"');
        if (startOk && endOk) return true;
        pos = end;
    }
    return false;
}

}  // namespace

bool commentSwallowsCode(std::string const& source) {
    size_t n = source.size();
    bool inString = false;
    for (size_t i = 0; i < n; i++) {
        char c = source[i];
        if (inString) {
            if (c == '\\') { i++; continue; }
            if (c == '"' || c == '\n') inString = false;
            continue;
        }
        if (c == '"') { inString = true; continue; }
        if (c == '/' && i + 1 < n && source[i + 1] == '*') {
            auto end = source.find("*/", i + 2);
            if (end == std::string::npos) return false;
            i = end + 1;
            continue;
        }
        if (c == '/' && i + 1 < n && source[i + 1] == '/') {
            auto end = source.find('\n', i);
            std::string body = source.substr(i + 2, (end == std::string::npos ? n : end) - (i + 2));
            int semis = 0, braces = 0;
            for (char b : body) {
                if (b == ';') semis++;
                if (b == '{' || b == '}') braces++;
            }
            bool keywords = hasWord(body, "level") || hasWord(body, "fn") || hasWord(body, "group") ||
                            hasWord(body, "let") || hasWord(body, "item") || hasWord(body, "for") ||
                            hasWord(body, "spawn") || hasWord(body, "block");
            if (body.size() >= 160 && semis >= 3 && (braces >= 2 || keywords)) return true;
            if (end == std::string::npos) return false;
            i = end;
        }
    }
    return false;
}

std::string placeBlockReason(std::string const& source, gdc::CompileResult const& result) {
    if (!result.ok) return {};
    bool swallowed = commentSwallowsCode(source);
    if (swallowed) {
        return "The line breaks were lost when this code was pasted, so a // comment hid the rest of the program "
               "and nothing would be placed. The level was not changed.\n\n"
               "In the Code Editor tap Clear, then tap the Paste button (do not paste into the text box), "
               "or use Pick .GDC File.";
    }
    if (result.objectCount + result.triggerCount <= 0) {
        return "This code made 0 blocks and 0 triggers, so there is nothing to place. The level was not changed.\n\n"
               "If you pasted a long program, the line breaks may have been lost and a // comment hid the code. "
               "Tap Clear, then use the Paste button or Pick .GDC File.";
    }
    return {};
}

int countObjectEntries(std::string const& objects) {
    int n = 0;
    bool any = false;
    for (char ch : objects) {
        if (ch == ';') {
            if (any) n++;
            any = false;
        } else if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            any = true;
        }
    }
    if (any) n++;
    return n;
}

std::vector<std::pair<size_t, size_t>> splitObjectBatches(std::string const& objects, int perBatch) {
    std::vector<std::pair<size_t, size_t>> out;
    if (perBatch < 1) perBatch = 1;
    size_t start = 0;
    int count = 0;
    bool any = false;
    for (size_t i = 0; i < objects.size(); i++) {
        char ch = objects[i];
        if (ch == ';') {
            if (any) count++;
            any = false;
            if (count >= perBatch) {
                out.emplace_back(start, i + 1);
                start = i + 1;
                count = 0;
            }
        } else if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            any = true;
        }
    }
    if (any) count++;
    if (count > 0) out.emplace_back(start, objects.size());
    return out;
}

}  // namespace gdcedit
