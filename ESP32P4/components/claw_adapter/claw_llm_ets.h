/* LLM endpoint configured in ETS (General page, "AI model setting").
 *
 * The ETS parameters LLM_service_provider / LLM_api_key / LLM_model_name /
 * LLM_base_url (see KNX_Smart_Panel_720.xml and the generated knxprod.h) are
 * mapped onto the official llm_settings fields, so an installer can pick a
 * Chinese LLM provider and type the API key in ETS instead of the serial
 * console. The values are persisted through claw_llm_save(). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

/* Copies the ETS LLM parameters into the LLM configuration. Only the fields
 * the parameters fill are written: an empty API key keeps the stored key.
 * With `persist` false the draft is updated but nothing is written to NVS
 * (used by the self-test). */
esp_err_t claw_llm_ets_apply(bool persist);

/* True when the values come from the ETS parameter memory (the device was
 * programmed by ETS) instead of the XML default image. */
bool claw_llm_ets_present(void);

/* Masked description of what the ETS parameters currently hold, safe for logs
 * (the API key only shows its first and last characters). */
esp_err_t claw_llm_ets_summary(char *buf, size_t size);

/* Boot self-test: feeds an emulated ETS parameter image through the mapping
 * and checks the resulting endpoint. Nothing is written to NVS; the stored
 * configuration is reloaded afterwards. */
bool claw_llm_ets_selftest(void);
