/* Project-local diagnostic observer/explicitly selected USER PP candidate.
 * No SDK source changes, retries, delays, flash reads or callback logging.
 * The original chip/host context and generic WREN/wait_idle are preserved.
 * With the default option OFF the original host callback is unchanged.
 */
#include "flash_chip_trace.h"
#include "esp_attr.h"
#include "esp_flash.h"
#include "esp_memory_utils.h"
#include "esp_partition.h"
#include "hal/spi_flash_hal.h"
#include "soc/spi_mem_struct.h"
#include "spi_flash_chip_driver.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define TRACE_RECORDS 16u
#define TRACE_BYTES 64u

_Static_assert(offsetof(spi_mem_dev_t, data_buf) == 0x58,
               "The S3 MSPI FIFO observer requires data_buf at offset 0x58");

typedef esp_err_t (*program_page_fn)(esp_flash_t *, const void *, uint32_t, uint32_t);
typedef void (*host_program_page_fn)(spi_flash_host_inst_t *, const void *, uint32_t, uint32_t);
typedef struct {
    uintptr_t source;
    uint32_t address, length;
    esp_err_t result;
    uint8_t before[TRACE_BYTES], after[TRACE_BYTES];
} chip_trace_record_t;
typedef struct {
    uintptr_t source;
    uint32_t address, length, fifo_words;
    uint32_t hw_cmd, hw_addr, hw_user, hw_mosi_dlen;
    uint8_t before[TRACE_BYTES], after[TRACE_BYTES];
    uint32_t fifo[TRACE_BYTES / sizeof(uint32_t)];
} host_trace_record_t;

static DRAM_ATTR spi_flash_chip_t s_observed_driver;
static DRAM_ATTR const spi_flash_chip_t *s_original_driver;
static DRAM_ATTR program_page_fn s_original_program_page;
static DRAM_ATTR spi_flash_host_driver_t s_observed_host_driver;
static DRAM_ATTR const spi_flash_host_driver_t *s_original_host_driver;
static DRAM_ATTR host_program_page_fn s_original_host_program_page;
static DRAM_ATTR spi_mem_dev_t *s_mspi;
static DRAM_ATTR esp_flash_t *s_chip;
static DRAM_ATTR uint32_t s_start, s_end;
static DRAM_ATTR bool s_installed;
static DRAM_ATTR volatile bool s_enabled;
static DRAM_ATTR volatile unsigned s_count, s_dropped;
static DRAM_ATTR volatile chip_trace_record_t s_records[TRACE_RECORDS];
static DRAM_ATTR volatile unsigned s_host_count, s_host_dropped;
static DRAM_ATTR volatile host_trace_record_t s_host_records[TRACE_RECORDS];
#if EH_USE_USER_PAGE_PROGRAM
static DRAM_ATTR volatile uint32_t s_user_calls, s_user_errors, s_user_rejected;
static DRAM_ATTR volatile esp_err_t s_user_last_error;
#endif

/* Volatile byte accesses prevent the compiler from replacing these snapshots
 * with a library memcpy. No helper function or Flash-resident data is touched
 * while the SDK owns the flash bus and has caches disabled.
 */
static esp_err_t IRAM_ATTR observed_program_page(esp_flash_t *chip,
                                                const void *buffer,
                                                uint32_t address,
                                                uint32_t length)
{
    volatile chip_trace_record_t *record = NULL;
    if (s_enabled && chip == s_chip && buffer &&
        length >= 32u && length <= TRACE_BYTES &&
        address >= s_start && address < s_end && length <= s_end - address) {
        if (s_count < TRACE_RECORDS) {
            record = &s_records[s_count++];
            record->source = (uintptr_t)buffer;
            record->address = address;
            record->length = length;
            const volatile uint8_t *bytes = (const volatile uint8_t *)buffer;
            for (uint32_t i = 0; i < length; ++i) record->before[i] = bytes[i];
        } else {
            ++s_dropped;
        }
    }

    const esp_err_t result = s_original_program_page(chip, buffer, address, length);
    if (record) {
        record->result = result;
        const volatile uint8_t *bytes = (const volatile uint8_t *)buffer;
        for (uint32_t i = 0; i < length; ++i) record->after[i] = bytes[i];
    }
    return result;
}

