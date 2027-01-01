#include "ImportPopup.hpp"
#include "GalleryPopup.hpp"
#include "Place.hpp"
#include "ResizeBar.hpp"
#include "SelectPopup.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <numeric>
#include <thread>

using namespace geode::prelude;

namespace {
    constexpr float kWidth = 356.f, kHeight = 214.f, kPreview = 138.f;
    constexpr float kLeft = 176.f, kRight = 338.f;  // the settings
    CCPoint const kPreviewMiddle{88.f, 113.f};
    constexpr float kBarWidth = kRight - kLeft, kBarHeight = 6.f;
    constexpr float kRow = 13.0f;                   // on the advanced page
    constexpr int kMany = 40000;                    // objects that make most PCs slow

    // Small enough to see all of it above the ground while playing.
    float usualBlocks(pix::Result const& picture) {
        float longest = static_cast<float>(std::max(picture.width, picture.height));
        float fits = std::min(6.f * longest / picture.height, 9.f * longest / picture.width);
        return std::clamp(std::round(fits * 2.f) / 2.f, 1.f, 30.f);
    }
}

ImportPopup* ImportPopup::create(EditorUI* ui, Function<void()> done) {
    auto ret = new ImportPopup();
    if (ret->init(ui, std::move(done))) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

ImportPopup::~ImportPopup() {
    *m_alive = false;
    for (auto const& work : {m_reading, m_working}) {
        if (work) *work = pix::kStop;
    }
}

bool ImportPopup::init(EditorUI* ui, Function<void()> done) {
    if (!Popup::init(kWidth, kHeight, "GJ_square05.png")) return false;
    m_ui = ui;
    m_done = std::move(done);
    m_level = std::clamp(Mod::get()->getSavedValue<float>("auto-detail", 6.f), -3.f, pix::kEverything);
    m_options.quality = std::clamp(Mod::get()->getSavedValue<float>("pixel-quality", 10.f), 0.f, 10.f);
    m_spread = Mod::get()->getSavedValue<bool>("spread-objects", true);
    // The logo sits on the top edge of the window.
    m_logo = Logo::create(92.f);
    if (m_logo) {
        m_logo->setPosition(kWidth / 2, kHeight + 9.f);
        m_mainLayer->addChild(m_logo, 5);
    }
    else setTitle("Import art", "goldFont.fnt", .6f, 16.f);

    auto addPanel = [this](CCPoint middle, float width, int opacity) {
        auto panel = NineSlice::create("square02b_001.png");
        panel->setScale(.5f);  // rounder corners would eat into the picture
        panel->setContentSize({width * 2, kPreview * 2});
        panel->setColor({0, 0, 0});
        panel->setOpacity(opacity);
        panel->setPosition(middle);
        m_mainLayer->addChild(panel);
        return panel;
    };
    m_frame = addPanel(kPreviewMiddle, kPreview, 110);
    m_panel = addPanel({(kLeft + kRight) / 2, kPreviewMiddle.y}, kRight - kLeft + 18.f, 60);
    auto hint = CCLabelBMFont::create("Pick an image,\nGIF or video", "chatFont.fnt", 120.f, kCCTextAlignmentCenter);
    hint->setOpacity(150);
    hint->setScale(.8f);
    hint->setPosition(kPreviewMiddle);
    m_mainLayer->addChild(hint);
    m_hint = hint;

    m_status = CCLabelBMFont::create("", "chatFont.fnt");
    m_status->setPosition((kLeft + kRight) / 2, 54.f);
    m_mainLayer->addChild(m_status);

    m_bar = CCNode::create();
    m_bar->setContentSize({kBarWidth, kBarHeight});
    m_bar->setAnchorPoint({.5f, .5f});
    m_bar->setPosition((kLeft + kRight) / 2, 51.f);
    m_bar->setVisible(false);
    m_mainLayer->addChild(m_bar);
    auto addStrip = [this](ccColor3B color, int opacity) {
        auto strip = NineSlice::create("square02b_001.png");
        strip->setScale(.1f);  // keeps the ends round at this height
        strip->setContentSize({kBarWidth * 10, kBarHeight * 10});
        strip->setAnchorPoint({0.f, 0.f});
        strip->setColor(color);
        strip->setOpacity(opacity);
        m_bar->addChild(strip);
        return strip;
    };
    addStrip({0, 0, 0}, 130);
    m_barFill = addStrip({130, 220, 255}, 255);
    // A light that keeps running along the bar, so it is alive even while a hard step takes a moment.
    m_barGlint = CCSprite::create("square02b_001.png");
    if (m_barGlint) {
        auto size = m_barGlint->getContentSize();
        m_barGlint->setScaleX(14.f / size.width);
        m_barGlint->setScaleY((kBarHeight - 2.f) / size.height);
        m_barGlint->setPositionY(kBarHeight / 2);
        m_bar->addChild(m_barGlint);
    }

    auto addButton = [this](char const* text, char const* look, float x, float y, float scale, auto action) {
        auto sprite = ButtonSprite::create(text, "goldFont.fnt", look, .8f);
        sprite->setScale(scale);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](CCMenuItemSpriteExtra*) { action(); });
        button->setPosition(x, y);
        m_buttonMenu->addChild(button);
        return sprite;
    };
    m_chooseButton = addButton("Choose file", "GJ_button_05.png", 0.f, 22.f, .62f, [this] { pick(); })->getParent();
    m_importButton = addButton("Import", "GJ_button_01.png", 0.f, 22.f, .7f, [this] { import(); })->getParent();
    if (ResizeBar::canResize(ui)) m_resizeButton = addButton("Resize selected", "GJ_button_05.png", 0.f, 22.f, .55f, [this] {
        auto done = std::move(m_done);
        this->onClose(nullptr);
        if (done) done();
    })->getParent();
    m_pageSprite = addButton("Advanced", "GJ_button_05.png", kWidth - 38.f, kHeight - 16.f, .42f, [this] { showPage(!m_advanced); });

    m_partButton = addButton("Select part", "GJ_button_05.png", 52.f, kHeight - 16.f, .42f, [this] { selectPart(); })->getParent();
    m_galleryButton = addButton("Gallery", "GJ_button_05.png", 44.f, kHeight - 16.f, .42f, [this] { openGallery(); })->getParent();

    showPage(false);
    return true;
}

