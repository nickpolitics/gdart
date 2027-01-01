#include "ImportPopup.hpp"
#include "Logo.hpp"
#include "Place.hpp"
#include "ResizeBar.hpp"

#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>

#include <algorithm>

using namespace geode::prelude;

// The free spot in the pause menu: right below the lowest button of the right-hand column.
static CCPoint freeSpot(CCNode* layer, CCSize size, float gap) {
    auto window = CCDirector::get()->getWinSize();
    constexpr float kSliders = 48.f;  // the volume sliders and their names are below this
    CCPoint spot = {window.width - 50.f, 95.f};
    float lowest = window.height;
    auto look = [&](auto&& self, CCNode* parent) -> void {
        for (auto node : CCArrayExt<CCNode*>(parent->getChildren())) {
            if (!node->isVisible()) continue;
            if (!typeinfo_cast<CCMenuItem*>(node)) {
                self(self, node);
                continue;
            }
            auto box = node->boundingBox();
            auto from = layer->convertToNodeSpace(parent->convertToWorldSpace(box.origin));
            auto to = layer->convertToNodeSpace(parent->convertToWorldSpace({box.getMaxX(), box.getMaxY()}));
            float middle = (from.x + to.x) / 2;
            if (middle < window.width - 90.f || middle > window.width || from.y < kSliders || from.y >= lowest) continue;
            lowest = from.y;
            spot = ccp(middle, from.y);
        }
    };
    look(look, layer);
    spot.y = std::max(spot.y - gap, kSliders + size.height) - size.height / 2;
    return spot;
}

// Looks like the game's own buttons in that column (Help, Get Audio): same picture, size, font and text size.
static CCNode* plainButton() {
    auto button = extension::CCScale9Sprite::create("GJ_button_05.png", CCRect{0.f, 0.f, 40.f, 40.f});
    button->setContentSize({82.f, 26.f});
    auto text = CCLabelBMFont::create("Gdart", "bigFont.fnt");
    text->limitLabelWidth(50.f, .45f, 0.f);
    auto mark = CCLabelBMFont::create("!", "bigFont.fnt");
    mark->setScale(.52f);
    mark->setColor({255, 60, 60});
    constexpr float kGap = 4.f;
    float const left = (82.f - text->getScaledContentWidth() - kGap - mark->getScaledContentWidth()) / 2;
    text->setPosition({left + text->getScaledContentWidth() / 2, 14.f});
    mark->setPosition({82.f - left - mark->getScaledContentWidth() / 2, 14.f});
    button->addChild(text);
    button->addChild(mark);

    // Now and then a little hop goes through the letters, and the mark answers with two of its own and a wiggle.
    constexpr float kLoop = 3.5f, kHop = .32f;
    auto hop = [](CCNode* node, float start, float height, int times) {
        node->runAction(CCRepeatForever::create(CCSequence::create(
            CCDelayTime::create(start), CCJumpBy::create(kHop * times, {0.f, 0.f}, height, times),
            CCDelayTime::create(kLoop - start - kHop * times), nullptr)));
    };
    int letters = 0;
    for (auto letter : CCArrayExt<CCNode*>(text->getChildren())) hop(letter, .8f + letters++ * .08f, 6.f, 1);
    float const after = .8f + letters * .08f;
    hop(mark, after, 3.f, 2);
    mark->runAction(CCRepeatForever::create(CCSequence::create(
        CCDelayTime::create(after), CCRotateTo::create(.16f, 12.f), CCRotateTo::create(.32f, -12.f), CCRotateTo::create(.16f, 0.f),
        CCDelayTime::create(kLoop - after - .64f), nullptr)));
    return button;
}

class $modify(GdartPauseLayer, EditorPauseLayer) {
    bool init(LevelEditorLayer* layer) {
        if (!EditorPauseLayer::init(layer)) return false;

        CCNode* sprite = nullptr;
        if (Mod::get()->getSettingValue<std::string>("button-style") != "GD button") sprite = Logo::create(58.f);
        bool const plain = !sprite;  // also when the logo's pictures are missing
        if (plain) sprite = plainButton();
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [this](CCMenuItemSpriteExtra*) {
            auto ui = m_editorLayer->m_editorUI;
            // The popup only lives on top of this menu, so the menu is still there when it reports back.
            auto done = [this, ui] {
                this->onResume(nullptr);
                ResizeBar::show(ui);
            };
            if (auto popup = ImportPopup::create(ui, done)) popup->show();
        });
        button->setID("import-button"_spr);

        auto menu = CCMenu::create();
        menu->setID("import-menu"_spr);
        menu->setPosition(freeSpot(this, button->getScaledContentSize(), plain ? 6.f : 5.f));  // the game leaves 6 between its buttons
        button->setPosition(0.f, 0.f);
        menu->addChild(button);
        this->addChild(menu, 10);
        return true;
    }
};

// Dense art lies apart in the editor until it is played. Those pieces only are in the way while building, and drawing them takes time.
// So only the part that is where the picture belongs can be seen. Nothing about the level changes, it is just not drawn.
class $modify(GdartEditorLayer, LevelEditorLayer) {
    struct Fields {
        std::bitset<10000> groups;
        unsigned count = 0;  // objects in the level when the groups were looked up
        int wait = 0;
        bool hiding = false;
    };

    void showScattered() {
        if (!m_fields->hiding) return;
        m_fields->hiding = false;
        for (auto object : CCArrayExt<GameObject*>(m_objects)) {
            if (!object->isVisible() && pix::isScattered(object, m_fields->groups)) object->setVisible(true);
        }
    }

    void updateVisibility(float dt) override {
        LevelEditorLayer::updateVisibility(dt);
        if (m_playbackMode != PlaybackMode::Not || !m_objects) return;
        auto fields = m_fields.self();
        if (!Mod::get()->getSettingValue<bool>("hide-scattered")) return showScattered();
        // Groups can change without a change in the number of objects, so now and then it looks again.
        if (unsigned const count = m_objects->count(); count != fields->count || --fields->wait <= 0) {
            auto groups = pix::scatterGroups(this);
            if (groups != fields->groups) showScattered();
            fields->groups = groups, fields->count = count, fields->wait = 120;
        }
        if (fields->groups.none()) return;
        fields->hiding = true;
        for (int n = 0; n < m_activeObjectsCount && n < static_cast<int>(m_activeObjects.size()); n++) {
            auto object = m_activeObjects[n];
            if (object && object->isVisible() && pix::isScattered(object, fields->groups)) object->setVisible(false);
        }
    }

    void onPlaytest() {
        showScattered();
        LevelEditorLayer::onPlaytest();
    }
};