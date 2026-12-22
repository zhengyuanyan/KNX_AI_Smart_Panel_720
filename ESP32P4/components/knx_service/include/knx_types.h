#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- KNX addresses ---------------- */

#define KNX_ADDR_UNBOUND 0xFFFF

#define KNX_GROUP_ADDR_MAKE(main, middle, sub) \
    ((uint16_t)((((main) & 0x1F) << 11) | (((middle) & 0x07) << 8) | ((sub) & 0xFF)))
#define KNX_GROUP_ADDR_MAIN(a)   (((uint16_t)(a) >> 11) & 0x1F)
#define KNX_GROUP_ADDR_MIDDLE(a) (((uint16_t)(a) >> 8) & 0x07)
#define KNX_GROUP_ADDR_SUB(a)    ((uint16_t)(a) & 0xFF)

bool knx_group_addr_parse(const char *text, uint16_t *out);
void knx_group_addr_format(uint16_t addr, char *buf, size_t len);
bool knx_phys_addr_parse(const char *text, uint16_t *out);
void knx_phys_addr_format(uint16_t addr, char *buf, size_t len);

/* ---------------- Communication object flags ---------------- */

#define KNX_OBJ_FLAG_READ      0x01 /* R: object can be read from the bus */
#define KNX_OBJ_FLAG_WRITE     0x02 /* W: object can be written from the bus */
#define KNX_OBJ_FLAG_TRANSMIT  0x04 /* T: object can transmit on the bus */
#define KNX_OBJ_FLAG_UPDATE    0x08 /* U: object value is updated on bus response */
#define KNX_OBJ_FLAG_COMM      0x10 /* C: communication enabled */
#define KNX_OBJ_FLAG_ALL       (KNX_OBJ_FLAG_READ | KNX_OBJ_FLAG_WRITE | KNX_OBJ_FLAG_TRANSMIT | \
                                KNX_OBJ_FLAG_UPDATE | KNX_OBJ_FLAG_COMM)

/* ---------------- Telegram / APCI ---------------- */

#define KNX_TELEGRAM_DATA_MAX 14
#define KNX_PRIORITY_SYSTEM 0
#define KNX_PRIORITY_NORMAL 1
#define KNX_PRIORITY_URGENT 2
#define KNX_PRIORITY_LOW    3

typedef enum {
    KNX_APCI_GROUP_VALUE_READ = 0x00,
    KNX_APCI_GROUP_VALUE_RESPONSE = 0x40,
    KNX_APCI_GROUP_VALUE_WRITE = 0x80,
} knx_apci_t;

typedef struct {
    uint16_t src_addr;   /* physical address of the sender (0 = this device) */
    uint16_t dst_addr;   /* group address */
    knx_apci_t apci;
    uint8_t priority;
    uint8_t data_len;
    uint8_t data[KNX_TELEGRAM_DATA_MAX];
} knx_telegram_t;

/* ---------------- DPT / values ---------------- */

typedef struct {
    uint16_t main; /* DPT main number: 1, 2, 3, 5, 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 18, 20, 232, 251 */
    uint16_t sub;  /* DPT sub number: e.g. 1, 10, 100, 600 */
} knx_dpt_t;

/* NOTE: parameter names must differ from the member names "main"/"sub",
 * otherwise the preprocessor rewrites the designators too. */
#define KNX_DPT(m, s) ((knx_dpt_t){.main = (m), .sub = (s)})

typedef enum {
    KNX_VAL_NONE = 0,
    KNX_VAL_BOOL,
    KNX_VAL_UINT8,
    KNX_VAL_UINT16,
    KNX_VAL_INT16,
    KNX_VAL_UINT32,
    KNX_VAL_INT32,
    KNX_VAL_FLOAT,
    KNX_VAL_STRING,
    KNX_VAL_TIME,
    KNX_VAL_DATE,
    KNX_VAL_COLOR_RGB,
    KNX_VAL_COLOR_RGBW,
    KNX_VAL_SCENE,
    KNX_VAL_CONTROL,
} knx_value_type_t;

typedef struct {
    knx_value_type_t type;
    union {
        bool boolean;
        uint8_t u8;
        uint16_t u16;
        int16_t i16;
        uint32_t u32;
        int32_t i32;
        float f32;
        char str[15];
        struct {
            uint8_t day;
            uint8_t hour;
            uint8_t minute;
            uint8_t second;
        } time;
        struct {
            uint8_t day;
            uint8_t month;
            uint8_t year; /* 0..99 -> 2000..2099 */
        } date;
        struct {
            uint8_t r;
            uint8_t g;
            uint8_t b;
            uint8_t w;
        } color;
        struct {
            uint8_t number; /* 0..63 -> scene 1..64 */
            bool learn;     /* DPT 18.001 bit 7: true = store/learn, false = recall */
        } scene;
        struct {
            bool control;  /* DPT 3.x: 1 = increase/up, 0 = decrease/down */
            uint8_t value; /* DPT 2.x: 0/1, DPT 3.x: step code 0..7 */
        } control;
    } v;
} knx_value_t;

/* Value constructors */
knx_value_t knx_value_none(void);
knx_value_t knx_value_bool(bool v);
knx_value_t knx_value_u8(uint8_t v);
knx_value_t knx_value_u16(uint16_t v);
knx_value_t knx_value_i16(int16_t v);
knx_value_t knx_value_u32(uint32_t v);
knx_value_t knx_value_i32(int32_t v);
knx_value_t knx_value_float(float v);
knx_value_t knx_value_string(const char *text);
knx_value_t knx_value_rgb(uint8_t r, uint8_t g, uint8_t b);
knx_value_t knx_value_rgbw(uint8_t r, uint8_t g, uint8_t b, uint8_t w);
knx_value_t knx_value_scene(uint8_t number, bool learn);
knx_value_t knx_value_control(bool control, uint8_t value);

#ifdef __cplusplus
}
#endif
