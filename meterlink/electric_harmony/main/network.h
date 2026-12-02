#ifndef EH_NETWORK_H
#define EH_NETWORK_H
#include <stdbool.h>
void eh_network_start(const char *device_id);
bool eh_network_ready(void);
int eh_network_publish(const char *json);
const char *eh_network_topic(void);
int eh_network_rssi(void);
#endif
