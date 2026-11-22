# Flash Partition Table

> **Parent Document**: [README.md](../README.md)

This document describes the flash partition layout and configuration for the ESP32-S3 Desktop Terminal Firmware.

---

## 📋 Table of Contents

- [🎯 Overview](#-overview)
- [📊 Partition Table](#-partition-table)
- [📦 Partition Descriptions](#-partition-descriptions)
- [⚙️ Configuration](#-configuration)
- [🔧 Customization](#-customization)

---

## 🎯 Overview

The ESP32-S3 has **16MB of external flash** (8MB PSRAM + 8MB Flash) divided into multiple partitions for different purposes:

- **Firmware partitions**: Application code, data, and configuration
- **Storage partitions**: NVS (Non-Volatile Storage), SPIFFS, FAT
- **OTA partitions**: Over-the-air update support

The partition table is defined in `partitions.csv` and processed by ESP-IDF during build.

---

## 📊 Partition Table

### Current Partition Layout

```csv
# Name,   Type, SubType, Offset,  Size, Flags
nvs,        data, nvs,     0x9000,  0x5000,
phy_init,   data, phy,     0xe000,  0x1000,
factory,    app,  factory, 0x10000, 0x1F0000,
storage,    data, 0x99,    0x200000, 0x10000,
part_table, data, partition_table, 0x210000, 0x1000,
ota_0,      app,  ota_0,  0x220000, 0x1F0000,
ota_1,      app,  ota_1,  0x410000, 0x1F0000,
```

### Visual Layout

```
0x00000000 ┌─────────────────────────────────────────────────────────┐
           │                    Reserved                            │ 0x9000
0x00009000 ├─────────────────────────────────────────────────────────┤
           │                      NVS                               │ 0x5000
0x0000E000 ├─────────────────────────────────────────────────────────┤
           │                   PHY Init                             │ 0x1000
0x00010000 ├─────────────────────────────────────────────────────────┤
           │                   Factory App                          │ 0x1F0000
0x00200000 ├─────────────────────────────────────────────────────────┤
           │                   Storage                              │ 0x10000
0x00210000 ├─────────────────────────────────────────────────────────┤
           │                Partition Table                         │ 0x1000
0x00220000 ├─────────────────────────────────────────────────────────┤
           │                    OTA_0                               │ 0x1F0000
0x00410000 ├─────────────────────────────────────────────────────────┤
           │                    OTA_1                               │ 0x1F0000
0x00600000 └─────────────────────────────────────────────────────────┘
           │                    Free Space                           │
0x01000000 └─────────────────────────────────────────────────────────┘
```

---

## 📦 Partition Descriptions

### System Partitions

| Name | Type | SubType | Offset | Size | Description |
|------|------|---------|--------|------|-------------|
| **nvs** | data | nvs | 0x9000 | 0x5000 (20KB) | Non-Volatile Storage for configuration |
| **phy_init** | data | phy | 0xe000 | 0x1000 (4KB) | PHY initialization data |
| **part_table** | data | partition_table | 0x210000 | 0x1000 (4KB) | Partition table itself |

### Application Partitions

| Name | Type | SubType | Offset | Size | Description |
|------|------|---------|--------|------|-------------|
| **factory** | app | factory | 0x10000 | 0x1F0000 (2MB - 64KB) | Factory firmware |
| **ota_0** | app | ota_0 | 0x220000 | 0x1F0000 (2MB - 64KB) | OTA update partition 0 |
| **ota_1** | app | ota_1 | 0x410000 | 0x1F0000 (2MB - 64KB) | OTA update partition 1 |

### Storage Partitions

| Name | Type | SubType | Offset | Size | Description |
|------|------|---------|--------|------|-------------|
| **storage** | data | 0x99 | 0x200000 | 0x10000 (64KB) | Custom storage (FAT/SPIFFS) |

---

## ⚙️ Configuration

### Partition Table File

The partition table is defined in `partitions.csv`:

```csv
# ESP-IDF Partition Table
# Format: name, type, subtype, offset, size, flags

# Non-Volatile Storage (NVS) for WiFi credentials, configuration
nvs, data, nvs, 0x9000, 0x5000,

# PHY initialization data
phy_init, data, phy, 0xe000, 0x1000,

# Factory firmware (initial boot)
factory, app, factory, 0x10000, 0x1F0000,

# Custom storage partition (for user data, logs, etc.)
storage, data, 0x99, 0x200000, 0x10000,

# Partition table (self-referential)
part_table, data, partition_table, 0x210000, 0x1000,

# OTA update partitions
ota_0, app, ota_0, 0x220000, 0x1F0000,
ota_1, app, ota_1, 0x410000, 0x1F0000,
```

### Partition Table Address

The partition table address is configured in `sdkconfig`:

```
CONFIG_PARTITION_TABLE_OFFSET=0x210000
CONFIG_PARTITION_TABLE_MD5_ADDRESS=0x0
```

---

## 🔧 Customization

### Adding a New Partition

To add a new partition:

1. **Edit `partitions.csv`**: Add a new line with the partition definition
2. **Rebuild**: The partition table will be automatically updated
3. **Update code**: Reference the new partition in your code

Example: Adding a FAT partition for files

```csv
# Add to partitions.csv
fat, data, fat, 0x600000, 0x400000,
```

### Accessing Partitions

#### Accessing NVS

```c
#include "nvs_flash.h"
#include "nvs.h"

void save_config(const char* key, const char* value) {
    nvs_handle_t nvs_handle;
    ESP_ERROR_CHECK(nvs_open("storage", NVS_READWRITE, &nvs_handle));
    ESP_ERROR_CHECK(nvs_set_str(nvs_handle, key, value));
    ESP_ERROR_CHECK(nvs_commit(nvs_handle));
    nvs_close(nvs_handle);
}
```

#### Accessing Custom Storage

```c
#include "esp_partition.h"

const esp_partition_t* get_storage_partition() {
    return esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, 
        ESP_PARTITION_SUBTYPE_ANY, 
        "storage"
    );
}

void read_storage(uint32_t offset, uint8_t* buffer, size_t size) {
    const esp_partition_t* partition = get_storage_partition();
    ESP_ERROR_CHECK(esp_partition_read(partition, offset, buffer, size));
}
```

### OTA Update Process

The firmware supports **Over-The-Air (OTA) updates** using the two OTA partitions:

1. **Boot from factory**: Initial state, boots from `factory` partition
2. **Download update**: Download new firmware to `ota_0` or `ota_1`
3. **Verify update**: Check firmware integrity
4. **Set boot partition**: Configure bootloader to boot from OTA partition
5. **Reboot**: System reboots with new firmware
6. **Rollback**: If update fails, bootloader can roll back to factory

```c
#include "esp_ota_ops.h"

void perform_ota_update(const uint8_t* firmware_data, size_t size) {
    esp_ota_handle_t ota_handle;
    
    // Start OTA update
    ESP_ERROR_CHECK(esp_ota_begin(esp_ota_get_next_update_partition(NULL), 
                                  OTA_SIZE_UNKNOWN, &ota_handle));
    
    // Write firmware data
    ESP_ERROR_CHECK(esp_ota_write(ota_handle, firmware_data, size));
    
    // End OTA update
    ESP_ERROR_CHECK(esp_ota_end(ota_handle));
    
    // Set boot partition
    ESP_ERROR_CHECK(esp_ota_set_boot_partition(esp_ota_get_next_update_partition(NULL)));
    
    // Reboot
    esp_restart();
}
```

---

## 📊 Memory Usage Summary

| Partition | Size | Usage | Free |
|-----------|------|-------|------|
| NVS | 20KB | Configuration | ~15KB |
| PHY Init | 4KB | PHY data | 0KB |
| Factory | ~2MB | Firmware | ~500KB |
| Storage | 64KB | User data | ~60KB |
| Partition Table | 4KB | Metadata | 0KB |
| OTA_0 | ~2MB | Update | ~2MB |
| OTA_1 | ~2MB | Update | ~2MB |
| **Total Used** | | | **~4.1MB** |
| **Total Flash** | | | **16MB** |

---

## 🔗 Related Documentation

- [ESP-IDF Partition Table Documentation](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-guides/partition-tables.html)
- [OTA Update Guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-guides/ota-updates.html)
- [Architecture Guide](architecture.md) - Overall system architecture
- [Main README](../README.md) - Project overview
