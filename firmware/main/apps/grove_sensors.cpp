// GROVE: bus helpers, sensor identification and minimal drivers.
// None of these drivers has run on hardware yet (see the module report).
#include "grove.h"
#include <M5Unified.h>
#include <string.h>
#include <math.h>
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const uint32_t F = 100000;
static void dly(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

// ---------------- bus ----------------
bool gbus_begin() {
    bool ok = M5.Ex_I2C.begin();   // StickS3: port 0, SDA G9, SCL G10 (M5Unified pin table)
    gpio_pullup_en(GPIO_NUM_9);
    gpio_pullup_en(GPIO_NUM_10);
    return ok;
}
void gbus_end() {
    M5.Ex_I2C.release();
    gpio_reset_pin(GPIO_NUM_9);
    gpio_reset_pin(GPIO_NUM_10);
}
bool gbus_probe(uint8_t a) { return M5.Ex_I2C.scanID(a, F); }
bool gbus_cmd(uint8_t a, const uint8_t* w, size_t n) {
    auto& b = M5.Ex_I2C;
    if (!b.start(a, false, F)) return false;
    bool ok = b.write(w, n);
    bool s = b.stop();
    return ok && s;
}
bool gbus_rd(uint8_t a, uint8_t* r, size_t n) {
    auto& b = M5.Ex_I2C;
    if (!b.start(a, true, F)) return false;
    bool ok = b.read(r, n, true);
    bool s = b.stop();
    return ok && s;
}
bool gbus_reg(uint8_t a, uint8_t reg, uint8_t* r, size_t n) { return M5.Ex_I2C.readRegister(a, reg, r, n, F); }
bool gbus_wreg(uint8_t a, uint8_t reg, uint8_t v) { return M5.Ex_I2C.writeRegister8(a, reg, v, F); }

static bool cmd16(uint8_t a, uint16_t c) { uint8_t w[2] = {(uint8_t)(c >> 8), (uint8_t)c}; return gbus_cmd(a, w, 2); }
static uint8_t crc8(const uint8_t* d, int n) {   // Sensirion: poly 0x31, init 0xFF
    uint8_t c = 0xFF;
    for (int i = 0; i < n; i++) { c ^= d[i]; for (int b = 0; b < 8; b++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x31) : (uint8_t)(c << 1); }
    return c;
}
// read n words (each 2 bytes + CRC); false on bus error or CRC mismatch
static bool rd_words(uint8_t a, uint16_t* w, int n) {
    uint8_t b[18];
    if (n > 6 || !gbus_rd(a, b, n * 3)) return false;
    for (int i = 0; i < n; i++) {
        if (crc8(b + i * 3, 2) != b[i * 3 + 2]) return false;
        w[i] = (uint16_t)(b[i * 3] << 8 | b[i * 3 + 1]);
    }
    return true;
}
static uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[1] << 8 | p[0]); }

// ---------------- names ----------------
const char* sens_name(SensKind k) {
    switch (k) {
        case SK_SHT3X: return "SHT3X"; case SK_SHT4X: return "SHT4X"; case SK_BMP280: return "BMP280";
        case SK_BME280: return "BME280"; case SK_QMP6988: return "QMP6988"; case SK_SCD4X: return "SCD4X";
        case SK_SGP30: return "SGP30"; case SK_BH1750: return "BH1750"; case SK_INA219: return "INA219";
        case SK_MLX90614: return "MLX90614"; case SK_VL53L0X: return "VL53L0X"; case SK_BME680: return "BME680";
        case SK_MLX90640: return "MLX90640"; case SK_HDC1080: return "HDC1080";
        default: return "?";
    }
}
bool sens_readable(SensKind k) {
    return k == SK_SHT3X || k == SK_SHT4X || k == SK_BMP280 || k == SK_BME280 || k == SK_QMP6988 || k == SK_SCD4X ||
           k == SK_SGP30 || k == SK_BH1750 || k == SK_INA219 || k == SK_MLX90614;
}
const char* addr_guess(uint8_t a) {
    switch (a) {
        case 0x23: case 0x5C: return "BH1750?";
        case 0x29: return "VL53L0X?";
        case 0x33: return "MLX90640?";
        case 0x40: case 0x41: case 0x42: case 0x43: return "INA219?";
        case 0x44: case 0x45: return "SHT/INA219?";
        case 0x56: case 0x70: return "QMP6988?";
        case 0x58: return "SGP30?";
        case 0x5A: return "MLX90614?";
        case 0x62: return "SCD40?";
        case 0x76: case 0x77: return "BMP/BME280?";
        default: return "UNKNOWN";
    }
}

