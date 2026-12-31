#if USE_NET
    #include <stddef.h>
    #include <stdlib.h>
    #include <string.h>
    #include "game.h"
    #include "net.h"
    #include "netplay_world.h"

    /* only value types belong here, resources and callbacks stay local */
    #define WORLD_FIELDS(X) \
        X(GAME_SESSION, game_session, ) \
        X(uint32, random_seed, ) \
        X(LEVEL_TRANSITION, level_transition, ) \
        X(uint32, level_script_cursor, ) \
        X(LEVEL_SCRIPT_SCENE, level_script_scene, ) \
        X(LEVEL_WAVE, level_wave, ) \
        X(uint8, game_pause_flags, ) \
        X(CAMERA, camera, ) \
        X(CHARACTER_MENU, character_menu, ) \
        X(PLAYER_SCORE, player_scores, [PLAYER_COUNT]) \
        X(uint32, player_repeat_counts, [PLAYER_COUNT]) \
        X(HUD, hud, ) \
        X(PAD_GAME_STATE, pad_game, ) \
        X(PAD_DECODE_STATE, pad_decode, ) \
        X(PAD_ACTION_STATE, pad_action, ) \
        X(PAD_MENU_STATE, pad_menu, ) \
        X(PAD_REPORT, pad_reports, [PAD_PLAYER_COUNT]) \
        X(ACTION_HISTORY, action_history, ) \
        X(ACTOR_COLLISION, actor_col, ) \
        X(ACTOR_ITEMS, actor_items, [ACTOR_COUNT]) \
        X(ACTOR_POSE, actor_poses, [ACTOR_POSE_COUNT]) \
        X(sint16, actor_types, [ACTOR_COUNT]) \
        X(FIXED_VEC3, actor_positions, [ACTOR_COUNT]) \
        X(ACTOR_ORIENTATION, actor_orientation, [ACTOR_COUNT]) \
        X(ACTOR_HEALTH, actor_health, [ACTOR_COUNT]) \
        X(ACTOR_MOVEMENT, actor_movement, [ACTOR_COUNT]) \
        X(ACTOR_CONTACT, actor_contacts, [ACTOR_COUNT]) \
        X(ACTOR_LIFECYCLE, actor_lifecycle, [ACTOR_COUNT]) \
        X(uint16, actor_bonus_counts, [ACTOR_COUNT]) \
        X(uint16, actor_bonus_totals, [ACTOR_COUNT]) \
        X(sint16, actor_companions, [ACTOR_COUNT]) \
        X(ACTOR_PAIR_MOTION, actor_pair_motion, [ACTOR_COUNT]) \
        X(ACTOR_TRAIL, actor_trails, [ACTOR_COUNT]) \
        X(ACTOR_COMBAT, actor_combat, [ACTOR_COUNT]) \
        X(ACTOR_STATUS, actor_status, [ACTOR_COUNT]) \
        X(ACTOR_LIGHTING, actor_lighting, [ACTOR_COUNT]) \
        X(uint32, actor_ambient_shade, ) \
        X(ACTOR_TARGETING, actor_targeting, ) \
        X(uint32, animation_fall_exit, ) \
        X(CHARACTER_NAME_ID, character_name_types, [CHARACTER_NAME_TYPE_COUNT]) \
        X(CHARACTER_NAME_ID, character_actor_names, [CHARACTER_NAME_ACTOR_COUNT]) \
        X(uint32, character_name_cursor, [CHARACTER_NAME_POOL_COUNT]) \
        X(COLLISION_DROPS, col_drops, ) \
        X(ITEM_CORRECTION, item_corrections, [DYNAMIC_ITEM_TYPE_COUNT]) \
        X(sint8, dynamic_item_uses, [DYNAMIC_ITEM_TYPE_COUNT]) \
        X(MODEL_OBJECT, dynamic_objects, [DYNAMIC_OBJECT_COUNT]) \
        X(EFFECT, effects, [EFFECT_COUNT]) \
        X(uint32, effect_rotate_cursor, ) \
        X(sint32, dir_distance, ) \
        X(ITEM_PICKUP, item_pickup, ) \
        X(sint32, lab_tank_level, ) \
        X(LIFT, lift, ) \
        X(NPC_ATTACK_GEOMETRY, npc_attack_geometry, ) \
        X(sint32, npc_fall_speed_limit, ) \
        X(uint16, npc_drop_phase, ) \
        X(uint32, npc_update_idx, ) \
        X(NPC_BEHAVIOR_CYCLE, npc_behavior_cycle, ) \
        X(uint32, npc_ai_storage, [NPC_AI_STORAGE_WORD_COUNT]) \
        X(NPC_BEHAVIOR_ROW, npc_behavior_rows, [NPC_BEHAVIOR_ROW_COUNT]) \
        X(NPC_TARGET, npc_targets, [NPC_BEHAVIOR_ACTOR_COUNT]) \
        X(sint32, npc_target_distances, [NPC_BEHAVIOR_ACTOR_COUNT]) \
        X(sint32, npc_target_priorities, [NPC_TARGET_PRIORITY_COUNT]) \
        X(STAGE_ANIMATION, stage_animation, ) \
        X(SUSPENDED, suspended, ) \
        X(sint16, train_accel, [TRAIN_SIDE_COUNT]) \
        X(VEHICLE_STEERING, vehicle_steering, ) \
        X(WORLD_OBJECTS, world_objects, ) \
        X(sint16, world_object_height, [MODEL_TYPE_COUNT]) \
        X(WORLD_REGION_KIND, world_region_kinds, [WORLD_REGION_KIND_COUNT])

