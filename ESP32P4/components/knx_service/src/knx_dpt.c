#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "knx_dpt.h"

static const char *TAG = "knx_dpt";

static bool is_percent_dpt(const knx_dpt_t *dpt)
{
    return dpt->main == 5 && (dpt->sub == 1 || dpt->sub == 4);
}

bool knx_dpt_parse(const char *text, knx_dpt_t *out)
{
    if (text == NULL || out == NULL) {
        return false;
    }
    unsigned main = 0;
    unsigned sub = 0;
    char tail = 0;
    const char *p = text;

    if (strncmp(p, "DPST-", 5) == 0) {
        if (sscanf(p, "DPST-%u-%u%c", &main, &sub, &tail) != 2) {
            return false;
        }
    } else if (strncmp(p, "DPT-", 4) == 0) {
        if (sscanf(p, "DPT-%u%c", &main, &tail) != 1) {
            return false;
        }
        sub = 0;
    } else if (strncmp(p, "DPT", 3) == 0) {
        if (sscanf(p, "DPT%u.%u%c", &main, &sub, &tail) != 2) {
            if (sscanf(p, "DPT%u%c", &main, &tail) != 1) {
                return false;
            }
            sub = 0;
        }
    } else if (sscanf(p, "%u.%u%c", &main, &sub, &tail) != 2) {
        if (sscanf(p, "%u%c", &main, &tail) != 1) {
            return false;
        }
        sub = 0;
    }
    if (main == 0 || main > 999 || sub > 9999) {
        return false;
    }
    out->main = (uint16_t)main;
    out->sub = (uint16_t)sub;
    return true;
}

void knx_dpt_format(const knx_dpt_t *dpt, char *buf, size_t len)
{
    if (dpt == NULL || buf == NULL || len == 0) {
        return;
    }
    if (dpt->sub > 0) {
        snprintf(buf, len, "%u.%03u", (unsigned)dpt->main, (unsigned)dpt->sub);
    } else {
        snprintf(buf, len, "DPT-%u", (unsigned)dpt->main);
    }
}

bool knx_dpt_is_valid(const knx_dpt_t *dpt)
{
    return dpt != NULL && dpt->main > 0;
}

bool knx_dpt_equal(const knx_dpt_t *a, const knx_dpt_t *b)
{
    return a != NULL && b != NULL && a->main == b->main && a->sub == b->sub;
}

bool knx_dpt_is_supported(const knx_dpt_t *dpt)
{
    return knx_dpt_data_size(dpt) > 0;
}

size_t knx_dpt_data_size(const knx_dpt_t *dpt)
{
    if (dpt == NULL) {
        return 0;
    }
    switch (dpt->main) {
    case 1:
    case 2:
    case 3:
    case 5:
    case 6:
    case 17:
    case 18:
    case 20:
        return 1;
    case 7:
    case 8:
    case 9:
        return 2;
    case 10:
    case 11:
    case 232:
        return 3;
    case 12:
    case 13:
    case 14:
        return 4;
    case 16:
        return 14;
    case 251:
        return 6;
    default:
        return 0;
    }
}

knx_value_type_t knx_dpt_value_type(const knx_dpt_t *dpt)
{
    if (dpt == NULL) {
        return KNX_VAL_NONE;
    }
    switch (dpt->main) {
    case 1:
        return KNX_VAL_BOOL;
    case 2:
    case 3:
        return KNX_VAL_CONTROL;
    case 5:
    case 6:
    case 20:
        return KNX_VAL_UINT8;
    case 7:
        return KNX_VAL_UINT16;
    case 8:
        return KNX_VAL_INT16;
    case 9:
    case 14:
        return KNX_VAL_FLOAT;
    case 10:
        return KNX_VAL_TIME;
    case 11:
        return KNX_VAL_DATE;
    case 12:
        return KNX_VAL_UINT32;
    case 13:
        return KNX_VAL_INT32;
    case 16:
        return KNX_VAL_STRING;
    case 17:
    case 18:
        return KNX_VAL_SCENE;
    case 232:
        return KNX_VAL_COLOR_RGB;
    case 251:
        return KNX_VAL_COLOR_RGBW;
    default:
        return KNX_VAL_NONE;
    }
}