void ImportPopup::arrange() {
    bool const ready = m_image != nullptr;
    float const settings = ready ? (kLeft + kRight) / 2 : kWidth / 2;
    m_frame->setPosition(ready ? kPreviewMiddle : ccp(kWidth / 2, kPreviewMiddle.y));
    m_frame->setContentSize({(ready ? kPreview : 210.f) * 2, kPreview * 2});
    m_hint->setPosition(ready ? kPreviewMiddle : ccp(kWidth / 2, kPreviewMiddle.y));
    m_status->setPositionX(settings);
    m_bar->setPositionX(settings);
    for (CCNode* node : std::initializer_list<CCNode*>{m_panel, m_page, m_pageMenu, m_importButton, m_pageSprite->getParent()}) node->setVisible(ready);
    // Most files are one picture. With several sprites it is likely that only one of them is wanted.
    m_partButton->setVisible(ready && (m_advanced || (m_image->frames.size() == 1 && m_file->sprites.size() > 1)));
    m_galleryButton->setVisible(!m_partButton->isVisible());  // the same spot
    m_importButton->setPositionX(m_resizeButton ? 290.f : 257.f);
    m_chooseButton->setPositionX(ready ? (m_resizeButton ? 66.f : 88.f) : m_resizeButton ? 122.f : kWidth / 2);
    if (m_resizeButton) m_resizeButton->setPositionX(ready ? 182.f : 236.f);
}

