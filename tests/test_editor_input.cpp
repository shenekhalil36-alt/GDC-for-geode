// GD Code+ v1.4.1 regression tests for the paste / Pick .GDC / placement text path.
// g++ -std=c++20 -Isrc tests/test_editor_input.cpp src/editor_text.cpp src/gdc_compiler.cpp -o /tmp/t && /tmp/t
#include "editor_text.hpp"
#include "gdc_compiler.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

static int failures = 0;
static void check(bool ok, std::string const& what) {
    std::cout << (ok ? "ok:   " : "FAIL: ") << what << "\n";
    if (!ok) failures++;
}

static std::string readAny(std::initializer_list<const char*> paths) {
    for (auto p : paths) {
        std::ifstream f(p, std::ios::binary);
        if (f) { std::stringstream ss; ss << f.rdbuf(); return ss.str(); }
    }
    return {};
}

static std::string replaceAll(std::string s, std::string const& from, std::string const& to) {
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) { s.replace(pos, from.size(), to); pos += to.size(); }
    return s;
}

static void expectChess(std::string const& label, std::string const& source) {
    auto r = gdc::compile(source);
    check(r.ok, label + " compiles: " + r.formattedError());
    check(r.objectCount == 43249 && r.triggerCount == 46395,
          label + " gives 43249 blocks + 46395 triggers (got " + std::to_string(r.objectCount) + " + " + std::to_string(r.triggerCount) + ")");
    check(gdcedit::placeBlockReason(source, r).empty(), label + " is allowed to be placed");
    check(r.headerString.find("kA22,1") != std::string::npos, label + " keeps platformer mode");
}

int main() {
    std::string src = readAny({"examples/chess_engine_100k.GDC", "../examples/chess_engine_100k.GDC"});
    check(src.size() > 15000, "examples/chess_engine_100k.GDC can be read (" + std::to_string(src.size()) + " bytes)");
    if (src.empty()) return 1;

    // 1. The exact Code Editor paste pipeline (onPaste -> adoptCode -> currentCode).
    std::string pasted = gdcedit::editorPasteRoundTrip(src);
    check(pasted.size() + 2 >= src.size(), "Paste keeps the whole file (" + std::to_string(pasted.size()) + " bytes, no 4096 cap)");
    expectChess("pasted chess_engine_100k", pasted);
    expectChess("pasted with CRLF", gdcedit::editorPasteRoundTrip(replaceAll(src, "\n", "\r\n")));
    expectChess("pasted with lone CR", gdcedit::editorPasteRoundTrip(replaceAll(src, "\n", "\r")));
    expectChess("pasted with U+2028 line separators", gdcedit::editorPasteRoundTrip(replaceAll(src, "\n", "\xE2\x80\xA8")));
    expectChess("pasted with U+00A0 spaces", gdcedit::editorPasteRoundTrip(replaceAll(src, " ", "\xC2\xA0")));
    expectChess("pasted inside a chat code fence", gdcedit::editorPasteRoundTrip("```gdc\n" + src + "\n```\n"));
    expectChess("pasted with a BOM", gdcedit::editorPasteRoundTrip("\xEF\xBB\xBF" + src));
    // Pick .GDC path: stripUtf8Bom(normalizeNewlines(file)).
    expectChess("Pick .GDC path", gdcedit::stripUtf8Bom(gdcedit::normalizeNewlines(src)));

    // 2. Placement batches cover every object exactly once.
    auto r = gdc::compile(pasted);
    int entries = gdcedit::countObjectEntries(r.objectsString);
    check(entries == 89644, "object string has 89644 entries (got " + std::to_string(entries) + ")");
    auto batches = gdcedit::splitObjectBatches(r.objectsString, 250);
    check(batches.size() == 359, "89644 objects split into 359 batches of <= 250 (got " + std::to_string(batches.size()) + ")");
    std::string joined; int sum = 0; bool sizesOk = true; size_t expectStart = 0; bool contiguous = true;
    for (auto [a, b] : batches) {
        std::string chunk = r.objectsString.substr(a, b - a);
        int n = gdcedit::countObjectEntries(chunk);
        if (n < 1 || n > 250) sizesOk = false;
        if (a != expectStart) contiguous = false;
        expectStart = b;
        sum += n; joined += chunk;
    }
    check(sizesOk && contiguous, "every batch has 1..250 objects and batches are contiguous");
    check(sum == 89644 && joined == r.objectsString, "batches re-join to the exact object string");

    // 3. A program that lost its line breaks must not be 'placed' as an empty level.
    std::string commented = readAny({"tests/data/chess_engine_100k_commented.GDC", "../tests/data/chess_engine_100k_commented.GDC"});
    check(!commented.empty(), "commented chess program can be read");
    std::string flat;
    for (char ch : commented) if (ch != '\n' && ch != '\r') flat.push_back(ch);
    auto rf = gdc::compile(flat);
    check(rf.ok && rf.totalCount() == 0, "flattened commented program compiles to 0 objects (the bg-only symptom)");
    check(!gdcedit::placeBlockReason(flat, rf).empty(), "Place in Level refuses the flattened program with a visible error");
    check(gdcedit::commentSwallowsCode(flat), "lost line breaks are detected");
    expectChess("commented program pasted with line breaks", gdcedit::editorPasteRoundTrip(commented));
    check(!gdcedit::commentSwallowsCode(commented), "normal // comments are not flagged");

    // 4. Empty programs are refused.
    auto empty = gdc::compile("level \"x\" { bg: #0E0A07; platformer: true; }\n");
    check(empty.ok && !gdcedit::placeBlockReason("level", empty).empty(), "header-only program is refused instead of only changing colours");

    // 5. v1.4.2: editor paste / Pick .GDC keep a 20 MB / 100k-line program intact.
    std::string big;
    big.reserve(21u * 1024u * 1024u);
    std::string longLine(240, 'x');
    for (int i = 0; i < 100000; i++) {
        big += "block(0, 0); // ";
        big += longLine;
        big += "\n";
    }
    while (big.size() < 20u * 1024u * 1024u) big += longLine + "\n";
    check(big.size() >= 20u * 1024u * 1024u, "generated editor program is at least 20 MB (" + std::to_string(big.size()) + " bytes)");
    auto bigLines = gdcedit::splitLines(big);
    check(bigLines.size() >= 100000, "generated editor program has at least 100000 lines (got " + std::to_string(bigLines.size()) + ")");
    std::string bigPasted = gdcedit::editorPasteRoundTrip(big);
    check(bigPasted == gdcedit::joinLines(bigLines), "Paste keeps a 20 MB / 100k-line program with no size cap");
    check(bigPasted.find(longLine) != std::string::npos, "Paste keeps a code line longer than 80 characters");
    std::string picked = gdcedit::stripUtf8Bom(gdcedit::normalizeNewlines(big));
    check(picked.size() == big.size() || picked.size() + 1 == big.size(),
          "Pick .GDC keeps the 20 MB program (" + std::to_string(picked.size()) + " bytes)");
    check(gdcedit::splitLines(picked).size() >= 100000, "Pick .GDC keeps 100000 lines");

    std::cout << (failures ? "FAILED " : "ALL PASSED ") << failures << "\n";
    return failures ? 1 : 0;
}
