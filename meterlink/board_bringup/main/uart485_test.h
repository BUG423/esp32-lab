#ifndef BRINGUP_UART485_TEST_H
#define BRINGUP_UART485_TEST_H
#include "cJSON.h"
#include <stdbool.h>
void bringup_uart485_init(const char *mac,const char *boot_id);
void bringup_uart485_poll(void);
void bringup_uart485_status(cJSON *root);
bool bringup_uart485_command(const char *line);
#endif
