# EventBus Specification

> **Parent Document**: [README.md](../README.md)

This document describes the EventBus architecture, event definitions, and usage patterns for inter-component communication.

---

## 📋 Table of Contents

- [🎯 Overview](#-overview)
- [📦 Event Types](#-event-types)
- [🔧 Usage Patterns](#-usage-patterns)
- [📝 Event Definitions](#-event-definitions)
- [🎨 Best Practices](#-best-practices)

---

## 🎯 Overview

The **EventBus** is a global publish-subscribe message bus that enables **loose coupling** between components. It is the **only** allowed mechanism for inter-layer and inter-component communication.

### Key Features

- **Type-safe**: Events are strongly typed
- **Thread-safe**: Safe for use in multi-threaded environments
- **Efficient**: Minimal overhead for event dispatch
- **Flexible**: Support for both synchronous and asynchronous event handling

### Architecture

```
┌─────────────────────────────────────────────────────────────┐
│                        EventBus                              │
├─────────────────────────────────────────────────────────────┤
│  ┌─────────────────┐  ┌─────────────────┐  ┌─────────────┐ │
│  │  Event Queue    │  │  Subscriber     │  │  Event      │ │
│  │  (Priority)     │  │  Registry       │  │  Factory    │ │
│  └─────────────────┘  └─────────────────┘  └─────────────┘ │
└─────────────────────────────────────────────────────────────┘
                              │
              ┌───────────────┼───────────────┐
              ▼               ▼               ▼
    ┌─────────────┐   ┌─────────────┐   ┌─────────────┐
    │  Publisher  │   │  Subscriber │   │  Subscriber │
    │   (App)     │   │  (Service)  │   │   (HAL)     │
    └─────────────┘   └─────────────┘   └─────────────┘
```

---

## 📦 Event Types

### Event Categories

| Category | Prefix | Description | Example |
|----------|--------|-------------|---------|
| **System** | `SYS_` | System-level events | `SYS_INIT_COMPLETE` |
| **Input** | `INPUT_` | User input events | `INPUT_TOUCH`, `INPUT_BUTTON` |
| **UI** | `UI_` | UI-related events | `UI_SCREEN_CHANGE`, `UI_REFRESH` |
| **Service** | `SVC_` | Service-specific events | `SVC_BATTERY_UPDATE`, `SVC_MUSIC_PLAY` |
| **Hardware** | `HW_` | Hardware state events | `HW_BATTERY_LEVEL`, `HW_SD_CARD_INSERT` |
| **Network** | `NET_` | Network events | `NET_BLE_CONNECTED`, `NET_BLE_DISCONNECTED` |
| **Alarm** | `ALARM_` | Alarm-related events | `ALARM_TRIGGERED`, `ALARM_SNOOZE` |
| **Music** | `MUSIC_` | Music player events | `MUSIC_PLAY`, `MUSIC_PAUSE`, `MUSIC_TRACK_CHANGE` |

---

## 🔧 Usage Patterns

### Publishing Events

```cpp
#include "event_bus.h"

// Publish an event
EventBus::getInstance().publish(INPUT_TOUCH, touchData);

// Publish with priority
EventBus::getInstance().publish(SYS_INIT_COMPLETE, nullptr, EventPriority::HIGH);
```

### Subscribing to Events

```cpp
#include "event_bus.h"

class MyService {
public:
    MyService() {
        // Subscribe to events
        EventBus::getInstance().subscribe(INPUT_TOUCH, 
            [this](const EventData* data) { this->handleTouch(data); });
        
        EventBus::getInstance().subscribe(SYS_INIT_COMPLETE,
            [this](const EventData* data) { this->handleInitComplete(); });
    }
    
    ~MyService() {
        // Unsubscribe when destroyed
        EventBus::getInstance().unsubscribe(INPUT_TOUCH, this);
        EventBus::getInstance().unsubscribe(SYS_INIT_COMPLETE, this);
    }

private:
    void handleTouch(const EventData* data) {
        const TouchEventData* touch = static_cast<const TouchEventData*>(data);
        // Process touch event
    }
    
    void handleInitComplete() {
        // System initialization complete
    }
};
```

### Event Data Structures

```cpp
// Example: Touch event data
struct TouchEventData : public EventData {
    uint16_t x;
    uint16_t y;
    TouchAction action;  // PRESS, RELEASE, MOVE, etc.
    uint32_t timestamp;
};

// Example: Battery update event data
struct BatteryEventData : public EventData {
    uint8_t level;       // 0-100%
    bool isCharging;
    uint16_t voltage;    // mV
};
```

---

## 📝 Event Definitions

### System Events

| Event | Data Type | Description | Publisher | Subscribers |
|-------|-----------|-------------|-----------|-------------|
| `SYS_INIT_COMPLETE` | `nullptr` | System initialization complete | `main.cpp` | All services |
| `SYS_ENTER_SLEEP` | `SleepEventData*` | System entering sleep mode | PowerService | All components |
| `SYS_WAKE_UP` | `nullptr` | System waking up from sleep | PowerService | All components |
| `SYS_LOW_BATTERY` | `BatteryEventData*` | Battery level critically low | BatteryService | UIService, NotificationService |

### Input Events

| Event | Data Type | Description | Publisher | Subscribers |
|-------|-----------|-------------|-----------|-------------|
| `INPUT_TOUCH` | `TouchEventData*` | Touch screen interaction | Touch Driver | UIService |
| `INPUT_BUTTON_PRESS` | `ButtonEventData*` | Physical button press | Button Driver | UIService, Apps |
| `INPUT_BUTTON_RELEASE` | `ButtonEventData*` | Physical button release | Button Driver | UIService, Apps |
| `INPUT_GESTURE` | `GestureEventData*` | Touch gesture detected | Touch Driver | UIService |

### UI Events

| Event | Data Type | Description | Publisher | Subscribers |
|-------|-----------|-------------|-----------|-------------|
| `UI_SCREEN_CHANGE` | `ScreenEventData*` | Screen transition | App Framework | Display HAL |
| `UI_REFRESH_REQUEST` | `nullptr` | Request screen refresh | Any component | Display HAL |
| `UI_NOTIFICATION_SHOW` | `NotificationEventData*` | Show notification | NotificationService | UIService |
| `UI_NOTIFICATION_HIDE` | `nullptr` | Hide notification | NotificationService | UIService |
| `UI_THEME_CHANGE` | `ThemeEventData*` | Theme changed | SettingsService | UIService |

### Service Events

| Event | Data Type | Description | Publisher | Subscribers |
|-------|-----------|-------------|-----------|-------------|
| `SVC_BATTERY_UPDATE` | `BatteryEventData*` | Battery level updated | BatteryService | UIService, NotificationService |
| `SVC_TIME_UPDATE` | `TimeEventData*` | Time changed | RTCService | ClockApp, AlarmService |
| `SVC_MUSIC_PLAY` | `MusicEventData*` | Music playback started | MusicService | UIService |
| `SVC_MUSIC_PAUSE` | `MusicEventData*` | Music playback paused | MusicService | UIService |
| `SVC_MUSIC_TRACK_CHANGE` | `MusicEventData*` | Track changed | MusicService | UIService |
| `SVC_ALARM_TRIGGER` | `AlarmEventData*` | Alarm triggered | AlarmService | RingApp, NotificationService |
| `SVC_BLE_CONNECT` | `BleEventData*` | BLE connected | BleService | UIService |
| `SVC_BLE_DISCONNECT` | `BleEventData*` | BLE disconnected | BleService | UIService |

---

## 🎨 Best Practices

### ✅ DO

1. **Use descriptive event names**: `INPUT_TOUCH_PRESS` instead of `EVENT_1`
2. **Keep event data minimal**: Only include necessary information
3. **Use const references**: For event data to avoid copies
4. **Unsubscribe when done**: Always unsubscribe in destructor
5. **Handle events quickly**: Process events asynchronously if they take time
6. **Use appropriate priority**: System-critical events should have higher priority

### ❌ DON'T

1. **Don't use events for synchronous communication**: Events are asynchronous
2. **Don't block in event handlers**: This blocks the event dispatch thread
3. **Don't publish events from within event handlers**: Can cause reentrancy issues
4. **Don't assume event order**: Events may arrive out of order
5. **Don't use global state in event handlers**: Keep handlers stateless

### Event Priority Guidelines

| Priority | Use Case |
|----------|----------|
| **CRITICAL** | System shutdown, hardware errors |
| **HIGH** | System initialization, time-sensitive events |
| **NORMAL** | User input, regular updates |
| **LOW** | Background tasks, non-urgent updates |

---

## 🔗 Related Documentation

- [Architecture Guide](architecture.md) - Overall system architecture
- [Hardware Documentation](hardware.md) - Hardware specifications
- [Main README](../README.md) - Project overview