// ---------------- identification ----------------
static bool is_sht4x(uint8_t a) {
    uint8_t c = 0x89; uint16_t w[2];   // read serial number
    if (!gbus_cmd(a, &c, 1)) return false;
    dly(2);
    return rd_words(a, w, 2);
}
static bool is_sht3x(uint8_t a) {
    uint16_t w;
    if (!cmd16(a, 0xF32D)) return false;   // read status register
    dly(2);
    return rd_words(a, &w, 1);
}

SensKind sens_identify(uint8_t a) {
    uint8_t b[2];
    switch (a) {
        case 0x44: case 0x45: {
            bool ina = gbus_reg(a, 0x00, b, 2);
            if (ina && be16(b) == 0x399F) return SK_INA219;   // INA219 power-on config
            if (is_sht4x(a)) return SK_SHT4X;
            if (is_sht3x(a)) return SK_SHT3X;
            return ina ? SK_INA219 : SK_NONE;
        }
        case 0x40: case 0x41: case 0x42: case 0x43:
            if (a == 0x40 && gbus_reg(a, 0xFE, b, 2) && be16(b) == 0x5449) return SK_HDC1080;
            return gbus_reg(a, 0x00, b, 2) && be16(b) != 0xFFFF ? SK_INA219 : SK_NONE;
        case 0x76: case 0x77:
            if (!gbus_reg(a, 0xD0, b, 1)) return SK_NONE;
            return b[0] == 0x58 ? SK_BMP280 : b[0] == 0x60 ? SK_BME280 : b[0] == 0x61 ? SK_BME680 : SK_NONE;
        case 0x56: case 0x70:
            return gbus_reg(a, 0xD1, b, 1) && b[0] == 0x5C ? SK_QMP6988 : SK_NONE;
        case 0x62: {
            uint16_t w[3];
            cmd16(a, 0x3F86);   // stop periodic measurement, else the serial read is ignored
            dly(500);
            if (!cmd16(a, 0x3682)) return SK_NONE;
            dly(2);
            return rd_words(a, w, 3) ? SK_SCD4X : SK_NONE;
        }
        case 0x58: {
            uint16_t w[3];
            if (!cmd16(a, 0x3682)) return SK_NONE;
            dly(2);
            return rd_words(a, w, 3) ? SK_SGP30 : SK_NONE;
        }
        case 0x23: case 0x5C: {
            uint8_t on = 0x01;   // power on; the BH1750 has no ID register
            return gbus_cmd(a, &on, 1) ? SK_BH1750 : SK_NONE;
        }
        case 0x29:
            return gbus_reg(a, 0xC0, b, 1) && b[0] == 0xEE ? SK_VL53L0X : SK_NONE;
        case 0x5A: {
            uint8_t r[3];
            return gbus_reg(a, 0x06, r, 3) ? SK_MLX90614 : SK_NONE;
        }
        case 0x33: return SK_MLX90640;
        default: return SK_NONE;
    }
}

// ---------------- drivers ----------------
// BMP280/BME280 compensation (Bosch datasheet, floating point).
static void bmp_comp(Sensor& s, int32_t adc_t, int32_t adc_p, int32_t adc_h) {
    const uint8_t* c = s.cal;
    double T1 = le16(c), T2 = (int16_t)le16(c + 2), T3 = (int16_t)le16(c + 4);
    double P1 = le16(c + 6), P2 = (int16_t)le16(c + 8), P3 = (int16_t)le16(c + 10), P4 = (int16_t)le16(c + 12);
    double P5 = (int16_t)le16(c + 14), P6 = (int16_t)le16(c + 16), P7 = (int16_t)le16(c + 18), P8 = (int16_t)le16(c + 20);
    double P9 = (int16_t)le16(c + 22);
    double v1 = (adc_t / 16384.0 - T1 / 1024.0) * T2;
    double v2 = (adc_t / 131072.0 - T1 / 8192.0) * (adc_t / 131072.0 - T1 / 8192.0) * T3;
    double tf = v1 + v2;
    s.v[1] = (float)(tf / 5120.0);
    v1 = tf / 2.0 - 64000.0;
    v2 = v1 * v1 * P6 / 32768.0;
    v2 = v2 + v1 * P5 * 2.0;
    v2 = v2 / 4.0 + P4 * 65536.0;
    v1 = (P3 * v1 * v1 / 524288.0 + P2 * v1) / 524288.0;
    v1 = (1.0 + v1 / 32768.0) * P1;
    if (v1 != 0) {
        double p = 1048576.0 - adc_p;
        p = (p - v2 / 4096.0) * 6250.0 / v1;
        v1 = P9 * p * p / 2147483648.0;
        v2 = p * P8 / 32768.0;
        p = p + (v1 + v2 + P7) / 16.0;
        s.v[0] = (float)(p / 100.0);
    }
    if (s.kind == SK_BME280) {
        double H1 = c[24], H2 = (int16_t)le16(c + 25), H3 = c[27];
        double H4 = (int16_t)(((int8_t)c[28]) * 16 | (c[29] & 0x0F));
        double H5 = (int16_t)(((int8_t)c[30]) * 16 | (c[29] >> 4));
        double H6 = (int8_t)c[31];
        double h = tf - 76800.0;
        h = (adc_h - (H4 * 64.0 + H5 / 16384.0 * h)) * (H2 / 65536.0 * (1.0 + H6 / 67108864.0 * h * (1.0 + H3 / 67108864.0 * h)));
        h = h * (1.0 - H1 * h / 524288.0);
        s.v[2] = (float)(h > 100 ? 100 : h < 0 ? 0 : h);
    }
}

