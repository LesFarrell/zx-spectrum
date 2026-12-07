#ifndef NEXT_SD_FOLDER_H
#define NEXT_SD_FOLDER_H

#include <stdbool.h>
#include <stddef.h>

/* Prepares a persistent FAT card from a boot image and imports host files.
   The folder is used as the source only. */
bool next_sd_prepare_folder(
    const char *directory, const char *boot_image, char *out_image, size_t out_size,
    char *error_buffer, size_t error_buffer_size);

#endif
