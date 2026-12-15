#include "wd1772.h"

#include <string.h>

enum {
    WD1772_STATUS_BUSY = 0x01,
    WD1772_STATUS_DRQ = 0x02,
    WD1772_STATUS_LOST_DATA = 0x04,
    WD1772_STATUS_TRACK_ZERO = 0x04,
    WD1772_STATUS_CRC_ERROR = 0x08,
    WD1772_STATUS_RECORD_NOT_FOUND = 0x10,
    WD1772_STATUS_DELETED_DATA = 0x20,
    WD1772_STATUS_WRITE_PROTECT = 0x40,
    WD1772_STATUS_NOT_READY = 0x80,
    WD1772_COMMAND_RESTORE = 0x00,
    WD1772_COMMAND_SEEK = 0x10,
    WD1772_COMMAND_STEP_IN = 0x40,
    WD1772_COMMAND_STEP_OUT = 0x60,
    WD1772_COMMAND_READ_SECTOR = 0x80,
    WD1772_COMMAND_WRITE_SECTOR = 0xA0,
    WD1772_COMMAND_READ_ADDRESS = 0xC0,
    WD1772_COMMAND_FORCE_INTERRUPT = 0xD0,
    WD1772_COMMAND_READ_TRACK = 0xE0,
    WD1772_COMMAND_WRITE_TRACK = 0xF0,
    WD1772_REGISTER_STATUS_COMMAND = 0,
    WD1772_REGISTER_TRACK = 1,
    WD1772_REGISTER_SECTOR = 2,
    WD1772_REGISTER_DATA = 3
};

static void wd1772_finish(Wd1772 *fdc, uint8_t status) {
    fdc->status = status;
    fdc->transfer_size = 0;
    fdc->transfer_pos = 0;
    fdc->transfer_write = false;
    fdc->transfer_deleted = false;
    fdc->transfer_sector_status = 0;
    fdc->transfer_missing = false;
    fdc->force_index_pending = false;
    fdc->track_crc_bytes = 0;
    fdc->interrupt_request = true;
}

static void wd1772_begin_sector(Wd1772 *fdc, uint32_t start) {
    uint32_t size = 0;
    const uint8_t lost = fdc->status & WD1772_STATUS_LOST_DATA;
    fdc->status = WD1772_STATUS_BUSY | lost;
    fdc->transfer_pos = 0;
    fdc->transfer_sector_status = 0;
    if (fdc->transfer_track != fdc->track ||
        fdc->read_sector == NULL || !fdc->read_sector(
            fdc->user_data, fdc->transfer_drive, fdc->transfer_track, fdc->transfer_side,
            fdc->transfer_sector, fdc->transfer, sizeof(fdc->transfer), &size,
            &fdc->transfer_sector_status) ||
        size == 0 || size > sizeof(fdc->transfer)) {
        if (fdc->revolution_ticks == 0) {
            wd1772_finish(fdc, lost | WD1772_STATUS_RECORD_NOT_FOUND);
            return;
        }
        fdc->transfer_missing = true;
        fdc->deadline = start + 5u * fdc->revolution_ticks;
        return;
    }
    fdc->transfer_size = size;
    fdc->deadline = start + fdc->byte_ticks;
    unsigned index, count;
    if (fdc->revolution_ticks != 0 && fdc->sector_position != NULL &&
        fdc->sector_position(fdc->user_data, fdc->transfer_drive, fdc->transfer_track,
                             fdc->transfer_side, fdc->transfer_sector, &index, &count) &&
        index < count) {
        const uint32_t revolution = fdc->revolution_ticks;
        const uint32_t offset = (fdc->now - start) % revolution;
        const uint32_t phase = (fdc->rotation + revolution - offset) % revolution;
        const uint32_t position = (uint32_t)((uint64_t)index * revolution / count);
        fdc->deadline += (position + revolution - phase) % revolution;
    }
    if (fdc->byte_ticks == 0) fdc->status |= WD1772_STATUS_DRQ;
}

static bool wd1772_write_track_data(Wd1772 *fdc);

