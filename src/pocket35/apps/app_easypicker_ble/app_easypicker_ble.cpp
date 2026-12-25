#include "app_easypicker_ble.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "easypicker_ble.h"
#include "hal/hal.h"
#include "apps/assets/fonts/fonts.h"
#include "apps/assets/theme/theme.h"

#ifdef ESP_PLATFORM
#include <Esp.h>
#endif

using namespace MOONCAKE::APPS;
using namespace EASY_PICKER;

namespace
{
    constexpr uint32_t kColorBackground = 0x101216;
    constexpr uint32_t kColorHeader = 0x1B1F27;
    constexpr uint32_t kColorText = 0xF2F4F8;
    constexpr uint32_t kColorMuted = 0x8A8F98;
    constexpr uint32_t kColorPanel = 0x181C23;
    constexpr uint32_t kColorLine = 0x262B36;
    constexpr uint32_t kColorAmber = 0xF59E0B;
    constexpr uint32_t kColorGreen = 0x35C759;
    constexpr uint32_t kColorBlue = 0x3D9BFF;
    constexpr uint32_t kColorOrange = 0xFF8C24;
    constexpr uint32_t kColorRed = 0xFF453A;

    constexpr int kHeaderHeight = 36;

    constexpr int kPinX = 14, kPinY = 46, kPinW = 244, kPinH = 120;
    constexpr int kDevX = 268, kDevY = 46, kDevW = 198, kDevH = 120;

    constexpr int kStatY = 176, kStatW = 144, kStatH = 60, kStatGap = 10;
    constexpr int kStatX[3] = {14, 14 + kStatW + kStatGap, 14 + 2 * (kStatW + kStatGap)};

    constexpr int kExitTop = 266;
    constexpr int kExitHeight = 42;
    constexpr int kExitWidth = 200;
    constexpr int kExitLeft = (480 - kExitWidth) / 2;

    constexpr int kLedFrameLen = 5 + kLedCount * 3;

    std::string fitText(lgfx::LGFX_Sprite* canvas, const std::string& text, int maxWidth)
    {
        if (canvas->textWidth(text.c_str()) <= maxWidth) return text;
        std::string out = text;
        while (out.size() > 1 && canvas->textWidth((out + "…").c_str()) > maxWidth)
        {
            out.pop_back();
        }
        return out + "…";
    }

    uint32_t stateColor(int state, int block)
    {
        if (block != 0) return kColorAmber;
        switch (state)
        {
            case 1: return kColorGreen;
            case 2:
            case 5: return kColorBlue;
            case 3:
            case 4: return kColorOrange;
            case 6: return kColorRed;
            default: return kColorMuted;
        }
    }
} // namespace

void AppEasyPickerBle::onCreate()
{
    setAppInfo().name = "EasyPicker";
    setAppInfo().icon = (void*)image_data_icon_app_easypicker_ble;
    setAppInfo().userData = (void*)(uintptr_t)THEME::kAppEasyPickerTheme;
}

void AppEasyPickerBle::setupIdentity()
{
#ifdef ESP_PLATFORM
    const uint64_t chip = ESP.getEfuseMac();
    uint8_t b[6];
    for (int i = 0; i < 6; i++) b[i] = static_cast<uint8_t>((chip >> (8 * i)) & 0xFF);
    char mac[24];
    std::snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", b[5], b[4], b[3], b[2], b[1], b[0]);
    macStr_ = mac;
    char name[32];
    std::snprintf(name, sizeof(name), "EasyPicker-%02X%02X%02X", b[2], b[1], b[0]);
    advName_ = name;
#else
    macStr_ = "AA:BB:CC:00:01:23";
    advName_ = "EasyPicker-000123";
#endif
}

void AppEasyPickerBle::onOpen()
{
    touchState = TouchState_t();
    bootMs_ = HAL::Millis();
    lastRenderMs_ = 0;
    lastImuMs_ = 0;
    nextStatusMs_ = nextAttMs_ = nextLedMs_ = nextSyncMs_ = 0;
    nextAdvRetryMs_ = 0;
    lastCmd_.clear();
    lastReply_.clear();
    dirty_ = true;

    setupIdentity();

    SimConfig cfg;
    cfg.advName = advName_;
    cfg.mac = macStr_;
    cfg.pin = kDefaultPin;
    cfg.node = 1;
    cfg.imuPresent = HAL::GetImuData().present;
    sim_.begin(cfg, bootMs_);

    const std::string info = "name=" + advName_ + " mac=" + macStr_;
    bleStarted_ = BlePeripheral::instance().start(advName_, info);

    render();
    HAL::CanvasUpdate();
}

