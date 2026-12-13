#ifndef WD1772_H
#define WD1772_H

#include <stdbool.h>
#include <stdint.h>

/* Sector status flags reported through Wd1772ReadSector's out parameter. */
enum {
    WD1772_SECTOR_DELETED = 0x01, /* deleted data address mark (F8) */
    WD1772_SECTOR_CRC_ERROR = 0x02
};

typedef bool (*Wd1772ReadSector)(
    void *user_data,
    uint8_t drive,
    uint8_t track,
    uint8_t side,
    uint8_t sector,
    uint8_t *buffer,
    uint32_t buffer_size,
    uint32_t *data_size,
    uint8_t *sector_status);
typedef bool (*Wd1772WriteSector)(
    void *user_data,
    uint8_t drive,
    uint8_t track,
    uint8_t side,
    uint8_t sector,
    const uint8_t *buffer,
    uint32_t data_size);
typedef bool (*Wd1772SectorPosition)(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t sector, unsigned *index, unsigned *count);
typedef bool (*Wd1772ReadId)(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t index, uint8_t id[4], bool *deleted);
typedef struct Wd1772TrackSector {
    uint8_t id[4];
    bool deleted;
    const uint8_t *data;
    uint32_t size;
} Wd1772TrackSector;
typedef bool (*Wd1772WriteTrack)(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    const Wd1772TrackSector *sectors, unsigned count);

typedef struct Wd1772 {
    uint8_t status;
    uint8_t track;
    uint8_t sector;
    uint8_t data;
    uint8_t command;
    uint8_t drive;
    uint8_t side;
    uint8_t head_track[2];
    bool step_direction_in;
    uint8_t transfer[8192];
    uint32_t transfer_size;
    uint32_t transfer_pos;
    bool transfer_write;
    bool transfer_deleted;
    bool force_index_pending;
    uint8_t transfer_sector_status;
    bool transfer_missing;
    bool interrupt_request;
    bool single_density;
    uint8_t transfer_drive;
    uint8_t transfer_side;
    uint8_t transfer_track;
    uint8_t transfer_sector;
    uint32_t byte_ticks;
    uint32_t revolution_ticks;
    uint32_t now;
    uint32_t deadline;
    uint32_t rotation;
    unsigned track_crc_bytes;
    Wd1772ReadSector read_sector;
    Wd1772WriteSector write_sector;
    Wd1772SectorPosition sector_position;
    Wd1772ReadId read_id;
    Wd1772WriteTrack write_track;
    void *user_data;
} Wd1772;

void wd1772_init(
    Wd1772 *fdc,
    Wd1772ReadSector read_sector,
    Wd1772WriteSector write_sector,
    void *user_data);
void wd1772_reset(Wd1772 *fdc);
void wd1772_sync(Wd1772 *fdc, uint32_t now, uint32_t clock_hz);
uint8_t wd1772_request_lines(const Wd1772 *fdc);
void wd1772_set_drive(Wd1772 *fdc, uint8_t drive, uint8_t side);
uint8_t wd1772_read_register(Wd1772 *fdc, uint8_t register_index);
void wd1772_write_register(Wd1772 *fdc, uint8_t register_index, uint8_t value);

#endif
