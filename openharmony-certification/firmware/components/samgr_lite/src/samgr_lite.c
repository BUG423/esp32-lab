/* Copyright (c) 2026 OpenHarmony Certification Project. Apache-2.0.
 * Local synchronous, one-way service registry. No SAMGR wire/ABI guarantee. */
#include "samgr_lite.h"
#include "adapter_lock.h"
#include <string.h>
#define MAX_SERVICES 16
#define MAX_FEATURES 8
typedef struct { Feature *feature; IUnknown *api; } FeatureEntry;
typedef struct {
    Service *service;
    IUnknown *default_api;
    FeatureEntry features[MAX_FEATURES];
    unsigned active;
    bool ready;
} Entry;
static Entry services[MAX_SERVICES];
static _Atomic(SemaphoreHandle_t) storage;
static SemaphoreHandle_t lock_table(void)
{
    SemaphoreHandle_t lock = adapter_mutex(&storage);
    if (lock) xSemaphoreTake(lock, portMAX_DELAY);
    return lock;
}
static int find(const char *name)
{
    if (!name) return -1;
    for (int i = 0; i < MAX_SERVICES; ++i)
        if (services[i].service && strcmp(services[i].service->GetName(services[i].service), name) == 0) return i;
    return -1;
}
static int feature_index(Entry *entry, const char *name)
{
    if (!name) return -1;
    for (int i = 0; i < MAX_FEATURES; ++i) {
        Feature *feature = entry->features[i].feature;
        if (feature && strcmp(feature->GetName(feature), name) == 0) return i;
    }
    return -1;
}
static bool register_service(Service *service)
{
    if (!service || !service->GetName || !service->GetName(service) || !*service->GetName(service)) return false;
    SemaphoreHandle_t lock = lock_table();
    if (!lock) return false;
    int index = -1;
    if (find(service->GetName(service)) < 0)
        for (int i = 0; i < MAX_SERVICES; ++i) if (!services[i].service) { index = i; break; }
    if (index >= 0) services[index] = (Entry){.service = service};
    xSemaphoreGive(lock);
    if (index < 0) return false;
    Identity identity = {.queueId = index, .featureId = -1};
    bool ok = !service->Initialize || service->Initialize(service, identity);
    xSemaphoreTake(lock, portMAX_DELAY);
    if (ok) services[index].ready = true;
    else memset(&services[index], 0, sizeof(Entry));
    xSemaphoreGive(lock);
    return ok;
}
static Service *unregister_service(const char *name)
{
    SemaphoreHandle_t lock = lock_table();
    if (!lock) return NULL;
    int i = find(name); Service *result = NULL;
    if (i >= 0 && services[i].ready && !services[i].active) {
        bool empty = true;
        for (int j = 0; j < MAX_FEATURES; ++j) if (services[i].features[j].feature) empty = false;
        if (empty) { result = services[i].service; memset(&services[i], 0, sizeof(Entry)); }
    }
    xSemaphoreGive(lock);
    return result;
}
static bool register_feature(const char *name, Feature *feature)
{
    if (!feature || !feature->GetName || !feature->GetName(feature)) return false;
    SemaphoreHandle_t lock = lock_table();
    if (!lock) return false;
    int i = find(name), j = -1; Service *parent = NULL;
    if (i >= 0 && services[i].ready && !services[i].active && feature_index(&services[i], feature->GetName(feature)) < 0) {
        for (int f = 0; f < MAX_FEATURES; ++f) if (!services[i].features[f].feature) { j = f; break; }
        if (j >= 0) { services[i].features[j].feature = feature; services[i].active++; parent = services[i].service; }
    }
    xSemaphoreGive(lock);
    if (j < 0) return false;
    if (feature->OnInitialize) feature->OnInitialize(feature, parent, (Identity){.queueId = i, .featureId = j});
    xSemaphoreTake(lock, portMAX_DELAY); services[i].active--; xSemaphoreGive(lock);
    return true;
}
static Feature *unregister_feature(const char *name, const char *feature_name)
{
    SemaphoreHandle_t lock = lock_table();
    if (!lock) return NULL;
    int i = find(name), j = -1; Feature *result = NULL;
    if (i >= 0 && services[i].ready && !services[i].active) j = feature_index(&services[i], feature_name);
    if (j >= 0) { result = services[i].features[j].feature; services[i].features[j] = (FeatureEntry){0}; }
    xSemaphoreGive(lock);
    if (result && result->OnStop) result->OnStop(result, (Identity){.queueId = i, .featureId = j});
    return result;
}
static bool register_api(const char *name, const char *feature_name, IUnknown *api)
{
    if (!api) return false;
    SemaphoreHandle_t lock = lock_table();
    if (!lock) return false;
    int i = find(name); bool ok = false;
    if (i >= 0) {
        int j = feature_index(&services[i], feature_name);
        IUnknown **slot = !feature_name ? &services[i].default_api : j >= 0 ? &services[i].features[j].api : NULL;
        if (slot && !*slot) { *slot = api; ok = true; }
    }
    xSemaphoreGive(lock);
    return ok;
}
static IUnknown *get_api(const char *name, const char *feature_name)
{
    SemaphoreHandle_t lock = lock_table();
    if (!lock) return NULL;
    int i = find(name); IUnknown *api = NULL;
    if (i >= 0 && services[i].ready) {
        int j = feature_index(&services[i], feature_name);
        api = !feature_name ? services[i].default_api : j >= 0 ? services[i].features[j].api : NULL;
    }
    xSemaphoreGive(lock);
    return api;
}
static IUnknown *get_default(const char *name) { return get_api(name, NULL); }
static int32_t send_request(const Identity *identity, const Request *request, Handler response)
{
    if (!identity || !request || response) return EC_INVALID; /* Response transport unsupported. */
    SemaphoreHandle_t lock = lock_table();
    if (!lock) return EC_INVALID;
    int i = identity->queueId, j = identity->featureId;
    Entry *entry = i >= 0 && i < MAX_SERVICES ? &services[i] : NULL;
    Service *service = NULL; Feature *feature = NULL;
    if (entry && entry->ready && !entry->active) {
        if (j == -1 && entry->service->MessageHandle) service = entry->service;
        else if (j >= 0 && j < MAX_FEATURES && entry->features[j].feature && entry->features[j].feature->OnMessage)
            feature = entry->features[j].feature;
        if (service || feature) entry->active++;
    }
    xSemaphoreGive(lock);
    if (!service && !feature) return EC_INVALID;
    Request copy = *request;
    bool ok = service ? service->MessageHandle(service, &copy) : feature->OnMessage(feature, &copy);
    xSemaphoreTake(lock, portMAX_DELAY); entry->active--; xSemaphoreGive(lock);
    return ok ? EC_SUCCESS : EC_INVALID;
}
static int32_t send_response(const Request *request, const Response *response)
{ (void)request; (void)response; return EC_INVALID; }
static SamgrLite instance = {
    .RegisterService=register_service, .UnregisterService=unregister_service,
    .RegisterFeature=register_feature, .UnregisterFeature=unregister_feature,
    .RegisterFeatureApi=register_api, .GetFeatureApi=get_api, .GetDefaultFeatureApi=get_default,
    .SendRequest=send_request, .SendResponse=send_response,
};
SamgrLite *SAMGR_GetInstance(void) { return adapter_mutex(&storage) ? &instance : NULL; }
void SAMGR_Bootstrap(void) { (void)SAMGR_GetInstance(); }
