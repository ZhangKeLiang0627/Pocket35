#include "easypicker_ui.h"

namespace EASY_PICKER
{
    namespace
    {
        constexpr uint32_t kBg = 0x101216;
        constexpr uint32_t kHeader = 0x1B1F27;
        constexpr uint32_t kText = 0xF2F4F8;
        constexpr uint32_t kMuted = 0x8A8F98;
        constexpr uint32_t kPanel = 0x181C23;
        constexpr uint32_t kAmber = 0xF59E0B;
        constexpr uint32_t kGreen = 0x35C759;
        constexpr uint32_t kDarkOnAmber = 0x1B1206;

        constexpr int kScreenW = 480;
        constexpr int kScreenH = 320;

        lv_obj_t* makeBox(lv_obj_t* parent, int x, int y, int w, int h, uint32_t bg, int radius)
        {
            lv_obj_t* box = lv_obj_create(parent);
            lv_obj_remove_style_all(box);
            lv_obj_set_pos(box, x, y);
            lv_obj_set_size(box, w, h);
            lv_obj_set_style_bg_color(box, lv_color_hex(bg), 0);
            lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(box, radius, 0);
            lv_obj_set_style_clip_corner(box, true, 0);
            lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
            return box;
        }

        lv_obj_t* makeLabel(lv_obj_t* parent, const lv_font_t* font, uint32_t color, int x, int y, int w,
                            lv_label_long_mode_t longMode, lv_text_align_t align = LV_TEXT_ALIGN_LEFT)
        {
            lv_obj_t* label = lv_label_create(parent);
            lv_obj_set_pos(label, x, y);
            lv_obj_set_width(label, w);
            lv_obj_set_style_text_font(label, font, 0);
            lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
            lv_obj_set_style_text_align(label, align, 0);
            lv_label_set_long_mode(label, longMode);
            lv_label_set_text(label, "");
            return label;
        }

        // 只有内容变化时才刷新，避免 LVGL 每 100ms 无意义重绘
        void applyText(lv_obj_t* label, std::string& cache, const std::string& text)
        {
            if (text == cache) return;
            cache = text;
            lv_label_set_text(label, cache.c_str());
        }

        void applyColor(lv_obj_t* label, uint32_t& cache, uint32_t color)
        {
            if (color == cache) return;
            cache = color;
            lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
        }

        struct StatCard
        {
            lv_obj_t* value = nullptr;
            lv_obj_t* sub = nullptr;
        };

        StatCard makeStatCard(lv_obj_t* root, int x, const char* title)
        {
            lv_obj_t* card = makeBox(root, x, 146, 146, 74, kPanel, 12);
            lv_obj_t* head = makeLabel(card, &lv_font_montserrat_12, kMuted, 10, 6, 126, LV_LABEL_LONG_MODE_CLIP);
            lv_label_set_text(head, title);
            StatCard stat;
            stat.value = makeLabel(card, &lv_font_montserrat_20, kText, 10, 22, 126, LV_LABEL_LONG_MODE_DOTS);
            stat.sub = makeLabel(card, &lv_font_montserrat_12, kMuted, 10, 48, 126, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
            return stat;
        }
    } // namespace

    void Ui::exitEventCb(lv_event_t* e)
    {
        auto* self = static_cast<Ui*>(lv_event_get_user_data(e));
        if (self != nullptr && self->onExit_) self->onExit_();
    }

    void Ui::create(lv_obj_t* parent, std::function<void()> onExit)
    {
        onExit_ = std::move(onExit);
        cacheStatus_.clear();
        cachePin_.clear();
        cacheDevName_.clear();
        cacheMac_.clear();
        cacheLinkInfo_.clear();
        cacheLock_.clear();
        cacheState_.clear();
        cacheStateSub_.clear();
        cacheOpening_.clear();
        cacheOpeningSub_.clear();
        cacheCurrent_.clear();
        cacheCurrentSub_.clear();
        cacheImu_.clear();
        cacheImu2_.clear();
        cacheLog_.clear();
        cacheStatusColor_ = cacheLockColor_ = cacheStateColor_ = cacheStateSubColor_ = cacheCurrentColor_ = 0;

        root_ = lv_obj_create(parent);
        lv_obj_remove_style_all(root_);
        lv_obj_set_pos(root_, 0, 0);
        lv_obj_set_size(root_, kScreenW, kScreenH);
        lv_obj_set_style_bg_color(root_, lv_color_hex(kBg), 0);
        lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);

        // ---- header ----
        lv_obj_t* header = makeBox(root_, 0, 0, kScreenW, 34, kHeader, 0);
        lv_obj_t* title = makeLabel(header, &lv_font_montserrat_14, kAmber, 12, 8, 180, LV_LABEL_LONG_MODE_CLIP);
        lv_label_set_text(title, "EASY PICKER");
        status_ = makeLabel(header, &lv_font_montserrat_12, kAmber, 268, 10, 200, LV_LABEL_LONG_MODE_CLIP,
                            LV_TEXT_ALIGN_RIGHT);