typedef struct WORLD_IMAGE
{
    uint32 match, epoch, generation, tick, slot, check;
    #define MEMBER(type, name, dims) type name dims;
    WORLD_FIELDS(MEMBER)
    #undef MEMBER
    uint32 stream[ACTOR_COUNT];
    uint8 animation[ACTOR_COUNT][sizeof(ACTOR_ANIMATION) - offsetof(ACTOR_ANIMATION, frame)];
    uint32 profile[NPC_BEHAVIOR_ACTOR_COUNT], bank[NPC_BEHAVIOR_ACTOR_COUNT], first[NPC_BEHAVIOR_ACTOR_COUNT];
    uint8 behavior[NPC_BEHAVIOR_ACTOR_COUNT][sizeof(NPC_BEHAVIOR_ACTOR) - offsetof(NPC_BEHAVIOR_ACTOR, behavior)];
    COLLISION_REGION regions[COLLISION_REGION_COUNT];
    uint32 count, sel, named[COLLISION_NAMED_REGION_COUNT], contact[ACTOR_COUNT], x, z, side;
    uint16 flags[ACTOR_COUNT];
    sint16 heading[ACTOR_COUNT];
    uint32 menu_row, checksum;
} WORLD_IMAGE;

_Static_assert(sizeof(WORLD_IMAGE) <= NET_SESSION_STATE_LIMIT, "world size");

