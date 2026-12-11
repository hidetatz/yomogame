#pragma once

#include <Arduino.h>

#include "board.h"

#include <Wire.h>

namespace power {

// Battery voltage -> percentage. Measured on this device (EEMB LP103454,
// 2000mAh): a full charge running Super Mario World on battery, BATV every
// 10s; each point is the share of that 12.7h run left once the reading first
// fell to the voltage. So the curve is for a running device (SNES load); the
// menus draw less and read a little higher. 0% is the low-battery shutdown
// (Power::kShutdownMv), with about 8 minutes of play still left in the cell.
// Reads high while charging.
inline int percent_from_mv(int mv) {
  static constexpr struct { int mv, pct; } kCurve[] = {
    {3560, 0}, {3600, 1}, {3640, 2}, {3680, 10}, {3700, 15}, {3720, 19},
    {3740, 25}, {3760, 31}, {3780, 37}, {3800, 45}, {3820, 51}, {3840, 56},
    {3860, 61}, {3880, 65}, {3900, 68}, {3940, 73}, {3980, 80}, {4020, 85},
    {4060, 90}, {4100, 95}, {4140, 100},
  };
  constexpr int n = sizeof(kCurve) / sizeof(kCurve[0]);
  if (mv <= kCurve[0].mv) return 0;
  for (int i = 1; i < n; i++) {
    if (mv < kCurve[i].mv) {
      const auto& a = kCurve[i - 1];
      const auto& b = kCurve[i];
      return a.pct + (mv - a.mv) * (b.pct - a.pct) / (b.mv - a.mv);
    }
  }
  return 100;
}

struct Status {
  bool valid{false};       // false until the first successful read
  int battery_mv{0};       // this poll's reading
  int percent{0};          // for display: see Power::update_percent()
  bool usb_power{false};
  bool charging{false};
  // raw, for logging (BATTERY_LOG)
  int sys_mv{0};           // REG0F: the system rail
  int charge_ma{0};        // REG12: charge current (0 on battery)
  int chrg_stat{0};        // REG0B CHRG_STAT: 0 not charging, 1 pre, 2 fast, 3 done
};

// BQ25895 charger (U2) over I2C. Register settings and the reasons for them
// are in design_v2.md sec 1.1-1.2.
//
// The charger keeps its registers as long as the battery is connected, but
// they go back to defaults when the battery is swapped, and the input-current
// limit can be reset by input-source detection. So begin() writes them once
// and poll() re-checks them every time, rewriting any that drifted.
class Power {
  public:
    void begin() {
      Wire.begin(board::pinI2cSda, board::pinI2cScl, 400000);
      uint8_t id;
      if (!read(kRegPartInfo, id)) {
        Serial.println("[power] BQ25895 not responding on I2C");
        return;
      }
      // REG14 PN[5:3] = 111 for BQ25895.
      present_ = ((id >> 3) & 0x7) == 0x7;
      Serial.printf("[power] REG14=0x%02X (%s)\n", id, present_ ? "BQ25895" : "unexpected part");
      if (!present_) return;
      apply_settings();
      // First reading: wait for the conversion (CONV_START self-clears when
      // done) so the first poll() doesn't see a stale/zero BATV.
      start_conversion();
      uint8_t v;
      for (int i = 0; i < 100 && read(kRegCtrl2, v) && (v & kConvStart); i++) delay(10);
    }

