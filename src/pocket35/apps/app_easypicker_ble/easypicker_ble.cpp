#include "easypicker_ble.h"

#include <algorithm>

#ifdef ESP_PLATFORM

#include <NimBLEDevice.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

namespace EASY_PICKER
{
    namespace
    {
        constexpr const char* kServiceUuid = "7b1e2808-0001-4a11-8c3e-7069636b6572";
        constexpr const char* kCmdUuid = "7b1e2808-0002-4a11-8c3e-7069636b6572";
        constexpr const char* kReplyUuid = "7b1e2808-0003-4a11-8c3e-7069636b6572";
        constexpr const char* kTelemUuid = "7b1e2808-0004-4a11-8c3e-7069636b6572";
        constexpr const char* kInfoUuid = "7b1e2808-0005-4a11-8c3e-7069636b6572";

        constexpr int kCmdQueueDepth = 16;
        constexpr int kMaxCmdBytes = 72;
        constexpr uint16_t kPreferredMtu = 247;
        constexpr uint16_t kDefaultMtu = 23;

        struct CmdSlot
        {
            uint8_t len;
            char data[kMaxCmdBytes];
        };

        struct State
        {
            bool created = false;
            NimBLEServer* server = nullptr;
            NimBLECharacteristic* cmdChar = nullptr;
            NimBLECharacteristic* replyChar = nullptr;
            NimBLECharacteristic* telemChar = nullptr;
            NimBLECharacteristic* infoChar = nullptr;
            QueueHandle_t cmdQueue = nullptr;

            std::atomic<int> linkEvents{0};
            std::atomic<int> subEvents{0};
            std::atomic<bool> connected{false};
            std::atomic<bool> replySub{false};
            std::atomic<bool> telemSub{false};
            std::atomic<uint16_t> mtu{kDefaultMtu};
            std::atomic<bool> wantAdvertising{false};
            std::string advName;
        } g;

        void startAdvertising()
        {
            NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
            if (!adv) return;

            if (adv->isAdvertising()) adv->stop();
            adv->clearData();

            NimBLEAdvertisementData advData;
            advData.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
            advData.setName(g.advName);

            NimBLEAdvertisementData scanData;
            scanData.addServiceUUID(NimBLEUUID(kServiceUuid));

            if (!adv->setAdvertisementData(advData)) printf("[EP] adv data failed\n");
            if (!adv->setScanResponseData(scanData)) printf("[EP] scan rsp failed\n");
            adv->enableScanResponse(true);
            adv->setMinInterval(0x00A0); // 100 ms
            adv->setMaxInterval(0x00F0); // 150 ms
            const bool ok = adv->start();
            printf("[EP] advertising '%s' %s\n", g.advName.c_str(), ok ? "started" : "FAILED");
        }

        class ServerCallbacks : public NimBLEServerCallbacks
        {
            void onConnect(NimBLEServer* server, NimBLEConnInfo& info) override
            {
                g.connected.store(true);
                g.mtu.store(info.getMTU());
                g.linkEvents.fetch_or(1);
                printf("[EP] connected mtu=%u\n", static_cast<unsigned>(info.getMTU()));
                // 请求较快的连接间隔（15–30 ms），提高通知吞吐
                if (server) server->updateConnParams(info.getConnHandle(), 12, 24, 0, 400);
            }

            void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int) override
            {
                g.connected.store(false);
                g.replySub.store(false);
                g.telemSub.store(false);
                g.mtu.store(kDefaultMtu);
                g.linkEvents.fetch_or(2);
                printf("[EP] disconnected\n");
                // 断开后由主循环的 resumeAdvertising() 重新广播（协议：未连接时持续广播）
            }

            void onMTUChange(uint16_t mtu, NimBLEConnInfo&) override
            {
                g.mtu.store(mtu);
            }
        };

        class CmdCallbacks : public NimBLECharacteristicCallbacks
        {
            void onWrite(NimBLECharacteristic* characteristic, NimBLEConnInfo&) override
            {
                NimBLEAttValue value = characteristic->getValue();
                const size_t len = value.size();
                if (len == 0 || len >= kMaxCmdBytes) return;
                if (g.cmdQueue && uxQueueSpacesAvailable(g.cmdQueue) == 0) printf("[EP] cmd queue full\n");
                CmdSlot slot;
                slot.len = static_cast<uint8_t>(len);
                std::memcpy(slot.data, value.data(), len);
                if (g.cmdQueue) xQueueSend(g.cmdQueue, &slot, 0);
            }
        };

        class SubscribeCallbacks : public NimBLECharacteristicCallbacks
        {
        public:
            explicit SubscribeCallbacks(bool isReply) : isReply_(isReply) {}

            void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo&, uint16_t subValue) override
            {
                const bool on = (subValue & 0x0001) != 0;
                if (isReply_)
                {
                    g.replySub.store(on);
                    g.subEvents.fetch_or(1);
                }
                else
                {
                    g.telemSub.store(on);
                    g.subEvents.fetch_or(2);
                }
            }

