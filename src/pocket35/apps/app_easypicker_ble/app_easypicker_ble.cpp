#include "app_easypicker_ble.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "easypicker_ble.h"
#include "easypicker_ui.h"
#include "hal/hal.h"
#include "apps/assets/theme/theme.h"

#ifdef ESP_PLATFORM
#include <Esp.h>
#endif

using namespace MOONCAKE::APPS;
using namespace EASY_PICKER;

namespace
{
    constexpr uint32_t kColorText = 0xF2F4F8;
    constexpr uint32_t kColorMuted = 0x8A8F98;
    constexpr uint32_t kColorAmber = 0xF59E0B;
    constexpr uint32_t kColorGreen = 0x35C759;
    constexpr uint32_t kColorBlue = 0x3D9BFF;
    constexpr uint32_t kColorOrange = 0xFF8C24;
    constexpr uint32_t kColorRed = 0xFF453A;

    constexpr int kLedFrameLen = 5 + kLedCount * 3;

    const char* kObjectNames[4] = {"moving", "contactOpen", "contactClose", "atTarget"};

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
    HAL::LvglHideCanvas();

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

    ui_ = new Ui();
    ui_->create(lv_screen_active(), [this]() { close(); });

    const std::string info = "name=" + advName_ + " mac=" + macStr_;
    bleStarted_ = BlePeripheral::instance().start(advName_, info);

    updateUi();
}

void AppEasyPickerBle::onRunning()
{
    const uint32_t now = HAL::Millis();

    pollBle(now);
    feedImu(now);
    pumpTelemetry(now);

    if (now - lastRenderMs_ >= 100 || dirty_)
    {
        lastRenderMs_ = now;
        dirty_ = false;
        updateUi();
    }
}

void AppEasyPickerBle::onSleeping() {}

void AppEasyPickerBle::onClose()
{
    BlePeripheral::instance().stop();
    sim_.onBleDisconnected(HAL::Millis());
    bleStarted_ = false;

    if (ui_ != nullptr)
    {
        ui_->destroy();
        delete ui_;
        ui_ = nullptr;
    }
    HAL::LvglShowCanvas();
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

void AppEasyPickerBle::updateUi()
{
    if (ui_ == nullptr) return;

    auto& ble = BlePeripheral::instance();
    UiModel m;
    char buf[128];

    m.bleStarted = bleStarted_;
    m.connected = ble.isConnected();
    m.pin = sim_.config().pin;
    m.deviceName = advName_;
    m.mac = macStr_;
    std::snprintf(buf, sizeof(buf), "MTU %u  •  %d Hz", static_cast<unsigned>(ble.mtu()), sim_.streamHz());
    m.linkInfo = buf;
    m.locked = sim_.locked();

    m.stateText = sim_.stateName();
    m.stateColor = stateColor(sim_.state(), sim_.blockReason());
    if (sim_.blockReason() != 0)
    {
        m.stateSub = std::string("BLOCK: ") + sim_.blockName();
        m.stateSubWarn = true;
    }
    else
    {
        const int obj = sim_.object();
        if (obj >= 0 && obj < 4)
        {
            m.stateSub = kObjectNames[obj];
        }
        else
        {
            std::snprintf(buf, sizeof(buf), "object %d", obj);
            m.stateSub = buf;
        }
        m.stateSubWarn = false;
    }

    std::snprintf(buf, sizeof(buf), "%.1f %%", sim_.opening());
    m.openingText = buf;
    std::snprintf(buf, sizeof(buf), "%.2f N", sim_.forceN());
    m.forceText = buf;

    std::snprintf(buf, sizeof(buf), "%.3f A", sim_.currentA());
    m.currentText = buf;
    m.currentColor = sim_.currentA() >= 1.0f ? kColorRed : kColorText;
    std::snprintf(buf, sizeof(buf), "%.1f °C  •  %.1f V", sim_.tempC(), sim_.busV());
    m.envText = buf;

    std::snprintf(buf, sizeof(buf), "ROLL %.1f°   PITCH %.1f°   YAW %.1f°",
                  sim_.roll(), sim_.pitch(), sim_.yaw());
    m.imuLine = buf;
    if (!sim_.imuPresent()) m.imuLine += "   (no sensor)";
    std::snprintf(buf, sizeof(buf), "gyro %.1f / %.1f / %.1f °/s   acc %.1f / %.1f / %.1f m/s2",
                  sim_.gyroX(), sim_.gyroY(), sim_.gyroZ(), sim_.accelX(), sim_.accelY(), sim_.accelZ());
    m.imuLine2 = buf;

    std::string log = lastCmd_.empty() ? std::string("waiting for EasyPicker Twin ...") : ("> " + lastCmd_);
    if (!lastReply_.empty()) log += "   ->   " + lastReply_;
    m.logText = log;

    ui_->update(m);
}