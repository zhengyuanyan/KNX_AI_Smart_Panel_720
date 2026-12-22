#pragma once
/* Application side of the KNX parameters.
 *
 * knxprod.h is generated from KNX_Smart_Panel_720.h (tools/make_knxprod.py) and
 * holds the ETS parameter addresses (ParamXxx accessors) and the group object
 * numbers (KoXxx) of the application. This header adds the two runtime pieces
 * that the raw ETS data needs:
 *   - the parameter image the accessors read: the ETS parameter memory once
 *     the device was programmed, otherwise the XML default parameter image,
 *   - the flag whether the ETS parameters (or the defaults) are in use. */

#include <stdbool.h>
#include <stdint.h>

#include "knx_facade.h"
#include "knxprod.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Parameter image used while the device has no ETS download: the defaults of
 * the XML application, laid out with the addresses of KNX_Smart_Panel_720.h. */
void knx_app_set_param_defaults(const uint8_t *image, uint32_t size);

/* True when the values come from the ETS parameter memory (programmed device)
 * instead of the XML default image. */
bool knx_app_param_is_ets(void);

#ifdef __cplusplus
}
#endif
