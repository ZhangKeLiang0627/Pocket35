#pragma once
// EasyPicker BLE 模拟器的 LVGL 界面（480x320）。
// 只负责显示与 EXIT 按钮，所有数据由 AppEasyPickerBle 填进 UiModel。

#include <lvgl.h>

#include <cstdint>
#include <functional>
#include <string>

namespace EASY_PICKER
{
    struct UiModel
    {
        // header
        bool bleStarted = false;
        bool connected = false;

        std::string pin;
        std::string deviceName;
        std::string mac;
        std::string linkInfo; // "MTU 247  •  20 Hz"
        bool locked = true;

        std::string stateText;
        uint32_t stateColor = 0xF2F4F8;
        std::string stateSub; // "BLOCK: NOT CALIBRATED" 或目标状态
        bool stateSubWarn = false;

        std::string openingText;
        std::string forceText;

        std::string currentText;
        uint32_t currentColor = 0xF2F4F8;
        std::string envText;

        std::string imuLine;
        std::string imuLine2;

        std::string logText;
    };

    class Ui
    {
    public:
        void create(lv_obj_t* parent, std::function<void()> onExit);
        void destroy();
        void update(const UiModel& model);

    private:
        lv_obj_t* root_ = nullptr;
        lv_obj_t* status_ = nullptr;
        lv_obj_t* pin_ = nullptr;
        lv_obj_t* devName_ = nullptr;
        lv_obj_t* mac_ = nullptr;
        lv_obj_t* linkInfo_ = nullptr;
        lv_obj_t* lock_ = nullptr;
        lv_obj_t* stateValue_ = nullptr;
        lv_obj_t* stateSub_ = nullptr;
        lv_obj_t* openingValue_ = nullptr;
        lv_obj_t* openingSub_ = nullptr;
        lv_obj_t* currentValue_ = nullptr;
        lv_obj_t* currentSub_ = nullptr;
        lv_obj_t* imuLine_ = nullptr;
        lv_obj_t* imuLine2_ = nullptr;
        lv_obj_t* log_ = nullptr;

        std::function<void()> onExit_;

        std::string cacheStatus_, cachePin_, cacheDevName_, cacheMac_, cacheLinkInfo_, cacheLock_;
        std::string cacheState_, cacheStateSub_, cacheOpening_, cacheOpeningSub_;
        std::string cacheCurrent_, cacheCurrentSub_, cacheImu_, cacheImu2_, cacheLog_;
        uint32_t cacheStatusColor_ = 0;
        uint32_t cacheLockColor_ = 0;
        uint32_t cacheStateColor_ = 0;
        uint32_t cacheStateSubColor_ = 0;
        uint32_t cacheCurrentColor_ = 0;

        static void exitEventCb(lv_event_t* e);
    };
} // namespace EASY_PICKER