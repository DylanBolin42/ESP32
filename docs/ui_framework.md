# UI Framework & LVGL Integration

> **Parent Document**: [README.md](../README.md)

This document describes the UI framework architecture and LVGL integration for the ESP32-S3 Desktop Terminal.

---

## 📋 Table of Contents

- [🎯 Overview](#-overview)
- [🏗️ UI Architecture](#-ui-architecture)
- [📦 LVGL Integration](#-lvgl-integration)
- [🎨 UI Components](#-ui-components)
- [📱 Screen Management](#-screen-management)
- [🎯 Touch Handling](#-touch-handling)
- [🎨 Theming](#-theming)
- [💡 Performance Optimization](#-performance-optimization)

---

## 🎯 Overview

The UI framework is built on top of **LVGL (Light and Versatile Graphics Library)** version 9.x, providing a rich, responsive user interface for the 1.8" AMOLED display (368×448 pixels).

### Key Features

- **Object-oriented design** for UI components
- **Event-driven** interaction model
- **Partial rendering optimization** for performance
- **Touch interface** support
- **Theme system** for consistent styling
- **Screen management** with navigation stack

---

## 🏗️ UI Architecture

### Layer Structure

```
┌─────────────────────────────────────────────────┐
│                 Application Layer                │
│   ┌─────────────┐  ┌─────────────┐  ┌─────────┐ │
│   │  HomeApp    │  │  MenuApp    │  │  ...    │ │
│   └─────────────┘  └─────────────┘  └─────────┘ │
├─────────────────────────────────────────────────┤
│                 App Framework                    │
│   ┌─────────────────────────────────────────────┐ │
│   │  AppManager  │  ScreenManager  │  UIService │ │
│   └─────────────────────────────────────────────┘ │
├─────────────────────────────────────────────────┤
│                 UI Service Layer                 │
│   ┌─────────────────────────────────────────────┐ │
│   │  UIService  │  NotificationService  │  ...   │ │
│   └─────────────────────────────────────────────┘ │
├─────────────────────────────────────────────────┤
│                 LVGL Adapter                    │
│   ┌─────────────────────────────────────────────┐ │
│   │  lvgl_adapter.c  │  Display HAL  │  Touch  │ │
│   └─────────────────────────────────────────────┘ │
├─────────────────────────────────────────────────┤
│                 LVGL Library                     │
│   ┌─────────────────────────────────────────────┐ │
│   │  Core  │  Widgets  │  Themes  │  ...      │ │
│   └─────────────────────────────────────────────┘ │
└─────────────────────────────────────────────────┘
```

### Component Responsibilities

| Component | Responsibility |
|-----------|---------------|
| **App Layer** | Individual application screens (Home, Menu, Music, etc.) |
| **App Framework** | App lifecycle management, screen navigation |
| **UI Service** | Global UI state, notifications, theming |
| **LVGL Adapter** | LVGL initialization, display/touch integration |
| **LVGL Library** | Graphics rendering, widget library |

---

## 📦 LVGL Integration

### Initialization

The LVGL library is initialized in the **LVGL Adapter** component (`components/third_party/lvgl_adapter.c`):

```c
void lvgl_init(void) {
    // Initialize LVGL
    lv_init();
    
    // Allocate display buffer
    static lv_disp_draw_buf_t draw_buf;
    static lv_color_t buf[DISP_BUF_SIZE];
    lv_disp_draw_buf_init(&draw_buf, buf, NULL, DISP_BUF_SIZE);
    
    // Register display driver
    lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = 368;
    disp_drv.ver_res = 448;
    disp_drv.flush_cb = disp_flush;
    disp_drv.draw_buf = &draw_buf;
    lv_disp_drv_register(&disp_drv);
    
    // Register touch driver
    lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = touch_read;
    lv_indev_drv_register(&indev_drv);
}
```

### Display Configuration

| Parameter | Value | Description |
|-----------|-------|-------------|
| **Resolution** | 368×448 | Display pixels |
| **Color Depth** | 16-bit | RGB565 |
| **Buffer Size** | Configurable | Typically 368×10-20 pixels |
| **Refresh Rate** | ~60Hz | Depends on buffer size |

### Partial Rendering Optimization

To improve performance, the system uses **partial rendering**:

1. **Dirty Area Tracking**: Only redraw areas that have changed
2. **Double Buffering**: Reduce flickering and tearing
3. **Smart Refresh**: Only refresh when necessary

```c
// In display driver
void disp_flush(lv_disp_drv_t *disp_drv, const lv_area_t *area, lv_color_t *color_map) {
    // Only copy the dirty area to the display
    uint32_t width = lv_area_get_width(area);
    uint32_t height = lv_area_get_height(area);
    
    // Use DMA for efficient transfer
    amoled_write_pixels(area->x1, area->y1, area->x2, area->y2, color_map);
    
    // Signal completion
    lv_disp_flush_ready(disp_drv);
}
```

---

## 🎨 UI Components

### Widget Library

The project uses LVGL's built-in widgets with custom styling:

| LVGL Widget | Usage | Custom Widget |
|-------------|-------|---------------|
| `lv_obj_t` | Base object | - |
| `lv_label` | Text display | - |
| `lv_btn` | Buttons | `AppButton` |
| `lv_img` | Images | `AppIcon` |
| `lv_bar` | Progress bars | `BatteryIndicator` |
| `lv_arc` | Circular progress | `VolumeControl` |
| `lv_list` | Lists | `AppList` |
| `lv_slider` | Sliders | `BrightnessSlider` |
| `lv_switch` | Toggle switches | `AppSwitch` |
| `lv_dropdown` | Dropdown menus | - |
| `lv_roller` | Roller selectors | - |
| `lv_keyboard` | Virtual keyboard | - |

### Custom Widgets

```cpp
// Example: AppButton
class AppButton : public UIWidget {
public:
    AppButton(lv_obj_t* parent, const std::string& text, 
              std::function<void()> onClick);
    
    void setIcon(const lv_img_dsc_t* icon);
    void setEnabled(bool enabled);
    void setStyle(ButtonStyle style);

private:
    lv_obj_t* btn;
    lv_obj_t* label;
    lv_obj_t* icon;
};
```

---

## 📱 Screen Management

### Screen Hierarchy

```
                    ┌─────────────┐
                    │   Root      │
                    │   Screen    │
                    └──────┬──────┘
                           │
         ┌─────────────────┼─────────────────┐
         ▼                 ▼                 ▼
   ┌─────────────┐   ┌─────────────┐   ┌─────────────┐
   │   Home      │   │   Menu      │   │   Control   │
   │   Screen    │   │   Screen    │   │   Center    │
   └──────┬──────┘   └──────┬──────┘   └──────┬──────┘
          │                 │                 │
    ┌─────┴─────┐     ┌─────┴─────┐     ┌─────┴─────┐
    ▼           ▼     ▼           ▼     ▼           ▼
┌───────┐ ┌───────┐ ┌───────┐ ┌───────┐ ┌───────┐ ┌───────┐
│Clock  │ │Date   │ │Apps   │ │Settings│ │Bright │ │Volume │
│App    │ │App    │ │List   │ │App     │ │ness   │ │       │
└───────┘ └───────┘ └───────┘ └───────┘ └───────┘ └───────┘
```

### Screen Navigation

```cpp
// AppManager handles screen navigation
class AppManager {
public:
    void pushScreen(App* app);
    void popScreen();
    void replaceScreen(App* app);
    App* getCurrentScreen();
    App* getPreviousScreen();
    
    // Navigation with animation
    void pushScreenWithAnimation(App* app, AnimationType anim);
    void popScreenWithAnimation(AnimationType anim);
};
```

### Screen Lifecycle

```
┌─────────────┐     ┌─────────────┐     ┌─────────────┐
│   Created   │────▶│   Active    │────▶│   Hidden    │
└─────────────┘     └─────────────┘     └─────────────┘
       ▲                   │                   │
       │                   ▼                   ▼
┌──────┴──────┐     ┌─────────────┐     ┌─────────────┐
│  Destroyed  │◀────│   Paused    │◀────│   Resumed   │
└─────────────┘     └─────────────┘     └─────────────┘
```

---

## 🎯 Touch Handling

### Touch Event Flow

```
Touch Panel → Touch Driver → LVGL Input Device → UI Widget → App
```

### Touch Calibration

The touch panel requires calibration for accurate input:

```c
// Touch calibration data (stored in NVS)
typedef struct {
    float a;
    float b;
    float c;
    float d;
    float e;
    float f;
} TouchCalibrationData;

// Apply calibration
void touch_apply_calibration(int16_t* x, int16_t* y) {
    int16_t x_cal = *x;
    int16_t y_cal = *y;
    
    *x = (cal_data.a * x_cal + cal_data.b * y_cal + cal_data.c) / cal_data.f;
    *y = (cal_data.d * x_cal + cal_data.e * y_cal + cal_data.f) / cal_data.f;
}
```

### Gesture Support

| Gesture | Description | Event |
|---------|-------------|-------|
| Tap | Single touch | `INPUT_TOUCH_TAP` |
| Double Tap | Two quick taps | `INPUT_TOUCH_DOUBLE_TAP` |
| Long Press | Press and hold | `INPUT_TOUCH_LONG_PRESS` |
| Swipe Left | Horizontal swipe | `INPUT_TOUCH_SWIPE_LEFT` |
| Swipe Right | Horizontal swipe | `INPUT_TOUCH_SWIPE_RIGHT` |
| Swipe Up | Vertical swipe | `INPUT_TOUCH_SWIPE_UP` |
| Swipe Down | Vertical swipe | `INPUT_TOUCH_SWIPE_DOWN` |
| Pinch | Two-finger pinch | `INPUT_TOUCH_PINCH` |

---

## 🎨 Theming

### Theme System

```cpp
// Theme configuration
struct ThemeConfig {
    lv_color_t primary;
    lv_color_t secondary;
    lv_color_t background;
    lv_color_t text;
    lv_color_t text_muted;
    lv_font_t* font_small;
    lv_font_t* font_medium;
    lv_font_t* font_large;
    uint8_t radius;
    uint8_t padding;
};

// Theme manager
class ThemeManager {
public:
    void applyTheme(ThemeType theme);
    ThemeConfig getCurrentTheme();
    void setCustomTheme(const ThemeConfig& config);
};
```

### Built-in Themes

| Theme | Description | Colors |
|-------|-------------|--------|
| **Light** | Light mode theme | White background, dark text |
| **Dark** | Dark mode theme | Black background, light text |
| **AMOLED** | AMOLED-optimized | True black, vibrant colors |
| **Custom** | User-defined theme | Configurable |

---

## 💡 Performance Optimization

### Optimization Techniques

1. **Partial Rendering**: Only redraw changed areas
2. **Buffer Size Tuning**: Balance between memory usage and refresh rate
3. **Dirty Area Tracking**: LVGL built-in feature
4. **DMA Transfers**: Use DMA for display updates
5. **Double Buffering**: Reduce flickering
6. **Smart Refresh**: Only refresh when visible changes occur

### Performance Metrics

| Metric | Target | Actual |
|--------|--------|--------|
| Refresh Rate | 60 FPS | ~50-60 FPS |
| Memory Usage | < 8MB | ~6-7MB |
| Touch Latency | < 50ms | ~30-40ms |
| Screen Transition | < 100ms | ~50-80ms |

### Benchmarking

```cpp
// Performance monitoring
class UIPerformanceMonitor {
public:
    void startFrame();
    void endFrame();
    float getFPS();
    uint32_t getFrameTime();
    uint32_t getMaxFrameTime();
    uint32_t getMinFrameTime();
};
```

---

## 🔗 Related Documentation

- [Architecture Guide](architecture.md) - Overall system architecture
- [Hardware Documentation](hardware.md) - Hardware specifications
- [Event Bus Specification](event_bus.md) - Inter-component communication
- [Main README](../README.md) - Project overview
