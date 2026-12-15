#include "disk.h"
#include "microdrive.h"
#include "szx_inflate.h"
#include "tape.h"
#include "wd1772.h"
#include "zip.h"

#define CHIPS_IMPL
#include "chips/z80.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static uint32_t test_crc32(const uint8_t *data, size_t size);
static uint32_t test_adler32(const uint8_t *data, size_t size);

static void make_tap(uint8_t *tap, size_t *tap_size)
{
    static const char name[10] = {'T','E','S','T',' ',' ',' ',' ',' ',' '};
    uint8_t header[19];
    uint8_t body[4];
    uint8_t header_checksum = 0;
    uint8_t body_checksum = 0;

    memset(header, 0, sizeof(header));
    header[0] = 0;
    header[1] = 0;
    memcpy(header + 2, name, sizeof(name));
    header[12] = 0;
    header[13] = 0x80;
    header[14] = 2;
    header[15] = 0;
    header[16] = 0;
    header[17] = 2;
    for (size_t i = 0; i < sizeof(header) - 1; ++i)
        header_checksum ^= header[i];
    header[18] = header_checksum;

    body[0] = 0xFF;
    body[1] = 0x42;
    body[2] = 0x43;
    body_checksum = body[0] ^ body[1] ^ body[2];
    body[3] = body_checksum;

    tap[0] = (uint8_t)sizeof(header);
    tap[1] = 0;
    memcpy(tap + 2, header, sizeof(header));
    tap[21] = (uint8_t)sizeof(body);
    tap[22] = 0;
    memcpy(tap + 23, body, sizeof(body));
    *tap_size = 27;
}

typedef struct FakeFdc {
    uint8_t bytes[4];
    uint32_t writes;
    uint8_t read_status;
    uint8_t last_write_drive;
} FakeFdc;

static bool fake_read(void *user_data, uint8_t drive, uint8_t track,
    uint8_t side, uint8_t sector, uint8_t *buffer, uint32_t buffer_size,
    uint32_t *data_size, uint8_t *sector_status)
{
    FakeFdc *fake = (FakeFdc *)user_data;
    (void)drive; (void)track; (void)side; (void)sector;
    if (buffer_size < sizeof(fake->bytes)) return false;
    memcpy(buffer, fake->bytes, sizeof(fake->bytes));
    *data_size = sizeof(fake->bytes);
    if (sector_status != NULL) *sector_status = fake->read_status;
    return true;
}

static bool fake_write(void *user_data, uint8_t drive, uint8_t track,
    uint8_t side, uint8_t sector, const uint8_t *buffer, uint32_t data_size)
{
    FakeFdc *fake = (FakeFdc *)user_data;
    (void)track; (void)side; (void)sector;
    fake->last_write_drive = drive;
    if (buffer == NULL && data_size == 0) return true;
    if (data_size != sizeof(fake->bytes)) return false;
    memcpy(fake->bytes, buffer, sizeof(fake->bytes));
    fake->writes++;
    return true;
}

static bool fake_sector_position(void *user_data, uint8_t drive, uint8_t track,
    uint8_t side, uint8_t sector, unsigned *index, unsigned *count)
{
    (void)user_data; (void)drive; (void)track; (void)side; (void)sector;
    *index = 1;
    *count = 2;
    return true;
}

static bool fake_two_sector_read(void *user_data, uint8_t drive, uint8_t track,
    uint8_t side, uint8_t sector, uint8_t *buffer, uint32_t buffer_size,
    uint32_t *data_size, uint8_t *sector_status)
{
    return sector >= 1 && sector <= 2 &&
        fake_read(user_data, drive, track, side, sector, buffer, buffer_size, data_size, sector_status);
}

static bool fake_read_id(void *user_data, uint8_t drive, uint8_t track,
    uint8_t side, uint8_t index, uint8_t id[4], bool *deleted)
{
    (void)user_data;
    if (drive != 0 || index >= 2) return false;
    id[0] = track;
    id[1] = side;
    id[2] = index + 1;
    id[3] = 2;
    if (deleted != NULL) *deleted = index == 1;
    return true;
}

/* IDs whose C byte never matches the head position (verify failure). */
static bool fake_mismatch_read_id(void *user_data, uint8_t drive, uint8_t track,
    uint8_t side, uint8_t index, uint8_t id[4], bool *deleted)
{
    (void)user_data;
    if (drive != 0 || index >= 2) return false;
    id[0] = (uint8_t)(track + 1);
    id[1] = side;
    id[2] = (uint8_t)(index + 1);
    id[3] = 2;
    if (deleted != NULL) *deleted = false;
    return true;
}

static bool fake_track_read(void *user_data, uint8_t drive, uint8_t track,
    uint8_t side, uint8_t sector, uint8_t *buffer, uint32_t buffer_size,
    uint32_t *data_size, uint8_t *sector_status)
{
    (void)user_data; (void)track; (void)side; (void)sector_status;
    if (drive != 0 || sector < 1 || sector > 2 || buffer_size < 512) return false;
    memset(buffer, sector, 512);
    *data_size = 512;
    return true;
}

static bool fake_write_track(void *user_data, uint8_t drive, uint8_t track,
    uint8_t side, const Wd1772TrackSector *sectors, unsigned count)
{
    FakeFdc *fake = user_data;
    if (drive != 0 || track != 0 || side != 0 || count != 1 ||
        sectors[0].id[2] != 1 || sectors[0].size != 128 || sectors[0].deleted)
        return false;
    memcpy(fake->bytes, sectors[0].data, sizeof(fake->bytes));
    ++fake->writes;
    return true;
}

static void test_wd1772_extended_commands(void)
{
    FakeFdc fake = {{1, 2, 3, 4}, 0};
    Wd1772 fdc;
    wd1772_init(&fdc, fake_two_sector_read, fake_write, &fake);
    fdc.read_id = fake_read_id;
    wd1772_write_register(&fdc, 0, 0x90);
    for (uint8_t sector = 1; sector <= 2; ++sector) {
        CHECK(wd1772_read_register(&fdc, 2) == sector);
        for (unsigned i = 0; i < sizeof(fake.bytes); ++i)
            CHECK(wd1772_read_register(&fdc, 3) == fake.bytes[i]);
    }
    CHECK(wd1772_read_register(&fdc, 2) == 3);
    CHECK(wd1772_read_register(&fdc, 0) == 0x10);

    wd1772_write_register(&fdc, 2, 1);
    wd1772_write_register(&fdc, 0, 0xB0);
    for (unsigned i = 0; i < 8; ++i) wd1772_write_register(&fdc, 3, (uint8_t)i);
    CHECK(fake.writes == 2 && fake.bytes[0] == 4 && fake.bytes[3] == 7);
    CHECK(wd1772_read_register(&fdc, 0) == 0x10);

    wd1772_write_register(&fdc, 0, 0xC0);
    const uint8_t address[] = {0, 0, 1, 2, 0xCA, 0x6F};
    for (unsigned i = 0; i < sizeof(address); ++i)
        CHECK(wd1772_read_register(&fdc, 3) == address[i]);
    CHECK(wd1772_read_register(&fdc, 0) == 0);

    fdc.read_sector = fake_track_read;
    wd1772_write_register(&fdc, 0, 0xE0);
    for (unsigned i = 0; i < 6250; ++i) {
        const uint8_t value = wd1772_read_register(&fdc, 3);
        switch (i) {
            case 0: case 6249: CHECK(value == 0x4E); break;
            case 75: CHECK(value == 0xFE); break;
            case 78: CHECK(value == 1); break;
            case 119: CHECK(value == 0xFB); break;
            case 120: CHECK(value == 1); break;
            case 713: CHECK(value == 0xF8); break;
            default: break;
        }
    }
    CHECK(wd1772_read_register(&fdc, 0) == 0);

    fdc.write_track = fake_write_track;
    wd1772_write_register(&fdc, 0, 0xF0);
    const uint8_t format[] = {0xF5, 0xF5, 0xF5, 0xFE, 0, 0, 1, 0, 0xF7,
                              0x4E, 0xF5, 0xF5, 0xF5, 0xFB};
    for (unsigned i = 0; i < sizeof(format); ++i) wd1772_write_register(&fdc, 3, format[i]);
    for (unsigned i = 0; i < 128; ++i) wd1772_write_register(&fdc, 3, 0xE5);
    wd1772_write_register(&fdc, 3, 0xF7);
    for (unsigned i = sizeof(format) + 131; i < 6250; ++i)
        wd1772_write_register(&fdc, 3, 0x4E);
    CHECK(fake.writes == 3 && fake.bytes[0] == 0xE5);
    CHECK(wd1772_read_register(&fdc, 0) == 0);

    /* Idle index pulse: Type I status bit 1 pulses once per revolution,
       but the DRQ pin (Beta port FF bit 6) must stay low at idle. */
    wd1772_sync(&fdc, fdc.now + 1000, 3500000);
    CHECK((wd1772_read_register(&fdc, 0) & 0x02) != 0);
    CHECK((wd1772_request_lines(&fdc) & 0x40) == 0);
}

