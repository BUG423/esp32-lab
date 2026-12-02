#include "modem_parse.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    /* Echoes, quoted payloads and partial lines must not finish a command. */
    assert(ml_at_terminal_result("AT+MQTTPUB=5,\"topic\",0,0,0,2,\"OK\"\r\n") == 0);
    assert(ml_at_terminal_result("\r\nO") == 0);
    assert(ml_at_terminal_result("\r\nOK") == 0);
    assert(ml_at_terminal_result("\r\nOK\r\n") == 1);
    assert(ml_at_terminal_result("\r0\r") == 1);
    assert(ml_at_terminal_result("\r\n+CME ERROR: 10\r\n") == -1);
    assert(ml_at_terminal_result("\r\nOK\r\n+CME ERROR: 30\r\n") == -1);
    assert(ml_at_terminal_result("\r4\r") == -1);

    /* Real ML307R replies: mode 3 is distinct from registration status 3. */
    assert(ml_at_registration_status("+CEREG: 3,0,,,,0,15\r\nOK\r\n") == 0);
    assert(ml_at_registration_status("+CEREG: 3,3,\"865E\",\"0CA271EF\",7,0,15\r\n") == 3);
    assert(ml_at_registration_status("+CEREG: 0,1\r\nOK\r\n") == 1);
    assert(ml_at_registration_status("+CEREG: 3,5,\"865E\",\"0CA271EF\",7\r\n") == 5);
    assert(ml_at_registration_status("+CEREG: 0\r\n+CEREG: 3,1\r\nOK\r\n") == 1);
    assert(ml_at_registration_status("+CEREG: 1,\"865E\",\"0CA271EF\",7\r\n") == 1);
    assert(ml_at_registration_status("+CEREG: 3,1") == -1);
    assert(ml_at_registration_status("+CEREG: 3,1oops\r\n") == -1);

    assert(ml_at_mqtt_puback("+MQTTPUB: 5,21421,88\r\nOK\r\n"
                            "+MQTTURC: \"puback\",5,21421,0\r\n", 5));
    assert(!ml_at_mqtt_puback("+MQTTPUB: 5,21421,88\r\nOK\r\n"
                             "+MQTTURC: \"puback\",5,2142", 5));
    assert(!ml_at_mqtt_puback("+MQTTPUB: 5,21421,88\r\nOK\r\n"
                             "+MQTTURC: \"puback\",5,21420,0\r\n", 5));
    assert(!ml_at_mqtt_puback("+MQTTPUB: 5,21421,88\r\nOK\r\n"
                             "+MQTTURC: \"puback\",4,21421,0\r\n", 5));
    assert(!ml_at_mqtt_puback("+MQTTURC: \"puback\",5,21421,0\r\n", 5));
    puts("modem parser tests passed: real CEREG replies, fragmented lines, matching MQTT packet ACK");
    return 0;
}