        // ---- PIN card ----
        lv_obj_t* pinCard = makeBox(root_, 12, 40, 200, 100, kPanel, 14);
        lv_obj_t* pinHead = makeLabel(pinCard, &lv_font_montserrat_12, kMuted, 12, 8, 176, LV_LABEL_LONG_MODE_CLIP);
        lv_label_set_text(pinHead, "BLE PIN");
        pin_ = makeLabel(pinCard, &lv_font_montserrat_36, kText, 12, 20, 176, LV_LABEL_LONG_MODE_CLIP,
                         LV_TEXT_ALIGN_CENTER);
        lv_obj_t* pinHint =
            makeLabel(pinCard, &lv_font_montserrat_12, kMuted, 12, 76, 176, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
        lv_label_set_text(pinHint, "Unlock in EasyPicker Twin");

        // ---- device card ----
        lv_obj_t* devCard = makeBox(root_, 220, 40, 248, 100, kPanel, 14);
        lv_obj_t* devHead = makeLabel(devCard, &lv_font_montserrat_12, kMuted, 14, 8, 220, LV_LABEL_LONG_MODE_CLIP);
        lv_label_set_text(devHead, "DEVICE");
        // 设备名完整显示；超出宽度时循环滚动，不再截断成省略号
        devName_ = makeLabel(devCard, &lv_font_montserrat_16, kText, 14, 26, 220, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        mac_ = makeLabel(devCard, &lv_font_montserrat_12, kMuted, 14, 48, 220, LV_LABEL_LONG_MODE_CLIP);
        linkInfo_ = makeLabel(devCard, &lv_font_montserrat_12, kMuted, 14, 66, 130, LV_LABEL_LONG_MODE_CLIP);
        lock_ = makeLabel(devCard, &lv_font_montserrat_12, kAmber, 134, 66, 100, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);

        // ---- stat cards ----
        StatCard stateCard = makeStatCard(root_, 12, "STATE");
        stateValue_ = stateCard.value;
        stateSub_ = stateCard.sub;
        StatCard openingCard = makeStatCard(root_, 167, "OPENING");
        openingValue_ = openingCard.value;
        openingSub_ = openingCard.sub;
        StatCard currentCard = makeStatCard(root_, 322, "CURRENT");
        currentValue_ = currentCard.value;
        currentSub_ = currentCard.sub;

        // ---- IMU card ----
        lv_obj_t* imuCard = makeBox(root_, 12, 226, 456, 50, kPanel, 12);
        lv_obj_t* imuHead = makeLabel(imuCard, &lv_font_montserrat_12, kAmber, 12, 8, 30, LV_LABEL_LONG_MODE_CLIP);
        lv_label_set_text(imuHead, "IMU");
        imuLine_ = makeLabel(imuCard, &lv_font_montserrat_14, kText, 46, 5, 398, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        imuLine2_ = makeLabel(imuCard, &lv_font_montserrat_12, kMuted, 46, 26, 398, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);

        // ---- bottom: log + EXIT ----
        log_ = makeLabel(root_, &lv_font_montserrat_12, kMuted, 12, 290, 372, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        lv_obj_t* exitBtn = lv_button_create(root_);
        lv_obj_set_pos(exitBtn, 392, 282);
        lv_obj_set_size(exitBtn, 76, 32);
        lv_obj_set_style_bg_color(exitBtn, lv_color_hex(kAmber), 0);
        lv_obj_set_style_bg_opa(exitBtn, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(exitBtn, 10, 0);
        lv_obj_set_style_shadow_width(exitBtn, 0, 0);
        lv_obj_set_style_border_width(exitBtn, 0, 0);
        lv_obj_set_style_pad_all(exitBtn, 0, 0);
        lv_obj_t* exitLabel = lv_label_create(exitBtn);
        lv_obj_set_style_text_font(exitLabel, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(exitLabel, lv_color_hex(kDarkOnAmber), 0);
        lv_label_set_text(exitLabel, "EXIT");
        lv_obj_center(exitLabel);
        lv_obj_add_event_cb(exitBtn, &Ui::exitEventCb, LV_EVENT_CLICKED, this);
    }

    void Ui::destroy()
    {
        if (root_ != nullptr)
        {
            lv_obj_delete(root_);
            root_ = nullptr;
        }
        onExit_ = nullptr;
    }

    void Ui::update(const UiModel& m)
    {
        if (root_ == nullptr) return;

        // header
        applyText(status_, cacheStatus_, !m.bleStarted ? "BLE OFF" : (m.connected ? "CONNECTED" : "ADVERTISING"));
        applyColor(status_, cacheStatusColor_, !m.bleStarted ? kMuted : (m.connected ? kGreen : kAmber));

        // PIN + device
        applyText(pin_, cachePin_, m.pin);
        applyText(devName_, cacheDevName_, m.deviceName);
        applyText(mac_, cacheMac_, m.mac);
        applyText(linkInfo_, cacheLinkInfo_, m.linkInfo);
        applyText(lock_, cacheLock_, m.locked ? "LOCKED" : "UNLOCKED");
        applyColor(lock_, cacheLockColor_, m.locked ? kAmber : kGreen);

        // stat cards
        applyText(stateValue_, cacheState_, m.stateText);
        applyColor(stateValue_, cacheStateColor_, m.stateColor);
        applyText(stateSub_, cacheStateSub_, m.stateSub);
        applyColor(stateSub_, cacheStateSubColor_, m.stateSubWarn ? kAmber : kMuted);

        applyText(openingValue_, cacheOpening_, m.openingText);
        applyText(openingSub_, cacheOpeningSub_, m.forceText);

        applyText(currentValue_, cacheCurrent_, m.currentText);
        applyColor(currentValue_, cacheCurrentColor_, m.currentColor);
        applyText(currentSub_, cacheCurrentSub_, m.envText);

        // IMU + log
        applyText(imuLine_, cacheImu_, m.imuLine);
        applyText(imuLine2_, cacheImu2_, m.imuLine2);
        applyText(log_, cacheLog_, m.logText);
    }
} // namespace EASY_PICKER