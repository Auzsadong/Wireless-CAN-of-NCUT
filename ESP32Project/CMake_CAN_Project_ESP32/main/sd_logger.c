#include "sd_logger.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "board_io.h"
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/portmacro.h"
#include "sdmmc_cmd.h"

#define SD_MOUNT_PATH "/sdcard"
#define SD_CONFIG_PATH SD_MOUNT_PATH "/WCAN.CFG"
#define SD_FILE_PREFIX "WCAN_"
#define SD_FILE_SUFFIX ".WCN"
#define SD_MOUNT_RETRY_US (5LL * 1000LL * 1000LL)
#define SD_CARD_DEBOUNCE_US (300LL * 1000LL)
#define SD_STATS_LOG_US (10LL * 1000LL * 1000LL)
#define SD_MIN_FREE_BYTES (32ULL * 1024ULL * 1024ULL)
#define SD_NEW_FILE_RESERVE (64ULL * 1024ULL * 1024ULL)
#define SD_PATH_MAX 96
#define SD_LIST_MAX 256

#ifdef CONFIG_APP_SD_FORMAT_IF_MOUNT_FAILED
#define SD_FORMAT_IF_MOUNT_FAILED true
#else
#define SD_FORMAT_IF_MOUNT_FAILED false
#endif

#define SD_BLOCK_BYTES ((size_t)CONFIG_APP_SD_BLOCK_KB * 1024U)
#define SD_BLOCK_COUNT ((uint16_t)CONFIG_APP_SD_BLOCK_COUNT)
#define SD_FLUSH_US ((int64_t)CONFIG_APP_SD_FLUSH_MS * 1000LL)
#define SD_SYNC_US ((int64_t)CONFIG_APP_SD_SYNC_MS * 1000LL)

static const char *TAG = "sd_logger";