static uint16_t knx_float16_encode(float value)
{
    bool neg = value < 0.0f;
    if (neg) {
        value = -value;
    }
    if (value < 0.005f) {
        return 0;
    }
    int exp = 0;
    float scaled = value * 100.0f; /* value / 0.01 */
    while (scaled > 2047.0f && exp < 15) {
        scaled /= 2.0f;
        exp++;
    }
    uint32_t mant = (uint32_t)(scaled + 0.5f);
    if (mant > 2047U) {
        mant >>= 1;
        exp++;
    }
    if (exp > 15) {
        exp = 15;
        mant = 2047U;
    }
    return (uint16_t)((neg ? 0x8000U : 0U) | ((uint32_t)(exp & 0x0F) << 11) | (mant & 0x7FFU));
}

static float knx_float16_decode(uint16_t raw)
{
    int exp = (raw >> 11) & 0x0F;
    int mant = raw & 0x7FF;
    float value = 0.01f * (float)mant * (float)(1U << exp);
    if (raw & 0x8000U) {
        value = -value;
    }
    return value;
}

static void put_be16(uint8_t *out, uint16_t v)
{
    out[0] = (uint8_t)(v >> 8);
    out[1] = (uint8_t)(v & 0xFF);
}

static uint16_t get_be16(const uint8_t *in)
{
    return (uint16_t)(((uint16_t)in[0] << 8) | in[1]);
}

static void put_be32(uint8_t *out, uint32_t v)
{
    out[0] = (uint8_t)(v >> 24);
    out[1] = (uint8_t)(v >> 16);
    out[2] = (uint8_t)(v >> 8);
    out[3] = (uint8_t)(v & 0xFF);
}

static uint32_t get_be32(const uint8_t *in)
{
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) | ((uint32_t)in[2] << 8) | in[3];
}

