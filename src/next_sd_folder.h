#ifndef NEXT_SD_FOLDER_H
#define NEXT_SD_FOLDER_H

#include <stdbool.h>
#include <stddef.h>

/* With the guest card closed, stage an external program and its game data.
   Returns the short guest path for the NextZXOS command line. */
bool next_sd_stage_nex(const char *image, const char *program,
                       char *guest_path, size_t capacity, char *error, size_t error_size);

/* The host folder is the canonical, user-visible SD card contents. The
   guest runs on a working FAT image at `image` (a cache beside the
   emulator settings, not a user-facing sdcard.img): preparing syncs in
   both directions by timestamp — newer folder files are imported into
   the image, newer (or guest-created) image files are exported back.
   A legacy <folder-parent>\sdcard.img is migrated to the working image
   on first use. */
bool next_sd_prepare_folder(
    const char *folder, const char *image, const char *boot_image,
    char *error_buffer, size_t error_buffer_size);

/* Exports guest changes from the working image back to the folder.
   The image must not be open by the guest when this is called. */
bool next_sd_export_folder(
    const char *folder, const char *image,
    char *error_buffer, size_t error_buffer_size);

#endif