static void copy_str(char *dst, size_t dst_len, const char *src)
{
    if (dst == NULL || dst_len == 0U) {
        return;
    }
    size_t len = src != NULL ? strlen(src) : 0U;
    if (len >= dst_len) {
        len = dst_len - 1U;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void join_path(char *dst, size_t dst_len, const char *base, const char *name)
{
    if (dst == NULL || dst_len == 0U) {
        return;
    }
    size_t len = base != NULL ? strlen(base) : 0U;
    if (len > dst_len - 1U) {
        len = dst_len - 1U;
    }
    memcpy(dst, base, len);
    if (len + 1U < dst_len) {
        dst[len++] = '/';
    }
    const size_t name_len = name != NULL ? strlen(name) : 0U;
    size_t copy = name_len;
    if (copy > dst_len - 1U - len) {
        copy = dst_len - 1U - len;
    }
    memcpy(dst + len, name, copy);
    dst[len + copy] = '\0';
}

typedef struct {
    uint32_t used;
} sd_block_t;

typedef struct __attribute__((packed)) {
    char magic[4];
    uint8_t version;
    uint8_t header_size;
    uint16_t flags;             /* bit0: start_unix_s valid */
    uint32_t session_id;
    uint16_t record_size;
    uint16_t reserved0;
    uint64_t start_uptime_us;
    uint64_t start_unix_s;
    uint8_t reserved[32];
} sd_file_header_t;

typedef struct __attribute__((packed)) {
    char magic[4];
    uint8_t version;
    uint8_t reserved[3];
    uint64_t record_count;
    uint32_t crc32;
    uint32_t reserved2;
} sd_file_footer_t;

_Static_assert(sizeof(sd_file_header_t) == 64U, "SD header must be 64 bytes");
_Static_assert(sizeof(sd_file_footer_t) == 24U, "SD footer must be 24 bytes");

typedef struct {
    uint32_t quota_percent;
    uint32_t segment_minutes;
    uint64_t quota_override_bytes;
    uint64_t quota_bytes;
} sd_config_t;

struct sd_reader_s {
    FILE *file;
    uint64_t size;
    char name[48];
};

static uint8_t *s_pool;
static sd_block_t s_blocks[SD_BLOCK_COUNT];
static QueueHandle_t s_free_q;
static QueueHandle_t s_full_q;
static SemaphoreHandle_t s_fs_mutex;
static int s_current = -1;
static bool s_started;
static bool s_mounted;
static sdmmc_card_t *s_card;
static FILE *s_file;
static char s_current_path[48];
static uint32_t s_current_start_minute;
static bool s_current_time_valid;
static bool s_rotate_requested;
static uint64_t s_file_records;
static uint64_t s_file_bytes;
static uint64_t s_data_bytes;
static uint16_t s_boot_id;
static int64_t s_last_push_us;
static int64_t s_last_enqueue_us;
static int64_t s_last_sync_us;
static int64_t s_last_stats_log_us;
static int64_t s_last_mount_attempt_us;
static int64_t s_last_read_us;
static int64_t s_last_write_us;
static bool s_fault;
static bool s_card_present;
static bool s_card_candidate;
static int64_t s_card_candidate_since_us;
static volatile uint32_t s_readers;
static sd_config_t s_config;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static sd_logger_stats_t s_stats;

static uint8_t s_write_buf[SD_BLOCK_BYTES] __attribute__((aligned(4)));

static bool fs_lock(uint32_t timeout_ms)
{
    return s_fs_mutex != NULL &&
           xSemaphoreTakeRecursive(s_fs_mutex, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static void fs_unlock(void)
{
    if (s_fs_mutex != NULL) {
        (void)xSemaphoreGiveRecursive(s_fs_mutex);
    }
}

bool sd_logger_fs_lock(uint32_t timeout_ms)
{
    return fs_lock(timeout_ms);
}

void sd_logger_fs_unlock(void)
{
    fs_unlock();
}

static uint8_t *block_data(uint16_t index)
{
    return s_pool + (size_t)index * SD_BLOCK_BYTES;
}

static bool time_valid(time_t value)
{
    return value > 1700000000; /* 2023-11; ESP32 starts at 1970 without sync */
}

static bool system_time_valid(void)
{
    return time_valid(time(NULL));
}

static uint32_t current_minute_key(void)
{
    const time_t now = time(NULL);
    if (time_valid(now)) {
        return (uint32_t)(now / 60);
    }
    return (uint32_t)(esp_timer_get_time() / 60000000LL);
}

static void make_folder_and_name(char *folder, size_t folder_len,
                                 char *name, size_t name_len)
{
    const time_t now = time(NULL);
    if (time_valid(now)) {
        struct tm local;
        localtime_r(&now, &local);
        strftime(folder, folder_len, "%Y%m%d_%H", &local);
        strftime(name, name_len, "WCAN_%Y%m%d_%H%M.WCN", &local);
        return;
    }

    const uint64_t uptime_s = (uint64_t)(esp_timer_get_time() / 1000000LL);
    const unsigned hour = (unsigned)(uptime_s / 3600ULL) % 100U;
    const unsigned minute = (unsigned)(uptime_s / 60ULL) % 60U;
    snprintf(folder, folder_len, "BOOT_%04X_%02u", s_boot_id, hour);
    snprintf(name, name_len, "WCAN_%02u%02u.WCN", hour, minute);
}

static bool is_log_name(const char *name)
{
    const size_t len = strlen(name);
    return len > strlen(SD_FILE_PREFIX) + strlen(SD_FILE_SUFFIX) &&
           strncmp(name, SD_FILE_PREFIX, strlen(SD_FILE_PREFIX)) == 0 &&
           strcmp(name + len - strlen(SD_FILE_SUFFIX), SD_FILE_SUFFIX) == 0;
}

static bool valid_folder_name(const char *name)
{
    if (name == NULL || *name == '\0') {
        return false;
    }
    for (const char *p = name; *p != '\0'; ++p) {
        if (!((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= 'a' && *p <= 'z') || *p == '_')) {
            return false;
        }
    }
    return true;
}

/* Accept only "WCAN_*.WCN" at root or "<folder>/WCAN_*.WCN". */
static bool valid_relative_name(const char *name)
{
    if (name == NULL || *name == '\0') {
        return false;
    }
    const size_t len = strlen(name);
    if (len >= 48U || strstr(name, "..") != NULL) {
        return false;
    }
    const char *slash = strchr(name, '/');
    if (slash != NULL) {
        char folder[16];
        const size_t folder_len = (size_t)(slash - name);
        if (folder_len == 0U || folder_len >= sizeof(folder)) {
            return false;
        }
        memcpy(folder, name, folder_len);
        folder[folder_len] = '\0';
        if (!valid_folder_name(folder) || strchr(slash + 1, '/') != NULL) {
            return false;
        }
        return is_log_name(slash + 1);
    }
    return is_log_name(name);
}

static void make_abs_path(const char *relative, char *absolute, size_t absolute_len)
{
    join_path(absolute, absolute_len, SD_MOUNT_PATH, relative);
}

static uint32_t count_records(uint64_t size)
{
    if (size <= sizeof(sd_file_header_t)) {
        return 0U;
    }
    return (uint32_t)((size - sizeof(sd_file_header_t)) / 24U);
}

/* Closed files end with a 24 B WEND footer. Count only real records so the
 * footer is not shown in the web list/preview. Active files have no footer. */
static uint32_t file_record_count(const char *absolute, uint64_t size)
{
    uint32_t records = count_records(size);
    if (records == 0U || absolute == NULL || size < (sizeof(sd_file_header_t) + 24U)) {
        return records;
    }
    FILE *file = fopen(absolute, "rb");
    if (file == NULL) {
        return records;
    }
    sd_file_footer_t footer;
    bool has_footer = false;
    if (fseek(file, (long)(size - sizeof(footer)), SEEK_SET) == 0 &&
        fread(&footer, 1U, sizeof(footer), file) == sizeof(footer) &&
        footer.magic[0] == 'W' && footer.magic[1] == 'E' &&
        footer.magic[2] == 'N' && footer.magic[3] == 'D') {
        has_footer = true;
    }
    fclose(file);
    if (has_footer && records > 0U) {
        records--;
    }
    return records;
}

static bool read_config(void)
{
    FILE *file = fopen(SD_CONFIG_PATH, "r");
    if (file == NULL) {
        return false;
    }

    char line[96];
    bool magic = false;
    uint32_t quota = 70U;
    uint32_t segment = 1U;
    uint64_t quota_mb = 0U;
    while (fgets(line, sizeof(line), file) != NULL) {
        unsigned value;
        unsigned long long big;
        if (strncmp(line, "magic=WCAN-CFG", 14) == 0) {
            magic = true;
        } else if (sscanf(line, "quota_percent=%u", &value) == 1) {
            quota = value;
        } else if (sscanf(line, "segment_minutes=%u", &value) == 1) {
            segment = value;
        } else if (sscanf(line, "quota_mb=%llu", &big) == 1) {
            quota_mb = big;
        }
    }
    fclose(file);

    if (!magic) {
        return false;
    }
    if (quota < 50U || quota > 90U) {
        quota = 70U;
    }
    if (segment < 1U || segment > 60U) {
        segment = 1U;
    }
    s_config.quota_percent = quota;
    s_config.segment_minutes = segment;
    s_config.quota_override_bytes = quota_mb * 1024ULL * 1024ULL;
    return true;
}

static void write_config(void)
{
    FILE *file = fopen(SD_CONFIG_PATH, "w");
    if (file == NULL) {
        ESP_LOGW(TAG, "cannot create " SD_CONFIG_PATH ": errno=%d", errno);
        return;
    }
    const uint32_t card_mb = s_card != NULL ? (uint32_t)(s_card->csd.capacity / 2048U) : 0U;
    fprintf(file,
            "# Wireless CAN Box SD configuration\n"
            "magic=WCAN-CFG\n"
            "version=1\n"
            "quota_percent=%u\n"
            "segment_minutes=%u\n"
            "quota_mb=%llu\n"
            "retention=oldest\n"
            "card_mb=%u\n",
            (unsigned)s_config.quota_percent,
            (unsigned)s_config.segment_minutes,
            (unsigned long long)(s_config.quota_override_bytes / (1024ULL * 1024ULL)),
            (unsigned)card_mb);
    fclose(file);
}

static void update_quota(void)
{
#if CONFIG_APP_SD_QUOTA_MB > 0
    s_config.quota_override_bytes = (uint64_t)CONFIG_APP_SD_QUOTA_MB * 1024ULL * 1024ULL;
#endif
    const uint64_t card_bytes = s_card != NULL
                                    ? (uint64_t)s_card->csd.capacity * 512ULL
                                    : 0ULL;
    if (s_config.quota_override_bytes != 0U) {
        s_config.quota_bytes = s_config.quota_override_bytes;
    } else {
        s_config.quota_bytes = card_bytes * s_config.quota_percent / 100ULL;
    }
    if (s_config.quota_bytes > card_bytes && card_bytes != 0U) {
        s_config.quota_bytes = card_bytes;
    }
    portENTER_CRITICAL(&s_mux);
    s_stats.quota_bytes = s_config.quota_bytes;
    s_stats.quota_percent = s_config.quota_percent;
    s_stats.segment_minutes = s_config.segment_minutes;
    portEXIT_CRITICAL(&s_mux);
}

static uint64_t free_bytes(void)
{
    uint64_t total = 0U;
    uint64_t free_space = 0U;
    if (esp_vfs_fat_info(SD_MOUNT_PATH, &total, &free_space) != ESP_OK) {
        return 0U;
    }
    return free_space;
}

static void make_empty_file(const char *absolute)
{
    FILE *file = fopen(absolute, "wb");
    if (file == NULL) {
        ESP_LOGW(TAG, "repair: cannot create %s (errno=%d)", absolute, errno);
        return;
    }
    const sd_file_header_t header = {
        .magic = {'W', 'C', 'A', 'N'},
        .version = 1U,
        .header_size = sizeof(sd_file_header_t),
        .flags = 0U,
        .session_id = 0U,
        .record_size = 24U,
        .reserved0 = 0U,
        .start_uptime_us = 0U,
        .start_unix_s = 0U,
    };
    const sd_file_footer_t footer = {
        .magic = {'W', 'E', 'N', 'D'},
        .version = 1U,
        .record_count = 0U,
        .crc32 = 0U,
        .reserved2 = 0U,
    };
    const bool ok = fwrite(&header, 1U, sizeof(header), file) == sizeof(header) &&
                    fwrite(&footer, 1U, sizeof(footer), file) == sizeof(footer);
    if (ok) {
        (void)fflush(file);
        (void)fsync(fileno(file));
    }
    (void)fclose(file);
    if (ok) {
        s_stats.rebuilt_headers++;
        s_stats.repaired_files++;
        ESP_LOGW(TAG, "repair: rebuilt empty header/footer %s", absolute);
    }
}

/* Power-loss repair:
 * - keep header and complete 24 B records
 * - truncate a trailing partial record
 * - recreate a valid footer, or fix its record count
 * - a file shorter than the 64 B header is rebuilt as an empty log
 * - a non-WCAN header with data is left untouched (never overwrite unknown data)
 */
static void repair_log_file(const char *absolute)
{
    struct stat st;
    if (stat(absolute, &st) != 0 || !S_ISREG(st.st_mode)) {
        return;
    }
    const uint64_t size = (uint64_t)st.st_size;
    if (size < sizeof(sd_file_header_t)) {
        make_empty_file(absolute);
        return;
    }

    FILE *file = fopen(absolute, "r+b");
    if (file == NULL) {
        ESP_LOGW(TAG, "repair: open %s failed (errno=%d)", absolute, errno);
        return;
    }

    sd_file_header_t header;
    if (fread(&header, 1U, sizeof(header), file) != sizeof(header) ||
        header.magic[0] != 'W' || header.magic[1] != 'C' ||
        header.magic[2] != 'A' || header.magic[3] != 'N') {
        ESP_LOGW(TAG, "repair: skip non-WCAN file %s", absolute);
        (void)fclose(file);
        return;
    }

    bool header_changed = false;
    if (header.version != 1U || header.header_size != sizeof(sd_file_header_t) ||
        header.record_size != 24U) {
        header.version = 1U;
        header.header_size = sizeof(sd_file_header_t);
        header.record_size = 24U;
        header_changed = true;
    }
    if (header_changed) {
        if (fseek(file, 0, SEEK_SET) != 0 ||
            fwrite(&header, 1U, sizeof(header), file) != sizeof(header)) {
            ESP_LOGW(TAG, "repair: header rewrite failed %s", absolute);
            (void)fclose(file);
            return;
        }
    }

    bool has_footer = false;
    sd_file_footer_t footer;
    memset(&footer, 0, sizeof(footer));
    const uint64_t body_bytes = size - sizeof(sd_file_header_t);
    if (size >= sizeof(sd_file_header_t) + sizeof(sd_file_footer_t) &&
        (body_bytes % 24U) == 0U &&
        fseek(file, (long)(size - sizeof(footer)), SEEK_SET) == 0 &&
        fread(&footer, 1U, sizeof(footer), file) == sizeof(footer) &&
        footer.magic[0] == 'W' && footer.magic[1] == 'E' &&
        footer.magic[2] == 'N' && footer.magic[3] == 'D') {
        has_footer = true;
    }

    uint64_t data_end = has_footer ? (size - sizeof(footer)) : size;
    if (data_end < sizeof(sd_file_header_t)) {
        data_end = sizeof(sd_file_header_t);
    }
    const uint64_t payload = data_end - sizeof(sd_file_header_t);
    const uint64_t records = payload / 24U;
    const uint32_t partial = (uint32_t)(payload % 24U);
    if (partial != 0U) {
        data_end = sizeof(sd_file_header_t) + records * 24U;
        if (ftruncate(fileno(file), (off_t)data_end) != 0) {
            ESP_LOGW(TAG, "repair: truncate %s failed (errno=%d)", absolute, errno);
            (void)fclose(file);
            return;
        }
        s_stats.repaired_partial_records++;
    }

    const bool footer_needs_write = !has_footer ||
        footer.version != 1U ||
        footer.record_count != records;
    if (footer_needs_write) {
        const sd_file_footer_t fixed = {
            .magic = {'W', 'E', 'N', 'D'},
            .version = 1U,
            .record_count = records,
            .crc32 = 0U,
            .reserved2 = 0U,
        };
        if (fseek(file, (long)data_end, SEEK_SET) != 0 ||
            fwrite(&fixed, 1U, sizeof(fixed), file) != sizeof(fixed)) {
            ESP_LOGW(TAG, "repair: footer write failed %s", absolute);
            (void)fclose(file);
            return;
        }
    }

    const bool changed = header_changed || partial != 0U || footer_needs_write;
    if (changed) {
        (void)fflush(file);
        (void)fsync(fileno(file));
        ++s_stats.repaired_files;
        ESP_LOGW(TAG, "repair: %s records=%" PRIu64 " partial_truncated=%u header=%d footer=%d",
                 absolute, records, (unsigned)partial, header_changed ? 1 : 0,
                 footer_needs_write ? 1 : 0);
    }
    (void)fclose(file);
}

static void repair_log_files(void)
{
    DIR *root = opendir(SD_MOUNT_PATH);
    if (root == NULL) {
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(root)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char path[SD_PATH_MAX];
        join_path(path, sizeof(path), SD_MOUNT_PATH, entry->d_name);
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        if (S_ISREG(st.st_mode) && is_log_name(entry->d_name)) {
            repair_log_file(path);
        } else if (S_ISDIR(st.st_mode) && valid_folder_name(entry->d_name)) {
            DIR *sub = opendir(path);
            if (sub == NULL) {
                continue;
            }
            struct dirent *child;
            while ((child = readdir(sub)) != NULL) {
                if (!is_log_name(child->d_name)) {
                    continue;
                }
                char child_path[SD_PATH_MAX];
                join_path(child_path, sizeof(child_path), path, child->d_name);
                repair_log_file(child_path);
            }
            closedir(sub);
        }
    }
    closedir(root);
    if (s_stats.repaired_files != 0U) {
        ESP_LOGW(TAG, "repair complete: files=%u partial=%u headers=%u",
                 (unsigned)s_stats.repaired_files,
                 (unsigned)s_stats.repaired_partial_records,
                 (unsigned)s_stats.rebuilt_headers);
    }
}

static void scan_data_bytes(void)
{
    uint64_t total = 0U;
    DIR *root = opendir(SD_MOUNT_PATH);
    if (root == NULL) {
        s_data_bytes = 0U;
        return;
    }

    struct dirent *entry;
    while ((entry = readdir(root)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char path[SD_PATH_MAX];
        join_path(path, sizeof(path), SD_MOUNT_PATH, entry->d_name);
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        if (S_ISREG(st.st_mode) && is_log_name(entry->d_name)) {
            total += (uint64_t)st.st_size;
        } else if (S_ISDIR(st.st_mode) && valid_folder_name(entry->d_name)) {
            DIR *sub = opendir(path);
            if (sub == NULL) {
                continue;
            }
            struct dirent *child;
            while ((child = readdir(sub)) != NULL) {
                if (!is_log_name(child->d_name)) {
                    continue;
                }
                char child_path[SD_PATH_MAX];
                join_path(child_path, sizeof(child_path), path, child->d_name);
                struct stat child_st;
                if (stat(child_path, &child_st) == 0 && S_ISREG(child_st.st_mode)) {
                    total += (uint64_t)child_st.st_size;
                }
            }
            closedir(sub);
        }
    }
    closedir(root);
    s_data_bytes = total;
    portENTER_CRITICAL(&s_mux);
    s_stats.data_bytes = total;
    portEXIT_CRITICAL(&s_mux);
}

static bool find_oldest_closed(char *relative, size_t relative_len,
                               char *absolute, size_t absolute_len,
                               uint64_t *size)
{
    char best[48] = {0};
    uint64_t best_size = 0U;

    DIR *root = opendir(SD_MOUNT_PATH);
    if (root == NULL) {
        return false;
    }
    struct dirent *entry;
    while ((entry = readdir(root)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char path[SD_PATH_MAX];
        join_path(path, sizeof(path), SD_MOUNT_PATH, entry->d_name);
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }

        if (S_ISREG(st.st_mode) && is_log_name(entry->d_name)) {
            if (strcmp(entry->d_name, s_current_path) == 0) {
                continue;
            }
            if (best[0] == '\0' || strcmp(entry->d_name, best) < 0) {
                copy_str(best, sizeof(best), entry->d_name);
                best_size = (uint64_t)st.st_size;
            }
        } else if (S_ISDIR(st.st_mode) && valid_folder_name(entry->d_name)) {
            DIR *sub = opendir(path);
            if (sub == NULL) {
                continue;
            }
            struct dirent *child;
            while ((child = readdir(sub)) != NULL) {
                if (!is_log_name(child->d_name)) {
                    continue;
                }
                char child_rel[48];
                join_path(child_rel, sizeof(child_rel), entry->d_name, child->d_name);
                if (strcmp(child_rel, s_current_path) == 0) {
                    continue;
                }
                char child_path[SD_PATH_MAX];
                join_path(child_path, sizeof(child_path), path, child->d_name);
                struct stat child_st;
                if (stat(child_path, &child_st) != 0 || !S_ISREG(child_st.st_mode)) {
                    continue;
                }
                if (best[0] == '\0' || strcmp(child_rel, best) < 0) {
                    copy_str(best, sizeof(best), child_rel);
                    best_size = (uint64_t)child_st.st_size;
                }
            }
            closedir(sub);
        }
    }
    closedir(root);

    if (best[0] == '\0') {
        return false;
    }
    copy_str(relative, relative_len, best);
    make_abs_path(best, absolute, absolute_len);
    *size = best_size;
    return true;
}

static void remove_empty_folder(const char *relative)
{
    const char *slash = strchr(relative, '/');
    if (slash == NULL) {
        return;
    }
    char folder[16];
    const size_t len = (size_t)(slash - relative);
    if (len == 0U || len >= sizeof(folder)) {
        return;
    }
    memcpy(folder, relative, len);
    folder[len] = '\0';
    char path[SD_PATH_MAX];
    join_path(path, sizeof(path), SD_MOUNT_PATH, folder);
    (void)rmdir(path);
}

static bool delete_oldest_closed(void)
{
    char relative[48];
    char absolute[SD_PATH_MAX];
    uint64_t size = 0U;
    if (!find_oldest_closed(relative, sizeof(relative), absolute, sizeof(absolute), &size)) {
        return false;
    }
    if (unlink(absolute) != 0) {
        ESP_LOGW(TAG, "unlink(%s) failed: errno=%d", absolute, errno);
        return false;
    }
    if (s_data_bytes >= size) {
        s_data_bytes -= size;
    } else {
        s_data_bytes = 0U;
    }
    portENTER_CRITICAL(&s_mux);
    s_stats.data_bytes = s_data_bytes;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "retention deleted %s (%" PRIu64 " bytes), used=%" PRIu64,
             relative, size, s_data_bytes);
    remove_empty_folder(relative);
    return true;
}

static bool enforce_quota(uint64_t reserve)
{
    if (s_config.quota_bytes == 0U) {
        return true;
    }
    while (s_data_bytes + reserve > s_config.quota_bytes ||
           (free_bytes() < SD_MIN_FREE_BYTES && s_data_bytes != 0U)) {
        if (!delete_oldest_closed()) {
            return s_data_bytes + reserve <= s_config.quota_bytes;
        }
    }
    return true;
}

static void update_drop(uint32_t records)
{
    if (records == 0U) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    s_stats.records_dropped += records;
    portEXIT_CRITICAL(&s_mux);
}

static void enqueue_current(void)
{
    if (s_current < 0) {
        return;
    }
    const uint16_t index = (uint16_t)s_current;
    s_current = -1;
    s_last_enqueue_us = esp_timer_get_time();
    if (xQueueSend(s_full_q, &index, 0) != pdTRUE) {
        const uint32_t records = s_blocks[index].used / 24U;
        update_drop(records);
        s_blocks[index].used = 0U;
        (void)xQueueSend(s_free_q, &index, 0);
    }
}

static bool take_free_block(uint16_t *index)
{
    return xQueueReceive(s_free_q, index, 0) == pdTRUE;
}

static void return_block(uint16_t index)
{
    s_blocks[index].used = 0U;
    if (xQueueSend(s_free_q, &index, 0) != pdTRUE) {
        ESP_LOGE(TAG, "free queue overflow, block %u lost", (unsigned)index);
    }
}

static int sync_file(void)
{
    if (s_file == NULL) {
        return -1;
    }
    if (fflush(s_file) != 0) {
        return -1;
    }
    return fsync(fileno(s_file));
}

static void close_file(bool write_footer)
{
    if (s_file == NULL) {
        return;
    }
    if (write_footer) {
        sd_file_footer_t footer = {
            .magic = {'W', 'E', 'N', 'D'},
            .version = 1U,
            .record_count = s_file_records,
        };
        if (fwrite(&footer, 1U, sizeof(footer), s_file) != sizeof(footer)) {
            ESP_LOGW(TAG, "footer write failed");
        }
        (void)sync_file();
    }
    (void)fclose(s_file);
    s_file = NULL;
    s_current_path[0] = '\0';
    s_file_bytes = 0U;
    s_file_records = 0U;
    portENTER_CRITICAL(&s_mux);
    s_stats.current_file[0] = '\0';
    portEXIT_CRITICAL(&s_mux);
}

static void unmount_sd(bool write_footer)
{
    if (!fs_lock(1000)) {
        ESP_LOGW(TAG, "unmount: filesystem busy");
        return;
    }
    close_file(write_footer);
    if (s_card != NULL) {
        (void)esp_vfs_fat_sdcard_unmount(SD_MOUNT_PATH, s_card);
        s_card = NULL;
    }
    /* Release CLK/CMD/D0-D3 before cutting power. Otherwise the still-driven
     * SDMMC pins can backfeed the card and defeat the TPS22918 power cycle. */
    (void)sdmmc_host_deinit();
    s_mounted = false;
    (void)board_io_set_sd_power(false);
    fs_unlock();
}

void sd_logger_force_remount(void)
{
    if (!s_started) {
        return;
    }
    /* unmount_sd() powers GPIO18 off; the writer task sees s_mounted=false
     * and calls try_mount(), which waits 200 ms and powers it back on. */
    unmount_sd(false);
    s_last_mount_attempt_us = 0;
    portENTER_CRITICAL(&s_mux);
    s_fault = false;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGW(TAG, "manual SD power-cycle requested");
}

static void handle_io_error(esp_err_t error)
{
    portENTER_CRITICAL(&s_mux);
    s_stats.write_errors++;
    s_stats.last_error = (uint32_t)error;
    portEXIT_CRITICAL(&s_mux);
    s_fault = true;
    ESP_LOGE(TAG, "SD I/O error: %s; remounting", esp_err_to_name(error));
    unmount_sd(false);
    s_last_mount_attempt_us = 0;
}

static bool open_next_file(void)
{
    if (s_file != NULL) {
        return true;
    }
    if (!s_mounted) {
        return false;
    }

    char folder[16];
    char base_name[32];
    make_folder_and_name(folder, sizeof(folder), base_name, sizeof(base_name));

    char folder_path[SD_PATH_MAX];
    join_path(folder_path, sizeof(folder_path), SD_MOUNT_PATH, folder);
    if (mkdir(folder_path, 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir(%s) failed: errno=%d", folder_path, errno);
        return false;
    }

    char relative[48];
    char absolute[SD_PATH_MAX];
    char name[40];
    bool created = false;
    for (unsigned suffix = 0U; suffix < 100U; ++suffix) {
        if (suffix == 0U) {
            copy_str(name, sizeof(name), base_name);
        } else {
            const size_t base_len = strlen(base_name);
            if (base_len < 4U) {
                return false;
            }
            snprintf(name, sizeof(name), "%.*s_%02u%s",
                     (int)(base_len - 4U), base_name, suffix, SD_FILE_SUFFIX);
        }
        join_path(relative, sizeof(relative), folder, name);
        make_abs_path(relative, absolute, sizeof(absolute));
        struct stat existing;
        if (stat(absolute, &existing) != 0) {
            created = true;
            break;
        }
    }
    if (!created) {
        ESP_LOGW(TAG, "no free file name in %s", folder_path);
        return false;
    }

    const uint64_t reserve = s_config.quota_bytes / 8U < SD_NEW_FILE_RESERVE
                                 ? s_config.quota_bytes / 8U
                                 : SD_NEW_FILE_RESERVE;
    if (!enforce_quota(reserve)) {
        ESP_LOGW(TAG, "quota cannot accommodate a new file");
        return false;
    }

    s_file = fopen(absolute, "wb");
    if (s_file == NULL) {
        ESP_LOGE(TAG, "fopen(%s) failed: errno=%d", absolute, errno);
        return false;
    }

    const time_t now = time(NULL);
    const bool valid = time_valid(now);
    const sd_file_header_t header = {
        .magic = {'W', 'C', 'A', 'N'},
        .version = 1U,
        .header_size = sizeof(sd_file_header_t),
        .flags = valid ? 1U : 0U,
        .session_id = esp_random(),
        .record_size = 24U,
        .reserved0 = 0U,
        .start_uptime_us = (uint64_t)esp_timer_get_time(),
        .start_unix_s = valid ? (uint64_t)now : 0U,
    };
    if (fwrite(&header, 1U, sizeof(header), s_file) != sizeof(header)) {
        close_file(false);
        ESP_LOGE(TAG, "header write failed: %s", absolute);
        return false;
    }
    (void)sync_file();

    copy_str(s_current_path, sizeof(s_current_path), relative);
    s_current_start_minute = current_minute_key();
    s_current_time_valid = valid;
    s_file_records = 0U;
    s_file_bytes = sizeof(header);
    s_data_bytes += sizeof(header);
    s_last_sync_us = esp_timer_get_time();

    portENTER_CRITICAL(&s_mux);
    copy_str(s_stats.current_file, sizeof(s_stats.current_file), relative);
    s_stats.file_bytes = s_file_bytes;
    s_stats.data_bytes = s_data_bytes;
    s_stats.last_error = ESP_OK;
    portEXIT_CRITICAL(&s_mux);

    ESP_LOGI(TAG, "opened %s%s", absolute, valid ? "" : " (time not synced)");
    return true;
}

static bool write_block_locked(uint16_t index)
{
    const size_t used = s_blocks[index].used;
    if (used == 0U) {
        return true;
    }

    if (s_file != NULL) {
        const bool now_is_valid = system_time_valid();
        if (s_rotate_requested ||
            (current_minute_key() - s_current_start_minute) >= s_config.segment_minutes ||
            now_is_valid != s_current_time_valid) {
            close_file(true);
            s_rotate_requested = false;
        }
    }
    if (s_file == NULL) {
        if (!open_next_file()) {
            /* A boundary open can fail while the last segment is being
             * retired. Free at least one closed segment and retry once before
             * counting the block as lost. */
            (void)enforce_quota(0);
            if (!open_next_file()) {
                ESP_LOGW(TAG, "open after quota retry failed; dropping block");
                update_drop(used / 24U);
                return false;
            }
        }
    }

    memcpy(s_write_buf, block_data(index), used);
    const size_t written = fwrite(s_write_buf, 1U, used, s_file);
    if (written != used) {
        update_drop((used - written) / 24U);
        handle_io_error(ESP_FAIL);
        return false;
    }

    s_file_bytes += used;
    s_file_records += used / 24U;
    s_data_bytes += used;
    s_last_write_us = esp_timer_get_time();

    portENTER_CRITICAL(&s_mux);
    s_stats.blocks_written++;
    s_stats.records_written += used / 24U;
    s_stats.file_bytes = s_file_bytes;
    s_stats.data_bytes = s_data_bytes;
    s_stats.last_error = ESP_OK;
    portEXIT_CRITICAL(&s_mux);

    const int64_t now_us = esp_timer_get_time();
    if (now_us - s_last_sync_us >= SD_SYNC_US) {
        if (sync_file() != 0) {
            handle_io_error(ESP_FAIL);
            return false;
        }
        s_last_sync_us = now_us;
        portENTER_CRITICAL(&s_mux);
        s_stats.sync_count++;
        portEXIT_CRITICAL(&s_mux);
    }
    return true;
}

static bool write_block(uint16_t index)
{
    if (!fs_lock(1000)) {
        update_drop(s_blocks[index].used / 24U);
        return false;
    }
    const bool ok = write_block_locked(index);
    fs_unlock();
    return ok;
}

static esp_err_t try_mount(void)
{
    const int card_detect = board_io_get_card_detect_level();
    if (!s_card_present || card_detect != 0) {
        portENTER_CRITICAL(&s_mux);
        s_stats.card_detect_level = card_detect;
        s_stats.card_present = false;
        portEXIT_CRITICAL(&s_mux);
        return ESP_ERR_NOT_FOUND;
    }
    if (!fs_lock(1000)) {
        return ESP_ERR_TIMEOUT;
    }

    const esp_err_t power_err = board_io_set_sd_power(false);
    if (power_err != ESP_OK) {
        ESP_LOGE(TAG, "SD power disable failed: %s", esp_err_to_name(power_err));
        fs_unlock();
        return power_err;
    }
    vTaskDelay(pdMS_TO_TICKS(200));
    if (board_io_set_sd_power(true) != ESP_OK) {
        ESP_LOGE(TAG, "SD power enable failed");
        fs_unlock();
        return ESP_FAIL;
    }
    vTaskDelay(pdMS_TO_TICKS(200));

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = CONFIG_APP_SD_MAX_FREQ_KHZ;
    host.flags = SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_DEINIT_ARG;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = GPIO_NUM_4;
    slot.cmd = GPIO_NUM_5;
    slot.d0 = GPIO_NUM_6;
    slot.d1 = GPIO_NUM_7;
    slot.d2 = GPIO_NUM_15;
    slot.d3 = GPIO_NUM_16;
    slot.cd = GPIO_NUM_NC;
    slot.wp = GPIO_NUM_NC;
    slot.width = 4;
    slot.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    const esp_vfs_fat_mount_config_t mount_cfg = {
        .format_if_mount_failed = SD_FORMAT_IF_MOUNT_FAILED,
        .max_files = 4,
        .allocation_unit_size = 16U * 1024U,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };

    ESP_LOGI(TAG, "mounting SDMMC 4-bit clk=4 cmd=5 d0=6 d1=7 d2=15 d3=16, %d kHz, CD raw=%d",
             CONFIG_APP_SD_MAX_FREQ_KHZ, card_detect);

    const esp_err_t err = esp_vfs_fat_sdmmc_mount(
        SD_MOUNT_PATH, &host, &slot, &mount_cfg, &s_card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mount failed: %s (card CD raw=%d)", esp_err_to_name(err), card_detect);
        if (s_card != NULL) {
            (void)esp_vfs_fat_sdcard_unmount(SD_MOUNT_PATH, s_card);
            s_card = NULL;
        }
        (void)sdmmc_host_deinit();
        (void)board_io_set_sd_power(false);
        /* Low = a card is seated; a seated but unmountable card is an error. */
        s_fault = card_detect == 0;
        portENTER_CRITICAL(&s_mux);
        s_stats.card_present = s_card_present;
        s_stats.mount_retries++;
        s_stats.last_error = (uint32_t)err;
        s_stats.card_detect_level = card_detect;
        portEXIT_CRITICAL(&s_mux);
        fs_unlock();
        return err;
    }

    s_mounted = true;
    s_fault = false;
    const uint32_t card_mb = (uint32_t)(s_card->csd.capacity / 2048U);
    s_config.quota_percent = 70U;
    s_config.segment_minutes = 1U;
    s_config.quota_override_bytes = 0U;

    if (!read_config()) {
        write_config();
    }
    update_quota();
    ESP_LOGI(TAG, "mount raw OK, card=%u MB; fast boot (repair deferred)",
             (unsigned)card_mb);
    /* Do not walk every historical WCN file on every boot. A full 14 GB card
     * can make this take minutes, during which the writer never opens a new
     * file and the SD LED appears dead. Only the newly opened file needs a
     * clean header; old files remain readable and can be repaired explicitly
     * from the maintenance path/tests. */
    ESP_LOGI(TAG, "mount repair skipped; scanning data");
    scan_data_bytes();
    ESP_LOGI(TAG, "mount scan done; enforcing quota");
    (void)enforce_quota(0);
    ESP_LOGI(TAG, "mount quota done");

    portENTER_CRITICAL(&s_mux);
    s_stats.card_mb = card_mb;
    s_stats.card_detect_level = card_detect;
    s_stats.card_present = true;
    s_stats.data_bytes = s_data_bytes;
    s_stats.last_error = ESP_OK;
    portEXIT_CRITICAL(&s_mux);

    ESP_LOGI(TAG, "mounted, card=%u MB, quota=%u%% (%" PRIu64 " bytes), segment=%u min",
             (unsigned)card_mb, (unsigned)s_config.quota_percent,
             s_config.quota_bytes, (unsigned)s_config.segment_minutes);
    fs_unlock();
    return ESP_OK;
}

static void log_stats(void)
{
    portENTER_CRITICAL(&s_mux);
    const sd_logger_stats_t snapshot = s_stats;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG,
             "mounted=%d present=%d time=%d fault=%d card=%uMB quota=%" PRIu64
             " used=%" PRIu64 " file=%s recv=%" PRIu64 " written=%" PRIu64
             " drop=%" PRIu64 " pending=%u free=%u err=%u retries=%u sync=%u",
             s_mounted ? 1 : 0,
             s_card_present ? 1 : 0,
             system_time_valid() ? 1 : 0,
             s_fault ? 1 : 0,
             (unsigned)snapshot.card_mb,
             snapshot.quota_bytes,
             s_data_bytes,
             snapshot.current_file[0] != '\0' ? snapshot.current_file : "-",
             snapshot.records_received,
             snapshot.records_written,
             snapshot.records_dropped,
             (unsigned)uxQueueMessagesWaiting(s_full_q),
             (unsigned)uxQueueMessagesWaiting(s_free_q),
             (unsigned)snapshot.write_errors,
             (unsigned)snapshot.mount_retries,
             (unsigned)snapshot.sync_count);
}

static void card_detect_poll(int64_t now_us)
{
    const bool raw_present = board_io_get_card_detect_level() == 0;
    if (raw_present != s_card_candidate) {
        s_card_candidate = raw_present;
        s_card_candidate_since_us = now_us;
        return;
    }
    if (raw_present == s_card_present) {
        return;
    }
    if (now_us - s_card_candidate_since_us < SD_CARD_DEBOUNCE_US) {
        return;
    }

    const bool removed = s_card_present && !raw_present;
    s_card_present = raw_present;
    portENTER_CRITICAL(&s_mux);
    s_stats.card_present = s_card_present;
    s_stats.card_detect_level = raw_present ? 0 : 1;
    portEXIT_CRITICAL(&s_mux);

    if (removed) {
        ESP_LOGW(TAG, "card removed (CD high)");
        if (s_mounted) {
            unmount_sd(true);
        }
        s_fault = false;
        s_last_mount_attempt_us = 0;
    } else {
        ESP_LOGI(TAG, "card inserted (CD low)");
        s_fault = false;
        s_last_mount_attempt_us = 0;
    }
}

static void sd_writer_task(void *arg)
{
    (void)arg;
    for (;;) {
        const int64_t now_us = esp_timer_get_time();
        card_detect_poll(now_us);

        if (!s_mounted) {
            if (!s_card_present) {
                vTaskDelay(pdMS_TO_TICKS(100));
                if (now_us - s_last_stats_log_us >= SD_STATS_LOG_US) {
                    s_last_stats_log_us = now_us;
                    log_stats();
                }
                continue;
            }
            if (s_last_mount_attempt_us == 0 ||
                now_us - s_last_mount_attempt_us >= SD_MOUNT_RETRY_US) {
                s_last_mount_attempt_us = now_us;
                (void)try_mount();
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            if (now_us - s_last_stats_log_us >= SD_STATS_LOG_US) {
                s_last_stats_log_us = now_us;
                log_stats();
            }
            continue;
        }

        uint16_t index = 0U;
        if (xQueueReceive(s_full_q, &index, pdMS_TO_TICKS(100)) == pdTRUE) {
            (void)write_block(index);
            return_block(index);
            continue;
        }

        if (s_file != NULL && now_us - s_last_sync_us >= SD_SYNC_US) {
            if (fs_lock(500)) {
                if (sync_file() == 0) {
                    s_last_sync_us = now_us;
                    portENTER_CRITICAL(&s_mux);
                    s_stats.sync_count++;
                    portEXIT_CRITICAL(&s_mux);
                } else {
                    fs_unlock();
                    handle_io_error(ESP_FAIL);
                    continue;
                }
                fs_unlock();
            }
        }
        if (s_file != NULL && now_us - s_last_write_us > 2000000LL) {
            if (fs_lock(500)) {
                close_file(true);
                s_rotate_requested = false;
                fs_unlock();
                ESP_LOGI(TAG, "idle close current file");
            }
        }
        if (now_us - s_last_stats_log_us >= SD_STATS_LOG_US) {
            s_last_stats_log_us = now_us;
            log_stats();
        }
    }
}

esp_err_t sd_logger_start(void)
{
#if !CONFIG_APP_SD_LOG_ENABLE
    ESP_LOGI(TAG, "SD logger disabled by config");
    return ESP_OK;
#else
    if (s_started) {
        return ESP_OK;
    }

    setenv("TZ", "CST-8", 1);
    tzset();
    s_boot_id = (uint16_t)esp_random();

    const size_t pool_bytes = (size_t)SD_BLOCK_COUNT * SD_BLOCK_BYTES;
    s_pool = heap_caps_malloc(pool_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_pool == NULL) {
        ESP_LOGE(TAG, "no PSRAM for %u-byte SD pool", (unsigned)pool_bytes);
        return ESP_ERR_NO_MEM;
    }
    memset(s_pool, 0, pool_bytes);

    s_free_q = xQueueCreate(SD_BLOCK_COUNT, sizeof(uint16_t));
    s_full_q = xQueueCreate(SD_BLOCK_COUNT, sizeof(uint16_t));
    s_fs_mutex = xSemaphoreCreateRecursiveMutex();
    if (s_free_q == NULL || s_full_q == NULL || s_fs_mutex == NULL) {
        ESP_LOGE(TAG, "failed to create SD queues/mutex");
        free(s_pool);
        s_pool = NULL;
        if (s_free_q != NULL) {
            vQueueDelete(s_free_q);
            s_free_q = NULL;
        }
        if (s_full_q != NULL) {
            vQueueDelete(s_full_q);
            s_full_q = NULL;
        }
        if (s_fs_mutex != NULL) {
            vSemaphoreDelete(s_fs_mutex);
            s_fs_mutex = NULL;
        }
        return ESP_ERR_NO_MEM;
    }

    for (uint16_t i = 0U; i < SD_BLOCK_COUNT; ++i) {
        s_blocks[i].used = 0U;
        (void)xQueueSend(s_free_q, &i, 0);
    }

    s_config.quota_percent = 70U;
    s_config.segment_minutes = 1U;
    s_last_push_us = esp_timer_get_time();
    s_last_enqueue_us = s_last_push_us;
    s_last_sync_us = s_last_push_us;
    s_last_stats_log_us = s_last_push_us;
    s_last_mount_attempt_us = 0;
    s_card_present = board_io_get_card_detect_level() == 0;
    s_card_candidate = s_card_present;
    s_card_candidate_since_us = s_last_push_us;
    s_stats.card_present = s_card_present;
    s_stats.card_detect_level = board_io_get_card_detect_level();
    if (!s_card_present) {
        (void)board_io_set_sd_power(false);
    }
    s_started = true;

    const BaseType_t created = xTaskCreatePinnedToCore(
        sd_writer_task, "sd_writer", 8192, NULL, 4, NULL, 1);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "failed to create sd_writer");
        s_started = false;
        free(s_pool);
        s_pool = NULL;
        vQueueDelete(s_free_q);
        vQueueDelete(s_full_q);
        vSemaphoreDelete(s_fs_mutex);
        s_free_q = NULL;
        s_full_q = NULL;
        s_fs_mutex = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "SD logger ready: pool=%u KiB, block=%u KiB, blocks=%u",
             (unsigned)(pool_bytes / 1024U),
             (unsigned)(SD_BLOCK_BYTES / 1024U),
             (unsigned)SD_BLOCK_COUNT);
    return ESP_OK;
#endif
}

void sd_logger_push(const uint8_t record[24])
{
    if (!s_started || record == NULL) {
        return;
    }

    portENTER_CRITICAL(&s_mux);
    s_stats.records_received++;
    portEXIT_CRITICAL(&s_mux);

    if (s_current < 0) {
        uint16_t index = 0U;
        if (!take_free_block(&index)) {
            update_drop(1U);
            return;
        }
        s_current = (int)index;
        s_blocks[index].used = 0U;
    }

    sd_block_t *block = &s_blocks[s_current];
    if (block->used + 24U > SD_BLOCK_BYTES) {
        enqueue_current();
        uint16_t index = 0U;
        if (!take_free_block(&index)) {
            update_drop(1U);
            return;
        }
        s_current = (int)index;
        block = &s_blocks[index];
        block->used = 0U;
    }

    memcpy(block_data((uint16_t)s_current) + block->used, record, 24U);
    block->used += 24U;
    s_last_push_us = esp_timer_get_time();

    if (block->used + 24U > SD_BLOCK_BYTES ||
        s_last_push_us - s_last_enqueue_us >= SD_FLUSH_US) {
        enqueue_current();
    }
}

void sd_logger_flush_if_due(void)
{
    if (!s_started || s_current < 0) {
        return;
    }
    if (esp_timer_get_time() - s_last_push_us >= SD_FLUSH_US) {
        enqueue_current();
    }
}

bool sd_logger_backpressure(void)
{
    if (!s_started || s_full_q == NULL) {
        return false;
    }
    return uxQueueMessagesWaiting(s_full_q) > (UBaseType_t)(SD_BLOCK_COUNT * 3U / 4U);
}

void sd_logger_get_stats(sd_logger_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    *stats = s_stats;
    portEXIT_CRITICAL(&s_mux);
    stats->mounted = s_mounted;
    stats->fault = s_fault;
    stats->card_present = s_card_present;
    stats->time_valid = system_time_valid();
    stats->read_active = now - s_last_read_us < 500000;
    stats->write_active = now - s_last_write_us < 300000;
    stats->card_detect_level = board_io_get_card_detect_level();
    stats->data_bytes = s_data_bytes;
    stats->quota_bytes = s_config.quota_bytes;
    stats->quota_percent = s_config.quota_percent;
    stats->segment_minutes = s_config.segment_minutes;
    if (s_current_path[0] != '\0') {
        copy_str(stats->current_file, sizeof(stats->current_file), s_current_path);
    }
    stats->blocks_pending = s_full_q != NULL ? (uint32_t)uxQueueMessagesWaiting(s_full_q) : 0U;
    stats->blocks_free = s_free_q != NULL ? (uint32_t)uxQueueMessagesWaiting(s_free_q) : 0U;
}

static int compare_file_desc(const void *a, const void *b)
{
    const sd_file_info_t *left = (const sd_file_info_t *)a;
    const sd_file_info_t *right = (const sd_file_info_t *)b;
    return strcmp(right->name, left->name);
}

int sd_logger_list_files(sd_file_info_t *files, int max_files)
{
    if (files == NULL || max_files <= 0 || !s_mounted || !fs_lock(1000)) {
        return 0;
    }

    int count = 0;
    DIR *root = opendir(SD_MOUNT_PATH);
    if (root == NULL) {
        fs_unlock();
        return 0;
    }

    struct dirent *entry;
    while ((entry = readdir(root)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char path[SD_PATH_MAX];
        join_path(path, sizeof(path), SD_MOUNT_PATH, entry->d_name);
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        if (S_ISREG(st.st_mode) && is_log_name(entry->d_name) && count < max_files) {
            sd_file_info_t *info = &files[count++];
            memset(info, 0, sizeof(*info));
            copy_str(info->name, sizeof(info->name), entry->d_name);
            info->size = (uint64_t)st.st_size;
            info->records = file_record_count(path, info->size);
            info->active = strcmp(entry->d_name, s_current_path) == 0;
            info->time_valid = false;
        } else if (S_ISDIR(st.st_mode) && valid_folder_name(entry->d_name)) {
            DIR *sub = opendir(path);
            if (sub == NULL) {
                continue;
            }
            struct dirent *child;
            while ((child = readdir(sub)) != NULL && count < max_files) {
                if (!is_log_name(child->d_name)) {
                    continue;
                }
                char child_path[SD_PATH_MAX];
                join_path(child_path, sizeof(child_path), path, child->d_name);
                struct stat child_st;
                if (stat(child_path, &child_st) != 0 || !S_ISREG(child_st.st_mode)) {
                    continue;
                }
                sd_file_info_t *info = &files[count++];
                memset(info, 0, sizeof(*info));
                join_path(info->name, sizeof(info->name), entry->d_name, child->d_name);
                copy_str(info->folder, sizeof(info->folder), entry->d_name);
                info->size = (uint64_t)child_st.st_size;
                info->records = file_record_count(child_path, info->size);
                info->active = strcmp(info->name, s_current_path) == 0;
                info->time_valid = strncmp(entry->d_name, "BOOT_", 5) != 0;
            }
            closedir(sub);
        }
    }
    closedir(root);
    fs_unlock();

    qsort(files, (size_t)count, sizeof(files[0]), compare_file_desc);
    return count;
}

static int compare_folder_desc(const void *a, const void *b)
{
    const sd_folder_info_t *left = (const sd_folder_info_t *)a;
    const sd_folder_info_t *right = (const sd_folder_info_t *)b;
    return strcmp(right->name, left->name);
}

int sd_logger_list_folders(sd_folder_info_t *folders, int max_folders)
{
    if (folders == NULL || max_folders <= 0 || !s_mounted || !fs_lock(1000)) {
        return 0;
    }

    int count = 0;
    uint32_t root_files = 0U;
    uint64_t root_bytes = 0U;
    DIR *root = opendir(SD_MOUNT_PATH);
    if (root == NULL) {
        fs_unlock();
        return 0;
    }

    struct dirent *entry;
    while ((entry = readdir(root)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char path[SD_PATH_MAX];
        join_path(path, sizeof(path), SD_MOUNT_PATH, entry->d_name);
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        if (S_ISREG(st.st_mode) && is_log_name(entry->d_name)) {
            root_files++;
            root_bytes += (uint64_t)st.st_size;
        } else if (S_ISDIR(st.st_mode) && valid_folder_name(entry->d_name) &&
                   count < max_folders) {
            uint32_t files = 0U;
            uint64_t bytes = 0U;
            DIR *sub = opendir(path);
            if (sub == NULL) {
                continue;
            }
            struct dirent *child;
            while ((child = readdir(sub)) != NULL) {
                if (!is_log_name(child->d_name)) {
                    continue;
                }
                char child_path[SD_PATH_MAX];
                join_path(child_path, sizeof(child_path), path, child->d_name);
                struct stat child_st;
                if (stat(child_path, &child_st) == 0 && S_ISREG(child_st.st_mode)) {
                    files++;
                    bytes += (uint64_t)child_st.st_size;
                }
            }
            closedir(sub);
            if (files != 0U) {
                sd_folder_info_t *info = &folders[count++];
                memset(info, 0, sizeof(*info));
                copy_str(info->name, sizeof(info->name), entry->d_name);
                info->files = files;
                info->bytes = bytes;
                info->time_valid = strncmp(entry->d_name, "BOOT_", 5) != 0;
            }
        }
    }
    closedir(root);

    if (root_files != 0U && count < max_folders) {
        sd_folder_info_t *info = &folders[count++];
        memset(info, 0, sizeof(*info));
        info->name[0] = '\0';
        info->files = root_files;
        info->bytes = root_bytes;
        info->time_valid = false;
    }
    fs_unlock();

    qsort(folders, (size_t)count, sizeof(folders[0]), compare_folder_desc);
    return count;
}

int sd_logger_list_files_in_folder(const char *folder, sd_file_info_t *files, int max_files)
{
    if (files == NULL || max_files <= 0 || !s_mounted || !fs_lock(1000)) {
        return 0;
    }
    if (folder != NULL && folder[0] != '\0' && !valid_folder_name(folder)) {
        fs_unlock();
        return 0;
    }

    const bool root_folder = folder == NULL || folder[0] == '\0';
    char path[SD_PATH_MAX];
    if (root_folder) {
        copy_str(path, sizeof(path), SD_MOUNT_PATH);
    } else {
        join_path(path, sizeof(path), SD_MOUNT_PATH, folder);
    }

    DIR *dir = opendir(path);
    if (dir == NULL) {
        fs_unlock();
        return 0;
    }

    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && count < max_files) {
        if (!is_log_name(entry->d_name)) {
            continue;
        }
        char child_path[SD_PATH_MAX];
        join_path(child_path, sizeof(child_path), path, entry->d_name);
        struct stat st;
        if (stat(child_path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        sd_file_info_t *info = &files[count++];
        memset(info, 0, sizeof(*info));
        if (root_folder) {
            copy_str(info->name, sizeof(info->name), entry->d_name);
        } else {
            join_path(info->name, sizeof(info->name), folder, entry->d_name);
            copy_str(info->folder, sizeof(info->folder), folder);
        }
        info->size = (uint64_t)st.st_size;
        info->records = file_record_count(child_path, info->size);
        info->active = strcmp(info->name, s_current_path) == 0;
        info->time_valid = !root_folder && strncmp(folder, "BOOT_", 5) != 0;
    }
    closedir(dir);
    fs_unlock();

    qsort(files, (size_t)count, sizeof(files[0]), compare_file_desc);
    return count;
}

bool sd_logger_is_active_file(const char *name)
{
    return name != NULL && strcmp(name, s_current_path) == 0;
}

esp_err_t sd_logger_delete_file(const char *name)
{
    if (!valid_relative_name(name) || !s_mounted || s_readers != 0U) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sd_logger_is_active_file(name)) {
        return ESP_ERR_INVALID_STATE;
    }

    if (!fs_lock(1000)) {
        return ESP_ERR_TIMEOUT;
    }

    char absolute[SD_PATH_MAX];
    make_abs_path(name, absolute, sizeof(absolute));
    struct stat st;
    if (stat(absolute, &st) != 0) {
        fs_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    if (unlink(absolute) != 0) {
        fs_unlock();
        return ESP_FAIL;
    }
    if (s_data_bytes >= (uint64_t)st.st_size) {
        s_data_bytes -= (uint64_t)st.st_size;
    } else {
        s_data_bytes = 0U;
    }
    portENTER_CRITICAL(&s_mux);
    s_stats.data_bytes = s_data_bytes;
    portEXIT_CRITICAL(&s_mux);
    remove_empty_folder(name);
    fs_unlock();
    ESP_LOGI(TAG, "web deleted %s (%ld bytes)", name, (long)st.st_size);
    return ESP_OK;
}

sd_reader_t *sd_logger_open_reader(const char *name, uint64_t *size)
{
    if (!valid_relative_name(name) || !s_mounted || !fs_lock(1000)) {
        return NULL;
    }
    char absolute[SD_PATH_MAX];
    make_abs_path(name, absolute, sizeof(absolute));
    FILE *file = fopen(absolute, "rb");
    if (file == NULL) {
        fs_unlock();
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        fs_unlock();
        return NULL;
    }
    const long end = ftell(file);
    rewind(file);

    sd_reader_t *reader = calloc(1, sizeof(*reader));
    if (reader == NULL) {
        fclose(file);
        fs_unlock();
        return NULL;
    }
    reader->file = file;
    reader->size = end > 0 ? (uint64_t)end : 0U;
    copy_str(reader->name, sizeof(reader->name), name);
    s_readers++;
    fs_unlock();
    sd_logger_note_read();
    if (size != NULL) {
        *size = reader->size;
    }
    return reader;
}

size_t sd_logger_read_reader(sd_reader_t *reader, uint8_t *buffer, size_t length)
{
    if (reader == NULL || buffer == NULL || length == 0U || !fs_lock(1000)) {
        return 0U;
    }
    const size_t read = fread(buffer, 1U, length, reader->file);
    fs_unlock();
    if (read != 0U) {
        sd_logger_note_read();
    }
    return read;
}

void sd_logger_close_reader(sd_reader_t *reader)
{
    if (reader == NULL) {
        return;
    }
    if (fs_lock(1000)) {
        if (reader->file != NULL) {
            (void)fclose(reader->file);
        }
        if (s_readers != 0U) {
            s_readers--;
        }
        fs_unlock();
    }
    free(reader);
}

esp_err_t sd_logger_preview_file(const char *name, uint32_t offset, uint32_t count,
                                 uint8_t *out, size_t out_capacity,
                                 size_t *out_length, uint32_t *total_records)
{
    if (!valid_relative_name(name) || out == NULL || out_length == NULL ||
        total_records == NULL || !s_mounted) {
        return ESP_ERR_INVALID_ARG;
    }
    uint64_t size = 0U;
    sd_reader_t *reader = sd_logger_open_reader(name, &size);
    if (reader == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    char absolute[SD_PATH_MAX];
    make_abs_path(name, absolute, sizeof(absolute));
    const uint32_t total = file_record_count(absolute, size);
    if (offset > total) {
        sd_logger_close_reader(reader);
        return ESP_ERR_INVALID_ARG;
    }
    const uint32_t available = total - offset;
    if (count > available) {
        count = available;
    }
    if (count > 200U) {
        count = 200U;
    }
    const size_t bytes = (size_t)count * 24U;
    if (bytes > out_capacity) {
        sd_logger_close_reader(reader);
        return ESP_ERR_INVALID_SIZE;
    }

    if (!fs_lock(1000)) {
        sd_logger_close_reader(reader);
        return ESP_ERR_TIMEOUT;
    }
    const long position = (long)(sizeof(sd_file_header_t) + (uint64_t)offset * 24ULL);
    const bool seek_ok = fseek(reader->file, position, SEEK_SET) == 0;
    const size_t read = seek_ok ? fread(out, 1U, bytes, reader->file) : 0U;
    fs_unlock();
    sd_logger_close_reader(reader);
    sd_logger_note_read();
    *out_length = read;
    *total_records = total;
    return read == bytes ? ESP_OK : ESP_FAIL;
}

void sd_logger_set_time(time_t epoch)
{
    if (!time_valid(epoch)) {
        return;
    }
    struct timeval tv = {
        .tv_sec = epoch,
        .tv_usec = 0,
    };
    if (settimeofday(&tv, NULL) == 0) {
        s_rotate_requested = true;
        ESP_LOGI(TAG, "time set to %lld (new files use local time)", (long long)epoch);
    }
}

bool sd_logger_has_fault(void)
{
    return s_fault;
}

void sd_logger_note_read(void)
{
    s_last_read_us = esp_timer_get_time();
}
