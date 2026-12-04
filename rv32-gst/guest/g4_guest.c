#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>

#include "g4_guest_abi.h"

enum { G4_DESCRIPTOR_COUNT = 16 };
enum { G4_FIRST_FILE = 3 };
enum { G4_HEAP_LIMIT = 0x00f00000 };

typedef struct {
    uint32_t position;
    uint32_t size;
    int open;
} WadDescriptor;

static WadDescriptor descriptors[G4_DESCRIPTOR_COUNT];
extern char _end;
static uintptr_t heap_end = (uintptr_t)&_end;

static int is_wad(const char *path)
{
    if (path[0] == '.' && path[1] == '/')
        path += 2;
    return strcasecmp(path, "doom1.wad") == 0;
}

static int error(int code)
{
    errno = code;
    return -1;
}

static WadDescriptor *get_wad(int file)
{
    if (file < G4_FIRST_FILE || file >= G4_DESCRIPTOR_COUNT || !descriptors[file].open) {
        errno = EBADF;
        return NULL;
    }
    return &descriptors[file];
}

int _open(const char *path, int flags, int mode)
{
    (void)mode;
    if (!is_wad(path))
        return error(ENOENT);
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC)))
        return error(EROFS);
    int32_t size = g4_host(G4_WAD_SIZE, 0, 0, 0, 0);
    if (size <= 0)
        return error(ENOENT);
    for (int file = G4_FIRST_FILE; file < G4_DESCRIPTOR_COUNT; ++file) {
        if (!descriptors[file].open) {
            descriptors[file] = (WadDescriptor){0, (uint32_t)size, 1};
            return file;
        }
    }
    return error(EMFILE);
}

ssize_t _read(int file, void *buffer, size_t count)
{
    WadDescriptor *wad = get_wad(file);
    if (!wad)
        return -1;
    if (count > wad->size - wad->position)
        count = wad->size - wad->position;
    if (!count)
        return 0;
    int32_t read = g4_host(G4_WAD_READ, (uintptr_t)buffer, wad->position, count, 0);
    if (read < 0 || (uint32_t)read > count)
        return error(EIO);
    wad->position += read;
    return read;
}

ssize_t _write(int file, const void *buffer, size_t count)
{
    if (file != 1 && file != 2)
        return error(EBADF);
    int32_t written = g4_host(G4_CONSOLE, (uintptr_t)buffer, count, 0, 0);
    if (written < 0 || (uint32_t)written > count)
        return error(EIO);
    return written;
}

off_t _lseek(int file, off_t offset, int whence)
{
    WadDescriptor *wad = get_wad(file);
    if (!wad)
        return -1;
    int64_t base;
    switch (whence) {
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = wad->position; break;
    case SEEK_END: base = wad->size; break;
    default: return error(EINVAL);
    }
    int64_t target = base + offset;
    if (target < 0 || target > wad->size)
        return error(EINVAL);
    wad->position = (uint32_t)target;
    return (off_t)target;
}

int _close(int file)
{
    WadDescriptor *wad = get_wad(file);
    if (!wad)
        return -1;
    wad->open = 0;
    return 0;
}

static int fill_stat(struct stat *info, mode_t mode, uint32_t size)
{
    memset(info, 0, sizeof(*info));
    info->st_mode = mode;
    info->st_size = size;
    return 0;
}

int _fstat(int file, struct stat *info)
{
    if (file >= 0 && file < G4_FIRST_FILE)
        return fill_stat(info, S_IFCHR, 0);
    WadDescriptor *wad = get_wad(file);
    if (!wad)
        return -1;
    return fill_stat(info, S_IFREG | 0444, wad->size);
}

int _stat(const char *path, struct stat *info)
{
    if (!is_wad(path))
        return error(ENOENT);
    int32_t size = g4_host(G4_WAD_SIZE, 0, 0, 0, 0);
    if (size <= 0)
        return error(ENOENT);
    return fill_stat(info, S_IFREG | 0444, (uint32_t)size);
}

int _isatty(int file)
{
    return file >= 0 && file < G4_FIRST_FILE;
}

void *_sbrk(ptrdiff_t increment)
{
    int64_t target = (int64_t)heap_end + increment;
    if (target < (uintptr_t)&_end || target > G4_HEAP_LIMIT) {
        errno = ENOMEM;
        return (void *)-1;
    }
    uintptr_t previous = heap_end;
    heap_end = (uintptr_t)target;
    return (void *)previous;
}

int _gettimeofday(struct timeval *time, void *zone)
{
    (void)zone;
    uint32_t now = g4_milliseconds();
    time->tv_sec = now / 1000;
    time->tv_usec = (now % 1000) * 1000;
    return 0;
}

int _kill(int pid, int signal)
{
    (void)pid;
    (void)signal;
    return error(EINVAL);
}

int _getpid(void)
{
    return 1;
}

_Noreturn void _exit(int status)
{
    g4_host(G4_EXIT, (uint32_t)status, 0, 0, 0);
    __builtin_trap();
}
