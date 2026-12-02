#pragma once
#include <stdbool.h>
#include "cJSON.h"

void bringup_network_init(void);
void bringup_network_poll(void);
void bringup_network_status(cJSON *root);
bool bringup_network_command(const char *line,cJSON *root);
