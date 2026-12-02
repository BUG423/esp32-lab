#pragma once
#include "spool_core.h"
size_t sw_payload(char *,size_t,const sp_item_t *,size_t,const char *,uint64_t);
bool sw_ack_line(const char *,unsigned,const char *,const char *);
bool sw_suback(const char *,unsigned);