/* The original host callback triggers page-program and waits for the SPI
 * transaction, but the chip's subsequent wait_idle/RDSR has not executed yet.
 * Read FIFO here; doing so after chip program_page returns would sample FIFO
 * overwritten by status commands. On S3 the HAL context declares spi_dev_t*,
 * but the actual registers are spi_mem_dev_t (MSPI W0=+0x58, not SPI +0x98).
 */
static void IRAM_ATTR observed_host_program_page(spi_flash_host_inst_t *host,
                                                const void *buffer,
                                                uint32_t address,
                                                uint32_t length)
{
    volatile host_trace_record_t *record = NULL;
    if (s_enabled && host == s_chip->host && buffer &&
        length >= 32u && length <= TRACE_BYTES &&
        address >= s_start && address < s_end && length <= s_end - address) {
        if (s_host_count < TRACE_RECORDS) {
            record = &s_host_records[s_host_count++];
            record->source = (uintptr_t)buffer;
            record->address = address;
            record->length = length;
            const volatile uint8_t *bytes = (const volatile uint8_t *)buffer;
            for (uint32_t i = 0; i < length; ++i) record->before[i] = bytes[i];
        } else {
            ++s_host_dropped;
        }
    }

#if EH_USE_USER_PAGE_PROGRAM
    /* Same USER CMD02 transaction as SDK memspi_host_program_page, without
     * its cached assert path. Generic code has already sliced <=64-byte
     * FIFO writes, enabled WREN and waited idle; it waits idle again after
     * this callback. Do not limit this override to the trace capture range:
     * 4-byte NVS state updates and default NVS use the same selected path.
     * flags=0 is intentional and only valid with AUTO_SUSPEND disabled.
     */
    if (host == s_chip->host && buffer && length > 0u && length <= TRACE_BYTES &&
        address < 0x1000000u && length <= 0x1000000u - address) {
        spi_flash_trans_t transaction;
        /* Avoid the compiler emitting a Flash-resident memset for aggregate
         * initialization while the SDK has caches disabled.
         */
        volatile uint8_t *transaction_bytes = (volatile uint8_t *)&transaction;
        for (uint32_t i = 0; i < sizeof(transaction); ++i) transaction_bytes[i] = 0;
        transaction.command = 0x02;
        transaction.address_bitlen = 24;
        transaction.address = address;
        transaction.mosi_len = (uint8_t)length;
        transaction.mosi_data = buffer;
        ++s_user_calls;
        const esp_err_t result = host->driver->common_command(host, &transaction);
        s_user_last_error = result;
        if (result != ESP_OK) ++s_user_errors;
    } else {
        /* Never silently truncate an unsupported request to 24-bit/uint8_t.
         * Record any fallback. Native VERIFY remains the result authority.
         */
        ++s_user_rejected;
        s_original_host_program_page(host, buffer, address, length);
    }
#else
    s_original_host_program_page(host, buffer, address, length);
#endif
    if (record) {
        const uint32_t words = (length + 3u) / 4u;
        record->fifo_words = words;
        for (uint32_t i = 0; i < words; ++i) record->fifo[i] = s_mspi->data_buf[i];
        record->hw_cmd = s_mspi->cmd.val;
        record->hw_addr = s_mspi->addr;
        record->hw_user = s_mspi->user.val;
        record->hw_mosi_dlen = s_mspi->mosi_dlen.val;
        const volatile uint8_t *bytes = (const volatile uint8_t *)buffer;
        for (uint32_t i = 0; i < length; ++i) record->after[i] = bytes[i];
    }
}