    // Call every few seconds (from one task only: Wire is not shared).
    void poll() {
      if (!present_) return;
      apply_settings();

      log_faults();

      uint8_t batv, stat, sysv, ichgr;
      if (read(kRegBatv, batv) && read(kRegStatus, stat)) {
        if (read(kRegSysv, sysv)) status_.sys_mv = 2304 + (sysv & 0x7F) * 20;
        if (read(kRegIchgr, ichgr)) status_.charge_ma = (ichgr & 0x7F) * 50;
        // REG0E BATV[6:0]: 2.304V + 20mV/LSB (from the conversion started
        // last poll; one-shot conversions take well under a second).
        // Reads 0 (2.304V) when the ADC has nothing for us: seen once the
        // battery is down to about 3.50V on battery, where it stays even
        // after a reboot. That is below kShutdownMv, so it counts as low.
        status_.battery_mv = 2304 + (batv & 0x7F) * 20;
        // REG0B: VBUS_STAT[7:5], CHRG_STAT[4:3], PG_STAT[2]
        status_.usb_power = (stat >> 2) & 1;
        uint8_t chrg = (stat >> 3) & 0x3;
        status_.charging = chrg == 1 || chrg == 2;   // pre-charge / fast charge
        status_.chrg_stat = chrg;
        update_percent();
        status_.valid = true;

        if (stat != last_stat_) {
          last_stat_ = stat;
          // VBUS_STAT should read 101 (Unknown Adapter) with USB in, since
          // D+/D- aren't connected to the charger (design_v2.md sec 1.2).
          Serial.printf("[power] REG0B=0x%02X VBUS_STAT=%d CHRG_STAT=%d PG=%d, %dmV\n",
                        stat, stat >> 5, chrg, status_.usb_power, status_.battery_mv);
        }
      }
      start_conversion();

      // Low-battery count: only on battery (USB in means it is charging back).
      if (status_.valid && !status_.usb_power && status_.battery_mv < kShutdownMv) low_count_++;
      else low_count_ = 0;
    }

    Status status() const { return status_; }

    // True once the battery has read below kShutdownMv on several polls in a
    // row (a single low reading can be a dip under a speaker peak).
    bool low_battery_shutdown_due() const { return low_count_ >= kShutdownPolls; }

    // Disconnect the battery (BATFET off). Everything powers down, including
    // with the power switch ON; plugging in USB turns the BATFET back on.
    // Long-term storage should use this too (design_v2.md sec 1.4/1.6).
    // delayed: the charger cuts off by itself 10-15s later (tSM_DLY), so it
    // happens even if this chip resets or hangs in the meantime.
    void enter_ship_mode(bool delayed = false) {
      if (!present_) return;
      uint8_t v;
      if (!read(kRegMisc, v)) return;
      if (delayed) v |= kBatfetDly;
      else v &= ~kBatfetDly;
      v |= kBatfetDis;
      write(kRegMisc, v);
    }

  private:
    static constexpr uint8_t kAddr = 0x6A;

    static constexpr uint8_t kRegInput    = 0x00; // EN_HIZ[7] EN_ILIM[6] IINLIM[5:0]
    static constexpr uint8_t kRegCtrl2    = 0x02; // CONV_START[7] ... AUTO_DPDM_EN[0]
    static constexpr uint8_t kRegIchg     = 0x04; // EN_PUMPX[7] ICHG[6:0]
    static constexpr uint8_t kRegTimer    = 0x07; // WATCHDOG[5:4]
    static constexpr uint8_t kRegMisc     = 0x09; // BATFET_DIS[5] BATFET_DLY[3]
    static constexpr uint8_t kRegStatus   = 0x0B;
    static constexpr uint8_t kRegFault    = 0x0C; // WATCHDOG[7] BOOST[6] CHRG[5:4] BAT[3] NTC[2:0]
    static constexpr uint8_t kRegBatv     = 0x0E;
    static constexpr uint8_t kRegSysv     = 0x0F; // SYSV[6:0]: 2.304V + 20mV/LSB
    static constexpr uint8_t kRegIchgr    = 0x12; // ICHGR[6:0]: 50mA/LSB
    static constexpr uint8_t kRegPartInfo = 0x14;

    static constexpr uint8_t kConvStart  = 1 << 7;
    static constexpr uint8_t kAutoDpdmEn = 1 << 0;
    static constexpr uint8_t kWatchdog   = 0x3 << 4;
    static constexpr uint8_t kBatfetDis  = 1 << 5;
    static constexpr uint8_t kBatfetDly  = 1 << 3;

    // ICHG 1024mA: 0.5C for the 2000mAh EEMB LP103454. Change this when
    // fitting a different battery (design_v2.md sec 1.6). 64mA/LSB.
    static constexpr int kIchgMa = 1024;
    // IINLIM: 100mA + 50mA/LSB. 1.5A; the ILIM resistor (R7) caps the actual
    // limit at about 1.36A anyway.
    static constexpr int kIinlimMa = 1500;

