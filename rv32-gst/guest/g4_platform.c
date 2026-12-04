#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "doomdef.h"
#include "doomstat.h"
#include "d_main.h"
#include "d_net.h"
#include "g_game.h"
#include "i_sound.h"
#include "i_system.h"
#include "i_video.h"
#include "m_argv.h"
#include "m_misc.h"
#include "g4_guest_abi.h"

static char program_name[] = "doom";
static char option_bytes[1024];
static char *arguments[34];

int main(void)
{
    arguments[0] = program_name;
    int32_t count = g4_host(G4_OPTIONS, (uintptr_t)option_bytes, sizeof(option_bytes), 0, 0);
    if (count < 0 || count > 32)
        I_Error("Invalid host option count: %ld", (long)count);

    size_t offset = 0;
    for (int32_t index = 0; index < count; ++index) {
        if (offset == sizeof(option_bytes))
            I_Error("Host options exceed the guest buffer");
        char *start = &option_bytes[offset];
        char *end = memchr(start, '\0', sizeof(option_bytes) - offset);
        if (!end || start == end)
            I_Error("Invalid host option encoding");
        arguments[index + 1] = start;
        offset = (size_t)(end - option_bytes) + 1;
    }
    myargc = count + 1;
    myargv = arguments;
    D_DoomMain();
    return 0;
}

void I_Init(void)
{
}

void I_SetRelativeMode(boolean enabled)
{
    (void)enabled;
}

byte *I_ZoneBase(int *size)
{
    *size = G4_DOOM_ZONE_MIB * 1024 * 1024;
    byte *base = malloc((size_t)*size);
    if (!base)
        I_Error("Failed to allocate Doom zone (%d bytes)", *size);
    return base;
}

int I_GetTime(void)
{
    return (int)((uint64_t)g4_milliseconds() * 35u / 1000u);
}

void I_StartFrame(void)
{
}

void I_StartTic(void)
{
    for (int index = 0; index < MAXEVENTS - 1; ++index) {
        uint32_t value = (uint32_t)g4_host(G4_NEXT_KEY, 0, 0, 0, 0);
        if (value == 0)
            break;
        uint32_t kind = value & ~0xffu;
        if (kind != 0x100 && kind != 0x200)
            continue;
        event_t event = {kind == 0x100 ? ev_keydown : ev_keyup, (int)(value & 0xffu), 0, 0};
        D_PostEvent(&event);
    }
}

ticcmd_t *I_BaseTiccmd(void)
{
    static ticcmd_t empty;
    return &empty;
}

void I_Quit(void)
{
    I_ShutdownSound();
    D_QuitNetGame();
    M_SaveDefaults();
    I_ShutdownGraphics();
    exit(0);
}

byte *I_AllocLow(int length)
{
    byte *memory = calloc(1, (size_t)length);
    if (!memory)
        I_Error("Failed to allocate %d bytes", length);
    return memory;
}

void I_Tactile(int on, int off, int total)
{
    (void)on;
    (void)off;
    (void)total;
}

void I_Error(char *message, ...)
{
    va_list args;
    va_start(args, message);
    fprintf(stderr, "Error: ");
    vfprintf(stderr, message, args);
    fputc('\n', stderr);
    va_end(args);
    fflush(stderr);
    exit(1);
}
