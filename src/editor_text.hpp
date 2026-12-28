// Plain-text helpers for the GD Code+ Code Editor, paste and Pick .GDC paths.
// No Geode / Cocos dependencies, so tests/test_editor_input.cpp can run the
// exact same text pipeline the phone uses.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "gdc_compiler.hpp"

namespace gdcedit {

// CRLF / CR / U+2028 / U+2029 / U+0085 -> '\n', U+00A0 -> ' ', drops U+200B / U+FEFF.
std::string normalizeNewlines(std::string source);
std::string stripUtf8Bom(std::string source);
std::vector<std::string> splitLines(std::string const& code);
std::string joinLines(std::vector<std::string> const& lines);
bool isMarkdownFenceLine(std::string const& line);
std::string stripMarkdownCodeFences(std::string source);

// Everything the editor does to text before it keeps it (BOM, newlines, fences).
std::string prepareEditorText(std::string text);

// Same steps as GDCodeEditorPopup::onPaste -> adoptCode -> currentCode().
std::string editorPasteRoundTrip(std::string clipboard);

// True when a // comment swallows what is clearly more GDC+ code, which is what
// happens when Android drops the line breaks of a pasted program.
bool commentSwallowsCode(std::string const& source);

// Empty when the compiled result may be placed. Otherwise a user-facing reason
// (plain text) why Place in Level must stop before changing the level.
std::string placeBlockReason(std::string const& source, gdc::CompileResult const& result);

// Splits a GD object string ("1,..;1,..;") into [begin, end) ranges of at most
// perBatch non-empty entries. Every entry lands in exactly one range and each
// range ends right after a ';' (or at the end of the string).
std::vector<std::pair<size_t, size_t>> splitObjectBatches(std::string const& objects, int perBatch);

// Number of non-empty ';'-separated entries.
int countObjectEntries(std::string const& objects);

}  // namespace gdcedit
