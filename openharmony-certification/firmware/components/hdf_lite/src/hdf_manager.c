/*
 * Copyright (c) 2026 OpenHarmony Certification Project
 * Licensed under the Apache License, Version 2.0 (the "License");
 */

#include "hdf_manager.h"
#include "hdf_log.h"
#include <string.h>
#include <stdbool.h>

#define MAX_HDF_DRIVERS 16

static const struct HdfDriverEntry *s_driverRegistry[MAX_HDF_DRIVERS];
static uint32_t s_driverCount = 0;
static struct HdfDeviceObject s_devices[MAX_HDF_DRIVERS];
static bool s_initialized;

int32_t HdfRegisterDriver(const struct HdfDriverEntry *entry)
{
    if (entry == NULL || entry->driverName == NULL) {
        return HDF_ERR_INVALID_PARAM;
    }
    if (s_driverCount >= MAX_HDF_DRIVERS) {
        return HDF_FAILURE;
    }

    if (s_initialized) return HDF_FAILURE;
    for (uint32_t i = 0; i < s_driverCount; ++i)
        if (strcmp(entry->driverName, s_driverRegistry[i]->driverName) == 0) return HDF_FAILURE;
    s_driverRegistry[s_driverCount++] = entry;
    HDF_LOGI("Registered HDF driver: %s", entry->driverName);
    return HDF_SUCCESS;
}

int32_t HdfDeviceManagerInit(void)
{
    if (s_initialized) return HDF_SUCCESS;
    for (uint32_t i = 0; i < s_driverCount; ++i) {
        const struct HdfDriverEntry *entry = s_driverRegistry[i];
        s_devices[i] = (struct HdfDeviceObject){.deviceName = entry->driverName};
        int32_t result = entry->Bind ? entry->Bind(&s_devices[i]) : HDF_SUCCESS;
        if (result == HDF_SUCCESS && entry->Init) result = entry->Init(&s_devices[i]);
        if (result != HDF_SUCCESS) {
            if (entry->Release) entry->Release(&s_devices[i]);
            while (i > 0) { --i; if (s_driverRegistry[i]->Release) s_driverRegistry[i]->Release(&s_devices[i]); }
            return result;
        }
    }
    s_initialized = true;
    return HDF_SUCCESS;
}
