#pragma once
/* C facade with the parameter accessors of the OpenKNX KnxFacade that the
 * generated application header (knxprod.h) uses, i.e. knx.paramByte(addr),
 * knx.paramWord(addr), knx.paramInt(addr), knx.paramData(addr),
 * knx.paramString(addr, len) and knx.paramBit(addr, shift).
 *
 * The values come from the ETS parameter memory of knx_service (or the test
 * image of the self-test) and fall back to the XML default parameters when the
 * device has not been programmed yet, so that the application always reads the
 * parameters of the application header at their unmodified addresses. */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t (*paramByte)(uint32_t addr);
    int8_t (*paramSignedByte)(uint32_t addr);
    bool (*paramBit)(uint32_t addr, uint8_t shift);
    uint16_t (*paramWord)(uint32_t addr);
    uint32_t (*paramInt)(uint32_t addr);
    const uint8_t *(*paramData)(uint32_t addr);
    const char *(*paramString)(uint32_t addr, uint32_t length);
} knx_facade_t;

extern const knx_facade_t knx;

#ifdef __cplusplus
}
#endif
