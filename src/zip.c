#include "zip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "szx_inflate.h"

enum {
    ZIP_EOCD_MIN_SIZE = 22,
    ZIP_EOCD_SEARCH_SIZE = 65535 + ZIP_EOCD_MIN_SIZE,
    ZIP_CENTRAL_HEADER_SIZE = 46,
    ZIP_LOCAL_HEADER_SIZE = 30,
    ZIP_MAX_ENTRIES = 16384,
    ZIP_MAX_ARCHIVE_SIZE = 128 * 1024 * 1024
};

static uint16_t zip_u16(const uint8_t *data) {
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t zip_u32(const uint8_t *data) {
    return (uint32_t)data[0] |
        ((uint32_t)data[1] << 8) |
        ((uint32_t)data[2] << 16) |
        ((uint32_t)data[3] << 24);
}

/* Compile-time table: no lazy initialisation to race on when extracts
   run on worker threads. Polynomial 0xEDB88320 (reflected). */
static const uint32_t zip_crc_table[256] = {
    0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu, 0xE963A535u, 0x9E6495A3u, 0x0EDB8832u, 0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u, 0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u,
    0x1DB71064u, 0x6AB020F2u, 0xF3B97148u, 0x84BE41DEu, 0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u, 0x136C9856u, 0x646BA8C0u, 0xFD62F97Au, 0x8A65C9ECu, 0x14015C4Fu, 0x63066CD9u, 0xFA0F3D63u, 0x8D080DF5u,
    0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u, 0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu, 0x35B5A8FAu, 0x42B2986Cu, 0xDBBBC9D6u, 0xACBCF940u, 0x32D86CE3u, 0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u,
    0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u, 0x21B4F4B5u, 0x56B3C423u, 0xCFBA9599u, 0xB8BDA50Fu, 0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u, 0x2F6F7C87u, 0x58684C11u, 0xC1611DABu, 0xB6662D3Du,
    0x76DC4190u, 0x01DB7106u, 0x98D220BCu, 0xEFD5102Au, 0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u, 0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u, 0x7F6A0DBBu, 0x086D3D2Du, 0x91646C97u, 0xE6635C01u,
    0x6B6B51F4u, 0x1C6C6162u, 0x856530D8u, 0xF262004Eu, 0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u, 0x65B0D9C6u, 0x12B7E950u, 0x8BBEB8EAu, 0xFCB9887Cu, 0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u,
    0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u, 0xD4BB30E2u, 0x4ADFA541u, 0x3DD895D7u, 0xA4D1C46Du, 0xD3D6F4FBu, 0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u, 0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u,
    0x5005713Cu, 0x270241AAu, 0xBE0B1010u, 0xC90C2086u, 0x5768B525u, 0x206F85B3u, 0xB966D409u, 0xCE61E49Fu, 0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u, 0x59B33D17u, 0x2EB40D81u, 0xB7BD5C3Bu, 0xC0BA6CADu,
    0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au, 0xEAD54739u, 0x9DD277AFu, 0x04DB2615u, 0x73DC1683u, 0xE3630B12u, 0x94643B84u, 0x0D6D6A3Eu, 0x7A6A5AA8u, 0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
    0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu, 0xF762575Du, 0x806567CBu, 0x196C3671u, 0x6E6B06E7u, 0xFED41B76u, 0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu, 0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u,
    0xD6D6A3E8u, 0xA1D1937Eu, 0x38D8C2C4u, 0x4FDFF252u, 0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu, 0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u, 0x41047A60u, 0xDF60EFC3u, 0xA867DF55u, 0x316E8EEFu, 0x4669BE79u,
    0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u, 0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu, 0xC5BA3BBEu, 0xB2BD0B28u, 0x2BB45A92u, 0x5CB36A04u, 0xC2D7FFA7u, 0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du,
    0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au, 0x9C0906A9u, 0xEB0E363Fu, 0x72076785u, 0x05005713u, 0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u, 0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u, 0x0BDBDF21u,
    0x86D3D2D4u, 0xF1D4E242u, 0x68DDB3F8u, 0x1FDA836Eu, 0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u, 0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu, 0x8F659EFFu, 0xF862AE69u, 0x616BFFD3u, 0x166CCF45u,
    0xA00AE278u, 0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u, 0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu, 0xAED16A4Au, 0xD9D65ADCu, 0x40DF0B66u, 0x37D83BF0u, 0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u,
    0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u, 0x24B4A3A6u, 0xBAD03605u, 0xCDD70693u, 0x54DE5729u, 0x23D967BFu, 0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u, 0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du
};

static uint32_t zip_crc32(const uint8_t *data, size_t size) {
    const uint32_t *table = zip_crc_table;
    uint32_t crc = 0xFFFFFFFFu;
    while (size-- != 0) {
        crc = (crc >> 8) ^ table[(crc ^ *data++) & 0xFFu];
    }
    return ~crc;
}

void zip_init(ZipArchive *archive) {
    if (archive != NULL) {
        memset(archive, 0, sizeof(*archive));
    }
}

void zip_discard(ZipArchive *archive) {
    if (archive == NULL) {
        return;
    }
    if (archive->entries != NULL) {
        for (size_t index = 0; index < archive->entry_count; ++index) {
            if (archive->entries[index].name != NULL)
                free(archive->entries[index].name);
        }
    }
    free(archive->entries);
    free(archive->data);
    zip_init(archive);
}

static bool zip_read_file(
    const char *path,
    uint8_t **out_data,
    size_t *out_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    FILE *file = fopen(path, "rb");
    int64_t file_size;
    uint8_t *data;

    if (file == NULL) {
        snprintf(error_buffer, error_buffer_size, "Could not open ZIP archive: %s", path);
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0 || (file_size = _ftelli64(file)) < ZIP_EOCD_MIN_SIZE) {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "The ZIP archive is empty or truncated: %s", path);
        return false;
    }
    if ((uint64_t)file_size > SIZE_MAX ||
        (uint64_t)file_size > ZIP_MAX_ARCHIVE_SIZE) {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "The ZIP archive exceeds the 128 MB safety limit.");
        return false;
    }
    rewind(file);
    data = (uint8_t *)malloc((size_t)file_size);
    if (data == NULL) {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Out of memory while reading ZIP archive.");
        return false;
    }
    if (fread(data, 1, (size_t)file_size, file) != (size_t)file_size) {
        free(data);
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Could not read the complete ZIP archive: %s", path);
        return false;
    }
    fclose(file);
    *out_data = data;
    *out_size = (size_t)file_size;
    return true;
}