void AppEasyPickerBle::onRunning()
{
    const uint32_t now = HAL::Millis();

    handleTouch();
    pollBle(now);
    feedImu(now);
    pumpTelemetry(now);

    if (now - lastRenderMs_ >= 100 || dirty_)
    {
        lastRenderMs_ = now;
        dirty_ = false;
        render();
        HAL::CanvasUpdate();
    }
}

void AppEasyPickerBle::onSleeping() {}

void AppEasyPickerBle::onClose()
{
    BlePeripheral::instance().stop();
    sim_.onBleDisconnected(HAL::Millis());
    bleStarted_ = false;
}

bool AppEasyPickerBle::isInsideExit(int16_t x, int16_t y) const
{
    return x >= kExitLeft && x <= kExitLeft + kExitWidth && y >= kExitTop && y <= kExitTop + kExitHeight;
}

void AppEasyPickerBle::handleTouch()
{
    auto& touch = HAL::GetTouchPoint();

    if (touch.isPressed && !touchState.wasPressed)
    {
        touchState.insideExit = isInsideExit(touch.x, touch.y);
    }
    else if (!touch.isPressed && touchState.wasPressed)
    {
        if (touchState.insideExit && isInsideExit(touch.x, touch.y))
        {
            close();
        }
        touchState.insideExit = false;
    }

    touchState.wasPressed = touch.isPressed;
}

void AppEasyPickerBle::sendReplyLine(const std::string& line)
{
    lastReply_ = line;
    BlePeripheral::instance().sendReply(line);
    dirty_ = true;
}

void AppEasyPickerBle::pollBle(uint32_t now)
{
    auto& ble = BlePeripheral::instance();

    const int link = ble.takeLinkEvents();
    if (link & 1)
    {
        sim_.onBleConnected(now);
        nextStatusMs_ = nextAttMs_ = nextLedMs_ = nextSyncMs_ = now;
        dirty_ = true;
    }
    if (link & 2)
    {
        sim_.onBleDisconnected(now);
        lastCmd_.clear();
        dirty_ = true;
    }
    (void)ble.takeSubscribeEvents();

    std::string line;
    int processed = 0;
    while (ble.popCommand(line) && processed < 8)
    {
        processed++;
        lastCmd_ = line;
        auto replies = sim_.handleCommand(line, now);
        for (const auto& r : replies)
        {
            sendReplyLine(r);
        }
        dirty_ = true;
    }

    auto asyncLines = sim_.tick(now);
    for (const auto& l : asyncLines)
    {
        sendReplyLine(l);
    }

    // 断开后恢复广播（限频重试，避免在 NimBLE 拆链过程中空转）
    if (bleStarted_ && !ble.isConnected() && !ble.isAdvertising() &&
        static_cast<int32_t>(now - nextAdvRetryMs_) >= 0)
    {
        ble.resumeAdvertising();
        nextAdvRetryMs_ = now + 300;
        dirty_ = true;
    }
}

void AppEasyPickerBle::feedImu(uint32_t now)
{
    if (now - lastImuMs_ < 20) return;
    lastImuMs_ = now;

    HAL::ImuUpdate();
    auto& imu = HAL::GetImuData();
    if (imu.present)
    {
        sim_.setAttitude(imu.roll, imu.pitch, imu.yaw, imu.gyroX, imu.gyroY, imu.gyroZ,
                         imu.accelX, imu.accelY, imu.accelZ, imu.temperature);
    }
    else
    {
        // 无 IMU 时给一个缓慢摆动，上位机姿态面板保持有数据
        const float t = (now - bootMs_) * 0.001f;
        sim_.setAttitude(6.0f * std::sin(t * 0.9f), 4.0f * std::sin(t * 0.6f), 12.0f * std::sin(t * 0.25f),
                         3.0f * std::cos(t * 0.9f), 2.0f * std::cos(t * 0.6f), 1.0f * std::cos(t * 0.25f),
                         0.0f, 0.0f, 9.8f, sim_.tempC());
    }
}