void ImportPopup::showPage(bool advanced) {
    m_advanced = advanced;
    if (m_page) m_page->removeFromParent();
    if (m_pageMenu) m_pageMenu->removeFromParent();
    m_levelText = m_blocksText = nullptr;
    m_blocksSlider = nullptr;
    m_autoToggle = nullptr;
    m_detailInput = m_colorsInput = m_simplifyInput = nullptr;
    m_page = CCNode::create();
    m_mainLayer->addChild(m_page);
    m_pageMenu = CCMenu::create();
    m_pageMenu->setPosition(0.f, 0.f);
    m_mainLayer->addChild(m_pageMenu);
    m_pageSprite->setString(advanced ? "Simple" : "Advanced");
    arrange();

    if (!advanced) {
        addText(m_options.pixelArt ? "Quality" : "Detail", 172.f);
        m_levelText = addValue(172.f);
        if (m_options.pixelArt) addSlider(151.f, 0.f, 10.f, 0.f, m_options.quality, [this](SliderNode*, float value) {
            if (value > 9.7f) value = 10;  // easy to hit
            if (std::abs(value - m_options.quality) < .001f) return;
            m_options.quality = value;
            Mod::get()->setSavedValue<float>("pixel-quality", value);
            updateValues();
            changed();
        });
        else addSlider(151.f, -3.f, pix::kEverything, 0.f, m_level, [this](SliderNode*, float value) {
            if (value > 10.f) value = value > 10.6f ? pix::kEverything : 10.f;  // one more step at the very end
            if (std::abs(value - m_level) < .001f) return;
            m_level = value;
            m_auto = true;
            Mod::get()->setSavedValue<float>("auto-detail", value);
            updateValues();
            changed();
        });
        addText("Size in level", 127.f);
        m_blocksText = addValue(127.f);
        m_blocksSlider = addSlider(106.f, 1.f, 30.f, .5f, m_blocks, [this](SliderNode*, float value) {
            if (value == m_blocks) return;
            m_blocks = value;  // the picture stays the same
            updateValues();
            showCount();
        });
        addToggle("Pixel art", 82.f, m_options.pixelArt);
        updateValues();
        return;
    }
    float y = 176.5f + kRow;
    auto next = [&y] { return y -= kRow; };
    if (m_options.pixelArt) addPixelSize(next());
    else {
        m_autoToggle = addToggle("Choose for me", next(), m_auto);
        m_detailInput = addNumber("Pixels", "64", 4, pix::kMostPixels, next(), m_options.detail);
        m_colorsInput = addNumber("Colors", "16", 1, pix::kMostColors, next(), m_options.colors);
        m_simplifyInput = addNumber("Simplify (0-20)", "4", 0, 20, next(), m_options.simplify);
    }
    addNumber("Max objects", "No limit", 0, 80000, next(), m_options.maxObjects);
    if (m_image && m_image->frames.size() > 1) addNumber("Max frames", "All", 0, 600, next(), m_options.maxFrames);
    addToggle("Remove background", next(), m_options.removeBackground);
    if (m_options.removeBackground) addToggle("Clear gaps inside", next(), m_options.clearGaps);
    addToggle("Spread objects", next(), m_spread);
}

void ImportPopup::addText(char const* text, float y) {
    auto label = CCLabelBMFont::create(text, "bigFont.fnt");
    label->setAnchorPoint({0.f, .5f});
    label->limitLabelWidth(120.f, m_advanced ? .3f : .38f, .1f);
    label->setPosition(kLeft, y);
    m_page->addChild(label);
}

CCLabelBMFont* ImportPopup::addValue(float y) {
    auto label = CCLabelBMFont::create("", "bigFont.fnt");
    label->setAnchorPoint({1.f, .5f});
    label->setColor({130, 220, 255});
    label->setPosition(kRight, y);
    m_page->addChild(label);
    return label;
}

