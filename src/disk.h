#ifndef DISK_H
#define DISK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "wd1772.h"

typedef struct DskSector {
    uint8_t c;
    uint8_t h;
    uint8_t r;
    uint8_t n;
    uint8_t st1;
    uint8_t st2;
    uint32_t size;
    uint32_t stored_size;
    uint8_t *data;
    uint8_t *descriptor;
} DskSector;

typedef struct DskTrack {
    uint8_t c;
    uint8_t h;
    uint8_t sector_count;
    DskSector *sectors;
} DskTrack;

typedef enum DskInterface {
    DSK_INTERFACE_PLUS3,
    DSK_INTERFACE_MGT,
    DSK_INTERFACE_BETA,
    DSK_INTERFACE_DIDAKTIK,
    DSK_INTERFACE_OPUS
} DskInterface;

typedef struct DskImage {
    uint8_t *data;
    size_t data_size;
    DskTrack *tracks;
    size_t track_slot_count;
    uint8_t cylinder_count;
    uint8_t side_count;
    DskInterface controller;
    bool extended;
    bool inserted;
    bool dirty;
    bool source_read_only;
    bool raw_side_contiguous;
    uint8_t **owned_sector_data;
    size_t owned_sector_count;
    char path[260];
} DskImage;

void dsk_init(DskImage *image);
void dsk_discard(DskImage *image);

bool dsk_load_data(
    DskImage *image,
    const uint8_t *data,
    size_t data_size,
    char *error_buffer,
    size_t error_buffer_size
);

bool dsk_load_named_data(
    DskImage *image, const uint8_t *data, size_t data_size, const char *name,
    char *error_buffer, size_t error_buffer_size
);

bool dsk_load_file(
    DskImage *image,
    const char *path,
    char *error_buffer,
    size_t error_buffer_size
);

bool dsk_save_file(
    DskImage *image,
    char *error_buffer,
    size_t error_buffer_size
);

bool dsk_create_blank(DskImage *image, char *error_buffer, size_t error_buffer_size);
bool dsk_format_track(DskImage *image, uint8_t cylinder, uint8_t head,
                      const uint8_t *ids, uint8_t count, uint8_t fill);
bool dsk_write_track(DskImage *image, uint8_t cylinder, uint8_t head,
                     const Wd1772TrackSector *sectors, unsigned count);

bool dsk_drive_ready(void *user_data, uint8_t drive);

bool dsk_read_sector(
    void *user_data,
    uint8_t drive,
    uint8_t c,
    uint8_t h,
    uint8_t r,
    uint8_t n,
    uint8_t *buffer,
    uint32_t buffer_size,
    uint32_t *data_size,
    uint8_t *st1,
    uint8_t *st2
);

/*
    c and h select the physical track; r and n select the sector on it.
    OR DSK_WRITE_DELETED into drive to write a deleted data address mark.
    A NULL buffer with data_size 0 only reports whether the drive is
    writable (false when write-protected or not ready).
*/
enum { DSK_WRITE_DELETED = 0x80 };

bool dsk_write_sector(
    void *user_data,
    uint8_t drive,
    uint8_t c,
    uint8_t h,
    uint8_t r,
    uint8_t n,
    const uint8_t *buffer,
    uint32_t data_size
);

bool dsk_get_sector_id(
    void *user_data,
    uint8_t drive,
    uint8_t c,
    uint8_t h,
    uint8_t index,
    uint8_t *out_c,
    uint8_t *out_h,
    uint8_t *out_r,
    uint8_t *out_n,
    uint8_t *st1,
    uint8_t *st2
);

#endif
