/* ETS parameter and group object access for the application.
 *
 * The accessors are those of the generated application header (knxprod.h):
 * every parameter is read at the address KNX_Smart_Panel_720.h defines for it,
 * every group object is addressed by the KoXxx number of that header. */

#include <stddef.h>
#include <string.h>

#include "knx_service.h"
#include "knx_app.h"

static const uint8_t *s_defaults;
static uint32_t s_defaults_size;

void knx_app_set_param_defaults(const uint8_t *image, uint32_t size)
{
    s_defaults = image;
    s_defaults_size = (image != NULL) ? size : 0;
}

/* One parameter byte from the ETS memory, the XML defaults or the erased state. */
static bool param_bytes(uint32_t addr, uint8_t *out, uint32_t len)
{
    if (knx_param_read((uint16_t)addr, out, len)) {
        return true;
    }
    if (s_defaults != NULL && addr + len <= s_defaults_size) {
        memcpy(out, s_defaults + addr, len);
        return true;
    }
    memset(out, 0xFF, len);
    return false;
}

static uint8_t param_byte(uint32_t addr)
{
    uint8_t value = 0xFF;
    param_bytes(addr, &value, 1);
    return value;
}

static int8_t param_signed_byte(uint32_t addr)
{
    return (int8_t)param_byte(addr);
}

static bool param_bit(uint32_t addr, uint8_t shift)
{
    return ((param_byte(addr) >> (7 - shift)) & 1U) != 0;
}

static uint16_t param_word(uint32_t addr)
{
    uint8_t b[2];
    if (!param_bytes(addr, b, 2)) {
        return 0;
    }
    return (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
}

static uint32_t param_int(uint32_t addr)
{
    uint8_t b[4];
    if (!param_bytes(addr, b, 4)) {
        return 0;
    }
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

static const uint8_t *param_data(uint32_t addr)
{
    const uint8_t *data = knx_param_data((uint16_t)addr, 1);
    if (data != NULL) {
        return data;
    }
    if (s_defaults != NULL && addr < s_defaults_size) {
        return s_defaults + addr;
    }
    return NULL;
}

static const char *param_string(uint32_t addr, uint32_t length)
{
    (void)length; /* the parameter image is NUL terminated within its field */
    const uint8_t *data = param_data(addr);
    return (data != NULL) ? (const char *)data : "";
}

const knx_facade_t knx = {
    .paramByte = param_byte,
    .paramSignedByte = param_signed_byte,
    .paramBit = param_bit,
    .paramWord = param_word,
    .paramInt = param_int,
    .paramData = param_data,
    .paramString = param_string,
};

bool knx_app_param_is_ets(void)
{
    uint8_t probe = 0;
    /* knx_param_read() only succeeds while the ETS parameter memory (or the
     * test image of the self-test) is available. */
    return knx_param_read(0, &probe, 1);
}