esp_err_t eh_flash_chip_trace_install(void)
{
    if (s_installed) return ESP_ERR_INVALID_STATE;
    esp_flash_t *chip = esp_flash_default_chip;
    if (!chip || !chip->chip_drv || !chip->chip_drv->program_page ||
        !chip->host || !chip->host->driver || !chip->host->driver->program_page)
        return ESP_ERR_INVALID_STATE;
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "eh_nvs");
    if (!partition) return ESP_ERR_NOT_FOUND;
    if (partition->flash_chip != chip || partition->encrypted || !partition->size ||
        partition->address >= chip->size || partition->size > chip->size - partition->address)
        return ESP_ERR_INVALID_ARG;
    spi_flash_hal_context_t *context = (spi_flash_hal_context_t *)chip->host;
    spi_mem_dev_t *mspi = (spi_mem_dev_t *)context->spi;
    if (mspi != &SPIMEM1) return ESP_ERR_NOT_SUPPORTED;
#if EH_USE_USER_PAGE_PROGRAM
#if CONFIG_SPI_FLASH_AUTO_SUSPEND || CONFIG_ESPTOOLPY_OCT_FLASH || CONFIG_SECURE_FLASH_ENC_ENABLED
    return ESP_ERR_NOT_SUPPORTED;
#endif
    if (!chip->size || chip->size > 0x1000000u ||
        chip->read_mode >= SPI_FLASH_OPI_FLAG ||
        context->base_io_mode != SPI_FLASH_SLOWRD || context->slicer_flags ||
        (context->flags & (SPI_FLASH_HOST_CONTEXT_FLAG_AUTO_SUSPEND |
                           SPI_FLASH_HOST_CONTEXT_FLAG_AUTO_RESUME |
                           SPI_FLASH_HOST_CONTEXT_FLAG_OCTAL_MODE)) ||
        !chip->host->driver->common_command ||
        !esp_ptr_in_iram((const void *)chip->host->driver->common_command))
        return ESP_ERR_NOT_SUPPORTED;
#endif
    if (!esp_ptr_in_iram((const void *)observed_program_page) ||
        !esp_ptr_in_iram((const void *)observed_host_program_page) ||
        !esp_ptr_internal(&s_observed_driver) ||
        !esp_ptr_internal(&s_observed_host_driver) ||
        !esp_ptr_internal((const void *)&s_records[0]) ||
        !esp_ptr_internal((const void *)&s_host_records[0]))
        return ESP_ERR_INVALID_STATE;

    s_chip = chip;
    s_original_driver = chip->chip_drv;
    s_original_program_page = s_original_driver->program_page;
    s_observed_driver = *s_original_driver; /* Cache is enabled during install. */
    s_observed_driver.program_page = observed_program_page;
    s_original_host_driver = chip->host->driver;
    s_original_host_program_page = s_original_host_driver->program_page;
    s_observed_host_driver = *s_original_host_driver;
    s_observed_host_driver.program_page = observed_host_program_page;
    s_mspi = mspi;
    s_start = partition->address;
    s_end = partition->address + partition->size;
    s_count = 0;
    s_dropped = 0;
    s_host_count = 0;
    s_host_dropped = 0;
#if EH_USE_USER_PAGE_PROGRAM
    s_user_calls = 0;
    s_user_errors = 0;
    s_user_rejected = 0;
    s_user_last_error = ESP_OK;
#endif
    s_enabled = true;
    s_installed = true;
    chip->chip_drv = &s_observed_driver;
    chip->host->driver = &s_observed_host_driver;
    return ESP_OK;
}

void eh_flash_chip_trace_reset(void)
{
    s_enabled = false;
    s_count = 0;
    s_dropped = 0;
    s_host_count = 0;
    s_host_dropped = 0;
    s_enabled = s_installed;
}

static void encode(const volatile uint8_t *bytes, unsigned length, char *hex)
{
    static const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < length; ++i) {
        const uint8_t byte = bytes[i];
        hex[i * 2] = digits[byte >> 4];
        hex[i * 2 + 1] = digits[byte & 15];
    }
    hex[length * 2] = '\0';
}

