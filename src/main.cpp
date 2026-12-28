// GD Code+ - a Geode mod for Geometry Dash 2.2091 (Geode 6.2.0) by Shene Khalil.
//
// Adds a circular "+" button to the My Levels browser.
// The button opens a popup where you can pick a .GDC file or write GDC+ code in
// the built-in Code Editor, choose one of your local levels (or a new one),
// choose Replace / Append, and press "Place in Level".
// The embedded GDC+ compiler (gdc_compiler.cpp) turns the code into Geometry Dash
// object and trigger strings. The mod then opens GD's editor and places those
// objects with LevelEditorLayer::createObjectsFromString. It never reads or
// writes GJGameLevel::m_levelString.

#include <Geode/Geode.hpp>
#include <Geode/modify/LevelBrowserLayer.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/binding/GJEffectManager.hpp>
#include <Geode/binding/ColorAction.hpp>
#include <Geode/binding/ColorActionSprite.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/general.hpp>  // clipboard::read / clipboard::write (Geode 6.2.0)
#include <Geode/loader/Loader.hpp>  // queueInMainThread (Geode 6.2.0)

#include "gdc_compiler.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <pthread.h>
#include <string>
#include <unistd.h>
#include <vector>

using namespace geode::prelude;

namespace {

constexpr char const* kEditorCodeKey = "editor-code";
constexpr char const* kAsciiFilter =
    " !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~";
constexpr size_t kMaxSourceBytes = 8u * 1024u * 1024u;
constexpr size_t kMaxPersistedEditorBytes = 64u * 1024u;
constexpr int kEditorPageSize = 100;
constexpr size_t kMaxAlertChars = 700;
constexpr size_t kMaxInputChars = 4096;
constexpr size_t kMaxLabelChars = 80;
constexpr size_t kConvertStackBytes = 2u * 1024u * 1024u;
constexpr int kPlaceBatchObjects = 250;

constexpr char const* kStarterTemplate =
    "level \"My GDC Level\" {\n"
    "    speed: 1x;\n"
    "    bg: #14182E;\n"
    "    ground: #1F264A;\n"
    "}\n"
    "\n"
    "for i in 0..8 {\n"
    "    block(i, 0);\n"
    "}\n"
    "spike(3, 1);\n"
    "spike(6, 1);\n"
    "group glow {\n"
    "    block(9, 1);\n"
    "    block(9, 2);\n"
    "}\n"
    "move(at: 4, group: glow, dy: 2, time: 1);\n";

void logPhase(char const* phase) {
    geode::log::info("[GD Code+] {}", phase);
}

std::mutex g_lastRunMutex;

std::string lastRunLogPath() {
    // Geode 6.2.0 Mod::getSaveDir() returns asp::fs::Path. Convert with
    // Path::string(), the same way this file already converts picked paths.
    if (auto mod = Mod::get()) {
        return (mod->getSaveDir() / "last-run.log").string();
    }
    return "last-run.log";
}

void lastRunWrite(std::string const& line, bool truncate, bool sync = true) {
    std::lock_guard<std::mutex> lock(g_lastRunMutex);
    try {
        auto path = lastRunLogPath();
        FILE* fp = std::fopen(path.c_str(), truncate ? "w" : "a");
        if (!fp) return;
        std::fputs(line.c_str(), fp);
        std::fputc('\n', fp);
        std::fflush(fp);
        if (sync) {
            int fd = fileno(fp);
            if (fd >= 0) ::fsync(fd);
        }
        std::fclose(fp);
    } catch (...) {
    }
}

void lastRunReset() {
    lastRunWrite("tap", true);
}

void lastRunLog(std::string const& step, bool sync = true) {
    lastRunWrite(step, false, sync);
    logPhase(step.c_str());
}

std::string readLastRunLogTail(size_t maxLines) {
    try {
        auto path = lastRunLogPath();
        std::ifstream in(path);
        if (!in) return "No Place in Level log yet.";
        std::vector<std::string> lines;
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
        if (lines.empty()) return "The last-run log is empty.";
        size_t start = lines.size() > maxLines ? lines.size() - maxLines : 0;
        std::string out;
        for (size_t i = start; i < lines.size(); i++) {
            if (!out.empty()) out.push_back('\n');
            out += lines[i];
        }
        return out;
    } catch (...) {
        return "Could not read last-run.log.";
    }
}

std::string truncateForUi(std::string text, size_t maxChars) {
    if (text.size() <= maxChars) return text;
    if (maxChars <= 3) return text.substr(0, maxChars);
    text.resize(maxChars - 3);
    text += "...";
    return text;
}

std::string sanitizeAlertText(std::string text) {
    for (char& c : text) {
        if (c == '<') c = '(';
        else if (c == '>') c = ')';
    }
    return truncateForUi(std::move(text), kMaxAlertChars);
}

std::string levelNameOf(GJGameLevel* level) {
    if (!level) return "";
    std::string name = level->m_levelName;
    if (name.empty()) return "Unnamed";
    return truncateForUi(std::move(name), kMaxLabelChars);
}

std::vector<GJGameLevel*> localLevels() {
    std::vector<GJGameLevel*> out;
    auto manager = LocalLevelManager::get();
    if (!manager || !manager->m_localLevels) return out;
    for (auto level : CCArrayExt<GJGameLevel*>(manager->m_localLevels)) {
        if (level) out.push_back(level);
    }
    return out;
}

void showAlert(char const* title, std::string const& text) {
    // FLAlertLayer / MultilineBitmapFont treat '<' and '>' as colour tags.
    // Unescaped filename or level-name characters have crashed Android.
    std::string safe = sanitizeAlertText(text);
    if (safe.empty()) safe = " ";
    if (auto alert = FLAlertLayer::create(title, safe.c_str(), "OK")) {
        alert->show();
    }
}

void showTaggedAlert(char const* title, std::string const& text) {
    std::string safe = text;
    if (safe.size() > kMaxAlertChars) safe = truncateForUi(safe, kMaxAlertChars);
    if (safe.empty()) safe = " ";
    if (auto alert = FLAlertLayer::create(title, safe.c_str(), "OK")) {
        alert->show();
    }
}

void showLogAlert() {
    std::string text = readLastRunLogTail(35);
    for (char& c : text) {
        if (c == '<') c = '(';
        else if (c == '>') c = ')';
    }
    if (text.size() > 1800) text = truncateForUi(std::move(text), 1800);
    if (text.empty()) text = " ";
    if (auto alert = FLAlertLayer::create("GD Code+ Log", text.c_str(), "OK")) {
        alert->show();
    }
}

std::string stripUtf8Bom(std::string source) {
    if (source.size() >= 3 && static_cast<unsigned char>(source[0]) == 0xEF &&
        static_cast<unsigned char>(source[1]) == 0xBB && static_cast<unsigned char>(source[2]) == 0xBF) {
        source.erase(0, 3);
    }
    return source;
}

std::string normalizeNewlines(std::string source) {
    std::string out;
    out.reserve(source.size());
    for (size_t i = 0; i < source.size(); i++) {
        if (source[i] == '\r') {
            if (i + 1 < source.size() && source[i + 1] == '\n') continue;
            out.push_back('\n');
        } else {
            out.push_back(source[i]);
        }
    }
    return out;
}

bool isBlank(std::string const& source) {
    return source.find_first_not_of(" \t\r\n") == std::string::npos;
}

int parseIntPrefix(std::string const& text, int fallback) {
    if (text.empty()) return fallback;
    char* end = nullptr;
    long value = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str()) return fallback;
    return static_cast<int>(value);
}

// Header is comma-separated key,value pairs from gdc::compile (kA22, kA4, kS38, ...).
struct HeaderSettings {
    bool platformer = false;
    bool hasSpeed = false;
    int speed = 0;
    bool hasSong = false;
    int songId = 0;
    std::string colors;
};

