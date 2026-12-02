#ifndef EH_FLASH_CHIP_TRACE_H
#define EH_FLASH_CHIP_TRACE_H

#include "esp_err.h"

#ifndef EH_USE_USER_PAGE_PROGRAM
#define EH_USE_USER_PAGE_PROGRAM 0
#endif

/* Optional diagnostic only. Not installed or built unless the caller opts in.
 *
 * Install/reset/dump/uninstall must run with caches enabled and without any
 * concurrent flash operation. Install before starting Wi-Fi or other writers.
 * Keep the original chip/host instances and callback semantics. Chip and host
 * program_page are observed, up to 16 writes each of 32..64 bytes inside the
 * existing eh_nvs partition. Host FIFO is sampled immediately after the
 * original host callback returns, before chip-level wait_idle/status reads.
 *
 * EH_USE_USER_PAGE_PROGRAM=1 additionally selects a diagnostic USER CMD02
 * host callback for ALL ordinary writes on this default Flash, including
 * short NVS state/bitmap writes and other partitions. This is restricted to
 * non-OPI, non-DTR, unencrypted, <=16 MiB, no-auto-suspend configurations.
 * Generic WREN/wait_idle and native write verification remain in the SDK.
 * It is a project-local diagnostic/workaround candidate, not a root-cause fix.
 */
esp_err_t eh_flash_chip_trace_install(void);
void eh_flash_chip_trace_reset(void);
void eh_flash_chip_trace_dump(void);
esp_err_t eh_flash_chip_trace_uninstall(void);

#endif
