#ifndef ML_IOT_HAL_H
#define ML_IOT_HAL_H
#include <stdbool.h>
#include "iot_gpio.h"
#include "iot_uart.h"

/* MeterLink board-configuration extensions, NOT OpenHarmony/PHM APIs.
 * Start with no GPIO/UART authorized. Configure before using the real public
 * IoT HAL calls. UART0, USB, boot and N16R8 memory pins are protected.
 * Each UART's configure/init/read/write/deinit belong to one owning task;
 * finish all I/O before closing. GPIO configuration also has one owner.
 * GPIO callbacks execute in ISR context and must obey IDF ISR restrictions;
 * keep callback arguments valid through ISR unregister completion. */
bool ml_iot_hal_allow_gpio(unsigned int pin);
bool ml_iot_hal_configure_uart(unsigned int id, int tx, int rx);
/* Only validates rejected/unsupported calls; never changes any pin. */
bool ml_iot_hal_contract_selftest(void);
#endif
