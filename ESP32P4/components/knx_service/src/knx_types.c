#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "knx_types.h"

bool knx_group_addr_parse(const char *text, uint16_t *out)
{
    if (text == NULL || out == NULL) {
        return false;
    }
    unsigned main = 0;
    unsigned middle = 0;
    unsigned sub = 0;
    char tail = 0;
    if (sscanf(text, "%u/%u/%u%c", &main, &middle, &sub, &tail) != 3) {
        return false;
    }
    if (main > 31 || middle > 7 || sub > 255) {
        return false;
    }
    *out = KNX_GROUP_ADDR_MAKE(main, middle, sub);
    return true;
}

void knx_group_addr_format(uint16_t addr, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return;
    }
    snprintf(buf, len, "%u/%u/%u", (unsigned)KNX_GROUP_ADDR_MAIN(addr),
             (unsigned)KNX_GROUP_ADDR_MIDDLE(addr), (unsigned)KNX_GROUP_ADDR_SUB(addr));
}

bool knx_phys_addr_parse(const char *text, uint16_t *out)
{
    if (text == NULL || out == NULL) {
        return false;
    }
    unsigned area = 0;
    unsigned line = 0;
    unsigned device = 0;
    char tail = 0;
    if (sscanf(text, "%u.%u.%u%c", &area, &line, &device, &tail) != 3) {
        return false;
    }
    if (area > 15 || line > 15 || device > 255) {
        return false;
    }
    *out = (uint16_t)(((area & 0x0F) << 12) | ((line & 0x0F) << 8) | (device & 0xFF));
    return true;
}

void knx_phys_addr_format(uint16_t addr, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return;
    }
    snprintf(buf, len, "%u.%u.%u", (unsigned)((addr >> 12) & 0x0F), (unsigned)((addr >> 8) & 0x0F),
             (unsigned)(addr & 0xFF));
}

knx_value_t knx_value_none(void)
{
    knx_value_t v;
    memset(&v, 0, sizeof(v));
    v.type = KNX_VAL_NONE;
    return v;
}

knx_value_t knx_value_bool(bool val)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_BOOL;
    v.v.boolean = val;
    return v;
}

knx_value_t knx_value_u8(uint8_t val)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_UINT8;
    v.v.u8 = val;
    return v;
}

knx_value_t knx_value_u16(uint16_t val)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_UINT16;
    v.v.u16 = val;
    return v;
}

knx_value_t knx_value_i16(int16_t val)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_INT16;
    v.v.i16 = val;
    return v;
}

knx_value_t knx_value_u32(uint32_t val)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_UINT32;
    v.v.u32 = val;
    return v;
}

knx_value_t knx_value_i32(int32_t val)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_INT32;
    v.v.i32 = val;
    return v;
}

knx_value_t knx_value_float(float val)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_FLOAT;
    v.v.f32 = val;
    return v;
}

knx_value_t knx_value_string(const char *text)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_STRING;
    if (text != NULL) {
        snprintf(v.v.str, sizeof(v.v.str), "%s", text);
    }
    return v;
}

knx_value_t knx_value_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_COLOR_RGB;
    v.v.color.r = r;
    v.v.color.g = g;
    v.v.color.b = b;
    return v;
}

knx_value_t knx_value_rgbw(uint8_t r, uint8_t g, uint8_t b, uint8_t w)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_COLOR_RGBW;
    v.v.color.r = r;
    v.v.color.g = g;
    v.v.color.b = b;
    v.v.color.w = w;
    return v;
}

knx_value_t knx_value_scene(uint8_t number, bool learn)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_SCENE;
    v.v.scene.number = number;
    v.v.scene.learn = learn;
    return v;
}

knx_value_t knx_value_control(bool control, uint8_t value)
{
    knx_value_t v = knx_value_none();
    v.type = KNX_VAL_CONTROL;
    v.v.control.control = control;
    v.v.control.value = value;
    return v;
}
