#include <stdio.h>
#include <string.h>
#include "game.h"
#include "netplay.h"

CARD_TEXT_WORKSPACES card_text;
CARD_DIALOG card_dialog;
CARD_PROMPT card_prompts[CARD_PROMPT_COUNT];
CARD_STORAGE card_storage;
CARD_FILES card_files;
const CARD_STORAGE card_storage_defaults = {
    .preview = {-1, -1, {-1, -1}}
};

typedef struct GAME_SAVE_FILE
{
    uint8 magic[4];
    uint32 version;
    uint32 checksum;
    CARD_SAVE_DATA data;
} GAME_SAVE_FILE;

_Static_assert(sizeof(GAME_SAVE_FILE) == 176, "Stable save file layout");

static uint32 save_checksum(const CARD_SAVE_DATA *data)
{
    uint32 hash = 2166136261;
    for (uint32 i = 0; i < CARD_DATA_SIZE; i++)
    {
        hash = (hash ^ data->bytes[i]) * 16777619;
    }
    return hash;
}

static sint32 read_save(void)
{
    GAME_SAVE_FILE file;
    if (netplay_active())
        return 0;
    sint32 size = xport_load(&file, sizeof(file));
    if (!size)
    {
        return 0;
    }
    if (size != sizeof(file) || memcmp(file.magic, "FFSV", 4) || file.version != 1 || file.checksum != save_checksum(&file.data) || file.data.stage > 25 || file.data.player_count < 1 || file.data.player_count > 2 || file.data.character_type[0] > 3 || file.data.character_type[1] > 3 || file.data.difficulty >= GAME_DIFFICULTY_COUNT || file.data.pad_cfg[0] >= 8 || file.data.pad_cfg[1] >= 8)
    {
#if defined(_DEBUG)
        fprintf(stderr, "Cannot load Fighting Force save: storage error or invalid payload\n");
#endif
        return -1;
    }
    card_files.save.data = file.data;
    return 1;
}

static sint32 write_save(void)
{
    if (netplay_active())
        return 0;
    GAME_SAVE_FILE file = {
        {'F', 'F', 'S', 'V'},
        1
    };
    game_settings_capture_card();
    file.data = card_files.save.data;
    file.checksum = save_checksum(&file.data);
    sint32 result = xport_save(&file, sizeof(file));
    if (result != 1)
    {
#if defined(_DEBUG)
        fprintf(stderr, "Cannot store Fighting Force save\n");
#endif
    }
    return result;
}

uint32 card_settings_load_dialog(void)
{
    if (read_save() == 1)
    {
        game_settings_restore_card();
    }
    return 0;
}

sint32 card_menu_load_settings(uint32 retained_s3)
{
    sint32 result = read_save();
    if (result == 1)
    {
        game_settings_restore_card();
    }
    return result;
}

sint32 card_menu_load_game(uint32 retained_s3)
{
    sint32 result = read_save();
    if (result != 1)
    {
        return result;
    }
    const CARD_SAVE_DATA *data = &card_files.save.data;
    game_settings_restore_card();
    menu.loaded_game.stage = data->stage;
    menu.loaded_game.player_count = data->player_count;
    for (uint32 i = 0; i < 2; i++)
    {
        actor_types[i] = data->character_type[i];
        actor_health[i].hp = data->health[i];
        player_scores[i].val = data->score[i];
        player_scores[i].continue_threshold = data->continue_threshold[i];
    }
    level_transition.continues = data->continues;
    level_transition.route_choice = data->route_choice;
    menu.loaded_game.ready = 1;
    menu.skip_scene = 1;
    return 1;
}

sint32 card_menu_save_settings(void)
{
    /* retain progress when only settings are changed */
    sint32 result = read_save();
    if (result < 0)
    {
        return -1;
    }
    if (!result)
    {
        memset(&card_files.save.data, 0, sizeof(card_files.save.data));
        card_files.save.data.player_count = 1;
        card_files.save.data.health[0] = 380;
    }
    return write_save();
}

sint32 card_save_dialog(void)
{
    CARD_SAVE_DATA *data = &card_files.save.data;
    memset(data, 0, sizeof(*data));
    data->stage = game_session.stage;
    data->player_count = game_session.player_count;
    for (uint32 i = 0; i < 2; i++)
    {
        data->character_type[i] = actor_types[i];
        data->health[i] = actor_health[i].hp;
        data->score[i] = player_scores[i].val;
        data->continue_threshold[i] = player_scores[i].continue_threshold;
    }
    data->continues = level_transition.continues;
    data->route_choice = level_transition.route_choice;
    return write_save();
}