esp_err_t knx_dpt_encode(const knx_dpt_t *dpt, const knx_value_t *value,
                         uint8_t *out, size_t out_size, uint8_t *out_len)
{
    if (dpt == NULL || value == NULL || out == NULL || out_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t size = knx_dpt_data_size(dpt);
    if (size == 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (out_size < size) {
        return ESP_ERR_INVALID_SIZE;
    }
    memset(out, 0, size);

    switch (dpt->main) {
    case 1:
        if (value->type != KNX_VAL_BOOL) {
            return ESP_ERR_INVALID_ARG;
        }
        out[0] = value->v.boolean ? 0x01 : 0x00;
        break;
    case 2:
        if (value->type != KNX_VAL_CONTROL) {
            return ESP_ERR_INVALID_ARG;
        }
        out[0] = (uint8_t)((value->v.control.control ? 0x02 : 0x00) | (value->v.control.value & 0x01));
        break;
    case 3:
        if (value->type != KNX_VAL_CONTROL) {
            return ESP_ERR_INVALID_ARG;
        }
        out[0] = (uint8_t)((value->v.control.control ? 0x08 : 0x00) | (value->v.control.value & 0x07));
        break;
    case 5:
    case 6:
    case 20: {
        if (value->type != KNX_VAL_UINT8 && value->type != KNX_VAL_FLOAT) {
            return ESP_ERR_INVALID_ARG;
        }
        uint8_t raw;
        if (value->type == KNX_VAL_FLOAT) {
            float f = value->v.f32;
            if (f < 0.0f) {
                f = 0.0f;
            }
            raw = (uint8_t)(f + 0.5f);
        } else {
            raw = value->v.u8;
        }
        if (is_percent_dpt(dpt)) {
            if (raw > 100) {
                raw = 100;
            }
            out[0] = (uint8_t)(((uint32_t)raw * 255U + 50U) / 100U);
        } else {
            out[0] = raw;
        }
        break;
    }
    case 7:
        if (value->type != KNX_VAL_UINT16 && value->type != KNX_VAL_UINT8) {
            return ESP_ERR_INVALID_ARG;
        }
        put_be16(out, value->type == KNX_VAL_UINT16 ? value->v.u16 : value->v.u8);
        break;
    case 8:
        if (value->type != KNX_VAL_INT16) {
            return ESP_ERR_INVALID_ARG;
        }
        put_be16(out, (uint16_t)value->v.i16);
        break;
    case 9:
        if (value->type != KNX_VAL_FLOAT) {
            return ESP_ERR_INVALID_ARG;
        }
        put_be16(out, knx_float16_encode(value->v.f32));
        break;
    case 10:
        if (value->type != KNX_VAL_TIME) {
            return ESP_ERR_INVALID_ARG;
        }
        out[0] = (uint8_t)(((value->v.time.day & 0x07) << 5) | (value->v.time.hour & 0x1F));
        out[1] = (uint8_t)(value->v.time.minute & 0x3F);
        out[2] = (uint8_t)(value->v.time.second & 0x3F);
        break;
    case 11:
        if (value->type != KNX_VAL_DATE) {
            return ESP_ERR_INVALID_ARG;
        }
        out[0] = (uint8_t)(value->v.date.day & 0x1F);
        out[1] = (uint8_t)(value->v.date.month & 0x0F);
        out[2] = (uint8_t)(value->v.date.year & 0x7F);
        break;
    case 12:
        if (value->type != KNX_VAL_UINT32) {
            return ESP_ERR_INVALID_ARG;
        }
        put_be32(out, value->v.u32);
        break;
    case 13:
        if (value->type != KNX_VAL_INT32) {
            return ESP_ERR_INVALID_ARG;
        }
        put_be32(out, (uint32_t)value->v.i32);
        break;
    case 14:
        if (value->type != KNX_VAL_FLOAT) {
            return ESP_ERR_INVALID_ARG;
        }
        {
            uint32_t bits;
            memcpy(&bits, &value->v.f32, sizeof(bits));
            put_be32(out, bits);
        }
        break;
    case 16: {
        if (value->type != KNX_VAL_STRING) {
            return ESP_ERR_INVALID_ARG;
        }
        size_t slen = strnlen(value->v.str, 14);
        memset(out, 0, 14);
        memcpy(out, value->v.str, slen);
        break;
    }
    case 17:
        if (value->type != KNX_VAL_SCENE) {
            return ESP_ERR_INVALID_ARG;
        }
        out[0] = (uint8_t)(value->v.scene.number & 0x3F);
        break;
    case 18:
        if (value->type != KNX_VAL_SCENE) {
            return ESP_ERR_INVALID_ARG;
        }
        out[0] = (uint8_t)((value->v.scene.learn ? 0x80 : 0x00) | (value->v.scene.number & 0x3F));
        break;
    case 232:
        if (value->type != KNX_VAL_COLOR_RGB) {
            return ESP_ERR_INVALID_ARG;
        }
        out[0] = value->v.color.r;
        out[1] = value->v.color.g;
        out[2] = value->v.color.b;
        break;
    case 251:
        if (value->type != KNX_VAL_COLOR_RGBW) {
            return ESP_ERR_INVALID_ARG;
        }
        /* DPT 251.600: R, G, B, W, reserved, reserved */
        out[0] = value->v.color.r;
        out[1] = value->v.color.g;
        out[2] = value->v.color.b;
        out[3] = value->v.color.w;
        out[4] = 0x00;
        out[5] = 0x00;
        break;
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
    *out_len = (uint8_t)size;
    return ESP_OK;
}

esp_err_t knx_dpt_decode(const knx_dpt_t *dpt, const uint8_t *data, uint8_t len, knx_value_t *out)
{
    if (dpt == NULL || data == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t size = knx_dpt_data_size(dpt);
    if (size == 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (len < size) {
        return ESP_ERR_INVALID_SIZE;
    }
    memset(out, 0, sizeof(*out));

    switch (dpt->main) {
    case 1:
        out->type = KNX_VAL_BOOL;
        out->v.boolean = (data[0] & 0x01) != 0;
        break;
    case 2:
        out->type = KNX_VAL_CONTROL;
        out->v.control.control = (data[0] & 0x02) != 0;
        out->v.control.value = data[0] & 0x01;
        break;
    case 3:
        out->type = KNX_VAL_CONTROL;
        out->v.control.control = (data[0] & 0x08) != 0;
        out->v.control.value = data[0] & 0x07;
        break;
    case 5:
    case 6:
    case 20:
        out->type = KNX_VAL_UINT8;
        if (is_percent_dpt(dpt)) {
            out->v.u8 = (uint8_t)(((uint32_t)data[0] * 100U + 127U) / 255U);
        } else {
            out->v.u8 = data[0];
        }
        break;
    case 7:
        out->type = KNX_VAL_UINT16;
        out->v.u16 = get_be16(data);
        break;
    case 8:
        out->type = KNX_VAL_INT16;
        out->v.i16 = (int16_t)get_be16(data);
        break;
    case 9:
        out->type = KNX_VAL_FLOAT;
        out->v.f32 = knx_float16_decode(get_be16(data));
        break;
    case 10:
        out->type = KNX_VAL_TIME;
        out->v.time.day = (uint8_t)((data[0] >> 5) & 0x07);
        out->v.time.hour = (uint8_t)(data[0] & 0x1F);
        out->v.time.minute = (uint8_t)(data[1] & 0x3F);
        out->v.time.second = (uint8_t)(data[2] & 0x3F);
        break;
    case 11:
        out->type = KNX_VAL_DATE;
        out->v.date.day = (uint8_t)(data[0] & 0x1F);
        out->v.date.month = (uint8_t)(data[1] & 0x0F);
        out->v.date.year = (uint8_t)(data[2] & 0x7F);
        break;
    case 12:
        out->type = KNX_VAL_UINT32;
        out->v.u32 = get_be32(data);
        break;
    case 13:
        out->type = KNX_VAL_INT32;
        out->v.i32 = (int32_t)get_be32(data);
        break;
    case 14: {
        out->type = KNX_VAL_FLOAT;
        uint32_t bits = get_be32(data);
        memcpy(&out->v.f32, &bits, sizeof(bits));
        break;
    }
    case 16: {
        out->type = KNX_VAL_STRING;
        size_t n = 0;
        while (n < 14 && data[n] != 0x00 && data[n] != 0xFF) {
            out->v.str[n] = (char)data[n];
            n++;
        }
        out->v.str[n] = '\0';
        break;
    }
    case 17:
        out->type = KNX_VAL_SCENE;
        out->v.scene.number = (uint8_t)(data[0] & 0x3F);
        out->v.scene.learn = false;
        break;
    case 18:
        out->type = KNX_VAL_SCENE;
        out->v.scene.number = (uint8_t)(data[0] & 0x3F);
        out->v.scene.learn = (data[0] & 0x80) != 0;
        break;
    case 232:
        out->type = KNX_VAL_COLOR_RGB;
        out->v.color.r = data[0];
        out->v.color.g = data[1];
        out->v.color.b = data[2];
        break;
    case 251:
        out->type = KNX_VAL_COLOR_RGBW;
        out->v.color.r = data[0];
        out->v.color.g = data[1];
        out->v.color.b = data[2];
        out->v.color.w = data[3];
        break;
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

bool knx_dpt_value_to_string(const knx_dpt_t *dpt, const knx_value_t *value, char *buf, size_t len)
{
    if (value == NULL || buf == NULL || len == 0) {
        return false;
    }
    switch (value->type) {
    case KNX_VAL_BOOL:
        snprintf(buf, len, "%s", value->v.boolean ? "1" : "0");
        return true;
    case KNX_VAL_UINT8:
        if (dpt != NULL && is_percent_dpt(dpt)) {
            snprintf(buf, len, "%u%%", (unsigned)value->v.u8);
        } else {
            snprintf(buf, len, "%u", (unsigned)value->v.u8);
        }
        return true;
    case KNX_VAL_UINT16:
        snprintf(buf, len, "%u", (unsigned)value->v.u16);
        return true;
    case KNX_VAL_INT16:
        snprintf(buf, len, "%d", (int)value->v.i16);
        return true;
    case KNX_VAL_UINT32:
        snprintf(buf, len, "%u", (unsigned)value->v.u32);
        return true;
    case KNX_VAL_INT32:
        snprintf(buf, len, "%ld", (long)value->v.i32);
        return true;
    case KNX_VAL_FLOAT:
        snprintf(buf, len, "%.2f", (double)value->v.f32);
        return true;
    case KNX_VAL_STRING:
        snprintf(buf, len, "%s", value->v.str);
        return true;
    case KNX_VAL_TIME:
        snprintf(buf, len, "%02u:%02u:%02u", (unsigned)value->v.time.hour,
                 (unsigned)value->v.time.minute, (unsigned)value->v.time.second);
        return true;
    case KNX_VAL_DATE:
        snprintf(buf, len, "20%02u-%02u-%02u", (unsigned)value->v.date.year,
                 (unsigned)value->v.date.month, (unsigned)value->v.date.day);
        return true;
    case KNX_VAL_COLOR_RGB:
        snprintf(buf, len, "#%02X%02X%02X", value->v.color.r, value->v.color.g, value->v.color.b);
        return true;
    case KNX_VAL_COLOR_RGBW:
        snprintf(buf, len, "#%02X%02X%02X W%u", value->v.color.r, value->v.color.g,
                 value->v.color.b, (unsigned)value->v.color.w);
        return true;
    case KNX_VAL_SCENE:
        snprintf(buf, len, "%s %u", value->v.scene.learn ? "learn" : "recall",
                 (unsigned)value->v.scene.number + 1U);
        return true;
    case KNX_VAL_CONTROL:
        snprintf(buf, len, "%s %u", value->v.control.control ? "up/inc" : "down/dec",
                 (unsigned)value->v.control.value);
        return true;
    default:
        snprintf(buf, len, "-");
        return false;
    }
}

static bool expect_u8(const char *name, const knx_dpt_t *dpt, const knx_value_t *value, uint8_t expect)
{
    uint8_t buf[16];
    uint8_t len = 0;
    esp_err_t err = knx_dpt_encode(dpt, value, buf, sizeof(buf), &len);
    if (err != ESP_OK || len != 1 || buf[0] != expect) {
        ESP_LOGE(TAG, "selftest %s encode failed (err=%s len=%u data=0x%02X expect=0x%02X)",
                 name, esp_err_to_name(err), (unsigned)len, buf[0], expect);
        return false;
    }
    return true;
}

bool knx_dpt_selftest(void)
{
    bool ok = true;
    knx_dpt_t dpt;
    knx_value_t v;
    uint8_t buf[16];
    uint8_t len = 0;

    /* 1.001 switch */
    dpt = KNX_DPT(1, 1);
    ok &= expect_u8("1.001", &dpt, &(knx_value_t){.type = KNX_VAL_BOOL, .v.boolean = true}, 0x01);

    /* 5.001 percent: 100% -> 0xFF, 50% -> 0x80 */
    dpt = KNX_DPT(5, 1);
    knx_value_t pct100 = knx_value_u8(100);
    ok &= expect_u8("5.001-100", &dpt, &pct100, 0xFF);
    knx_value_t pct50 = knx_value_u8(50);
    ok &= expect_u8("5.001-50", &dpt, &pct50, 0x80);
    uint8_t raw50 = 0x80;
    if (knx_dpt_decode(&dpt, &raw50, 1, &v) != ESP_OK || v.type != KNX_VAL_UINT8 || v.v.u8 != 50) {
        ESP_LOGE(TAG, "selftest 5.001 decode failed: %u", (unsigned)v.v.u8);
        ok = false;
    }

    /* 9.001 temperature: 21.0 C -> 0x0C1A */
    dpt = KNX_DPT(9, 1);
    knx_value_t t21 = knx_value_float(21.0f);
    {
        uint8_t enc[8];
        uint8_t enc_len = 0;
        knx_dpt_encode(&dpt, &t21, enc, sizeof(enc), &enc_len);
        if (enc_len != 2 || enc[0] != 0x0C || enc[1] != 0x1A) {
            ESP_LOGE(TAG, "selftest 9.001 encode failed: len=%u %02X %02X", (unsigned)enc_len, enc[0], enc[1]);
            ok = false;
        }
        if (knx_dpt_decode(&dpt, enc, enc_len, &v) != ESP_OK || fabsf(v.v.f32 - 21.0f) > 0.05f) {
            ESP_LOGE(TAG, "selftest 9.001 decode failed: %.2f", (double)v.v.f32);
            ok = false;
        }
    }

    /* 3.007 dimming control */
    dpt = KNX_DPT(3, 7);
    knx_value_t dim = knx_value_control(true, 3);
    ok &= expect_u8("3.007", &dpt, &dim, 0x0B);

    /* 14.056 IEEE float 23.5 -> 41BC0000 */
    dpt = KNX_DPT(14, 56);
    knx_value_t f235 = knx_value_float(23.5f);
    knx_dpt_encode(&dpt, &f235, buf, sizeof(buf), &len);
    if (len != 4 || buf[0] != 0x41 || buf[1] != 0xBC || buf[2] != 0x00 || buf[3] != 0x00) {
        ESP_LOGE(TAG, "selftest 14.x encode failed");
        ok = false;
    }
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || fabsf(v.v.f32 - 23.5f) > 0.001f) {
        ESP_LOGE(TAG, "selftest 14.x decode failed");
        ok = false;
    }

    /* 10.001 time */
    dpt = KNX_DPT(10, 1);
    knx_value_t tm = knx_value_none();
    tm.type = KNX_VAL_TIME;
    tm.v.time.day = 3;
    tm.v.time.hour = 12;
    tm.v.time.minute = 30;
    tm.v.time.second = 45;
    knx_dpt_encode(&dpt, &tm, buf, sizeof(buf), &len);
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || v.v.time.hour != 12 || v.v.time.minute != 30 ||
        v.v.time.second != 45 || v.v.time.day != 3) {
        ESP_LOGE(TAG, "selftest 10.001 roundtrip failed");
        ok = false;
    }

    /* 11.001 date (2026-12-20) */
    dpt = KNX_DPT(11, 1);
    knx_value_t dt = knx_value_none();
    dt.type = KNX_VAL_DATE;
    dt.v.date.year = 26;
    dt.v.date.month = 12;
    dt.v.date.day = 20;
    knx_dpt_encode(&dpt, &dt, buf, sizeof(buf), &len);
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || v.v.date.year != 26 || v.v.date.month != 12 ||
        v.v.date.day != 20) {
        ESP_LOGE(TAG, "selftest 11.001 roundtrip failed");
        ok = false;
    }

    /* 7.001 uint16, 8.001 int16, 13.010 int32, 12.001 uint32 */
    dpt = KNX_DPT(7, 1);
    knx_value_t u16 = knx_value_u16(500);
    knx_dpt_encode(&dpt, &u16, buf, sizeof(buf), &len);
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || v.v.u16 != 500) {
        ESP_LOGE(TAG, "selftest 7.001 roundtrip failed");
        ok = false;
    }
    dpt = KNX_DPT(8, 1);
    knx_value_t i16 = knx_value_i16(-300);
    knx_dpt_encode(&dpt, &i16, buf, sizeof(buf), &len);
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || v.v.i16 != -300) {
        ESP_LOGE(TAG, "selftest 8.001 roundtrip failed");
        ok = false;
    }
    dpt = KNX_DPT(13, 10);
    knx_value_t i32 = knx_value_i32(-123456);
    knx_dpt_encode(&dpt, &i32, buf, sizeof(buf), &len);
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || v.v.i32 != -123456) {
        ESP_LOGE(TAG, "selftest 13.x roundtrip failed");
        ok = false;
    }
    dpt = KNX_DPT(12, 1);
    knx_value_t u32 = knx_value_u32(123456789U);
    knx_dpt_encode(&dpt, &u32, buf, sizeof(buf), &len);
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || v.v.u32 != 123456789U) {
        ESP_LOGE(TAG, "selftest 12.001 roundtrip failed");
        ok = false;
    }

    /* 16.001 string */
    dpt = KNX_DPT(16, 1);
    knx_value_t str = knx_value_string("KONNEX");
    knx_dpt_encode(&dpt, &str, buf, sizeof(buf), &len);
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || strcmp(v.v.str, "KONNEX") != 0) {
        ESP_LOGE(TAG, "selftest 16.001 roundtrip failed");
        ok = false;
    }

    /* 18.001 scene control */
    dpt = KNX_DPT(18, 1);
    knx_value_t sc = knx_value_scene(4, true);
    ok &= expect_u8("18.001", &dpt, &sc, 0x84);

    /* 232.600 RGB */
    dpt = KNX_DPT(232, 600);
    knx_value_t rgb = knx_value_rgb(0x11, 0x22, 0x33);
    knx_dpt_encode(&dpt, &rgb, buf, sizeof(buf), &len);
    if (len != 3 || buf[0] != 0x11 || buf[1] != 0x22 || buf[2] != 0x33) {
        ESP_LOGE(TAG, "selftest 232.600 encode failed");
        ok = false;
    }
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || v.type != KNX_VAL_COLOR_RGB ||
        v.v.color.g != 0x22) {
        ESP_LOGE(TAG, "selftest 232.600 decode failed");
        ok = false;
    }

    /* 251.600 RGBW */
    dpt = KNX_DPT(251, 600);
    knx_value_t rgbw = knx_value_rgbw(1, 2, 3, 4);
    knx_dpt_encode(&dpt, &rgbw, buf, sizeof(buf), &len);
    if (len != 6 || buf[3] != 4) {
        ESP_LOGE(TAG, "selftest 251.600 encode failed");
        ok = false;
    }
    if (knx_dpt_decode(&dpt, buf, len, &v) != ESP_OK || v.v.color.w != 4) {
        ESP_LOGE(TAG, "selftest 251.600 decode failed");
        ok = false;
    }

    /* DPT parsing */
    if (!knx_dpt_parse("1.001", &dpt) || dpt.main != 1 || dpt.sub != 1 ||
        !knx_dpt_parse("DPST-9-1", &dpt) || dpt.main != 9 || dpt.sub != 1 ||
        !knx_dpt_parse("DPT-14", &dpt) || dpt.main != 14 || dpt.sub != 0) {
        ESP_LOGE(TAG, "selftest DPT parse failed");
        ok = false;
    }

    ESP_LOGI(TAG, "DPT self-test %s", ok ? "PASSED" : "FAILED");
    return ok;
}
