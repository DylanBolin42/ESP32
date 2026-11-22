# Software Architecture

> **Parent Document**: [README.md](../README.md)

This document describes the detailed software architecture of the ESP32-S3 Desktop Terminal Firmware.

---

## 📋 Table of Contents

- [🏗️ Layered Architecture](#-layered-architecture)
- [📜 Layering Rules](#-layering-rules)
- [🔄 Communication Patterns](#-communication-patterns)
- [📦 Component Structure](#-component-structure)
- [🎯 Design Principles](#-design-principles)

---

## 🏗️ Layered Architecture

The system follows a **strict layered architecture** with clear separation of concerns:

```
┌─────────────────────────────────────────┐
│           Application Layer               │
│         (Apps - User-facing features)     │
├─────────────────────────────────────────┤
│           Service Layer                  │
│     (Services - Business logic & state)   │
├─────────────────────────────────────────┤
│           HAL Layer                       │
│     (Hardware Abstraction Layer)          │
├─────────────────────────────────────────┤
│           Driver Layer                    │
│         (Hardware drivers)                │
├─────────────────────────────────────────┤
│           Board/BSP Layer                 │
│     (Board Support Package)               │
└─────────────────────────────────────────┘
```

### Layer Descriptions

| Layer | Responsibility | Access To | Example Components |
|-------|---------------|-----------|-------------------|
| **App Layer** | User-facing applications | Service Layer only | home_app, menu_app, music_app |
| **Service Layer** | Business logic, state management | HAL Layer only | UIService, BatteryService, MusicService |
| **HAL Layer** | Hardware abstraction | Driver Layer only | Display HAL, Audio HAL, Touch HAL |
| **Driver Layer** | Hardware drivers | Board Layer only | amoled_panel, es8311, axp2101 |
| **Board Layer** | Board-specific initialization | Hardware registers | board_config, I2C initialization |

---

## 📜 Layering Rules (Strictly Enforced)

### ❌ Prohibited Actions

1. **No Cross-Layer Calls**
   - ❌ Apps CANNOT include HAL/drivers headers
   - ❌ Apps CANNOT access GPIO/I2C/SPI directly
   - ❌ Services CANNOT include driver headers
   - ❌ Services CANNOT access hardware registers directly

2. **No Direct Hardware Access**
   - All hardware access MUST go through the defined layer hierarchy
   - No exceptions, even for "quick fixes" or "performance reasons"

### ✅ Allowed Actions

1. **Event-Driven Communication Only**
   - ✅ All inter-layer communication via EventBus (pub/sub model)
   - ✅ Services communicate exclusively through EventBus

2. **Dependency Declaration**
   - ✅ All dependencies MUST be declared in `CMakeLists.txt` via `REQUIRES`
   - ✅ Circular dependencies are forbidden

3. **Header Inclusion Rules**
   - ✅ Apps can include: Service headers, App framework headers
   - ✅ Services can include: HAL headers, Other service headers
   - ✅ HAL can include: Driver headers
   - ✅ Drivers can include: Board/BSP headers

---

## 🔄 Communication Patterns

### EventBus Architecture

The **EventBus** is the central communication mechanism for the entire system:

```
┌─────────────┐     ┌─────────────┐     ┌─────────────┐
│   App A     │     │   Service   │     │   Service   │
│             │     │     X       │     │     Y       │
└──────┬──────┘     └──────┬──────┘     └──────┬──────┘
       │                   │                   │
       ▼                   ▼                   ▼
┌─────────────────────────────────────────────────┐
│               Global EventBus                   │
│  ┌─────────────┐  ┌─────────────┐  ┌─────────┐ │
│  │  Event A    │  │  Event B    │  │ Event C │ │
│  └─────────────┘  └─────────────┘  └─────────┘ │
└─────────────────────────────────────────────────┘
       ▲                   ▲                   ▲
       │                   │                   │
┌──────┴──────┐     ┌──────┴──────┐     ┌──────┴──────┐
│   App B     │     │   Service   │     │   Service   │
│             │     │     Z       │     │     W       │
└─────────────┘     └─────────────┘     └─────────────┘
```

### Event Flow Example

```
User Interaction → App Layer → EventBus → Service Layer → EventBus → HAL Layer
```

1. User touches screen
2. Touch driver detects touch → posts `TOUCH_EVENT` to EventBus
3. UI Service subscribes to `TOUCH_EVENT` → processes touch
4. UI Service posts `SCREEN_UPDATE_EVENT` to EventBus
5. Display HAL subscribes to `SCREEN_UPDATE_EVENT` → updates display

---

## 📦 Component Structure

### Directory Layout

```
firmware/
├── CMakeLists.txt              # Top-level CMake build file
├── partitions.csv             # Flash partition table
├── sdkconfig.defaults         # Default configuration
├── main/                      # System entry and CTAP2 glue code
│   ├── main.cpp               # Main application entry
│   ├── ctap2_glue.c           # CTAP2 hardware integration
│   ├── ctap2_usb_glue.c       # USB HID interface
│   └── ctap2_serial_debug.c   # Serial debug interface
│
└── components/
    ├── board/                  # [C/C++] BSP layer
    │   └── include/
    │       └── board_config.h  # Hardware pin definitions
    │
    ├── drivers/                # [C] Hardware drivers
    │   ├── amoled_panel.c      # AMOLED display driver (CO5300)
    │   ├── axp2101.c           # PMIC driver
    │   ├── pcf85063.c          # RTC driver
    │   ├── es8311.c            # Audio codec driver
    │   ├── tca9554.c           # IO expander driver
    │   ├── touch_panel.c       # Touch panel driver
    │   └── sdcard.c            # microSD driver
    │
    ├── hal_layer/              # [C] Hardware Abstraction Layer
    │   └── ...                 # HAL interfaces
    │
    ├── ctap2/                  # [C] FIDO2/CTAP2.1 protocol stack
    │   └── ...                 # CTAP2 core, CBOR, CTAPHID
    │
    ├── mkek/                   # [C] Device master key provisioning
    │   └── ...                 # Key generation and storage
    │
    ├── event_bus/              # [C/C++] Global event bus
    │   └── event_bus.h         # Event definitions
    │
    ├── services/               # [C++] Service layer
    │   ├── services.cpp        # Service initialization
    │   ├── UIService.h         # UI service interface
    │   ├── NotificationService.h # System notifications
    │   ├── BatteryService.h    # Battery management
    │   ├── TimerService.h      # Timer services
    │   ├── MusicService.h      # Music playback
    │   └── BleService.h        # Bluetooth services
    │
    ├── app_framework/          # [C++] Application framework
    │   └── ...                 # App lifecycle management
    │
    └── apps/                   # [C++] Application layer
        ├── home_app.cpp        # Home screen (clock)
        ├── menu_app.cpp        # Application menu
        ├── control_app.cpp     # Control center
        ├── countdown_app.cpp   # Countdown timer
        ├── stopwatch_app.cpp   # Stopwatch
        ├── alarm_app.cpp       # Alarm clock
        ├── music_app.cpp       # Music player
        └── ring_app.cpp        # Alarm ring screen
```

---

## 🎯 Design Principles

### 1. Separation of Concerns

Each layer has a single, well-defined responsibility:
- **Board Layer**: Hardware initialization and board-specific configuration
- **Driver Layer**: Low-level hardware register access
- **HAL Layer**: Hardware-agnostic interfaces
- **Service Layer**: Business logic and state management
- **App Layer**: User interaction and presentation

### 2. Loose Coupling

- Components communicate via EventBus, not direct function calls
- No component should know the internal implementation of another
- Dependencies are declared, not hidden

### 3. Testability

- Layered architecture enables mocking at layer boundaries
- Services can be tested without hardware
- Apps can be tested without services

### 4. Maintainability

- Clear ownership of functionality
- Changes in one layer should not require changes in others
- Easy to add new features without breaking existing ones

### 5. Extensibility

- New apps can be added without modifying existing code
- New hardware can be supported by adding drivers and HAL
- New services can be added without affecting existing apps

---

## 🔗 Related Documentation

- [Hardware Documentation](hardware.md) - Hardware specifications and pinout
- [Event Bus Specification](event_bus.md) - Detailed EventBus usage
- [UI Framework Guide](ui_framework.md) - LVGL integration and UI patterns
- [Main README](../README.md) - Project overview and quick start