// QMP6988: coefficients from OTP (QST datasheet conversion table).
static void qmp_comp(Sensor& s, int32_t dp, int32_t dt) {
    const uint8_t* a = s.cal;
    auto s20 = [](int32_t v) { return (v & 0x80000) ? v - 0x100000 : v; };
    double b00 = s20((a[0] << 12) | (a[1] << 4) | (a[24] >> 4)) / 16.0;
    double a0 = s20((a[18] << 12) | (a[19] << 4) | (a[24] & 0x0F)) / 16.0;
    auto k = [&](int i, double A, double S) { return A + S * (int16_t)be16(a + i) / 32767.0; };
    double bt1 = k(2, 1.0e-01, 9.1e-02), bt2 = k(4, 1.2e-08, 1.2e-06), bp1 = k(6, 3.3e-02, 1.9e-02);
    double b11 = k(8, 2.1e-07, 1.4e-07), bp2 = k(10, -6.3e-10, 3.5e-10), b12 = k(12, 2.9e-13, 7.6e-13);
    double b21 = k(14, 2.1e-15, 1.2e-14), bp3 = k(16, 1.3e-16, 7.9e-17);
    double a1 = k(20, -6.3e-03, 4.3e-04), a2 = k(22, -1.9e-11, 1.2e-10);
    double Dt = dt, Dp = dp;
    double tr = a0 + a1 * Dt + a2 * Dt * Dt;   // 1/256 degC
    double pr = b00 + bt1 * tr + bp1 * Dp + b11 * Dp * tr + bt2 * tr * tr + bp2 * Dp * Dp + b12 * Dp * tr * tr +
                b21 * Dp * Dp * tr + bp3 * Dp * Dp * Dp;   // Pa
    s.v[1] = (float)(tr / 256.0);
    s.v[0] = (float)(pr / 100.0);
}

bool sens_init(Sensor& s) {
    uint8_t a = s.addr;
    switch (s.kind) {
        case SK_BMP280: case SK_BME280:
            if (!gbus_reg(a, 0x88, s.cal, 24)) return false;
            if (s.kind == SK_BME280) {
                if (!gbus_reg(a, 0xA1, s.cal + 24, 1) || !gbus_reg(a, 0xE1, s.cal + 25, 7)) return false;
                gbus_wreg(a, 0xF2, 0x01);                 // humidity x1 (must precede ctrl_meas)
            }
            gbus_wreg(a, 0xF5, 0xA0);                     // standby 1 s, no IIR
            return gbus_wreg(a, 0xF4, 0x27);              // T x1, P x1, normal mode
        case SK_QMP6988:
            if (!gbus_reg(a, 0xA0, s.cal, 25)) return false;
            gbus_wreg(a, 0xF1, 0x02);                     // IIR 2
            return gbus_wreg(a, 0xF4, (1 << 5) | (3 << 2) | 3);   // T x1, P x4, normal mode
        case SK_SCD4X:
            return cmd16(a, 0x21B1);                      // start periodic measurement (5 s)
        case SK_SGP30:
            return cmd16(a, 0x2003);                      // init air quality (15 s warm-up returns 400/0)
        case SK_BH1750: {
            uint8_t c[2] = {0x01, 0x10};                  // power on, continuous high-res
            return gbus_cmd(a, c, 1) && gbus_cmd(a, c + 1, 1);
        }
        default: return true;
    }
}

void sens_stop(Sensor& s) {
    if (s.kind == SK_SCD4X) cmd16(s.addr, 0x3F86);
    if (s.kind == SK_BH1750) { uint8_t c = 0x00; gbus_cmd(s.addr, &c, 1); }
    if (s.kind == SK_BMP280 || s.kind == SK_BME280 || s.kind == SK_QMP6988) gbus_wreg(s.addr, 0xF4, 0x00);   // sleep
}

