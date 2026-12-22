#pragma once
/* TPUart::Interface::Abstract implementation using the ESP-IDF UART driver.
 * Polled mode (no callback): the KNX stack task calls available()/read() from
 * TPUart::DataLinkLayer::process(), which keeps all bus access single threaded. */

#include <functional>

#include "TPUart/Interface/Abstract.h"

class TpuartEspIdf : public TPUart::Interface::Abstract
{
  public:
    TpuartEspIdf(int rx_gpio, int tx_gpio, int uart_port);
    ~TpuartEspIdf();

    void begin(int baud) override;
    void end() override;
    bool available() override;
    bool availableForWrite() override;
    bool write(char value) override;
    int read() override;
    bool overflow() override;
    void flush() override;
    bool hasCallback() override { return false; }
    void registerCallback(std::function<bool()> callback) override { (void)callback; }

    bool configured() const { return _rx_gpio >= 0 && _tx_gpio >= 0; }
    bool running() const { return _running; }

  private:
    int _rx_gpio;
    int _tx_gpio;
    int _port;
    volatile bool _overflow = false;
};
