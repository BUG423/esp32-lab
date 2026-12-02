#include <catch2/catch_test_macros.hpp>
#include "test_fixtures.hpp"
#include "nvs_flash.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>

TEST_CASE("reboot pre-read blob then update close reopen", "[runs]")
{
    PartitionEmulationFixture f(0, 6, "eh_nvs");
    REQUIRE(esp_partition_erase_range(f.get_esp_partition(),0,6*4096)==ESP_OK);
    uint32_t expected=0;
    for(unsigned boot=0;boot<100;boot++) {
        REQUIRE(nvs_flash_init_partition_ptr(f.get_esp_partition())==ESP_OK);
        for(unsigned round=0;round<21;round++) {
            nvs_handle_t h;
            REQUIRE(nvs_open_from_partition("eh_nvs","eh_port",NVS_READONLY,&h)==(expected ? ESP_OK:ESP_ERR_NVS_NOT_FOUND));
            if(expected) {
                uint32_t previous=0; size_t length=sizeof(previous);
                REQUIRE(nvs_get_blob(h,"runs",&previous,&length)==ESP_OK);
                REQUIRE(length==4); REQUIRE(previous==expected); nvs_close(h);
            }
            REQUIRE(nvs_open_from_partition("eh_nvs","eh_port",NVS_READWRITE,&h)==ESP_OK);
            uint32_t next=expected+1;
            REQUIRE(nvs_set_blob(h,"runs",&next,sizeof(next))==ESP_OK);
            REQUIRE(nvs_commit(h)==ESP_OK); nvs_close(h);
            REQUIRE(nvs_open_from_partition("eh_nvs","eh_port",NVS_READONLY,&h)==ESP_OK);
            uint32_t check=0; size_t length=sizeof(check);
            REQUIRE(nvs_get_blob(h,"runs",&check,&length)==ESP_OK);
            REQUIRE(length==4); REQUIRE(check==next); nvs_close(h);
            expected=next;
        }
        REQUIRE(nvs_flash_deinit_partition("eh_nvs")==ESP_OK);
    }
    printf("RESULT boots=100 increments=%u pre-read blob->write->close->reopen PASS\n",expected);
}

TEST_CASE("fresh host process pre-read blob update close reopen", "[runs-process]")
{
    const char *file = std::getenv("NVS_REPRO_FLASH_FILE");
    if (!file || !*file) { SKIP("Set NVS_REPRO_FLASH_FILE to existing FF flash image"); }
    auto *control=esp_partition_get_file_mmap_ctrl_input();
    REQUIRE(std::strlen(file)<sizeof(control->flash_file_name));
    std::strcpy(control->flash_file_name,file);
    const uint8_t *flash=nullptr;
    REQUIRE(esp_partition_file_mmap(&flash)==ESP_OK);
    esp_partition_t part={};
    part.address=0;part.size=6*4096;part.erase_size=4096;
    part.type=ESP_PARTITION_TYPE_DATA;part.subtype=ESP_PARTITION_SUBTYPE_DATA_NVS;
    std::strcpy(part.label,"eh_nvs");
    REQUIRE(nvs_flash_init_partition_ptr(&part)==ESP_OK);
    uint32_t expected=0;
    nvs_handle_t h;
    esp_err_t open=nvs_open_from_partition("eh_nvs","eh_port",NVS_READONLY,&h);
    REQUIRE((open==ESP_OK || open==ESP_ERR_NVS_NOT_FOUND));
    if(open==ESP_OK) {
        size_t length=sizeof(expected);
        const esp_err_t read=nvs_get_blob(h,"runs",&expected,&length);
        REQUIRE((read==ESP_OK || read==ESP_ERR_NVS_NOT_FOUND));
        if(read==ESP_OK) REQUIRE(length==4);
        nvs_close(h);
    }
    const uint32_t previous_boot=expected;
    for(unsigned round=0;round<21;round++) {
        if(expected) {
            REQUIRE(nvs_open_from_partition("eh_nvs","eh_port",NVS_READONLY,&h)==ESP_OK);
            uint32_t previous=0;size_t length=sizeof(previous);
            REQUIRE(nvs_get_blob(h,"runs",&previous,&length)==ESP_OK);
            REQUIRE(previous==expected); REQUIRE(length==4);nvs_close(h);
        }
        REQUIRE(nvs_open_from_partition("eh_nvs","eh_port",NVS_READWRITE,&h)==ESP_OK);
        uint32_t next=expected+1;
        REQUIRE(nvs_set_blob(h,"runs",&next,sizeof(next))==ESP_OK);
        REQUIRE(nvs_commit(h)==ESP_OK);nvs_close(h);
        REQUIRE(nvs_open_from_partition("eh_nvs","eh_port",NVS_READONLY,&h)==ESP_OK);
        uint32_t check=0;size_t length=sizeof(check);
        REQUIRE(nvs_get_blob(h,"runs",&check,&length)==ESP_OK);
        REQUIRE(check==next);REQUIRE(length==4);nvs_close(h);
        expected=next;
    }
    REQUIRE(nvs_flash_deinit_partition("eh_nvs")==ESP_OK);
    esp_partition_get_file_mmap_ctrl_input()->remove_dump=false;
    REQUIRE(esp_partition_file_munmap()==ESP_OK);
    printf("PROCESS_RESULT previous=%u increments=%u PASS\n",previous_boot,expected);
}
