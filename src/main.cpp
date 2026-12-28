// GD Code+ - a Geode mod for Geometry Dash 2.2091 (Geode 6.2.0) by Shene Khalil.
//
// Adds a "GD Code+" button to the My Levels browser and to the Edit Level screen.
// The button opens a popup where you pick a .GDC file, choose one of your local
// levels (or a new one), choose Replace / Append, and press "Convert & Export".
// The embedded GDC+ compiler (gdc_compiler.cpp) turns the code into Geometry Dash
// blocks and triggers, which are written into the chosen level.

#include <Geode/Geode.hpp>
#include <Geode/modify/LevelBrowserLayer.hpp>
#include <Geode/modify/EditLevelLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>

#include "gdc_compiler.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace {


std::string levelNameOf(GJGameLevel* level) {
    if (!level) return "";
    std::string name = level->m_levelName;
    return name.empty() ? std::string("Unnamed") : name;
}

// Counts the object entries ("...;") after the level header.
int countObjects(std::string const& levelString) {
    auto headerEnd = levelString.find(';');
    if (headerEnd == std::string::npos) return 0;
    int count = 0;
    size_t start = headerEnd + 1;
    while (start < levelString.size()) {
        auto end = levelString.find(';', start);
        std::string entry = levelString.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (entry.find_first_not_of(" \t\r\n") != std::string::npos) count++;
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
    FLAlertLayer::create(title, text.c_str(), "OK")->show();
}

}  // namespace

// ---------------------------------------------------------------------------
// GD Code+ popup
// ---------------------------------------------------------------------------

class GDCodePlusPopup : public geode::Popup {
protected:
    // -1 means "New Level"
    int m_index = -1;
    GJGameLevel* m_preselect = nullptr;
    bool m_replace = true;

    std::optional<std::filesystem::path> m_file;
    // Keeps the file picker task alive; cancelled automatically when the popup closes.
    async::TaskHolder<file::PickResult> m_pickTask;

    CCLabelBMFont* m_fileLabel = nullptr;
    CCLabelBMFont* m_levelLabel = nullptr;
    CCLabelBMFont* m_levelInfoLabel = nullptr;
    CCLabelBMFont* m_modeLabel = nullptr;
    ButtonSprite* m_modeSprite = nullptr;

    // Builds the popup contents (Geode v6 Popup has no setup() hook, so create() calls this after init).
    bool setup() {
        this->setTitle("GD Code+");

        // m_buttonMenu covers the whole popup; anchor it bottom-left so positions
        // are simple popup coordinates (origin at the popup's bottom-left corner).
        m_buttonMenu->setAnchorPoint({0.f, 0.f});
        m_buttonMenu->setPosition({0.f, 0.f});
        m_buttonMenu->setContentSize(m_size);
        float cx = m_size.width / 2.f;

        // --- 1. Pick .GDC file ---------------------------------------------
        auto pickSpr = ButtonSprite::create("Pick .GDC File", "goldFont.fnt", "GJ_button_01.png", .8f);
        pickSpr->setScale(.7f);
        auto pickBtn = CCMenuItemSpriteExtra::create(pickSpr, this, menu_selector(GDCodePlusPopup::onPickFile));
        pickBtn->setPosition({cx - 110.f, 196.f});
        m_buttonMenu->addChild(pickBtn);

        m_fileLabel = CCLabelBMFont::create("No file selected", "bigFont.fnt");
        m_fileLabel->setAnchorPoint({0.f, .5f});
        m_fileLabel->setPosition({cx - 40.f, 196.f});
        m_fileLabel->limitLabelWidth(170.f, .45f, .1f);
        m_mainLayer->addChild(m_fileLabel);

        // --- 2. Choose a level ---------------------------------------------
        auto levelTitle = CCLabelBMFont::create("Level:", "goldFont.fnt");
        levelTitle->setScale(.5f);
        levelTitle->setPosition({cx - 150.f, 152.f});
        m_mainLayer->addChild(levelTitle);

        auto prevSpr = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
        prevSpr->setScale(.6f);
        auto prevBtn = CCMenuItemSpriteExtra::create(prevSpr, this, menu_selector(GDCodePlusPopup::onPrevLevel));
        prevBtn->setPosition({cx - 105.f, 152.f});
        m_buttonMenu->addChild(prevBtn);

        auto nextSpr = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
        nextSpr->setFlipX(true);
        nextSpr->setScale(.6f);
        auto nextBtn = CCMenuItemSpriteExtra::create(nextSpr, this, menu_selector(GDCodePlusPopup::onNextLevel));
        nextBtn->setPosition({cx + 105.f, 152.f});
        m_buttonMenu->addChild(nextBtn);

        m_levelLabel = CCLabelBMFont::create("", "bigFont.fnt");
        m_levelLabel->setPosition({cx, 152.f});
        m_mainLayer->addChild(m_levelLabel);

        m_levelInfoLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_levelInfoLabel->setScale(.6f);
        m_levelInfoLabel->setPosition({cx, 130.f});
        m_mainLayer->addChild(m_levelInfoLabel);

        auto newSpr = ButtonSprite::create("New Level", "goldFont.fnt", "GJ_button_04.png", .8f);
        newSpr->setScale(.6f);
        auto newBtn = CCMenuItemSpriteExtra::create(newSpr, this, menu_selector(GDCodePlusPopup::onNewLevel));
        newBtn->setPosition({cx + 150.f, 118.f});
        m_buttonMenu->addChild(newBtn);

        // --- 3. Mode ---------------------------------------------------------
        auto modeTitle = CCLabelBMFont::create("Mode:", "goldFont.fnt");
        modeTitle->setScale(.5f);
        modeTitle->setPosition({cx - 150.f, 92.f});
        m_mainLayer->addChild(modeTitle);

        m_modeSprite = ButtonSprite::create("Replace Level", "goldFont.fnt", "GJ_button_02.png", .8f);
        m_modeSprite->setScale(.65f);
        auto modeBtn = CCMenuItemSpriteExtra::create(m_modeSprite, this, menu_selector(GDCodePlusPopup::onToggleMode));
        modeBtn->setPosition({cx - 60.f, 92.f});
        m_buttonMenu->addChild(modeBtn);

        m_modeLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_modeLabel->setAnchorPoint({0.f, .5f});
        m_modeLabel->setScale(.55f);
        m_modeLabel->setPosition({cx + 5.f, 92.f});
        m_mainLayer->addChild(m_modeLabel);

        // --- 4. Convert & Export --------------------------------------------
        auto convertSpr = ButtonSprite::create("Convert & Export", "goldFont.fnt", "GJ_button_01.png", .9f);
        convertSpr->setScale(.8f);
        auto convertBtn = CCMenuItemSpriteExtra::create(convertSpr, this, menu_selector(GDCodePlusPopup::onConvert));
        convertBtn->setPosition({cx, 40.f});
        m_buttonMenu->addChild(convertBtn);

        // Pre-select the level we were opened from, if any.
        auto levels = localLevels();
        if (m_preselect) {
            for (size_t i = 0; i < levels.size(); i++) {
                if (levels[i] == m_preselect) { m_index = static_cast<int>(i); break; }
            }
        } else if (!levels.empty()) {
            m_index = 0;
        }

        refreshLevels();
        refreshMode();
        return true;
    }

