/* The SDL file bridge, in C: rwz_SDL_IOFromFile (SDL3) and rwz_SDL_RWFromFile (SDL2) open a file through the rwz
 * wrappers, so an archive file opens the same way as a host file. Compiled as C into the target that uses SDL's file
 * opening. The SDL version is chosen by the headers the target already has. Written against the public SDL3 and SDL2
 * APIs: check it against the SDL version your project builds with.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if __has_include(<SDL3/SDL.h>)
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#include "rwz_sdl_io.h"
#include "rwzfs/rwz_c.h"

struct rwz_file {
    FILE *fp;
    uint64_t size; /* the size at open: SDL_sound uses it for the duration */
};

/* Length by seeking to the end; the position is restored. */
static uint64_t measure(FILE *fp) {
    rwz_stdio_fseeko(fp, 0, SEEK_END);
    const int64_t end = rwz_stdio_ftello(fp);
    rwz_stdio_fseeko(fp, 0, SEEK_SET);
    return end < 0 ? 0 : (uint64_t)end;
}

static FILE *open_file(const char *file, const char *mode, struct rwz_file *out) {
    FILE *fp = rwz_stdio_fopen(file, mode);
    if (fp != NULL) {
        out->fp = fp;
        out->size = measure(fp);
    }
    return fp;
}

#if SDL_MAJOR_VERSION >= 3

static Sint64 sdl3_size(void *userdata) {
    return (Sint64)((struct rwz_file *)userdata)->size;
}

static Sint64 sdl3_seek(void *userdata, Sint64 offset, SDL_IOWhence whence) {
    struct rwz_file *f = userdata;
    const int w = whence == SDL_IO_SEEK_CUR ? SEEK_CUR : whence == SDL_IO_SEEK_END ? SEEK_END : SEEK_SET;
    if (rwz_stdio_fseeko(f->fp, (int64_t)offset, w) != 0) return -1;
    return (Sint64)rwz_stdio_ftello(f->fp);
}

static size_t sdl3_read(void *userdata, void *ptr, size_t size, SDL_IOStatus *status) {
    struct rwz_file *f = userdata;
    const size_t got = rwz_stdio_fread(ptr, 1, size, f->fp);
    if (got < size) {
        const int64_t pos = rwz_stdio_ftello(f->fp);
        *status = (pos >= 0 && (uint64_t)pos >= f->size) ? SDL_IO_STATUS_EOF : SDL_IO_STATUS_ERROR;
    }
    return got;
}

static size_t sdl3_write(void *userdata, const void *ptr, size_t size, SDL_IOStatus *status) {
    struct rwz_file *f = userdata;
    const size_t put = rwz_stdio_fwrite(ptr, 1, size, f->fp);
    if (put < size) *status = SDL_IO_STATUS_ERROR;
    return put;
}

static bool sdl3_flush(void *userdata, SDL_IOStatus *status) {
    (void)status;
    return rwz_stdio_fflush(((struct rwz_file *)userdata)->fp) == 0;
}

static bool sdl3_close(void *userdata) {
    struct rwz_file *f = userdata;
    const bool ok = rwz_stdio_fclose(f->fp) == 0;
    free(f);
    return ok;
}

SDL_IOStream *rwz_SDL_IOFromFile(const char *file, const char *mode) {
    struct rwz_file *f = calloc(1, sizeof *f);
    if (f == NULL) {
        SDL_SetError("rwz: out of memory");
        return NULL;
    }
    if (open_file(file, mode, f) == NULL) {
        free(f);
        SDL_SetError("rwz: cannot open %s", file);
        return NULL;
    }
    SDL_IOStreamInterface iface;
    SDL_INIT_INTERFACE(&iface);
    iface.size = sdl3_size;
    iface.seek = sdl3_seek;
    iface.read = sdl3_read;
    iface.write = sdl3_write;
    iface.flush = sdl3_flush;
    iface.close = sdl3_close;
    SDL_IOStream *io = SDL_OpenIO(&iface, f);
    if (io == NULL) sdl3_close(f); /* SDL_OpenIO failed: release the file */
    return io;
}

#else /* SDL2 */

static Sint64 sdl2_size(SDL_RWops *ops) {
    return (Sint64)((struct rwz_file *)ops->hidden.unknown.data1)->size;
}

static Sint64 sdl2_seek(SDL_RWops *ops, Sint64 offset, int whence) {
    struct rwz_file *f = ops->hidden.unknown.data1;
    const int w = whence == RW_SEEK_CUR ? SEEK_CUR : whence == RW_SEEK_END ? SEEK_END : SEEK_SET;
    if (rwz_stdio_fseeko(f->fp, (int64_t)offset, w) != 0) return -1;
    return (Sint64)rwz_stdio_ftello(f->fp);
}

static size_t sdl2_read(SDL_RWops *ops, void *ptr, size_t size, size_t maxnum) {
    struct rwz_file *f = ops->hidden.unknown.data1;
    return rwz_stdio_fread(ptr, size, maxnum, f->fp);
}

static size_t sdl2_write(SDL_RWops *ops, const void *ptr, size_t size, size_t num) {
    struct rwz_file *f = ops->hidden.unknown.data1;
    return rwz_stdio_fwrite(ptr, size, num, f->fp);
}

static int sdl2_close(SDL_RWops *ops) {
    struct rwz_file *f = ops->hidden.unknown.data1;
    const int rc = rwz_stdio_fclose(f->fp) == 0 ? 0 : -1;
    free(f);
    SDL_FreeRW(ops);
    return rc;
}

SDL_RWops *rwz_SDL_RWFromFile(const char *file, const char *mode) {
    struct rwz_file *f = calloc(1, sizeof *f);
    if (f == NULL) {
        SDL_SetError("rwz: out of memory");
        return NULL;
    }
    if (open_file(file, mode, f) == NULL) {
        free(f);
        SDL_SetError("rwz: cannot open %s", file);
        return NULL;
    }
    SDL_RWops *ops = SDL_AllocRW();
    if (ops == NULL) {
        rwz_stdio_fclose(f->fp);
        free(f);
        return NULL;
    }
    ops->size = sdl2_size;
    ops->seek = sdl2_seek;
    ops->read = sdl2_read;
    ops->write = sdl2_write;
    ops->close = sdl2_close;
    ops->type = SDL_RWOPS_UNKNOWN;
    ops->hidden.unknown.data1 = f;
    return ops;
}

#endif
