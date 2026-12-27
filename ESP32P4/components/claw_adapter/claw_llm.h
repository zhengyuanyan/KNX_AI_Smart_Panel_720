/* LLM configuration store (Phase 2, PDF section 11).
 *
 * The configuration is the official ESP-Claw llm_settings_t, persisted through
 * the official settings schema (settings_schema.h: NVS record, field validation,
 * SETTINGS_SECRET masking for the API key). Nothing here invents an ESP-Claw
 * API: llm_settings_validate() / llm_settings_to_api_config() /
 * settings_schema_*() are the vendored ones.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "claw_agent.h"
#include "llm_settings.h"

/* Opens the NVS namespace and loads the record (defaults when absent). */
esp_err_t claw_llm_init(void);

/* True when the stored/draft configuration forms a complete, valid endpoint. */
bool claw_llm_ready(void);

/* True when at least one endpoint field is set (possibly incomplete). */
bool claw_llm_configured(void);

/* Sets one field of the draft configuration (official field name, e.g.
 * "llm_api_key"). The draft is not persisted until claw_llm_save(). */
esp_err_t claw_llm_set_field(const char *field, const char *value);

/* Reads one field of the draft configuration into `buf`. */
esp_err_t claw_llm_get_field(const char *field, char *buf, size_t size);

/* Validates and writes the draft to NVS. `message` receives the validator text
 * (borrowed, may be NULL). */
esp_err_t claw_llm_save(const char **message);

/* Builds the official claw_agent_api_config_t from the configuration. */
esp_err_t claw_llm_to_api(claw_agent_api_config_t *api);

/* Comma separated names of the fields that still block a complete config,
 * "" when ready. */
const char *claw_llm_missing(void);

/* Masked one-line description for logs (never contains the API key). */
esp_err_t claw_llm_summary(char *buf, size_t size);

/* JSON export of every field through the official schema serializer; with
 * `secrets` false the API key is replaced by the schema's placeholder. */
esp_err_t claw_llm_json(bool secrets, char *buf, size_t size);