void AppEasyPickerBle::pumpTelemetry(uint32_t now)
{
    auto& ble = BlePeripheral::instance();
    const int hz = sim_.streamHz();
    if (hz <= 0 || !ble.isConnected() || !bleStarted_) return;

    const uint32_t period = 1000u / static_cast<uint32_t>(hz);
    if (static_cast<int32_t>(now - nextStatusMs_) >= 0)
    {
        uint8_t frame[18];
        const size_t n = sim_.buildStatusFrame(frame, now);
        ble.sendTelemetry(frame, n);
        nextStatusMs_ = now + period;
    }
    if (static_cast<int32_t>(now - nextAttMs_) >= 0)
    {
        uint8_t frame[18];
        const size_t n = sim_.buildAttitudeFrame(frame);
        ble.sendTelemetry(frame, n);
        nextAttMs_ = now + period;
    }
    if (static_cast<int32_t>(now - nextSyncMs_) >= 0)
    {
        uint8_t frame[8];
        const size_t n = sim_.buildSyncFrame(frame, now);
        ble.sendTelemetry(frame, n);
        nextSyncMs_ = now + 1000;
    }

    const int ledHz = hz < 20 ? hz : 20;
    const uint32_t ledPeriod = 1000u / static_cast<uint32_t>(ledHz);
    if (static_cast<int32_t>(now - nextLedMs_) >= 0)
    {
        if (ble.mtu() >= kLedFrameLen + 3)
        {
            uint8_t frame[kLedFrameLen];
            const size_t n = sim_.buildLedFrame(frame, now);
            ble.sendTelemetry(frame, n);
        }
        nextLedMs_ = now + ledPeriod;
    }
}

