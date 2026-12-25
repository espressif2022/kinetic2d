/* SPDX-License-Identifier: Apache-2.0 */
#include "em_scene_presentation_priv.h"

#include <math.h>
#include <string.h>

_Static_assert(EM_MOTION_PLAYER_MAX_SEGMENTS <= EM_SCENE_DRAW_ATTACHMENT_BASE,
               "presentation references must distinguish drawables from attachments");

static const char default_skin[] = "default";

static const char *resolve_skin(const em_scene_asset_t *asset, const char *name)
{
    if (!asset || !name || !*name) return NULL;
    if (!strcmp(name, default_skin)) return default_skin;
    const em_scene_presentation_t *p = asset->presentation;
    if (!p) return NULL;
    for (size_t i = 0; p->outfits && i < p->outfit_count; ++i)
        if (p->outfits[i].skin && !strcmp(p->outfits[i].skin, name)) return p->outfits[i].skin;
    for (size_t i = 0; p->attachments && i < p->attachment_count; ++i)
        if (p->attachments[i].skin && !strcmp(p->attachments[i].skin, name)) return p->attachments[i].skin;
    return NULL;
}

bool em_scene_player_has_skin(const em_scene_asset_t *asset, const char *name)
{
    return resolve_skin(asset, name) != NULL;
}

esp_err_t em_scene_player_set_skin(em_scene_player_t *player, const char *name)
{
    const char *selected = player ? resolve_skin(player->asset, name) : NULL;
    if (!selected) return ESP_ERR_INVALID_ARG;
    player->presentation_skin = selected;
    return ESP_OK;
}

static bool drawable_or_empty(uint16_t idx, uint16_t count)
{
    return idx == UINT16_MAX || idx < count;
}

static bool valid_order_ref(uint16_t ref, uint16_t parts, size_t slots)
{
    return ref < parts || (ref >= EM_SCENE_DRAW_ATTACHMENT_BASE &&
                           (size_t)(ref - EM_SCENE_DRAW_ATTACHMENT_BASE) < slots);
}

bool em_scene_presentation_valid(const em_scene_asset_t *asset)
{
    const em_scene_presentation_t *p = asset->presentation;
    if (!p) return true;
    if ((p->order_count && !p->order) || (p->variant_count && !p->variants) ||
        (p->outfit_count && !p->outfits) || (p->attachment_count && !p->attachments)) return false;
    const uint16_t parts = asset->part_count;
    const uint16_t channels = asset->actions->channel_count;
    for (size_t i = 0; i < p->variant_count; ++i) {
        const em_scene_variant_t *rule = &p->variants[i];
        if (rule->channel >= channels || !isfinite(rule->threshold) ||
            !drawable_or_empty(rule->first, parts) || !drawable_or_empty(rule->second, parts) ||
            rule->first == rule->second) return false;
    }

    size_t outfits = 0;
    for (size_t i = 0; i < p->outfit_count; ++i) {
        const em_scene_outfit_t *rule = &p->outfits[i];
        if (!rule->skin || !*rule->skin || !drawable_or_empty(rule->part, parts)) return false;
        const bool first = !i || p->outfits[i - 1].slot != rule->slot;
        if (first) {
            if (rule->slot != outfits++ || strcmp(rule->skin, default_skin) || rule->part == UINT16_MAX)
                return false;
        } else if (!strcmp(rule->skin, default_skin)) {
            return false;
        }
    }

    size_t attachments = 0;
    for (size_t i = 0; i < p->attachment_count; ++i) {
        const em_scene_attachment_t *rule = &p->attachments[i];
        if (!rule->skin || !*rule->skin || rule->channel >= channels || !isfinite(rule->threshold) ||
            !drawable_or_empty(rule->parts[0], parts) || !drawable_or_empty(rule->parts[1], parts))
            return false;
        if (!i || p->attachments[i - 1].slot != rule->slot) {
            if (rule->slot != attachments++ || attachments > parts || strcmp(rule->skin, default_skin) ||
                rule->parts[0] == UINT16_MAX || rule->parts[1] == UINT16_MAX) return false;
        } else {
            const em_scene_attachment_t *previous = &p->attachments[i - 1];
            if (!strcmp(rule->skin, default_skin) || previous->channel != rule->channel ||
                previous->threshold != rule->threshold) return false;
        }
    }
    for (size_t i = 0; i < p->order_count; ++i) {
        const em_scene_order_rule_t *rule = &p->order[i];
        if (rule->channel >= channels || !isfinite(rule->threshold) ||
            !valid_order_ref(rule->part, parts, attachments) ||
            !valid_order_ref(rule->anchor, parts, attachments) || rule->part == rule->anchor)
            return false;
    }
    return true;
}

