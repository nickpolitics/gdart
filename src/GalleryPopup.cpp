#include "GalleryPopup.hpp"
#include "Place.hpp"

#include <algorithm>
#include <numeric>

using namespace geode::prelude;

namespace {
    constexpr float kWidth = 356.f, kHeight = 244.f;
    constexpr int kAcross = 4, kDown = 2, kCards = kAcross * kDown;
    constexpr float kCardWidth = 78.f, kCardHeight = 80.f, kGap = 5.f, kPicture = 52.f;
    constexpr float kTop = kHeight - 30.f;
    ccColor3B const kPlain{0, 0, 0}, kChosen{60, 150, 230};

    std::filesystem::path folder() {
        return std::filesystem::path(Mod::get()->getSaveDir().native()) / "gallery";
    }

    // At most this many letters, without cutting one that takes several bytes.
    std::string shorten(std::string const& text, size_t most) {
        size_t letters = 0;
        for (size_t n = 0; n < text.size(); n++) {
            if ((static_cast<uint8_t>(text[n]) & 0xC0) != 0x80 && letters++ == most) return text.substr(0, n) + "...";
        }
        return text;
    }
}

void GalleryPopup::keep(std::string name, pix::Result const& result, float blocks, bool spread, int objects) {
    if (!Mod::get()->getSettingValue<bool>("save-imports")) return;
    pix::Saved one;
    one.name = std::move(name);
    one.blocks = blocks, one.spread = spread, one.objects = objects;
    one.frames = static_cast<int>(result.delays.size());
    one.length = std::accumulate(result.delays.begin(), result.delays.end(), 0);
    one.picture = pix::smallPicture(result);
    // Only what placing needs. The pictures of a long video would be large to copy.
    auto& r = one.result;
    r.width = result.width, r.height = result.height, r.triggers = result.triggers;
    r.tones = result.tones, r.delays = result.delays, r.sets = result.sets, r.hiders = result.hiders, r.hidersOf = result.hidersOf;
    r.shapes = result.shapes;
    if (r.shapes.empty()) r.rects = result.rects;
    if (auto error = pix::save(folder(), one); !error.empty()) Notification::create(error, NotificationIcon::Warning, 3.f)->show();
}

