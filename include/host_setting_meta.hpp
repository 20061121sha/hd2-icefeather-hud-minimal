#pragma once
#ifndef ICEFEATHER_HOST_SETTING_META_HPP_
#define ICEFEATHER_HOST_SETTING_META_HPP_

// ============================================================================
// Icefeather HUD Minimal — Generic Open-Source Setting Metadata Contract
// File: include/host_setting_meta.hpp
//
// Optional UI metadata extension appended to HostPluginApiV1 for hosts that
// render grouped settings pages, tooltips, units, sliders, steppers, and
// display summaries. Plugins inspect host->struct_size before reading these
// extension pointers so minimal hosts remain fully compatible.
// ============================================================================

#include "host_plugin_api.hpp"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    HOST_SETTING_MAX_GROUP_LEN  = 48,
    HOST_SETTING_MAX_DESC_LEN   = 384,
    HOST_SETTING_MAX_UNIT_LEN   = 16,
    HOST_SETTING_MAX_CHOICES    = 16,
    HOST_SETTING_MAX_CHOICE_LEN = 32
};

typedef enum HostSettingWidget {
    HOST_WIDGET_AUTO      = 0,
    HOST_WIDGET_TOGGLE    = 1,
    HOST_WIDGET_SLIDER    = 2,
    HOST_WIDGET_SEGMENTED = 3,
    HOST_WIDGET_STEPPER   = 4,
    HOST_WIDGET_SWATCH    = 5,
    HOST_WIDGET_KEYBIND   = 6,
    HOST_WIDGET_BUTTON    = 7
} HostSettingWidget;

enum {
    HOST_META_FLAG_REQUIRES_RESTART = 1u << 0,
    HOST_META_FLAG_ADVANCED         = 1u << 1,
    HOST_META_FLAG_HIDDEN           = 1u << 2,
    HOST_META_FLAG_PREVIEW_TOGGLE   = 1u << 3
};

/* Registration descriptor (host deep-copies all pointed-to strings/arrays). */
typedef struct HostSettingMetaV1 {
    uint32_t           struct_size;
    uint32_t           flags;
    const char*        group;
    const char*        description;
    const char*        unit;
    float              step;
    int32_t            decimals;
    int32_t            widget;        /* HostSettingWidget */
    int32_t            order;
    uint32_t           choice_count;
    const char* const* choice_labels;
    const uint32_t*    choice_colors;
} HostSettingMetaV1;

/* Fixed-layout POD metadata view for host UI queries. */
typedef struct HostSettingMetaViewV1 {
    uint32_t flags;
    int32_t  widget;
    int32_t  order;
    int32_t  decimals;
    float    step;
    uint32_t choice_count;
    char     group[HOST_SETTING_MAX_GROUP_LEN];
    char     unit[HOST_SETTING_MAX_UNIT_LEN];
    char     description[HOST_SETTING_MAX_DESC_LEN];
    char     choice_labels[HOST_SETTING_MAX_CHOICES][HOST_SETTING_MAX_CHOICE_LEN];
    uint32_t choice_colors[HOST_SETTING_MAX_CHOICES];
} HostSettingMetaViewV1;

/* Per-page display title, category, and one-line summary. */
typedef struct HostDisplayInfoV1 {
    uint32_t    struct_size;
    const char* display_name;
    const char* category;
    const char* summary;
} HostDisplayInfoV1;

typedef bool (HOST_CALL *HostRegisterSettingMetaFn)(const char* key, const HostSettingMetaV1* meta);
typedef bool (HOST_CALL *HostGetSettingMetaFn)(const char* key, HostSettingMetaViewV1* out_view);
typedef bool (HOST_CALL *HostRegisterDisplayInfoFn)(const char* mod_id, const HostDisplayInfoV1* info);

/* Extended host API layout when host->struct_size covers metadata callbacks. */
typedef struct HostPluginApiV1Extended {
    HostPluginApiV1           base;
    HostRegisterSettingMetaFn RegisterSettingMeta;
    HostGetSettingMetaFn      GetSettingMeta;
    HostRegisterDisplayInfoFn RegisterDisplayInfo;
} HostPluginApiV1Extended;

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* ICEFEATHER_HOST_SETTING_META_HPP_ */
