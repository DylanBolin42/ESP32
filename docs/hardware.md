# Hardware Documentation

> **Parent Document**: [README.md](../README.md)

This document contains detailed hardware specifications, pinout information, and I2C device addresses for the **Waveshare ESP32-S3-Touch-AMOLED-1.8** development board.

---

## 📋 Table of Contents

- [🔧 Hardware Specifications](#-hardware-specifications)
- [📊 Pinout Table](#-pinout-table)
- [⚠️ Important Notes](#-important-notes)

---

## 🔧 Hardware Specifications

### Component Overview

The development board integrates the following main components:

| Component | Model | Interface | Notes |
|-----------|-------|-----------|-------|
| **MCU** | ESP32-S3R8 | - | Dual-core LX7, 8MB PSRAM, 16MB Flash, USB OTG |
| **Display** | 1.8" AMOLED | QSPI | 368×448 pixels, CO5300 controller |
| **Touch Controller** | FT3168 | I2C `0x38` | Capacitive touch panel |
| **IO Expander** | TCA9554 | I2C `0x20` | Controls display reset and touch power |
| **PMIC** | AXP2101 | I2C `0x34` | Power management IC |
| **RTC** | PCF85063 | I2C `0x51` | Real-time clock |
| **Audio Codec** | ES8311 | I2C `0x18` + I2S | DAC/ADC for audio input/output |
| **IMU** | QMI8658 | I2C `0x6B` | 6-axis accelerometer/gyroscope |
| **microSD** | - | SDMMC 1-bit | GPIO 1/2/3, Mount point: `/sdcard` |
| **BOOT Button** | - | GPIO 0 | Low-level effective, pull down to enter download mode |

### I2C Device Addresses

All I2C devices share the same I2C0 bus:

| Device | I2C Address | Function |
|--------|-------------|----------|
| TCA9554 (IO Expander) | `0x20` | Display reset and touch power control |
| ES8311 (Audio Codec) | `0x18` | Audio DAC/ADC |
| AXP2101 (PMIC) | `0x34` | Power management |
| FT3168 (Touch) | `0x38` | Touch panel controller |
| PCF85063 (RTC) | `0x51` | Real-time clock |
| QMI8658 (IMU) | `0x6B` | 6-axis motion sensor |

---

## 📊 Pinout Table

### Peripheral Pin Assignments

| Function | Bus | GPIO Pins | Notes |
|----------|-----|-----------|-------|
| **I2C Master** | I2C0 | SDA: 15, SCL: 14 | 400 kHz, shared by all I2C devices |
| **LCD Display** | QSPI | CS: 12, PCLK: 11, D0-3: 4-7 | 368×448, no dedicated RST pin |
| **I2S Audio** | I2S0 | MCLK: 16, BCLK: 9, LRCK: 45, DOUT: 8, DIN: 10, PA_EN: 46 | Address `0x18` |
| **microSD** | SDMMC 1-bit | CMD: 1, CLK: 2, D0: 3 | 1-bit mode, Mount point: `/sdcard` |

### Display Interface (QSPI)

| Signal | GPIO | Function |
|--------|------|----------|
| CS | 12 | Chip select |
| PCLK | 11 | Pixel clock |
| D0 | 4 | Data line 0 |
| D1 | 5 | Data line 1 |
| D2 | 6 | Data line 2 |
| D3 | 7 | Data line 3 |

> **Note**: The display uses QSPI interface without a dedicated reset pin. Reset is controlled via TCA9554 IO expander.

### Touch Interface (I2C)

| Signal | GPIO | Function |
|--------|------|----------|
| SDA | 15 | I2C data |
| SCL | 14 | I2C clock |

> **Note**: Touch panel power is controlled via TCA9554 GPIO 0/1/2.

### Audio Interface (I2S + I2C)

| Signal | GPIO | Interface | Function |
|--------|------|-----------|----------|
| MCLK | 16 | I2S0 | Master clock |
| BCLK | 9 | I2S0 | Bit clock |
| LRCK | 45 | I2S0 | Left/right clock (frame sync) |
| DOUT | 8 | I2S0 | Digital audio output (to codec) |
| DIN | 10 | I2S0 | Digital audio input (from codec) |
| PA_EN | 46 | GPIO | Power amplifier enable |

> **Note**: ES8311 codec uses I2C address `0x18` for configuration.

---

## ⚠️ Important Notes

### Historical Pin Conflict Resolution

> **⚠️ Important**: Historical pin definitions had conflicts between QSPI and I2S interfaces. 

The current configuration follows the **official Waveshare BSP** and has been **verified through actual hardware testing**:

- QSPI display uses GPIO 11-12, 4-7
- I2S audio uses GPIO 8-10, 16, 45-46
- I2C uses GPIO 14-15 (shared bus)
- SDMMC uses GPIO 1-3

This configuration ensures all peripherals can operate simultaneously without conflicts.

### Power Management

The AXP2101 PMIC (I2C `0x34`) handles:
- Battery charging
- Power distribution
- System voltage monitoring
- Battery level reporting

### Boot Mode

- **Normal Mode**: Power on normally
- **Download Mode**: Long-press PWR ~6s, hold BOOT, tap PWR, release BOOT
- **Verification**: `lsusb | grep 303a` should show `303a:1001` (download mode)

---

## 🔗 Related Documentation

- [Architecture Guide](architecture.md) - Software layering and design patterns
- [Event Bus Specification](event_bus.md) - Inter-component communication
- [UI Framework Guide](ui_framework.md) - LVGL integration details
- [Main README](../README.md) - Project overview and quick start