static uint16_t active_drawable(uint16_t ref, const uint16_t *active)
{
    return ref < EM_SCENE_DRAW_ATTACHMENT_BASE ? ref : active[ref - EM_SCENE_DRAW_ATTACHMENT_BASE];
}

static void apply_order(em_scene_player_t *player, const em_scene_presentation_t *p, const uint16_t *active)
{
    uint16_t *order = player->draw_order;
    const uint16_t count = player->asset->part_count;
    for (uint16_t i = 0; i < count; ++i) order[i] = i;
    for (size_t i = 0; i < p->order_count; ++i) {
        const em_scene_order_rule_t *rule = &p->order[i];
        if (em_scene_player_get_channel(player, rule->channel) < rule->threshold) continue;
        const uint16_t part = active_drawable(rule->part, active);
        const uint16_t relative = active_drawable(rule->anchor, active);
        if (part == relative) continue;
        uint16_t from = 0, anchor = 0;
        for (uint16_t j = 0; j < count; ++j) {
            if (order[j] == part) from = j;
            if (order[j] == relative) anchor = j;
        }
        const uint16_t to = anchor - (from < anchor) + !rule->before;
        if (from < to)
            memmove(order + from, order + from + 1, (to - from) * sizeof(*order));
        if (from > to)
            memmove(order + to + 1, order + to, (from - to) * sizeof(*order));
        order[to] = part;
    }
}

void em_scene_presentation_commit(em_scene_player_t *player)
{
    const em_scene_presentation_t *p = player->asset->presentation;
    if (!p) return;
    const char *skin = player->presentation_skin ? player->presentation_skin : default_skin;
    uint8_t *visible = player->part_visible;
    uint16_t active[EM_SCENE_DRAW_ATTACHMENT_BASE];
    for (size_t i = 0; i < p->variant_count; ++i) {
        const em_scene_variant_t *rule = &p->variants[i];
        const bool above = em_scene_player_get_channel(player, rule->channel) >= rule->threshold;
        const uint16_t hidden = above ? rule->first : rule->second;
        if (hidden != UINT16_MAX) visible[hidden] = 0U;
    }
    for (size_t i = 0; i < p->outfit_count;) {
        const uint16_t slot = p->outfits[i].slot;
        uint16_t selected = p->outfits[i].part;
        size_t end = i;
        while (end < p->outfit_count && p->outfits[end].slot == slot) {
            if (!strcmp(p->outfits[end].skin, skin)) selected = p->outfits[end].part;
            ++end;
        }
        for (; i < end; ++i) {
            const uint16_t part = p->outfits[i].part;
            if (part != UINT16_MAX && part != selected) visible[part] = 0U;
        }
    }
    for (size_t i = 0; i < p->attachment_count;) {
        const em_scene_attachment_t *base = &p->attachments[i];
        const bool above = em_scene_player_get_channel(player, base->channel) >= base->threshold;
        uint16_t selected = base->parts[above];
        size_t end = i;
        while (end < p->attachment_count && p->attachments[end].slot == base->slot) {
            const em_scene_attachment_t *choice = &p->attachments[end++];
            if (!strcmp(choice->skin, skin) && choice->parts[above] != UINT16_MAX)
                selected = choice->parts[above];
        }
        active[base->slot] = selected;
        for (; i < end; ++i) {
            for (size_t state = 0; state < 2; ++state) {
                const uint16_t part = p->attachments[i].parts[state];
                if (part != UINT16_MAX && part != selected) visible[part] = 0U;
            }
        }
    }
    if (p->order_count) apply_order(player, p, active);
}
