/* LLM configuration store (Phase 2, PDF sections 11 and 13). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "settings_schema.h"
#include "settings_store.h"

#include "claw_llm.h"

static const char *TAG = "claw_llm";

#define CLAW_LLM_NVS_NAMESPACE "claw_llm"

static settings_store_handle_t s_store;
static llm_settings_t *s_settings; /* PSRAM: ~0.9 KB of string fields */
static uint32_t s_revision;

static const char *nz(const char *s)
{
    return (s != NULL && s[0] != '\0') ? s : "-";
}

/* Accepts an empty value (falls back to the schema default) or a value that
 * satisfies the field descriptor's type, range and choice list. */
static bool value_allowed(const settings_field_t *f, const char *value)
{
    if (value[0] == '\0') {
        return true;
    }
    if (f->choices != NULL && f->choices[0] != '\0') {
        size_t len = strlen(value);
        const char *p = f->choices;
        while (*p != '\0') {
            const char *sep = strchr(p, '|');
            size_t tok_len = (sep != NULL) ? (size_t)(sep - p) : strlen(p);
            if (tok_len == len && strncmp(p, value, len) == 0) {
                return true;
            }
            if (sep == NULL) {
                break;
            }
            p = sep + 1;
        }
        return false;
    }
    switch (f->type) {
    case SETTINGS_UINT: {
        char *end = NULL;
        unsigned long v = strtoul(value, &end, 10);
        if (end == NULL || *end != '\0' || v < f->minimum || v > f->maximum) {
            return false;
        }
        return true;
    }
    case SETTINGS_BOOL:
        return strcmp(value, "true") == 0 || strcmp(value, "false") == 0;
    case SETTINGS_TEXT:
    default:
        return true;
    }
}

esp_err_t claw_llm_init(void)
{
    if (s_settings == NULL) {
        s_settings = heap_caps_calloc(1, sizeof(*s_settings), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_settings == NULL) {
            ESP_LOGE(TAG, "no PSRAM for the LLM settings");
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_store == NULL) {
        const settings_store_config_t cfg = { .namespace_name = CLAW_LLM_NVS_NAMESPACE };
        esp_err_t err = settings_store_create(&cfg, &s_store);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "settings store %s: %s", CLAW_LLM_NVS_NAMESPACE, esp_err_to_name(err));
            return err;
        }
    }
    /* Initializes the schema defaults, then reads the stored record. */
    esp_err_t err = settings_schema_load(s_store, &llm_settings_schema, s_settings, &s_revision);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "stored LLM record unusable (%s), resetting to defaults", esp_err_to_name(err));
        settings_store_erase_record(s_store, llm_settings_schema.record_key);
        s_revision = 0;
        err = settings_schema_load(s_store, &llm_settings_schema, s_settings, &s_revision);
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "LLM config loaded (%s)", claw_llm_configured() ? "configured" : "unbound");
    }
    return err;
}

bool claw_llm_configured(void)
{
    return s_settings != NULL && llm_settings_is_configured(s_settings);
}

bool claw_llm_ready(void)
{
    return claw_llm_configured() && settings_schema_validate(&llm_settings_schema, s_settings, NULL) == ESP_OK;
}

esp_err_t claw_llm_set_field(const char *field, const char *value)
{
    if (s_settings == NULL || field == NULL || value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const settings_field_t *f = settings_schema_find(&llm_settings_schema, field);
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    size_t len = strlen(value);
    if (len >= f->size) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!value_allowed(f, value)) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy((char *)s_settings + f->offset, value, len + 1);
    return ESP_OK;
}

