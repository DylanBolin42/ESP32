# ESP32-S3 Desktop Terminal Firmware

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.x-blue.svg)](https://docs.espressif.com/projects/esp-idf/en/latest/)
[![LVGL](https://img.shields.io/badge/LVGL-9.x-green.svg)](https://lvgl.io/)

> **English** | [中文](README_zh.md)

**A highly extensible, modular firmware for Waveshare ESP32-S3-Touch-AMOLED-1.8 development board**

---

## 📋 Table of Contents

- [🎯 Overview](#-overview)
- [✨ Features](#-features)
- [🚀 Quick Start](#-quick-start)
- [📦 Project Structure](#-project-structure)
- [🏗️ Architecture](#-architecture)
- [📖 Documentation](#-documentation)
- [🤝 Contributing](#-contributing)
- [📜 License](#-license)
- [📞 Contact](#-contact)

---

## 🎯 Overview

This firmware transforms the **Waveshare ESP32-S3-Touch-AMOLED-1.8** into a versatile desktop terminal with **FIDO2/CTAP2.1 passkey authentication** capabilities. Built on the **ESP-IDF framework** with **LVGL** for graphics, it features a modular, layered architecture for maximum extensibility.

---

## ✨ Features

### 🔐 Security & Authentication
- **FIDO2 / CTAP2.1 Passkey Authenticator**
  - USB HID interface for seamless authentication
  - On-screen user presence confirmation
  - Secure key storage using eFuse

### 💻 Desktop Terminal Functions
- **Clock Home Screen** - Time display with configurable settings
- **Application Menu** - Easy navigation between features
- **Control Center** - Adjust brightness, volume, battery, and Bluetooth
- **Countdown Timer** - Configurable countdown with notifications
- **Stopwatch** - Precise time measurement
- **Alarm Clock** - Multiple alarms with repeat settings
- **SD Card Music Player** - MP3 playback with metadata support (M4A metadata only)

### 🔧 Technical Capabilities
- Modular layered architecture
- Event-driven communication via EventBus
- LVGL graphics with partial rendering optimization
- Touch interface support
- MicroSD card support (FAT32 & exFAT)
- BLE connectivity
- Battery management

---

## 🚀 Quick Start

### Prerequisites

- ESP-IDF v5.x
- Python 3.12+
- CMake
- Ninja

### Build & Flash

```bash
# Set up environment
export PATH=/usr/bin:$PATH
. $IDF_PATH/export.sh
idf.py set-target esp32s3

# Build the firmware
idf.py build

# Flash and monitor
idf.py -p /dev/ttyACM0 flash monitor

# For USB HID variant (no serial console)
idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hid" build
idf.py -p /dev/ttyACM0 flash
```

### Manual Flashing

```bash
# Enter download mode: long-press PWR ~6s, hold BOOT, tap PWR, release BOOT
# Verify: lsusb | grep 303a should show 303a:1001 (download mode)
python -m esptool --chip esp32s3 -p /dev/ttyACM0 \
  --before no_reset --after watchdog_reset \
  write_flash "@flash_args"
```

For detailed hardware information and pinout, see [Hardware Documentation](docs/hardware.md).

---

## 📦 Project Structure

```
ESP32/
├── CLAUDE.md              # AI assistant configuration
├── CONTRIBUTING.md        # Contribution guidelines
├── LICENSE                # MIT License
├── README.md              # Project overview (this file)
├── README_zh.md           # Chinese documentation
├── firmware/              # Main firmware directory
│   ├── CMakeLists.txt     # Top-level build configuration
│   ├── partitions.csv     # Flash partition table
│   ├── sdkconfig.defaults # Default ESP-IDF configuration
│   ├── sdkconfig.hid      # USB HID configuration
│   ├── main/              # System entry and CTAP2 glue code
│   │   ├── main.cpp
│   │   ├── ctap2_glue.c
│   │   ├── ctap2_usb_glue.c
│   │   └── ctap2_serial_debug.c
│   └── components/        # All software components
│       ├── board/         # Board Support Package (BSP)
│       ├── drivers/       # Hardware drivers
│       ├── hal_layer/     # Hardware Abstraction Layer
│       ├── ctap2/         # FIDO2/CTAP2.1 protocol stack
│       ├── mkek/          # Device master key provisioning
│       ├── event_bus/     # Global event bus
│       ├── services/      # Service layer
│       ├── app_framework/ # Application framework
│       └── apps/          # Application layer
└── docs/                  # Technical documentation
    ├── architecture.md    # Software architecture details
    ├── hardware.md        # Hardware specifications & pinout
    ├── event_bus.md       # Event bus specifications
    ├── ui_framework.md    # UI framework & LVGL integration
    ├── partitions.md      # Partition table explanations
    ├── mkek-provisioning.md # Master key provisioning guide
    └── superpowers/       # Design specifications & plans
        ├── specs/
        └── plans/
```

---

## 🏗️ Architecture

The system follows a **strict layered architecture** with clear separation of concerns:

```
App Layer → Service Layer → HAL Layer → Driver Layer → Board/BSP
```

### Layering Rules (Strictly Enforced)

1. **No cross-layer calls**: Applications cannot directly access HAL, drivers, or GPIO
2. **Event-driven communication**: All inter-layer communication via EventBus (pub/sub model)
3. **Dependency declaration**: Dependencies declared via `REQUIRES` in component `CMakeLists.txt`

For detailed architecture documentation, see [Architecture Guide](docs/architecture.md).

---

## 📖 Documentation

### 📚 Guides
| Document | Description |
|----------|-------------|
| [CONTRIBUTING.md](CONTRIBUTING.md) | Development guidelines and layering rules |
| [docs/hardware.md](docs/hardware.md) | Hardware specifications, pinout, and I2C device addresses |
| [docs/architecture.md](docs/architecture.md) | Detailed software architecture and layering |
| [docs/event_bus.md](docs/event_bus.md) | Event bus specifications and usage patterns |
| [docs/ui_framework.md](docs/ui_framework.md) | UI framework and LVGL integration guide |
| [docs/partitions.md](docs/partitions.md) | Flash partition table explanations |

### 🎯 Design Specifications
| Document | Description |
|----------|-------------|
| [docs/mkek-provisioning.md](docs/mkek-provisioning.md) | Device master key provisioning guide |
| [docs/superpowers/specs/2026-10-03-amoled-security-prompt-design.md](docs/superpowers/specs/2026-10-03-amoled-security-prompt-design.md) | Security prompt UI design |
| [docs/superpowers/specs/2026-10-03-mkek-hardening-design.md](docs/superpowers/specs/2026-10-03-mkek-hardening-design.md) | Master key hardening design |
| [docs/superpowers/specs/2026-11-15-desktop-terminal-apps.md](docs/superpowers/specs/2026-11-15-desktop-terminal-apps.md) | Desktop terminal application design |

### 📅 Development Plans
| Document | Description |
|----------|-------------|
| [docs/superpowers/plans/2026-10-03-mkek-hardening.md](docs/superpowers/plans/2026-10-03-mkek-hardening.md) | Master key hardening implementation plan |
| [docs/superpowers/plans/2026-10-17-remove-fake-fido2-path.md](docs/superpowers/plans/2026-10-17-remove-fake-fido2-path.md) | FIDO2 path cleanup plan |

---

## 🤝 Contributing

We welcome contributions! Please read [CONTRIBUTING.md](CONTRIBUTING.md) for:

- 📋 Layering rules and architecture constraints
- 🎨 Code style guidelines
- 📝 Commit message conventions
- 🔄 Pull request process

### Quick Contribution Guide

1. Fork the repository
2. Create a feature branch (`git checkout -b feature/amazing-feature`)
3. Follow the [layering rules](#-architecture)
4. Test your changes thoroughly
5. Submit a pull request

---

## 📜 License

This project is licensed under the **MIT License** - see the [LICENSE](LICENSE) file for details.

---

## 📞 Contact

For questions, issues, or feature requests:
- Open a [GitHub Issue](https://github.com/DylanBolin42/ESP32/issues)
- Check existing discussions

---

*Built with ❤️ using [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) and [LVGL](https://lvgl.io/)*