SliderNode* ImportPopup::addSlider(float y, float least, float most, float step, float value, SliderNode::SliderCallback moved) {
    constexpr float scale = .68f;
    auto slider = SliderNode::create(nullptr);
    slider->setMin(least);
    slider->setMax(most);
    slider->setSnapStep(step);
    slider->setValue(value);
    slider->setSlideCallback(std::move(moved));  // last, so setting it up does not count as a change
    slider->setContentSize({(kRight - kLeft - 14.f) / scale, 10.f});
    slider->setScale(scale);
    slider->setPosition((kLeft + kRight) / 2, y);
    m_page->addChild(slider);
    return slider;
}

TextInput* ImportPopup::addNumber(char const* text, char const* empty, int least, int most, float y, int& value) {
    addText(text, y);
    auto input = TextInput::create(110.f, empty);
    input->setScale(.46f);
    input->setPosition(kRight - 29.f, y);
    input->setCommonFilter(CommonFilter::Uint);
    input->setMaxCharCount(5);
    if (value || least || &value == &m_options.simplify) input->setString(std::to_string(value));
    input->setCallback([this, least, most, &value](std::string const& typed) {
        if (m_filling) return;
        bool limit = &value == &m_options.maxObjects || &value == &m_options.maxFrames;
        auto number = numFromString<int>(typed);
        if (!number && !(limit && typed.empty())) return;  // still typing
        int next = number ? std::clamp(number.unwrap(), least, most) : 0;
        if (next == value) return;
        value = next;
        if (!limit && m_auto) {
            m_auto = false;
            m_autoToggle->toggle(false);
        }
        changed();
    });
    m_page->addChild(input);
    return input;
}

// How large the pixels of the art are in the file, for when they are not recognized.
void ImportPopup::addPixelSize(float y) {
    addText("Pixel size in file", y);
    auto input = TextInput::create(110.f, "Auto");
    input->setScale(.46f);
    input->setPosition(kRight - 29.f, y);
    input->setCommonFilter(CommonFilter::UFloat);
    input->setMaxCharCount(6);
    if (m_options.pixelSize > 0) input->setString(fmt::format("{:g}", m_options.pixelSize));
    input->setCallback([this](std::string const& typed) {
        auto number = numFromString<float>(typed);
        if (!number && !typed.empty()) return;  // still typing
        float next = number && number.unwrap() >= 1 ? std::min(number.unwrap(), 512.f) : 0;
        if (next == m_options.pixelSize) return;
        m_options.pixelSize = next;
        m_fresh = true;
        changed();
    });
    m_page->addChild(input);
}

CCMenuItemToggler* ImportPopup::addToggle(char const* text, float y, bool& value) {
    addText(text, y);
    auto toggle = CCMenuItemExt::createTogglerWithStandardSprites(m_advanced ? .36f : .55f, [this, &value](CCMenuItemToggler*) {
        value = !value;
        if (&value == &m_spread) {
            Mod::get()->setSavedValue<bool>("spread-objects", value);
            if (m_options.maxObjects) changed();  // the triggers for it count as well
            else showCount();
            return;
        }
        if (&value == &m_options.pixelArt) m_fresh = true;
        if (&value == &m_options.pixelArt || &value == &m_options.removeBackground) {
            // Other settings belong to it. The page cannot be replaced while its own button is still at work.
            queueInMainThread([this, alive = m_alive] {
                if (*alive) showPage(m_advanced);
            });
        }
        changed();
    });
    toggle->toggle(value);
    toggle->setPosition(kRight - (m_advanced ? 29.f : 10.f), y);
    m_pageMenu->addChild(toggle);
    return toggle;
}

void ImportPopup::updateValues() {
    if (m_levelText) {
        char const* words[] = {"Bare minimum", "Lowest", "Very low", "Low", "Medium", "High", "Very high", "Maximum", "Everything"};
        int word = m_level < -1.f ? 0 : m_level < 1.f ? 1 : m_level < 2.5f ? 2 : m_level < 4.5f ? 3 : m_level < 6.5f ? 4 : m_level < 8.f ? 5 : m_level < 9.5f ? 6 : m_level < 10.5f ? 7 : 8;
        std::string text = m_auto ? words[word] : "Custom";
        if (float q = m_options.quality; m_options.pixelArt) text = q >= 10 ? "Pixel perfect" : q >= 7.5f ? "Very high" : q >= 5 ? "High" : q >= 2.5f ? "Medium" : "Low";
        m_levelText->setString(text.c_str());
        m_levelText->limitLabelWidth(80.f, .36f, .1f);
    }
    if (m_blocksText) {
        m_blocksText->setString(fmt::format("{:g} block{}", m_blocks, m_blocks == 1 ? "" : "s").c_str());
        m_blocksText->limitLabelWidth(70.f, .36f, .1f);
    }
}

