/* LLM endpoint from the ETS parameters (General page, "AI model setting").
 *
 * KNX_Smart_Panel_720.xml puts the four parameters at the end of the 14336-byte
 * parameter segment (the ETS header KNX_Smart_Panel_720.h / knxprod.h carries
 * the addresses):
 *   LLM_service_provider  13408  1 byte   enum G_LLMService (0..8)
 *   LLM_api_key           13416  128 byte text
 *   LLM_model_name        13544  64 byte  text (empty = provider default)
 *   LLM_base_url          13608  128 byte text (empty = provider default)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "knx_service.h"
#include "knx_app.h"

#include "claw_llm.h"
#include "claw_llm_ets.h"

static const char *TAG = "claw_llm_ets";

/* Largest capacity of the llm_settings text fields (llm_api_key, llm_base_url). */
#define CLAW_LLM_ETS_VALUE_MAX 320

/* The order has to match the G_LLMService enumerations of the XML. */
static const struct {
    const char *name;
    const char *base_url; /* NULL = must be given in LLM_base_url */
    const char *model;    /* NULL = must be given in LLM_model_name */
} s_providers[] = {
    { "DeepSeek", "https://api.deepseek.com/v1", "deepseek-chat" },
    { "Qwen (DashScope)", "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen-plus" },
    { "Kimi (Moonshot)", "https://api.moonshot.cn/v1", "moonshot-v1-8k" },
    { "Zhipu GLM", "https://open.bigmodel.cn/api/paas/v4", "glm-4-flash" },
    { "SiliconFlow", "https://api.siliconflow.cn/v1", "deepseek-ai/DeepSeek-V3" },
    { "Baidu Qianfan", "https://qianfan.baidubce.com/v2", "ernie-4.0-turbo-8k" },
    { "iFlytek Spark", "https://spark-api-open.xf-yun.com/v1", "4.0Ultra" },
    { "Tencent Hunyuan", "https://api.hunyuan.cloud.tencent.com/v1", "hunyuan-turbos-latest" },
    { "Custom", NULL, NULL },
};

#define PROVIDER_COUNT (sizeof(s_providers) / sizeof(s_providers[0]))
#define PROVIDER_CUSTOM (PROVIDER_COUNT - 1)

/* One ETS field value handed to claw_llm_set_field(). */
typedef struct {
    const char *field;
    const char *value;
} ets_field_t;

typedef struct {
    uint8_t provider;
    char api_key[LLM_api_keyLength + 1];
    char model[LLM_model_nameLength + 1];
    char base_url[LLM_base_urlLength + 1];
} ets_llm_t;

/* Text parameters are fixed width fields: stop at the first terminator (0x00
 * from ETS, 0xFF of an erased image) or at a non printable byte. */
static void read_text(uint16_t addr, size_t field_len, char *out, size_t out_size)
{
    size_t limit = field_len;
    if (limit + 1 > out_size) {
        limit = out_size - 1;
    }
    const char *src = knx.paramString(addr, (uint32_t)field_len);
    size_t n = 0;
    if (src != NULL) {
        while (n < limit) {
            unsigned char c = (unsigned char)src[n];
            if (c < 0x20 || c > 0x7E) {
                break;
            }
            out[n] = (char)c;
            n++;
        }
    }
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) {
        n--;
    }
    out[n] = '\0';
}

static void ets_read(ets_llm_t *out)
{
    memset(out, 0, sizeof(*out));
    out->provider = knx.paramByte(LLM_service_provider);
    read_text(LLM_api_key, LLM_api_keyLength, out->api_key, sizeof(out->api_key));
    read_text(LLM_model_name, LLM_model_nameLength, out->model, sizeof(out->model));
    read_text(LLM_base_url, LLM_base_urlLength, out->base_url, sizeof(out->base_url));
}

/* Turns the ETS parameters into the official llm_settings fields. */
static size_t ets_resolve(const ets_llm_t *ets, ets_field_t *out, size_t max)
{
    const size_t provider = (ets->provider < PROVIDER_COUNT) ? ets->provider : 0;
    if (ets->provider >= PROVIDER_COUNT) {
        ESP_LOGW(TAG, "provider %u unknown, falling back to %s", (unsigned)ets->provider,
                 s_providers[0].name);
    }
    const char *base_url = (ets->base_url[0] != '\0') ? ets->base_url : s_providers[provider].base_url;
    const char *model = (ets->model[0] != '\0') ? ets->model : s_providers[provider].model;

    size_t n = 0;
    if (n < max) {
        out[n++] = (ets_field_t){ "llm_backend_type", "openai_compatible" };
    }
    if (n < max) {
        out[n++] = (ets_field_t){ "llm_auth_type", "bearer" };
    }
    if (base_url != NULL && n < max) {
        out[n++] = (ets_field_t){ "llm_base_url", base_url };
    }
    if (model != NULL && n < max) {
        out[n++] = (ets_field_t){ "llm_model", model };
    }
    if (ets->api_key[0] != '\0' && n < max) {
        out[n++] = (ets_field_t){ "llm_api_key", ets->api_key };
    }
    return n;
}

bool claw_llm_ets_present(void)
{
    return knx_app_param_is_ets();
}

