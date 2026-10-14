#pragma once

#include <Arduino.h>

#include "board.h"

#if defined(YOMOGAME_BOARD_V2)
#include <Wire.h>
#endif

namespace power {

// Battery voltage -> percentage. Linear over 3.3-4.2V: crude for a LiPo, but
// both boards use it so the readout is comparable.
inline int percent_from_mv(int mv) {
  return (int)constrain((mv - 3300) * 100 / (4200 - 3300), 0, 100);
}

struct Status {
  bool valid{false};       // false until the first successful read
  int battery_mv{0};
  int percent{0};
  bool usb_power{false};   // V1: unknown, always false
  bool charging{false};    // V1: unknown, always false
};

#if defined(YOMOGAME_BOARD_V1)

// VBAT_SENSE ADC (100k/100k divider off VSYS_SW, design.md).
class Power {
  public:
    void begin() {
      analogReadResolution(12);
      analogSetPinAttenuation(board::pinVbatSense, ADC_11db);
    }

    // Call every few seconds.
    void poll() {
      long sum = 0;
      for (int i = 0; i < kSamples; i++) sum += analogRead(board::pinVbatSense);
      float raw_avg = sum / (float)kSamples;
      int mv = (int)(raw_avg / 4095.0f * 3300.0f * 2.0f); // undo the 100k/100k divider
      status_.valid = true;
      status_.battery_mv = mv;
      status_.percent = percent_from_mv(mv);
    }

    Status status() const { return status_; }

    // No way to cut the battery from firmware on V1 (no ship mode).
    bool low_battery_shutdown_due() const { return false; }
    void enter_ship_mode() {}

  private:
    static constexpr int kSamples = 16; // oversample to smooth out ADC noise
    Status status_;
};

#elif defined(YOMOGAME_BOARD_V2)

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

      uint8_t batv, stat;
      if (read(kRegBatv, batv) && read(kRegStatus, stat)) {
        // REG0E BATV[6:0]: 2.304V + 20mV/LSB (from the conversion started
        // last poll; one-shot conversions take well under a second).
        status_.battery_mv = 2304 + (batv & 0x7F) * 20;
        status_.percent = percent_from_mv(status_.battery_mv);
        // REG0B: VBUS_STAT[7:5], CHRG_STAT[4:3], PG_STAT[2]
        status_.usb_power = (stat >> 2) & 1;
        uint8_t chrg = (stat >> 3) & 0x3;
        status_.charging = chrg == 1 || chrg == 2;   // pre-charge / fast charge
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
    void enter_ship_mode() {
      if (!present_) return;
      uint8_t v;
      if (!read(kRegMisc, v)) return;
      v &= ~kBatfetDly;   // turn off immediately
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
    static constexpr uint8_t kRegBatv     = 0x0E;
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

    static constexpr int kShutdownMv = 3300;
    static constexpr int kShutdownPolls = 3;

    bool present_{false};
    Status status_;
    uint8_t last_stat_{0xFF};
    int low_count_{0};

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

#endif

} // namespace power
