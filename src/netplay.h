#ifndef FF_NETPLAY_H
#define FF_NETPLAY_H

#if USE_NET
extern PAD_REPORT netplay_local[PAD_PLAYER_COUNT];
int netplay_active(void);
uint32 netplay_start_stage(void);
const FIXED_VEC3 *netplay_shared_eye(void);
int netplay_restoring(void);
void netplay_prepare_world(void);
int netplay_world_boundary(void);
int netplay_local_exit(uint32 player);
void netplay_status(void);
void netplay_menu_open(void);
void netplay_menu_enter(void);
void netplay_exit_match(void);
int netplay_restart_pending(void);
int netplay_skip_intro(void);
void netplay_restart(void);
int netplay_exchange(void);
void netplay_close(void);
void netplay_camera_reset(void);
void netplay_camera_target(uint32 dx, uint32 dz);
void netplay_camera_step(void);
void netplay_view_begin(void);
void netplay_view_end(void);
#else
    #define netplay_camera_reset() ((void)0)
    #define netplay_camera_target(s, c) ((void)0)
    #define netplay_camera_step() ((void)0)
    #define netplay_view_begin() ((void)0)
    #define netplay_view_end() ((void)0)
    #define netplay_active() 0
    #define netplay_restoring() 0
    #define netplay_local_exit(player) 1
    #define netplay_status() ((void)0)
    #define netplay_skip_intro() 0
#endif

#endif