bool zip_open_file(
    ZipArchive *archive,
    const char *path,
    char *error_buffer,
    size_t error_buffer_size)
{
    ZipArchive loaded;
    size_t search_start;
    size_t eocd = SIZE_MAX;
    size_t central_offset;
    size_t central_size;
    size_t central_end;
    size_t position;
    uint16_t entry_count;

    if (archive == NULL || path == NULL) {
        snprintf(error_buffer, error_buffer_size, "Invalid ZIP open request.");
        return false;
    }
    zip_init(&loaded);
    if (!zip_read_file(path, &loaded.data, &loaded.size, error_buffer, error_buffer_size)) {
        return false;
    }

    search_start = loaded.size > ZIP_EOCD_SEARCH_SIZE
        ? loaded.size - ZIP_EOCD_SEARCH_SIZE
        : 0;
    for (size_t offset = loaded.size - ZIP_EOCD_MIN_SIZE + 1; offset-- > search_start;) {
        if (zip_u32(loaded.data + offset) == 0x06054B50u) {
            const uint16_t comment_length = zip_u16(loaded.data + offset + 20);
            if (offset + ZIP_EOCD_MIN_SIZE + comment_length == loaded.size) {
                eocd = offset;
                break;
            }
        }
    }
    if (eocd == SIZE_MAX) {
        zip_discard(&loaded);
        snprintf(error_buffer, error_buffer_size, "The file is not a valid ZIP archive.");
        return false;
    }
    if (zip_u16(loaded.data + eocd + 4) != 0 ||
        zip_u16(loaded.data + eocd + 6) != 0 ||
        zip_u16(loaded.data + eocd + 8) != zip_u16(loaded.data + eocd + 10)) {
        zip_discard(&loaded);
        snprintf(error_buffer, error_buffer_size, "Multi-disk ZIP archives are not supported.");
        return false;
    }
    entry_count = zip_u16(loaded.data + eocd + 10);
    central_size = zip_u32(loaded.data + eocd + 12);
    central_offset = zip_u32(loaded.data + eocd + 16);
    if (entry_count == 0xFFFFu || central_size == 0xFFFFFFFFu ||
        central_offset == 0xFFFFFFFFu) {
        zip_discard(&loaded);
        snprintf(error_buffer, error_buffer_size, "ZIP64 archives are not supported.");
        return false;
    }
    if (entry_count > ZIP_MAX_ENTRIES || central_offset > loaded.size ||
        central_size > loaded.size - central_offset ||
        central_offset + central_size > eocd) {
        zip_discard(&loaded);
        snprintf(error_buffer, error_buffer_size, "The ZIP central directory is invalid.");
        return false;
    }
    central_end = central_offset + central_size;

    loaded.entries = (ZipEntry *)calloc(entry_count, sizeof(*loaded.entries));
    if (entry_count != 0 && loaded.entries == NULL) {
        zip_discard(&loaded);
        snprintf(error_buffer, error_buffer_size, "Out of memory while indexing ZIP archive.");
        return false;
    }
    loaded.entry_count = entry_count;
    position = central_offset;
    for (size_t index = 0; index < entry_count; ++index) {
        ZipEntry *entry = &loaded.entries[index];
        uint16_t name_length;
        uint16_t extra_length;
        uint16_t comment_length;
        size_t record_size;

        if (position > central_end || ZIP_CENTRAL_HEADER_SIZE > central_end - position ||
            zip_u32(loaded.data + position) != 0x02014B50u) {
            zip_discard(&loaded);
            snprintf(error_buffer, error_buffer_size, "The ZIP central directory is truncated.");
            return false;
        }
        name_length = zip_u16(loaded.data + position + 28);
        extra_length = zip_u16(loaded.data + position + 30);
        comment_length = zip_u16(loaded.data + position + 32);
        record_size = ZIP_CENTRAL_HEADER_SIZE + (size_t)name_length +
            extra_length + comment_length;
        if (record_size > central_end - position || name_length == 0) {
            zip_discard(&loaded);
            snprintf(error_buffer, error_buffer_size, "A ZIP directory entry is invalid.");
            return false;
        }
        entry->flags = zip_u16(loaded.data + position + 8);
        entry->method = zip_u16(loaded.data + position + 10);
        entry->crc32 = zip_u32(loaded.data + position + 16);
        entry->compressed_size = zip_u32(loaded.data + position + 20);
        entry->uncompressed_size = zip_u32(loaded.data + position + 24);
        entry->local_header_offset = zip_u32(loaded.data + position + 42);
        if (zip_u16(loaded.data + position + 34) != 0) {
            zip_discard(&loaded);
            snprintf(error_buffer, error_buffer_size, "A ZIP entry starts on another disk.");
            return false;
        }
        if (memchr(
                loaded.data + position + ZIP_CENTRAL_HEADER_SIZE,
                '\0',
                name_length) != NULL) {
            zip_discard(&loaded);
            snprintf(error_buffer, error_buffer_size, "A ZIP entry name contains a null byte.");
            return false;
        }
        entry->name = (char *)malloc((size_t)name_length + 1);
        if (entry->name == NULL) {
            zip_discard(&loaded);
            snprintf(error_buffer, error_buffer_size, "Out of memory while reading ZIP entry names.");
            return false;
        }
        entry->name_length = name_length;
        memcpy(
            entry->name,
            loaded.data + position + ZIP_CENTRAL_HEADER_SIZE,
            name_length);
        entry->name[name_length] = '\0';
        entry->is_directory = name_length != 0 &&
            (loaded.data[position + ZIP_CENTRAL_HEADER_SIZE + name_length - 1] == '/' ||
             loaded.data[position + ZIP_CENTRAL_HEADER_SIZE + name_length - 1] == '\\');
        if (entry->compressed_size == 0xFFFFFFFFu ||
            entry->uncompressed_size == 0xFFFFFFFFu ||
            entry->local_header_offset == 0xFFFFFFFFu) {
            zip_discard(&loaded);
            snprintf(error_buffer, error_buffer_size, "ZIP64 entries are not supported.");
            return false;
        }
        position += record_size;
    }

    zip_discard(archive);
    *archive = loaded;
    return true;
}