static void wd1772_end_sector(Wd1772 *fdc, uint32_t now) {
    const uint8_t lost = fdc->status & WD1772_STATUS_LOST_DATA;
    if ((fdc->command & 0xF0) == WD1772_COMMAND_WRITE_TRACK) {
        wd1772_finish(fdc, wd1772_write_track_data(fdc)
            ? lost : (uint8_t)(lost | WD1772_STATUS_RECORD_NOT_FOUND));
        return;
    }
    if (fdc->transfer_write &&
        (fdc->write_sector == NULL || !fdc->write_sector(
            /* Bit 7 of the drive argument carries the deleted-DAM flag
               (DSK_WRITE_DELETED) to the disk layer. */
            fdc->user_data,
            (uint8_t)(fdc->transfer_drive | (fdc->transfer_deleted ? 0x80u : 0u)),
            fdc->transfer_track, fdc->transfer_side,
            fdc->transfer_sector, fdc->transfer, fdc->transfer_size))) {
        wd1772_finish(fdc, lost | WD1772_STATUS_WRITE_PROTECT);
        return;
    }
    /* A CRC error at the end of a read data field terminates the command
       immediately, even in a multiple-sector transfer (WD1772 Type II). */
    if (!fdc->transfer_write &&
        (fdc->transfer_sector_status & WD1772_SECTOR_CRC_ERROR) != 0) {
        uint8_t status = (uint8_t)(lost | WD1772_STATUS_CRC_ERROR);
        if ((fdc->transfer_sector_status & WD1772_SECTOR_DELETED) != 0)
            status |= WD1772_STATUS_DELETED_DATA;
        wd1772_finish(fdc, status);
        return;
    }
    if ((fdc->command & 0xD0) == 0x90) {
        fdc->sector = ++fdc->transfer_sector;
        wd1772_begin_sector(fdc, now);
        return;
    }
    {
        uint8_t status = lost;
        if (fdc->transfer_write) {
            /* Writes generate a fresh CRC and a DAM chosen by command
               bit 0; the pre-read sector status must not leak through. */
            if (fdc->transfer_deleted)
                status |= WD1772_STATUS_DELETED_DATA;
        } else {
            if ((fdc->transfer_sector_status & WD1772_SECTOR_DELETED) != 0)
                status |= WD1772_STATUS_DELETED_DATA;
        }
        wd1772_finish(fdc, status);
    }
}

