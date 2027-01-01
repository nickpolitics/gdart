#pragma once

#include "Converter.hpp"
#include "Eta.hpp"
#include "Logo.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/SliderNode.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

#include <atomic>
#include <memory>

class ImportPopup : public geode::Popup {
public:
    // `done` runs when the editor should take over: after an import, or to resize the selected art.
    static ImportPopup* create(EditorUI* ui, geode::Function<void()> done);
    ~ImportPopup() override;

protected:
    bool init(EditorUI* ui, geode::Function<void()> done);

    // Without a file there is only the button to choose one. With it, the picture moves left and the settings appear.
    void arrange();
    // The right half is either the simple page or the advanced one.
    void showPage(bool advanced);
    void addText(char const* text, float y);
    cocos2d::CCLabelBMFont* addValue(float y);
    geode::SliderNode* addSlider(float y, float least, float most, float step, float value, geode::SliderNode::SliderCallback moved);
    geode::TextInput* addNumber(char const* label, char const* empty, int least, int most, float y, int& value);
    CCMenuItemToggler* addToggle(char const* label, float y, bool& value);
    void updateValues();   // the words next to the sliders
    void addPixelSize(float y);
    void showChosen();     // what auto mode picked, in the advanced fields

    void pick();
    // What is found out about a file while it is read.
    struct File {
        pix::Animation image;
        std::string error, name;
        pix::Grid grid;                  // only for pixel art
        std::vector<pix::Area> sprites;  // each on its own
        bool gaps = false;
    };
    void loaded(std::shared_ptr<File> file);
    void selectPart();
    void changed();        // settings changed: convert again after a short pause
    void refresh(float);   // starts a conversion in the background
    void finished(std::shared_ptr<pix::Result> result);
    void showPreview();
    void showLive();       // the picture so far, while it is being made
    void play(float dt);   // runs the animation in the preview
    void showCount();
    // Follows work in the background until setStatus() says something else.
    std::shared_ptr<std::atomic<float>> startBar(char const* text);
    void moveBar(float dt);
    void setStatus(std::string const& text, cocos2d::ccColor3B color = {200, 200, 200});
    void import();
    void openGallery();

    EditorUI* m_ui = nullptr;
    geode::Function<void()> m_done;
    pix::Options m_options;
    float m_blocks = 8, m_level = 6;
    bool m_auto = true, m_advanced = false, m_filling = false, m_spread = true;
    cocos2d::CCNode* m_page = nullptr;
    cocos2d::CCMenu* m_pageMenu = nullptr;
    // Only there while their page is open.
    cocos2d::CCLabelBMFont *m_levelText = nullptr, *m_blocksText = nullptr;
    geode::SliderNode* m_blocksSlider = nullptr;
    CCMenuItemToggler* m_autoToggle = nullptr;
    geode::TextInput *m_detailInput = nullptr, *m_colorsInput = nullptr, *m_simplifyInput = nullptr;
    ButtonSprite* m_pageSprite = nullptr;
    Logo* m_logo = nullptr;

    std::shared_ptr<File> m_file;
    std::shared_ptr<pix::Animation> m_image;  // the one in m_file
    CCNode *m_partButton = nullptr, *m_chooseButton = nullptr, *m_importButton = nullptr, *m_resizeButton = nullptr, *m_galleryButton = nullptr;
    CCNode* m_panel = nullptr;  // behind the settings
    std::shared_ptr<pix::Result> m_result;
    // Background work reports back on the main thread and checks this first.
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    bool m_busy = false, m_again = false, m_stale = false, m_fresh = false, m_loading = false;
    int m_loadID = 0;
    geode::async::TaskHolder<geode::utils::file::PickResult> m_picker;
    cocos2d::CCNode* m_frame = nullptr;
    cocos2d::CCNode* m_hint = nullptr;
    cocos2d::CCSprite* m_preview = nullptr;
    std::vector<geode::Ref<cocos2d::CCTexture2D>> m_frames;
    float m_time = 0;
    cocos2d::CCLabelBMFont* m_status = nullptr;
    cocos2d::CCNode* m_bar = nullptr;
    geode::NineSlice* m_barFill = nullptr;
    cocos2d::CCSprite* m_barGlint = nullptr;
    std::shared_ptr<std::atomic<float>> m_progress;  // shared with the thread that does the work
    std::shared_ptr<std::atomic<float>> m_reading, m_working;  // to stop what is not needed anymore
    std::shared_ptr<pix::Live> m_live;  // filled by the thread that converts
    int m_liveSeen = 0, m_livePercent = 0;
    float m_liveFrom = 0;
    std::string m_barText;
    pix::Eta m_eta;
    float m_shown = 0, m_glintTime = 0;
};