static void test_disk(void)
{
    uint8_t raw[40 * 5120];
    uint8_t buffer[512];
    uint8_t read_back[512];
    char error[256] = {0};
    DskImage image;
    uint32_t size = 0;
    uint8_t c, h, r, n, st1, st2;

    memset(raw, 0xA5, sizeof(raw));
    dsk_init(&image);
    CHECK(dsk_load_data(&image, raw, sizeof(raw), error, sizeof(error)));
    CHECK(dsk_drive_ready(&image, 0));
    CHECK(dsk_read_sector(&image, 0, 0, 0, 1, 2, buffer, sizeof(buffer),
        &size, &st1, &st2));
    CHECK(size == sizeof(buffer) && buffer[0] == 0xA5);
    memset(buffer, 0x3C, sizeof(buffer));
    CHECK(dsk_write_sector(&image, 0, 0, 0, 1, 2, buffer, sizeof(buffer)));
    CHECK(image.dirty);
    CHECK(dsk_read_sector(&image, 0, 0, 0, 1, 2, read_back, sizeof(read_back),
        &size, NULL, NULL) && read_back[0] == 0x3C);
    CHECK(dsk_get_sector_id(&image, 0, 0, 0, 0, &c, &h, &r, &n, &st1, &st2));
    CHECK(c == 0 && h == 0 && r == 1 && n == 2);
    CHECK(!dsk_read_sector(&image, 1, 0, 0, 1, 2, buffer, sizeof(buffer),
        &size, NULL, NULL));
    dsk_discard(&image);

    dsk_init(&image);
    CHECK(!dsk_load_data(&image, raw, 17, error, sizeof(error)));
    dsk_discard(&image);
}

static void test_mgt_layout(void)
{
    const size_t track_size = 10u * 512u;
    const size_t image_size = 40u * 2u * track_size;
    uint8_t *image_data = (uint8_t *)calloc(1, image_size);
    uint8_t buffer[512];
    uint32_t data_size = 0;
    DskImage image;
    char error[256] = {0};

    CHECK(image_data != NULL);
    if (image_data == NULL)
        return;
    for (size_t track = 0; track < 80; ++track)
        memset(image_data + track * track_size, (int)track, track_size);

    dsk_init(&image);
    CHECK(dsk_load_data(&image, image_data, image_size, error, sizeof(error)));
    CHECK(image.cylinder_count == 40 && image.side_count == 2);
    CHECK(dsk_read_sector(&image, 0, 0, 0, 1, 2, buffer, sizeof(buffer),
        &data_size, NULL, NULL) && buffer[0] == 0);
    CHECK(dsk_read_sector(&image, 0, 0, 1, 1, 2, buffer, sizeof(buffer),
        &data_size, NULL, NULL) && buffer[0] == 1);
    buffer[0] = 0xA5;
    CHECK(dsk_write_sector(&image, 0, 0, 1, 1, 2, buffer, sizeof(buffer)));
    CHECK(dsk_read_sector(&image, 0, 0, 1, 1, 2, buffer, sizeof(buffer),
        &data_size, NULL, NULL) && buffer[0] == 0xA5);
    dsk_discard(&image);
    free(image_data);
}

static void test_mgt_file_support(void)
{
    static const char *paths[] = {
        "tests/test-40s.mgt", "tests/test-40d.mgt", "tests/test-80d.mgt",
        "tests/test-side-contiguous.img"
    };
    static const size_t sizes[] = {
        40u * 10u * 512u,
        40u * 2u * 10u * 512u,
        80u * 2u * 10u * 512u,
        40u * 2u * 10u * 512u
    };
    uint8_t *data = NULL;
    uint8_t buffer[512];
    uint32_t data_size = 0;
    char error[256] = {0};

    for (size_t image_index = 0; image_index < sizeof(paths) / sizeof(paths[0]); ++image_index) {
        FILE *file = fopen(paths[image_index], "wb");
        DskImage image;
        CHECK(file != NULL);
        if (file == NULL)
            continue;
        data = (uint8_t *)calloc(1, sizes[image_index]);
        CHECK(data != NULL);
        if (data == NULL) {
            fclose(file);
            remove(paths[image_index]);
            continue;
        }
        for (size_t track = 0; track < sizes[image_index] / (10u * 512u); ++track)
            memset(data + track * 10u * 512u, (int)(track & 0xFF), 10u * 512u);
        CHECK(fwrite(data, 1, sizes[image_index], file) == sizes[image_index]);
        fclose(file);

        dsk_init(&image);
        CHECK(dsk_load_file(&image, paths[image_index], error, sizeof(error)));
        CHECK(image.inserted);
        CHECK(image.cylinder_count == (image_index == 2 ? 80 : 40));
        CHECK(image.side_count == (image_index == 0 ? 1 : 2));
        CHECK(dsk_read_sector(&image, 0, 0, 0, 1, 2, buffer, sizeof(buffer),
            &data_size, NULL, NULL));
        CHECK(data_size == sizeof(buffer));
        CHECK(buffer[0] == 0);
        if (image.side_count == 2) {
            CHECK(dsk_read_sector(&image, 0, 0, 1, 1, 2, buffer, sizeof(buffer),
                &data_size, NULL, NULL));
            CHECK(buffer[0] == (image_index == 3 ? 40 : 1));
        }
        dsk_discard(&image);
        free(data);
        data = NULL;
        remove(paths[image_index]);
    }

    {
        static const uint8_t invalid[] = {0};
        DskImage image;
        dsk_init(&image);
        CHECK(!dsk_load_data(&image, invalid, sizeof(invalid), error, sizeof(error)));
        dsk_discard(&image);
    }
}

