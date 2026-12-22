#pragma once
/* KNX service, backed by the OpenKNX/knx V2.4.0 stack (TP1 / Bau07B0)
 * with the OpenKNX/tpuart 1.1.0 TPUart driver.
 *
 * Application code binds its fields to KNX group objects (KO numbers as
 * configured in ETS) using knx_go_bind()/knx_go_write()/knx_go_read().
 * The stack owns the bus (TPUart over UART), device programming (ETS
 * download, programming mode) and the group object table. Until the device
 * has been programmed with ETS (knx.configured() == false) no group objects
 * exist and all knx_go_* calls are no-ops returning ESP_ERR_INVALID_STATE. */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "knx_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KNX_STACK_NAME "OpenKNX/knx V2.4.0"
#define KNX_STACK_TPUART_VERSION "OpenKNX/tpuart 1.1.0"

/* Maximum KNX communication object number we can bind (KO 1..KNX_KO_MAX-1).
 * The ETS application KNX_Smart_Panel_720.xml numbers its KNX channel objects
 * up to about 2000 (channel n uses KO 443 + 21 * (n - 1) .. +20 plus the
 * panel objects up to 1997). */
#define KNX_KO_MAX 2048

/* Number of application bindings (KO + DPT + callback) the service can hold. */
#define KNX_KO_BINDINGS_MAX 96

/* ETS parameter memory of the application (KNX_Smart_Panel_720.xml:
 * LdCtrlRelSegment Size = 14336 bytes). The addresses of the parameters are
 * the ones of KNX_Smart_Panel_720.h / the XML memory layout. */
#define KNX_PARAM_MEMORY_MAX 14336

typedef void (*knx_service_go_cb_t)(uint16_t ko, const knx_value_t *value, void *user_data);

typedef struct {
    bool configured;        /* ETS application + tables programmed */
    bool online;            /* TPUart link connected */
    uint16_t own_addr;      /* individual address (0xFFFF = unprogrammed) */
    bool prog_mode;         /* programming mode active */
    const char *stack;      /* stack identification */
    int group_object_count; /* number of KOs from the ETS group object table */
    uint32_t rx_frames;     /* TP frames received */
    uint32_t tx_frames;     /* TP frames transmitted */
} knx_service_status_t;

/* Lifecycle */
esp_err_t knx_service_init(void);
esp_err_t knx_service_start(void);
void knx_service_stop(void);

/* Status / device management */
bool knx_service_configured(void);
bool knx_service_online(void);
uint16_t knx_service_own_addr(void);
bool knx_service_prog_mode(void);
void knx_service_set_prog_mode(bool on);
void knx_service_toggle_prog_mode(void);
void knx_service_get_status(knx_service_status_t *out);
int knx_service_group_object_count(void);

/* ETS parameter memory access (the "knx.paramByte()/paramData()" of
 * KNX_Smart_Panel_720.h). Reads are only possible once the device has been
 * programmed by ETS (knx_service_configured() == true); they return false
 * otherwise. `len` bytes at `addr` must stay inside the parameter segment. */
bool knx_param_read(uint16_t addr, void *out, size_t len);
/* Pointer to `len` bytes of the ETS parameter memory starting at `addr`, NULL
 * when the device is not programmed (or the range is outside the segment).
 * The memory is owned by the stack and stays valid until the next download. */
const uint8_t *knx_param_data(uint16_t addr, size_t len);
/* Test support: replaces the ETS parameter memory by `data` (pass NULL to
 * remove the emulation again). Used by the boot self-test to exercise the ETS
 * driven UI structure without a programmed device. */
void knx_param_set_override(const uint8_t *data, size_t len);

/* Group object binding (KO number + application DPT).
 * on_update is called (from the KNX task) whenever the object was updated from the bus. */
esp_err_t knx_go_bind(uint16_t ko, const knx_dpt_t *dpt, knx_service_go_cb_t on_update, void *user_data);
/* Writes the value to the bus (GroupValueWrite). Returns ESP_ERR_INVALID_STATE when the
 * device is not programmed (value is then only kept by the caller). */
esp_err_t knx_go_write(uint16_t ko, const knx_value_t *value);
/* Returns the last value held by the group object (false when uninitialized/unavailable). */
bool knx_go_read(uint16_t ko, knx_value_t *out);
/* Sends a GroupValueRead request. */
esp_err_t knx_go_request_read(uint16_t ko);
/* Number of group objects currently bound by the application. */
int knx_go_binding_count(void);

/* Boot self-test: application DPT codec round-trips + stack/platform state. */
bool knx_service_selftest(void);

/* True when the stack of the "knx_stack" task lives in PSRAM (see
 * knx_service_start()), false while it still uses internal RAM. */
bool knx_service_stack_in_psram(void);

#ifdef __cplusplus
}
#endif
