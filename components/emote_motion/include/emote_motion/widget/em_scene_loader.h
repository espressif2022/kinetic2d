/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "emote_motion/widget/em_scene_asset.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EM_SCENE_EMS1_MAGIC   0x31534D45U /* "EMS1" little-endian */
#define EM_SCENE_EMS1_VERSION 1U

typedef struct em_scene_bundle em_scene_bundle_t;

typedef struct {
    uint32_t view_count;
    uint32_t texture_count;
    uint32_t total_raw_texture_bytes;
    uint32_t decoded_texture_bytes;
    uint32_t decoded_texture_count;
    uint32_t metadata_heap_bytes;
    uint32_t active_view_idx;
    bool zero_copy_xip;
} em_scene_loader_stats_t;

/**
 * @brief Open an EMS1 binary scene container from a caller-owned memory span
 *        (e.g. Flash XIP partition mmap or static buffer).
 *
 * The memory span [data, data + size) must remain valid until
 * em_scene_bundle_close() is called.
 *
 * Validates magic, version, header/section bounds, CRC32, string pool,
 * texture descriptors, and the shared action graph. Does not inflate textures
 * until a view is activated.
 */
esp_err_t em_scene_bundle_open(const void *data, size_t size, em_scene_bundle_t **out_bundle);

/**
 * @brief Close a scene bundle and release all decoded PSRAM textures and metadata.
 */
void em_scene_bundle_close(em_scene_bundle_t *bundle);

/**
 * @brief Configure the maximum decoded PSRAM texture cache budget across view switches.
 *
 * Default is 0 (evict any decoded textures not referenced by the newly activated view).
 * Non-zero budgets retain recently used textures via LRU eviction.
 */
void em_scene_bundle_set_texture_cache_bytes(em_scene_bundle_t *bundle, size_t max_bytes);

uint32_t em_scene_bundle_view_count(const em_scene_bundle_t *bundle);
float em_scene_bundle_view_angle(const em_scene_bundle_t *bundle, uint32_t view_idx);
const char *em_scene_bundle_view_skin(const em_scene_bundle_t *bundle, uint32_t view_idx);
uint32_t em_scene_bundle_skin_view_count(const em_scene_bundle_t *bundle, const char *skin);

/** Unique decoded texture bytes across the skin (or the full bundle when skin is
 * NULL or empty), excluding raw XIP resources. Returns zero for an empty set,
 * invalid metadata or insufficient scratch space. */
size_t em_scene_bundle_skin_texture_bytes(const em_scene_bundle_t *bundle, const char *skin);

/**
 * @brief Find the view index matching angle_deg (exact or nearest modularly on [0, 360)).
 *        Returns -1 if bundle is NULL or empty.
 */
int em_scene_bundle_find_view(const em_scene_bundle_t *bundle, float angle_deg);

/**
 * @brief Find the view index matching skin + angle_deg (exact or nearest modularly on [0, 360)).
 *        Falls back to skin-agnostic views (skin == "") when no view matches @p skin.
 *        Returns -1 if no matching view exists.
 */
int em_scene_bundle_find_skin_view(const em_scene_bundle_t *bundle, const char *skin, float angle_deg);

/**
 * @brief Activate view @p view_idx, materializing view metadata and decoding any
 *        textures needed by that view on demand into PSRAM (or zero-copy XIP if raw).
 *
 * The returned @p out_asset pointer is borrowed from the bundle and remains valid
 * until the next em_scene_bundle_activate_view()/activate_angle() or close().
 */
esp_err_t em_scene_bundle_activate_view(em_scene_bundle_t *bundle,
                                        uint32_t view_idx,
                                        const em_scene_asset_t **out_asset);

esp_err_t em_scene_bundle_activate_angle(em_scene_bundle_t *bundle,
                                         float angle_deg,
                                         const em_scene_asset_t **out_asset);

esp_err_t em_scene_bundle_activate_skin_angle(em_scene_bundle_t *bundle,
                                              const char *skin,
                                              float angle_deg,
                                              const em_scene_asset_t **out_asset);

/**
 * Stage an angle for a player switch. The active asset and its textures remain
 * valid while the caller prepares the next player. If the angle resolves to
 * the active view, the active asset is returned without staging a replacement.
 * Finish a staged switch before requesting another angle.
 */
esp_err_t em_scene_bundle_prepare_angle(em_scene_bundle_t *bundle, float angle_deg,
                                       const em_scene_asset_t **out_asset);

esp_err_t em_scene_bundle_prepare_skin_angle(em_scene_bundle_t *bundle, const char *skin,
                                             float angle_deg, const em_scene_asset_t **out_asset);

/**
 * Commit or discard a staged view. On commit the caller must release the old
 * player before calling this function. On discard it must release the staged
 * player first.
 */
void em_scene_bundle_finish_view(em_scene_bundle_t *bundle, bool commit);

void em_scene_bundle_get_stats(const em_scene_bundle_t *bundle, em_scene_loader_stats_t *out_stats);

#ifdef __cplusplus
}
#endif