static uint16_t wd1772_field_crc(const Wd1772 *fdc, uint8_t mark,
                               const uint8_t *bytes, unsigned size) {
    uint16_t crc = fdc->single_density ? 0xFFFF : 0xCDB4;
    for (unsigned i = 0; i <= size; ++i) {
        crc ^= (uint16_t)((i == 0 ? mark : bytes[i - 1]) << 8);
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

static void wd1772_begin_read(Wd1772 *fdc, unsigned size, uint32_t wait) {
    fdc->transfer_size = size;
    fdc->transfer_pos = 0;
    fdc->deadline = fdc->now + wait + fdc->byte_ticks;
    fdc->status = WD1772_STATUS_BUSY | (fdc->byte_ticks == 0 ? WD1772_STATUS_DRQ : 0);
}

static bool wd1772_begin_address(Wd1772 *fdc) {
    if (fdc->read_id == NULL) return false;
    const uint8_t track = fdc->head_track[fdc->drive];
    uint8_t id[4];
    unsigned count = 0;
    while (count < 256 && fdc->read_id(fdc->user_data, fdc->drive, track,
                                      fdc->side, (uint8_t)count, id, NULL))
        ++count;
    if (count == 0) return false;
    unsigned index = 0;
    uint32_t wait = 0;
    if (fdc->revolution_ticks != 0) {
        const uint32_t revolution = fdc->revolution_ticks;
        index = (unsigned)(((uint64_t)fdc->rotation * count + revolution - 1) /
                           revolution) % count;
        const uint32_t position = (uint32_t)(((uint64_t)index * revolution + count - 1) / count);
        wait = (position + revolution - fdc->rotation) % revolution;
    }
    if (!fdc->read_id(fdc->user_data, fdc->drive, track, fdc->side,
                      (uint8_t)index, fdc->transfer, NULL))
        return false;
    const uint16_t crc = wd1772_field_crc(fdc, 0xFE, fdc->transfer, 4);
    fdc->sector = fdc->transfer[0];
    fdc->transfer[4] = (uint8_t)(crc >> 8);
    fdc->transfer[5] = (uint8_t)crc;
    wd1772_begin_read(fdc, 6, wait);
    return true;
}

static uint8_t *wd1772_track_mark(uint8_t *out, bool fm, uint8_t mark) {
    const unsigned sync_bytes = fm ? 6 : 12;
    memset(out, 0, sync_bytes);
    out += sync_bytes;
    if (!fm) {
        memset(out, 0xA1, 3);
        out += 3;
    }
    *out++ = mark;
    return out;
}

static bool wd1772_begin_track(Wd1772 *fdc) {
    if (fdc->read_id == NULL || fdc->read_sector == NULL) return false;
    const uint8_t track = fdc->head_track[fdc->drive];
    const bool fm = fdc->single_density;
    const unsigned track_size = fm ? 3125 : 6250;
    const uint8_t gap = fm ? 0xFF : 0x4E;
    const unsigned mark_size = fm ? 7 : 16;
    const unsigned id_gap = fm ? 11 : 22;
    const unsigned data_gap = fm ? 12 : 20;
    unsigned offset = fm ? 32 : 60;
    memset(fdc->transfer, gap, track_size);
    for (unsigned index = 0; index < 256; ++index) {
        uint8_t id[4];
        bool deleted;
        if (!fdc->read_id(fdc->user_data, fdc->drive, track, fdc->side,
                          (uint8_t)index, id, &deleted)) {
            if (index == 0) return false;
            break;
        }
        const unsigned overhead = 2 * mark_size + 8 + id_gap + data_gap;
        if (offset + overhead >= track_size) return false;
        uint8_t *out = wd1772_track_mark(fdc->transfer + offset, fm, 0xFE);
        memcpy(out, id, sizeof(id));
        out += sizeof(id);
        const uint16_t id_crc = wd1772_field_crc(fdc, 0xFE, id, sizeof(id));
        *out++ = (uint8_t)(id_crc >> 8);
        *out++ = (uint8_t)id_crc;
        const uint8_t mark = deleted ? 0xF8 : 0xFB;
        out = wd1772_track_mark(out + id_gap, fm, mark);
        uint32_t size;
        if (!fdc->read_sector(fdc->user_data, fdc->drive, track, fdc->side,
                              id[2], out, track_size - offset - overhead, &size, NULL) ||
            size == 0 || size > track_size - offset - overhead)
            return false;
        const uint16_t data_crc = wd1772_field_crc(fdc, mark, out, size);
        out[size] = (uint8_t)(data_crc >> 8);
        out[size + 1] = (uint8_t)data_crc;
        offset += overhead + size;
    }
    const uint32_t wait = fdc->revolution_ticks - fdc->rotation;
    wd1772_begin_read(fdc, track_size, wait);
    return true;
}

static bool wd1772_track_sync(const Wd1772 *fdc, unsigned pos) {
    const uint8_t sync = fdc->single_density ? 0 : 0xF5;
    return pos >= 3 && fdc->transfer[pos - 1] == sync &&
           fdc->transfer[pos - 2] == sync && fdc->transfer[pos - 3] == sync;
}

static bool wd1772_write_track_data(Wd1772 *fdc) {
    Wd1772TrackSector sectors[64];
    unsigned count = 0;
    const uint8_t *stream = fdc->transfer;
    const unsigned end = fdc->transfer_pos;
    for (unsigned pos = 0; pos + 5 < end; ++pos) {
        if (stream[pos] != 0xFE || !wd1772_track_sync(fdc, pos))
            continue;
        if (count == sizeof(sectors) / sizeof(sectors[0]) || stream[pos + 4] > 6)
            return false;
        Wd1772TrackSector *sector = &sectors[count];
        memcpy(sector->id, stream + pos + 1, sizeof(sector->id));
        sector->size = 128u << sector->id[3];
        pos += 5;
        pos += stream[pos] == 0xF7 ? 1 : 2;
        for (; pos < end; ++pos) {
            if (wd1772_track_sync(fdc, pos) &&
                (stream[pos] == 0xFB || stream[pos] == 0xF8 || stream[pos] == 0xFE))
                break;
        }
        if (pos >= end || stream[pos] == 0xFE || sector->size >= end - pos)
            return false;
        sector->deleted = stream[pos] == 0xF8;
        sector->data = stream + pos + 1;
        for (unsigned i = 0; i < sector->size; ++i) {
            uint8_t *byte = fdc->transfer + pos + 1 + i;
            if (*byte == 0xF7) return false;
            if (!fdc->single_density && *byte == 0xF5) *byte = 0xA1;
            else if (!fdc->single_density && *byte == 0xF6) *byte = 0xC2;
        }
        pos += 1 + sector->size;
        if (pos >= end || (stream[pos] != 0xF7 && pos + 1 >= end))
            return false;
        ++count;
    }
    return count != 0 && fdc->write_track != NULL && fdc->write_track(fdc->user_data, fdc->transfer_drive,
        fdc->transfer_track, fdc->transfer_side, sectors, count);
}

void wd1772_sync(Wd1772 *fdc, uint32_t now, uint32_t clock_hz) {
    const uint32_t elapsed = now - fdc->now;
    fdc->now = now;
    /* 250 kbit/s MFM or 125 kbit/s FM, with a 300 RPM drive. */
    const uint32_t bytes_per_second = fdc->single_density ? 15625u : 31250u;
    fdc->byte_ticks = (clock_hz + bytes_per_second / 2) / bytes_per_second;
    fdc->revolution_ticks = clock_hz / 5u;
    if (fdc->revolution_ticks != 0)
    {
        const uint32_t old_rotation = fdc->rotation;
        fdc->rotation = (fdc->rotation + elapsed % fdc->revolution_ticks) % fdc->revolution_ticks;
        /* Force Interrupt I2 fires at the next index pulse (also when
           a whole revolution or more elapsed between syncs). */
        if (fdc->force_index_pending &&
            (elapsed >= fdc->revolution_ticks || fdc->rotation < old_rotation))
        {
            fdc->force_index_pending = false;
            fdc->interrupt_request = true;
        }
        /* Type I status bit 1 is the index pulse: one pulse per
           revolution. DOSes poll it after a Force Interrupt. Only
           drive it while no Type II/III transfer owns the DRQ bit. */
        if ((fdc->status & WD1772_STATUS_BUSY) == 0)
        {
            if (fdc->rotation < fdc->revolution_ticks / 50u)
                fdc->status |= WD1772_STATUS_DRQ;
            else
                fdc->status &= (uint8_t)~WD1772_STATUS_DRQ;
        }
    }
    if (fdc->byte_ticks == 0) return;
    while ((fdc->status & WD1772_STATUS_BUSY) &&
           (int32_t)(now - fdc->deadline) >= 0) {
        if (fdc->transfer_missing) {
            wd1772_finish(fdc, (fdc->status & WD1772_STATUS_LOST_DATA) |
                WD1772_STATUS_RECORD_NOT_FOUND);
            break;
        }
        if (fdc->status & WD1772_STATUS_DRQ) {
            fdc->status |= WD1772_STATUS_LOST_DATA;
            /* If the first write byte is late, the controller never opens
               the write gate. Later missed bytes are written as zeroes. */
            if (fdc->transfer_write && fdc->transfer_pos == 0) {
                wd1772_finish(fdc, WD1772_STATUS_LOST_DATA);
                break;
            }
            if (fdc->transfer_write) fdc->transfer[fdc->transfer_pos] = 0;
            if (++fdc->transfer_pos + fdc->track_crc_bytes >= fdc->transfer_size) {
                wd1772_end_sector(fdc, fdc->deadline);
                continue;
            }
        }
        fdc->status |= WD1772_STATUS_DRQ;
        fdc->deadline += fdc->byte_ticks;
    }
}

void wd1772_init(Wd1772 *fdc, Wd1772ReadSector read_sector,
                 Wd1772WriteSector write_sector, void *user_data) {
    if (fdc == NULL) return;
    memset(fdc, 0, sizeof(*fdc));
    fdc->read_sector = read_sector;
    fdc->write_sector = write_sector;
    fdc->user_data = user_data;
    wd1772_reset(fdc);
}

void wd1772_reset(Wd1772 *fdc) {
    if (fdc == NULL) return;
    wd1772_finish(fdc, WD1772_STATUS_NOT_READY);
    fdc->track = 0;
    memset(fdc->head_track, 0, sizeof(fdc->head_track));
    fdc->sector = 1;
    fdc->data = 0;
    fdc->step_direction_in = false;
    fdc->command = 0;
    fdc->interrupt_request = false;
    fdc->rotation = 0;
    fdc->now = 0;
}

uint8_t wd1772_request_lines(const Wd1772 *fdc) {
    /* The DRQ pin is asserted only while a Type II/III transfer is
       running. The idle index pulse sets the same status bit (Type I
       bit 1) but must not leak onto the pin: Beta software polling
       port FF bit 6 would see spurious data-ready at idle. */
    const bool drq_pin = (fdc->status & WD1772_STATUS_DRQ) != 0 &&
                         (fdc->status & WD1772_STATUS_BUSY) != 0;
    return (uint8_t)((fdc->interrupt_request ? 0x80 : 0) |
                     (drq_pin ? 0x40 : 0));
}

void wd1772_set_drive(Wd1772 *fdc, uint8_t drive, uint8_t side) {
    if (fdc != NULL) {
        fdc->drive = drive & 1;
        fdc->side = side & 1;
    }
}

static void wd1772_command(Wd1772 *fdc, uint8_t command) {
    const uint8_t operation = command & 0xF0;
    if ((fdc->status & WD1772_STATUS_BUSY) && operation != WD1772_COMMAND_FORCE_INTERRUPT)
        return;
    fdc->command = command;
    fdc->interrupt_request = false;
    if (operation == WD1772_COMMAND_FORCE_INTERRUPT) {
        /* Abort any running command: Busy clears, every other status
           bit is preserved. I3 interrupts now, I2 at the next index
           pulse, neither leaves the interrupt line clear. */
        const uint8_t preserved = (uint8_t)(fdc->status &
            (uint8_t)~(WD1772_STATUS_BUSY | WD1772_STATUS_DRQ));
        fdc->status = preserved;
        fdc->transfer_size = 0;
        fdc->transfer_pos = 0;
        fdc->transfer_write = false;
        fdc->transfer_deleted = false;
        fdc->transfer_sector_status = 0;
        fdc->transfer_missing = false;
        fdc->track_crc_bytes = 0;
        fdc->interrupt_request = (command & 8) != 0;
        fdc->force_index_pending = (command & 8) == 0 && (command & 4) != 0;
        return;
    }
    if ((command & 0x80) == 0) {
        uint8_t *head = &fdc->head_track[fdc->drive];
        const uint8_t step = command & 0x60;
        if (operation == WD1772_COMMAND_RESTORE) {
            *head = 0;
            fdc->track = 0;
            fdc->step_direction_in = false;
        }
        else if (operation == WD1772_COMMAND_SEEK) {
            const int distance = (int)fdc->data - fdc->track;
            const int target = (int)*head + distance;
            *head = (uint8_t)(target < 0 ? 0 : target > 255 ? 255 : target);
            fdc->track = target < 0 ? 0 : fdc->data;
            if (distance != 0) fdc->step_direction_in = distance > 0;
        }
        else {
            if (step == WD1772_COMMAND_STEP_IN) fdc->step_direction_in = true;
            if (step == WD1772_COMMAND_STEP_OUT) fdc->step_direction_in = false;
            const bool at_track_zero = *head == 0;
            if (fdc->step_direction_in && *head < 255) ++*head;
            if (!fdc->step_direction_in && *head > 0) --*head;
            if (command & 0x10) {
                if (!fdc->step_direction_in && at_track_zero) fdc->track = 0;
                else fdc->track = (uint8_t)(fdc->track + (fdc->step_direction_in ? 1 : -1));
            }
        }
        {
            uint8_t status = *head == 0 ? WD1772_STATUS_TRACK_ZERO : 0;
            /* Verify bit (Type I): after positioning, the controller reads
               ID fields until one matches the Track Register (within five
               revolutions); failure sets Seek Error. */
            if ((command & 0x04) != 0 && fdc->read_id != NULL)
            {
                bool verified = false;
                for (unsigned index = 0; index < 256; ++index)
                {
                    uint8_t id[4];
                    if (!fdc->read_id(fdc->user_data, fdc->drive, *head,
                                      fdc->side, (uint8_t)index, id, NULL))
                        break;
                    if (id[0] == fdc->track)
                    {
                        verified = true;
                        break;
                    }
                }
                if (!verified)
                    status |= WD1772_STATUS_RECORD_NOT_FOUND;
            }
            wd1772_finish(fdc, status);
        }
        return;
    }
    if (operation == WD1772_COMMAND_READ_ADDRESS && wd1772_begin_address(fdc))
        return;
    if (operation == WD1772_COMMAND_READ_TRACK && wd1772_begin_track(fdc))
        return;
    if (operation == WD1772_COMMAND_WRITE_TRACK && fdc->write_track != NULL) {
        if (fdc->write_sector == NULL || !fdc->write_sector(
                fdc->user_data, fdc->drive, fdc->head_track[fdc->drive],
                fdc->side, fdc->sector, NULL, 0)) {
            wd1772_finish(fdc, WD1772_STATUS_WRITE_PROTECT);
            return;
        }
        fdc->transfer_write = true;
        fdc->transfer_drive = fdc->drive;
        fdc->transfer_track = fdc->head_track[fdc->drive];
        fdc->transfer_side = fdc->side;
        wd1772_begin_read(fdc, fdc->single_density ? 3125 : 6250,
                          fdc->revolution_ticks - fdc->rotation);
        return;
    }
    const uint8_t sector_operation = command & 0xE0;
    if (sector_operation == WD1772_COMMAND_READ_SECTOR ||
        sector_operation == WD1772_COMMAND_WRITE_SECTOR) {
        fdc->transfer_write = sector_operation == WD1772_COMMAND_WRITE_SECTOR;
        /* Write Sector bit 0 selects the deleted data address mark. */
        fdc->transfer_deleted = fdc->transfer_write && (command & 0x01) != 0;
        fdc->transfer_drive = fdc->drive;
        fdc->transfer_side = fdc->side;
        fdc->transfer_track = fdc->head_track[fdc->drive];
        fdc->transfer_sector = fdc->sector;
        fdc->status = 0;
        wd1772_begin_sector(fdc, fdc->now);
        return;
    }
    wd1772_finish(fdc, WD1772_STATUS_RECORD_NOT_FOUND);
}

uint8_t wd1772_read_register(Wd1772 *fdc, uint8_t register_index) {
    if (fdc == NULL) return 0xFF;
    switch (register_index & 3) {
        case WD1772_REGISTER_STATUS_COMMAND:
            fdc->interrupt_request = false;
            return fdc->status;
        case WD1772_REGISTER_TRACK: return fdc->track;
        case WD1772_REGISTER_SECTOR: return fdc->sector;
        default:
            if (!fdc->transfer_write && (fdc->status & WD1772_STATUS_DRQ)) {
                fdc->data = fdc->transfer[fdc->transfer_pos++];
                if (fdc->byte_ticks != 0) fdc->status &= (uint8_t)~WD1772_STATUS_DRQ;
                if (fdc->transfer_pos == fdc->transfer_size)
                    wd1772_end_sector(fdc, fdc->now);
            }
            return fdc->data;
    }
}

void wd1772_write_register(Wd1772 *fdc, uint8_t register_index, uint8_t value) {
    if (fdc == NULL) return;
    switch (register_index & 3) {
        case WD1772_REGISTER_STATUS_COMMAND:
            wd1772_command(fdc, value);
            break;
        case WD1772_REGISTER_TRACK:
            /* Track/Sector writes are ignored while the controller is busy. */
            if ((fdc->status & WD1772_STATUS_BUSY) == 0)
                fdc->track = value;
            break;
        case WD1772_REGISTER_SECTOR:
            if ((fdc->status & WD1772_STATUS_BUSY) == 0)
                fdc->sector = value;
            break;
        default:
            fdc->data = value;
            if (fdc->transfer_write && (fdc->status & WD1772_STATUS_DRQ)) {
                fdc->transfer[fdc->transfer_pos++] = value;
                if ((fdc->command & 0xF0) == WD1772_COMMAND_WRITE_TRACK && value == 0xF7) {
                    ++fdc->track_crc_bytes;
                    fdc->deadline += fdc->byte_ticks;
                }
                if (fdc->byte_ticks != 0) fdc->status &= (uint8_t)~WD1772_STATUS_DRQ;
                if (fdc->transfer_pos + fdc->track_crc_bytes >= fdc->transfer_size) {
                    wd1772_end_sector(fdc, fdc->now);
                }
            }
            break;
    }
}