esp_err_t claw_llm_get_field(const char *field, char *buf, size_t size)
{
    if (s_settings == NULL || field == NULL || buf == NULL || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const settings_field_t *f = settings_schema_find(&llm_settings_schema, field);
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    const char *value = (const char *)s_settings + f->offset;
    if (strlen(value) >= size) {
        return ESP_ERR_INVALID_SIZE;
    }
    strcpy(buf, value);
    return ESP_OK;
}

esp_err_t claw_llm_save(const char **message)
{
    if (message != NULL) {
        *message = NULL;
    }
    if (s_settings == NULL || s_store == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const char *msg = NULL;
    esp_err_t err = settings_schema_validate(&llm_settings_schema, s_settings, &msg);
    if (err != ESP_OK) {
        if (message != NULL) {
            *message = msg;
        }
        return err;
    }
    uint32_t revision = (s_revision == 0) ? 1 : s_revision + 1;
    err = settings_schema_save(s_store, &llm_settings_schema, s_settings, revision);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the LLM record failed: %s", esp_err_to_name(err));
        return err;
    }
    s_revision = revision;
    return ESP_OK;
}

esp_err_t claw_llm_to_api(claw_agent_api_config_t *api)
{
    if (api == NULL || s_settings == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *msg = NULL;
    esp_err_t err = settings_schema_validate(&llm_settings_schema, s_settings, &msg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LLM config invalid (%s)", msg != NULL ? msg : esp_err_to_name(err));
        return err;
    }
    if (!llm_settings_is_configured(s_settings)) {
        return ESP_ERR_INVALID_STATE;
    }
    llm_settings_to_api_config(s_settings, api);
    return ESP_OK;
}

const char *claw_llm_missing(void)
{
    static char missing[96];
    missing[0] = '\0';
    if (s_settings == NULL) {
        snprintf(missing, sizeof(missing), "llm_backend_type,llm_base_url,llm_model,llm_api_key");
        return missing;
    }
    const struct {
        const char *name;
        const char *value;
    } required[] = {
        { "llm_backend_type", s_settings->llm_backend_type },
        { "llm_base_url", s_settings->llm_base_url },
        { "llm_model", s_settings->llm_model },
    };
    for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
        if (required[i].value[0] == '\0') {
            size_t used = strlen(missing);
            snprintf(missing + used, sizeof(missing) - used, "%s%s", used != 0 ? "," : "", required[i].name);
        }
    }
    bool needs_key = strcmp(s_settings->llm_auth_type, "none") != 0 && s_settings->llm_api_key[0] == '\0';
    if (needs_key) {
        size_t used = strlen(missing);
        snprintf(missing + used, sizeof(missing) - used, "%sllm_api_key", used != 0 ? "," : "");
    }
    return missing;
}

/* First/last characters of the key only: enough to tell keys apart in a log
 * without writing the credential itself (PDF section 13, API Key 脱敏). */
static void mask_key(const char *key, char *buf, size_t size)
{
    size_t len = strlen(key);
    if (len == 0) {
        snprintf(buf, size, "(unset)");
    } else if (len <= 8) {
        snprintf(buf, size, "****");
    } else {
        snprintf(buf, size, "%.3s***%s", key, key + len - 4);
    }
}

esp_err_t claw_llm_summary(char *buf, size_t size)
{
    if (buf == NULL || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_settings == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    char key[16];
    mask_key(s_settings->llm_api_key, key, sizeof(key));
    snprintf(buf, size, "backend=%s model=%s url=%s auth=%s key=%s timeout_ms=%s max_tokens=%s",
             nz(s_settings->llm_backend_type), nz(s_settings->llm_model), nz(s_settings->llm_base_url),
             nz(s_settings->llm_auth_type), key, nz(s_settings->llm_timeout_ms), nz(s_settings->llm_max_tokens));
    return ESP_OK;
}

esp_err_t claw_llm_json(bool secrets, char *buf, size_t size)
{
    if (buf == NULL || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_settings == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = settings_schema_json(&llm_settings_schema, s_settings, root, secrets);
    if (err == ESP_OK) {
        char *text = cJSON_PrintUnformatted(root);
        if (text == NULL) {
            err = ESP_ERR_NO_MEM;
        } else {
            if (strlen(text) >= size) {
                err = ESP_ERR_INVALID_SIZE;
            } else {
                strcpy(buf, text);
            }
            cJSON_free(text);
        }
    }
    cJSON_Delete(root);
    return err;
}
