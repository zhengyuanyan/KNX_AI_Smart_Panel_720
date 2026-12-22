#pragma once
/* ESP-IDF Platform implementation for the OpenKNX/knx V2.4.0 stack.
 * The KNX configuration memory (EEPROM emulation) is kept in RAM and
 * persisted to a file on the LittleFS partition. */

#ifdef ESP_PLATFORM

#include "knx/platform.h"

class EspIdfPlatform : public Platform
{
  public:
    EspIdfPlatform();
    ~EspIdfPlatform() override;

    /* basic stuff */
    void restart() override;
    void fatalError() override;

    /* device identity */
    uint32_t uniqueSerialNumber() override;
    void macAddress(uint8_t *data) override;

    /* configuration memory (EEPROM emulation) */
    uint8_t *getEepromBuffer(uint32_t size) override;
    void commitToEeprom() override;

    uint32_t eepromSize() const { return _eepromSize; }
    const uint8_t *eepromBuffer() const { return _eeprom; }

  private:
    uint8_t *_eeprom = nullptr;
    uint32_t _eepromSize = 0;
};

#endif /* ESP_PLATFORM */
