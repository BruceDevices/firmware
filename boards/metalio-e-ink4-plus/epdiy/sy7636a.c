 #include <esp_log.h>
#include "shared_i2c_bus.h"
#include "sy7636a.h"

static const char* TAG = "sy7636a";
static const uint8_t kAddress = 0x62;

#define SY_REG_OPERATION 0x00
#define SY_REG_VCOM_LOW 0x01
#define SY_REG_VCOM_HIGH 0x02
#define SY_REG_VLDO 0x03
#define SY_REG_DELAY 0x06
#define SY_REG_FAULT 0x07
#define SY_OPERATION_STANDBY 0x40
#define SY_OPERATION_ACTIVE 0xc0

// 读写共用传输与错误日志，避免跨文件优化后重复展开。
static esp_err_t __attribute__((noinline)) transfer_register(i2c_port_t port, uint8_t reg, uint8_t* value, bool write) {
    esp_err_t err = ESP_ERR_TIMEOUT;
    uint8_t actual = 0;
    if (shared_i2c_bus_lock(100)) {
        if (write) {
            err = shared_i2c_bus_write_reg_locked(port, kAddress, reg, value, 1, 1000);
        } else {
            err = shared_i2c_bus_read_reg_stop_locked(port, kAddress, reg, &actual, 1, 1000);
        }
        shared_i2c_bus_unlock();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "reg=0x%02x write=%d err=0x%x", reg, write, (unsigned)err);
        return err;
    }
    if (!write) {
        *value = actual;
    }
    return ESP_OK;
}

static esp_err_t write_checked(i2c_port_t port, uint8_t reg, uint8_t value) {
    esp_err_t err = transfer_register(port, reg, &value, true);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t actual = 0;
    err = transfer_register(port, reg, &actual, false);
    if (err == ESP_OK && actual != value) {
        ESP_LOGE(TAG, "verify reg=0x%02x expected=0x%02x actual=0x%02x", reg, value, actual);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return err;
}

esp_err_t sy7636a_probe(i2c_port_t port) {
    if (!shared_i2c_bus_lock(100)) {
        return ESP_ERR_TIMEOUT;
    }
    const esp_err_t err = shared_i2c_bus_probe_locked(port, kAddress, 50);
    shared_i2c_bus_unlock();
    return err;
}

esp_err_t sy7636a_configure(i2c_port_t port, unsigned vcom_mv) {
    if (vcom_mv > 5000 || vcom_mv % 10 != 0) {
        ESP_LOGE(TAG, "configure invalid VCOM=%u mV", vcom_mv);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = write_checked(port, SY_REG_OPERATION, SY_OPERATION_STANDBY);
    uint8_t high = 0;
    uint8_t ldo = 0;
    if (err == ESP_OK) {
        err = transfer_register(port, SY_REG_VCOM_HIGH, &high, false);
    }
    if (err == ESP_OK) {
        err = transfer_register(port, SY_REG_VLDO, &ldo, false);
    }
    const unsigned code = vcom_mv / 10;
    if (err == ESP_OK) {
        err = write_checked(port, SY_REG_VCOM_LOW, code & 0xff);
    }
    if (err == ESP_OK) {
        // 第九位位于 D7，D6..D0 保留芯片原值。
        high = (high & 0x7f) | ((code & 0x100) >> 1);
        err = write_checked(port, SY_REG_VCOM_HIGH, high);
    }
    if (err == ESP_OK) {
        err = write_checked(port, SY_REG_VLDO, (ldo & 0x1f) | 0x60);
    }
    if (err == ESP_OK) {
        err = write_checked(port, SY_REG_DELAY, 0xaa);
    }
    return err;
}

esp_err_t sy7636a_set_rails(i2c_port_t port, bool on) {
    return write_checked(port, SY_REG_OPERATION, on ? SY_OPERATION_ACTIVE : SY_OPERATION_STANDBY);
}

esp_err_t sy7636a_read_status(i2c_port_t port, uint8_t* status) {
    if (status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return transfer_register(port, SY_REG_FAULT, status, false);
}