    // Measured: under SNES load the reading is 3.56V with ~8 minutes left,
    // and the charger's ADC stops reporting at about 3.50V.
    static constexpr int kShutdownMv = 3560;
    static constexpr int kShutdownPolls = 3;

    bool present_{false};
    Status status_;
    uint8_t last_stat_{0xFF};
    uint8_t last_fault_{0};
    int low_count_{0};
    int avg_mv16_{0};      // smoothed battery_mv, x16; 0 = start over
    bool was_usb_{false};

    // The percentage shown:
    //  - USB in: 100 once the charger says the charge is done (CHRG_STAT=3,
    //    which it keeps until it recharges at ~4.1V), else from the voltage,
    //    which reads high while charging, capped at 99.
    //  - On battery: from the voltage smoothed over ~30s (speaker peaks and
    //    20mV steps), and never going up: the cell recovers a little when
    //    the load drops (a menu after a game), which would look like charging.
    //    Starts from what USB showed, so unplugging at 100 comes down gently.
    void update_percent() {
      int mv = status_.battery_mv;
      if (status_.usb_power) {
        avg_mv16_ = 0;
        status_.percent = status_.chrg_stat == 3 ? 100 : min(percent_from_mv(mv), 99);
      } else {
        if (avg_mv16_ == 0 || was_usb_) avg_mv16_ = mv * 16;
        avg_mv16_ += mv - avg_mv16_ / 16;   // EMA, 1/16 per 3s poll
        int p = percent_from_mv(avg_mv16_ / 16);
        status_.percent = status_.valid ? min(p, status_.percent) : p;
      }
      was_usb_ = status_.usb_power;
    }

    void apply_settings() {
      // REG07: WATCHDOG=00 (disabled). Otherwise the charger reverts ICHG etc.
      // to defaults 40s after the last I2C write.
      update(kRegTimer, kWatchdog, 0);
      // REG02: AUTO_DPDM_EN=0, so a USB plug-in doesn't redo detection and
      // drop IINLIM back to 500mA.
      update(kRegCtrl2, kAutoDpdmEn, 0);
      update(kRegIchg, 0x7F, (uint8_t)(kIchgMa / 64));
      update(kRegInput, 0x3F, (uint8_t)((kIinlimMa - 100) / 50));
    }

    // REG0C latches faults until read, so the first read reports what happened
    // since the last poll and the second the current state. Logged only when
    // either is non-zero or changes; the STAT LED blinks at 1Hz on a fault.
    void log_faults() {
      uint8_t latched, now;
      if (!read(kRegFault, latched) || !read(kRegFault, now)) return;
      if (latched == 0 && now == last_fault_) return;
      last_fault_ = now;
      Serial.printf("[power] REG0C latched=0x%02X now=0x%02X (CHRG_FAULT=%d BAT_FAULT=%d NTC_FAULT=%d)\n",
                    latched, now, (latched >> 4) & 0x3, (latched >> 3) & 1, latched & 0x7);
    }

    // One-shot ADC conversion; the result is read on the next poll.
    void start_conversion() {
      uint8_t v;
      if (read(kRegCtrl2, v)) write(kRegCtrl2, v | kConvStart);
    }

    // Read-modify-write that only writes when the field differs.
    void update(uint8_t reg, uint8_t mask, uint8_t value) {
      uint8_t v;
      if (!read(reg, v)) return;
      uint8_t nv = (v & ~mask) | (value & mask);
      if (nv == v) return;
      write(reg, nv);
      Serial.printf("[power] REG%02X 0x%02X -> 0x%02X\n", reg, v, nv);
    }

    bool read(uint8_t reg, uint8_t& out) {
      Wire.beginTransmission(kAddr);
      Wire.write(reg);
      if (Wire.endTransmission(false) != 0) return false;
      if (Wire.requestFrom(kAddr, (uint8_t)1) != 1) return false;
      out = Wire.read();
      return true;
    }

    bool write(uint8_t reg, uint8_t value) {
      Wire.beginTransmission(kAddr);
      Wire.write(reg);
      Wire.write(value);
      return Wire.endTransmission() == 0;
    }
};

} // namespace power
