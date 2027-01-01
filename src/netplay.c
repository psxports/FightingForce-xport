#if USE_NET
    #ifdef __EMSCRIPTEN__
        #include <emscripten.h>
    #else
        #define WIN32_LEAN_AND_MEAN
        #define XPORT_NO_PSYQ_CRITICAL_SECTION
        #include <windows.h>
    #endif
    #include <stdlib.h>
    #include <string.h>
    #include "game.h"
    #include "hd.h"
    #include "net.h"
    #include "netplay.h"
    #include "netplay_world.h"
    #include "netplay_inputs.h"

enum
{
    ROOM_PRESETS = LEVEL_NAME_END_SEQUENCE * GAME_DIFFICULTY_COUNT
};

/* compact framing only, every fixed input still carries the preceding checksum */
static const NET_SESSION_CONFIG config = {"fightingforce", "FFRM", "FFPK", "FFLN", 9, ROOM_PRESETS, 1, 0x46464332, 37846, xport_frame, .manual_handoff = 0, .fast_recovery = 1, .compact = NET_SESSION_SPARSE};
static NET_SESSION *session, *routes[2];
static int playing, returning, trace;
static const char *notice;
static char nickname[11] = "PLAYER";

typedef struct ROOM_IDENTITY
{
    uint32 token;
    char room[37], name[11];
} ROOM_IDENTITY;

    #ifdef __EMSCRIPTEN__
/* keep the browser seat across reloads without sharing it with another tab */
EM_JS(uint32, resume_token, (const char *room), {
    try
    {
        return Number(sessionStorage.getItem("ff.room." + UTF8ToString(room))) >>> 0;
    }
    catch (e)
    {
        return 0;
    }
});

EM_JS(void, save_token, (const char *room, uint32 token), {
    try
    {
        sessionStorage.setItem("ff.room." + UTF8ToString(room), String(token >>> 0));
    }
    catch (e)
    {
    }
});

static void remember_room(const NET_SESSION_VIEW *view)
{
    save_token(view->room.directory.id, view->token);
}
    #else
static HANDLE profile = INVALID_HANDLE_VALUE;