bool sens_read(Sensor& s) {
    uint8_t a = s.addr, b[8];
    uint16_t w[3];
    switch (s.kind) {
        case SK_SHT3X:
            if (!cmd16(a, 0x2400)) return false;          // single shot, high repeatability, no stretch
            dly(16);
            if (!rd_words(a, w, 2)) return false;
            s.v[0] = -45.0f + 175.0f * w[0] / 65535.0f;
            s.v[1] = 100.0f * w[1] / 65535.0f;
            return true;
        case SK_SHT4X: {
            uint8_t c = 0xFD;                             // high precision
            if (!gbus_cmd(a, &c, 1)) return false;
            dly(10);
            if (!rd_words(a, w, 2)) return false;
            s.v[0] = -45.0f + 175.0f * w[0] / 65535.0f;
            float rh = -6.0f + 125.0f * w[1] / 65535.0f;
            s.v[1] = rh < 0 ? 0 : rh > 100 ? 100 : rh;
            return true;
        }
        case SK_BMP280: case SK_BME280: {
            uint8_t d[8];
            int n = s.kind == SK_BME280 ? 8 : 6;
            if (!gbus_reg(a, 0xF7, d, n)) return false;
            int32_t p = (d[0] << 12) | (d[1] << 4) | (d[2] >> 4);
            int32_t t = (d[3] << 12) | (d[4] << 4) | (d[5] >> 4);
            int32_t h = n == 8 ? (d[6] << 8) | d[7] : 0;
            if (p == 0x80000 || t == 0x80000) return false;   // not measured yet
            bmp_comp(s, t, p, h);
            return true;
        }
        case SK_QMP6988: {
            uint8_t d[6];
            if (!gbus_reg(a, 0xF7, d, 6)) return false;
            int32_t p = ((d[0] << 16) | (d[1] << 8) | d[2]) - (1 << 23);
            int32_t t = ((d[3] << 16) | (d[4] << 8) | d[5]) - (1 << 23);
            qmp_comp(s, p, t);
            return true;
        }
        case SK_SCD4X: {
            if (!cmd16(a, 0xE4B8)) return false;          // get_data_ready_status
            dly(2);
            if (!rd_words(a, w, 1)) return false;
            if ((w[0] & 0x07FF) == 0) return s.ok;        // no new sample yet; keep the last one
            if (!cmd16(a, 0xEC05)) return false;          // read_measurement
            dly(2);
            if (!rd_words(a, w, 3)) return false;
            s.v[0] = w[0];
            s.v[1] = -45.0f + 175.0f * w[1] / 65535.0f;
            s.v[2] = 100.0f * w[2] / 65535.0f;
            return true;
        }
        case SK_SGP30:
            if (!cmd16(a, 0x2008)) return false;          // measure air quality (call every 1 s)
            dly(12);
            if (!rd_words(a, w, 2)) return false;
            s.v[0] = w[0]; s.v[1] = w[1];
            return true;
        case SK_BH1750:
            if (!gbus_rd(a, b, 2)) return false;
            s.v[0] = be16(b) / 1.2f;
            s.v[1] = s.v[0] > 0 ? log2f(s.v[0] / 2.5f) : -99;   // incident-light EV at ISO 100: log2(E*S/C), C=250
            return true;
        case SK_INA219: {
            if (!gbus_reg(a, 0x01, b, 2) || !gbus_reg(a, 0x02, b + 2, 2)) return false;
            float shunt_mv = (int16_t)be16(b) * 0.01f;    // 10 uV LSB
            float bus_v = (be16(b + 2) >> 3) * 0.004f;    // 4 mV LSB
            float mohm = s.cal[0] ? s.cal[0] : 100;       // shunt in milliohm (default 0.1 ohm)
            s.v[0] = bus_v;
            s.v[1] = shunt_mv / mohm * 1000.0f;           // mA
            s.v[2] = s.v[0] * s.v[1];                     // mW
            return true;
        }
        case SK_MLX90614: {
            uint8_t o[3], am[3];
            if (!gbus_reg(a, 0x07, o, 3) || !gbus_reg(a, 0x06, am, 3)) return false;
            uint16_t ro = le16(o), ra = le16(am);
            if (ro & 0x8000) return false;                // error flag
            s.v[0] = ro * 0.02f - 273.15f;
            s.v[1] = ra * 0.02f - 273.15f;
            return true;
        }
        default: return false;
    }
}
