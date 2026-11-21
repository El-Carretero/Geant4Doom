// SPDX-License-Identifier: GPL-2.0-or-later
#include "doom-state.h"
#include "d_event.h"
#include "d_loop.h"
#include "i_timer.h"
#include "doomstat.h"

void __real_I_GetEvent(void);
int doom_key_poll_open(void);
int doom_take_mouse_x(void);

void __wrap_I_GetEvent(void)
{
    // The upstream reader returns early on a key release. Continue the
    // same input poll until the platform callback closes it.
    do {
        __real_I_GetEvent();
    } while (doom_key_poll_open());

    const int dx = doom_take_mouse_x();
    if (dx != 0) {
        event_t motion = { .type = ev_mouse, .data2 = dx };
        D_PostEvent(&motion);
    }
}

int doom_accepts_mouse_look(void)
{
    return gamestate == GS_LEVEL && !menuactive && !paused && !demoplayback;
}

static DoomReplay replay;
static int last_command = -1;
static loop_interface_t replay_callbacks;
static void (*build_tic_command)(ticcmd_t*, int);

static void build_replay_command(ticcmd_t* command, int tic)
{
    last_command = tic;
    build_tic_command(command, tic);
    replay(tic, &command->forwardmove, &command->sidemove, &command->angleturn, &command->buttons);
}

void __real_D_RegisterLoopCallbacks(loop_interface_t*);

void __wrap_D_RegisterLoopCallbacks(loop_interface_t* callbacks)
{
    if (!replay) {
        __real_D_RegisterLoopCallbacks(callbacks);
        return;
    }
    replay_callbacks = *callbacks;
    build_tic_command = callbacks->BuildTiccmd;
    replay_callbacks.BuildTiccmd = build_replay_command;
    __real_D_RegisterLoopCallbacks(&replay_callbacks);
}

void doom_set_replay(DoomReplay callback)
{
    replay = callback;
}

int doom_game_tic(void)
{
    return gametic;
}

int doom_ms_until_next_tic(void)
{
    const int32_t now_ms = I_GetTimeMS();
    const int64_t next_tic = (int64_t)now_ms * TICRATE / 1000 + 1;
    return (int)((next_tic * 1000 + TICRATE - 1) / TICRATE - now_ms);
}

int doom_begin_replay(int* clock_ms)
{
    // Re-anchor the Doom scheduler after startup and retain any already queued commands.
    *clock_ms = I_GetTimeMS();
    D_StartGameLoop();
    return gametic > last_command ? gametic : last_command + 1;
}

struct DoomPlayerState doom_player_state(void)
{
    const player_t *player = &players[consoleplayer];
    struct DoomPlayerState state = {0};
    if (gamestate == GS_LEVEL && player->mo != NULL) {
        state.in_level = 1;
        state.episode = gameepisode;
        state.map = gamemap;
        state.x = (double)player->mo->x / FRACUNIT;
        state.y = (double)player->mo->y / FRACUNIT;
        state.angle = (double)player->mo->angle * (360.0 / 4294967296.0);
        state.health = player->health;
        state.bullets = player->ammo[am_clip];
        state.kills = player->killcount;
    }
    return state;
}
