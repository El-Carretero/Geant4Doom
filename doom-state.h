// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef G4_DOOM_STATE_H
#define G4_DOOM_STATE_H

#ifdef __cplusplus
extern "C" {
#endif

struct DoomPlayerState {
    int in_level;
    int episode;
    int map;
    double x;
    double y;
    double angle;
    int health;
    int bullets;
    int kills;
};

struct DoomPlayerState doom_player_state(void);
int doom_game_tic(void);
int doom_accepts_mouse_look(void);
int doom_ms_until_next_tic(void);
int doom_begin_replay(int* clock_ms);

typedef void (*DoomReplay)(int tic, signed char*, signed char*, short*, unsigned char*);
void doom_set_replay(DoomReplay replay);

#ifdef __cplusplus
}
#endif

#endif
