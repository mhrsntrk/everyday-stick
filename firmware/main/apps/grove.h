// GROVE module internals: I2C bus on the Grove port (G9 SDA yellow, G10 SCL white).
#pragma once
#include <stdint.h>
#include <stddef.h>

enum SensKind : uint8_t {
    SK_NONE, SK_SHT3X, SK_SHT4X, SK_BMP280, SK_BME280, SK_QMP6988, SK_SCD4X, SK_SGP30, SK_BH1750,
    SK_INA219, SK_MLX90614, SK_VL53L0X, SK_BME680, SK_MLX90640, SK_HDC1080,
};
const char* sens_name(SensKind k);
bool sens_readable(SensKind k);

#define HIST 31
struct Sensor {
    SensKind kind;
    uint8_t addr;
    bool ok;               // last read succeeded
    float v[4];            // kind-specific values (see grove_sensors.cpp)
    float hist[HIST];      // main value history, newest at hist_head
    int hist_head, hist_n;
    uint8_t cal[40];       // calibration / state scratch
    uint32_t t_last;       // ms of last successful read
};

// bus (call only from the grove task)
bool gbus_begin();
void gbus_end();
bool gbus_probe(uint8_t addr);
bool gbus_cmd(uint8_t addr, const uint8_t* w, size_t n);
bool gbus_rd(uint8_t addr, uint8_t* r, size_t n);
bool gbus_reg(uint8_t addr, uint8_t reg, uint8_t* r, size_t n);
bool gbus_wreg(uint8_t addr, uint8_t reg, uint8_t v);

// identify one responding address (may send probe commands); SK_NONE if unknown
SensKind sens_identify(uint8_t addr);
// candidate names for an address (for unknown responders)
const char* addr_guess(uint8_t addr);
// one-time setup after identification; false if the device did not answer
bool sens_init(Sensor& s);
// read the current values; called about once a second
bool sens_read(Sensor& s);
void sens_stop(Sensor& s);     // stop periodic modes before the bus is released
