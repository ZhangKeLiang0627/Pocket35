#pragma once
// EasyPicker BLE 外设（GATT server）封装：ESP32 上用 NimBLE 实现，桌面模拟器构建下退化为空实现。

#include <cstddef>
#include <cstdint>
#include <string>

namespace EASY_PICKER
{
    class BlePeripheral
    {
    public:
        static BlePeripheral& instance();

        // 首次调用创建 GATT 服务；之后调用只更新广播名/info 并重新开始广播。
        bool start(const std::string& advName, const std::string& infoValue);
        // 停止广播并断开当前连接（不销毁 GATT 服务，避免影响同固件里 Link 应用的 NimBLE 扫描器）。
        void stop();
        // 断开后由主循环恢复广播（避免在 NimBLE 回调里操作广播）。
        bool isAdvertising() const;
        void resumeAdvertising();
        void updateInfo(const std::string& infoValue);

        bool isConnected() const;
        uint16_t mtu() const;

        // 连接事件位：bit0 新连接，bit1 断开（读取后清零）
        int takeLinkEvents();
        // 订阅事件位：bit0 reply 订阅，bit1 telemetry 订阅（读取后清零）
        int takeSubscribeEvents();

        bool popCommand(std::string& out);

        void sendReply(const std::string& line);
        void sendTelemetry(const uint8_t* data, size_t len);
        bool replySubscribed() const;
        bool telemetrySubscribed() const;

    private:
        BlePeripheral() = default;
    };
} // namespace EASY_PICKER