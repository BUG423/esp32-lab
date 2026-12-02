# UART1 485 + UART2 4G read-only probe

This isolated ESP-IDF diagnostic combines the existing bounded Modbus probe on UART1 with a read-only AT console on UART2. It initializes no Wi-Fi, MQTT, NVS, PDP session, or application network service.

## Pin assignment

- RS485 TTL output/TXD → ESP32 GPIO19 (UART1 RX)
- RS485 TTL input/RXD ← ESP32 GPIO20 (UART1 TX)
- 4G module TXD → ESP32 GPIO11 (UART2 RX)
- 4G module RXD ← ESP32 GPIO12 (UART2 TX)
- Shared ground and the module's existing supplies remain as wired.

The sensor probe is limited to Modbus function 03/04 reads of two registers. The modem console accepts only `AT`, `ATI`, `AT+CGMM`, `AT+GMR`, `AT+CPIN?`, `AT+CSQ`, `AT+CEREG?`, `AT+CGATT?`, and `AT+CFUN?`; it cannot activate PDP or change modem settings.

Build from this directory using ESP-IDF 5.5.x and the `profiles/uart19-20.defaults` overlay. After flashing, use `PROBE 19 20 9600 1 3 0 30` for a bounded 485 read, then `meterlink/tools/cell_probe.py --port COM8 --rx-gpio 11 --tx-gpio 12` for UART2 AT diagnostics.