void ImportPopup::showChosen() {
    m_options.detail = std::clamp(m_result->detail, 4, pix::kMostPixels);
    m_options.colors = m_result->colors;
    m_options.simplify = m_result->simplify;
    if (!m_advanced || !m_detailInput) return;
    m_filling = true;
    m_detailInput->setString(std::to_string(m_options.detail));
    m_colorsInput->setString(std::to_string(m_options.colors));
    m_simplifyInput->setString(std::to_string(m_options.simplify));
    m_filling = false;
}

void ImportPopup::pick() {
    if (m_picker.isPending()) return;
    file::FilePickOptions options;
    file::FilePickOptions::Filter filter;
    filter.description = "Images, GIFs and videos";
    for (auto kind : {"*.gif", "*.png", "*.jpg", "*.jpeg", "*.bmp", "*.webp", "*.mp4", "*.webm", "*.mov", "*.m4v", "*.mkv"}) filter.files.insert(kind);
    options.filters.push_back(std::move(filter));
    m_picker.spawn(file::pick(file::PickMode::OpenFile, std::move(options)), [this](file::PickResult picked) {
        if (!picked) return setStatus(picked.unwrapErr(), {255, 120, 120});
        auto path = std::move(picked).unwrap();
        if (!path) return;  // cancelled
        // The new file replaces whatever is still being read or converted.
        for (auto const& work : {m_reading, m_working}) {
            if (work) *work = pix::kStop;
        }
        m_loading = true;
        m_live = nullptr;
        if (m_busy) m_stale = true;
        auto progress = m_reading = startBar("Reading the file");
        int id = ++m_loadID;
        std::thread([this, id, progress, alive = m_alive, wide = path->native()] {
            auto file = std::make_shared<File>();
            file->name = utils::string::wideToUtf8(std::filesystem::path(wide).stem().native());
            file->image = pix::load(wide, file->error, progress.get());
            if (file->error.empty() && *progress < pix::kStop) {
                file->grid = pix::findGrid(file->image);
                file->sprites = pix::findSprites(file->image, file->grid);
                            // Animations are mostly characters, with gaps between arms and legs. In a logo, gaps may be letters.
                file->gaps = file->grid.size > 0 ? pix::gapsInArt(file->image) : pix::gapsInside(file->image);
            }
            queueInMainThread([this, id, alive, file] {
                if (*alive && id == m_loadID) loaded(file);
            });
        }).detach();
    });
}

void ImportPopup::loaded(std::shared_ptr<File> file) {
    m_loading = false;
    auto const& error = file->error;
    if (!error.empty()) {
        if (!m_image || !m_stale) return setStatus(error, {255, 120, 120});
        Notification::create(error, NotificationIcon::Error, 3.f)->show();
        return refresh(0.f);  // back to the file before
    }
    m_file = file;
    m_image = std::shared_ptr<pix::Animation>(file, &file->image);
    if (!m_image->note.empty()) Notification::create(m_image->note, NotificationIcon::Info, 4.f)->show();
    m_result = nullptr;
    m_fresh = m_auto = true;
    m_options.removeBackground = false;  // rarely perfect, so only for those who ask for it
    m_options.clearGaps = file->gaps;
    m_options.pixelArt = file->grid.size > 0;
    m_options.pixelSize = 0;
    m_options.part = {};
    if (m_options.pixelArt && m_image->frames.size() == 1 && file->sprites.size() > 1) {
        Notification::create(fmt::format("Found {} sprites. Use Select part to pick one.", file->sprites.size()), NotificationIcon::Info, 4.f)->show();
    }
    showPage(m_advanced);
    refresh(0.f);
}