GalleryPopup* GalleryPopup::create(EditorUI* ui, Function<void()> done) {
    auto ret = new GalleryPopup();
    if (ret->init(ui, std::move(done))) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool GalleryPopup::init(EditorUI* ui, Function<void()> done) {
    if (!Popup::init(kWidth, kHeight, "GJ_square05.png")) return false;
    m_ui = ui;
    m_done = std::move(done);
    m_files = pix::listSaved(folder());
    this->setTitle("Gallery", "goldFont.fnt", .6f, 15.f);

    m_cards = CCMenu::create();
    m_cards->setPosition(0.f, 0.f);
    m_mainLayer->addChild(m_cards);

    m_empty = CCLabelBMFont::create("Nothing here yet.\nWhat you import is saved here by itself.", "chatFont.fnt", 260.f, kCCTextAlignmentCenter);
    m_empty->setOpacity(150);
    m_empty->setPosition(kWidth / 2, kHeight / 2);
    m_mainLayer->addChild(m_empty);

    m_info = CCLabelBMFont::create("", "chatFont.fnt");
    m_info->setAnchorPoint({0.f, .5f});
    m_info->setPosition(16.f, 22.f);
    m_mainLayer->addChild(m_info);
    m_pageText = CCLabelBMFont::create("", "chatFont.fnt");
    m_pageText->setAnchorPoint({1.f, .5f});
    m_pageText->setScale(.65f);
    m_pageText->setOpacity(150);
    m_pageText->setPosition(kWidth - 16.f, kHeight - 15.f);
    m_mainLayer->addChild(m_pageText);

    auto addButton = [this](char const* text, char const* look, float x, auto action) {
        auto label = ButtonSprite::create(text, "goldFont.fnt", look, .8f);
        label->setScale(.6f);
        auto button = CCMenuItemExt::createSpriteExtra(label, [action](CCMenuItemSpriteExtra*) { action(); });
        button->setPosition(x, 22.f);
        m_buttonMenu->addChild(button);
        return button;
    };
    m_deleteButton = addButton("Delete", "GJ_button_06.png", 240.f, [this] { deleteChosen(); });
    m_placeButton = addButton("Import", "GJ_button_01.png", 308.f, [this] { placeChosen(); });

    auto addArrow = [this](float x, bool right) {
        auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_03_001.png");
        arrow->setFlipX(right);
        arrow->setScale(.7f);
        auto button = CCMenuItemExt::createSpriteExtra(arrow, [this, right](CCMenuItemSpriteExtra*) { showPage(m_page + (right ? 1 : -1)); });
        button->setPosition(x, kTop - kCardHeight - kGap / 2);
        m_buttonMenu->addChild(button);
        return button;
    };
    m_before = addArrow(-16.f, false);
    m_after = addArrow(kWidth + 16.f, true);

    showPage(0);
    return true;
}

CCNode* GalleryPopup::makeCard(std::optional<pix::Saved> const& import) {
    auto card = CCNode::create();
    card->setContentSize({kCardWidth, kCardHeight});
    auto back = NineSlice::create("square02b_001.png");
    back->setScale(.4f);
    back->setContentSize({kCardWidth / .4f, kCardHeight / .4f});
    back->setPosition(kCardWidth / 2, kCardHeight / 2);
    back->setColor(kPlain);
    back->setOpacity(110);
    card->addChild(back);
    m_backs.push_back(back);

    auto addText = [card](std::string const& text, float y, float most, int opacity) {
        auto label = CCLabelBMFont::create(text.c_str(), "chatFont.fnt");
        if (!label) return;
        label->limitLabelWidth(kCardWidth - 8.f, most, .1f);
        label->setOpacity(opacity);
        label->setPosition(kCardWidth / 2, y);
        card->addChild(label);
    };
    addText(import ? shorten(import->name, 16) : "Damaged file", 18.f, .55f, 255);
    if (!import) return card;
    addText(fmt::format("{} objects", import->objects), 8.f, .45f, 150);

    auto const& picture = import->picture;
    if (picture.empty()) return card;
    // The game expects colors that are multiplied by how solid they are.
    auto data = picture.rgba;
    for (size_t i = 0; i < data.size(); i++) {
        if (i % 4 < 3) data[i] = static_cast<uint8_t>(data[i] * data[i | 3] / 255);
    }
    auto texture = new CCTexture2D();
    CCSize size(static_cast<float>(picture.width), static_cast<float>(picture.height));
    if (texture->initWithData(data.data(), kCCTexture2DPixelFormat_RGBA8888, picture.width, picture.height, size)) {
        // Small pixel art stays sharp.
        std::max(picture.width, picture.height) < pix::kSavedPicture - 1 ? texture->setAliasTexParameters() : texture->setAntiAliasTexParameters();
        auto sprite = CCSprite::createWithTexture(texture);
        auto const shown = sprite->getContentSize();
        sprite->setScale(std::min(kPicture / shown.height, (kCardWidth - 8.f) / shown.width));
        sprite->setPosition(ccp(kCardWidth / 2, kCardHeight - 4.f - kPicture / 2));
        card->addChild(sprite);
    }
    texture->release();
    return card;
}

void GalleryPopup::showPage(int page) {
    int const count = static_cast<int>(m_files.size()), pages = std::max(1, (count + kCards - 1) / kCards);
    m_page = std::clamp(page, 0, pages - 1);
    m_cards->removeAllChildren();
    m_shown.clear();
    m_backs.clear();
    for (int n = 0; n < kCards && m_page * kCards + n < count; n++) {
        m_shown.push_back(pix::openSaved(m_files[m_page * kCards + n], false));
        auto button = CCMenuItemExt::createSpriteExtra(makeCard(m_shown.back()), [this, n](CCMenuItemSpriteExtra*) { choose(n); });
        button->m_scaleMultiplier = 1.06f;
        float const left = (kWidth - kAcross * kCardWidth - (kAcross - 1) * kGap) / 2;
        button->setPosition(left + kCardWidth / 2 + n % kAcross * (kCardWidth + kGap), kTop - kCardHeight / 2 - n / kAcross * (kCardHeight + kGap));
        m_cards->addChild(button);
    }
    m_empty->setVisible(!count);
    m_before->setVisible(m_page > 0);
    m_after->setVisible(m_page + 1 < pages);
    m_pageText->setString(pages > 1 ? fmt::format("Page {} of {}", m_page + 1, pages).c_str() : "");
    choose(-1);
}

void GalleryPopup::choose(int card) {
    m_chosen = card;
    for (int n = 0; n < static_cast<int>(m_backs.size()); n++) {
        m_backs[n]->setColor(n == card ? kChosen : kPlain);
        m_backs[n]->setOpacity(n == card ? 200 : 110);
    }
    bool const any = card >= 0;
    m_deleteButton->setVisible(any);
    m_placeButton->setVisible(any && m_shown[card]);
    std::string text = m_files.empty() ? "" : "Click one to choose it.";
    if (any && !m_shown[card]) text = "This file can't be read anymore.";
    else if (any) {
        auto const& one = *m_shown[card];
        text = shorten(one.name, 24);
        if (one.frames > 1) text += fmt::format(", {:.1f} s", one.length / 1000.f);
    }
    m_info->setString(text.c_str());
    m_info->limitLabelWidth(any ? 180.f : 300.f, .7f, .1f);
}

void GalleryPopup::placeChosen() {
    if (m_chosen < 0) return;
    auto const import = pix::openSaved(m_files[m_page * kCards + m_chosen], true);
    if (!import) {
        Notification::create("This file is damaged and can't be imported.", NotificationIcon::Error, 3.f)->show();
        return;
    }
    auto count = pix::place(m_ui, import->result, import->blocks, import->spread);
    if (!count) {
        Notification::create(count.unwrapErr(), NotificationIcon::Error, 3.f)->show();
        return;
    }
    Notification::create(fmt::format("Placed {} objects", count.unwrap()), NotificationIcon::Success)->show();
    auto done = std::move(m_done);
    this->onClose(nullptr);
    if (done) done();
}

void GalleryPopup::deleteChosen() {
    if (m_chosen < 0) return;
    auto const file = m_files[m_page * kCards + m_chosen];
    // The question is on top of this window, which stays open until it is answered.
    createQuickPopup("Delete", "Delete this from the gallery? It can't be undone.\nWhat is already in your levels stays.", "Cancel", "Delete", [self = Ref(this), file](FLAlertLayer*, bool yes) {
        if (!yes) return;
        std::error_code error;
        std::filesystem::remove(file, error);
        if (error) {
            Notification::create("The file could not be deleted.", NotificationIcon::Error, 3.f)->show();
            return;
        }
        std::erase(self->m_files, file);
        self->showPage(self->m_page);
    });
}