    void refreshLevels() {
        auto levels = localLevels();
        if (m_index >= static_cast<int>(levels.size())) m_index = static_cast<int>(levels.size()) - 1;
        if (m_index < 0) {
            m_levelLabel->setString("+ New Level");
            m_levelInfoLabel->setString(levels.empty() ? "You have no created levels yet" : "Creates a fresh level for this code");
        } else {
            auto level = levels[m_index];
            m_levelLabel->setString(levelNameOf(level).c_str());
            std::string info = fmt::format("Level {} of {}  -  {} objects", m_index + 1, levels.size(),
                                           static_cast<int>(level->m_objectCount));
            m_levelInfoLabel->setString(info.c_str());
        }
        m_levelLabel->limitLabelWidth(170.f, .6f, .1f);
    }

    void refreshMode() {
        m_modeSprite->setString(m_replace ? "Replace Level" : "Append to Level");
        m_modeLabel->setString(m_replace ? "Level objects are replaced\nby the GDC+ level"
                                         : "GDC+ blocks & triggers are\nadded after existing objects");
    }

    void step(int dir) {
        auto levels = localLevels();
        int n = static_cast<int>(levels.size());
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

    void onPickFile(CCObject*) {
        file::FilePickOptions options;
        options.filters.push_back(file::FilePickOptions::Filter{
            "GDC+ code (*.GDC)", {"*.gdc", "*.GDC", "*.Gdc"}
        });
        Ref<GDCodePlusPopup> self = this;
        m_pickTask.spawn(file::pick(file::PickMode::OpenFile, options), [self](file::PickResult result) {
            self->onFilePicked(std::move(result));
        });
    }

    void onFilePicked(file::PickResult result) {
        if (result.isErr()) {
            showAlert("GD Code+", "Could not open the file picker:\n" + std::string(result.unwrapErr()));
            return;
        }
        auto picked = std::move(result).unwrap();
        if (!picked) return;  // cancelled
        m_file = std::filesystem::path(picked->string());
        auto name = m_file->filename().string();
        m_fileLabel->setString(name.c_str());
        m_fileLabel->limitLabelWidth(170.f, .45f, .1f);
    }

    void onConvert(CCObject*) {
        if (!m_file) {
            showAlert("GD Code+", "Pick a <cy>.GDC</c> file first.");
            return;
        }
        auto read = file::readString(m_file->string());
        if (read.isErr()) {
            showAlert("GD Code+", "Could not read the file:\n" + std::string(read.unwrapErr()));
            return;
        }
        std::string source = read.unwrap();
        // strip a UTF-8 byte order mark if present
        if (source.size() >= 3 && static_cast<unsigned char>(source[0]) == 0xEF &&
            static_cast<unsigned char>(source[1]) == 0xBB && static_cast<unsigned char>(source[2]) == 0xBF) {
            source.erase(0, 3);
        }

        auto compiled = gdc::compile(source);
        if (!compiled.ok) {
            showAlert("GDC+ Error", fmt::format(
                "<cr>{}</c>\n\nLine <cy>{}</c>, column <cy>{}</c>",
                compiled.errorMessage, compiled.errorLine, compiled.errorCol));
            return;
        }

        // Resolve the target level.
        GJGameLevel* level = nullptr;
        bool created = false;
        if (m_index < 0) {
            level = GameLevelManager::sharedState()->createNewLevel();
            created = true;
            if (level && !compiled.levelName.empty()) level->m_levelName = compiled.levelName;
        } else {
            auto levels = localLevels();
            if (m_index < static_cast<int>(levels.size())) level = levels[m_index];
        }
        if (!level) {
            showAlert("GD Code+", "That level could not be found. Please choose another level.");
            refreshLevels();
            return;
        }

        std::string existing;
        std::string stored = level->m_levelString;
        if (!stored.empty()) {
            existing = ZipUtils::decompressString(stored, false, 0);
            if (existing.empty()) {
                showAlert("GD Code+", "The chosen level's data could not be read, so nothing was changed.");
                return;
            }
        }

        bool replace = m_replace || created;
        std::string result;
        if (replace || existing.empty()) {
            // Full compiled level: header (colours, speed, song) + objects.
            result = compiled.fullLevelString;
        } else {
            // Keep the existing header and objects, append the compiled objects.
            result = existing;
            if (result.find(';') == std::string::npos) result += ';';
            if (!result.empty() && result.back() != ';') result += ';';
            result += compiled.objectsString;
        }

        std::string compressed = ZipUtils::compressString(result, false, -1, 0);
        if (compressed.empty()) {
            showAlert("GD Code+", "The converted level could not be saved (compression failed).");
            return;
        }
        level->m_levelString = compressed;
        level->m_objectCount = countObjects(result);
#if defined(GEODE_IS_WINDOWS) || defined(GEODE_IS_ANDROID)
        level->levelWasAltered();
#else
        level->m_isVerified = false;
        level->m_isUploaded = false;
#endif

        std::string target = levelNameOf(level);
        showAlert("GD Code+", fmt::format(
            "Converted <cy>{}</c> into <cg>{}</c>{}.\n\n"
            "<cg>{}</c> blocks and <cg>{}</c> triggers {} ({} groups).\n"
            "The level now has <cy>{}</c> objects.",
            m_file->filename().string(), target, created ? " (new level)" : "",
            compiled.objectCount, compiled.triggerCount,
            replace ? "written" : "added", compiled.groupCount,
            static_cast<int>(level->m_objectCount)));

        if (created) {
            // show the new level in the list next time
            auto levels = localLevels();
            for (size_t i = 0; i < levels.size(); i++) {
                if (levels[i] == level) { m_index = static_cast<int>(i); break; }
            }
        }
        refreshLevels();
    }

public:
    static GDCodePlusPopup* create(GJGameLevel* preselect) {
        auto ret = new GDCodePlusPopup();
        ret->m_preselect = preselect;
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

CCMenuItemSpriteExtra* makeGDCodeButton(CCObject* target, SEL_MenuHandler selector, float scale) {
    auto spr = ButtonSprite::create("GD Code+", "goldFont.fnt", "GJ_button_05.png", .8f);
    spr->setScale(scale);
    auto btn = CCMenuItemSpriteExtra::create(spr, target, selector);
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
            auto menu = CCMenu::create();
            menu->setID("gd-code-plus-menu"_spr);
            auto btn = makeGDCodeButton(this, menu_selector(GDCodePlusBrowserLayer::onGDCodePlus), .7f);
            menu->addChild(btn);
            // top-right corner
            auto winSize = CCDirector::sharedDirector()->getWinSize();
            menu->setPosition({winSize.width - 52.f, winSize.height - 24.f});
            this->addChild(menu, 10);
        }
        return true;
    }

    void onGDCodePlus(CCObject*) {
        if (auto popup = GDCodePlusPopup::create(nullptr)) popup->show();
    }
};

// Edit Level screen (the page of one created level)
class $modify(GDCodePlusEditLevelLayer, EditLevelLayer) {
    bool init(GJGameLevel* level) {
        if (!EditLevelLayer::init(level)) return false;

        if (!this->getChildByID("gd-code-plus-menu"_spr)) {
            auto menu = CCMenu::create();
            menu->setID("gd-code-plus-menu"_spr);
            auto btn = makeGDCodeButton(this, menu_selector(GDCodePlusEditLevelLayer::onGDCodePlus), .7f);
            menu->addChild(btn);
            // top-right corner
            auto winSize = CCDirector::sharedDirector()->getWinSize();
            menu->setPosition({winSize.width - 52.f, winSize.height - 24.f});
            this->addChild(menu, 10);
        }
        return true;
    }

    void onGDCodePlus(CCObject*) {
        if (auto popup = GDCodePlusPopup::create(m_level)) popup->show();
    }
};