void ImportPopup::selectPart() {
    if (!m_image || m_loading) return;
    pix::Grid grid;
    if (m_options.pixelArt) grid = m_options.pixelSize > 0 ? pix::findGrid(*m_image, {}, m_options.pixelSize) : m_file->grid;
    auto popup = SelectPopup::create(m_image, grid, m_file->sprites, m_options.part, [this, alive = m_alive](pix::Area part) {
        if (!*alive || part == m_options.part) return;
        m_options.part = part;
        m_fresh = true;
        changed();
    });
    if (popup) popup->show();
}

void ImportPopup::changed() {
    if (!m_image) return;
    m_stale = true;
    this->unschedule(schedule_selector(ImportPopup::refresh));
    this->scheduleOnce(schedule_selector(ImportPopup::refresh), .4f);
}

void ImportPopup::refresh(float) {
    if (!m_image) return;
    m_stale = true;
    if (m_loading) return;  // loaded() comes back here
    if (m_busy) {
        // The running work has outdated settings. It stops soon and finished() starts over.
        m_again = true;
        if (m_working) *m_working = pix::kStop;
        m_live = nullptr;
        startBar("Working on it");
        return;
    }
    m_busy = true;
    m_again = false;
    auto progress = m_working = startBar("Working on it");
    auto setup = m_options;
    setup.autoLevel = m_auto ? m_level : pix::kManual;
    setup.placed = [fresh = m_fresh, blocks = m_blocks, spread = m_spread](pix::Result const& r) {
        return pix::countObjects(r, fresh ? usualBlocks(r) : blocks, spread);
    };
    setup.live = m_live = std::make_shared<pix::Live>();
    m_liveSeen = 0;
    std::thread([this, progress, alive = m_alive, image = m_image, options = setup] {
        auto result = std::make_shared<pix::Result>(pix::convert(*image, options, progress.get()));
        queueInMainThread([this, alive, result] {
            if (*alive) finished(result);
        });
    }).detach();
}

void ImportPopup::finished(std::shared_ptr<pix::Result> result) {
    m_busy = false;
    if (m_loading) return;
    if (m_again) return refresh(0.f);
    m_stale = false;
    m_result = result->error.empty() ? result : nullptr;
    showPreview();
    if (!m_result) return setStatus(result->error, {255, 120, 120});
    if (m_auto && !m_options.pixelArt) showChosen();
    if (m_fresh) {
        m_fresh = false;
        if (m_logo) m_logo->replay();
        m_blocks = usualBlocks(*m_result);
        if (m_blocksSlider) m_blocksSlider->setValue(m_blocks);
        updateValues();
    }
    showCount();
}