HeaderSettings parseHeaderSettings(std::string const& header) {
    HeaderSettings settings;
    size_t i = 0;
    while (i < header.size()) {
        auto comma = header.find(',', i);
        if (comma == std::string::npos) break;
        std::string key = header.substr(i, comma - i);
        auto next = header.find(',', comma + 1);
        std::string value = next == std::string::npos
            ? header.substr(comma + 1)
            : header.substr(comma + 1, next - comma - 1);
        if (key == "kA22") settings.platformer = value == "1";
        else if (key == "kA4") {
            settings.hasSpeed = true;
            settings.speed = parseIntPrefix(value, 0);
        } else if (key == "kA1") {
            settings.hasSong = true;
            settings.songId = parseIntPrefix(value, 0);
        } else if (key == "kS38") {
            settings.colors = value;
        }
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return settings;
}

// Plain data only. Set on the main thread after compile, consumed by LevelEditorLayer::init.
// The level pointer is retained until the placement runs so a new level cannot be freed
// before Geometry Dash's editor takes it.
struct PendingPlacement {
    bool active = false;
    GJGameLevel* level = nullptr;
    std::string objectsString;
    std::string colorString;
    std::string sourceName;
    bool replace = true;
    bool platformer = false;
    bool hasSpeed = false;
    int speed = 0;
    bool hasSong = false;
    int songId = 0;
    int objectCount = 0;
    int triggerCount = 0;
    int groupCount = 0;
};

PendingPlacement g_pending;
std::string g_placeSummary;

void clearPending() {
    GJGameLevel* level = g_pending.level;
    g_pending = {};
    if (level) level->release();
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

// Drop a surrounding ``` / ```gdc fence so chat-copied GDC+ pastes cleanly.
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

int countLines(std::string const& code) {
    if (code.empty()) return 0;
    int lines = 1;
    for (char c : code) {
        if (c == '\n') lines++;
    }
    if (!code.empty() && code.back() == '\n') lines--;
    return std::max(lines, 1);
}

void persistEditorCode(std::string const& code) {
    try {
        // saved.json is written on the main thread. Never serialize a 232 KB
        // .GDC file (examples/chess.GDC) into Mod saved values.
        if (code.size() > kMaxPersistedEditorBytes) return;
        if (auto mod = Mod::get()) mod->setSavedValue<std::string>(kEditorCodeKey, code);
    } catch (...) {
    }
}

std::string loadEditorCode() {
    try {
        if (auto mod = Mod::get()) {
            auto code = mod->getSavedValue<std::string>(kEditorCodeKey, "");
            if (code.size() > kMaxPersistedEditorBytes) return {};
            return code;
        }
    } catch (...) {
    }
    return {};
}

std::string editorStatusLabel(std::string const& code) {
    int n = countLines(code);
    return fmt::format("Editor: {} line{}", n, n == 1 ? "" : "s");
}

// Geode 6.2.0 on Android asks the launcher to create a document, then the
// launcher usually resolves the SAF URI to a real filesystem path. Some
// devices / launcher builds can still hand back a content:// or other URI.
// Mutating those strings (for example appending ".GDC") would break the URI,
// so extension fixes are applied only to ordinary filesystem paths.
bool looksLikeUriPath(std::string const& path) {
    if (path.rfind("content:", 0) == 0) return true;
    if (path.rfind("file:", 0) == 0) return true;
    return path.find("://") != std::string::npos;
}

std::string fileNameOfPath(std::string const& path) {
    auto slash = path.find_last_of("/\\");
    if (slash == std::string::npos) return path;
    auto name = path.substr(slash + 1);
    return name.empty() ? path : name;
}

bool hasGdcExtension(std::string const& path) {
    auto name = fileNameOfPath(path);
    if (name.size() < 4) return false;
    std::string ext = name.substr(name.size() - 4);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".gdc";
}

std::string ensureGdcExtension(std::string path) {
    if (path.empty() || looksLikeUriPath(path) || hasGdcExtension(path)) return path;
    return path + ".GDC";
}

}  // namespace

// ---------------------------------------------------------------------------
// Built-in GDC+ code editor
// ---------------------------------------------------------------------------

class GDCodeEditorPopup : public geode::Popup {
protected:
    std::vector<std::string> m_lines;
    std::string m_fullCode;
    bool m_previewOnly = false;
    bool m_closed = false;
    int m_selectedLine = -1;
    int m_page = 0;
    std::function<void(std::string)> m_onSave;
    // Keeps the save-file picker task alive; cancelled automatically when the popup closes.
    async::TaskHolder<file::PickResult> m_saveTask;

    ScrollLayer* m_scroll = nullptr;
    CCMenu* m_lineMenu = nullptr;
    TextInput* m_input = nullptr;
    CCLabelBMFont* m_statusLabel = nullptr;
    CCLabelBMFont* m_pageLabel = nullptr;

    static constexpr float kPanelW = 428.f;
    static constexpr float kPanelH = 138.f;
    static constexpr float kLineH = 16.f;

    bool setup() {
        this->setTitle("GDC+ Code Editor");
        if (!m_buttonMenu || !m_mainLayer) return false;

        m_buttonMenu->setAnchorPoint({0.f, 0.f});
        m_buttonMenu->setPosition({0.f, 0.f});
        m_buttonMenu->setContentSize(m_size);
        float cx = m_size.width / 2.f;

        auto panel = CCScale9Sprite::create("square02b_001.png");
        if (!panel) return false;
        panel->setContentSize({kPanelW, kPanelH});
        panel->setColor({0, 0, 0});
        panel->setOpacity(150);
        panel->setPosition({cx, 180.f});
        m_mainLayer->addChild(panel);

        float scrollW = kPanelW - 8.f;
        float scrollH = kPanelH - 8.f;
        m_scroll = ScrollLayer::create({scrollW, scrollH});
        if (!m_scroll || !m_scroll->m_contentLayer) return false;
        m_scroll->setPosition({cx - scrollW / 2.f, 180.f - scrollH / 2.f});
        m_mainLayer->addChild(m_scroll);

        m_lineMenu = CCMenu::create();
        if (!m_lineMenu) return false;
        m_lineMenu->setAnchorPoint({0.f, 0.f});
        m_lineMenu->setPosition({0.f, 0.f});
        m_scroll->m_contentLayer->addChild(m_lineMenu);

        m_input = TextInput::create(310.f, "Type a GDC+ line...", "chatFont.fnt");
        if (m_input) {
            m_input->setDisplayEmojis(false);
            m_input->setFilter(kAsciiFilter);
            m_input->setMaxCharCount(static_cast<int>(kMaxInputChars));
            m_input->setPosition({cx - 58.f, 86.f});
            m_input->setEnterCallback([this](std::string const&) { this->onAddLine(nullptr); });
            m_mainLayer->addChild(m_input);
        }

        auto addSpr = ButtonSprite::create("+ Line", "goldFont.fnt", "GJ_button_01.png", .7f);
        if (!addSpr) return false;
        addSpr->setScale(.55f);
        auto addBtn = CCMenuItemSpriteExtra::create(addSpr, this, menu_selector(GDCodeEditorPopup::onAddLine));
        if (!addBtn) return false;
        addBtn->setPosition({cx + 128.f, 86.f});
        m_buttonMenu->addChild(addBtn);

        auto setSpr = ButtonSprite::create("Set", "goldFont.fnt", "GJ_button_02.png", .7f);
        if (!setSpr) return false;
        setSpr->setScale(.55f);
        auto setBtn = CCMenuItemSpriteExtra::create(setSpr, this, menu_selector(GDCodeEditorPopup::onSetLine));
        if (!setBtn) return false;
        setBtn->setPosition({cx + 176.f, 86.f});
        m_buttonMenu->addChild(setBtn);

        auto delSpr = ButtonSprite::create("Del", "goldFont.fnt", "GJ_button_06.png", .7f);
        if (!delSpr) return false;
        delSpr->setScale(.55f);
        auto delBtn = CCMenuItemSpriteExtra::create(delSpr, this, menu_selector(GDCodeEditorPopup::onDeleteLine));
        if (!delBtn) return false;
        delBtn->setPosition({cx + 214.f, 86.f});
        m_buttonMenu->addChild(delBtn);

        m_statusLabel = CCLabelBMFont::create("Tap a line to edit it", "chatFont.fnt");
        if (!m_statusLabel) return false;
        m_statusLabel->setScale(.55f);
        m_statusLabel->setPosition({cx, 60.f});
        m_mainLayer->addChild(m_statusLabel);

        auto prevPageSpr = ButtonSprite::create("Prev", "goldFont.fnt", "GJ_button_04.png", .6f);
        if (!prevPageSpr) return false;
        prevPageSpr->setScale(.42f);
        auto prevPageBtn = CCMenuItemSpriteExtra::create(prevPageSpr, this, menu_selector(GDCodeEditorPopup::onPrevPage));
        if (!prevPageBtn) return false;
        prevPageBtn->setPosition({cx - 150.f, 60.f});
        m_buttonMenu->addChild(prevPageBtn);

        auto nextPageSpr = ButtonSprite::create("Next", "goldFont.fnt", "GJ_button_04.png", .6f);
        if (!nextPageSpr) return false;
        nextPageSpr->setScale(.42f);
        auto nextPageBtn = CCMenuItemSpriteExtra::create(nextPageSpr, this, menu_selector(GDCodeEditorPopup::onNextPage));
        if (!nextPageBtn) return false;
        nextPageBtn->setPosition({cx + 150.f, 60.f});
        m_buttonMenu->addChild(nextPageBtn);

        m_pageLabel = CCLabelBMFont::create(" ", "chatFont.fnt");
        if (m_pageLabel) {
            m_pageLabel->setScale(.45f);
            m_pageLabel->setPosition({cx, 46.f});
            m_mainLayer->addChild(m_pageLabel);
        }

        // Six toolbar buttons have to fit the 460-wide popup on Android, so
        // "Save & Close" is shortened to "Done" and the row is spaced from the
        // measured button widths instead of fixed offsets.
        struct ToolBtn {
            CCMenuItemSpriteExtra* btn = nullptr;
            float width = 0.f;
        };
        std::vector<ToolBtn> tools;
        auto makeTool = [&](char const* text, char const* bg, SEL_MenuHandler sel) -> bool {
            auto spr = ButtonSprite::create(text, "goldFont.fnt", bg, .65f);
            if (!spr) return false;
            spr->setScale(.48f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, sel);
            if (!btn) return false;
            m_buttonMenu->addChild(btn);
            tools.push_back({btn, spr->getScaledContentSize().width});
            return true;
        };
        if (!makeTool("Paste", "GJ_button_04.png", menu_selector(GDCodeEditorPopup::onPaste))) return false;
        if (!makeTool("Copy", "GJ_button_04.png", menu_selector(GDCodeEditorPopup::onCopy))) return false;
        if (!makeTool("Template", "GJ_button_05.png", menu_selector(GDCodeEditorPopup::onTemplate))) return false;
        if (!makeTool("Clear", "GJ_button_06.png", menu_selector(GDCodeEditorPopup::onClear))) return false;
        if (!makeTool("Save .GDC", "GJ_button_02.png", menu_selector(GDCodeEditorPopup::onSaveGdc))) return false;
        if (!makeTool("Done", "GJ_button_01.png", menu_selector(GDCodeEditorPopup::onSaveClose))) return false;

        float gap = 5.f;
        float totalW = gap * static_cast<float>(tools.size() > 0 ? tools.size() - 1 : 0);
        for (auto const& tool : tools) totalW += tool.width;
        float maxW = m_size.width - 16.f;
        if (totalW > maxW && totalW > 0.f) {
            float shrink = maxW / totalW;
            gap *= shrink;
            totalW = gap * static_cast<float>(tools.size() > 0 ? tools.size() - 1 : 0);
            for (auto& tool : tools) {
                tool.btn->setScale(tool.btn->getScale() * shrink);
                tool.width *= shrink;
                totalW += tool.width;
            }
        }
        float x = (m_size.width - totalW) / 2.f;
        for (auto const& tool : tools) {
            tool.btn->setPosition({x + tool.width / 2.f, 30.f});
            x += tool.width + gap;
        }

        refreshViewer(true);
        return true;
    }

    std::string currentCode() const {
        return joinLines(m_lines);
    }

    int pageCount() const {
        if (m_lines.empty()) return 1;
        return static_cast<int>((m_lines.size() + static_cast<size_t>(kEditorPageSize) - 1) / static_cast<size_t>(kEditorPageSize));
    }

    void clampPage() {
        int pages = pageCount();
        if (m_page < 0) m_page = 0;
        if (m_page >= pages) m_page = pages - 1;
    }

    void adoptCode(std::string code) {
        m_fullCode = stripMarkdownCodeFences(stripUtf8Bom(normalizeNewlines(std::move(code))));
        m_previewOnly = false;
        m_lines = splitLines(m_fullCode);
        m_selectedLine = -1;
        m_page = 0;
    }

    std::string preparedEditorText(std::string text) const {
        return stripMarkdownCodeFences(stripUtf8Bom(normalizeNewlines(std::move(text))));
    }

    void insertPreparedLines(std::vector<std::string> extra, bool replaceSelected) {
        if (extra.empty()) extra.push_back("");
        if (replaceSelected && m_selectedLine >= 0 && m_selectedLine < static_cast<int>(m_lines.size())) {
            m_lines.erase(m_lines.begin() + m_selectedLine);
            m_lines.insert(m_lines.begin() + m_selectedLine, extra.begin(), extra.end());
            m_selectedLine += static_cast<int>(extra.size()) - 1;
        } else if (!replaceSelected && m_selectedLine >= 0 && m_selectedLine < static_cast<int>(m_lines.size())) {
            m_lines.insert(m_lines.begin() + m_selectedLine + 1, extra.begin(), extra.end());
            m_selectedLine += static_cast<int>(extra.size());
        } else {
            m_lines.insert(m_lines.end(), extra.begin(), extra.end());
            m_selectedLine = static_cast<int>(m_lines.size()) - 1;
        }
    }

    // Android TextInput can still hold typed/pasted text that was never added
    // with + Line / Set. Keep that text instead of dropping it on Done/close.
    void flushPendingInput() {
        if (!m_input) return;
        std::string text = m_input->getString();
        if (text.empty()) return;
        text = preparedEditorText(std::move(text));
        if (text.find('\n') != std::string::npos) {
            insertPreparedLines(splitLines(text), true);
        } else if (m_selectedLine >= 0 && m_selectedLine < static_cast<int>(m_lines.size())) {
            m_lines[m_selectedLine] = text;
        } else {
            m_lines.push_back(text);
            m_selectedLine = static_cast<int>(m_lines.size()) - 1;
        }
        m_input->setString("");
        persistBuffer();
        refreshViewer(false);
    }

    void setStatus(std::string const& text) {
        if (m_statusLabel) m_statusLabel->setString(text.c_str());
    }

    void persistBuffer() { persistEditorCode(currentCode()); }

    void refreshViewer(bool scrollTop) {
        if (!m_scroll || !m_lineMenu) return;

        float keepScroll = m_scroll->getScrollFromTop();
        m_lineMenu->removeAllChildren();
        m_scroll->m_contentLayer->removeChildByTag(42);

        float viewW = m_scroll->getContentSize().width;
        float viewH = m_scroll->getContentSize().height;
        clampPage();
        size_t pageStart = static_cast<size_t>(m_page) * static_cast<size_t>(kEditorPageSize);
        size_t visibleLines = 0;
        if (!m_lines.empty() && pageStart < m_lines.size()) {
            visibleLines = std::min(m_lines.size() - pageStart, static_cast<size_t>(kEditorPageSize));
        }
        float contentH = std::max(viewH, static_cast<float>(visibleLines) * kLineH + 4.f);
        if (m_lines.empty()) contentH = viewH;
        m_scroll->m_contentLayer->setContentSize({viewW, contentH});
        m_lineMenu->setContentSize({viewW, contentH});
        if (m_pageLabel) {
            m_pageLabel->setString(fmt::format("Page {} / {}  ({} lines)", m_page + 1, pageCount(), m_lines.size()).c_str());
        }

        if (m_lines.empty()) {
            auto hint = CCLabelBMFont::create(
                "No code yet. Type a line below, tap Paste, or tap Template.",
                "chatFont.fnt");
            if (hint) {
                hint->setScale(.55f);
                hint->setPosition({viewW / 2.f, viewH / 2.f});
                hint->setTag(42);
                hint->limitLabelWidth(viewW - 16.f, .55f, .2f);
                m_scroll->m_contentLayer->addChild(hint);
            }
        } else {
            for (size_t rowIndex = 0; rowIndex < visibleLines; rowIndex++) {
                size_t i = pageStart + rowIndex;
                bool selected = static_cast<int>(i) == m_selectedLine;
                auto row = CCScale9Sprite::create("square02b_001.png");
                if (!row) continue;
                row->setContentSize({viewW - 4.f, kLineH - 1.f});
                row->setColor(selected ? ccColor3B{255, 210, 60} : ccColor3B{20, 24, 46});
                row->setOpacity(selected ? 220 : 90);

                std::string shown = m_lines[i].empty() ? " " : truncateForUi(m_lines[i], kMaxLabelChars);
                auto label = CCLabelBMFont::create(
                    fmt::format("{}  {}", i + 1, shown).c_str(), "chatFont.fnt");
                if (label) {
                    label->setAnchorPoint({0.f, .5f});
                    label->setPosition({6.f, (kLineH - 1.f) / 2.f});
                    label->setColor(selected ? ccColor3B{40, 28, 0} : ccColor3B{255, 255, 255});
                    label->limitLabelWidth(viewW - 18.f, .55f, .2f);
                    row->addChild(label);
                }

                auto item = CCMenuItemSpriteExtra::create(row, this, menu_selector(GDCodeEditorPopup::onSelectLine));
                if (!item) continue;
                item->setTag(static_cast<int>(i));
                item->setPosition({viewW / 2.f, contentH - (static_cast<float>(rowIndex) + .5f) * kLineH - 2.f});
                m_lineMenu->addChild(item);
            }
        }

        if (scrollTop) m_scroll->scrollToTop();
        else m_scroll->scrollToFromTop(keepScroll);
    }

    void onPrevPage(CCObject*) {
        if (m_page > 0) m_page--;
        refreshViewer(true);
    }

    void onNextPage(CCObject*) {
        if (m_page + 1 < pageCount()) m_page++;
        refreshViewer(true);
    }

    void onSelectLine(CCObject* sender) {
        if (!sender) return;
        int index = sender->getTag();
        if (index < 0 || index >= static_cast<int>(m_lines.size())) return;
        m_selectedLine = index;
        m_page = index / kEditorPageSize;
        if (m_input) m_input->setString(m_lines[index]);
        setStatus(fmt::format("Selected line {}", index + 1));
        refreshViewer(false);
    }

    void onAddLine(CCObject*) {
        std::string text = preparedEditorText(m_input ? m_input->getString() : "");
        if (text.find('\n') != std::string::npos || text.find('\r') != std::string::npos) {
            insertPreparedLines(splitLines(normalizeNewlines(text)), false);
        } else if (m_selectedLine >= 0 && m_selectedLine < static_cast<int>(m_lines.size())) {
            m_lines.insert(m_lines.begin() + m_selectedLine + 1, text);
            m_selectedLine += 1;
        } else {
            m_lines.push_back(text);
            m_selectedLine = static_cast<int>(m_lines.size()) - 1;
        }
        if (m_input) m_input->setString("");
        persistBuffer();
        m_page = m_selectedLine / kEditorPageSize;
        setStatus(fmt::format("Added line {}", m_selectedLine + 1));
        refreshViewer(false);
    }

    void onSetLine(CCObject*) {
        std::string text = preparedEditorText(m_input ? m_input->getString() : "");
        if (text.find('\n') != std::string::npos || text.find('\r') != std::string::npos) {
            insertPreparedLines(splitLines(normalizeNewlines(text)), true);
            setStatus(fmt::format("Updated line {}", m_selectedLine + 1));
        } else if (m_selectedLine >= 0 && m_selectedLine < static_cast<int>(m_lines.size())) {
            m_lines[m_selectedLine] = text;
            setStatus(fmt::format("Updated line {}", m_selectedLine + 1));
        } else {
            m_lines.push_back(text);
            m_selectedLine = static_cast<int>(m_lines.size()) - 1;
            setStatus(fmt::format("Added line {}", m_selectedLine + 1));
        }
        persistBuffer();
        m_page = m_selectedLine / kEditorPageSize;
        refreshViewer(false);
    }

    void onDeleteLine(CCObject*) {
        if (m_lines.empty()) {
            setStatus("Nothing to delete");
            return;
        }
        int index = m_selectedLine;
        if (index < 0 || index >= static_cast<int>(m_lines.size())) {
            index = static_cast<int>(m_lines.size()) - 1;
        }
        m_lines.erase(m_lines.begin() + index);
        if (m_lines.empty()) m_selectedLine = -1;
        else if (index >= static_cast<int>(m_lines.size())) m_selectedLine = static_cast<int>(m_lines.size()) - 1;
        else m_selectedLine = index;
        if (m_input) {
            if (m_selectedLine >= 0) m_input->setString(m_lines[m_selectedLine]);
            else m_input->setString("");
        }
        persistBuffer();
        if (m_selectedLine >= 0) m_page = m_selectedLine / kEditorPageSize;
        else m_page = 0;
        setStatus(fmt::format("Deleted line {}", index + 1));
        refreshViewer(false);
    }

    void onPaste(CCObject*) {
        std::string clip = utils::clipboard::read();
        if (clip.empty()) {
            showAlert("Code Editor", "The clipboard is empty.");
            return;
        }
        if (clip.size() > kMaxSourceBytes) {
            showAlert("Code Editor", "That clipboard text is too large to load.");
            return;
        }
        adoptCode(stripMarkdownCodeFences(normalizeNewlines(std::move(clip))));
        if (m_input) m_input->setString("");
        persistBuffer();
        setStatus(fmt::format("Pasted {} lines", countLines(currentCode())));
        refreshViewer(true);
    }

    void onCopy(CCObject*) {
        flushPendingInput();
        std::string code = currentCode();
        if (!utils::clipboard::write(code)) {
            showAlert("Code Editor", "Could not copy the code to the clipboard.");
            return;
        }
        setStatus("Copied to clipboard");
        showAlert("Code Editor", "Copied the GDC+ code to the clipboard.");
    }

    void onTemplate(CCObject*) {
        adoptCode(kStarterTemplate);
        if (m_input) m_input->setString("");
        persistBuffer();
        setStatus("Loaded starter template");
        refreshViewer(true);
    }

    void onClear(CCObject*) {
        m_lines.clear();
        m_fullCode.clear();
        m_previewOnly = false;
        m_selectedLine = -1;
        m_page = 0;
        if (m_input) m_input->setString("");
        persistBuffer();
        setStatus("Cleared all lines");
        refreshViewer(true);
    }

    void onSaveGdc(CCObject*) {
        flushPendingInput();
        std::string code = currentCode();
        if (isBlank(code)) {
            showAlert("Code Editor", "There is no code to save yet.");
            return;
        }
        persistEditorCode(code);

        file::FilePickOptions options;
        options.defaultPath = std::string("my_level.GDC");
        options.filters.push_back(file::FilePickOptions::Filter{
            "GDC+ code (*.GDC)", {"*.gdc", "*.GDC"}
        });
        Ref<GDCodeEditorPopup> self = this;
        m_saveTask.spawn(file::pick(file::PickMode::SaveFile, options), [self](file::PickResult result) {
            if (!self || self->m_closed) return;
            self->onGdcSavePicked(std::move(result));
        });
    }

    void onGdcSavePicked(file::PickResult result) {
        if (m_closed) return;
        if (result.isErr()) {
            showAlert("Code Editor", "Could not open the save picker:\n" + sanitizeAlertText(std::string(result.unwrapErr())));
            return;
        }
        auto picked = std::move(result).unwrap();
        if (!picked) return;  // cancelled

        // Keep the Geode/asp path object for ordinary files. Only rewrite the
        // extension on real filesystem paths; SAF / content URIs must stay intact.
        std::string path = ensureGdcExtension(picked->string());
        std::string code = currentCode();
        auto write = looksLikeUriPath(path) ? file::writeString(*picked, code) : file::writeString(path, code);
        if (write.isErr()) {
            showAlert("Code Editor", "Could not save the .GDC file:\n" + sanitizeAlertText(std::string(write.unwrapErr())));
            return;
        }

        persistEditorCode(code);
        auto name = fileNameOfPath(path);
        if (looksLikeUriPath(path) || name.empty()) name = "GDC file";
        setStatus(fmt::format("Saved {}", name));
        showTaggedAlert("Code Editor", fmt::format("Saved the GDC+ code to <cy>{}</c>.", sanitizeAlertText(name)));
    }

    void commitAndNotify() {
        flushPendingInput();
        std::string code = currentCode();
        persistEditorCode(code);
        if (m_onSave) {
            m_onSave(code);
            m_onSave = nullptr;
        }
    }

    void onSaveClose(CCObject*) {
        commitAndNotify();
        this->onClose(nullptr);
    }

    void onClose(CCObject* sender) override {
        m_closed = true;
        commitAndNotify();
        Popup::onClose(sender);
    }

public:
    static GDCodeEditorPopup* create(std::string code, std::function<void(std::string)> onSave) {
        auto ret = new GDCodeEditorPopup();
        ret->adoptCode(std::move(code));
        ret->m_onSave = std::move(onSave);
        if (ret->init(460.f, 285.f) && ret->setup()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// ---------------------------------------------------------------------------
// GD Code+ popup
// ---------------------------------------------------------------------------

class GDCodePlusPopup : public geode::Popup {
protected:
    // -1 means "New Level"
    int m_index = -1;
    bool m_replace = true;

    std::string m_code;
    std::string m_sourceLabel;
    std::string m_filePath;
    std::vector<Ref<GJGameLevel>> m_levels;
    Ref<GJGameLevel> m_placeLevel;
    bool m_closed = false;
    bool m_placing = false;
    bool m_placeNew = false;
    bool m_placeReplace = true;
    // Keeps the file picker task alive; cancelled automatically when the popup closes.
    async::TaskHolder<file::PickResult> m_pickTask;

    CCLabelBMFont* m_fileLabel = nullptr;
    CCLabelBMFont* m_levelLabel = nullptr;
    CCLabelBMFont* m_levelInfoLabel = nullptr;
    CCLabelBMFont* m_modeLabel = nullptr;
    ButtonSprite* m_modeSprite = nullptr;

    // Builds the popup contents (Geode v6 Popup has no setup() hook, so create() calls this after init).
    bool setup() {
        this->setTitle("GD Code+ v1.4.0");
        if (!m_buttonMenu || !m_mainLayer) return false;

        // m_buttonMenu covers the whole popup; anchor it bottom-left so positions
        // are simple popup coordinates (origin at the popup's bottom-left corner).
        m_buttonMenu->setAnchorPoint({0.f, 0.f});
        m_buttonMenu->setPosition({0.f, 0.f});
        m_buttonMenu->setContentSize(m_size);
        float cx = m_size.width / 2.f;

        // --- 1. Pick .GDC file / Code Editor --------------------------------
        auto pickSpr = ButtonSprite::create("Pick .GDC File", "goldFont.fnt", "GJ_button_01.png", .8f);
        if (!pickSpr) return false;
        pickSpr->setScale(.58f);
        auto pickBtn = CCMenuItemSpriteExtra::create(pickSpr, this, menu_selector(GDCodePlusPopup::onPickFile));
        if (!pickBtn) return false;
        pickBtn->setPosition({cx - 148.f, 196.f});
        m_buttonMenu->addChild(pickBtn);

        auto editorSpr = ButtonSprite::create("Code Editor", "goldFont.fnt", "GJ_button_05.png", .8f);
        if (!editorSpr) return false;
        editorSpr->setScale(.58f);
        auto editorBtn = CCMenuItemSpriteExtra::create(editorSpr, this, menu_selector(GDCodePlusPopup::onOpenEditor));
        if (!editorBtn) return false;
        editorBtn->setPosition({cx - 48.f, 196.f});
        m_buttonMenu->addChild(editorBtn);

        m_fileLabel = CCLabelBMFont::create("No file selected", "bigFont.fnt");
        if (m_fileLabel) {
            m_fileLabel->setAnchorPoint({0.f, .5f});
            m_fileLabel->setPosition({cx + 8.f, 196.f});
            m_fileLabel->limitLabelWidth(150.f, .42f, .1f);
            m_mainLayer->addChild(m_fileLabel);
        }

        m_code = loadEditorCode();
        if (m_code.size() > kMaxSourceBytes) m_code.clear();
        if (!isBlank(m_code)) {
            m_sourceLabel = editorStatusLabel(m_code);
            refreshFileLabel();
        }

        // --- 2. Choose a level ---------------------------------------------
        auto levelTitle = CCLabelBMFont::create("Level:", "goldFont.fnt");
        if (!levelTitle) return false;
        levelTitle->setScale(.5f);
        levelTitle->setPosition({cx - 150.f, 152.f});
        m_mainLayer->addChild(levelTitle);

        auto prevSpr = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
        if (!prevSpr) return false;
        prevSpr->setScale(.6f);
        auto prevBtn = CCMenuItemSpriteExtra::create(prevSpr, this, menu_selector(GDCodePlusPopup::onPrevLevel));
        if (!prevBtn) return false;
        prevBtn->setPosition({cx - 105.f, 152.f});
        m_buttonMenu->addChild(prevBtn);

        auto nextSpr = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
        if (!nextSpr) return false;
        nextSpr->setFlipX(true);
        nextSpr->setScale(.6f);
        auto nextBtn = CCMenuItemSpriteExtra::create(nextSpr, this, menu_selector(GDCodePlusPopup::onNextLevel));
        if (!nextBtn) return false;
        nextBtn->setPosition({cx + 105.f, 152.f});
        m_buttonMenu->addChild(nextBtn);

        m_levelLabel = CCLabelBMFont::create(" ", "bigFont.fnt");
        if (m_levelLabel) {
            m_levelLabel->setPosition({cx, 152.f});
            m_mainLayer->addChild(m_levelLabel);
        }

        m_levelInfoLabel = CCLabelBMFont::create(" ", "chatFont.fnt");
        if (m_levelInfoLabel) {
            m_levelInfoLabel->setScale(.6f);
            m_levelInfoLabel->setPosition({cx, 130.f});
            m_mainLayer->addChild(m_levelInfoLabel);
        }

        auto newSpr = ButtonSprite::create("New Level", "goldFont.fnt", "GJ_button_04.png", .8f);
        if (!newSpr) return false;
        newSpr->setScale(.6f);
        auto newBtn = CCMenuItemSpriteExtra::create(newSpr, this, menu_selector(GDCodePlusPopup::onNewLevel));
        if (!newBtn) return false;
        newBtn->setPosition({cx + 150.f, 118.f});
        m_buttonMenu->addChild(newBtn);

        // --- 3. Mode ---------------------------------------------------------
        auto modeTitle = CCLabelBMFont::create("Mode:", "goldFont.fnt");
        if (!modeTitle) return false;
        modeTitle->setScale(.5f);
        modeTitle->setPosition({cx - 150.f, 92.f});
        m_mainLayer->addChild(modeTitle);

        m_modeSprite = ButtonSprite::create("Replace Level", "goldFont.fnt", "GJ_button_02.png", .8f);
        if (!m_modeSprite) return false;
        m_modeSprite->setScale(.65f);
        auto modeBtn = CCMenuItemSpriteExtra::create(m_modeSprite, this, menu_selector(GDCodePlusPopup::onToggleMode));
        if (!modeBtn) return false;
        modeBtn->setPosition({cx - 60.f, 92.f});
        m_buttonMenu->addChild(modeBtn);

        m_modeLabel = CCLabelBMFont::create(" ", "chatFont.fnt");
        if (m_modeLabel) {
            m_modeLabel->setAnchorPoint({0.f, .5f});
            m_modeLabel->setScale(.55f);
            m_modeLabel->setPosition({cx + 5.f, 92.f});
            m_mainLayer->addChild(m_modeLabel);
        }

        // --- 4. Place in Level ----------------------------------------------
        auto convertSpr = ButtonSprite::create("Place in Level", "goldFont.fnt", "GJ_button_01.png", .9f);
        if (!convertSpr) return false;
        convertSpr->setScale(.8f);
        auto convertBtn = CCMenuItemSpriteExtra::create(convertSpr, this, menu_selector(GDCodePlusPopup::onConvert));
        if (!convertBtn) return false;
        convertBtn->setPosition({cx - 28.f, 40.f});
        m_buttonMenu->addChild(convertBtn);

        auto logSpr = ButtonSprite::create("Log", "goldFont.fnt", "GJ_button_04.png", .7f);
        if (!logSpr) return false;
        logSpr->setScale(.55f);
        auto logBtn = CCMenuItemSpriteExtra::create(logSpr, this, menu_selector(GDCodePlusPopup::onShowLog));
        if (!logBtn) return false;
        logBtn->setPosition({cx + 148.f, 40.f});
        m_buttonMenu->addChild(logBtn);

        reloadLevels();
        if (!m_levels.empty()) {
            m_index = 0;
        }

        refreshLevels();
        refreshMode();
        return true;
    }

    void reloadLevels() {
        m_levels.clear();
        for (auto* level : localLevels()) {
            if (level) m_levels.push_back(level);
        }
    }

    void refreshFileLabel() {
        if (!m_fileLabel) return;
        std::string shown = m_sourceLabel.empty() ? "No file selected" : truncateForUi(m_sourceLabel, kMaxLabelChars);
        m_fileLabel->setString(shown.c_str());
        m_fileLabel->limitLabelWidth(150.f, .42f, .1f);
    }

    void applyEditorCode(std::string code) {
        m_code = std::move(code);
        persistEditorCode(m_code);
        if (isBlank(m_code)) {
            m_sourceLabel.clear();
            m_filePath.clear();
        } else {
            m_sourceLabel = editorStatusLabel(m_code);
        }
        refreshFileLabel();
    }

    void refreshLevels() {
        reloadLevels();
        if (m_index >= static_cast<int>(m_levels.size())) m_index = static_cast<int>(m_levels.size()) - 1;
        if (!m_levelLabel || !m_levelInfoLabel) return;
        if (m_index < 0) {
            m_levelLabel->setString("+ New Level");
            m_levelInfoLabel->setString(m_levels.empty() ? "You have no created levels yet" : "Creates a fresh level for this code");
        } else if (m_index < static_cast<int>(m_levels.size()) && m_levels[m_index]) {
            auto* level = m_levels[m_index].data();
            m_levelLabel->setString(levelNameOf(level).c_str());
            std::string info = fmt::format("Level {} of {}  -  {} objects", m_index + 1, m_levels.size(),
                                           static_cast<int>(level->m_objectCount));
            m_levelInfoLabel->setString(info.c_str());
        } else {
            m_index = -1;
            m_levelLabel->setString("+ New Level");
            m_levelInfoLabel->setString("Creates a fresh level for this code");
        }
        m_levelLabel->limitLabelWidth(170.f, .6f, .1f);
    }

    void refreshMode() {
        if (m_modeSprite) m_modeSprite->setString(m_replace ? "Replace Level" : "Append to Level");
        if (m_modeLabel) {
            m_modeLabel->setString(m_replace ? "Existing objects are cleared,\nthen the GDC+ objects are placed"
                                             : "GDC+ blocks & triggers are\nadded after existing objects");
        }
    }

    void step(int dir) {
        reloadLevels();
        int n = static_cast<int>(m_levels.size());
        // cycle through: New Level (-1), 0, 1, ..., n-1
        int pos = m_index + 1;          // 0 = new level
        pos = (pos + dir + n + 1) % (n + 1);
        m_index = pos - 1;
        refreshLevels();
    }

    void onPrevLevel(CCObject*) { step(-1); }
    void onNextLevel(CCObject*) { step(1); }
    void onNewLevel(CCObject*) { m_index = -1; refreshLevels(); }

    void onToggleMode(CCObject*) {
        m_replace = !m_replace;
        refreshMode();
    }

    void onOpenEditor(CCObject*) {
        Ref<GDCodePlusPopup> self = this;
        if (auto editor = GDCodeEditorPopup::create(m_code, [self](std::string code) {
                if (!self || self->m_closed) return;
                self->applyEditorCode(std::move(code));
            })) {
            editor->show();
        }
    }

    void onPickFile(CCObject*) {
        logPhase("pick-start");
        file::FilePickOptions options;
        options.filters.push_back(file::FilePickOptions::Filter{
            "GDC+ code (*.GDC)", {"*.gdc", "*.GDC", "*.Gdc"}
        });
        Ref<GDCodePlusPopup> self = this;
        m_pickTask.spawn(file::pick(file::PickMode::OpenFile, options), [self](file::PickResult result) {
            if (!self || self->m_closed) return;
            try {
                self->onFilePicked(std::move(result));
            } catch (std::exception const& e) {
                showAlert("GD Code+", std::string("Could not load the picked file:\n") + sanitizeAlertText(e.what()));
            } catch (...) {
                showAlert("GD Code+", "Could not load the picked file.");
            }
        });
    }

    void onFilePicked(file::PickResult result) {
        if (m_closed) return;
        if (result.isErr()) {
            showAlert("GD Code+", "Could not open the file picker:\n" + sanitizeAlertText(std::string(result.unwrapErr())));
            return;
        }
        auto picked = std::move(result).unwrap();
        if (!picked) return;  // cancelled

        logPhase("pick-done");
        // Keep the Android SAF / temp path as a plain string. Placement never
        // needs std::filesystem::path, and constructing one from a content URI
        // is unnecessary work on the UI thread.
        auto path = picked->string();
        auto read = file::readString(*picked);
        if (read.isErr()) {
            showAlert("GD Code+", "Could not read the file:\n" + sanitizeAlertText(std::string(read.unwrapErr())));
            return;
        }
        logPhase("pick-read-done");

        std::string source = read.unwrap();
        if (source.size() > kMaxSourceBytes) {
            showAlert("GD Code+", "That .GDC file is too large to convert.");
            return;
        }

        m_filePath = path;
        m_code = stripUtf8Bom(normalizeNewlines(std::move(source)));
        // Keep the picked file in memory for Place in Level. Do not write a
        // 232 KB chess.GDC (or any picked file) into saved.json on the main thread.
        auto name = truncateForUi(fileNameOfPath(path), 40);
        if (name.empty() || looksLikeUriPath(path)) name = "GDC file";
        int n = countLines(m_code);
        m_sourceLabel = fmt::format("{} ({} line{})", name, n, n == 1 ? "" : "s");
        refreshFileLabel();
    }

    struct PlaceJob {
        std::string code;
        std::string sourceName;
    };

    struct PlaceOutcome {
        bool ok = false;
        bool compileError = false;
        std::string errorTitle;
        std::string errorText;
        std::string objectsString;
        std::string colorString;
        std::string levelName;
        std::string sourceName;
        bool platformer = false;
        bool hasSpeed = false;
        int speed = 0;
        bool hasSong = false;
        int songId = 0;
        int objectCount = 0;
        int triggerCount = 0;
        int groupCount = 0;
    };

    void onShowLog(CCObject*) {
        try {
            showLogAlert();
        } catch (...) {
            showAlert("GD Code+", "Could not read last-run.log.");
        }
    }

    void onConvert(CCObject*) {
        if (m_placing) return;
        m_placing = true;
        lastRunReset();
        try {
            startPlace();
        } catch (std::exception const& e) {
            m_placing = false;
            m_placeLevel = nullptr;
            lastRunLog("done");
            showAlert("GD Code+", std::string("Place in Level failed:\n") + sanitizeAlertText(e.what()));
        } catch (...) {
            m_placing = false;
            m_placeLevel = nullptr;
            lastRunLog("done");
            showAlert("GD Code+", "Place in Level failed with an unexpected error. The level was not changed.");
        }
    }

    struct PlaceThreadState {
        PlaceJob job;
        PlaceOutcome outcome;
        GDCodePlusPopup* popup = nullptr;
    };

    static void* placeThreadMain(void* raw) {
        auto* state = static_cast<PlaceThreadState*>(raw);
        try {
            state->outcome = runPlaceJob(state->job);
        } catch (...) {
            state->outcome.ok = false;
            state->outcome.errorTitle = "GD Code+";
            state->outcome.errorText = "Place in Level failed with an unexpected error. The level was not changed.";
        }
        queueInMainThread([state]() {
            auto* popup = state->popup;
            PlaceOutcome outcome = std::move(state->outcome);
            delete state;
            if (!popup) return;
            try {
                popup->finishPlace(std::move(outcome));
            } catch (...) {
                popup->m_placing = false;
                popup->m_placeLevel = nullptr;
                if (!popup->m_closed) {
                    showAlert("GD Code+", "Place in Level failed with an unexpected error. The level was not changed.");
                }
            }
            popup->release();
        });
        return nullptr;
    }

    // Compile runs on a dedicated 2 MB pthread that never touches Cocos2d / GD objects.
    // The worker only sees the .GDC source. Level lookup and editor placement stay on
    // the main thread, and this path never reads m_levelString.
    void startPlace() {
        lastRunLog(std::string("source ") + (m_sourceLabel.empty() ? "GDC+ code" : truncateForUi(m_sourceLabel, 40)));
        lastRunLog(fmt::format("code-bytes {}", m_code.size()));
        if (isBlank(m_code)) {
            m_placing = false;
            lastRunLog("done");
            showTaggedAlert("GD Code+", "Pick a <cy>.GDC</c> file or write code in the <cg>Code Editor</c> first.");
            return;
        }
        if (m_code.size() > kMaxSourceBytes) {
            m_placing = false;
            lastRunLog("done");
            showAlert("GD Code+", "That GDC+ source is too large to place.");
            return;
        }

        m_placeNew = m_index < 0;
        m_placeReplace = m_replace || m_placeNew;
        m_placeLevel = nullptr;
        if (!m_placeNew) {
            reloadLevels();
            if (m_index >= 0 && m_index < static_cast<int>(m_levels.size())) m_placeLevel = m_levels[m_index];
            if (!m_placeLevel) {
                m_placing = false;
                lastRunLog("done");
                showAlert("GD Code+", "That level could not be found. Please choose another level.");
                refreshLevels();
                return;
            }
        }
        lastRunLog(m_placeNew ? "target-level New Level" : std::string("target-level ") + levelNameOf(m_placeLevel.data()));

        PlaceJob job;
        job.code = m_code;
        job.sourceName = m_sourceLabel.empty() ? "GDC+ code" : truncateForUi(m_sourceLabel, 40);

        auto* state = new PlaceThreadState();
        state->job = std::move(job);
        state->popup = this;
        this->retain();

        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, kConvertStackBytes);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_t thread{};
        int started = pthread_create(&thread, &attr, &GDCodePlusPopup::placeThreadMain, state);
        pthread_attr_destroy(&attr);
        if (started != 0) {
            this->release();
            delete state;
            m_placing = false;
            m_placeLevel = nullptr;
            lastRunLog("done");
            showAlert("GD Code+", "Place in Level could not start a worker thread.");
            return;
        }
        lastRunLog("thread-start");
    }

    void finishPlace(PlaceOutcome outcome) {
        m_placing = false;
        Ref<GJGameLevel> selected = m_placeLevel;
        bool created = m_placeNew;
        bool replace = m_placeReplace;
        m_placeLevel = nullptr;
        lastRunLog("main-thread");

        if (m_closed) {
            lastRunLog("done");
            return;
        }

        if (!outcome.ok) {
            lastRunLog("done");
            if (outcome.compileError) {
                showTaggedAlert(outcome.errorTitle.empty() ? "GDC+ Error" : outcome.errorTitle.c_str(), outcome.errorText);
            } else {
                showAlert(outcome.errorTitle.empty() ? "GD Code+" : outcome.errorTitle.c_str(), outcome.errorText);
            }
            return;
        }

        GJGameLevel* level = nullptr;
        if (created) {
            auto* manager = GameLevelManager::sharedState();
            if (!manager) {
                lastRunLog("done");
                showAlert("GD Code+", "Geometry Dash could not create a new level right now.");
                return;
            }
            level = manager->createNewLevel();
            if (level && !outcome.levelName.empty()) {
                level->m_levelName = truncateForUi(outcome.levelName, kMaxLabelChars);
            }
        } else {
            level = selected.data();
        }
        if (!level) {
            lastRunLog("done");
            showAlert("GD Code+", "That level could not be found. Please choose another level.");
            refreshLevels();
            return;
        }

        clearPending();
        g_pending.active = true;
        g_pending.level = level;
        level->retain();
        g_pending.objectsString = std::move(outcome.objectsString);
        g_pending.colorString = std::move(outcome.colorString);
        g_pending.sourceName = outcome.sourceName.empty() ? "GDC+ code" : outcome.sourceName;
        g_pending.replace = replace;
        g_pending.platformer = outcome.platformer;
        g_pending.hasSpeed = outcome.hasSpeed;
        g_pending.speed = outcome.speed;
        g_pending.hasSong = outcome.hasSong;
        g_pending.songId = outcome.songId;
        g_pending.objectCount = outcome.objectCount;
        g_pending.triggerCount = outcome.triggerCount;
        g_pending.groupCount = outcome.groupCount;

        // Close the popup before the scene change so GDCodePlusPopup is gone
        // and m_closed is true. Placement itself is deferred until the editor
        // is the running scene (see GDCodePlusEditorLayer::init).
        this->onClose(nullptr);
        lastRunLog("popup-close");

        auto* director = CCDirector::sharedDirector();
        if (!director) {
            clearPending();
            lastRunLog("done");
            showAlert("GD Code+", "Geometry Dash could not open the editor right now.");
            return;
        }
        // Geode 6.2.0 Android32/64: LevelEditorLayer::scene(GJGameLevel*, bool) is
        // [[link(android)]]. Skip CCTransitionFade so LevelEditorLayer becomes
        // the running scene immediately; placement is scheduled on the next frame.
        auto* editorScene = LevelEditorLayer::scene(level, false);
        lastRunLog("scene-create");
        if (!editorScene) {
            clearPending();
            lastRunLog("done");
            showAlert("GD Code+", "Geometry Dash could not open the editor right now.");
            return;
        }
        director->replaceScene(editorScene);
    }

    static PlaceOutcome runPlaceJob(PlaceJob const& job) {
        PlaceOutcome outcome;
        outcome.sourceName = job.sourceName;
        try {
            lastRunLog("compile-start");
            auto compiled = gdc::compile(job.code);
            if (!compiled.ok) {
                lastRunLog(fmt::format("compile-done err objects=0 triggers=0 groups=0"));
                outcome.compileError = true;
                outcome.errorTitle = "GDC+ Error";
                outcome.errorText = fmt::format(
                    "<cr>{}</c>\n\nLine <cy>{}</c>, column <cy>{}</c>",
                    sanitizeAlertText(compiled.errorMessage), compiled.errorLine, compiled.errorCol);
                return outcome;
            }

            auto header = parseHeaderSettings(compiled.headerString);
            outcome.ok = true;
            outcome.objectsString = std::move(compiled.objectsString);
            outcome.colorString = std::move(header.colors);
            outcome.levelName = compiled.levelName;
            outcome.platformer = header.platformer;
            outcome.hasSpeed = header.hasSpeed;
            outcome.speed = header.speed;
            outcome.hasSong = header.hasSong;
            outcome.songId = header.songId;
            outcome.objectCount = compiled.objectCount;
            outcome.triggerCount = compiled.triggerCount;
            outcome.groupCount = compiled.groupCount;
            lastRunLog(fmt::format("compile-done ok objects={} triggers={} groups={}",
                                   compiled.objectCount, compiled.triggerCount, compiled.groupCount));
            return outcome;
        } catch (std::exception const& e) {
            lastRunLog("compile-done err objects=0 triggers=0 groups=0");
            outcome.errorTitle = "GD Code+";
            outcome.errorText = std::string("Place in Level failed:\n") + sanitizeAlertText(e.what());
            return outcome;
        } catch (...) {
            lastRunLog("compile-done err objects=0 triggers=0 groups=0");
            outcome.errorTitle = "GD Code+";
            outcome.errorText = "Place in Level failed with an unexpected error. The level was not changed.";
            return outcome;
        }
    }

    void onClose(CCObject* sender) override {
        m_closed = true;
        Popup::onClose(sender);
    }

public:
    static GDCodePlusPopup* create() {
        auto ret = new GDCodePlusPopup();
        if (ret->init(420.f, 260.f) && ret->setup()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// ---------------------------------------------------------------------------
// Editor placement
// Geode 6.2.0 / GD 2.2091, [[link(android)]] on Android32 and Android64:
//   LevelEditorLayer::init(GJGameLevel*, bool)
//   LevelEditorLayer::removeAllObjects()
//   LevelEditorLayer::createObjectsFromString(std::string const&, bool, bool)
//   LevelEditorLayer::updateOptions()
//   LevelSettingsObject::m_platformerMode, m_startSpeed, m_effectManager
//   GJEffectManager::getColorAction(int)
//   ColorAction::m_fromColor, m_color, m_fromOpacity, m_blending
// ---------------------------------------------------------------------------

namespace {

bool chunkHasObject(std::string const& chunk) {
    for (char c : chunk) {
        if (c != ';' && c != ' ' && c != '\t' && c != '\r' && c != '\n') return true;
    }
    return false;
}

int countObjectEntries(std::string const& objects) {
    int n = 0;
    for (char c : objects) if (c == ';') n++;
    if (!objects.empty() && objects.back() != ';') n++;
    return n;
}

int countPlaceBatches(std::string const& objects) {
    int entries = countObjectEntries(objects);
    if (entries <= 0) return 0;
    return (entries + kPlaceBatchObjects - 1) / kPlaceBatchObjects;
}

bool placeObjectBatches(LevelEditorLayer* editor, std::string const& objects) {
    if (!editor || objects.empty()) return true;
    auto placeChunk = [&](size_t from, size_t to) -> bool {
        if (to <= from) return true;
        std::string chunk = objects.substr(from, to - from);
        if (!chunkHasObject(chunk)) return true;
        if (chunk.back() != ';') chunk.push_back(';');
        return editor->createObjectsFromString(chunk, true, true) != nullptr;
    };

    int totalBatches = countPlaceBatches(objects);
    int batchIndex = 0;
    size_t batchStart = 0;
    int count = 0;
    for (size_t i = 0; i < objects.size(); i++) {
        if (objects[i] != ';') continue;
        count++;
        bool last = i + 1 >= objects.size();
        if (count >= kPlaceBatchObjects || last) {
            batchIndex++;
            // 100k objects is 400 batches. Skip fsync on per-batch lines so
            // Place in Level does not stall the editor on storage flushes.
            lastRunLog(fmt::format("batch {}/{}", batchIndex, totalBatches > 0 ? totalBatches : batchIndex), false);
            if (!placeChunk(batchStart, i + 1)) return false;
            batchStart = i + 1;
            count = 0;
        }
    }
    if (batchStart < objects.size()) {
        batchIndex++;
        lastRunLog(fmt::format("batch {}/{}", batchIndex, totalBatches > 0 ? totalBatches : batchIndex), false);
        if (!placeChunk(batchStart, objects.size())) return false;
    }
    return true;
}

// Apply GDC+ colour channels onto ColorAction objects the editor already owns.
// GJEffectManager::setupFromString after LevelEditorLayer::init can replace
// those ColorAction pointers. getColorAction keeps the live objects.
void applyColorChannels(GJEffectManager* effectManager, std::string const& colors) {
    if (!effectManager || colors.empty()) return;
    size_t start = 0;
    while (start < colors.size()) {
        auto end = colors.find('|', start);
        std::string entry = end == std::string::npos ? colors.substr(start) : colors.substr(start, end - start);
        start = end == std::string::npos ? colors.size() : end + 1;
        if (entry.empty()) continue;

        int channelId = -1;
        int r = 255, g = 255, b = 255;
        float fromOpacity = 1.f;
        bool blending = true;
        size_t i = 0;
        while (i < entry.size()) {
            auto sep = entry.find('_', i);
            if (sep == std::string::npos) break;
            int key = parseIntPrefix(entry.substr(i, sep - i), -1);
            auto next = entry.find('_', sep + 1);
            std::string value = next == std::string::npos ? entry.substr(sep + 1) : entry.substr(sep + 1, next - sep - 1);
            if (key == 1) r = parseIntPrefix(value, 255);
            else if (key == 2) g = parseIntPrefix(value, 255);
            else if (key == 3) b = parseIntPrefix(value, 255);
            else if (key == 6) channelId = parseIntPrefix(value, -1);
            else if (key == 7) fromOpacity = static_cast<float>(parseIntPrefix(value, 1));
            else if (key == 8) blending = parseIntPrefix(value, 1) != 0;
            if (next == std::string::npos) break;
            i = next + 1;
        }
        if (channelId < 0) continue;
        if (r < 0) r = 0; if (r > 255) r = 255;
        if (g < 0) g = 0; if (g > 255) g = 255;
        if (b < 0) b = 0; if (b > 255) b = 255;
        if (fromOpacity > 1.f) fromOpacity = fromOpacity / 255.f;
        if (fromOpacity < 0.f) fromOpacity = 0.f;
        if (fromOpacity > 1.f) fromOpacity = 1.f;

        ColorAction* action = effectManager->getColorAction(channelId);
        if (!action) continue;
        action->m_fromColor = ccColor3B{
            static_cast<GLubyte>(r), static_cast<GLubyte>(g), static_cast<GLubyte>(b)};
        action->m_color = action->m_fromColor;
        action->m_toColor = action->m_fromColor;
        action->m_fromOpacity = fromOpacity;
        action->m_toOpacity = fromOpacity;
        action->m_currentOpacity = fromOpacity;
        action->m_blending = blending;
        if (action->m_colorSprite) {
            action->m_colorSprite->m_color = action->m_color;
            action->m_colorSprite->m_opacity = fromOpacity * 255.f;
        }
    }
}

void applyPendingPlacement(LevelEditorLayer* editor, GJGameLevel* level) {
    if (!g_pending.active || !editor) return;

    // Consume before doing any work so a re-entrant init cannot place twice.
    PendingPlacement job = std::move(g_pending);
    g_pending = {};
    struct LevelRelease {
        GJGameLevel* level = nullptr;
        ~LevelRelease() {
            if (level) level->release();
        }
    } hold;
    hold.level = job.level;
    job.level = nullptr;
    if (hold.level != nullptr && hold.level != level) {
        geode::log::info("[GD Code+] pending placement did not match the opened level");
        lastRunLog("done");
        return;
    }

    try {
        if (!editor->m_objects) {
            g_placeSummary = "Geometry Dash could not place the objects in the editor.";
            lastRunLog("done");
            geode::log::info("[GD Code+] place-done missing object list");
            return;
        }
        lastRunLog("remove-all");
        if (job.replace && editor->m_objects->count() > 0) {
            editor->removeAllObjects();
        }
        lastRunLog("apply-settings");
        if (editor->m_levelSettings) {
            if (job.replace) editor->m_levelSettings->m_platformerMode = job.platformer;
            else if (job.platformer) editor->m_levelSettings->m_platformerMode = true;
            if (job.replace && job.hasSpeed && job.speed >= 0 && job.speed <= 4) {
                editor->m_levelSettings->m_startSpeed = static_cast<Speed>(job.speed);
            }
            lastRunLog("apply-colors");
            if (job.replace && !job.colorString.empty() && editor->m_levelSettings->m_effectManager) {
                applyColorChannels(editor->m_levelSettings->m_effectManager, job.colorString);
            }
        } else {
            lastRunLog("apply-colors");
        }
        if (job.replace && job.hasSong && level) level->m_songID = job.songId;

        bool placed = placeObjectBatches(editor, job.objectsString);
        lastRunLog("update-options");
        editor->updateOptions();
        if (placed) {
            g_placeSummary = fmt::format(
                "Placed {} blocks and {} triggers ({} groups). Tap Save in the pause menu to keep them.",
                job.objectCount, job.triggerCount, job.groupCount);
        } else {
            g_placeSummary = "Geometry Dash could not place every object. Tap Save only if the editor looks right.";
        }
        lastRunLog("done");
        geode::log::info("[GD Code+] place-done source={} blocks={} triggers={} groups={}",
                         job.sourceName, job.objectCount, job.triggerCount, job.groupCount);
    } catch (...) {
        g_placeSummary = "GD Code+ could not place the objects in the editor.";
        lastRunLog("done");
        geode::log::info("[GD Code+] place-done threw");
    }
}

}  // namespace

class $modify(GDCodePlusEditorLayer, LevelEditorLayer) {
    bool init(GJGameLevel* level, bool noUI) {
        if (!LevelEditorLayer::init(level, noUI)) return false;
        if (!g_pending.active) return true;
        // LevelEditorLayer does not override onEnterTransitionDidFinish in GD
        // 2.2091. Schedule placement on the next frame so this layer is the
        // running scene, onEnter has run, and the summary alert attaches here.
        this->scheduleOnce(schedule_selector(GDCodePlusEditorLayer::onApplyPending), 0.05f);
        return true;
    }

    void onApplyPending(float) {
        lastRunLog("editor-ready");
        applyPendingPlacement(this, this->m_level);
        if (!g_placeSummary.empty()) {
            std::string text = std::move(g_placeSummary);
            g_placeSummary.clear();
            showAlert("GD Code+", text);
        }
    }
};

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------

namespace {

CCMenuItemSpriteExtra* makeGDCodeButton(CCObject* target, SEL_MenuHandler selector) {
    // Geode 6.2.0 CircleButtonSprite::create takes a CCNode* for the top icon.
    CCNode* spr = nullptr;
    if (auto plusLabel = CCLabelBMFont::create("+", "bigFont.fnt")) {
        if (auto circle = CircleButtonSprite::create(plusLabel, CircleBaseColor::Green, CircleBaseSize::Medium)) {
            circle->setTopRelativeScale(1.15f);
            spr = circle;
        }
    }
    if (!spr) {
        spr = CCSprite::createWithSpriteFrameName("GJ_plusBtn_001.png");
    }
    if (!spr) return nullptr;
    auto btn = CCMenuItemSpriteExtra::create(spr, target, selector);
    if (!btn) return nullptr;
    btn->setID("gd-code-plus-button"_spr);
    return btn;
}

}  // namespace

// My Levels browser (local created levels)
class $modify(GDCodePlusBrowserLayer, LevelBrowserLayer) {
    bool init(GJSearchObject* object) {
        if (!LevelBrowserLayer::init(object)) return false;

        bool myLevels = object && object->m_searchType == SearchType::MyLevels;
        if (myLevels && !this->getChildByID("gd-code-plus-menu"_spr)) {
            if (auto btn = makeGDCodeButton(this, menu_selector(GDCodePlusBrowserLayer::onGDCodePlus))) {
                auto menu = CCMenu::create();
                if (!menu) return true;
                menu->setID("gd-code-plus-menu"_spr);
                menu->addChild(btn);
                // Top-right corner. Medium circle buttons are ~40pt, so this inset
                // keeps the + clear of My Levels page / new-level controls.
                auto* director = CCDirector::sharedDirector();
                if (!director) return true;
                auto winSize = director->getWinSize();
                menu->setPosition({winSize.width - 28.f, winSize.height - 28.f});
                this->addChild(menu, 10);
            }
        }
        return true;
    }

    void onGDCodePlus(CCObject*) {
        try {
            if (auto popup = GDCodePlusPopup::create()) popup->show();
        } catch (...) {
            showAlert("GD Code+", "The GD Code+ window could not be opened.");
        }
    }
};