static uint32 image_checksum(const WORLD_IMAGE *w)
{
    const uint8 *bytes = (const uint8 *)w;
    uint32 hash = 2166136261u;
    for (uint32 i = 0; i < offsetof(WORLD_IMAGE, checksum); ++i)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static uint32 region_index(const COLLISION_REGION *region)
{
    return region ? 1 + (uint32)(region - col_regions.data) : 0;
}

static COLLISION_REGION *region_at(uint32 index)
{
    return index ? col_regions.data + (index - 1) : NULL;
}

static uint32 stream_index(ACTOR_ANIMATION_SOURCE src)
{
    if (src.kind == ACTOR_ANIMATION_SOURCE_NONE)
        return 0;
    for (uint32 b = 0; b < ANIMATION_BANK_COUNT; ++b)
        for (uint32 i = 0; i < ANIMATION_COUNT; ++i)
        {
            ACTOR_ANIMATION_SOURCE other = animation_banks[b].stream[i];
            if (src.kind == other.kind && src.stream.header == other.stream.header && src.stream.domain == other.stream.domain)
                return 1 + b * ANIMATION_COUNT + i;
        }
    return 0xffffffffu;
}

static ACTOR_ANIMATION_SOURCE stream_at(uint32 index)
{
    if (!index)
        return (ACTOR_ANIMATION_SOURCE){0};
    --index;
    return animation_banks[index / ANIMATION_COUNT].stream[index % ANIMATION_COUNT];
}

sint32 netplay_world_send(NET_SESSION *session, uint32 token, uint32 match, uint32 epoch, uint32 tick, uint32 slot, uint32 check)
{
    WORLD_IMAGE *w = calloc(1, sizeof(*w));
    if (!w)
        return NET_ERROR_MEMORY;
    w->match = match;
    w->epoch = epoch;
    w->generation = net_session_connection(session, token);
    w->tick = tick;
    w->slot = slot;
    w->check = check;
    #define STORE(type, name, dims) memcpy(&w->name, &name, sizeof(name));
    WORLD_FIELDS(STORE)
    #undef STORE
    w->menu_row = menu.sel_row;
    memcpy(w->regions, col_regions.data, sizeof(w->regions));
    w->count = col_regions.count;
    w->x = col_regions.local_x;
    w->z = col_regions.local_z;
    w->side = col_regions.side;
    w->sel = region_index(col_regions.sel);
    for (uint32 i = 0; i < COLLISION_NAMED_REGION_COUNT; ++i)
        w->named[i] = region_index(col_regions.named[i]);
    for (uint32 i = 0; i < ACTOR_COUNT; ++i)
    {
        w->contact[i] = region_index(col_regions.actor[i].region);
        w->flags[i] = col_regions.actor[i].flags;
        w->heading[i] = col_regions.actor[i].heading;
        w->stream[i] = stream_index(actor_animations[i].src);
        if (w->stream[i] == 0xffffffffu)
        {
            free(w);
            return NET_ERROR_STATE;
        }
        memcpy(w->animation[i], &actor_animations[i].frame, sizeof(w->animation[i]));
    }
    for (uint32 i = 0; i < NPC_BEHAVIOR_ACTOR_COUNT; ++i)
    {
        const NPC_BEHAVIOR_ACTOR *npc = npc_behavior_actors + i;
        w->profile[i] = npc->profile.rows ? npc->profile.first + 1 : 0;
        w->first[i] = npc_action_actors[i].first;
        for (uint32 b = 0; b < NPC_ACTION_BANK_COUNT; ++b)
            if (npc_action_actors[i].actions == npc_actions[b])
                w->bank[i] = b + 1;
        memcpy(w->behavior[i], &npc->behavior, sizeof(w->behavior[i]));
    }
    w->checksum = image_checksum(w);
    sint32 result = net_session_command_checkpoint(session, token, match, tick, (const uint8 *)w, sizeof(*w));
    free(w);
    return result;
}

/* validate before publishing any part of the new world */
static int valid_world(const WORLD_IMAGE *w)
{
    if (w->game_session.stage != game_session.stage || w->game_session.player_count != 2 || w->game_session.mode != 1 || w->actor_types[0] != actor_types[0] || w->actor_types[1] != actor_types[1] || w->game_pause_flags || (w->level_script_cursor != LEVEL_SCRIPT_NONE && w->level_script_cursor >= LEVEL_SCRIPT_WORD_COUNT) || w->count > COLLISION_REGION_COUNT || w->sel > COLLISION_REGION_COUNT || w->world_objects.count > WORLD_OBJECT_COUNT || w->world_objects.tracked_count > WORLD_TRACKED_COUNT)
        return 0;
    for (uint32 i = 0; i < COLLISION_NAMED_REGION_COUNT; ++i)
        if (w->named[i] > COLLISION_REGION_COUNT)
            return 0;
    for (uint32 i = 0; i < ACTOR_COUNT; ++i)
    {
        for (uint32 hand = 0; hand < ACTOR_ITEM_HAND_COUNT; ++hand)
            if (w->actor_items[i].slot[hand] < -1 || w->actor_items[i].slot[hand] >= DYNAMIC_OBJECT_COUNT)
                return 0;
        if (w->contact[i] > COLLISION_REGION_COUNT || w->stream[i] > ANIMATION_BANK_COUNT * ANIMATION_COUNT || (w->stream[i] && !stream_at(w->stream[i]).kind) || w->actor_types[i] < ACTOR_TYPE_NONE || w->actor_types[i] >= ACTOR_TYPE_COUNT)
            return 0;
    }
    for (uint32 i = 0; i < NPC_BEHAVIOR_ACTOR_COUNT; ++i)
        if (w->profile[i] > NPC_BEHAVIOR_ROW_COUNT || w->bank[i] > NPC_ACTION_BANK_COUNT || w->first[i] >= NPC_ACTION_SLOT_COUNT)
            return 0;
    return 1;
}

int netplay_world_apply(const NET_SESSION_STATE *state, uint32 match, uint32 epoch, uint32 generation, uint32 slot, uint32 *check)
{
    if (!state->tick || state->size != sizeof(WORLD_IMAGE))
        return 0;
    const WORLD_IMAGE *w = (const WORLD_IMAGE *)state->data;
    if (w->match != match || w->epoch != epoch || w->generation != generation || w->tick != state->tick || w->slot != slot || w->checksum != image_checksum(w) || !valid_world(w))
        return 0;
    #define LOAD(type, name, dims) memcpy(&name, &w->name, sizeof(name));
    WORLD_FIELDS(LOAD)
    #undef LOAD
    menu.sel_row = w->menu_row;
    memcpy(col_regions.data, w->regions, sizeof(w->regions));
    col_regions.count = w->count;
    col_regions.local_x = w->x;
    col_regions.local_z = w->z;
    col_regions.side = w->side;
    col_regions.sel = region_at(w->sel);
    for (uint32 i = 0; i < COLLISION_NAMED_REGION_COUNT; ++i)
        col_regions.named[i] = region_at(w->named[i]);
    for (uint32 i = 0; i < ACTOR_COUNT; ++i)
    {
        col_regions.actor[i] = (ACTOR_REGION_CONTACT){region_at(w->contact[i]), w->flags[i], w->heading[i]};
        actor_animations[i].src = stream_at(w->stream[i]);
        memcpy(&actor_animations[i].frame, w->animation[i], sizeof(w->animation[i]));
    }
    for (uint32 i = 0; i < NPC_BEHAVIOR_ACTOR_COUNT; ++i)
    {
        NPC_BEHAVIOR_ACTOR *npc = npc_behavior_actors + i;
        npc->profile = w->profile[i] ? (NPC_BEHAVIOR_REFERENCE){npc_behavior_rows, NPC_BEHAVIOR_ROW_COUNT, w->profile[i] - 1} : (NPC_BEHAVIOR_REFERENCE){0};
        npc_action_actors[i] = (NPC_ACTION_BANK_REFERENCE){w->bank[i] ? npc_actions[w->bank[i] - 1] : NULL, w->first[i]};
        memcpy(&npc->behavior, w->behavior[i], sizeof(w->behavior[i]));
    }
    *check = w->check;
    return 1;
}
#endif