void ImportPopup::showPreview() {
    if (m_preview) m_preview->removeFromParent();
    m_preview = nullptr;
    m_frames.clear();
    m_time = 0;
    this->unschedule(schedule_selector(ImportPopup::play));
    m_hint->setVisible(!m_result);
    if (!m_result) return;
    for (int f = 0; f < static_cast<int>(m_result->pictures.size()); f++) {
        auto const& pixels = m_result->pictures[f];
        std::vector<uint8_t> data(pixels.size() * 4);
        for (size_t i = 0; i < pixels.size(); i++) {
            if (pixels[i] < 0) continue;
            auto const& c = m_result->palette[pixels[i]];
            data[i * 4] = c.r, data[i * 4 + 1] = c.g, data[i * 4 + 2] = c.b, data[i * 4 + 3] = 255;
        }
        int width = m_result->width, height = m_result->height;
        bool const shapes = !m_result->shown.empty();
        if (shapes) {
            // The game expects colors that are multiplied by how solid they are.
            data = m_result->shown[f], width = m_result->shownWidth, height = m_result->shownHeight;
            for (size_t i = 0; i < data.size(); i++) {
                if (i % 4 < 3) data[i] = static_cast<uint8_t>(data[i] * data[i | 3] / 255);
            }
        }
        auto texture = new CCTexture2D();
        CCSize size(static_cast<float>(width), static_cast<float>(height));
        bool ok = texture->initWithData(data.data(), kCCTexture2DPixelFormat_RGBA8888, width, height, size);
        // Large pictures are shown smaller than they are, which looks rough without smoothing.
        if (ok) shapes || std::max(width, height) > 300 ? texture->setAntiAliasTexParameters() : texture->setAliasTexParameters();
        if (ok) m_frames.push_back(texture);
        texture->release();
        if (!ok) break;
    }
    if (m_frames.empty()) return;
    m_preview = CCSprite::createWithTexture(m_frames[0]);
    auto shown = m_preview->getContentSize();
    m_preview->setScale((kPreview - 12.f) / std::max(shown.width, shown.height));
    m_preview->setPosition(kPreviewMiddle);
    m_mainLayer->addChild(m_preview, 1);
    if (m_frames.size() > 1 && m_frames.size() == m_result->delays.size()) this->schedule(schedule_selector(ImportPopup::play));
}

void ImportPopup::showLive() {
    if (!m_live || !m_progress) return;
    float const bar = std::clamp(m_progress->load(), 0.f, 1.f);
    std::vector<uint8_t> data;
    int width = 0, height = 0;
    bool smooth = false;
    {
        std::lock_guard hold(m_live->lock);
        bool const isNew = m_live->version != m_liveSeen;
        int const percent = static_cast<int>(bar * 100);
        if (!isNew && (m_live->order.empty() || percent == m_livePercent)) return;
        if (isNew) m_liveFrom = bar;
        m_liveSeen = m_live->version, m_livePercent = percent;
        data = m_live->part((bar - m_liveFrom) / std::max(.01f, m_live->until - m_liveFrom));
        width = m_live->width, height = m_live->height, smooth = m_live->smooth;
    }
    if (data.empty()) return;
    for (size_t i = 0; i < data.size(); i++) {
        if (i % 4 < 3) data[i] = static_cast<uint8_t>(data[i] * data[i | 3] / 255);
    }
    auto texture = new CCTexture2D();
    CCSize size(static_cast<float>(width), static_cast<float>(height));
    if (texture->initWithData(data.data(), kCCTexture2DPixelFormat_RGBA8888, width, height, size)) {
        smooth || std::max(width, height) > 300 ? texture->setAntiAliasTexParameters() : texture->setAliasTexParameters();
        if (!m_preview) {
            m_preview = CCSprite::createWithTexture(texture);
            m_preview->setPosition(kPreviewMiddle);
            m_mainLayer->addChild(m_preview, 1);
        }
        else {
            this->unschedule(schedule_selector(ImportPopup::play));  // that was the picture before
            m_preview->setTexture(texture);
            // In points, not pixels. With large textures one point is several pixels.
            auto const points = texture->getContentSize();
            m_preview->setTextureRect({0, 0, points.width, points.height});
        }
        auto const shown = m_preview->getContentSize();
        m_preview->setScale((kPreview - 12.f) / std::max(shown.width, shown.height));
        m_hint->setVisible(false);
    }
    texture->release();
}

void ImportPopup::play(float dt) {
    if (!m_preview || !m_result || m_frames.size() != m_result->delays.size()) return;
    int total = std::accumulate(m_result->delays.begin(), m_result->delays.end(), 0);
    m_time = std::fmod(m_time + dt * 1000.f, static_cast<float>(std::max(1, total)));
    size_t f = 0;
    for (float left = m_time; f + 1 < m_frames.size() && left >= m_result->delays[f]; f++) left -= m_result->delays[f];
    if (m_preview->getTexture() != m_frames[f].data()) m_preview->setTexture(m_frames[f]);
}

