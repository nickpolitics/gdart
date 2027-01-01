#pragma once

#include "Saved.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>

// Everything that was imported before, to place it again without waiting, or to delete it.
class GalleryPopup : public geode::Popup {
public:
    // `done` runs after something was placed.
    static GalleryPopup* create(EditorUI* ui, geode::Function<void()> done);
    // Keeps a finished import, unless that is turned off in the settings.
    static void keep(std::string name, pix::Result const& result, float blocks, bool spread, int objects);

protected:
    bool init(EditorUI* ui, geode::Function<void()> done);
    void showPage(int page);
    cocos2d::CCNode* makeCard(std::optional<pix::Saved> const& import);
    void choose(int card);  // -1: none
    void placeChosen();
    void deleteChosen();

    EditorUI* m_ui = nullptr;
    geode::Function<void()> m_done;
    std::vector<std::filesystem::path> m_files;
    std::vector<std::optional<pix::Saved>> m_shown;  // on this page. Nothing where a file is damaged.
    std::vector<geode::NineSlice*> m_backs;
    int m_page = 0, m_chosen = -1;
    cocos2d::CCMenu* m_cards = nullptr;
    cocos2d::CCLabelBMFont *m_info = nullptr, *m_pageText = nullptr, *m_empty = nullptr;
    cocos2d::CCNode *m_placeButton = nullptr, *m_deleteButton = nullptr, *m_before = nullptr, *m_after = nullptr;
};
