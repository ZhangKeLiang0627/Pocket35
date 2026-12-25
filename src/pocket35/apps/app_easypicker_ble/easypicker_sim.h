#pragma once
// EasyPicker BLE 外设模拟器：纯 C++ 协议状态机（不依赖 Arduino / NimBLE，可在主机上单测）。
// 实现 docs/gripper-protocol.md 第 1–9 节的指令、状态、灯语与遥测帧。

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace EASY_PICKER
{
    constexpr int kLedCount = 24;
    constexpr const char* kDefaultPin = "123456";
    constexpr int kServiceUuidShort = 0x2808; // 7b1e2808-0001-4a11-8c3e-7069636b6572 的 32 位基

    struct SimConfig
    {
        std::string advName = "EasyPicker-000000";
        std::string mac = "00:00:00:00:00:00";
        std::string pin = kDefaultPin;
        int node = 1;
        bool imuPresent = true;
    };

    class Sim
    {
    public:
        struct PendingReply
        {
            uint32_t dueMs;
            std::string line;
        };

        void begin(const SimConfig& config, uint32_t nowMs);

        // 收到一条已去掉行尾的指令（由 BLE 层保证 ≤ 63 字节且非空），返回全部同步回复。
        std::vector<std::string> handleCommand(const std::string& line, uint32_t nowMs);

        // 推进时间：更新运动/标定/温度，返回到期的异步回复（如 ok pos ... / Homed ok ...）。
        std::vector<std::string> tick(uint32_t nowMs);

        // ---- BLE 连接生命周期 ----
        void onBleConnected(uint32_t nowMs);
        void onBleDisconnected(uint32_t nowMs);

        // ---- 遥测帧（写入 out，返回长度）----
        size_t buildStatusFrame(uint8_t* out, uint32_t nowMs);
        size_t buildAttitudeFrame(uint8_t* out);
        size_t buildSyncFrame(uint8_t* out, uint32_t nowMs);
        size_t buildLedFrame(uint8_t* out, uint32_t nowMs);
        const uint8_t* renderLeds(uint32_t nowMs); // 24*3 字节，物理灯序

        // ---- 姿态数据源（板载 IMU / 主机单测注入）----
        void setAttitude(float roll, float pitch, float yaw, float gx, float gy, float gz,
                         float ax, float ay, float az, float tempC);

        // ---- 只读状态（供屏幕 UI 与单测）----
        int state() const { return state_; }
        int object() const { return object_; }
        int blockReason() const { return block_; }
        uint8_t fault() const { return fault_; }
        bool calibrated() const { return travelCalibrated_; }
        bool focReady() const { return focReady_; }
        bool locked() const { return locked_; }
        bool manualLed() const { return ledManual_; }
        float opening() const { return opening_; }
        float currentA() const { return currentA_; }
        float forceN() const;
        float busV() const { return busV_; }
        float tempC() const { return tempC_; }
        int streamHz() const { return streamHz_; }
        bool imuPresent() const { return imuPresent_; }
        float roll() const { return roll_; }
        float pitch() const { return pitch_; }
        float yaw() const { return yaw_; }
        float gyroX() const { return gx_; }
        float gyroY() const { return gy_; }
        float gyroZ() const { return gz_; }
        float accelX() const { return accX_; }
        float accelY() const { return accY_; }
        float accelZ() const { return accZ_; }
        int ledMode(uint32_t nowMs) const { return ledModeAt(nowMs); }
        int ledReason() const;
        uint32_t uptimeMs() const { return uptimeMs_; }
        const SimConfig& config() const { return config_; }
        const char* stateName() const;
        const char* blockName() const;

    private:
        enum class Motion
        {
            none,
            gotoPos,
            grip,
            release,
            calibrate,
        };

        void applyDefaults();
        std::string handleControl(const std::string& argsUpper, uint32_t nowMs, bool& requireUnlock);
        std::string handleQuery(const std::string& restRaw, uint32_t nowMs);
        std::string handleMove(const std::string& restRaw, uint32_t nowMs);
        std::string handleGripOrRelease(bool grip, const std::vector<std::string>& tokens, uint32_t nowMs);
        std::string configLine() const;
        std::string setParam(const std::string& keyLower, const std::string& valueStr);
        bool startMotion(Motion m, float target, float speedPct, uint32_t nowMs, float iq = -1.0f);
        void finishMotion(uint32_t nowMs);
        int ledModeAt(uint32_t nowMs) const;
        bool rateLimited(uint32_t nowMs);
        uint8_t nextSeq(int type);
        void pushU16(uint8_t* p, uint16_t v) const;
        void pushI16(uint8_t* p, int16_t v) const;

        SimConfig config_;
        uint32_t uptimeMs_ = 0;
        uint32_t bootMs_ = 0;

        // 参数（RAM）
        float forceA_ = 0.50f;
        float maxcurA_ = 1.00f;
        float stallA_ = 0.20f;
        float speedPct_ = 35.0f;
        float holdRatio_ = 1.00f;
        int polar_ = -1;
        float backlashDeg_ = 0.0f;
        float kt_ = 0.0764f;
        float radiusMm_ = 4.0f;
        int node_ = 1;
        int ledPeak_ = 200;
        int ledMa_ = 1440;
        int ledOff_ = 0;
        int ledRev_ = 0;
        int streamHz_ = 20;
        bool imuPresent_ = true;

        // 标定
        bool travelCalibrated_ = false;
        bool focReady_ = false;
        float spanDeg_ = 210.0f;
        float openAngle_ = 0.0f;
        float closedAngle_ = 210.0f;

        // 运行状态
        int state_ = 0;
        int object_ = 0;
        int block_ = 5;
        uint8_t fault_ = 0;
        float opening_ = 0.0f;
        float currentA_ = 0.0f;
        float busV_ = 24.0f;
        float tempC_ = 36.0f;

        // 通道锁定
        bool locked_ = true;
        int badPinCount_ = 0;
        uint32_t lockoutUntilMs_ = 0;

        // 限速窗口
        uint32_t rateWindowStartMs_ = 0;
        int rateCount_ = 0;

        // 运动
        Motion motion_ = Motion::none;
        uint32_t motionStartMs_ = 0;
        uint32_t motionDurMs_ = 0;
        float motionFrom_ = 0.0f;
        float motionTo_ = 0.0f;
        float motionIq_ = 0.0f;
        float motionErrDeg_ = 0.0f;
        float gripContactPct_ = 27.0f;

        std::vector<PendingReply> pending_;

        // 手动灯
        bool ledManual_ = false;
        uint8_t ledManualR_ = 0, ledManualG_ = 0, ledManualB_ = 0;
        int ledManualIndex_ = -1;

        // IMU / 姿态
        float roll_ = 0, pitch_ = 0, yaw_ = 0;
        float gx_ = 0, gy_ = 0, gz_ = 0;
        float accX_ = 0, accY_ = 0, accZ_ = 9.8f;
        float imuTempC_ = 36.0f;

        uint8_t seq_[5] = {0, 0, 0, 0, 0};
        uint8_t leds_[kLedCount * 3] = {0};
    };
} // namespace EASY_PICKER