        private:
            bool isReply_;
        };
    } // namespace

    BlePeripheral& BlePeripheral::instance()
    {
        static BlePeripheral inst;
        return inst;
    }

    bool BlePeripheral::start(const std::string& advName, const std::string& infoValue)
    {
        if (!g.created)
        {
            if (!g.cmdQueue) g.cmdQueue = xQueueCreate(kCmdQueueDepth, sizeof(CmdSlot));
            if (!g.cmdQueue) return false;

            if (!NimBLEDevice::isInitialized())
            {
                if (!NimBLEDevice::init(advName)) return false;
            }
            NimBLEDevice::setMTU(kPreferredMtu);

            NimBLEServer* server = NimBLEDevice::createServer();
            if (!server) return false;
            server->setCallbacks(new ServerCallbacks(), true);
            server->advertiseOnDisconnect(false);

            NimBLEService* service = server->createService(kServiceUuid);
            if (!service) return false;

            g.cmdChar = service->createCharacteristic(kCmdUuid, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR, 64);
            g.replyChar = service->createCharacteristic(kReplyUuid, NIMBLE_PROPERTY::NOTIFY);
            g.telemChar = service->createCharacteristic(kTelemUuid, NIMBLE_PROPERTY::NOTIFY);
            g.infoChar = service->createCharacteristic(kInfoUuid, NIMBLE_PROPERTY::READ, 96);
            if (!g.cmdChar || !g.replyChar || !g.telemChar || !g.infoChar) return false;

            g.cmdChar->setCallbacks(new CmdCallbacks());
            g.replyChar->setCallbacks(new SubscribeCallbacks(true));
            g.telemChar->setCallbacks(new SubscribeCallbacks(false));
            g.infoChar->setValue(infoValue);

            if (!server->start()) return false;

            g.server = server;
            g.created = true;
        }

        g.advName = advName;
        NimBLEDevice::setDeviceName(advName);
        if (g.infoChar) g.infoChar->setValue(infoValue);

        g.wantAdvertising.store(true);
        // 清掉旧连接遗留的指令队列
        if (g.cmdQueue) xQueueReset(g.cmdQueue);
        startAdvertising();
        return true;
    }

    void BlePeripheral::stop()
    {
        g.wantAdvertising.store(false);
        NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
        if (adv)
        {
            adv->stop();
            adv->clearData();
        }
        if (g.server && g.server->getConnectedCount() > 0)
        {
            auto peers = g.server->getPeerDevices();
            for (uint16_t handle : peers)
            {
                g.server->disconnect(handle);
            }
        }
        g.connected.store(false);
        g.replySub.store(false);
        g.telemSub.store(false);
        g.mtu.store(kDefaultMtu);
        if (g.cmdQueue) xQueueReset(g.cmdQueue);
    }

    bool BlePeripheral::isAdvertising() const
    {
        NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
        return adv && adv->isAdvertising();
    }

    void BlePeripheral::resumeAdvertising()
    {
        if (!g.created || !g.wantAdvertising.load() || g.connected.load()) return;
        if (isAdvertising()) return;
        startAdvertising();
    }

    void BlePeripheral::updateInfo(const std::string& infoValue)
    {
        if (g.infoChar) g.infoChar->setValue(infoValue);
    }

    bool BlePeripheral::isConnected() const
    {
        return g.connected.load();
    }

    uint16_t BlePeripheral::mtu() const
    {
        return g.mtu.load();
    }

    int BlePeripheral::takeLinkEvents()
    {
        return g.linkEvents.exchange(0);
    }

    int BlePeripheral::takeSubscribeEvents()
    {
        return g.subEvents.exchange(0);
    }

    bool BlePeripheral::popCommand(std::string& out)
    {
        if (!g.cmdQueue) return false;
        CmdSlot slot;
        if (xQueueReceive(g.cmdQueue, &slot, 0) != pdTRUE) return false;
        out.assign(slot.data, slot.len);
        return true;
    }

    void BlePeripheral::sendReply(const std::string& line)
    {
        if (!g.connected.load() || !g.replyChar) return;

        std::string payload = line;
        payload.push_back('\n');

        uint16_t m = g.mtu.load();
        if (m < kDefaultMtu) m = kDefaultMtu;
        if (m > kPreferredMtu) m = kPreferredMtu;
        const size_t chunk = static_cast<size_t>(m) - 3;

        for (size_t off = 0; off < payload.size(); off += chunk)
        {
            const size_t n = std::min(chunk, payload.size() - off);
            g.replyChar->notify(reinterpret_cast<const uint8_t*>(payload.data()) + off, n);
        }
    }

    void BlePeripheral::sendTelemetry(const uint8_t* data, size_t len)
    {
        if (!g.connected.load() || !g.telemChar || data == nullptr || len == 0) return;
        g.telemChar->notify(data, len);
    }

    bool BlePeripheral::replySubscribed() const
    {
        return g.replySub.load();
    }

    bool BlePeripheral::telemetrySubscribed() const
    {
        return g.telemSub.load();
    }
} // namespace EASY_PICKER

#else // !ESP_PLATFORM —— 桌面模拟器构建：无 BLE 硬件，全部退化为空实现

namespace EASY_PICKER
{
    BlePeripheral& BlePeripheral::instance()
    {
        static BlePeripheral inst;
        return inst;
    }

    bool BlePeripheral::start(const std::string&, const std::string&) { return false; }
    void BlePeripheral::stop() {}
    bool BlePeripheral::isAdvertising() const { return false; }
    void BlePeripheral::resumeAdvertising() {}
    void BlePeripheral::updateInfo(const std::string&) {}
    bool BlePeripheral::isConnected() const { return false; }
    uint16_t BlePeripheral::mtu() const { return 23; }
    int BlePeripheral::takeLinkEvents() { return 0; }
    int BlePeripheral::takeSubscribeEvents() { return 0; }
    bool BlePeripheral::popCommand(std::string&) { return false; }
    void BlePeripheral::sendReply(const std::string&) {}
    void BlePeripheral::sendTelemetry(const uint8_t*, size_t) {}
    bool BlePeripheral::replySubscribed() const { return false; }
    bool BlePeripheral::telemetrySubscribed() const { return false; }
} // namespace EASY_PICKER

#endif