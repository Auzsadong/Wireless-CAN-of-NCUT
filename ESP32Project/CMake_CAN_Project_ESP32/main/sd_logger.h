#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "esp_err.h"

typedef struct {
    bool mounted;
    bool fault;
    bool card_present;
    bool time_valid;
    bool read_active;
    bool write_active;
    uint32_t card_mb;
    uint32_t quota_percent;
    uint32_t segment_minutes;
    uint64_t quota_bytes;
    uint64_t data_bytes;
    uint64_t file_bytes;
    char current_file[48];
    uint64_t records_received;
    uint64_t records_written;
    uint64_t records_dropped;
    uint32_t blocks_written;
    uint32_t blocks_pending;
    uint32_t blocks_free;
    uint32_t write_errors;
    uint32_t mount_retries;
    uint32_t sync_count;
    uint32_t repaired_files;
    uint32_t repaired_partial_records;
    uint32_t rebuilt_headers;
    uint32_t last_error;
    int card_detect_level;
} sd_logger_stats_t;

typedef struct {
    char name[48];       /* relative path, e.g. 20261023_22/WCAN_20261023_2214.WCN */
    char folder[16];     /* 20261023_22, BOOT_1A2B_03, or "" for root */
    uint64_t size;
    uint64_t records;
    bool active;
    bool time_valid;
} sd_file_info_t;

typedef struct {
    char name[16];       /* hourly folder, or "" for the root */
    uint32_t files;
    uint64_t bytes;
    bool time_valid;
} sd_folder_info_t;

typedef struct sd_reader_s sd_reader_t;

/* Start the SD writer task. Safe to call before record_sink_start. */
esp_err_t sd_logger_start(void);

/* Non-blocking producer called from record_sink. Never touches the card. */
void sd_logger_push(const uint8_t record[24]);
void sd_logger_flush_if_due(void);
bool sd_logger_backpressure(void);

void sd_logger_get_stats(sd_logger_stats_t *stats);

/* File management (web). All functions return errors instead of blocking SPI. */
int sd_logger_list_files(sd_file_info_t *files, int max_files);
int sd_logger_list_folders(sd_folder_info_t *folders, int max_folders);
int sd_logger_list_files_in_folder(const char *folder, sd_file_info_t *files, int max_files);
esp_err_t sd_logger_delete_file(const char *name);
sd_reader_t *sd_logger_open_reader(const char *name, uint64_t *size);
size_t sd_logger_read_reader(sd_reader_t *reader, uint8_t *buffer, size_t length);
void sd_logger_close_reader(sd_reader_t *reader);
esp_err_t sd_logger_preview_file(const char *name, uint32_t offset, uint32_t count,
                                 uint8_t *out, size_t out_capacity,
                                 size_t *out_length, uint32_t *total_records);

/* FatFs lock for future callers; current file APIs use it internally. */
bool sd_logger_fs_lock(uint32_t timeout_ms);
void sd_logger_fs_unlock(void);

/* Time synchronization (browser now, STM32 RTC later). */
void sd_logger_set_time(time_t epoch);

/* Force an unmount + power-cycle (GPIO18) + remount through writer task. */
void sd_logger_force_remount(void);

bool sd_logger_is_active_file(const char *name);
bool sd_logger_has_fault(void);
void sd_logger_note_read(void);
