#include "nvs_diagnostic.h"
#include "nvs.h"
#include "esp_err.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>

static void error_field(cJSON *root,const char *name,esp_err_t error)
{ cJSON_AddStringToObject(root,name,esp_err_to_name(error)); }
void eh_nvs_diagnostic(void)
{
    const char *partitions[]={"nvs","eh_nvs"};
    for (unsigned part=0;part<2;part++) {
        cJSON *root=cJSON_CreateObject();
        if (!root) return;
        cJSON_AddStringToObject(root,"partition",partitions[part]);
        nvs_handle_t handle;
        esp_err_t error=nvs_open_from_partition(partitions[part],"eh_diag",NVS_READWRITE,&handle);
        error_field(root,"open",error);
        if (error==ESP_OK) {
            uint32_t previous=0;
            error_field(root,"previous_u32",nvs_get_u32(handle,"count_u32",&previous));
            uint32_t next=previous+1;
            cJSON_AddNumberToObject(root,"previous",previous);
            cJSON_AddNumberToObject(root,"expected",next);
            char expected_text[32]; snprintf(expected_text,sizeof(expected_text),"counter-%lu",(unsigned long)next);
            unsigned char expected_blob[32];
            for (unsigned i=0;i<sizeof(expected_blob);i++) expected_blob[i]=(unsigned char)(next^i^0xa5);
            error_field(root,"set_u32",nvs_set_u32(handle,"count_u32",next));
            error_field(root,"set_str",nvs_set_str(handle,"text",expected_text));
            error_field(root,"set_blob4",nvs_set_blob(handle,"blob4",&next,sizeof(next)));
            error_field(root,"set_blob32",nvs_set_blob(handle,"blob32",expected_blob,sizeof(expected_blob)));
            error_field(root,"commit",nvs_commit(handle));
            nvs_close(handle);
            error=nvs_open_from_partition(partitions[part],"eh_diag",NVS_READONLY,&handle);
            error_field(root,"reopen",error);
            if (error==ESP_OK) {
                uint32_t actual=0; size_t size;
                error=nvs_get_u32(handle,"count_u32",&actual); error_field(root,"get_u32",error);
                cJSON_AddBoolToObject(root,"u32_matches",error==ESP_OK && actual==next);
                char text[32]={0}; size=sizeof(text);
                error=nvs_get_str(handle,"text",text,&size); error_field(root,"get_str",error);
                cJSON_AddBoolToObject(root,"str_matches",error==ESP_OK && !strcmp(text,expected_text));
                actual=0; size=sizeof(actual);
                error=nvs_get_blob(handle,"blob4",&actual,&size); error_field(root,"get_blob4",error);
                cJSON_AddBoolToObject(root,"blob4_matches",error==ESP_OK && size==sizeof(actual) && actual==next);
                unsigned char blob[32]={0}; size=sizeof(blob);
                error=nvs_get_blob(handle,"blob32",blob,&size); error_field(root,"get_blob32",error);
                cJSON_AddBoolToObject(root,"blob32_matches",error==ESP_OK && size==sizeof(blob) && !memcmp(blob,expected_blob,size));
                nvs_close(handle);
            }
        }
        nvs_stats_t stats={0};
        if (nvs_get_stats(partitions[part],&stats)==ESP_OK) {
            cJSON_AddNumberToObject(root,"used_entries",stats.used_entries);
            cJSON_AddNumberToObject(root,"available_entries",stats.available_entries);
        }
        char *json=cJSON_PrintUnformatted(root);
        if (json) { printf("ML_NVS_DIAG %s\n",json); fflush(stdout); cJSON_free(json); }
        cJSON_Delete(root);
    }
}