static void test_blank_disk_format(void)
{
    const char *path = "build/tests/test-blank-plus3.dsk";
    DskImage image = {0};
    DskImage reloaded = {0};
    uint8_t ids[9 * 4] = {0};
    char error[256] = {0};

    if (!dsk_create_blank(&image, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    for (uint8_t i = 0; i < 9; ++i) {
        ids[i * 4 + 2] = (uint8_t)(0xC1 + i);
        ids[i * 4 + 3] = 2;
    }
    CHECK(!dsk_format_track(&image, 0, 0, ids, 8, 0));
    CHECK(!image.dirty && image.tracks[0].sectors[0].r == 1);
    CHECK(dsk_format_track(&image, 0, 0, ids, 9, 0xA5));
    CHECK(image.dirty && image.tracks[0].sectors[0].r == 0xC1);
    uint8_t track_data[512];
    Wd1772TrackSector sectors[9] = {0};
    memset(track_data, 0x5A, sizeof(track_data));
    for (unsigned i = 0; i < 9; ++i) {
        memcpy(sectors[i].id, ids + 4 * i, 4);
        sectors[i].data = track_data;
        sectors[i].size = sizeof(track_data);
    }
    sectors[8].size--;
    CHECK(!dsk_write_track(&image, 0, 0, sectors, 9));
    CHECK(image.tracks[0].sectors[0].data[0] == 0xA5);
    sectors[8].size++;
    sectors[8].deleted = true;
    CHECK(dsk_write_track(&image, 0, 0, sectors, 9));
    snprintf(image.path, sizeof(image.path), "%s", path);
    if (dsk_save_file(&image, error, sizeof(error)) &&
        dsk_load_file(&reloaded, path, error, sizeof(error))) {
        CHECK(!image.dirty && !reloaded.dirty);
        CHECK(reloaded.tracks[0].sectors[0].r == 0xC1);
        CHECK(reloaded.tracks[0].sectors[8].data[511] == 0x5A);
        CHECK(reloaded.tracks[0].sectors[8].st2 == 0x40);
    }
    else {
        CHECK(false);
    }
    dsk_discard(&reloaded);
    dsk_discard(&image);
    remove(path);
}

static void test_scl_expansion_and_td0_duplicates(void)
{
    char error[256] = {0};
    /* SCL: one 1-sector CODE file. The TRD directory entry must start
       at sector 0 of logical track 1, and the disk-info sector at
       0800h must describe the resulting disk. */
    {
        static uint8_t scl[9 + 14 + 256];
        DskImage image;
        memcpy(scl, "SINCLAIR", 8);
        scl[8] = 1;
        memcpy(scl + 9, "TEST    C", 9);
        scl[9 + 9] = 0x00; scl[9 + 10] = 0x80; /* start address 8000h */
        scl[9 + 11] = 0x00; scl[9 + 12] = 0x01; /* length 256 */
        scl[9 + 13] = 1;                        /* sectors */
        for (unsigned i = 0; i < 256; ++i)
            scl[9 + 14 + i] = (uint8_t)(i ^ 0x5A);
        dsk_init(&image);
        CHECK(dsk_load_named_data(&image, scl, sizeof(scl), "test.scl", error, sizeof(error)));
        CHECK(image.data_size == 80u * 2u * 16u * 256u);
        CHECK(image.data[14] == 0 && image.data[15] == 1);
        CHECK(image.data[0x800 + 225] == 1 && image.data[0x800 + 226] == 1);
        CHECK(image.data[0x800 + 227] == 0x16);
        CHECK(image.data[0x800 + 228] == 1);
        CHECK((unsigned)(image.data[0x800 + 229] | (image.data[0x800 + 230] << 8)) == 2543u);
        CHECK(image.data[0x800 + 231] == 0x10);
        CHECK(image.data[16u * 256u] == (uint8_t)(0u ^ 0x5A));
        CHECK(image.data[16u * 256u + 200u] == (uint8_t)(200u ^ 0x5A));
        dsk_discard(&image);
    }
    /* TD0: a duplicated track header must be rejected, not decoded
       into the same track slot (which overran the owned-data array). */
    {
        static uint8_t td0[12 + 2 * (4 + 6 + 3 + 256) + 1];
        DskImage image;
        size_t offset = 0;
        memset(td0, 0, sizeof(td0));
        td0[0] = 'T'; td0[1] = 'D';
        offset = 12;
        for (unsigned track = 0; track < 2; ++track) {
            td0[offset++] = 1;   /* sectors */
            td0[offset++] = 0;   /* cylinder */
            td0[offset++] = 0;   /* side */
            td0[offset++] = 0;
            td0[offset++] = 0; td0[offset++] = 0; td0[offset++] = 1;
            td0[offset++] = 1;   /* size code: 256 bytes */
            td0[offset++] = 0;   /* flags: data present */
            td0[offset++] = 0;
            td0[offset++] = 0x01; td0[offset++] = 0x01; /* encoded size 257 */
            td0[offset++] = 0;                          /* encoding: raw */
            memset(td0 + offset, 0xAB, 256);
            offset += 256;
        }
        td0[offset] = 0xFF;
        dsk_init(&image);
        CHECK(!dsk_load_data(&image, td0, offset + 1, error, sizeof(error)));
        dsk_discard(&image);
        /* The same image with a single track loads fine. */
        td0[12 + 4 + 6 + 3 + 256] = 0xFF;
        dsk_init(&image);
        CHECK(dsk_load_data(&image, td0, 12 + 4 + 6 + 3 + 256 + 1, error, sizeof(error)));
        dsk_discard(&image);
    }
    /* TD0 with a comment block and three 256-byte sectors: encoding 1
       (count+pattern entries), encoding 2 (literal + 2*n pattern chunks)
       and a raw sector carrying CRC-error + deleted flags. */
    {
        static uint8_t td0[12 + 14 + 4 + (6 + 2 + 5) + (6 + 2 + 11) + (6 + 2 + 257) + 1];
        DskImage image;
        uint8_t buffer[256];
        uint32_t data_size = 0;
        uint8_t st1 = 0, st2 = 0;
        size_t offset = 0;
        memset(td0, 0, sizeof(td0));
        td0[0] = 'T'; td0[1] = 'D'; td0[4] = 0x15; td0[7] = 0x80; td0[9] = 2;
        offset = 12;
        td0[offset++] = 0; td0[offset++] = 0;      /* comment CRC */
        td0[offset++] = 4; td0[offset++] = 0;      /* comment length */
        offset += 6;                               /* timestamp */
        memcpy(td0 + offset, "ABC\0", 4);
        offset += 4;
        td0[offset++] = 3;                          /* sectors */
        td0[offset++] = 0; td0[offset++] = 0; td0[offset++] = 0;
        /* Sector 1: encoding 1, count 128 of pattern AB CD. */
        td0[offset++] = 0; td0[offset++] = 0; td0[offset++] = 1;
        td0[offset++] = 1; td0[offset++] = 0; td0[offset++] = 0;
        td0[offset++] = 5; td0[offset++] = 0;      /* encoded size incl encoding */
        td0[offset++] = 1;                          /* encoding 1 */
        td0[offset++] = 128; td0[offset++] = 0;
        td0[offset++] = 0xAB; td0[offset++] = 0xCD;
        /* Sector 2: encoding 2, literal "WXYZ" then 126 repeats of "PQ". */
        td0[offset++] = 0; td0[offset++] = 0; td0[offset++] = 2;
        td0[offset++] = 1; td0[offset++] = 0; td0[offset++] = 0;
        td0[offset++] = 11; td0[offset++] = 0;
        td0[offset++] = 2;                          /* encoding 2 */
        td0[offset++] = 0; td0[offset++] = 4;
        memcpy(td0 + offset, "WXYZ", 4);
        offset += 4;
        td0[offset++] = 1; td0[offset++] = 126;
        td0[offset++] = 'P'; td0[offset++] = 'Q';
        /* Sector 3: raw, CRC error (02) + deleted DAM (04) flags. */
        td0[offset++] = 0; td0[offset++] = 0; td0[offset++] = 3;
        td0[offset++] = 1; td0[offset++] = 0x06; td0[offset++] = 0;
        td0[offset++] = 0x01; td0[offset++] = 0x01; /* encoded size 257 */
        td0[offset++] = 0;                          /* encoding: raw */
        memset(td0 + offset, 0x5A, 256);
        offset += 256;
        td0[offset++] = 0xFF;
        CHECK(offset == sizeof(td0));
        dsk_init(&image);
        CHECK(dsk_load_data(&image, td0, offset, error, sizeof(error)));
        CHECK(dsk_read_sector(&image, 0, 0, 0, 1, 0xFF, buffer, sizeof(buffer), &data_size, &st1, &st2));
        CHECK(data_size == 256 && buffer[0] == 0xAB && buffer[1] == 0xCD && buffer[254] == 0xAB && buffer[255] == 0xCD);
        CHECK(st1 == 0 && st2 == 0);
        CHECK(dsk_read_sector(&image, 0, 0, 0, 2, 0xFF, buffer, sizeof(buffer), &data_size, &st1, &st2));
        CHECK(memcmp(buffer, "WXYZ", 4) == 0 && buffer[4] == 'P' && buffer[5] == 'Q' && buffer[255] == 'Q');
        CHECK(dsk_read_sector(&image, 0, 0, 0, 3, 0xFF, buffer, sizeof(buffer), &data_size, &st1, &st2));
        CHECK(buffer[0] == 0x5A && buffer[255] == 0x5A);
        CHECK(st1 == 0x20 && st2 == 0x40);
        dsk_discard(&image);
    }
    /* Advanced-compressed TD0 ("td"): LZHUF stream (literal-only here)
       for a one-track image whose sector is 256 bytes of 0xAB. */
    {
        static const uint8_t td0[] = {
            't', 'd', 0, 0, 0x15, 0, 0, 0, 0, 2, 0, 0,
            0xC6, 0xE3, 0x31, 0x30, 0xE1, 0xBF, 0x17, 0x05, 0xF7, 0xE0,
            0xBA, 0xF3, 0x7A, 0xFB, 0x57, 0x6C, 0xB2, 0xDB, 0xA9, 0x5A,
            0xD6, 0xB6, 0xB5, 0xA6, 0x66, 0x66, 0x6A, 0xAA, 0xAA, 0xAA,
            0xAA, 0x9B, 0x6D, 0xB9, 0x24, 0x92, 0x49, 0x24, 0x92, 0x49,
            0x24, 0x92, 0x49, 0x00, 0x01, 0x55, 0x55, 0x55, 0x55, 0x55,
            0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x7F,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00,
            0x00, 0xD5, 0x80
        };
        DskImage image;
        uint8_t buffer[256];
        uint32_t data_size = 0;
        dsk_init(&image);
        CHECK(dsk_load_data(&image, td0, sizeof(td0), error, sizeof(error)));
        CHECK(dsk_read_sector(&image, 0, 0, 0, 1, 0xFF, buffer, sizeof(buffer), &data_size, NULL, NULL));
        CHECK(data_size == 256 && buffer[0] == 0xAB && buffer[255] == 0xAB);
        dsk_discard(&image);
        /* A truncated compressed stream must be rejected, not crash. */
        dsk_init(&image);
        CHECK(!dsk_load_data(&image, td0, 25, error, sizeof(error)));
        dsk_discard(&image);
    }
    /* A TD0 track whose second sector header falls past the end of the
       file (after the first sector's data block) must be rejected. */
    {
        static uint8_t td0[12 + 4 + 6 + 3 + 256];
        DskImage image;
        size_t offset = 12;
        memset(td0, 0, sizeof(td0));
        td0[0] = 'T'; td0[1] = 'D';
        td0[offset++] = 2; td0[offset++] = 0; td0[offset++] = 0; td0[offset++] = 0;
        td0[offset++] = 0; td0[offset++] = 0; td0[offset++] = 1;
        td0[offset++] = 1; td0[offset++] = 0; td0[offset++] = 0;
        td0[offset++] = 0x01; td0[offset++] = 0x01;
        td0[offset++] = 0;
        memset(td0 + offset, 0xAB, 256);
        offset += 256;
        CHECK(offset == sizeof(td0));
        dsk_init(&image);
        CHECK(!dsk_load_data(&image, td0, offset, error, sizeof(error)));
        dsk_discard(&image);
    }
    /* FDI: one cylinder/side, one 256-byte sector with the deleted flag. */
    {
        static uint8_t fdi[0x0E + 7 + 7 + 256];
        DskImage image;
        uint8_t buffer[256];
        uint32_t data_size = 0;
        uint8_t st1 = 0, st2 = 0;
        memset(fdi, 0, sizeof(fdi));
        memcpy(fdi, "FDI", 3);
        fdi[3] = 0;                    /* not write-protected */
        fdi[4] = 1;                    /* cylinders */
        fdi[6] = 1;                    /* sides */
        fdi[10] = 0x0E + 7 + 7;        /* data offset */
        fdi[11] = 0;
        fdi[12] = 0;                   /* info size */
        /* Track header at 0x0E: offset 0, sector count 1. */
        fdi[0x0E + 6] = 1;
        /* Sector entry: C0 H0 R1 size-code 1 (256), deleted flag, offset 0. */
        fdi[0x0E + 7 + 0] = 0;
        fdi[0x0E + 7 + 1] = 0;
        fdi[0x0E + 7 + 2] = 1;
        fdi[0x0E + 7 + 3] = 1;
        fdi[0x0E + 7 + 4] = 0x81; /* deleted + CRC mark for 128B only (this is 256B) */
        memset(fdi + 0x0E + 7 + 7, 0x7E, 256);
        dsk_init(&image);
        CHECK(dsk_load_data(&image, fdi, sizeof(fdi), error, sizeof(error)));
        CHECK(image.cylinder_count == 1 && image.side_count == 1);
        CHECK(dsk_read_sector(&image, 0, 0, 0, 1, 0xFF, buffer, sizeof(buffer), &data_size, &st1, &st2));
        CHECK(data_size == 256 && buffer[0] == 0x7E && buffer[255] == 0x7E);
        CHECK(st1 == 0x20 && st2 == 0x40);
        dsk_discard(&image);
    }
}

static void test_named_disk_geometry(void)
{
    /* A single-sided D80 has the same byte length as a double-sided OPD. */
    static uint8_t data[368640];
    DskImage image;
    char error[256] = {0};

    dsk_init(&image);
    CHECK(dsk_load_named_data(&image, data, sizeof(data), "test.d80", error, sizeof(error)));
    CHECK(image.controller == DSK_INTERFACE_DIDAKTIK);
    CHECK(image.cylinder_count == 80 && image.side_count == 1);
    CHECK(dsk_load_named_data(&image, data, sizeof(data), "test.opd", error, sizeof(error)));
    CHECK(image.controller == DSK_INTERFACE_OPUS);
    CHECK(image.cylinder_count == 40 && image.side_count == 2);
    CHECK(!dsk_load_named_data(&image, data, sizeof(data) - 1, "bad.d80", error, sizeof(error)));
    CHECK(image.controller == DSK_INTERFACE_OPUS);
    dsk_discard(&image);
}

static void test_wd1772(void)
{
    FakeFdc fake = {{1, 2, 3, 4}, 0};
    Wd1772 fdc;
    uint8_t values[4];
    wd1772_init(&fdc, fake_read, fake_write, &fake);
    wd1772_write_register(&fdc, 0, 0x80);
    CHECK((wd1772_read_register(&fdc, 0) & 3) == 3);
    wd1772_write_register(&fdc, 0, 0x00);
    CHECK((wd1772_read_register(&fdc, 0) & 3) == 3);
    for (size_t i = 0; i < sizeof(values); ++i)
        values[i] = wd1772_read_register(&fdc, 3);
    CHECK(memcmp(values, fake.bytes, sizeof(values)) == 0);
    wd1772_write_register(&fdc, 0, 0xA0);
    for (size_t i = 0; i < sizeof(values); ++i)
        wd1772_write_register(&fdc, 3, (uint8_t)(9 + i));
    CHECK(fake.writes == 1 && fake.bytes[0] == 9 && fake.bytes[3] == 12);
    wd1772_write_register(&fdc, 0, 0xA0);
    wd1772_write_register(&fdc, 3, 0xFF);
    wd1772_write_register(&fdc, 0, 0xD0);
    CHECK((wd1772_read_register(&fdc, 0) & 3) == 0);
    CHECK(fake.writes == 1);
    wd1772_write_register(&fdc, 1, 5);
    wd1772_write_register(&fdc, 0, 0x40);
    CHECK(wd1772_read_register(&fdc, 1) == 5);
    CHECK(fdc.head_track[0] == 1);
    wd1772_write_register(&fdc, 0, 0x20);
    CHECK(wd1772_read_register(&fdc, 1) == 5);
    CHECK(fdc.head_track[0] == 2);
    wd1772_write_register(&fdc, 0, 0x31);
    CHECK(wd1772_read_register(&fdc, 1) == 6 && fdc.head_track[0] == 3);
    wd1772_write_register(&fdc, 0, 0x51);
    CHECK(wd1772_read_register(&fdc, 1) == 7 && fdc.head_track[0] == 4);
    wd1772_write_register(&fdc, 0, 0x60);
    CHECK(wd1772_read_register(&fdc, 1) == 7 && fdc.head_track[0] == 3);
    wd1772_write_register(&fdc, 0, 0x71);
    CHECK(wd1772_read_register(&fdc, 1) == 6 && fdc.head_track[0] == 2);
    wd1772_write_register(&fdc, 0, 0x80);
    CHECK(wd1772_read_register(&fdc, 0) == 0x10);
    wd1772_write_register(&fdc, 1, 2);
    wd1772_write_register(&fdc, 0, 0x80);
    CHECK(wd1772_read_register(&fdc, 0) == 3);
    wd1772_write_register(&fdc, 0, 0xD0);

    wd1772_set_drive(&fdc, 1, 1);
    wd1772_write_register(&fdc, 0, 0x00);
    CHECK(wd1772_read_register(&fdc, 0) == 4);
    CHECK(fdc.head_track[0] == 2 && fdc.head_track[1] == 0);
    wd1772_write_register(&fdc, 3, 4);
    wd1772_write_register(&fdc, 0, 0x10);
    CHECK(wd1772_read_register(&fdc, 1) == 4 && fdc.head_track[1] == 4);
    wd1772_set_drive(&fdc, 0, 0);
    wd1772_write_register(&fdc, 0, 0x71);
    wd1772_write_register(&fdc, 0, 0x71);
    CHECK(wd1772_read_register(&fdc, 1) == 2 && fdc.head_track[0] == 0);
    wd1772_write_register(&fdc, 0, 0x71);
    CHECK(wd1772_read_register(&fdc, 1) == 0 && fdc.head_track[0] == 0);

    wd1772_reset(&fdc);
    wd1772_sync(&fdc, 100, 3500000);
    wd1772_write_register(&fdc, 0, 0x80);
    wd1772_sync(&fdc, 211, 3500000);
    CHECK(wd1772_read_register(&fdc, 0) == 1);
    wd1772_sync(&fdc, 212, 3500000);
    CHECK(wd1772_request_lines(&fdc) == 0x40);
    CHECK(wd1772_read_register(&fdc, 3) == 9);
    CHECK(wd1772_request_lines(&fdc) == 0);
    wd1772_sync(&fdc, 436, 3500000); /* Miss the second byte. */
    CHECK(wd1772_read_register(&fdc, 0) == 7);
    CHECK(wd1772_read_register(&fdc, 3) == 11);
    wd1772_sync(&fdc, 548, 3500000);
    CHECK(wd1772_read_register(&fdc, 3) == 12);
    CHECK(wd1772_request_lines(&fdc) == 0x80);
    CHECK(wd1772_read_register(&fdc, 0) == 4);
    CHECK(wd1772_request_lines(&fdc) == 0);

    wd1772_reset(&fdc);
    fdc.sector_position = fake_sector_position;
    wd1772_sync(&fdc, 200, 3500000);
    wd1772_write_register(&fdc, 0, 0xA0);
    wd1772_sync(&fdc, 350111, 3500000); /* Half of a revolution plus one byte. */
    CHECK(wd1772_read_register(&fdc, 0) == 1);
    wd1772_sync(&fdc, 350112, 3500000);
    CHECK(wd1772_request_lines(&fdc) == 0x40);
    wd1772_write_register(&fdc, 3, 0xAA);
    wd1772_sync(&fdc, 350560, 3500000);
    CHECK(fake.writes == 2 && fake.bytes[0] == 0xAA && fake.bytes[3] == 0);
    CHECK(wd1772_read_register(&fdc, 0) == 4);

    /* Deleted data address marks: a read of a deleted/CRC sector sets
       the matching status bits, and Write Sector bit 0 (0xA1) reaches
       the disk layer as the deleted flag on the drive argument. */
    {
        FakeFdc fake2 = {{1, 2, 3, 4}, 0};
        Wd1772 deleted_fdc;
        wd1772_init(&deleted_fdc, fake_read, fake_write, &fake2);
        fake2.read_status = WD1772_SECTOR_DELETED;
        wd1772_write_register(&deleted_fdc, 0, 0x80);
        for (size_t i = 0; i < sizeof(values); ++i)
            (void)wd1772_read_register(&deleted_fdc, 3);
        CHECK((wd1772_read_register(&deleted_fdc, 0) & 0x20) != 0);
        fake2.read_status = WD1772_SECTOR_CRC_ERROR;
        wd1772_write_register(&deleted_fdc, 0, 0x80);
        for (size_t i = 0; i < sizeof(values); ++i)
            (void)wd1772_read_register(&deleted_fdc, 3);
        CHECK((wd1772_read_register(&deleted_fdc, 0) & 0x08) != 0);
        fake2.read_status = 0;
        wd1772_write_register(&deleted_fdc, 0, 0xA1);
        for (size_t i = 0; i < sizeof(values); ++i)
            wd1772_write_register(&deleted_fdc, 3, (uint8_t)(20 + i));
        CHECK(fake2.writes == 1 && (fake2.last_write_drive & 0x80) != 0);
        wd1772_write_register(&deleted_fdc, 0, 0xA0);
        for (size_t i = 0; i < sizeof(values); ++i)
            wd1772_write_register(&deleted_fdc, 3, (uint8_t)(30 + i));
        CHECK(fake2.writes == 2 && (fake2.last_write_drive & 0x80) == 0);

        /* Write status comes from the DAM just written, not from the
           sector that was there before: overwriting a deleted sector
           with a normal DAM clears S5, and writing a deleted DAM over
           a normal sector sets it. */
        fake2.read_status = WD1772_SECTOR_DELETED;
        wd1772_write_register(&deleted_fdc, 0, 0xA0);
        for (size_t i = 0; i < sizeof(values); ++i)
            wd1772_write_register(&deleted_fdc, 3, (uint8_t)(40 + i));
        CHECK((wd1772_read_register(&deleted_fdc, 0) & 0x20) == 0);
        fake2.read_status = 0;
        wd1772_write_register(&deleted_fdc, 0, 0xA1);
        for (size_t i = 0; i < sizeof(values); ++i)
            wd1772_write_register(&deleted_fdc, 3, (uint8_t)(50 + i));
        CHECK((wd1772_read_register(&deleted_fdc, 0) & 0x20) != 0);
    }

    /* A CRC error terminates a multiple-sector read at that sector. */
    {
        FakeFdc fake4 = {{1, 2, 3, 4}, 0};
        Wd1772 crc_fdc;
        wd1772_init(&crc_fdc, fake_two_sector_read, fake_write, &fake4);
        fake4.read_status = WD1772_SECTOR_CRC_ERROR;
        wd1772_write_register(&crc_fdc, 2, 1);
        wd1772_write_register(&crc_fdc, 0, 0x90);
        for (size_t i = 0; i < sizeof(values); ++i)
            (void)wd1772_read_register(&crc_fdc, 3);
        CHECK((wd1772_read_register(&crc_fdc, 0) & 0x08) != 0);
        CHECK((wd1772_read_register(&crc_fdc, 0) & 0x01) == 0);
        CHECK(wd1772_read_register(&crc_fdc, 2) == 1);
    }

    /* Force Interrupt preserves status bits other than Busy, Track and
       Sector writes are ignored while busy, and I2 fires at the next
       index pulse rather than immediately. */
    {
        FakeFdc fake3 = {{1, 2, 3, 4}, 0};
        Wd1772 force_fdc;
        wd1772_init(&force_fdc, fake_read, fake_write, &fake3);
        wd1772_sync(&force_fdc, 100, 3500000);
        wd1772_write_register(&force_fdc, 0, 0x80);
        wd1772_sync(&force_fdc, 212, 3500000);
        CHECK((wd1772_read_register(&force_fdc, 0) & 0x03) == 0x03); /* busy|drq */
        wd1772_write_register(&force_fdc, 1, 0x55);
        CHECK(wd1772_read_register(&force_fdc, 1) == 0);
        wd1772_sync(&force_fdc, 500, 3500000); /* miss bytes: lost data */
        CHECK((wd1772_read_register(&force_fdc, 0) & 0x05) == 0x05); /* busy|lost */
        wd1772_write_register(&force_fdc, 0, 0xD0);
        CHECK(wd1772_read_register(&force_fdc, 0) == 0x04); /* busy cleared, lost kept */
        CHECK((wd1772_request_lines(&force_fdc) & 0x80) == 0);
        /* I2: delayed interrupt at the next index pulse. */
        wd1772_write_register(&force_fdc, 0, 0x80);
        wd1772_write_register(&force_fdc, 0, 0xD4);
        CHECK((wd1772_request_lines(&force_fdc) & 0x80) == 0);
        wd1772_sync(&force_fdc, 700001, 3500000); /* rotation wraps past index */
        CHECK((wd1772_request_lines(&force_fdc) & 0x80) != 0);
    }

    /* Type I verify: a matching ID on the destination track completes
       cleanly; with no matching ID, Seek Error (status bit 4) is set. */
    {
        FakeFdc fake5 = {{1, 2, 3, 4}, 0};
        Wd1772 verify_fdc;
        wd1772_init(&verify_fdc, fake_read, fake_write, &fake5);
        verify_fdc.read_id = fake_read_id;
        wd1772_write_register(&verify_fdc, 3, 5); /* data = seek target */
        wd1772_write_register(&verify_fdc, 0, 0x14); /* Seek + update + verify */
        CHECK(wd1772_read_register(&verify_fdc, 1) == 5);
        CHECK((wd1772_read_register(&verify_fdc, 0) & 0x10) == 0);
        verify_fdc.read_id = fake_mismatch_read_id;
        wd1772_write_register(&verify_fdc, 3, 7);
        wd1772_write_register(&verify_fdc, 0, 0x14);
        CHECK(wd1772_read_register(&verify_fdc, 1) == 7);
        CHECK((wd1772_read_register(&verify_fdc, 0) & 0x10) != 0);
        /* Without the verify bit the same seek succeeds. */
        wd1772_write_register(&verify_fdc, 3, 9);
        wd1772_write_register(&verify_fdc, 0, 0x10);
        CHECK((wd1772_read_register(&verify_fdc, 0) & 0x10) == 0);
    }
}

static void test_tape(void)
{
    uint8_t tap[27];
    size_t tap_size;
    char name[16];
    char error[256] = {0};
    TapePlayer player;
    make_tap(tap, &tap_size);
    tape_init(&player);
    CHECK(tape_load_data_with_options(&player, tap, tap_size, "test.tap",
        3500000, error, sizeof(error), NULL));
    CHECK(tape_has_tape(&player));
    CHECK(tape_first_header_name(&player, name, sizeof(name)));
    CHECK(strncmp(name, "TEST", 4) == 0);
    CHECK(tape_autoload_target(&player) == TAPE_AUTOLOAD_TARGET_48_BASIC);
    tape_start(&player, 0);
    CHECK(player.playing);
    (void)tape_input_level(&player, 1);
    tape_stop(&player);
    CHECK(!player.playing);
    tape_discard(&player);

    tape_init(&player);
    CHECK(!tape_load_data_with_options(&player, tap, 3, "bad.tap",
        3500000, error, sizeof(error), NULL));
    tape_discard(&player);

    /* Stop/start resumes the interrupted segment's remaining time
       instead of replaying it from the start. */
    tape_init(&player);
    CHECK(tape_load_data_with_options(&player, tap, tap_size, "test.tap",
        3500000, error, sizeof(error), NULL));
    tape_start(&player, 0);
    (void)tape_input_level(&player, 1000);
    const uint64_t expected_end = 500000ull + (player.segment_end_tick - 1000);
    tape_stop(&player);
    tape_start(&player, 500000);
    CHECK(player.segment_end_tick == expected_end);
    tape_start(&player, 999999); /* already playing: no-op */
    CHECK(player.segment_end_tick == expected_end);
    tape_discard(&player);

    /* A crafted TAP of empty blocks expands into thousands of pilot
       pulses each; the decode budget must reject it promptly instead
       of allocating unbounded segments. */
    {
        const size_t crafted_size = 200000;
        uint8_t *crafted = (uint8_t *)calloc(crafted_size, 1);
        CHECK(crafted != NULL);
        tape_init(&player);
        CHECK(!tape_load_data_with_options(&player, crafted, crafted_size, "crafted.tap",
            3500000, error, sizeof(error), NULL));
        tape_discard(&player);
        free(crafted);
    }

    /* Kansas City block (TSX 0x4B): 12-byte header (pause, pilot
       duration/count, zero/one durations, pulses-per-bit 0x24, framing
       0x54 = 1 start(0) + LSB data + 2 stop(1)), then the data. */
    {
        static const uint8_t tzx[] = {
            'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 1, 20,
            0x4B, 14, 0, 0, 0,          /* block length incl. header */
            0, 0,                       /* pause ms */
            0xD9, 0x02,                 /* pilot duration 729 */
            2, 0,                       /* pilot pulses */
            0xB2, 0x05,                 /* zero duration 1458 */
            0xD9, 0x02,                 /* one duration 729 */
            0x24, 0x54,                 /* 2 pulses/0, 4 pulses/1; framing */
            0x00, 0xFF
        };
        tape_init(&player);
        CHECK(tape_load_data_with_options(&player, tzx, sizeof(tzx), "kc.tzx",
            3500000, error, sizeof(error), NULL));
        CHECK(player.segment_count == 70);
        CHECK(player.segments[0].duration_ticks == 729);
        CHECK(player.segments[2].duration_ticks == 1458);
        tape_discard(&player);
    }

    /* CSW recording blocks: plain RLE and Z-RLE (zlib) pulse counts at a
       3.5 MHz sample rate, so sample counts equal T-state durations. */
    {
        static const uint8_t rate[] = {0x80, 0x65, 0x35}; /* 3500000 */
        uint8_t tzx[64];
        size_t offset;
        /* RLE: three pulses of 100/200/250 samples. */
        memset(tzx, 0, sizeof(tzx));
        memcpy(tzx, "ZXTap" "e!" "\x1A\x01\x14", 10);
        offset = 10;
        tzx[offset++] = 0x18;
        tzx[offset++] = 13; tzx[offset++] = 0; tzx[offset++] = 0; tzx[offset++] = 0;
        tzx[offset++] = 0; tzx[offset++] = 0;              /* pause */
        memcpy(tzx + offset, rate, 3); offset += 3;
        tzx[offset++] = 1;                                 /* RLE */
        tzx[offset++] = 3; tzx[offset++] = 0; tzx[offset++] = 0; tzx[offset++] = 0;
        tzx[offset++] = 100; tzx[offset++] = 200; tzx[offset++] = 250;
        tape_init(&player);
        CHECK(tape_load_data_with_options(&player, tzx, offset, "csw.tzx",
            3500000, error, sizeof(error), NULL));
        CHECK(player.segment_count == 3);
        CHECK(player.segments[0].duration_ticks == 100);
        CHECK(player.segments[1].duration_ticks == 200);
        CHECK(player.segments[2].duration_ticks == 250);
        tape_discard(&player);

        /* Z-RLE: same pulses as a stored-block zlib stream. */
        {
            static const uint8_t rle[] = {100, 200, 250};
            const uint32_t adler = test_adler32(rle, sizeof(rle));
            uint8_t zlib[] = {0x78, 0x01, 0x01, 3, 0, 0xFC, 0xFF,
                              100, 200, 250, 0, 0, 0, 0};
            uint8_t tzx2[64];
            offset = 0;
            zlib[10] = (uint8_t)(adler >> 24);
            zlib[11] = (uint8_t)(adler >> 16);
            zlib[12] = (uint8_t)(adler >> 8);
            zlib[13] = (uint8_t)adler;
            memset(tzx2, 0, sizeof(tzx2));
            memcpy(tzx2, "ZXTap" "e!" "\x1A\x01\x14", 10);
            offset = 10;
            tzx2[offset++] = 0x18;
            tzx2[offset++] = 10 + (uint8_t)sizeof(zlib);
            tzx2[offset++] = 0; tzx2[offset++] = 0; tzx2[offset++] = 0;
            tzx2[offset++] = 0; tzx2[offset++] = 0;
            memcpy(tzx2 + offset, rate, 3); offset += 3;
            tzx2[offset++] = 2;                            /* Z-RLE */
            tzx2[offset++] = 3; tzx2[offset++] = 0; tzx2[offset++] = 0; tzx2[offset++] = 0;
            memcpy(tzx2 + offset, zlib, sizeof(zlib)); offset += sizeof(zlib);
            tape_init(&player);
            CHECK(tape_load_data_with_options(&player, tzx2, offset, "cswz.tzx",
                3500000, error, sizeof(error), NULL));
            CHECK(player.segment_count == 3);
            CHECK(player.segments[0].duration_ticks == 100);
            CHECK(player.segments[2].duration_ticks == 250);
            tape_discard(&player);
        }
    }
}

static uint32_t test_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc ^ 0xFFFFFFFFu;
}

static uint32_t test_adler32(const uint8_t *data, size_t size)
{
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < size; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

static void test_inflate_and_zip(void)
{
    uint8_t output[8];
    char error[256] = {0};
    ZipArchive archive;
    CHECK(!szx_inflate_zlib(NULL, 0, output, sizeof(output)));
    CHECK(!szx_inflate_raw(NULL, 0, output, sizeof(output)));
    zip_init(&archive);
    CHECK(!zip_open_file(&archive, "tests/does-not-exist.zip", error, sizeof(error)));
    zip_discard(&archive);

    /* Stored-block zlib and raw DEFLATE streams over a 300-byte pattern. */
    {
        static uint8_t payload[300];
        static uint8_t stream[2 + 5 + 300 + 4];
        uint8_t expanded[300];
        for (size_t i = 0; i < sizeof(payload); ++i)
            payload[i] = (uint8_t)(i * 7u + 1u);
        const uint32_t adler = test_adler32(payload, sizeof(payload));
        /* Raw: final stored block header, LEN/NLEN, data. */
        stream[0] = 0x01;
        stream[1] = (uint8_t)(sizeof(payload) & 0xFFu);
        stream[2] = (uint8_t)(sizeof(payload) >> 8);
        stream[3] = (uint8_t)~stream[1];
        stream[4] = (uint8_t)~stream[2];
        memcpy(stream + 5, payload, sizeof(payload));
        CHECK(szx_inflate_raw(stream, 5 + sizeof(payload), expanded, sizeof(expanded)));
        CHECK(memcmp(expanded, payload, sizeof(payload)) == 0);
        CHECK(!szx_inflate_raw(stream, 5 + sizeof(payload) - 1, expanded, sizeof(expanded)));
        /* Zlib: 0x7801 header + raw stream + Adler32 (big-endian). */
        memmove(stream + 2, stream, 5 + sizeof(payload));
        stream[0] = 0x78;
        stream[1] = 0x01;
        stream[2 + 5 + sizeof(payload) + 0] = (uint8_t)(adler >> 24);
        stream[2 + 5 + sizeof(payload) + 1] = (uint8_t)(adler >> 16);
        stream[2 + 5 + sizeof(payload) + 2] = (uint8_t)(adler >> 8);
        stream[2 + 5 + sizeof(payload) + 3] = (uint8_t)adler;
        CHECK(szx_inflate_zlib(stream, 2 + 5 + sizeof(payload) + 4, expanded, sizeof(expanded)));
        CHECK(memcmp(expanded, payload, sizeof(payload)) == 0);
        stream[2 + 5 + sizeof(payload) + 3] ^= 0xFF; /* corrupt Adler */
        CHECK(!szx_inflate_zlib(stream, 2 + 5 + sizeof(payload) + 4, expanded, sizeof(expanded)));
    }

    /* A minimal stored-entry ZIP archive built byte by byte. */
    {
        static const char name[] = "file.tap";
        static const uint8_t payload[] = {'T', 'A', 'P', 'E', 0, 1, 2, 3, 255};
        const uint32_t crc = test_crc32(payload, sizeof(payload));
        const uint32_t name_length = (uint32_t)sizeof(name) - 1;
        const uint32_t local_size = 30 + name_length + (uint32_t)sizeof(payload);
        const uint32_t central_size = 46 + name_length;
        uint8_t zip[1024];
        size_t offset = 0;
        FILE *file;
        memset(zip, 0, sizeof(zip));
        memcpy(zip + offset, "PK\x03\x04", 4); offset += 4;
        zip[offset++] = 20; zip[offset++] = 0;      /* version needed */
        offset += 2;                                /* flags */
        offset += 2;                                /* method: stored */
        offset += 4;                                /* time/date */
        memcpy(zip + offset, &crc, 4); offset += 4;
        memcpy(zip + offset, &(uint32_t){sizeof(payload)}, 4); offset += 4;
        memcpy(zip + offset, &(uint32_t){sizeof(payload)}, 4); offset += 4;
        zip[offset++] = (uint8_t)name_length; zip[offset++] = 0;
        offset += 2;                                /* extra length */
        memcpy(zip + offset, name, name_length); offset += name_length;
        memcpy(zip + offset, payload, sizeof(payload)); offset += sizeof(payload);
        const uint32_t central_offset = (uint32_t)offset;
        memcpy(zip + offset, "PK\x01\x02", 4); offset += 4;
        zip[offset++] = 20; zip[offset++] = 0;      /* version made by */
        zip[offset++] = 20; zip[offset++] = 0;      /* version needed */
        offset += 2 + 2 + 4;                        /* flags, method, time/date */
        memcpy(zip + offset, &crc, 4); offset += 4;
        memcpy(zip + offset, &(uint32_t){sizeof(payload)}, 4); offset += 4;
        memcpy(zip + offset, &(uint32_t){sizeof(payload)}, 4); offset += 4;
        zip[offset++] = (uint8_t)name_length; zip[offset++] = 0;
        offset += 2 + 2 + 2 + 2 + 4 + 4;            /* extra/comment/disk/attrs/offset */
        memcpy(zip + offset, name, name_length); offset += name_length;
        memcpy(zip + offset, "PK\x05\x06", 4); offset += 4;
        offset += 4;                                /* disk numbers */
        zip[offset++] = 1; zip[offset++] = 0;
        zip[offset++] = 1; zip[offset++] = 0;
        memcpy(zip + offset, &central_size, 4); offset += 4;
        memcpy(zip + offset, &central_offset, 4); offset += 4;
        offset += 2;                                /* comment length */
        CHECK(offset == local_size + central_size + 22);
        file = fopen("tests/test-output.zip", "wb");
        CHECK(file != NULL);
        if (file != NULL) {
            CHECK(fwrite(zip, 1, offset, file) == offset);
            fclose(file);
        }
        zip_init(&archive);
        CHECK(zip_open_file(&archive, "tests/test-output.zip", error, sizeof(error)));
        CHECK(archive.entry_count == 1);
        if (archive.entry_count == 1) {
            uint8_t *extracted = NULL;
            size_t extracted_size = 0;
            CHECK(archive.entries[0].uncompressed_size == sizeof(payload));
            CHECK(zip_extract_entry(&archive, 0, &extracted, &extracted_size, error, sizeof(error)));
            CHECK(extracted_size == sizeof(payload) &&
                  memcmp(extracted, payload, sizeof(payload)) == 0);
            free(extracted);
        }
        zip_discard(&archive);
        remove("tests/test-output.zip");
    }
}

static void test_microdrive(void)
{
    MicrodriveBank bank;
    char error[256] = {0};
    const char *path = "tests/test-output.mdr";
    microdrive_bank_init(&bank);
    CHECK(microdrive_create_file(&bank, 0, path, error, sizeof(error)));
    CHECK(microdrive_ready(&bank, 0));
    CHECK(microdrive_length(&bank, 0) == MICRODRIVE_MAX_SECTORS * MICRODRIVE_SECTOR_SIZE);
    microdrive_write_byte(&bank, 0, 0, 0x5A);
    CHECK(microdrive_read_byte(&bank, 0, 0) == 0x5A);
    CHECK(microdrive_save(&bank, 0, error, sizeof(error)));
    microdrive_bank_discard(&bank);
    remove(path);
}

static void test_raw_microdrive(void)
{
    uint8_t image[256 + 2 * 16] = {0};
    MicrodriveBank bank = {0};
    char error[256] = {0};
    memcpy(image, "RAWMDV", 6);
    memcpy(image + 37, "Spectrum", 8);
    image[256 + 16 + 3] = 3; /* A bad data position must survive a write. */
    if (!microdrive_load_data(&bank, 0, image, sizeof(image), "test.rmd",
                             false, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    CHECK(microdrive_length(&bank, 0) == 16 && microdrive_raw_flags(&bank, 0, 3) == 3);
    microdrive_raw_write(&bank, 0, 3, 0xAB, true);
    CHECK(microdrive_read_byte(&bank, 0, 3) == 0);
    microdrive_raw_write(&bank, 0, 4, 0xAB, true);
    CHECK(microdrive_read_byte(&bank, 0, 4) == 0xAB && microdrive_raw_flags(&bank, 0, 4) == 1);
    microdrive_raw_write(&bank, 0, 4, 0, false);
    CHECK(microdrive_raw_flags(&bank, 0, 4) == 0);
    CHECK(!microdrive_load_data(&bank, 0, image, sizeof(image) - 1, "broken.rmd",
                               false, error, sizeof(error)));
    CHECK(microdrive_length(&bank, 0) == 16);
    microdrive_bank_discard(&bank);
}

static void test_z80_core(void)
{
    static const uint8_t program[] = {
        0x3E, 0x7F,             /* LD A,7Fh */
        0xC6, 0x01,             /* ADD A,01h */
        0x32, 0x00, 0x80,       /* LD (8000h),A */
        0x76                    /* HALT */
    };
    uint8_t memory[65536] = {0};
    z80_t cpu;
    uint64_t pins;
    unsigned ticks = 0;

    memcpy(memory, program, sizeof(program));
    pins = z80_init(&cpu);
    while (ticks++ < 1000 && (cpu.pins & Z80_HALT) == 0)
    {
        pins = z80_tick(&cpu, pins);
        if ((pins & Z80_MREQ) != 0)
        {
            const uint16_t address = Z80_GET_ADDR(pins);
            if ((pins & Z80_RD) != 0) {
                Z80_SET_DATA(pins, memory[address]);
            } else if ((pins & Z80_WR) != 0) {
                memory[address] = Z80_GET_DATA(pins);
            }
        }
    }
    CHECK(ticks < 1000);
    CHECK((cpu.pins & Z80_HALT) != 0);
    CHECK(cpu.a == 0x80);
    CHECK((cpu.f & (Z80_SF | Z80_HF | Z80_VF)) ==
        (Z80_SF | Z80_HF | Z80_VF));
    CHECK(memory[0x8000] == 0x80);

    pins = z80_reset(&cpu);
    CHECK(cpu.pc == 0 && cpu.sp == 0xFFFF && pins == 0);
}

int main(void)
{
    dsk_init(NULL);
    dsk_discard(NULL);
    tape_init(NULL);
    tape_discard(NULL);
    microdrive_bank_init(NULL);
    microdrive_bank_discard(NULL);
    zip_init(NULL);
    zip_discard(NULL);
    test_disk();
    test_mgt_layout();
    test_mgt_file_support();
    test_named_disk_geometry();
    test_scl_expansion_and_td0_duplicates();
    test_blank_disk_format();
    test_wd1772();
    test_wd1772_extended_commands();
    test_tape();
    test_inflate_and_zip();
    test_microdrive();
    test_raw_microdrive();
    test_z80_core();
    if (failures != 0) {
        fprintf(stderr, "%d test checks failed.\n", failures);
        return 1;
    }
    puts("All core tests passed.");
    return 0;
}
