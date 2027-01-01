#include "ResizeBar.hpp"
#include "Place.hpp"

#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace {
    constexpr float kWidth = 300.f, kHeight = 32.f;
    constexpr float kLargest = 220.f;  // the game hides larger objects too early at the edge of the screen
    constexpr float kSeam = 0.002f;    // keeps the tiny overlap that hides hairlines

    bool isArt(GameObject* object) {
        return std::ranges::contains(pix::kShapes, object->m_objectID) && object->m_isNoTouch;
    }
}

bool ResizeBar::canResize(EditorUI* ui) {
    // Dense art lies apart in the editor and is put together by Move triggers with fixed ways. Another size would break that,
    // also if only the art is selected and its triggers are not.
    auto const scattered = pix::scatterGroups(ui->m_editorLayer);
    int count = 0;
    for (auto object : CCArrayExt<GameObject*>(ui->m_selectedObjects)) {
        if (object->m_objectID == pix::kMoveTrigger) return false;
        if (!isArt(object)) continue;
        if (pix::isScattered(object, scattered)) return false;
        count++;
    }
    return count > 1;
}

void ResizeBar::show(EditorUI* ui) {
    if (auto old = ui->getChildByID("resize-bar"_spr)) old->removeFromParent();
    if (!canResize(ui)) return;
    auto bar = new ResizeBar();
    if (bar->init(ui)) {
        bar->autorelease();
        ui->addChild(bar, 100);
        return;
    }
    delete bar;
}

bool ResizeBar::init(EditorUI* ui) {
    if (!CCLayer::init()) return false;
    m_ui = ui;
    m_selected = ui->m_selectedObjects->count();
    m_objects = CCArray::create();
    for (auto object : CCArrayExt<GameObject*>(ui->m_selectedObjects)) {
        if (isArt(object)) m_objects->addObject(object);
    }

    float x1 = 1e9f, y1 = 1e9f, x2 = -1e9f, y2 = -1e9f, largest = 1;
    auto start = static_cast<GameObject*>(m_objects->objectAtIndex(0))->getRealPosition();
    for (auto object : CCArrayExt<GameObject*>(m_objects.data())) {
        auto offset = object->getRealPosition() - start;
        float w = object->m_customScaleX * 30.f, h = object->m_customScaleY * 30.f;
        m_pieces.push_back({object, offset, object->m_customScaleX, object->m_customScaleY});
        x1 = std::min(x1, offset.x - w / 2), x2 = std::max(x2, offset.x + w / 2);
        y1 = std::min(y1, offset.y - h / 2), y2 = std::max(y2, offset.y + h / 2);
        largest = std::max({largest, w, h});
    }
    m_middle = ccp((x1 + x2) / 2, (y1 + y2) / 2);
    m_blocks = std::max(x2 - x1, y2 - y1) / 30.f;
    if (!(m_blocks > 0.01f)) return false;

    this->setID("resize-bar"_spr);
    this->ignoreAnchorPointForPosition(false);
    this->setContentSize({kWidth, kHeight});
    this->setPosition(CCDirector::get()->getWinSize().width / 2, ui->m_toolbarHeight + kHeight / 2 + 6.f);

    auto back = NineSlice::create("square02b_001.png");
    back->setContentSize({kWidth, kHeight});
    back->setScale(1.f);
    back->setColor({0, 0, 0});
    back->setOpacity(170);
    back->setPosition(kWidth / 2, kHeight / 2);
    this->addChild(back, -1);

    m_label = CCLabelBMFont::create("", "bigFont.fnt");
    m_label->setAnchorPoint({0.f, .5f});
    m_label->setPosition(12.f, kHeight / 2);
    this->addChild(m_label);

    auto slider = SliderNode::create([this](SliderNode*, float blocks) { m_wanted = blocks / m_blocks; });
    slider->setContentSize({150.f, 10.f});
    slider->setScale(.85f);
    slider->setPosition(168.f, kHeight / 2);
    slider->setMin(std::min(1.f, m_blocks / 2));
    slider->setMax(m_blocks * std::clamp(kLargest / largest, 1.f, 3.f));
    slider->setValue(m_blocks);
    this->addChild(slider);

    auto menu = CCMenu::create();
    menu->setPosition(0.f, 0.f);
    auto done = CCMenuItemExt::createSpriteExtra(
        ButtonSprite::create("Done", "goldFont.fnt", "GJ_button_01.png", .8f), [this](CCMenuItemSpriteExtra*) { m_finished = true; }
    );
    done->getNormalImage()->setScale(.55f);
    done->setPosition(kWidth - 32.f, kHeight / 2);
    menu->addChild(done);
    this->addChild(menu);

    m_wanted = 1;
    this->resize(m_blocks);
    this->setTouchEnabled(true);
    this->scheduleUpdate();
    return true;
}

// Also shows the size. The middle stays where it is, wherever the art has been moved to by now.
void ResizeBar::resize(float blocks) {
    m_label->setString(fmt::format("Size {:.1f}", blocks).c_str());
    m_label->limitLabelWidth(76.f, .4f, .1f);
    float factor = blocks / m_blocks;
    if (std::abs(factor - m_factor) < 1e-4f) return;
    if (!m_undoable) {
        m_undoable = true;
        m_ui->m_editorLayer->addToUndoList(UndoObject::createWithTransformObjects(m_objects, UndoCommand::Transform), false);
    }
    auto middle = m_pieces[0].object->getRealPosition() + m_middle * m_factor;
    for (auto const& piece : m_pieces) {
        auto target = middle + (piece.offset - m_middle) * factor;
        m_ui->moveObject(piece.object, target - piece.object->getRealPosition());
        auto scaled = [&](float scale) { return std::ceil(((scale - kSeam) * factor + kSeam) * 1000.f) / 1000.f; };
        piece.object->updateCustomScaleX(scaled(piece.scaleX));
        piece.object->updateCustomScaleY(scaled(piece.scaleY));
    }
    m_factor = factor;
}

void ResizeBar::update(float) {
    // Deselecting, deleting or undoing ends it, so it never touches objects that are gone.
    if (m_finished || m_ui->m_selectedObjects->count() != m_selected) return this->removeFromParent();
    bool building = m_ui->m_editorLayer->m_playbackMode == PlaybackMode::Not;
    this->setVisible(building);
    if (building) this->resize(m_wanted * m_blocks);
}

// Clicks on the bar must not build something behind it.
bool ResizeBar::ccTouchBegan(CCTouch* touch, CCEvent*) {
    auto point = this->convertToNodeSpace(touch->getLocation());
    return this->isVisible() && CCRect(0.f, 0.f, kWidth, kHeight).containsPoint(point);
}

void ResizeBar::registerWithTouchDispatcher() {
    CCTouchDispatcher::get()->addTargetedDelegate(this, kCCMenuHandlerPriority + 1, true);
}