void eh_flash_chip_trace_dump(void)
{
    s_enabled = false;
#if EH_USE_USER_PAGE_PROGRAM
    printf("ML_USER_PP installed=%d calls=%u errors=%u rejected_fallbacks=%u "
           "last_error=%s command=0x02 address_bits=24 flags=0 all_partitions=1\n",
           s_installed, (unsigned)s_user_calls, (unsigned)s_user_errors,
           (unsigned)s_user_rejected, esp_err_to_name(s_user_last_error));
#endif
    printf("ML_CHIP_TRACE_SUMMARY installed=%d count=%u dropped=%u range=0x%x..0x%x\n",
           s_installed, s_count, s_dropped, (unsigned)s_start, (unsigned)s_end);
    const unsigned count = s_count <= TRACE_RECORDS ? s_count : TRACE_RECORDS;
    for (unsigned i = 0; i < count; ++i) {
        const volatile chip_trace_record_t *record = &s_records[i];
        const unsigned length = record->length;
        if (length > TRACE_BYTES) {
            printf("ML_CHIP_TRACE index=%u invalid_record_length=%u\n", i, length);
            continue;
        }
        char before[TRACE_BYTES * 2 + 1], after[TRACE_BYTES * 2 + 1];
        bool changed = false;
        for (unsigned j = 0; j < length; ++j)
            if (record->before[j] != record->after[j]) changed = true;
        encode(record->before, length, before);
        encode(record->after, length, after);
        printf("ML_CHIP_TRACE index=%u address=0x%x length=%u source=0x%lx "
               "internal=%d align4=%u result=%s source_changed=%d before=%s after=%s\n",
               i, (unsigned)record->address, length, (unsigned long)record->source,
               esp_ptr_internal((const void *)record->source),
               (unsigned)(record->source & 3u), esp_err_to_name(record->result),
               changed, before, after);
    }
    printf("ML_HOST_TRACE_SUMMARY installed=%d count=%u dropped=%u mspi=0x%lx fifo_offset=0x58\n",
           s_installed, s_host_count, s_host_dropped, (unsigned long)s_mspi);
    const unsigned host_count = s_host_count <= TRACE_RECORDS ? s_host_count : TRACE_RECORDS;
    for (unsigned i = 0; i < host_count; ++i) {
        const volatile host_trace_record_t *record = &s_host_records[i];
        const unsigned length = record->length;
        const unsigned words = record->fifo_words;
        if (length > TRACE_BYTES || words > TRACE_BYTES / sizeof(uint32_t) ||
            words * sizeof(uint32_t) < length) {
            printf("ML_HOST_TRACE index=%u invalid_record_length=%u words=%u\n", i, length, words);
            continue;
        }
        char before[TRACE_BYTES * 2 + 1], after[TRACE_BYTES * 2 + 1], fifo[TRACE_BYTES * 2 + 1];
        const volatile uint8_t *fifo_bytes = (const volatile uint8_t *)record->fifo;
        bool changed = false, matches = true;
        for (unsigned j = 0; j < length; ++j) {
            if (record->before[j] != record->after[j]) changed = true;
            if (record->before[j] != fifo_bytes[j]) matches = false;
        }
        encode(record->before, length, before);
        encode(record->after, length, after);
        encode(fifo_bytes, words * sizeof(uint32_t), fifo);
        printf("ML_HOST_TRACE index=%u address=0x%x length=%u source=0x%lx "
               "internal=%d align4=%u source_changed=%d fifo_matches=%d "
               "cmd=0x%x addr_reg=0x%x user=0x%x mosi_dlen=0x%x "
               "fifo_words=%u before=%s after=%s fifo=%s\n",
               i, (unsigned)record->address, length, (unsigned long)record->source,
               esp_ptr_internal((const void *)record->source),
               (unsigned)(record->source & 3u), changed, matches,
               (unsigned)record->hw_cmd, (unsigned)record->hw_addr,
               (unsigned)record->hw_user, (unsigned)record->hw_mosi_dlen,
               words, before, after, fifo);
    }
    fflush(stdout);
}

esp_err_t eh_flash_chip_trace_uninstall(void)
{
    if (!s_installed || !s_chip || s_chip->chip_drv != &s_observed_driver ||
        s_chip->host->driver != &s_observed_host_driver)
        return ESP_ERR_INVALID_STATE;
    s_enabled = false;
    s_chip->chip_drv = s_original_driver;
    s_chip->host->driver = s_original_host_driver;
    s_installed = false;
    return ESP_OK;
}