void ImportPopup::showCount() {
    if (!m_result || m_stale || m_loading) return;
    int count = pix::countObjects(*m_result, m_blocks, m_spread);
    std::string text = fmt::format("{} objects", count);
    if (m_result->pictures.size() > 1) {
        text += fmt::format(", {:.1f} s", std::accumulate(m_result->delays.begin(), m_result->delays.end(), 0) / 1000.f);
    }
    if (m_options.maxObjects && count > m_options.maxObjects) return setStatus(text + " - over your limit", {255, 200, 100});
    if (count > kMany) return setStatus(text + " - may lag, try less detail", {255, 200, 100});
    setStatus(text, {150, 255, 150});
}

std::shared_ptr<std::atomic<float>> ImportPopup::startBar(char const* text) {
    m_barText = text;
    setStatus(m_barText + "... 0%");
    m_progress = std::make_shared<std::atomic<float>>(0.f);
    m_shown = 0;
    m_eta = {};
    m_bar->setVisible(true);
    m_status->setPositionY(62.f);
    this->schedule(schedule_selector(ImportPopup::moveBar));
    moveBar(0);
    return m_progress;
}

void ImportPopup::moveBar(float dt) {
    if (!m_progress) return;
    showLive();
    m_eta.add(std::clamp(m_progress->load(), 0.f, 1.f), dt);
    m_shown += (std::clamp(m_progress->load(), 0.f, 1.f) - m_shown) * std::min(1.f, dt * 8);
    // What it is doing right now, how far it is and how long it takes.
    char const* const step = m_live && m_progress == m_working ? m_live->step.load() : nullptr;
    auto text = fmt::format("{}... {}%", step ? step : m_barText.c_str(), static_cast<int>(m_shown * 100));
    if (auto const time = m_eta.text(); !time.empty()) text += ", " + time;
    if (text != m_status->getString()) {
        m_status->setString(text.c_str());
        m_status->limitLabelWidth(kRight - kLeft + 8.f, .75f, .1f);
    }
    m_barFill->setContentWidth(std::max(kBarHeight, kBarWidth * m_shown) * 10);
    if (!m_barGlint) return;
    m_glintTime = std::fmod(m_glintTime + dt / 1.3f, 1.f);
    m_barGlint->setPositionX(9.f + (kBarWidth - 18.f) * m_glintTime);
    m_barGlint->setOpacity(static_cast<GLubyte>(110 * std::sin(m_glintTime * 3.14159f)));
}

void ImportPopup::setStatus(std::string const& text, ccColor3B color) {
    if (m_progress) {
        m_progress = nullptr;
        this->unschedule(schedule_selector(ImportPopup::moveBar));
        m_bar->setVisible(false);
        m_status->setPositionY(54.f);
    }
    m_status->setString(text.c_str());
    m_status->setColor(color);
    m_status->limitLabelWidth(kRight - kLeft + 8.f, .75f, .1f);
}

void ImportPopup::import() {
    if (!m_image && !m_progress) return pick();
    if (m_progress || m_stale || m_busy) {  // the status line belongs to the bar now
        Notification::create("Almost done, one moment.", NotificationIcon::Info, 1.5f)->show();
        return;
    }
    if (!m_result) return setStatus("Choose another file first.", {255, 200, 100});
    auto count = pix::place(m_ui, *m_result, m_blocks, m_spread);
    if (!count) return setStatus(count.unwrapErr(), {255, 120, 120});
    GalleryPopup::keep(m_file->name, *m_result, m_blocks, m_spread, count.unwrap());
    Notification::create(fmt::format("Placed {} objects", count.unwrap()), NotificationIcon::Success)->show();
    auto done = std::move(m_done);
    this->onClose(nullptr);
    if (done) done();
}

void ImportPopup::openGallery() {
    auto popup = GalleryPopup::create(m_ui, [this, alive = m_alive] {
        if (!*alive) return;
        auto done = std::move(m_done);
        this->onClose(nullptr);
        if (done) done();
    });
    if (popup) popup->show();
}
