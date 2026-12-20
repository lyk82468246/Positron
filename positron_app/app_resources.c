/*
 * positron_app/app_resources.c - private Browser/Core resource adapter.
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "app_resources.h"
#include "app_url_router.h"
#include "app_runtime_app.h"
#include "positron_core.h"

static char *app_resources_dup_text(const char *source, size_t max_bytes)
{
    size_t length;
    char *copy;

    if (source == NULL || max_bytes <= 1) {
        return NULL;
    }
    length = strlen(source);
    if (length >= max_bytes) {
        return NULL;
    }
    copy = (char *) malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, source, length + 1);
    return copy;
}

static AppNavigationResource *app_resources_find(
        AppNavigationRequest *request, const char *url)
{
    AppNavigationResource *resource;

    if (request == NULL || url == NULL) {
        return NULL;
    }
    for (resource = request->resources; resource != NULL;
            resource = resource->next) {
        if (resource->url != NULL && strcmp(resource->url, url) == 0) {
            return resource;
        }
    }
    return NULL;
}

static AppNavigationResource *app_resources_find_index(
        AppNavigationRequest *request, int index)
{
    AppNavigationResource *resource;

    if (request == NULL || index < 0) {
        return NULL;
    }
    for (resource = request->resources; resource != NULL;
            resource = resource->next) {
        if (resource->index == index) {
            return resource;
        }
    }
    return NULL;
}

void AppResources_DestroyRequest(AppNavigationRequest *request)
{
    AppNavigationResource *resource;
    AppNavigationResource *next;

    if (request == NULL) {
        return;
    }
    resource = request->resources;
    while (resource != NULL) {
        next = resource->next;
        free(resource->url);
        free(resource->effective_url);
        free(resource);
        resource = next;
    }
    request->resources = NULL;
    request->resource_count = 0;
}

int AppResources_Register(AppNavigationRequest *request, const char *url,
        int required, unsigned int role_mask, int *out_index)
{
    AppNavigationResource *resource;
    size_t length;
    int index;
    int rc;

    if (request == NULL || request->resource_transaction == NULL ||
            url == NULL || url[0] == '\0' || out_index == NULL) {
        if (request != NULL && required) {
            request->resource_registration_failed = 1;
        }
        return 1;
    }
    length = strlen(url);
    if (length == 0 || length >= APP_HOST_URL_MAX) {
        if (required) {
            request->resource_registration_failed = 1;
        }
        return 1;
    }
    resource = app_resources_find(request, url);
    if (resource != NULL) {
        rc = PBrowser_NavigationResourceRegister(
                request->resource_transaction, url, required, role_mask,
                &index);
        if (rc != PBROWSER_OK || index != resource->index) {
            if (required) {
                request->resource_registration_failed = 1;
            }
            return 1;
        }
        *out_index = resource->index;
        return 0;
    }
    if (request->resource_count >= PBROWSER_NAVIGATION_RESOURCE_MAX) {
        if (required) {
            request->resource_registration_failed = 1;
        }
        return 1;
    }
    rc = PBrowser_NavigationResourceRegister(
            request->resource_transaction, url, required, role_mask,
            &index);
    if (rc != PBROWSER_OK) {
        if (required) {
            request->resource_registration_failed = 1;
        }
        return 1;
    }
    resource = (AppNavigationResource *) malloc(sizeof(*resource));
    if (resource == NULL) {
        if (required) {
            request->resource_registration_failed = 1;
        }
        (void) PBrowser_NavigationResourceFail(
                request->resource_transaction, index,
                PBROWSER_NAVIGATION_FAILURE_MEMORY);
        return 1;
    }
    memset(resource, 0, sizeof(*resource));
    resource->index = index;
    resource->url = app_resources_dup_text(url, APP_HOST_URL_MAX);
    if (resource->url == NULL) {
        free(resource);
        if (required) {
            request->resource_registration_failed = 1;
        }
        (void) PBrowser_NavigationResourceFail(
                request->resource_transaction, index,
                PBROWSER_NAVIGATION_FAILURE_MEMORY);
        return 1;
    }
    resource->next = request->resources;
    request->resources = resource;
    request->resource_count++;
    *out_index = index;
    return 0;
}

int AppResources_GetInfo(AppNavigationRequest *request,
        AppNavigationResource *resource,
        PBrowserNavigationResourceInfo *out_info)
{
    if (request == NULL || resource == NULL || out_info == NULL ||
            request->resource_transaction == NULL) {
        return 1;
    }
    memset(out_info, 0, sizeof(*out_info));
    out_info->size = sizeof(*out_info);
    return PBrowser_NavigationResourceGet(request->resource_transaction,
            resource->index, out_info) == PBROWSER_OK ? 0 : 1;
}

int AppResources_FindPending(AppNavigationRequest *request,
        AppNavigationResource **out_resource)
{
    AppNavigationResource *resource;
    PBrowserNavigationResourceInfo info;

    if (out_resource == NULL) {
        return 1;
    }
    *out_resource = NULL;
    if (request == NULL) {
        return 1;
    }
    for (resource = request->resources; resource != NULL;
            resource = resource->next) {
        if (AppResources_GetInfo(request, resource, &info) == 0 &&
                info.state == PBROWSER_NAVIGATION_RESOURCE_PENDING &&
                !info.attempted) {
            *out_resource = resource;
            return 0;
        }
    }
    return 1;
}

int AppResources_PendingCount(AppNavigationRequest *request)
{
    PBrowserNavigationResourceStats stats;

    if (request == NULL || request->resource_transaction == NULL) {
        return 0;
    }
    memset(&stats, 0, sizeof(stats));
    stats.size = sizeof(stats);
    if (PBrowser_NavigationResourceGetStats(
            request->resource_transaction, &stats) != PBROWSER_OK) {
        return 0;
    }
    return stats.resources_pending;
}

int AppResources_Fetch(void *pw, const char *url,
        char **out_data, int *out_len)
{
    AppNavigationRequest *request;
    AppNavigationResource *resource;
    PBrowserNavigationResourceInfo info;
    char *data;
    int index;
    int copied;

    request = (AppNavigationRequest *) pw;
    if (out_data == NULL || out_len == NULL) {
        return 1;
    }
    *out_data = NULL;
    *out_len = 0;
    if (request == NULL || url == NULL || url[0] == '\0' ||
            AppResources_Register(request, url, request->resource_policy,
            request->resource_role_mask, &index) != 0) {
        return 1;
    }
    resource = app_resources_find_index(request, index);
    if (resource == NULL || AppResources_GetInfo(request, resource, &info) != 0 ||
            info.state != PBROWSER_NAVIGATION_RESOURCE_READY ||
            info.data_bytes < 0) {
        return 1;
    }
    data = (char *) malloc(info.data_bytes ? (size_t) info.data_bytes : 1U);
    if (data == NULL) {
        return 1;
    }
    copied = 0;
    if (PBrowser_NavigationResourceCopyData(
            request->resource_transaction, resource->index, data,
            info.data_bytes ? info.data_bytes : 1, &copied) != PBROWSER_OK ||
            copied != info.data_bytes) {
        free(data);
        return 1;
    }
    *out_data = data;
    *out_len = copied;
    return 0;
}

int AppResources_FetchImage(void *pw, const char *url,
        char **out_data, int *out_len)
{
    AppNavigationRequest *request;
    AppNavigationResource *resource;
    PBrowserNavigationResourceInfo info;

    if (AppResources_Fetch(pw, url, out_data, out_len) == 0) {
        if (*out_len == 0) {
            free(*out_data);
            *out_data = NULL;
            return PCORE_IMAGE_FETCH_TERMINAL_FAIL;
        }
        return PCORE_IMAGE_FETCH_READY;
    }
    request = (AppNavigationRequest *) pw;
    if (request == NULL || url == NULL || url[0] == '\0') {
        return PCORE_IMAGE_FETCH_TERMINAL_FAIL;
    }
    resource = app_resources_find(request, url);
    if (resource != NULL && AppResources_GetInfo(request, resource, &info) == 0 &&
            info.state == PBROWSER_NAVIGATION_RESOURCE_PENDING) {
        return PCORE_IMAGE_FETCH_PENDING;
    }
    return PCORE_IMAGE_FETCH_TERMINAL_FAIL;
}

void AppResources_Free(void *pw, char *data)
{
    (void) pw;
    free(data);
}

int AppResources_Resolve(void *pw, const char *base_url,
        const char *reference, char *out_url, int out_capacity)
{
    AppNavigationRequest *request;
    AppNavigationResource *resource;
    const char *effective_base;

    if (reference == NULL || out_url == NULL || out_capacity <= 1) {
        return 1;
    }
    request = (AppNavigationRequest *) pw;
    effective_base = base_url;
    if (request != NULL && request->runtime_app != NULL)
        return AppRuntimeApp_Resolve(request->runtime_app, base_url,
                reference, out_url, out_capacity);
    if (request != NULL && base_url != NULL) {
        for (resource = request->resources; resource != NULL;
                resource = resource->next) {
            if (resource->url != NULL && strcmp(resource->url, base_url) == 0 &&
                    resource->effective_url != NULL &&
                    resource->effective_url[0] != '\0') {
                effective_base = resource->effective_url;
                break;
            }
        }
    }
    return AppUrlRouter_ResolveNetworkReference(effective_base, reference,
            out_url, out_capacity);
}

int AppResources_SetEffectiveUrl(AppNavigationRequest *request, int index,
        const char *effective_url)
{
    AppNavigationResource *resource;
    size_t length;

    if (request == NULL || index < 0 || effective_url == NULL) {
        return 1;
    }
    resource = app_resources_find_index(request, index);
    if (resource == NULL) {
        return 1;
    }
    length = strlen(effective_url);
    if (length == 0 || length >= APP_HOST_URL_MAX) {
        return 1;
    }
    {
        char *copy = app_resources_dup_text(effective_url, APP_HOST_URL_MAX);
        if (copy == NULL) {
            return 1;
        }
        free(resource->effective_url);
        resource->effective_url = copy;
    }
    return 0;
}
