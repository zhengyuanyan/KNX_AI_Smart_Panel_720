#include "tpuart_espidf.h"

#include "driver/uart.h"
#include "esp_log.h"

static const char *TAG = "knx_tpuart";

TpuartEspIdf::TpuartEspIdf(int rx_gpio, int tx_gpio, int uart_port)
    : _rx_gpio(rx_gpio), _tx_gpio(tx_gpio), _port(uart_port)
{
}

TpuartEspIdf::~TpuartEspIdf()
{
    end();
}

void TpuartEspIdf::begin(int baud)
{
    if (_running) {
        end();
    }
    if (!configured()) {
        ESP_LOGW(TAG, "TPUart UART not wired (TX GPIO=%d RX GPIO=%d); set KNX_TPUART_TX_GPIO/KNX_TPUART_RX_GPIO in menuconfig",
                 _tx_gpio, _rx_gpio);
        return;
    }

    uart_config_t cfg = {};
    cfg.baud_rate = baud;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_EVEN;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    esp_err_t err = uart_driver_install((uart_port_t)_port, 1024, 512, 0, nullptr, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "install UART%d failed: %s", _port, esp_err_to_name(err));
        return;
    }
    err = uart_param_config((uart_port_t)_port, &cfg);
    if (err == ESP_OK) {
        err = uart_set_pin((uart_port_t)_port, _tx_gpio, _rx_gpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "configure UART%d failed: %s", _port, esp_err_to_name(err));
        uart_driver_delete((uart_port_t)_port);
        return;
    }
    uart_flush_input((uart_port_t)_port);
    _running = true;
    ESP_LOGI(TAG, "TPUart UART%d started: %d baud 8E1 (TX GPIO=%d, RX GPIO=%d)", _port, baud, _tx_gpio, _rx_gpio);
}

void TpuartEspIdf::end()
{
    if (!_running) {
        return;
    }
    _running = false;
    uart_driver_delete((uart_port_t)_port);
}

bool TpuartEspIdf::available()
{
    if (!_running) {
        return false;
    }
    size_t len = 0;
    uart_get_buffered_data_len((uart_port_t)_port, &len);
    return len > 0;
}

bool TpuartEspIdf::availableForWrite()
{
    if (!_running) {
        return false;
    }
    size_t free_len = 0;
    uart_get_tx_buffer_free_size((uart_port_t)_port, &free_len);
    return free_len > 0;
}

bool TpuartEspIdf::write(char value)
{
    if (!_running) {
        return false;
    }
    uart_write_bytes((uart_port_t)_port, &value, 1);
    return true;
}

int TpuartEspIdf::read()
{
    if (!_running) {
        return -1;
    }
    uint8_t c = 0;
    int n = uart_read_bytes((uart_port_t)_port, &c, 1, 0);
    return n == 1 ? (int)c : -1;
}

bool TpuartEspIdf::overflow()
{
    bool ovf = _overflow;
    _overflow = false;
    return ovf;
}

void TpuartEspIdf::flush()
{
    if (_running) {
        uart_flush_input((uart_port_t)_port);
    }
}
