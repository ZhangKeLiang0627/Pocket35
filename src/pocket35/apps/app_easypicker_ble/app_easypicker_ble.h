#pragma once
#include <mooncake.h>
#include "easypicker_sim.h"
#include "../assets/icons/icons.h"

namespace MOONCAKE::APPS
{
    class AppEasyPickerBle : public mooncake::AppAbility
    {
    private:
        struct TouchState_t
        {
            bool wasPressed = false;
            bool insideExit = false;
        };

        EASY_PICKER::Sim sim_;
        TouchState_t touchState;
        uint32_t bootMs_ = 0;
        uint32_t lastRenderMs_ = 0;
        uint32_t lastImuMs_ = 0;
        uint32_t nextStatusMs_ = 0;
        uint32_t nextAttMs_ = 0;
        uint32_t nextLedMs_ = 0;
        uint32_t nextSyncMs_ = 0;
        uint32_t nextAdvRetryMs_ = 0;
        bool bleStarted_ = false;
        bool dirty_ = true;

        // 日志条（最近一条指令与回复）
        std::string lastCmd_;
        std::string lastReply_;

        std::string advName_;
        std::string macStr_;

        void setupIdentity();
        void handleTouch();
        bool isInsideExit(int16_t x, int16_t y) const;
        void pollBle(uint32_t now);
        void pumpTelemetry(uint32_t now);
        void feedImu(uint32_t now);
        void sendReplyLine(const std::string& line);
        void render();

    public:
        void onCreate() override;
        void onOpen() override;
        void onRunning() override;
        void onSleeping() override;
        void onClose() override;
    };
} // namespace MOONCAKE::APPS