/* keep simultaneous local instances from claiming the same seat */
static void open_profile(void)
{
    static const char *paths[] = {"FF-rejoin1.dat", "FF-rejoin2.dat"};
    for (int i = 0; i < 2; ++i)
    {
        profile = CreateFileA(paths[i], GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (profile != INVALID_HANDLE_VALUE)
            break;
    }
}

static uint32 resume_token(const char *room)
{
    ROOM_IDENTITY saved;
    DWORD size;
    if (profile == INVALID_HANDLE_VALUE || SetFilePointer(profile, 0, NULL, FILE_BEGIN) != 0 || !ReadFile(profile, &saved, sizeof(saved), &size, NULL) || size != sizeof(saved) || memcmp(saved.room, room, sizeof(saved.room)))
        return 0;
    if (!saved.name[10] && saved.name[0] && strspn(saved.name, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ") == strlen(saved.name))
        memcpy(nickname, saved.name, sizeof(nickname));
    return saved.token;
}

static void remember_room(const NET_SESSION_VIEW *view)
{
    ROOM_IDENTITY saved = {0};
    DWORD size;
    saved.token = view->token;
    memcpy(saved.room, view->room.directory.id, sizeof(saved.room));
    memcpy(saved.name, nickname, sizeof(saved.name));
    if (profile != INVALID_HANDLE_VALUE && SetFilePointer(profile, 0, NULL, FILE_BEGIN) == 0 && WriteFile(profile, &saved, sizeof(saved), &size, NULL) && size == sizeof(saved))
        FlushFileBuffers(profile);
}

    #endif

static void wait_peer(void)
{
    #ifdef __EMSCRIPTEN__
    emscripten_sleep(1);
    #else
    Sleep(1);
    #endif
}

static enum
{
    NONE,
    START_MATCH,
    BACK_TO_ROOMS
} pending;

PAD_REPORT netplay_local[PAD_PLAYER_COUNT];

enum
{
    PAIRED,
    ALONE,
    SENDING,
    RESTORING
};

    #define WORLD_LEVEL 0xffffffffu
    #define WORLD_READY 0xfffffffeu
    #define WORLD_RESUME 0xfffffffdu

static struct
{
    uint32 match, epoch, remote, generation, serial;
    int slot, invalid, loaded, mode, started, resumed;
    uint32 stage, fighters;

    COOP_INPUTS inputs;
} sync;

static struct
{
    FIXED_XZ shared, follow, offset, velocity;
    FIXED_VEC3 eye;
    uint32 seed;
    int tracking;
} view_camera;

void netplay_camera_reset(void)
{
    memset(&view_camera, 0, sizeof(view_camera));
}

/* follow the local fighter at the single-player distance */
void netplay_camera_target(uint32 dx, uint32 dz)
{
    if (!playing || actor_health[0].hp <= 0 || actor_health[1].hp <= 0)
        return;
    int player = sync.slot;
    view_camera.shared.x = camera.target.x;
    view_camera.shared.z = camera.target.z;
    view_camera.follow.x.bits = actor_positions[player].x.bits + dx;
    view_camera.follow.z.bits = actor_positions[player].z.bits + dz;
    view_camera.tracking = 1;
}

/* preserve scripted axes and apply the original horizontal damping to the difference */
static void follow_axis(FIXED_COORD *offset, FIXED_COORD *velocity, uint32 target, uint32 shared, uint32 follow)
{
    uint32 delta = view_camera.tracking && target == shared ? follow - shared : 0;
    velocity->bits += (uint32)((sint32)(delta - offset->bits - velocity->bits) >> 1);
    offset->bits += (uint32)(velocity->val >> 2);
}

void netplay_camera_step(void)
{
    if (!playing)
        return;
    follow_axis(&view_camera.offset.x, &view_camera.velocity.x, camera.target.x.bits, view_camera.shared.x.bits, view_camera.follow.x.bits);
    follow_axis(&view_camera.offset.z, &view_camera.velocity.z, camera.target.z.bits, view_camera.shared.z.bits, view_camera.follow.z.bits);
    view_camera.tracking = 0;
    if (trace)
        fprintf(stderr, "VIEW %u %d %d %d\n", sync.serial, sync.slot, (sint32)(camera.pos.x.bits + view_camera.offset.x.bits) >> 16, (sint32)(camera.pos.z.bits + view_camera.offset.z.bits) >> 16);
}

/* only rendering sees the local eye position */
void netplay_view_begin(void)
{
    if (playing)
    {
        view_camera.eye = camera.pos;
        view_camera.seed = random_seed;
        camera.pos.x.bits += view_camera.offset.x.bits;
        camera.pos.z.bits += view_camera.offset.z.bits;
    }
}

void netplay_view_end(void)
{
    if (playing)
    {
        random_seed = view_camera.seed;
        camera.pos.x.bits -= view_camera.offset.x.bits;
        camera.pos.z.bits -= view_camera.offset.z.bits;
    }
}

const FIXED_VEC3 *netplay_shared_eye(void)
{
    return &view_camera.eye;
}

uint32 netplay_start_stage(void)
{
    return net_session_view(session)->room.settings.stage / GAME_DIFFICULTY_COUNT;
}

int netplay_active(void)
{
    return playing;
}

int netplay_skip_intro(void)
{
    return playing || returning;
}

void netplay_close(void)
{
    if (session)
    {
        xport_text_receiver(NULL);
        xport_text_capture(0);
        if (net_session_leave(session) == NET_OK)
            net_session_poll(session);
        for (int i = 0; i < 2; ++i)
        {
            if (routes[i])
                net_session_close(routes[i]);
            routes[i] = NULL;
        }
        session = NULL;
    }
    #ifndef __EMSCRIPTEN__
    if (profile != INVALID_HANDLE_VALUE)
    {
        CloseHandle(profile);
        profile = INVALID_HANDLE_VALUE;
    }
    #endif
    playing = 0;
}

static int end_match(const char *reason)
{
    if (trace)
        fprintf(stderr, "END %s %u\n", reason, sync.serial);
    pending = BACK_TO_ROOMS;
    notice = reason;
    return 0;
}

void netplay_exit_match(void)
{
    end_match("LEFT GAME");
}

int netplay_restart_pending(void)
{
    return pending != NONE;
}

int netplay_local_exit(uint32 player)
{
    return !playing || (sync.mode != RESTORING && (sync.slot == (int)player || sync.mode == ALONE));
}

int netplay_restoring(void)
{
    return playing && sync.mode == RESTORING;
}

static void receive(uint32 token, uint32 tick, uint32 input, uint32 check)
{
    if (token != sync.remote || net_session_connection(session, token) != sync.generation)
        return;
    if (sync.mode == RESTORING && tick == WORLD_LEVEL && !sync.started)
    {
        sync.slot = input & 1;
        sync.stage = input >> 1;
        sync.fighters = check;
        sync.started = 1;
        return;
    }
    if (sync.mode == SENDING && tick == WORLD_READY)
    {
        sync.started = input == game_session.stage && check == sync.generation;
        return;
    }
    if (sync.mode == RESTORING && tick == WORLD_RESUME && input == sync.serial && check == sync.epoch)
    {
        sync.resumed = 1;
        return;
    }
    if (sync.mode == ALONE || (!sync.serial && sync.mode == RESTORING))
        return;
    if (!coop_receive(&sync.inputs, sync.serial, tick, input, check))
        sync.invalid = 1;
}

void netplay_restart(void)
{
    returning = pending == BACK_TO_ROOMS;
    pending = NONE;
    if (returning)
    {
        netplay_close();
        return;
    }
    const NET_SESSION_VIEW *view = net_session_view(session);
    memset(&sync, 0, sizeof(sync));
    coop_reset(&sync.inputs, 0);
    sync.match = view->match;
    sync.epoch = view->room.directory.epoch;
    sync.slot = view->token != view->room.directory.host;
    for (uint32 i = 0; i < view->player_count; ++i)
    {
        if (view->players[i].token == view->token && view->players[i].slot == NET_SESSION_CAPACITY)
            sync.mode = RESTORING;
    }
    sync.remote = view->players[0].token == view->token ? view->players[1].token : view->players[0].token;
    sync.generation = net_session_connection(session, sync.remote);
    net_session_command_receiver(session, receive);
    if (trace)
        fprintf(stderr, "START mode %d slot %d stage %u\n", sync.mode, sync.slot, netplay_start_stage());
    playing = 1;
}

void netplay_menu_enter(void)
{
    if (returning)
    {
        returning = 0;
        netplay_menu_open();
    }
    else if (playing)
    {
        const NET_SESSION_VIEW *view = net_session_view(session);
        game_settings.difficulty_bits = (uint8)(view->room.settings.stage % GAME_DIFFICULTY_COUNT);
        game_session.mode = 1;
        game_session.player_count = character_menu.player_count = 2;
        menu.callback = &menu_callback_character;
        camera_orbit();
        sync.loaded = 1;
        if (net_session_loaded(session, sync.match) != NET_OK)
            end_match("COULD NOT START");
    }
}

static uint32 simulation_check(void)
{
    uint32 hash = game_session.scene_phase * 31 + game_pause_flags;
    hash = hash * 16777619u ^ game_session.stage;
    hash = hash * 16777619u ^ game_session.tick;
    hash = hash * 16777619u ^ game_session.mode;
    hash = hash * 16777619u ^ game_session.player_count;
    hash = hash * 16777619u ^ random_seed;
    hash = hash * 16777619u ^ player_scores[0].val;
    hash = hash * 16777619u ^ player_scores[1].val;
    for (int i = 0; i < ACTOR_COUNT; i++)
    {
        hash = hash * 16777619u ^ (uint32)actor_health[i].hp;
        for (int axis = 0; axis < 3; axis++)
        {
            hash = hash * 16777619u ^ actor_positions[i].bits[axis];
        }
    }
    return hash;
}

static void apply_pad(int player, uint32 input)
{
    PAD_REPORT *pad = &pad_reports[player];
    pad->status = 0;
    pad->buttons = (uint16)input;
    pad->left_x = (uint8)(input >> 16);
    pad->left_y = (uint8)(input >> 24);
    pad->id = (input >> 16) == 0x8080 ? 0x41 : 0x73;
}

static int send_command(uint32 tick, uint32 first, uint32 second)
{
    return net_session_command_send(session, sync.remote, sync.match, tick, first, second) == NET_OK;
}

static void continue_alone(const NET_SESSION_VIEW *view)
{
    sync.mode = ALONE;
    sync.started = 0;
    sync.remote = sync.generation = sync.invalid = 0;
    sync.epoch = view->room.directory.epoch;
    if (trace)
        fprintf(stderr, "OWNER %u slot %d epoch %u\n", sync.serial, sync.slot, sync.epoch);
}

/* load the current stage directly, without running earlier scenes */
void netplay_prepare_world(void)
{
    uint64 until = xport_frame() + 45 * FIELD_RATE;
    const NET_SESSION_VIEW *v = net_session_view(session);
    while (!sync.started && !pending && xport_frame() < until)
    {
        net_session_poll(session);
        if (!v->admitted || v->match != sync.match || v->room.directory.epoch != sync.epoch || net_session_connection(session, sync.remote) != sync.generation || xport_isquit())
            break;
        xport_poll();
        wait_peer();
    }
    uint32 first = sync.fighters & 65535, second = sync.fighters >> 16;
    if (!sync.started || sync.stage >= LEVEL_NAME_END_SEQUENCE || first >= PLAYER_RESOURCE_COUNT || second >= PLAYER_RESOURCE_COUNT)
    {
        end_match("NO ACTIVE LEVEL");
        return;
    }
    game_session.stage = sync.stage;
    game_session.mode = 1;
    game_session.player_count = 2;
    demo.cur_idx = 0xffffffffu;
    actor_types[0] = (sint16)first;
    actor_types[1] = (sint16)second;
}

static void reset_commands(uint32 tick)
{
    sync.serial = tick;
    sync.invalid = 0;
    coop_reset(&sync.inputs, tick);
}

/* stop between simulation frames until the new peer confirms the exact world */
int netplay_world_boundary(void)
{
    if (sync.mode == PAIRED)
        return 1;
    const NET_SESSION_VIEW *v = net_session_view(session);
    const NET_ROOM_INFO *room = &v->room.directory;
    int owner = sync.mode == ALONE;
    if (owner)
    {
        if (!sync.serial || game_pause_flags || v->player_count != 2 || !v->prepared || v->token != room->host)
            return 1;
        const NET_SESSION_PLAYER *peer = &v->players[v->players[0].token == v->token];
        if (!peer->ready || peer->slot != NET_SESSION_CAPACITY || !net_session_player_loaded(session, peer->token))
            return 1;
        sync.remote = peer->token;
        sync.generation = net_session_connection(session, peer->token);
        if (!sync.generation)
            return 1;
        net_session_resume_decision(session, sync.remote, 1);
        sync.mode = SENDING;
        sync.started = 0;
        reset_commands(sync.serial);
    }
    uint32 generation = net_session_connection(session, v->token);
    int sent = 0, assigned = 0, published = 0, applied = 0;
    uint64 until = xport_frame() + (session == routes[1] ? 115 : 45) * FIELD_RATE;
    while (xport_frame() < until)
    {
        net_session_poll(session);
        if (xport_isquit() || !v->admitted || v->match != sync.match || v->finished || net_session_connection(session, v->token) != generation)
            return end_match("ROOM CLOSED");
        if (net_session_connection(session, sync.remote) != sync.generation)
        {
            if (room->host != v->token || (!owner && !applied))
                return end_match("LOST SYNC SOURCE");
            continue_alone(v);
            return 1;
        }
        if (room->epoch != sync.epoch)
        {
            if (!(owner ? published : applied) || room->host != room->founder || room->epoch != sync.epoch + 1)
                return end_match("OWNER SYNC FAILED");
            sync.epoch = room->epoch;
            if (trace)
                fprintf(stderr, "FOUNDER RESTORED %u slot %d epoch %u\n", sync.serial, sync.slot, sync.epoch);
            break;
        }
        if (owner)
        {
            if (!sent)
                sent = send_command(WORLD_LEVEL, game_session.stage * 2 + !sync.slot, (uint16)actor_types[0] | ((uint32)(uint16)actor_types[1] << 16));
            if (sync.started && !assigned)
            {
                uint32 local = v->players[v->players[0].token != v->token].slot;
                assigned = net_session_assign_slot(session, sync.remote, local ^ 1u) == NET_OK;
            }
            if (assigned && v->loaded == 3 && !published)
            {
                sint32 result = netplay_world_send(session, sync.remote, sync.match, sync.epoch, sync.serial, !sync.slot, simulation_check());
                if (trace)
                    fprintf(stderr, "SNAPSHOT %u result %d\n", sync.serial, result);
                if (result != NET_OK)
                    return end_match("SNAPSHOT FAILED");
                published = 1;
            }
            if (published && sync.remote != room->founder && net_session_checkpoint_ack(session, sync.remote, sync.match) == sync.serial && send_command(WORLD_RESUME, sync.serial, sync.epoch))
                break;
        }
        else
        {
            if (!sent)
                sent = send_command(WORLD_READY, game_session.stage, generation);
            NET_SESSION_STATE state;
            if (!applied && v->loaded == 3 && net_session_state_read(session, sync.match, &state) == NET_OK)
            {
                uint32 expected;
                if (!netplay_world_apply(&state, sync.match, sync.epoch, generation, sync.slot, &expected) || expected != simulation_check())
                    return end_match("INVALID SNAPSHOT");
                reset_commands(state.tick);
                netplay_camera_reset();
                hd_history_reset();
                sound_voices_stop_all();
                net_session_state_applied(session, state.tick);
                applied = 1;
                if (trace)
                    fprintf(stderr, "RESTORED %u slot %d\n", state.tick, sync.slot);
            }
            if (applied && sync.resumed)
                break;
        }
        xport_poll();
        wait_peer();
    }
    if (xport_frame() >= until)
    {
        if (owner && room->host == v->token && !published)
        {
            continue_alone(v);
            return 1;
        }
        return end_match("SYNC TIMED OUT");
    }
    sync.mode = PAIRED;
    frame_clock_start();
    return 1;
}

int netplay_exchange(void)
{
    if (!sync.loaded || sync.mode == RESTORING)
        return 1;
    const PAD_REPORT *pad = netplay_local;
    uint32 axes = pad->id == 0x73 ? pad->left_x | (pad->left_y << 8) : 0x8080;
    uint32 input = pad->buttons | (axes << 16);
    uint32 check = simulation_check();
    uint32 tick = ++sync.serial;
    if (tick > COOP_LAST_TICK)
        return end_match("MATCH TOO LONG");
    COOP_INPUTS *p = &sync.inputs;
    uint32 wire = sync.mode == PAIRED ? coop_sample(p, tick, input, check) : 0;
    /* allow the directory to expire a silent member before abandoning the match */
    uint64 deadline = xport_frame() + (session == routes[1] ? 115 : 30) * FIELD_RATE;
    while (xport_frame() < deadline)
    {
        net_session_poll(session);
        const NET_SESSION_VIEW *view = net_session_view(session);
        if (!view->admitted || view->match != sync.match)
            return end_match("ROOM CLOSED");
        if (sync.mode != ALONE && (view->room.directory.epoch != sync.epoch || net_session_connection(session, sync.remote) != sync.generation))
        {
            if (sync.mode == RESTORING || view->token != view->room.directory.host)
                return end_match("LOST SYNC SOURCE");
            continue_alone(view);
        }
        if (sync.invalid)
            return end_match("INVALID INPUT ORDER");
        if (sync.mode == ALONE)
        {
            uint32 other = game_pause_flags & (1u << !sync.slot) ? input : 0x8080ffffu;
            apply_pad(sync.slot, input);
            apply_pad(!sync.slot, other);
            return 1;
        }
        if (wire && view->prepared && send_command(wire, p->frame[tick & 3].local, coop_wire_proof(p, tick, wire)))
        {
            p->sent = tick;
            wire = 0;
        }
        if (!wire && p->received >= tick - 1)
        {
            uint32 previous = p->verified;
            if (!coop_verify(p, tick) || p->verified < tick - 1)
                return end_match("GAME OUT OF SYNC");
            /* checks describe the completed world preceding the input */
            if (p->verified > previous && p->verified > 1 && view->token != view->room.directory.host && sync.remote == view->room.directory.host &&
                net_session_command_confirmed(session, sync.match, p->verified - 1) == NET_OK && trace && !(tick % 60))
                fprintf(stderr, "REPLICA %u epoch %u\n", p->verified - 1, sync.epoch);
            apply_pad(sync.slot, p->frame[(tick - 1) & 3].local);
            apply_pad(!sync.slot, p->frame[(tick - 1) & 3].remote);
            if (trace)
            {
                fprintf(stderr, "FFNET %u %u %u %u %u %u %u %u %08x %04x %04x %d %d %d %d\n", tick, game_session.stage, game_session.tick, game_session.mode, game_session.player_count, menu.sel_row, character_menu.ready_mask, game_pause_flags, check, pad_reports[0].buttons, pad_reports[1].buttons, actor_positions[0].x.bits, actor_positions[0].z.bits, actor_positions[1].x.bits, actor_positions[1].z.bits);
                fflush(stderr);
            }
            return 1;
        }
        xport_poll();
        if (xport_isquit())
            return 0;
        wait_peer();
    }
    return end_match("CONNECTION TIMED OUT");
}

void netplay_status(void)
{
    if (!playing)
        return;
    if (netplay_restoring())
        text_center("SYNCING GAME", 190);
    else if (sync.mode == SENDING)
        text_center("PLAYER RECONNECTING", 204);
    else if (sync.mode == ALONE)
        text_center("WAITING FOR PLAYER", 204);
}

enum
{
    CONFIRM = 0x4000,
    BACK = 0x1000,
    UP = 16,
    DOWN = 64,
    LEFT = 128,
    RIGHT = 32
};

enum
{
    FIND,
    CREATE,
    LOBBY
};

enum
{
    NO_EDIT,
    NAME,
    ROOM,
    PASSWORD,
    UNLOCK,
    CHAT
};

static const char *const difficulty[] = {"EASY", "NORMAL", "HARD"};

static struct
{
    uint32 page, row, stage, level, editing, key, limit, action, scroll;
    uint64 refresh;
    int ready, host;
    char room[13], password[13], edit[21], joining[37];
} ui;

static void page(uint32 screen)
{
    ui.page = screen;
    ui.row = 0;
    notice = NULL;
}

/* the ordering table draws later insertions behind the text */
static void panel(int x, int y, int width, int height, uint32 color, int translucent)
{
    uint32 address = render_buffers.packet_addr;
    POLY_F4 *poly = psx_addr(address, sizeof(*poly));
    render_buffers.packet_addr += sizeof(*poly);
    setPolyF4(poly);
    if (translucent)
        setSemiTrans(poly, 1);
    poly->rgbc.r = (uint8)color;
    poly->rgbc.g = (uint8)(color >> 8);
    poly->rgbc.b = (uint8)(color >> 16);
    HD_UI_VERTEX quad[4];
    for (int i = 0; i < 4; i++)
    {
        int px = x + (i & 1 ? width : 0);
        int py = y + (i & 2 ? height : 0);
        poly->p[i].x = (sint16)px;
        poly->p[i].y = (sint16)py;
        quad[i] = (HD_UI_VERTEX){(float)px, (float)py, 0, 0, color};
    }
    hd_collect_ui(quad, 0, 0, translucent ? HD_TEX_SEMI : 0, 2047, HD_UI_OVERLAY);
    render_ot_insert(render_buffers.ot_addr + 8188, address);
    if (translucent)
        render_insert_tex_page(0, 2047);
}

static void label(const char *text, int y, int selected)
{
    text_draw_gradient(text, 160 - text_width(text) / 2, y, selected ? &text_active_gradient : &text_inactive_gradient);
}

static void move(uint32 edge, uint32 count)
{
    if (ui.row >= count)
        ui.row = 0;
    if (edge & (UP | DOWN))
    {
        ui.row = (ui.row + ((edge & UP) ? count - 1 : 1)) % count;
        notice = NULL;
        menu_play_move_sound();
    }
}

/* keep peer strings within the original glyph table and column width */
static void display(char *out, const char *in, uint32 limit)
{
    uint32 i;
    for (i = 0; i < limit && in[i]; i++)
    {
        char c = in[i];
        if (c >= 'a' && c <= 'z')
            c -= 'a' - 'A';
        out[i] = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ? c : ' ';
    }
    out[i] = 0;
}

static void type_text(const XPORT_TEXT_FRAME *frame)
{
    if (ui.action)
        return;
    uint32 length = (uint32)strlen(ui.edit);
    for (uint32 i = 0; i <= XPORT_TEXT_LIMIT; i++)
    {
        uint32 erase = frame->erase[i];
        length = length > erase ? length - erase : 0;
        char c = frame->text[i];
        if (!c)
            break;
        if (length < ui.limit && (length || c != ' '))
            ui.edit[length++] = c >= 'a' && c <= 'z' ? c - 32 : c;
    }
    ui.edit[length] = 0;
    ui.action = frame->action;
}

static void edit(uint32 field, uint32 limit)
{
    ui.editing = field;
    ui.limit = limit;
    ui.key = 0;
    ui.edit[0] = 0;
    xport_text_capture(1);
    ui.action = 0;
    xport_text_receiver(type_text);
}

static void finish_edit(int accept)
{
    uint32 field = ui.editing;
    ui.editing = NO_EDIT;
    xport_text_receiver(NULL);
    xport_text_capture(0);
    if (!accept)
        return;
    if (!ui.edit[0] && field != PASSWORD)
    {
        notice = "ENTER TEXT FIRST";
        return;
    }
    switch (field)
    {
        case NAME:
            memcpy(nickname, ui.edit, sizeof(nickname));
            break;
        case ROOM:
            memcpy(ui.room, ui.edit, sizeof(ui.room));
            break;
        case PASSWORD:
            memcpy(ui.password, ui.edit, sizeof(ui.password));
            break;
        case UNLOCK:
            if (net_session_join(session, ui.joining, ui.edit, resume_token(ui.joining)) != NET_OK)
                notice = "JOIN FAILED";
            break;
        case CHAT:
            ui.scroll = 0;
            if (net_session_chat(session, ui.edit) != NET_OK)
                notice = "PLEASE TRY AGAIN";
            break;
    }
    memset(ui.edit, 0, sizeof(ui.edit));
}

static void editor(uint32 edge)
{
    static const char keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    static const char *const prompts[] = {"", "YOUR NAME", "ROOM NAME", "SET PASSWORD", "ENTER PASSWORD", "SEND MESSAGE"};
    uint32 length = (uint32)strlen(ui.edit);
    if (ui.action == XPORT_TEXT_ACCEPT)
        edge |= 8;
    if (ui.action == XPORT_TEXT_CANCEL)
        edge |= BACK;
    if (edge & (LEFT | RIGHT | UP | DOWN))
    {
        uint32 delta = edge & LEFT ? 35 : edge & RIGHT ? 1 : edge & UP ? 27 : 9;
        ui.key = (ui.key + delta) % 36;
        menu_play_move_sound();
    }
    if ((edge & 0x8000) && length)
        length--;
    if ((edge & (CONFIRM | 0x2000)) && length < ui.limit && (length || !(edge & 0x2000)))
        ui.edit[length++] = edge & CONFIRM ? keys[ui.key] : ' ';
    ui.edit[length] = 0;
    text_center(prompts[ui.editing], 23);
    char masked[22];
    memset(masked, '#', length);
    masked[length] = 0;
    text_center(ui.editing == PASSWORD || ui.editing == UNLOCK ? masked : ui.edit, 49);
    for (uint32 i = 0; i < 36; i++)
    {
        char key[2] = {keys[i], 0};
        text_draw_gradient(key, 51 + 26 * (i % 9), 78 + 22 * (i / 9), i == ui.key ? &text_active_gradient : &text_inactive_gradient);
    }
    panel(27, 47, 266, 19, 0x39251b, ui.editing == CHAT);
    text_center("SQUARE DEL   CIRCLE SPACE", 177);
    text_center("START OK   TRIANGLE BACK", 202);
    text_center("ENTER OK   ESC BACK", 222);
    if (edge & (8 | BACK))
        finish_edit(!(edge & BACK));
}

static void refresh_rooms(void)
{
    for (int i = 0; i < 2; ++i)
        if (routes[i] && !net_session_view(routes[i])->busy)
            net_session_refresh(routes[i]);
}

static void rooms(const NET_SESSION_VIEW *v, uint32 edge)
{
    char line[64], name[13];
    const NET_SESSION_ROOM *items[2 * NET_SESSION_ROOMS];
    NET_SESSION *sources[2 * NET_SESSION_ROOMS];
    uint32 count = 0;
    for (int r = 0; r < 2; ++r)
    {
        if (!routes[r])
            continue;
        const NET_SESSION_VIEW *list = net_session_view(routes[r]);
        for (uint32 i = 0; i < list->room_count; ++i)
        {
            const NET_SESSION_ROOM *item = &list->rooms[i];
            uint32 j = 0;
            while (j < count && strcmp(items[j]->directory.id, item->directory.id))
                ++j;
            if (j < count && items[j]->compatible)
                continue;
            items[j] = item;
            sources[j] = routes[r];
            if (j == count)
                ++count;
        }
    }
    text_center("MULTIPLAYER", 15);
    /* a LAN refresh clears the discovery list until the next announcement */
    if (edge)
        ui.refresh = xport_frame() + 5 * FIELD_RATE;
    move(edge, count + 3);
    label("CREATE ROOM", 41, ui.row == 0);
    label("REFRESH", 59, ui.row == 1);
    snprintf(line, sizeof(line), "NAME   %s", nickname);
    label(line, 77, ui.row == 2);
    uint32 first = ui.row > 6 ? ui.row - 6 : 0;
    for (uint32 i = first; i < count && i < first + 4; i++)
    {
        const NET_ROOM_INFO *room = &items[i]->directory;
        display(name, room->name, 12);
        const char *state = !items[i]->compatible ? "VERSION" : room->players >= 2 ? "FULL" : room->playing ? "REJOIN" : room->protected_room ? "LOCKED" : "OPEN";
        int y = 104 + 19 * (i - first);
        const TEXT_GRADIENT *color = ui.row == i + 3 ? &text_active_gradient : &text_inactive_gradient;
        text_draw_gradient(name, 19, y, color);
        text_draw_gradient(room->players >= 2 ? "2P" : "1P", 172, y, color);
        text_draw_gradient(state, 211, y, color);
    }
    if (!count)
        text_center("NO ROOMS FOUND", 132);
    if (ui.row >= 3 && !notice && !v->error[0] && items[ui.row - 3]->compatible && items[ui.row - 3]->settings.stage < ROOM_PRESETS)
    {
        uint32 preset = items[ui.row - 3]->settings.stage;
        text_center(level_names[preset / GAME_DIFFICULTY_COUNT], 180);
        text_center(difficulty[preset % GAME_DIFFICULTY_COUNT], 198);
    }
    if ((edge & CONFIRM) && !v->busy)
    {
        notice = NULL;
        if (!ui.row)
        {
            session = routes[0] ? routes[0] : routes[1];
            page(CREATE);
        }
        else if (ui.row == 1)
            refresh_rooms();
        else if (ui.row == 2)
            edit(NAME, 10);
        else
        {
            const NET_SESSION_ROOM *item = items[ui.row - 3];
            session = sources[ui.row - 3];
            const NET_ROOM_INFO *room = &item->directory;
            if (!item->compatible || room->maximum != 2)
                notice = "DIFFERENT VERSION";
            else if (room->players >= 2)
                notice = "ROOM NOT AVAILABLE";
            else if (room->protected_room)
            {
                memcpy(ui.joining, room->id, sizeof(ui.joining));
                edit(UNLOCK, 12);
            }
            else if (net_session_join(session, room->id, "", resume_token(room->id)) != NET_OK)
                notice = "JOIN FAILED";
        }
    }
    else if (!v->busy && ui.row < 3 && !v->error[0] && xport_frame() >= ui.refresh)
    {
        refresh_rooms();
        ui.refresh = xport_frame() + 5 * FIELD_RATE;
    }
}

static void setup(uint32 edge)
{
    char line[48];
    text_center("CREATE ROOM", 25);
    move(edge, 5);
    snprintf(line, sizeof(line), "ROOM   %s", ui.room);
    label(line, 63, ui.row == 0);
    label(ui.password[0] ? "PASSWORD   LOCKED" : "PASSWORD   OPEN", 88, ui.row == 1);
    if (ui.row == 2 && (edge & (LEFT | RIGHT | CONFIRM)))
        ui.level = (ui.level + (edge & LEFT ? 2 : 1)) % 3;
    snprintf(line, sizeof(line), "DIFFICULTY   %s", difficulty[ui.level]);
    label(line, 113, ui.row == 2);
    if (ui.row == 3 && (edge & (LEFT | RIGHT | CONFIRM)))
        ui.stage = (ui.stage + (edge & LEFT ? LEVEL_NAME_END_SEQUENCE - 1 : 1)) % LEVEL_NAME_END_SEQUENCE;
    label(level_names[ui.stage], 138, ui.row == 3);
    label("OPEN LOBBY", 165, ui.row == 4);
    if (edge & CONFIRM)
    {
        if (ui.row == 0)
            edit(ROOM, 12);
        else if (ui.row == 1)
            edit(PASSWORD, 12);
        else if (ui.row == 4)
        {
            NET_SESSION_SETTINGS settings = {.stage = ui.stage * GAME_DIFFICULTY_COUNT + ui.level, .maximum = 2, .join_in_progress = 1};
            /* decide at submission so a directory outage during editing still permits LAN */
            session = routes[0] && !net_session_directory_ready(routes[1]) ? routes[0] : routes[1];
            if (trace)
                fprintf(stderr, "CREATE %s\n", session == routes[0] ? "LAN" : "DIRECTORY");
            if (net_session_create(session, ui.room, ui.password, &settings) != NET_OK)
                notice = "CANNOT CREATE ROOM";
        }
    }
}

static void lobby(const NET_SESSION_VIEW *v, uint32 edge)
{
    char line[64], name[13], message[21];
    int host = v->token == v->room.directory.host;
    if (!v->room.directory.playing && ui.host != host)
    {
        if (net_session_select(session, 0, nickname, host) == NET_OK)
        {
            ui.host = host;
            ui.ready = host;
        }
        edge &= ~CONFIRM;
    }
    int start = host && ui.ready && v->player_count == 2 && net_session_can_start(session);
    display(name, v->room.directory.name, 12);
    text_center(name, 3);
    text_center(level_names[netplay_start_stage()], 20);
    snprintf(line, sizeof(line), "%s   %s", difficulty[v->room.settings.stage % GAME_DIFFICULTY_COUNT], v->room.directory.protected_room ? "LOCKED" : "OPEN");
    text_center(line, 37);
    for (uint32 i = 0; i < v->player_count && i < 2; i++)
    {
        const NET_SESSION_PLAYER *p = &v->players[i];
        display(name, p->name, 10);
        int y = p->token == v->room.directory.host ? 57 : 75;
        text_draw(y == 57 ? "HOST" : "P2", 16, y);
        text_draw(name, 74, y);
        text_draw(p->ready ? "READY" : "WAITING", 218, y);
    }
    if (v->player_count < 2)
        text_center("WAITING FOR PLAYER 2", 75);
    if (edge & LEFT && ui.scroll + 3 < v->chat_count)
        ui.scroll++;
    if (edge & RIGHT && ui.scroll)
        ui.scroll--;
    if (ui.scroll >= v->chat_count)
        ui.scroll = 0;
    for (uint32 i = 0; i + ui.scroll < v->chat_count && i < 3; i++)
    {
        const NET_SESSION_CHAT *chat = &v->chat[v->chat_count - 1 - i - ui.scroll];
        display(message, chat->text, 20);
        snprintf(line, sizeof(line), "%s  %s", chat->author == v->room.directory.host ? "P1" : "P2", message);
        text_draw(line, 24, 132 - i * 17);
    }
    if (!v->chat_count)
        text_center("LOBBY CHAT", 113);
    panel(15, 93, 290, 55, 0x281a11, 1);
    move(edge, 2);
    label(host ? "START GAME" : ui.ready ? "CANCEL READY" : "READY", 158, ui.row == 0);
    label("SEND MESSAGE", 182, ui.row == 1);
    if (edge & CONFIRM)
    {
        if (ui.row == 1)
            edit(CHAT, 20);
        else if (!host)
        {
            if (net_session_select(session, 0, nickname, !ui.ready) == NET_OK)
                ui.ready = !ui.ready;
        }
        else if (start)
            net_session_start(session);
        else
            menu_play_effect(5, 223);
    }
}

static sint32 browser_content(void)
{
    text_gradient_update();
    uint32 edge = pad_menu_poll(0);
    if (!session)
    {
        text_center("NETWORK UNAVAILABLE", 110);
        if (edge & (BACK | CONFIRM))
        {
            netplay_close();
            menu.callback = &menu_callback_main;
        }
        return 0;
    }
    net_session_poll(session);
    const NET_SESSION_VIEW *v = net_session_view(session);
    for (int i = 0; i < 2; ++i)
    {
        if (!routes[i] || routes[i] == session)
            continue;
        if (v->admitted)
        {
            net_session_close(routes[i]);
            routes[i] = NULL;
        }
        else
            net_session_poll(routes[i]);
    }
    if (trace && (edge || !(game_session.tick % 30)))
    {
        fprintf(stderr, "MENU %u %u %x rooms %u players %u ready %d start %d match %u edit %u chat %u %s\n", ui.page, ui.row, edge, v->room_count, v->player_count, ui.ready, net_session_can_start(session), v->match, ui.editing, v->chat_count, v->error);
        fflush(stderr);
    }
    if (v->admitted && (!v->room.compatible || v->room.settings.stage >= ROOM_PRESETS || v->room.directory.maximum != 2))
    {
        netplay_close();
        netplay_menu_open();
        notice = "INCOMPATIBLE ROOM";
        return 0;
    }
    if (v->admitted && ui.page != LOBBY)
    {
        page(LOBBY);
        remember_room(v);
        if (trace)
            fprintf(stderr, "ADMITTED founder %d generation %u epoch %u\n", v->token == v->room.directory.founder, net_session_connection(session, v->token), v->room.directory.epoch);
        ui.host = -1;
        ui.ready = 0;
        if (v->room.directory.playing)
            net_session_select(session, 0, nickname, 1);
        edge = 0;
    }
    if (v->admitted && v->match && v->room.directory.playing && v->player_count == 2)
    {
        if (ui.editing)
            finish_edit(0);
        for (uint32 i = 0; i < v->player_count; ++i)
        {
            if (v->players[i].token == v->token && !v->players[i].ready)
            {
                text_center("RECONNECTING", 105);
                return 0;
            }
        }
        text_center("LOADING FIGHTERS", 105);
        pending = START_MATCH;
        return 0;
    }
    if (v->admitted && v->room.directory.playing && v->room.directory.players < 2)
    {
        netplay_close();
        netplay_menu_open();
        notice = "PLAYER DISCONNECTED";
        return 0;
    }
    if (ui.editing)
    {
        editor(edge);
        return 0;
    }
    if (edge & BACK)
    {
        menu_play_move_sound();
        if (ui.page == CREATE && !v->busy)
            page(FIND);
        else if (ui.page == LOBBY || v->busy)
        {
            netplay_close();
            netplay_menu_open();
        }
        else
        {
            netplay_close();
            menu.callback = &menu_callback_main;
        }
        return 0;
    }
    if (v->busy || v->starting)
    {
        text_center(v->starting ? "STARTING GAME" : "CONNECTING", 105);
        text_center("TRIANGLE CANCEL", 205);
        return 0;
    }
    if (edge & CONFIRM)
    {
        menu_play_confirm_sound();
        notice = NULL;
    }
    if (ui.page == LOBBY && !v->admitted)
    {
        page(FIND);
        notice = "CONNECTION LOST";
    }
    if (ui.page == LOBBY)
        lobby(v, edge);
    else if (ui.page == CREATE)
        setup(edge);
    else
        rooms(v, edge);
    if (notice)
        text_center(notice, ui.page == LOBBY ? 210 : 187);
    else if (v->error[0])
    {
        char error[25];
        display(error, v->error, 24);
        text_center(error, ui.page == LOBBY ? 210 : 187);
    }
    if (ui.page != LOBBY || (!notice && !v->error[0]))
        text_center(localization.hint[TEXT_HINT_CHOOSE_SELECT_BACK], 222);
    return 0;
}

void netplay_menu_open(void)
{
    static const MENU_CALLBACK callback = {browser_content};
    trace = getenv("FF_NET_TRACE") != NULL;
    memset(&ui, 0, sizeof(ui));
    ui.level = GAME_DIFFICULTY_NORMAL;
    ui.refresh = xport_frame() + 5 * FIELD_RATE;
    strcpy(ui.room, "STREET CREW");
    #ifndef __EMSCRIPTEN__
    xport_set_quit_handoff(netplay_close);
    open_profile();
    routes[0] = net_session_open(&config, "lan");
    #endif
    const char *endpoint = "https://xport-net.xproger.workers.dev";
    #if defined(_DEBUG) && !defined(__EMSCRIPTEN__)
    if (getenv("FF_NET_LOCAL_DIRECTORY"))
        endpoint = "http://127.0.0.1:18786";
    #endif
    routes[1] = net_session_open(&config, endpoint);
    session = routes[0] ? routes[0] : routes[1];
    menu.callback = &callback;
}
#endif