esp_err_t claw_llm_ets_apply(bool persist)
{
    if (!knx_app_param_is_ets()) {
        ESP_LOGI(TAG, "no ETS parameters (device not programmed), LLM endpoint keeps the stored value");
        return ESP_ERR_INVALID_STATE;
    }
    ets_llm_t ets;
    ets_read(&ets);
    if (ets.provider == PROVIDER_CUSTOM && ets.base_url[0] == '\0') {
        ESP_LOGW(TAG, "provider Custom without LLM_base_url, keeping the stored endpoint");
    }

    ets_field_t fields[5];
    size_t count = ets_resolve(&ets, fields, sizeof(fields) / sizeof(fields[0]));
    bool changed = false;
    for (size_t i = 0; i < count; i++) {
        char current[CLAW_LLM_ETS_VALUE_MAX];
        esp_err_t err = claw_llm_get_field(fields[i].field, current, sizeof(current));
        if (err == ESP_OK && strcmp(current, fields[i].value) == 0) {
            continue;
        }
        err = claw_llm_set_field(fields[i].field, fields[i].value);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "ETS %s=%s rejected: %s", fields[i].field,
                     strcmp(fields[i].field, "llm_api_key") == 0 ? "(hidden)" : fields[i].value,
                     esp_err_to_name(err));
            continue;
        }
        changed = true;
        ESP_LOGI(TAG, "ETS %s=%s", fields[i].field,
                 strcmp(fields[i].field, "llm_api_key") == 0 ? "(set)" : fields[i].value);
    }

    char summary[192];
    claw_llm_summary(summary, sizeof(summary));
    if (!changed) {
        ESP_LOGI(TAG, "LLM endpoint already matches the ETS parameters (%s)", summary);
        return ESP_OK;
    }
    if (!persist) {
        ESP_LOGI(TAG, "LLM endpoint updated in memory only (%s)", summary);
        return ESP_OK;
    }
    const char *message = NULL;
    esp_err_t err = claw_llm_save(&message);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ETS LLM endpoint not saved: %s (LLM %s)",
                 message != NULL ? message : esp_err_to_name(err), summary);
        return err;
    }
    ESP_LOGI(TAG, "LLM endpoint from ETS parameters saved (%s)", summary);
    return ESP_OK;
}

esp_err_t claw_llm_ets_summary(char *buf, size_t size)
{
    if (buf == NULL || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    ets_llm_t ets;
    ets_read(&ets);
    const size_t provider = (ets.provider < PROVIDER_COUNT) ? ets.provider : 0;
    const char *base_url = (ets.base_url[0] != '\0') ? ets.base_url : s_providers[provider].base_url;
    const char *model = (ets.model[0] != '\0') ? ets.model : s_providers[provider].model;
    char key[24];
    size_t len = strlen(ets.api_key);
    if (len == 0) {
        snprintf(key, sizeof(key), "(unset)");
    } else if (len <= 8) {
        snprintf(key, sizeof(key), "****");
    } else {
        snprintf(key, sizeof(key), "%.3s***%s", ets.api_key, ets.api_key + len - 4);
    }
    snprintf(buf, size, "provider=%u (%s) key=%s model=%s url=%s", (unsigned)ets.provider,
             s_providers[provider].name, key, model != NULL ? model : "(unset)",
             base_url != NULL ? base_url : "(unset)");
    return ESP_OK;
}

/* --- boot self-test ------------------------------------------------------ */

static void image_put(uint8_t *image, uint16_t addr, size_t field_len, const char *text)
{
    size_t len = strlen(text);
    if (len > field_len) {
        len = field_len;
    }
    memcpy(image + addr, text, len);
}

static bool field_is(const char *field, const char *expected)
{
    char value[CLAW_LLM_ETS_VALUE_MAX];
    if (claw_llm_get_field(field, value, sizeof(value)) != ESP_OK) {
        return false;
    }
    return strcmp(value, expected) == 0;
}

bool claw_llm_ets_selftest(void)
{
    uint8_t *image = (uint8_t *)calloc(1, KNX_PARAM_MEMORY_MAX);
    if (image == NULL) {
        ESP_LOGE(TAG, "self-test: out of memory");
        return false;
    }
    /* Provider 1 (Qwen) with the API key and a model override: the URL comes
     * from the provider table, the model from LLM_model_name. */
    image[LLM_service_provider] = 1;
    image_put(image, LLM_api_key, LLM_api_keyLength, "sk-selftest-0123456789abcdef");
    image_put(image, LLM_model_name, LLM_model_nameLength, "qwen-max");
    knx_param_set_override(image, KNX_PARAM_MEMORY_MAX);

    bool ok = claw_llm_ets_present() && claw_llm_ets_apply(false) == ESP_OK;
    ok = ok && field_is("llm_backend_type", "openai_compatible") && field_is("llm_auth_type", "bearer");
    ok = ok && field_is("llm_base_url", "https://dashscope.aliyuncs.com/compatible-mode/v1");
    ok = ok && field_is("llm_model", "qwen-max") && field_is("llm_api_key", "sk-selftest-0123456789abcdef");

    /* Provider 8 (Custom): both the URL and the model come from the text
     * parameters, and an empty API key leaves the stored key untouched. */
    image[LLM_service_provider] = 8;
    image_put(image, LLM_base_url, LLM_base_urlLength, "http://192.168.1.10:8080/v1");
    image_put(image, LLM_model_name, LLM_model_nameLength, "my-model");
    memset(image + LLM_api_key, 0, LLM_api_keyLength);
    ok = ok && claw_llm_ets_apply(false) == ESP_OK;
    ok = ok && field_is("llm_base_url", "http://192.168.1.10:8080/v1") && field_is("llm_model", "my-model");
    ok = ok && field_is("llm_api_key", "sk-selftest-0123456789abcdef");

    knx_param_set_override(NULL, 0);
    /* Drops the draft of the emulated images again: the stored record wins. */
    claw_llm_init();
    free(image);
    ESP_LOGI(TAG, "ETS LLM parameter self-test %s (providers=%u)", ok ? "PASSED" : "FAILED",
             (unsigned)PROVIDER_COUNT);
    return ok;
}
