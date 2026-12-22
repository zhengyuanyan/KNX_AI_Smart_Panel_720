#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "knx_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Parse "1.001", "DPST-1-1" or "DPT-14" into a DPT descriptor. */
bool knx_dpt_parse(const char *text, knx_dpt_t *out);
void knx_dpt_format(const knx_dpt_t *dpt, char *buf, size_t len);
bool knx_dpt_is_valid(const knx_dpt_t *dpt);
bool knx_dpt_is_supported(const knx_dpt_t *dpt);
bool knx_dpt_equal(const knx_dpt_t *a, const knx_dpt_t *b);

knx_value_type_t knx_dpt_value_type(const knx_dpt_t *dpt);
size_t knx_dpt_data_size(const knx_dpt_t *dpt);

esp_err_t knx_dpt_encode(const knx_dpt_t *dpt, const knx_value_t *value,
                         uint8_t *out, size_t out_size, uint8_t *out_len);
esp_err_t knx_dpt_decode(const knx_dpt_t *dpt, const uint8_t *data, uint8_t len, knx_value_t *out);

/* Human readable value representation for logs / UI bindings. */
bool knx_dpt_value_to_string(const knx_dpt_t *dpt, const knx_value_t *value, char *buf, size_t len);

/* Self test of the supported DPT encoders/decoders (used at boot in bring-up). */
bool knx_dpt_selftest(void);

#ifdef __cplusplus
}
#endif
