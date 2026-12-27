/* Unified device information layer (ESP-Claw plan, PDF section 8).
 *
 * One table entry per KNX group object of the ETS configuration. The content
 * comes from the device model (device_model, i.e. the ETS application
 * definition / the ETS download) - nothing here invents devices: a device that
 * ETS does not configure does not exist in the registry either.
 *
 * The KNX side identifies group objects by their object number (KO) because
 * the group address of a KO is only known to the KNX stack (it is bound during
 * the ETS download); `group_address` therefore carries the object number and
 * `dpt_type` the DPT main number of the object. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "device_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Device level view: the single entry point the Agent tools resolve a device
 * through before they touch a KNX object. */
typedef struct {
    uint32_t device_id;         /* runtime device id of device_model */
    dm_device_kind_t kind;
    char name[64];
    char room[32];
    uint32_t writable_mask;     /* bit n: field type n may be written by the Agent */
    uint32_t readable_mask;     /* bit n: field type n may be read by the Agent */
} dr_device_t;

/* PDF section 8 definition. */
typedef struct {
    uint32_t device_id;
    char name[64];
    char room[32];
    uint16_t group_address;
    uint8_t dpt_type;
    bool readable;
    bool writable;
} knx_device_info_t;

typedef enum {
    DR_MATCH_OK = 0,
    DR_MATCH_NOT_FOUND,
    DR_MATCH_AMBIGUOUS,
} dr_match_t;

/* Builds the registry from device_model (call after device_model_load_xml()). */
esp_err_t device_registry_init(void);

int device_registry_device_count(void);
const dr_device_t *device_registry_device_get(int index);
const dr_device_t *device_registry_device_find(uint32_t device_id);

int device_registry_field_count(void);
const knx_device_info_t *device_registry_field_get(int index);
/* Group object entry of one field of a device, NULL when it is not registered. */
const knx_device_info_t *device_registry_field_find(uint32_t device_id, uint8_t field_type);
/* Permission check for a write: the field is a command object and registered writable. */
bool device_registry_can_write(uint32_t device_id, uint8_t field_type);

/* Resolves a spoken / typed device name ("客厅灯", "客厅 主灯", ...): exact match
 * on the device name or room + name first, then a substring match. *out is set
 * for DR_MATCH_OK, *match_count receives the number of candidates. */
dr_match_t device_registry_resolve(const char *query, const dr_device_t **out, int *match_count);

/* Names used in tool results and logs. */
const char *device_registry_kind_name(dm_device_kind_t kind);
const char *device_registry_field_name(uint8_t field_type);

#ifdef __cplusplus
}
#endif