bool zip_extract_entry(
    const ZipArchive *archive,
    size_t entry_index,
    uint8_t **data,
    size_t *size,
    char *error_buffer,
    size_t error_buffer_size)
{
    const ZipEntry *entry;
    size_t offset;
    size_t compressed_offset;
    uint16_t name_length;
    uint16_t extra_length;
    uint8_t *output;
    bool expanded;

    if (archive == NULL || data == NULL || size == NULL || entry_index >= archive->entry_count) {
        snprintf(error_buffer, error_buffer_size, "Invalid ZIP extraction request.");
        return false;
    }
    *data = NULL;
    *size = 0;
    entry = &archive->entries[entry_index];
    if (entry->is_directory) {
        snprintf(error_buffer, error_buffer_size, "The selected ZIP entry is a directory.");
        return false;
    }
    if ((entry->flags & 1u) != 0) {
        snprintf(error_buffer, error_buffer_size, "Encrypted ZIP entries are not supported: %s", entry->name);
        return false;
    }
    if ((entry->flags & UINT16_C(0xF7F1)) != 0) {
        snprintf(error_buffer, error_buffer_size, "Unsupported ZIP entry flags for %s.", entry->name);
        return false;
    }
    if (entry->method != 0 && entry->method != 8) {
        snprintf(
            error_buffer,
            error_buffer_size,
            "ZIP compression method %u is not supported for %s.",
            entry->method,
            entry->name);
        return false;
    }
    if (entry->uncompressed_size == 0) {
        snprintf(error_buffer, error_buffer_size, "ZIP entry is empty: %s", entry->name);
        return false;
    }
    if (entry->uncompressed_size > ZIP_MAX_EXTRACTED_SIZE) {
        snprintf(error_buffer, error_buffer_size, "ZIP entry exceeds the 128 MB safety limit: %s", entry->name);
        return false;
    }
    offset = entry->local_header_offset;
    if (offset > archive->size || ZIP_LOCAL_HEADER_SIZE > archive->size - offset ||
        zip_u32(archive->data + offset) != 0x04034B50u) {
        snprintf(error_buffer, error_buffer_size, "The ZIP local header is invalid: %s", entry->name);
        return false;
    }
    /* Only encryption and method affect extraction; sizes and CRC always come
       from the central directory, which also covers data-descriptor entries. */
    if (((zip_u16(archive->data + offset + 6) ^ entry->flags) & 1u) != 0 ||
        zip_u16(archive->data + offset + 8) != entry->method) {
        snprintf(error_buffer, error_buffer_size, "ZIP entry headers disagree: %s", entry->name);
        return false;
    }
    name_length = zip_u16(archive->data + offset + 26);
    extra_length = zip_u16(archive->data + offset + 28);
    if (name_length != entry->name_length ||
        ZIP_LOCAL_HEADER_SIZE + (size_t)name_length > archive->size - offset ||
        memcmp(
            archive->data + offset + ZIP_LOCAL_HEADER_SIZE,
            entry->name,
            name_length) != 0) {
        snprintf(error_buffer, error_buffer_size, "ZIP entry names disagree between headers: %s", entry->name);
        return false;
    }
    compressed_offset = offset + ZIP_LOCAL_HEADER_SIZE + (size_t)name_length + extra_length;
    if (compressed_offset > archive->size ||
        entry->compressed_size > archive->size - compressed_offset) {
        snprintf(error_buffer, error_buffer_size, "The ZIP entry data is truncated: %s", entry->name);
        return false;
    }

    output = (uint8_t *)malloc(entry->uncompressed_size);
    if (output == NULL) {
        snprintf(error_buffer, error_buffer_size, "Out of memory while extracting %s.", entry->name);
        return false;
    }
    if (entry->method == 0) {
        expanded = entry->compressed_size == entry->uncompressed_size;
        if (expanded) {
            memcpy(output, archive->data + compressed_offset, entry->uncompressed_size);
        }
    } else {
        expanded = szx_inflate_raw(
            archive->data + compressed_offset,
            entry->compressed_size,
            output,
            entry->uncompressed_size);
    }
    if (!expanded || zip_crc32(output, entry->uncompressed_size) != entry->crc32) {
        free(output);
        snprintf(error_buffer, error_buffer_size, "Could not decompress or verify ZIP entry: %s", entry->name);
        return false;
    }
    *data = output;
    *size = entry->uncompressed_size;
    return true;
}
