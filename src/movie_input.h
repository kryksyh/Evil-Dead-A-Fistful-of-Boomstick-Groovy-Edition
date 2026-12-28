#pragma once
#include "input/xinput_xbox.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { movieStart = 1, movieBack = 2, movieAccept = 4 };
static unsigned heldAfterMovie;

static unsigned movie_buttons(const XBOX_INPUT_STATE *state)
{
    return (state->Gamepad.wButtons & XBOX_GAMEPAD_START ? movieStart : 0) |
           (state->Gamepad.bAnalogButtons[XBOX_BUTTON_B] ? movieBack : 0) |
           (state->Gamepad.bAnalogButtons[XBOX_BUTTON_A] ? movieAccept : 0);
}

static unsigned skip_pressed(int frontend)
{
    extern DWORD recomp_player_one_state(XBOX_INPUT_STATE * state);
    XBOX_INPUT_STATE pad;
    if (recomp_player_one_state(&pad)) return 0;
    return movie_buttons(&pad) & (movieStart | movieBack | (frontend ? movieAccept : 0));
}

void recomp_filter_movie_skip(XBOX_INPUT_STATE *state)
{
    heldAfterMovie &= movie_buttons(state);
    if (heldAfterMovie & movieStart) state->Gamepad.wButtons &= ~XBOX_GAMEPAD_START;
    if (heldAfterMovie & movieBack) state->Gamepad.bAnalogButtons[XBOX_BUTTON_B] = 0;
    if (heldAfterMovie & movieAccept) state->Gamepad.bAnalogButtons[XBOX_BUTTON_A] = 0;
}

#ifdef __cplusplus
}
#endif
