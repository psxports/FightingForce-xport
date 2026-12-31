#ifndef FF_NETPLAY_WORLD_H
#define FF_NETPLAY_WORLD_H

#include "net.h"

sint32 netplay_world_send(NET_SESSION *session, uint32 token, uint32 match, uint32 epoch, uint32 tick, uint32 slot, uint32 check);
int netplay_world_apply(const NET_SESSION_STATE *state, uint32 match, uint32 epoch, uint32 generation, uint32 slot, uint32 *check);

#endif