void AppEasyPickerBle::render()
{
    auto* canvas = HAL::GetCanvas();
    auto& ble = BlePeripheral::instance();

    canvas->fillScreen(kColorBackground);
    canvas->fillRect(0, 0, canvas->width(), kHeaderHeight, kColorHeader);

    // ---- header ----
    canvas->setTextSize(1);
    canvas->setFont(&fonts::DejaVu18);
    canvas->setTextDatum(middle_left);
    canvas->setTextColor(kColorAmber, kColorHeader);
    canvas->drawString("EASY PICKER", 16, kHeaderHeight / 2);

    canvas->setTextDatum(middle_right);
    if (!bleStarted_)
    {
        canvas->setTextColor(kColorMuted, kColorHeader);
        canvas->drawString("BLE OFF", canvas->width() - 16, kHeaderHeight / 2);
    }
    else if (ble.isConnected())
    {
        canvas->setTextColor(kColorGreen, kColorHeader);
        canvas->drawString("CONNECTED", canvas->width() - 16, kHeaderHeight / 2);
    }
    else
    {
        canvas->setTextColor(kColorAmber, kColorHeader);
        canvas->drawString("ADVERTISING", canvas->width() - 16, kHeaderHeight / 2);
    }

    // ---- PIN panel ----
    canvas->fillSmoothRoundRect(kPinX, kPinY, kPinW, kPinH, 14, kColorPanel);
    canvas->setFont(&fonts::DejaVu12);
    canvas->setTextDatum(middle_left);
    canvas->setTextColor(kColorMuted, kColorPanel);
    canvas->drawString("BLE PIN", kPinX + 16, kPinY + 18);

    canvas->setFont(&fonts::DejaVu40);
    canvas->setTextDatum(middle_center);
    canvas->setTextColor(kColorText, kColorPanel);
    canvas->drawString(sim_.config().pin.c_str(), kPinX + kPinW / 2, kPinY + 60);

    canvas->setFont(&fonts::DejaVu12);
    canvas->setTextColor(kColorMuted, kColorPanel);
    canvas->drawString("Unlock in EasyPicker Twin", kPinX + kPinW / 2, kPinY + 100);

    // ---- Device panel ----
    canvas->fillSmoothRoundRect(kDevX, kDevY, kDevW, kDevH, 14, kColorPanel);
    canvas->setFont(&fonts::DejaVu12);
    canvas->setTextDatum(middle_left);
    canvas->setTextColor(kColorMuted, kColorPanel);
    canvas->drawString("DEVICE", kDevX + 14, kDevY + 18);

    canvas->setFont(&fonts::DejaVu18);
    canvas->setTextColor(kColorText, kColorPanel);
    canvas->drawString(fitText(canvas, advName_, kDevW - 28).c_str(), kDevX + 14, kDevY + 42);

    canvas->setFont(&fonts::DejaVu12);
    canvas->setTextColor(kColorMuted, kColorPanel);
    canvas->drawString(macStr_.c_str(), kDevX + 14, kDevY + 64);

    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "MTU %u  %d Hz", static_cast<unsigned>(ble.mtu()), sim_.streamHz());
    canvas->drawString(buffer, kDevX + 14, kDevY + 84);

    canvas->setTextColor(sim_.locked() ? kColorAmber : kColorGreen, kColorPanel);
    canvas->drawString(sim_.locked() ? "LOCKED" : "UNLOCKED", kDevX + 14, kDevY + 104);

    // ---- stat boxes ----
    const uint32_t boxBg = kColorPanel;
    struct StatBox
    {
        const char* label;
        std::string value;
        std::string sub;
        uint32_t color;
    };
    char blockBuf[40];
    blockBuf[0] = '\0';
    if (sim_.blockReason() != 0)
    {
        std::snprintf(blockBuf, sizeof(blockBuf), "BLOCK: %s", sim_.blockName());
    }
    StatBox boxes[3];
    boxes[0] = {"STATE", sim_.stateName(), blockBuf, stateColor(sim_.state(), sim_.blockReason())};
    boxes[1] = {"OPENING", [&]() {
                    char b[24];
                    std::snprintf(b, sizeof(b), "%.1f %%", sim_.opening());
                    return std::string(b);
                }(), [&]() {
                    char b[24];
                    std::snprintf(b, sizeof(b), "%.2f N", sim_.forceN());
                    return std::string(b);
                }(), kColorText};
    boxes[2] = {"CURRENT", [&]() {
                    char b[24];
                    std::snprintf(b, sizeof(b), "%.3f A", sim_.currentA());
                    return std::string(b);
                }(), [&]() {
                    char b[24];
                    std::snprintf(b, sizeof(b), "%.1f C  %.1f V", sim_.tempC(), sim_.busV());
                    return std::string(b);
                }(), sim_.currentA() >= 1.0f ? kColorRed : kColorText};

    for (int i = 0; i < 3; i++)
    {
        const int x = kStatX[i];
        canvas->fillSmoothRoundRect(x, kStatY, kStatW, kStatH, 12, boxBg);
        canvas->setFont(&fonts::DejaVu12);
        canvas->setTextDatum(middle_left);
        canvas->setTextColor(kColorMuted, boxBg);
        canvas->drawString(boxes[i].label, x + 12, kStatY + 13);

        canvas->setFont(&fonts::DejaVu18);
        canvas->setTextColor(boxes[i].color, boxBg);
        canvas->drawString(fitText(canvas, boxes[i].value, kStatW - 20).c_str(), x + 12, kStatY + 31);

        canvas->setFont(&fonts::DejaVu12);
        canvas->setTextColor(boxes[i].sub.empty() ? kColorMuted : kColorAmber, boxBg);
        canvas->drawString(fitText(canvas, boxes[i].sub, kStatW - 20).c_str(), x + 12, kStatY + 49);
    }

    // ---- last command / reply ----
    canvas->setFont(&fonts::DejaVu12);
    canvas->setTextDatum(middle_left);
    canvas->fillRect(14, 240, 452, 20, kColorBackground);
    canvas->setTextColor(kColorMuted, kColorBackground);
    std::string log = lastCmd_.empty() ? std::string("waiting for EasyPicker Twin ...") : ("> " + lastCmd_);
    if (!lastReply_.empty()) log += "   -   " + lastReply_;
    canvas->drawString(fitText(canvas, log, 452).c_str(), 16, 250);

    // ---- exit button ----
    canvas->fillSmoothRoundRect(kExitLeft, kExitTop, kExitWidth, kExitHeight, 12, THEME::kAppEasyPickerTheme);
    canvas->setFont(&fonts::DejaVu18);
    canvas->setTextDatum(middle_center);
    canvas->setTextColor(0x1B1206, THEME::kAppEasyPickerTheme);
    canvas->drawString("EXIT", kExitLeft + kExitWidth / 2, kExitTop + kExitHeight / 2);
}