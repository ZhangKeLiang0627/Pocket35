#include "easypicker_sim.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace EASY_PICKER
{
    namespace
    {
        constexpr float kPi = 3.14159265358979f;
        constexpr float kRadToDeg = 180.0f / kPi;
        constexpr float kMaxAngularSpeedRad = 9.0f;
        constexpr uint32_t kCalibrateMs = 900;
        constexpr uint32_t kLockoutMs = 10000;
        constexpr int kRateLimitPerSec = 40;

        std::string trim(const std::string& s)
        {
            size_t b = 0, e = s.size();
            while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
            while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
            return s.substr(b, e - b);
        }

        std::string upper(std::string s)
        {
            for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return s;
        }

        std::vector<std::string> splitTokens(const std::string& s)
        {
            std::vector<std::string> out;
            std::string cur;
            for (char c : s)
            {
                if (c == ' ' || c == '\t' || c == ',')
                {
                    if (!cur.empty())
                    {
                        out.push_back(cur);
                        cur.clear();
                    }
                }
                else
                {
                    cur.push_back(c);
                }
            }
            if (!cur.empty()) out.push_back(cur);
            return out;
        }

        bool parseNumber(const std::string& s, float& out)
        {
            if (s.empty()) return false;
            char* end = nullptr;
            out = std::strtof(s.c_str(), &end);
            return end != nullptr && *end == '\0' && std::isfinite(out);
        }

        bool parseNumber(const std::string& s, int& out)
        {
            float f = 0;
            if (!parseNumber(s, f)) return false;
            out = static_cast<int>(std::lround(f));
            return true;
        }

        std::string fmt(const char* format, ...)
        {
            char buf[192];
            va_list args;
            va_start(args, format);
            std::vsnprintf(buf, sizeof(buf), format, args);
            va_end(args);
            return std::string(buf);
        }

        float clampf(float v, float lo, float hi)
        {
            return v < lo ? lo : (v > hi ? hi : v);
        }

        // 平滑余弦脉冲：periodMs 周期，从 riseMs 开始持续 activeMs（上升+回落各占一半）
        float pulse(uint32_t t, uint32_t periodMs, uint32_t startMs, uint32_t activeMs)
        {
            uint32_t p = t % periodMs;
            if (p < startMs || p > startMs + activeMs) return 0.0f;
            float x = static_cast<float>(p - startMs) / static_cast<float>(activeMs);
            return 0.5f - 0.5f * std::cos(x * 2.0f * kPi);
        }
    } // namespace

    void Sim::applyDefaults()
    {
        forceA_ = 0.50f;
        maxcurA_ = 1.00f;
        stallA_ = 0.20f;
        speedPct_ = 35.0f;
        holdRatio_ = 1.00f;
        polar_ = -1;
        backlashDeg_ = 0.0f;
        kt_ = 0.0764f;
        radiusMm_ = 4.0f;
        node_ = config_.node;
    }

    void Sim::begin(const SimConfig& config, uint32_t nowMs)
    {
        config_ = config;
        if (config_.pin.empty()) config_.pin = kDefaultPin;
        node_ = config_.node;
        imuPresent_ = config_.imuPresent;

        bootMs_ = nowMs;
        uptimeMs_ = 0;
        applyDefaults();
        travelCalibrated_ = false;
        focReady_ = false;
        spanDeg_ = 210.0f;
        openAngle_ = 0.0f;
        closedAngle_ = 210.0f;

        state_ = 0;
        object_ = 0;
        block_ = 5; // notCalibrated
        fault_ = 0;
        opening_ = 0.0f;
        currentA_ = 0.0f;
        busV_ = 24.0f;
        tempC_ = 36.0f;

        locked_ = true;
        badPinCount_ = 0;
        lockoutUntilMs_ = 0;

        rateWindowStartMs_ = nowMs;
        rateCount_ = 0;

        motion_ = Motion::none;
        pending_.clear();

        // 灯环参数独立于 #RESET（picker_led 命名空间）
        ledPeak_ = 200;
        ledMa_ = 1440;
        ledOff_ = 0;
        ledRev_ = 0;
        ledManual_ = false;
        ledManualIndex_ = -1;
        streamHz_ = 20;

        std::memset(seq_, 0, sizeof(seq_));
        std::memset(leds_, 0, sizeof(leds_));

        roll_ = pitch_ = yaw_ = 0;
        gx_ = gy_ = gz_ = 0;
        accX_ = 0;
        accY_ = 0;
        accZ_ = 9.8f;
        imuTempC_ = 36.0f;
    }

    const char* Sim::stateName() const
    {
        switch (state_)
        {
            case 0: return "DISABLED";
            case 1: return "IDLE";
            case 2: return "CLOSING";
            case 3: return "CONTACT";
            case 4: return "HOLDING";
            case 5: return "OPENING";
            case 6: return "FAULT";
            default: return "-";
        }
    }

    const char* Sim::blockName() const
    {
        switch (block_)
        {
            case 0: return "NONE";
            case 1: return "NO SUPPLY";
            case 2: return "DRIVER FAULT";
            case 3: return "OVERTEMP";
            case 4: return "ENCODER";
            case 5: return "NOT CALIBRATED";
            default: return "-";
        }
    }

    float Sim::forceN() const
    {
        float radiusM = radiusMm_ * 0.001f;
        if (radiusM <= 0.0f) return 0.0f;
        return kt_ * std::fabs(currentA_) / radiusM;
    }

    int Sim::ledReason() const
    {
        return (ledModeAt(uptimeMs_) == 8) ? block_ : 0;
    }

    void Sim::setAttitude(float roll, float pitch, float yaw, float gx, float gy, float gz,
                          float ax, float ay, float az, float tempC)
    {
        roll_ = roll;
        pitch_ = pitch;
        yaw_ = yaw;
        gx_ = gx;
        gy_ = gy;
        gz_ = gz;
        accX_ = ax;
        accY_ = ay;
        accZ_ = az;
        imuTempC_ = tempC;
    }

    void Sim::onBleConnected(uint32_t nowMs)
    {
        locked_ = true;
        badPinCount_ = 0;
        lockoutUntilMs_ = 0;
        rateWindowStartMs_ = nowMs;
        rateCount_ = 0;
        (void)nowMs;
    }

    void Sim::onBleDisconnected(uint32_t nowMs)
    {
        locked_ = true;
        (void)nowMs;
    }

    // ---------------------------------------------------------------- 指令入口

    bool Sim::rateLimited(uint32_t nowMs)
    {
        if (nowMs - rateWindowStartMs_ >= 1000)
        {
            rateWindowStartMs_ = nowMs;
            rateCount_ = 0;
        }
        if (rateCount_ >= kRateLimitPerSec) return true;
        rateCount_++;
        return false;
    }

    std::vector<std::string> Sim::handleCommand(const std::string& rawLine, uint32_t nowMs)
    {
        std::vector<std::string> out;
        std::string line = trim(rawLine);
        if (line.empty()) return out;

        if (line.size() >= 64)
        {
            out.push_back("error line too long");
            return out;
        }

        const char kind = line[0];
        if (kind != '!' && kind != '#' && kind != '>')
        {
            out.push_back("error syntax");
            return out;
        }

        std::string body = line.substr(1);
        std::vector<std::string> tokens = splitTokens(body);
        if (tokens.empty())
        {
            out.push_back(kind == '!' ? "error unknown control" : "error unknown query");
            return out;
        }

        const std::string kw = upper(tokens[0]);

        // 限速：安全指令之外每 1 s 最多 40 条（BLE 通道语义）
        const bool safety = (kind == '!') && (kw == "STOP" || kw == "DISABLE" || kw == "UNLOCK" || kw == "LOCK");
        if (!safety && rateLimited(nowMs))
        {
            out.push_back("error busy rate limit");
            return out;
        }

        if (kind == '!')
        {
            bool dummy = false;
            out.push_back(handleControl(body, nowMs, dummy));
        }
        else if (kind == '#')
        {
            out.push_back(handleQuery(body, nowMs));
        }
        else
        {
            out.push_back(handleMove(body, nowMs));
        }
        return out;
    }

    std::string Sim::handleControl(const std::string& restRaw, uint32_t nowMs, bool& requireUnlock)
    {
        (void)requireUnlock;
        std::vector<std::string> tokens = splitTokens(restRaw);
        if (tokens.empty()) return "error unknown control";
        const std::string kw = upper(tokens[0]);

        const bool known = kw == "START" || kw == "STOP" || kw == "DISABLE" || kw == "CAL" ||
                           kw == "CALIBRATE" || kw == "HOME" || kw == "FOC" || kw == "UNLOCK" || kw == "LOCK";
        if (!known) return "error unknown control";

        // 解锁 PIN 校验放在锁定判断之前
        if (kw == "UNLOCK")
        {
            if (lockoutUntilMs_ != 0 && static_cast<int32_t>(nowMs - lockoutUntilMs_) < 0)
            {
                return "error locked out";
            }
            if (lockoutUntilMs_ != 0)
            {
                lockoutUntilMs_ = 0;
                badPinCount_ = 0;
            }
            const bool hasPin = tokens.size() >= 2;
            const std::string pin = hasPin ? tokens[1] : "";
            if (hasPin && pin == config_.pin)
            {
                locked_ = false;
                badPinCount_ = 0;
                return "ok unlocked";
            }
            badPinCount_++;
            if (badPinCount_ >= 5)
            {
                badPinCount_ = 0;
                lockoutUntilMs_ = nowMs + kLockoutMs;
                return "error locked out";
            }
            return "error bad pin";
        }

        if (kw == "LOCK")
        {
            locked_ = true;
            return "ok locked";
        }

        // 安全指令 !STOP / !DISABLE 锁定态也放行
        if (kw == "STOP" || kw == "DISABLE")
        {
            if (motion_ == Motion::calibrate)
            {
                // 标定被中止：丢弃占位回复
                pending_.erase(std::remove_if(pending_.begin(), pending_.end(), [](const PendingReply& p) { return p.line.empty(); }), pending_.end());
            }
            if (motion_ != Motion::none)
            {
                motion_ = Motion::none;
                object_ = 0;
                currentA_ = 0.0f;
            }
            state_ = 0;
            return kw == "STOP" ? "Stopped ok" : "Disabled ok";
        }

        if (locked_) return "error locked";

        if (kw == "START")
        {
            if (!travelCalibrated_ || !focReady_)
            {
                block_ = 5;
                state_ = 0;
                return "error not calibrated, send !CAL";
            }
            if (fault_ != 0)
            {
                return "error not ready 0";
            }
            if (block_ != 0)
            {
                return fmt("error not ready %d", block_);
            }
            state_ = 1;
            object_ = 3;
            currentA_ = 0.02f;
            return "Started ok";
        }

        if (kw == "FOC")
        {
            if (motion_ == Motion::gotoPos || motion_ == Motion::grip || motion_ == Motion::release || motion_ == Motion::calibrate)
            {
                return "error busy";
            }
            if (fault_ != 0) return "error foc failed: fault, send !STOP then !START";
            focReady_ = true;
            if (travelCalibrated_) block_ = 0;
            state_ = 0;
            object_ = 3;
            return "ok electrical zero set";
        }

        // !CAL / !CALIBRATE / !HOME
        if (motion_ == Motion::gotoPos || motion_ == Motion::grip || motion_ == Motion::release || motion_ == Motion::calibrate)
        {
            return "error busy";
        }
        if (fault_ != 0) return "error fault, send !START to clear";

        motion_ = Motion::calibrate;
        motionStartMs_ = nowMs;
        motionDurMs_ = kCalibrateMs;
        pending_.push_back({nowMs + kCalibrateMs, ""}); // 占位，完成时填行
        state_ = 0;
        currentA_ = 0.0f;
        return "ok calibrating travel";
    }

    std::string Sim::handleMove(const std::string& restRaw, uint32_t nowMs)
    {
        if (locked_) return "error locked";
        if (motion_ == Motion::gotoPos || motion_ == Motion::grip || motion_ == Motion::release || motion_ == Motion::calibrate)
        {
            return "error busy";
        }
        if (fault_ != 0) return "error fault, send !START to clear";
        if (!travelCalibrated_ || !focReady_)
        {
            block_ = 5;
            state_ = 0;
            return "error not calibrated";
        }
        if (block_ != 0) return "error disabled";

        std::vector<std::string> tokens = splitTokens(restRaw);
        if (tokens.empty()) return "error syntax";
        float p = 0;
        if (!parseNumber(tokens[0], p)) return "error syntax";
        p = clampf(p, 0.0f, 100.0f);

        float iq = forceA_;
        if (tokens.size() >= 2)
        {
            float v = 0;
            if (parseNumber(tokens[1], v)) iq = clampf(v, 0.05f, maxcurA_);
        }
        float spd = speedPct_;
        if (tokens.size() >= 3)
        {
            float v = 0;
            if (parseNumber(tokens[2], v)) spd = clampf(v, 5.0f, 100.0f);
        }
        iq = clampf(iq, 0.05f, maxcurA_);

        if (!startMotion(Motion::gotoPos, p, spd, nowMs, iq)) return "error busy";
        pending_.push_back({nowMs + motionDurMs_, ""});
        return ""; // 运动类指令异步回一行结果
    }

    bool Sim::startMotion(Motion m, float target, float speedPct, uint32_t nowMs, float iq)
    {
        float distPct = std::fabs(target - opening_);
        float distDeg = distPct * 0.01f * spanDeg_;
        float degPerSec = kMaxAngularSpeedRad * (speedPct / 100.0f) * kRadToDeg;
        if (degPerSec < 1.0f) degPerSec = 1.0f;
        uint32_t dur = static_cast<uint32_t>(std::lround(distDeg / degPerSec * 1000.0f));
        if (dur < 150) dur = 150;

        motion_ = m;
        motionStartMs_ = nowMs;
        motionDurMs_ = dur;
        motionFrom_ = opening_;
        motionTo_ = target;
        motionIq_ = (iq < 0.0f) ? forceA_ : iq;
        motionErrDeg_ = (target - opening_) * 0.01f * spanDeg_;

        state_ = (target < opening_) ? 2 : 5;
        object_ = 0;
        currentA_ = (target < opening_) ? std::fabs(motionIq_) : -std::fabs(motionIq_);
        return true;
    }

    void Sim::finishMotion(uint32_t nowMs)
    {
        Motion m = motion_;
        motion_ = Motion::none;
        currentA_ = 0.0f;
        motionErrDeg_ = 0.0f;
        uint32_t now = nowMs;

        if (m == Motion::calibrate)
        {
            travelCalibrated_ = true;
            focReady_ = true;
            spanDeg_ = 210.0f;
            openAngle_ = 0.0f;
            closedAngle_ = polar_ == -1 ? spanDeg_ : -spanDeg_;
            opening_ = 0.0f;
            block_ = 0;
            state_ = 0; // 标定后桥保持断开，需 !START
            object_ = 3;
            for (auto& p : pending_)
            {
                if (p.line.empty())
                {
                    p.line = fmt("Homed ok %.1f %.1f %.1f", closedAngle_ - openAngle_, openAngle_, closedAngle_);
                    break;
                }
            }
            return;
        }

        auto completePending = [&](const std::string& line) {
            for (auto& p : pending_)
            {
                if (p.line.empty())
                {
                    p.line = line;
                    return;
                }
            }
        };
        (void)now;

        if (m == Motion::grip)
        {
            // 夹持：到接触点进入 holding
            opening_ = motionTo_;
            currentA_ = forceA_ * holdRatio_;
            state_ = 4;
            object_ = 2; // contactClose
            completePending(fmt("ok contact %.2f %.3f %.2f", opening_, currentA_, 0.0f));
            return;
        }

        // gotoPos / release
        float iq = (m == Motion::release) ? -std::fabs(motionIq_) : 0.02f;
        opening_ = motionTo_;
        currentA_ = 0.0f; // 到位后驱动电流回零
        state_ = 1;
        object_ = 3;
        completePending(fmt("ok pos %.2f %.3f %.2f", opening_, iq, 0.0f));
    }

    std::string Sim::handleGripOrRelease(bool grip, const std::vector<std::string>& tokens, uint32_t nowMs)
    {
        if (locked_) return "error locked";
        if (motion_ != Motion::none) return "error busy";
        if (fault_ != 0) return "error fault, send !START to clear";
        if (!travelCalibrated_ || !focReady_)
        {
            block_ = 5;
            state_ = 0;
            return "error not calibrated";
        }
        if (block_ != 0) return "error disabled";

        float iq = forceA_;
        if (grip && tokens.size() >= 2)
        {
            float v = 0;
            if (parseNumber(tokens[1], v)) iq = clampf(v, stallA_, maxcurA_);
        }
        if (!grip) iq = forceA_;

        float target = grip ? std::min(opening_, gripContactPct_) : 98.5f;
        startMotion(grip ? Motion::grip : Motion::release, target, speedPct_, nowMs, iq);
        pending_.push_back({nowMs + motionDurMs_, ""});
        return "";
    }

    std::string Sim::configLine() const
    {
        return fmt("ok cal=%d open=%.1f closed=%.1f force=%.2f maxcur=%.2f stall=%.2f speed=%.0f hold=%.2f polar=%d backlash=%.1f kt=%.4f radius=%.1f node=%d",
                   travelCalibrated_ ? 1 : 0,
                   travelCalibrated_ ? openAngle_ : 0.0f,
                   travelCalibrated_ ? closedAngle_ : 0.0f,
                   forceA_, maxcurA_, stallA_, speedPct_, holdRatio_, polar_, backlashDeg_, kt_, radiusMm_, node_);
    }

    std::string Sim::setParam(const std::string& keyIn, const std::string& valueStr)
    {
        std::string key = keyIn;
        if (key == "stallcur") key = "stall";

        float v = 0;
        if (!parseNumber(valueStr, v)) return "error unknown param";

        if (key == "force")
        {
            forceA_ = clampf(v, 0.05f, maxcurA_);
            return fmt("ok force=%.2f", forceA_);
        }
        if (key == "maxcur")
        {
            maxcurA_ = clampf(v, 0.05f, 1.00f);
            if (forceA_ > maxcurA_) forceA_ = maxcurA_;
            if (stallA_ > maxcurA_) stallA_ = maxcurA_;
            return fmt("ok maxcur=%.2f", maxcurA_);
        }
        if (key == "stall")
        {
            stallA_ = clampf(v, 0.02f, maxcurA_);
            return fmt("ok stall=%.2f", stallA_);
        }
        if (key == "speed")
        {
            speedPct_ = clampf(v, 5.0f, 100.0f);
            return fmt("ok speed=%.0f", speedPct_);
        }
        if (key == "hold")
        {
            holdRatio_ = clampf(v, 0.20f, 1.00f);
            return fmt("ok hold=%.2f", holdRatio_);
        }
        if (key == "polar")
        {
            int p = static_cast<int>(std::lround(v));
            if (p != 1 && p != -1) return "error unknown param";
            if (p != polar_)
            {
                polar_ = p;
                // 修改极性令行程标定失效
                travelCalibrated_ = false;
                block_ = 5;
                if (state_ != 0 && motion_ == Motion::none)
                {
                    state_ = 0;
                    currentA_ = 0.0f;
                }
            }
            return fmt("ok polar=%d", polar_);
        }
        if (key == "backlash")
        {
            backlashDeg_ = clampf(v, 0.0f, 20.0f);
            return fmt("ok backlash=%.1f", backlashDeg_);
        }
        if (key == "kt")
        {
            kt_ = clampf(v, 0.001f, 1.0f);
            return fmt("ok kt=%.3f", kt_);
        }
        if (key == "radius")
        {
            radiusMm_ = clampf(v, 0.5f, 50.0f);
            return fmt("ok radius=%.1f", radiusMm_);
        }
        if (key == "node")
        {
            int n = static_cast<int>(std::lround(v));
            if (n < 1 || n > 15) return "error unknown param";
            node_ = n;
            return fmt("ok node=%d", node_);
        }
        if (key == "led")
        {
            ledPeak_ = static_cast<int>(clampf(std::lround(v), 0, 255));
            return fmt("ok led=%d", ledPeak_);
        }
        if (key == "ledma")
        {
            ledMa_ = static_cast<int>(clampf(std::lround(v), 0, 5000));
            return fmt("ok ledma=%d", ledMa_);
        }
        if (key == "ledoff")
        {
            int o = static_cast<int>(std::lround(v)) % kLedCount;
            if (o < 0) o += kLedCount;
            ledOff_ = o;
            return fmt("ok ledoff=%d", ledOff_);
        }
        if (key == "ledrev")
        {
            ledRev_ = v > 0.5f ? 1 : 0;
            return fmt("ok ledrev=%d", ledRev_);
        }
        if (key == "stream")
        {
            int hz = static_cast<int>(std::lround(v));
            if (hz != 0 && (hz < 5 || hz > 50)) return "error stream range";
            streamHz_ = hz;
            return fmt("ok stream=%d", streamHz_);
        }
        return "error unknown param";
    }

    std::string Sim::handleQuery(const std::string& restRaw, uint32_t nowMs)
    {
        std::vector<std::string> tokens = splitTokens(restRaw);
        if (tokens.empty()) return "error unknown query";
        const std::string kw = upper(tokens[0]);
        const size_t nargs = tokens.size() - 1;

        if (kw == "GRIP") return handleGripOrRelease(true, tokens, nowMs);
        if (kw == "RELEASE") return handleGripOrRelease(false, tokens, nowMs);

        if (kw == "INFO")
        {
            return fmt("ok proto=1 fw=p35-sim0.1 name=%s mac=%s imu=%d stream=%d lock=%d",
                       config_.advName.c_str(), config_.mac.c_str(), config_.imuPresent ? 1 : 0, streamHz_, locked_ ? 1 : 0);
        }
        if (kw == "STATUS")
        {
            return fmt("ok %d %d %.1f %.3f %.1f 0x%02X", state_, object_, opening_, currentA_, tempC_, fault_);
        }
        if (kw == "GETPOS" || kw == "POS")
        {
            float motorDeg = spanDeg_ * (1.0f - opening_ / 100.0f);
            return fmt("ok %.1f %.1f", opening_, motorDeg);
        }
        if (kw == "FORCE")
        {
            if (nargs >= 1)
            {
                if (locked_) return "error locked";
                float v = 0;
                if (!parseNumber(tokens[1], v)) return "error unknown param";
                forceA_ = clampf(v, 0.05f, maxcurA_);
            }
            return fmt("ok cur=%.3f force=%.2f", forceA_, kt_ * forceA_ / (radiusMm_ * 0.001f));
        }
        if (kw == "CONFIG")
        {
            return configLine();
        }
        if (kw == "PARAM")
        {
            if (nargs == 0) return configLine();
            if (locked_) return "error locked";
            if (nargs == 1) return "error param needs value";
            return setParam(tokens[1], tokens[2]);
        }
        if (kw == "SAVE")
        {
            if (locked_) return "error locked";
            return "Saved ok";
        }
        if (kw == "RESET")
        {
            if (locked_) return "error locked";
            applyDefaults();
            travelCalibrated_ = false;
            focReady_ = false;
            spanDeg_ = 210.0f;
            openAngle_ = 0.0f;
            closedAngle_ = 210.0f;
            opening_ = 0.0f;
            currentA_ = 0.0f;
            state_ = 0;
            object_ = 0;
            block_ = 5;
            fault_ = 0;
            motion_ = Motion::none;
            return "Reset ok";
        }
        if (kw == "NODE")
        {
            return fmt("ok node=%d", node_);
        }
        if (kw == "STREAM")
        {
            if (nargs == 0) return fmt("ok stream=%d", streamHz_);
            if (locked_) return "error locked";
            int hz = 0;
            if (!parseNumber(tokens[1], hz) || (hz != 0 && (hz < 5 || hz > 50)))
            {
                return "error stream range";
            }
            streamHz_ = hz;
            return fmt("ok stream=%d", streamHz_);
        }
        if (kw == "CAN")
        {
            if (nargs == 0)
            {
                return fmt("ok can run=1 busoff=0 node=%d rx=120 tx=12 err=0 rej=0 short=0", node_);
            }
            if (locked_) return "error locked";
            int id = 0;
            if (!parseNumber(tokens[1], id) || id < 1 || id > 15) return "error node out of range";
            node_ = id;
            return "ok can restarted";
        }
        if (kw == "LED")
        {
            if (nargs == 0)
            {
                return fmt("ok leds=%d peak=%d ma=%d off=%d rev=%d mode=%d reason=%d manual=%d",
                           kLedCount, ledPeak_, ledMa_, ledOff_, ledRev_, ledModeAt(nowMs), ledReason(), ledManual_ ? 1 : 0);
            }
            const std::string first = trim(tokens[1]);
            if (first == "0" && nargs == 1)
            {
                if (locked_) return "error locked";
                ledManual_ = false;
                ledManualIndex_ = -1;
                return "ok led auto";
            }
            if (nargs < 3) return "error syntax";
            if (locked_) return "error locked";
            int r = 0, g = 0, b = 0;
            if (!parseNumber(tokens[1], r) || !parseNumber(tokens[2], g) || !parseNumber(tokens[3], b))
            {
                return "error syntax";
            }
            r = static_cast<int>(clampf(r, 0, 255));
            g = static_cast<int>(clampf(g, 0, 255));
            b = static_cast<int>(clampf(b, 0, 255));
            ledManual_ = true;
            ledManualR_ = static_cast<uint8_t>(r);
            ledManualG_ = static_cast<uint8_t>(g);
            ledManualB_ = static_cast<uint8_t>(b);
            if (nargs >= 4)
            {
                ledManualIndex_ = static_cast<int>(std::lround(std::strtof(tokens[4].c_str(), nullptr)));
                return fmt("ok led manual %d %d %d at %d", r, g, b, ledManualIndex_);
            }
            ledManualIndex_ = -1;
            return fmt("ok led manual %d %d %d", r, g, b);
        }
        if (kw == "IMU")
        {
            if (!config_.imuPresent) return "ok imu=absent";
            return fmt("ok imu=0x6B a=%.3f,%.3f,%.3f g=%.2f,%.2f,%.2f rp=%.1f,%.1f yaw=%.1f t=%.1f",
                       accX_, accY_, accZ_, gx_, gy_, gz_, roll_, pitch_, yaw_, imuTempC_);
        }
        if (kw == "IMUREG")
        {
            return "ok ctrl1=0x60 ctrl2=0x23 ctrl3=0x44 ctrl5=0x03 ctrl6=0x00 st=0x03 raw=1,2,3,4,5,6";
        }
        if (kw == "TAP")
        {
            return "ok still";
        }
        if (kw == "TEMP")
        {
            return fmt("ok temp=%.1f mv=798 ohm=10000 vin=%.2f vinraw=2400 ntcraw=1234", tempC_, busV_);
        }
        return "error unknown query";
    }

    // ---------------------------------------------------------------- 时间推进

    std::vector<std::string> Sim::tick(uint32_t nowMs)
    {
        std::vector<std::string> out;
        uptimeMs_ = nowMs - bootMs_;

        // 温度/母线缓慢漂移
        float t = uptimeMs_ * 0.001f;
        tempC_ = 36.0f + 1.4f * std::sin(t / 9.0f);
        busV_ = 24.0f + 0.12f * std::sin(t / 5.3f);

        if (motion_ != Motion::none)
        {
            uint32_t elapsed = nowMs - motionStartMs_;
            if (motion_ == Motion::calibrate)
            {
                if (elapsed >= motionDurMs_)
                {
                    finishMotion(nowMs);
                }
            }
            else if (motion_ == Motion::grip)
            {
                // 闭合到接触点（opening 减小到 gripContactPct_）
                float k = motionDurMs_ == 0 ? 1.0f : static_cast<float>(elapsed) / static_cast<float>(motionDurMs_);
                if (k >= 1.0f)
                {
                    opening_ = motionTo_;
                    finishMotion(nowMs);
                }
                else
                {
                    opening_ = motionFrom_ + (motionTo_ - motionFrom_) * k;
                    state_ = 2;
                    object_ = 0;
                    currentA_ = motionIq_;
                }
            }
            else
            {
                float k = motionDurMs_ == 0 ? 1.0f : static_cast<float>(elapsed) / static_cast<float>(motionDurMs_);
                if (k >= 1.0f)
                {
                    finishMotion(nowMs);
                }
                else
                {
                    opening_ = motionFrom_ + (motionTo_ - motionFrom_) * k;
                    state_ = (motionTo_ < motionFrom_) ? 2 : 5;
                    object_ = 0;
                    currentA_ = (motionTo_ < motionFrom_) ? std::fabs(motionIq_) : -std::fabs(motionIq_);
                }
            }
        }

        // 到期的异步回复
        for (auto it = pending_.begin(); it != pending_.end();)
        {
            if (static_cast<int32_t>(nowMs - it->dueMs) >= 0 && !it->line.empty())
            {
                if (motion_ == Motion::calibrate)
                {
                    ++it;
                    continue;
                }
                out.push_back(it->line);
                it = pending_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        return out;
    }

    // ---------------------------------------------------------------- 遥测帧

    uint8_t Sim::nextSeq(int type)
    {
        if (type < 1 || type > 4) return 0;
        return seq_[type]++;
    }

    void Sim::pushU16(uint8_t* p, uint16_t v) const
    {
        p[0] = static_cast<uint8_t>(v & 0xFF);
        p[1] = static_cast<uint8_t>(v >> 8);
    }

    void Sim::pushI16(uint8_t* p, int16_t v) const
    {
        pushU16(p, static_cast<uint16_t>(v));
    }

    size_t Sim::buildStatusFrame(uint8_t* out, uint32_t nowMs)
    {
        const uint16_t up = static_cast<uint16_t>((nowMs - bootMs_) & 0xFFFF);
        const uint8_t flags = (travelCalibrated_ ? 0x01 : 0) | (focReady_ ? 0x02 : 0) |
                              (block_ != 0 ? 0x04 : 0) | (config_.imuPresent ? 0x08 : 0);
        out[0] = 0x01;
        out[1] = nextSeq(1);
        pushU16(out + 2, up);
        out[4] = static_cast<uint8_t>((state_ & 0x0F) | ((object_ & 0x0F) << 4));
        out[5] = flags;
        out[6] = fault_;
        out[7] = static_cast<uint8_t>(block_ & 0xFF);
        pushU16(out + 8, static_cast<uint16_t>(clampf(std::lround(opening_ * 100.0f), 0, 65535)));
        pushI16(out + 10, static_cast<int16_t>(std::lround(clampf(currentA_ * 1000.0f, -32768, 32767))));
        pushU16(out + 12, static_cast<uint16_t>(std::lround(clampf(forceN() * 100.0f, 0, 65535))));
        pushU16(out + 14, static_cast<uint16_t>(std::lround(clampf(busV_ * 1000.0f, 0, 65535))));
        pushI16(out + 16, static_cast<int16_t>(std::lround(clampf(tempC_ * 100.0f, -32768, 32767))));
        return 18;
    }

    size_t Sim::buildAttitudeFrame(uint8_t* out)
    {
        const uint16_t up = static_cast<uint16_t>(uptimeMs_ & 0xFFFF);
        float accMag = std::sqrt(accX_ * accX_ + accY_ * accY_ + accZ_ * accZ_);
        out[0] = 0x02;
        out[1] = nextSeq(2);
        pushU16(out + 2, up);
        pushI16(out + 4, static_cast<int16_t>(std::lround(clampf(roll_ * 100.0f, -32768, 32767))));
        pushI16(out + 6, static_cast<int16_t>(std::lround(clampf(pitch_ * 100.0f, -32768, 32767))));
        pushI16(out + 8, static_cast<int16_t>(std::lround(clampf(yaw_ * 100.0f, -32768, 32767))));
        pushI16(out + 10, static_cast<int16_t>(std::lround(clampf(gx_ * 10.0f, -32768, 32767))));
        pushI16(out + 12, static_cast<int16_t>(std::lround(clampf(gy_ * 10.0f, -32768, 32767))));
        pushI16(out + 14, static_cast<int16_t>(std::lround(clampf(gz_ * 10.0f, -32768, 32767))));
        pushU16(out + 16, static_cast<uint16_t>(std::lround(clampf(accMag * 100.0f, 0, 65535))));
        return 18;
    }

    size_t Sim::buildSyncFrame(uint8_t* out, uint32_t nowMs)
    {
        const uint32_t up = nowMs - bootMs_;
        const uint8_t flags = (travelCalibrated_ ? 0x01 : 0) | (focReady_ ? 0x02 : 0) |
                              (block_ != 0 ? 0x04 : 0) | (config_.imuPresent ? 0x08 : 0);
        out[0] = 0x03;
        out[1] = nextSeq(3);
        out[2] = static_cast<uint8_t>(up & 0xFF);
        out[3] = static_cast<uint8_t>((up >> 8) & 0xFF);
        out[4] = static_cast<uint8_t>((up >> 16) & 0xFF);
        out[5] = static_cast<uint8_t>((up >> 24) & 0xFF);
        out[6] = static_cast<uint8_t>(streamHz_);
        out[7] = flags;
        return 8;
    }

    size_t Sim::buildLedFrame(uint8_t* out, uint32_t nowMs)
    {
        const uint16_t up = static_cast<uint16_t>((nowMs - bootMs_) & 0xFFFF);
        const uint8_t* rgb = renderLeds(nowMs);
        out[0] = 0x04;
        out[1] = nextSeq(4);
        pushU16(out + 2, up);
        out[4] = kLedCount;
        std::memcpy(out + 5, rgb, kLedCount * 3);
        return 5 + kLedCount * 3;
    }

    int Sim::ledModeAt(uint32_t) const
    {
        if (ledManual_) return 0;
        if (block_ == 5) return 10; // setup
        if (block_ >= 1 && block_ <= 4) return 8; // blocked
        if (fault_ != 0 || state_ == 6) return 7;
        switch (state_)
        {
            case 1: return 4; // idle
            case 2:
            case 5: return 5; // moving
            case 3:
            case 4: return 6; // holding
            case 0: return 9; // standby
            default: return 9;
        }
    }

    const uint8_t* Sim::renderLeds(uint32_t nowMs)
    {
        const uint32_t t = nowMs - bootMs_;
        float r[kLedCount], g[kLedCount], b[kLedCount];
        for (int i = 0; i < kLedCount; i++) r[i] = g[i] = b[i] = 0.0f;

        auto fill = [&](float rr, float gg, float bb, float k) {
            for (int i = 0; i < kLedCount; i++)
            {
                r[i] = rr * k;
                g[i] = gg * k;
                b[i] = bb * k;
            }
        };

        const int mode = ledModeAt(nowMs);

        if (mode == 5)
        {
            // moving：蓝色弧长 = 开度，弧头提亮
            const float lit = clampf(opening_ / 100.0f, 0.0f, 1.0f) * kLedCount;
            for (int i = 0; i < kLedCount; i++)
            {
                float pos = static_cast<float>(i);
                if (pos < lit)
                {
                    float tail = 0.35f + 0.65f * (lit > 0 ? pos / lit : 0);
                    float head = (lit - pos < 1.2f) ? 1.15f : 1.0f;
                    r[i] = 24.0f * tail * head;
                    g[i] = 96.0f * tail * head;
                    b[i] = 255.0f * tail * head;
                }
                else
                {
                    r[i] = 3.0f;
                    g[i] = 6.0f;
                    b[i] = 12.0f;
                }
            }
        }
        else if (mode == 4)
        {
            float breath = 0.85f - 0.55f * pulse(t, 4000, 1500, 1000);
            fill(40.0f, 255.0f, 70.0f, breath);
        }
        else if (mode == 6)
        {
            // 每 2.4 s 两次暗脉冲（约 110 ms/次，降到 16%）
            float dim = 1.0f;
            uint32_t p = t % 2400;
            auto dip = [&](uint32_t start) {
                if (p >= start && p < start + 110)
                {
                    float x = static_cast<float>(p - start) / 110.0f;
                    float tri = 1.0f - std::fabs(x * 2.0f - 1.0f);
                    dim = std::min(dim, 1.0f - 0.84f * tri);
                }
            };
            dip(300);
            dip(520);
            fill(255.0f, 140.0f, 36.0f, dim);
        }
        else if (mode == 7)
        {
            fill(255.0f, 30.0f, 24.0f, (t % 1000) < 500 ? 1.0f : 0.0f);
        }
        else if (mode == 8)
        {
            // 闪码：reason 下，每下 150 ms、间隔 170 ms、停 1500 ms
            int blinks = (block_ >= 1 && block_ <= 4) ? block_ : 1;
            uint32_t cycle = 1500 + static_cast<uint32_t>(blinks) * 320;
            uint32_t p = t % cycle;
            bool on = false;
            for (int i = 0; i < blinks; i++)
            {
                uint32_t start = static_cast<uint32_t>(i) * 320;
                if (p >= start && p < start + 150)
                {
                    on = true;
                    break;
                }
            }
            fill(255.0f, 24.0f, 20.0f, on ? 1.0f : 0.0f);
        }
        else if (mode == 10)
        {
            // setup：品红 1.6 s 心跳（220 ms 起、620 ms 落、底光 10%）
            float k = 0.10f + 0.90f * pulse(t, 1600, 0, 840);
            fill(255.0f, 40.0f, 220.0f, k);
        }
        else if (mode == 9)
        {
            fill(46.0f, 46.0f, 46.0f, 1.0f);
        }

        // 自动动效整体按 peak 缩放
        const float peak = static_cast<float>(ledPeak_) / 255.0f;
        for (int i = 0; i < kLedCount; i++)
        {
            r[i] *= peak;
            g[i] *= peak;
            b[i] *= peak;
        }

        // ledma 电流预算（每通道满量程约 20 mA）
        if (ledMa_ > 0)
        {
            float sumMa = 0;
            for (int i = 0; i < kLedCount; i++) sumMa += (r[i] + g[i] + b[i]) / 255.0f * 20.0f;
            if (sumMa > static_cast<float>(ledMa_))
            {
                float s = static_cast<float>(ledMa_) / sumMa;
                for (int i = 0; i < kLedCount; i++)
                {
                    r[i] *= s;
                    g[i] *= s;
                    b[i] *= s;
                }
            }
        }

        // 写入物理灯序：手动色覆盖
        for (int p = 0; p < kLedCount; p++)
        {
            float rr, gg, bb;
            if (ledManual_)
            {
                bool on = (ledManualIndex_ < 0 || ledManualIndex_ >= kLedCount || ledManualIndex_ == p);
                rr = on ? ledManualR_ : 0;
                gg = on ? ledManualG_ : 0;
                bb = on ? ledManualB_ : 0;
            }
            else
            {
                int idx = p;
                if (ledRev_) idx = kLedCount - 1 - idx;
                idx = (idx + ledOff_) % kLedCount;
                rr = r[idx];
                gg = g[idx];
                bb = b[idx];
            }
            leds_[p * 3 + 0] = static_cast<uint8_t>(clampf(std::lround(rr), 0, 255));
            leds_[p * 3 + 1] = static_cast<uint8_t>(clampf(std::lround(gg), 0, 255));
            leds_[p * 3 + 2] = static_cast<uint8_t>(clampf(std::lround(bb), 0, 255));
        }
        return leds_;
    }
} // namespace EASY_PICKER