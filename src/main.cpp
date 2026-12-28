// GD Code+ - a Geode mod for Geometry Dash 2.2091 (Geode 6.2.0) by Shene Khalil.
//
// Adds a circular "+" button to the My Levels browser.
// The button opens a popup where you can pick a .GDC file or write GDC+ code in
// the built-in Code Editor, choose one of your local levels (or a new one),
// choose Replace / Append, and press "Convert & Export".
// The embedded GDC+ compiler (gdc_compiler.cpp) turns the code into Geometry Dash
// blocks and triggers, which are written into the chosen level.

#include <Geode/Geode.hpp>
#include <Geode/modify/LevelBrowserLayer.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/general.hpp>  // clipboard::read / clipboard::write (Geode 6.2.0)
#include <Geode/loader/Loader.hpp>  // queueInMainThread (Geode 6.2.0)

#include "gdc_compiler.hpp"
#include "level_pack.hpp"

#include <algorithm>
#include <cctype>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <pthread.h>
#include <string>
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
constexpr size_t kMaxInputChars = 240;
constexpr size_t kMaxLabelChars = 80;
constexpr size_t kConvertStackBytes = 2u * 1024u * 1024u;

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

// Counts the object entries ("...;") after the level header.
// Walks the string in place so a 200 KB chess level never allocates one
// substring per object on Android32.
int countObjects(std::string const& levelString) {
    auto headerEnd = levelString.find(';');
    if (headerEnd == std::string::npos) return 0;
    int count = 0;
    size_t start = headerEnd + 1;
    while (start < levelString.size()) {
        auto end = levelString.find(';', start);
        size_t stop = end == std::string::npos ? levelString.size() : end;
        bool nonempty = false;
        for (size_t i = start; i < stop; i++) {
            char c = levelString[i];
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                nonempty = true;
                break;
            }
        }
        if (nonempty) count++;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return count;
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

bool looksLikeLevelString(std::string const& value) {
    return gdc::looksLikeLevelString(value);
}

// GD 2.2091 / Geode 6.2.0 Android32 + Android64:
// Packing and unpacking always use the standalone C++ gzip + URL-safe Base64
// path so Convert never calls GD's closed-source ZipUtils compressor.
std::string unpackLevelString(std::string const& stored) {
    try {
        if (stored.empty()) return {};
        if (looksLikeLevelString(stored) && stored.find("H4sI") != 0) return stored;

        // Pure C++ zlib + Base64 first. Zero ZipUtils calls for packed H4sI strings
        // and for already-unpacked GD level data.
        if (auto unpacked = gdc::unpackPackedLevelString(stored); !unpacked.empty()) return unpacked;

        // Do not call ZipUtils::decompressString here. Convert must stay on the
        // standalone C++ unpacker so Android never enters GD's closed compressor.
        return {};
    } catch (...) {
        return {};
    }
}

std::string packLevelString(std::string const& raw) {
    try {
        return gdc::packLevelString(raw);
    } catch (...) {
        return {};
    }
}

void persistLocalLevels() {
    try {
        if (auto manager = LocalLevelManager::get()) {
            // Geode 6.2.0 / GD 2.2091: GManager, LocalLevelManager, GameLevelManager
            // and GJGameLevel are [[link(android)]] on both Android32 and Android64.
            // LocalLevelManager inherits GManager::save(bool); there is no 0-arg
            // LocalLevelManager::save. save(false) is the synchronous path PR #9 used
            // successfully on this Android device. AppDelegate::trySaveGame is a
            // full-game save and is not required to persist CCLocalLevels.dat.
            bool saved = manager->save(false);
            geode::log::info("[GD Code+] save-done ok={}", saved);
        } else {
            geode::log::info("[GD Code+] save-done missing LocalLevelManager");
        }
    } catch (...) {
        geode::log::info("[GD Code+] save-done threw");
    }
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
        m_fullCode = stripUtf8Bom(normalizeNewlines(std::move(code)));
        m_previewOnly = false;
        m_lines = splitLines(m_fullCode);
        m_selectedLine = -1;
        m_page = 0;
    }

    // Android TextInput can still hold typed/pasted text that was never added
    // with + Line / Set. Keep that text instead of dropping it on Done/close.
    void flushPendingInput() {
        if (!m_input) return;
        std::string text = m_input->getString();
        if (text.empty()) return;
        text = stripUtf8Bom(normalizeNewlines(std::move(text)));
        if (text.find('\n') != std::string::npos) {
            auto extra = splitLines(text);
            if (m_selectedLine >= 0 && m_selectedLine < static_cast<int>(m_lines.size())) {
                m_lines.erase(m_lines.begin() + m_selectedLine);
                m_lines.insert(m_lines.begin() + m_selectedLine, extra.begin(), extra.end());
                m_selectedLine += static_cast<int>(extra.size()) - 1;
            } else {
                m_lines.insert(m_lines.end(), extra.begin(), extra.end());
                m_selectedLine = static_cast<int>(m_lines.size()) - 1;
            }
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
        std::string text = m_input ? m_input->getString() : "";
        if (m_selectedLine >= 0 && m_selectedLine < static_cast<int>(m_lines.size())) {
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
        std::string text = m_input ? m_input->getString() : "";
        if (m_selectedLine >= 0 && m_selectedLine < static_cast<int>(m_lines.size())) {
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
        adoptCode(std::move(clip));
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
    Ref<GJGameLevel> m_convertLevel;
    bool m_closed = false;
    bool m_converting = false;
    bool m_convertCreated = false;
    // Keeps the file picker task alive; cancelled automatically when the popup closes.
    async::TaskHolder<file::PickResult> m_pickTask;

    CCLabelBMFont* m_fileLabel = nullptr;
    CCLabelBMFont* m_levelLabel = nullptr;
    CCLabelBMFont* m_levelInfoLabel = nullptr;
    CCLabelBMFont* m_modeLabel = nullptr;
    ButtonSprite* m_modeSprite = nullptr;

    // Builds the popup contents (Geode v6 Popup has no setup() hook, so create() calls this after init).
    bool setup() {
        this->setTitle("GD Code+ v1.1.0");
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

        // --- 4. Convert & Export --------------------------------------------
        auto convertSpr = ButtonSprite::create("Convert & Export", "goldFont.fnt", "GJ_button_01.png", .9f);
        if (!convertSpr) return false;
        convertSpr->setScale(.8f);
        auto convertBtn = CCMenuItemSpriteExtra::create(convertSpr, this, menu_selector(GDCodePlusPopup::onConvert));
        if (!convertBtn) return false;
        convertBtn->setPosition({cx, 40.f});
        m_buttonMenu->addChild(convertBtn);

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
            m_modeLabel->setString(m_replace ? "Level objects are replaced\nby the GDC+ level"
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
        // Keep the Android SAF / temp path as a plain string. Convert never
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
        // Keep the picked file in memory for Convert & Export. Do not write a
        // 232 KB chess.GDC (or any picked file) into saved.json on the main thread.
        auto name = truncateForUi(fileNameOfPath(path), 40);
        if (name.empty() || looksLikeUriPath(path)) name = "GDC file";
        int n = countLines(m_code);
        m_sourceLabel = fmt::format("{} ({} line{})", name, n, n == 1 ? "" : "s");
        refreshFileLabel();
    }

    struct ConvertJob {
        std::string code;
        std::string existing;
        std::string sourceName;
        bool replace = true;
        bool created = false;
    };

    struct ConvertOutcome {
        bool ok = false;
        bool compileError = false;
        std::string errorTitle;
        std::string errorText;
        std::string packed;
        std::string unpacked;
        std::string levelName;
        int objectCount = 0;
        int triggerCount = 0;
        int groupCount = 0;
        int totalObjects = 0;
        bool replace = true;
        bool created = false;
        std::string sourceName;
    };

    void onConvert(CCObject*) {
        if (m_converting) return;
        m_converting = true;
        try {
            startConvert();
        } catch (std::exception const& e) {
            m_converting = false;
            m_convertLevel = nullptr;
            showAlert("GD Code+", std::string("Convert & Export failed:\n") + sanitizeAlertText(e.what()));
        } catch (...) {
            m_converting = false;
            m_convertLevel = nullptr;
            showAlert("GD Code+", "Convert & Export failed with an unexpected error. The level was not changed.");
        }
    }

    struct ConvertThreadState {
        ConvertJob job;
        ConvertOutcome outcome;
        GDCodePlusPopup* popup = nullptr;
    };

    static void* convertThreadMain(void* raw) {
        auto* state = static_cast<ConvertThreadState*>(raw);
        try {
            state->outcome = runConvertJob(state->job);
        } catch (...) {
            state->outcome.ok = false;
            state->outcome.errorTitle = "GD Code+";
            state->outcome.errorText = "Convert & Export failed with an unexpected error. The level was not changed.";
        }
        queueInMainThread([state]() {
            auto* popup = state->popup;
            ConvertOutcome outcome = std::move(state->outcome);
            delete state;
            if (!popup) return;
            try {
                popup->finishConvert(std::move(outcome));
            } catch (...) {
                popup->m_converting = false;
                popup->m_convertLevel = nullptr;
                if (!popup->m_closed) {
                    showAlert("GD Code+", "Convert & Export failed with an unexpected error. The level was not changed.");
                }
            }
            popup->release();
        });
        return nullptr;
    }

    // Compile + gzip/base64 run on a dedicated 2 MB pthread that never touches
    // Cocos2d / GD objects. CCObject::retain/release stay on the main thread:
    // the popup is retained here, and the worker only copies plain strings.
    void startConvert() {
        logPhase("convert-start");
        if (isBlank(m_code)) {
            m_converting = false;
            showTaggedAlert("GD Code+", "Pick a <cy>.GDC</c> file or write code in the <cg>Code Editor</c> first.");
            return;
        }
        if (m_code.size() > kMaxSourceBytes) {
            m_converting = false;
            showAlert("GD Code+", "That GDC+ source is too large to convert.");
            return;
        }

        logPhase("level-resolve");
        Ref<GJGameLevel> level;
        bool created = false;
        if (m_index < 0) {
            auto* manager = GameLevelManager::sharedState();
            if (!manager) {
                m_converting = false;
                showAlert("GD Code+", "Geometry Dash could not create a new level right now.");
                return;
            }
            level = manager->createNewLevel();
            created = true;
        } else {
            reloadLevels();
            if (m_index < static_cast<int>(m_levels.size())) level = m_levels[m_index];
        }
        if (!level) {
            m_converting = false;
            showAlert("GD Code+", "That level could not be found. Please choose another level.");
            refreshLevels();
            return;
        }

        ConvertJob job;
        job.code = m_code;
        job.created = created;
        job.replace = m_replace || created;
        job.sourceName = m_sourceLabel.empty() ? "GDC+ code" : truncateForUi(m_sourceLabel, 40);

        if (!job.replace) {
            std::string stored = level->m_levelString;
            if (!stored.empty()) {
                job.existing = unpackLevelString(stored);
                if (job.existing.empty()) {
                    m_converting = false;
                    showAlert("GD Code+", "The chosen level's data could not be read, so nothing was changed.");
                    return;
                }
            }
        }

        m_convertLevel = level;
        m_convertCreated = created;

        auto* state = new ConvertThreadState();
        state->job = std::move(job);
        state->popup = this;
        this->retain();

        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, kConvertStackBytes);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_t thread{};
        int started = pthread_create(&thread, &attr, &GDCodePlusPopup::convertThreadMain, state);
        pthread_attr_destroy(&attr);
        if (started != 0) {
            this->release();
            delete state;
            m_converting = false;
            m_convertLevel = nullptr;
            showAlert("GD Code+", "Convert & Export could not start a worker thread.");
            return;
        }
        logPhase("compile-start");
    }

    void finishConvert(ConvertOutcome outcome) {
        m_converting = false;
        Ref<GJGameLevel> level = m_convertLevel;
        bool created = m_convertCreated;
        m_convertLevel = nullptr;

        if (!outcome.ok) {
            logPhase("alert-show");
            if (!m_closed) {
                if (outcome.compileError) {
                    showTaggedAlert(outcome.errorTitle.empty() ? "GDC+ Error" : outcome.errorTitle.c_str(), outcome.errorText);
                } else {
                    showAlert(outcome.errorTitle.empty() ? "GD Code+" : outcome.errorTitle.c_str(), outcome.errorText);
                }
            }
            return;
        }
        logPhase("compile-done");
        logPhase("pack-done");

        if (!level) {
            if (!m_closed) {
                showAlert("GD Code+", "That level could not be found. Please choose another level.");
                refreshLevels();
            }
            return;
        }

        if (created && !outcome.levelName.empty()) {
            level->m_levelName = truncateForUi(outcome.levelName, kMaxLabelChars);
        }

        logPhase("level-write");
        std::string previous = level->m_levelString;
        level->m_levelString = outcome.packed;
        if (gdc::unpackPackedLevelString(level->m_levelString) != outcome.unpacked) {
            level->m_levelString = previous;
            if (!m_closed) {
                showAlert("GD Code+", "The converted level could not be stored in a form Geometry Dash can open.");
            }
            return;
        }

        // Geode 6.2.0 Android32/64 reconstructs setObjectCount as m_objectCount = n.
        // Write the SeedValueRSV field directly so Convert never depends on an
        // out-of-line stub. refreshLevels already reads this field successfully.
        level->m_objectCount = outcome.totalObjects;
        level->m_levelType = GJLevelType::Editor;
        level->m_isEditable = true;
        level->m_levelNotDownloaded = false;
        level->m_dontSave = false;
        // GJGameLevel::levelWasAltered() is Windows-inline only. Android32/64
        // have no reconstructed body, so write the same flags directly.
        level->m_isVerified = false;
        level->m_isVerifiedRaw = false;
        level->m_isUploaded = false;
        level->m_hasBeenModified = true;

        logPhase("save-start");
        persistLocalLevels();

        if (m_closed) return;

        std::string target = sanitizeAlertText(levelNameOf(level.data()));
        std::string sourceName = sanitizeAlertText(outcome.sourceName.empty() ? "GDC+ code" : outcome.sourceName);
        logPhase("alert-show");
        showTaggedAlert("GD Code+", fmt::format(
            "Converted <cy>{}</c> into <cg>{}</c>{}.\n\n"
            "<cg>{}</c> blocks and <cg>{}</c> triggers {} ({} groups).\n"
            "The level now has <cy>{}</c> objects.",
            sourceName, target, created ? " (new level)" : "",
            outcome.objectCount, outcome.triggerCount,
            outcome.replace ? "written" : "added", outcome.groupCount,
            static_cast<int>(level->m_objectCount)));

        if (created) {
            reloadLevels();
            for (size_t i = 0; i < m_levels.size(); i++) {
                if (m_levels[i].data() == level.data()) { m_index = static_cast<int>(i); break; }
            }
        }
        refreshLevels();
    }

    static ConvertOutcome runConvertJob(ConvertJob const& job) {
        ConvertOutcome outcome;
        outcome.replace = job.replace;
        outcome.created = job.created;
        outcome.sourceName = job.sourceName;
        try {
            auto compiled = gdc::compile(job.code);
            if (!compiled.ok) {
                outcome.compileError = true;
                outcome.errorTitle = "GDC+ Error";
                outcome.errorText = fmt::format(
                    "<cr>{}</c>\n\nLine <cy>{}</c>, column <cy>{}</c>",
                    sanitizeAlertText(compiled.errorMessage), compiled.errorLine, compiled.errorCol);
                return outcome;
            }

            std::string result;
            if (job.replace || job.existing.empty()) {
                result = compiled.fullLevelString;
            } else {
                result = job.existing;
                if (result.find(';') == std::string::npos) result += ';';
                if (!result.empty() && result.back() != ';') result += ';';
                result += compiled.objectsString;
            }

            if (!looksLikeLevelString(result) || result.find(';') == std::string::npos) {
                outcome.errorTitle = "GD Code+";
                outcome.errorText = "The converted level data was incomplete, so nothing was written.";
                return outcome;
            }

            std::string packed = packLevelString(result);
            if (packed.empty()) {
                outcome.errorTitle = "GD Code+";
                outcome.errorText = "The converted level could not be saved (compression failed).";
                return outcome;
            }
            if (gdc::unpackPackedLevelString(packed) != result) {
                outcome.errorTitle = "GD Code+";
                outcome.errorText = "The converted level could not be stored in a form Geometry Dash can open.";
                return outcome;
            }

            outcome.ok = true;
            outcome.packed = std::move(packed);
            outcome.unpacked = std::move(result);
            outcome.levelName = compiled.levelName;
            outcome.objectCount = compiled.objectCount;
            outcome.triggerCount = compiled.triggerCount;
            outcome.groupCount = compiled.groupCount;
            outcome.totalObjects = countObjects(outcome.unpacked);
            return outcome;
        } catch (std::exception const& e) {
            outcome.errorTitle = "GD Code+";
            outcome.errorText = std::string("Convert & Export failed:\n") + sanitizeAlertText(e.what());
            return outcome;
        } catch (...) {
            outcome.errorTitle = "GD Code+";
            outcome.errorText = "Convert & Export failed with an unexpected error. The level was not changed.";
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
