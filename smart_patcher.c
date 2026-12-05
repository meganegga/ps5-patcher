#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dirent.h>
#include <sys/stat.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <direct.h>
  #pragma comment(lib, "ws2_32.lib")
  #define mkdir_p(p) _mkdir(p)
  #define close_sock closesocket
#else
  #include <unistd.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #define mkdir_p(p) mkdir(p, 0777)
  #define close_sock close
#endif

#define PORT 8090
#define MAX_MATCHES 8192
#define MAX_FILES 512
#define MAX_CHEATS 128
#define APP_TITLE_ID "PPSA99890"
#define APP_DIR "/data/PS5SaveStudio"
#define CHEATS_DB_PATH "/data/PS5SaveStudio/cheats.db"

typedef struct {
    long offset;
    int width;     /* 4 или 8 байт */
    int endian;    /* 0 = LE, 1 = BE */
    int mult;      /* 1 или 100 */
    int is_float;  /* 0 = int, 1 = float/double */
    uint64_t last_raw;
} MatchEntry;

typedef struct {
    char path[512];
    char game_name[128];
    char title_id[16];
    long size;
} SaveItem;

typedef struct {
    char title_id[16];
    char label[64];
    long offset;
    int width;
    int endian;
    int mult;
    int is_float;
} SavedCheat;

typedef struct {
    int type;
    int req_id;
    int priority;
    int msg_id;
    int target_id;
    int user_id;
    int unk1;
    int unk2;
    int app_id;
    int error_num;
    int unk3;
    char use_icon_image_uri;
    char message[1024];
    char uri[1024];
    char unkstr[1024];
} OrbisNotificationRequest;

#ifndef _WIN32
extern int sceKernelSendNotificationRequest(int device, OrbisNotificationRequest *req, size_t size, int blocking) __attribute__((weak));
extern int sceAppInstUtilInitialize(void) __attribute__((weak));
extern int sceAppInstUtilAppInstallTitleDir(const char *title_id, const char *install_path, void *arg) __attribute__((weak));
#endif

static MatchEntry matches[MAX_MATCHES];
static int match_count = 0;
static char active_file[512] = {0};
static char active_tid[16] = "UNKNOWN";
static SaveItem found_saves[MAX_FILES];
static int found_count = 0;
static SavedCheat cheats[MAX_CHEATS];
static int cheat_count = 0;

/* Настройки */
static int cfg_auto_backup = 1;
static int cfg_bit_mode = 0;   /* 0 = 32+64, 1 = 32, 2 = 64 */
static int cfg_notify = 1;
static int cfg_cents = 1;
static int cfg_float_mode = 1;
static char cfg_custom_dir[256] = "./test_saves";

static void send_str(int client, const char *s) {
    if (s) send(client, s, (int)strlen(s), 0);
}

static void ps5_notify(const char *text) {
#ifndef _WIN32
    if (!cfg_notify || !sceKernelSendNotificationRequest) return;
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof(req));
    req.type = 0;
    req.use_icon_image_uri = 1;
    strncpy(req.message, text, sizeof(req.message) - 1);
    strncpy(req.uri, "cxml://psnotification/tex_icon_system", sizeof(req.uri) - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
#else
    printf("[PS5 NOTIFY] %s\n", text);
#endif
}
static int copy_binary_file(const char *src_path, const char *dst_path) {
    FILE *src = fopen(src_path, "rb");
    if (!src) return 0;
    FILE *dst = fopen(dst_path, "wb");
    if (!dst) { fclose(src); return 0; }
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), src)) > 0) {
        if (fwrite(buf, 1, n, dst) != n) { fclose(src); fclose(dst); return 0; }
    }
    fclose(src);
    fclose(dst);
    return 1;
}

/* Генерация валидной 1x1 PNG-иконки (синий неон) для sce_sys/icon0.png */
static void write_default_icon_png(const char *path) {
    static const unsigned char png_data[] = {
        0x89,0x50,0x4E,0x47,0x0D,0x0A,0x1A,0x0A,0x00,0x00,0x00,0x0D,0x49,0x48,0x44,0x52,
        0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x08,0x02,0x00,0x00,0x00,0x90,0x77,0x53,
        0xDE,0x00,0x00,0x00,0x0C,0x49,0x44,0x41,0x54,0x08,0xD7,0x63,0x60,0x98,0xF8,0x0F,
        0x00,0x01,0x04,0x01,0x00,0x18,0xDD,0x8D,0xB0,0x00,0x00,0x00,0x00,0x49,0x45,0x4E,
        0x44,0xAE,0x42,0x60,0x82
    };
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(png_data, 1, sizeof(png_data), f);
        fclose(f);
    }
}

/* Установка плитки на главный экран PS5 без внешнего PKG */
static void register_home_screen_app(void) {
#ifndef _WIN32
    mkdir_p(APP_DIR);
    mkdir_p(APP_DIR "/sce_sys");

    /* Копируем валидный системный eboot.bin веб-оболочки PS5, чтобы система приняла установку */
    const char *sys_eb[] = {
        "/system_ex/app/NPXS40086/eboot.bin",
        "/system_ex/app/NPXS40015/eboot.bin",
        "/system_ex/app/NPXS40003/eboot.bin",
        "/system_ex/app/NPXS40000/eboot.bin"
    };
    int copied = 0;
    for (int i = 0; i < 4; i++) {
        if (copy_binary_file(sys_eb[i], APP_DIR "/eboot.bin")) {
            copied = 1;
            break;
        }
    }
    if (!copied) {
        unsigned char elf_stub[64] = {
            0x7F,'E','L','F',2,1,1,9,0,0,0,0,0,0,0,0,
            2,0,0x3E,0,1,0,0,0,0,0,0,0,0,0,0,0,
            0x40,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
            0,0,0,0,0x40,0,0x38,0,0,0,0x40,0,0,0,0,0
        };
        FILE *fe = fopen(APP_DIR "/eboot.bin", "wb");
        if (fe) { fwrite(elf_stub, 1, sizeof(elf_stub), fe); fclose(fe); }
    }

    write_default_icon_png(APP_DIR "/sce_sys/icon0.png");

    FILE *fp = fopen(APP_DIR "/sce_sys/param.json", "wb");
    if (fp) {
        const char *param =
            "{\n"
            "  \"applicationCategoryType\": 0,\n"
            "  \"attribute\": 0,\n"
            "  \"attribute2\": 0,\n"
            "  \"attribute3\": 0,\n"
            "  \"contentBadgeType\": 0,\n"
            "  \"contentId\": \"IV0000-" APP_TITLE_ID "_00-SAVESTUDIO000001\",\n"
            "  \"contentVersion\": \"01.000.000\",\n"
            "  \"downloadDataSize\": 0,\n"
            "  \"localizedParameters\": {\n"
            "    \"defaultLanguage\": \"ru-RU\",\n"
            "    \"ru-RU\": { \"titleName\": \"PS5 Save Studio Ultimate\" },\n"
            "    \"en-US\": { \"titleName\": \"PS5 Save Studio Ultimate\" }\n"
            "  },\n"
            "  \"masterVersion\": \"01.00\",\n"
            "  \"titleId\": \"" APP_TITLE_ID "\",\n"
            "  \"versionFileUri\": \"\"\n"
            "}\n";
        fwrite(param, 1, strlen(param), fp);
        fclose(fp);
    }

    FILE *fh = fopen(APP_DIR "/index.html", "wb");
    if (fh) {
        const char *idx =
            "<!DOCTYPE html><html><head><meta charset='utf-8'>"
            "<meta http-equiv='refresh' content='0;url=http://127.0.0'>"
            "</head><body style='background:#040711;color:#00d4ff'>Loading...</body></html>";
        fwrite(idx, 1, strlen(idx), fh);
        fclose(fh);
    }

    if (sceAppInstUtilInitialize) sceAppInstUtilInitialize();
    if (sceAppInstUtilAppInstallTitleDir) {
        int res = sceAppInstUtilAppInstallTitleDir(APP_TITLE_ID, APP_DIR, NULL);
        char msg[160];
        if (res == 0) {
            snprintf(msg, sizeof(msg), "PS5 Save Studio Ultimate: Плитка установлена на главный экран!");
        } else {
            snprintf(msg, sizeof(msg), "Save Studio активен (код регистрации 0x%X). Откройте 127.0.0.1:8090", res);
        }
        ps5_notify(msg);
    } else {
        ps5_notify("PS5 Save Studio Ultimate запущен на 127.0.0.1:8090");
    }
#else
    mkdir_p("test_saves");
#endif
}
/* Извлечение названия игры из PS5 param.json или бинарного PS4 param.sfo */
static void resolve_game_title(const char *full_path, char *out_name, char *out_tid, size_t max_len) {
    const char *ppsa = strstr(full_path, "PPSA");
    if (!ppsa) ppsa = strstr(full_path, "CUSA");
    if (!ppsa) {
        strncpy(out_tid, "LOCAL", 15);
        strncpy(out_name, "Локальный / Тестовый файл", max_len - 1);
        return;
    }

    char tid[16] = {0};
    strncpy(tid, ppsa, 9);
    strncpy(out_tid, tid, 15);

    /* 1. Попытка чтения PS5 param.json */
    char meta_path[256];
    snprintf(meta_path, sizeof(meta_path), "/user/appmeta/%s/param.json", tid);
    FILE *f = fopen(meta_path, "rb");
    if (!f) {
        snprintf(meta_path, sizeof(meta_path), "/system_data/priv/appmeta/%s/param.json", tid);
        f = fopen(meta_path, "rb");
    }
    if (f) {
        char buf[4096] = {0};
        fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        char *t = strstr(buf, "\"titleName\"");
        if (t) {
            char *q1 = strchr(t + 11, '"');
            if (q1) {
                char *q2 = strchr(q1 + 1, '"');
                if (q2 && (size_t)(q2 - q1 - 1) < max_len - 18) {
                    char title[96] = {0};
                    strncpy(title, q1 + 1, q2 - q1 - 1);
                    snprintf(out_name, max_len, "%s [%s]", title, tid);
                    return;
                }
            }
        }
    }

    /* 2. Попытка чтения бинарного PS4 param.sfo */
    snprintf(meta_path, sizeof(meta_path), "/user/appmeta/%s/param.sfo", tid);
    f = fopen(meta_path, "rb");
    if (f) {
        uint8_t sfo[4096] = {0};
        size_t n = fread(sfo, 1, sizeof(sfo) - 1, f);
        fclose(f);
        if (n > 32 && sfo[0] == 0x00 && sfo[1] == 'P' && sfo[2] == 'S' && sfo[3] == 'F') {
            uint32_t key_off = *(uint32_t *)(sfo + 8);
            uint32_t val_off = *(uint32_t *)(sfo + 12);
            uint32_t count   = *(uint32_t *)(sfo + 16);
            for (uint32_t i = 0; i < count && (20 + i * 16 + 16) < n; i++) {
                uint16_t k_rel = *(uint16_t *)(sfo + 20 + i * 16);
                uint32_t v_rel = *(uint32_t *)(sfo + 20 + i * 16 + 12);
                if (key_off + k_rel < n && val_off + v_rel < n) {
                    if (strcmp((char *)(sfo + key_off + k_rel), "TITLE") == 0) {
                        snprintf(out_name, max_len, "%.80s [%s]", (char *)(sfo + val_off + v_rel), tid);
                        return;
                    }
                }
            }
        }
    }

    snprintf(out_name, max_len, "Игра %s", tid);
}

static void scan_dir_recursive(const char *base_path, int depth) {
    if (!base_path[0] || depth > 5 || found_count >= MAX_FILES) return;
    DIR *d = opendir(base_path);
    if (!d) return;

    struct dirent *dir;
    while ((dir = readdir(d)) != NULL && found_count < MAX_FILES) {
        if (dir->d_name[0] == '.') continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", base_path, dir->d_name);

        struct stat st;
        if (stat(full, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                scan_dir_recursive(full, depth + 1);
            } else if (S_ISREG(st.st_mode) && st.st_size >= 8 && st.st_size < 150 * 1024 * 1024) {
                if (!strstr(dir->d_name, ".bak") && !strstr(dir->d_name, "param.sfo") &&
                    !strstr(dir->d_name, "sce_") && !strstr(dir->d_name, "eboot.bin") &&
                    !strstr(dir->d_name, "cheats.db")) {
                    strncpy(found_saves[found_count].path, full, 511);
                    found_saves[found_count].size = (long)st.st_size;
                    resolve_game_title(full, found_saves[found_count].game_name,
                                       found_saves[found_count].title_id, sizeof(found_saves[found_count].game_name));
                    found_count++;
                }
            }
        }
    }
    closedir(d);
}

static void refresh_saves(void) {
    found_count = 0;
#ifndef _WIN32
    scan_dir_recursive("/mnt/pfs", 0);
    scan_dir_recursive("/mnt/sandbox/pfsmnt", 0);
    scan_dir_recursive("/user/home", 0);
    scan_dir_recursive("/data/saves", 0);
#endif
    scan_dir_recursive(cfg_custom_dir, 0);
}

static void load_cheats_db(void) {
    cheat_count = 0;
    FILE *f = fopen(CHEATS_DB_PATH, "rb");
    if (!f) f = fopen("cheats.db", "rb");
    if (!f) return;
    cheat_count = (int)fread(cheats, sizeof(SavedCheat), MAX_CHEATS, f);
    fclose(f);
}

static void save_cheats_db(void) {
    FILE *f = fopen(CHEATS_DB_PATH, "wb");
    if (!f) f = fopen("cheats.db", "wb");
    if (!f) return;
    fwrite(cheats, sizeof(SavedCheat), cheat_count, f);
    fclose(f);
}
static uint32_t swap32(uint32_t x) {
    return ((x >> 24) & 0xff) | ((x << 8) & 0xff0000) | ((x >> 8) & 0xff00) | ((x << 24) & 0xff000000);
}

static uint64_t swap64(uint64_t x) {
    return ((uint64_t)swap32((uint32_t)x) << 32) | swap32((uint32_t)(x >> 32));
}

static int backup_file(const char *path) {
    char bak[520];
    snprintf(bak, sizeof(bak), "%s.bak", path);
    FILE *src = fopen(path, "rb");
    if (!src) return 0;
    FILE *dst = fopen(bak, "wb");
    if (!dst) { fclose(src); return 0; }
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), src)) > 0) {
        if (fwrite(buf, 1, n, dst) != n) break;
    }
    fclose(src);
    fclose(dst);
    return 1;
}

static int restore_backup(const char *path) {
    if (!path[0]) return 0;
    char bak[520];
    snprintf(bak, sizeof(bak), "%s.bak", path);
    FILE *src = fopen(bak, "rb");
    if (!src) return 0;
    FILE *dst = fopen(path, "wb");
    if (!dst) { fclose(src); return 0; }
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), src)) > 0) {
        if (fwrite(buf, 1, n, dst) != n) break;
    }
    fclose(src);
    fclose(dst);
    return 1;
}

static void add_match(long off, int w, int end, int m, int flt, uint64_t raw) {
    if (match_count < MAX_MATCHES) {
        matches[match_count++] = (MatchEntry){off, w, end, m, flt, raw};
    }
}

static int scan_first(const char *path, double target_d) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 150 * 1024 * 1024) { fclose(f); return -1; }

    uint8_t *buf = malloc(size);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1, size, f) != (size_t)size) { free(buf); fclose(f); return -1; }
    fclose(f);

    match_count = 0;
    strncpy(active_file, path, sizeof(active_file) - 1);
    char dummy_name[128];
    resolve_game_title(path, dummy_name, active_tid, sizeof(dummy_name));

    uint64_t target = (uint64_t)target_d;

    for (long i = 0; i <= size - 4 && match_count < MAX_MATCHES; i++) {
        if (cfg_bit_mode == 0 || cfg_bit_mode == 1) {
            uint32_t v32;
            memcpy(&v32, buf + i, 4);
            if ((uint64_t)v32 == target) add_match(i, 4, 0, 1, 0, v32);
            if ((uint64_t)swap32(v32) == target) add_match(i, 4, 1, 1, 0, swap32(v32));
            if (cfg_cents && (uint64_t)v32 == target * 100) add_match(i, 4, 0, 100, 0, v32);
            if (cfg_float_mode) {
                float fl;
                memcpy(&fl, &v32, 4);
                if (fl > (float)target_d - 0.05f && fl < (float)target_d + 0.05f) {
                    add_match(i, 4, 0, 1, 1, v32);
                }
            }
        }
        if ((cfg_bit_mode == 0 || cfg_bit_mode == 2) && i <= size - 8) {
            uint64_t v64;
            memcpy(&v64, buf + i, 8);
            if (v64 == target) add_match(i, 8, 0, 1, 0, v64);
            if (swap64(v64) == target) add_match(i, 8, 1, 1, 0, swap64(v64));
            if (cfg_cents && v64 == target * 100) add_match(i, 8, 0, 100, 0, v64);
            if (cfg_float_mode) {
                double db;
                memcpy(&db, &v64, 8);
                if (db > target_d - 0.05 && db < target_d + 0.05) {
                    add_match(i, 8, 0, 1, 1, v64);
                }
            }
        }
    }
    free(buf);
    return match_count;
}

/* Неизвестный поиск (1 = увеличилось, 2 = уменьшилось, 3 = изменилось) */
static int scan_fuzzy_init(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 64 * 1024 * 1024) { fclose(f); return -1; }

    uint8_t *buf = malloc(size);
    if (!buf) { fclose(f); return -1; }
    fread(buf, 1, size, f);
    fclose(f);

    match_count = 0;
    strncpy(active_file, path, sizeof(active_file) - 1);
    char dummy_name[128];
    resolve_game_title(path, dummy_name, active_tid, sizeof(dummy_name));

    for (long i = 0; i <= size - 4 && match_count < MAX_MATCHES; i += 4) {
        uint32_t v32;
        memcpy(&v32, buf + i, 4);
        add_match(i, 4, 0, 1, 0, v32);
    }
    free(buf);
    return match_count;
}

static int scan_fuzzy_next(int cmp_mode) {
    if (!active_file[0] || match_count == 0) return 0;
    FILE *f = fopen(active_file, "rb");
    if (!f) return -1;
    int kept = 0;
    for (int i = 0; i < match_count; i++) {
        fseek(f, matches[i].offset, SEEK_SET);
        uint32_t v32 = 0;
        if (fread(&v32, 4, 1, f) == 1) {
            uint32_t prev = (uint32_t)matches[i].last_raw;
            int ok = 0;
            if (cmp_mode == 1 && v32 > prev) ok = 1;
            if (cmp_mode == 2 && v32 < prev) ok = 1;
            if (cmp_mode == 3 && v32 != prev) ok = 1;
            if (ok) {
                matches[i].last_raw = v32;
                matches[kept++] = matches[i];
            }
        }
    }
    fclose(f);
    match_count = kept;
    return match_count;
}

static int scan_next(double new_target_d) {
    if (!active_file[0] || match_count == 0) return 0;
    FILE *f = fopen(active_file, "rb");
    if (!f) return -1;
    int kept = 0;
    uint64_t new_target = (uint64_t)new_target_d;

    for (int i = 0; i < match_count; i++) {
        fseek(f, matches[i].offset, SEEK_SET);
        if (matches[i].is_float) {
            if (matches[i].width == 4) {
                float fl = 0;
                if (fread(&fl, 4, 1, f) == 1 && fl > (float)new_target_d - 0.05f && fl < (float)new_target_d + 0.05f) {
                    matches[kept++] = matches[i];
                }
            } else {
                double db = 0;
                if (fread(&db, 8, 1, f) == 1 && db > new_target_d - 0.05 && db < new_target_d + 0.05) {
                    matches[kept++] = matches[i];
                }
            }
            continue;
        }

        uint64_t goal = new_target * (uint64_t)matches[i].mult;
        if (matches[i].width == 4) {
            uint32_t v32 = 0;
            if (fread(&v32, 4, 1, f) == 1) {
                uint32_t cur = matches[i].endian ? swap32(v32) : v32;
                if ((uint64_t)cur == goal) matches[kept++] = matches[i];
            }
        } else {
            uint64_t v64 = 0;
            if (fread(&v64, 8, 1, f) == 1) {
                uint64_t cur = matches[i].endian ? swap64(v64) : v64;
                if (cur == goal) matches[kept++] = matches[i];
            }
        }
    }
    fclose(f);
    match_count = kept;
    return match_count;
}

static void write_single_entry(FILE *f, MatchEntry m, double new_val_d) {
    fseek(f, m.offset, SEEK_SET);
    if (m.is_float) {
        if (m.width == 4) {
            float fl = (float)new_val_d;
            fwrite(&fl, 4, 1, f);
        } else {
            fwrite(&new_val_d, 8, 1, f);
        }
        return;
    }
    uint64_t val = (uint64_t)new_val_d * (uint64_t)m.mult;
    if (m.width == 4) {
        uint32_t v32 = (uint32_t)val;
        if (m.endian) v32 = swap32(v32);
        fwrite(&v32, 4, 1, f);
    } else {
        if (m.endian) val = swap64(val);
        fwrite(&val, 8, 1, f);
    }
}

static int patch_matches(double new_val_d, int single_idx) {
    if (!active_file[0] || match_count == 0) return -1;
    if (cfg_auto_backup) backup_file(active_file);
    FILE *f = fopen(active_file, "r+b");
    if (!f) return -1;

    if (single_idx >= 0 && single_idx < match_count) {
        write_single_entry(f, matches[single_idx], new_val_d);
        fclose(f);
        ps5_notify("PS5 Save Studio Ultimate: Адрес успешно пропатчен!");
        return 1;
    }

    for (int i = 0; i < match_count; i++) {
        write_single_entry(f, matches[i], new_val_d);
    }
    fclose(f);
    ps5_notify("PS5 Save Studio Ultimate: Все найденные адреса пропатчены!");
    return match_count;
}
static void url_decode(char *dst, const char *src) {
    char a, b;
    while (*src) {
        if ((*src == '%') && ((a = src[1]) && (b = src[2]))) {
            a = (a >= 'a') ? a - 'a' + 10 : (a >= 'A') ? a - 'A' + 10 : a - '0';
            b = (b >= 'a') ? b - 'a' + 10 : (b >= 'A') ? b - 'A' + 10 : b - '0';
            *dst++ = 16 * a + b;
            src += 3;
        } else if (*src == '+') {
            *dst++ = ' ';
            src++;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';
}

static const char *HTML_HEAD =
"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n\r\n"
"<!DOCTYPE html><html lang='ru'><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>PS5 Save Studio Ultimate</title><style>"
":root{--bg:#03060e;--card:rgba(13,20,38,0.92);--accent:#0070f3;--glow:#00e5ff;--text:#f8fafc;--muted:#94a3b8}"
"*{box-sizing:border-box;margin:0;padding:0}"
"body{background:radial-gradient(circle at 50% -15%,#133175 0%,var(--bg) 72%);color:var(--text);font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;min-height:100vh;padding:24px 18px}"
".wrap{max-width:860px;margin:0 auto}"
".header{display:flex;align-items:center;justify-content:space-between;margin-bottom:18px;padding-bottom:14px;border-bottom:1px solid rgba(255,255,255,0.09)}"
".logo{font-size:25px;font-weight:900;letter-spacing:0.8px;background:linear-gradient(90deg,#fff,var(--glow));-webkit-background-clip:text;-webkit-text-fill-color:transparent}"
".hints{display:flex;gap:12px;font-size:12px;color:var(--muted)}"
".hints b{background:rgba(255,255,255,0.12);color:#fff;padding:2px 7px;border-radius:6px;margin-right:4px}"
".tabs{display:grid;grid-template-columns:repeat(4,1fr);gap:10px;margin-bottom:18px}"
".tab{padding:13px 8px;text-align:center;background:rgba(255,255,255,0.05);border-radius:12px;cursor:pointer;font-weight:700;font-size:13px;color:var(--muted);border:1px solid transparent;transition:0.2s}"
".tab.active,.tab:focus{background:rgba(0,112,243,0.28);color:#fff;border-color:var(--glow);box-shadow:0 0 22px rgba(0,229,255,0.25);outline:none}"
".status{background:linear-gradient(90deg,rgba(0,112,243,0.3),rgba(0,229,255,0.08));border-left:4px solid var(--glow);padding:14px 16px;border-radius:10px;margin-bottom:18px;font-size:14px;line-height:1.5}"
".stats{display:grid;grid-template-columns:repeat(3,1fr);gap:10px;margin-bottom:18px}"
".stat{background:var(--card);padding:12px;border-radius:12px;text-align:center;border:1px solid rgba(255,255,255,0.07)}"
".stat b{display:block;font-size:16px;color:var(--glow);margin-top:4px;word-break:break-all}"
".stat span{font-size:11px;color:var(--muted);text-transform:uppercase}"
".card{background:var(--card);backdrop-filter:blur(14px);border:1px solid rgba(255,255,255,0.09);border-radius:16px;padding:18px;margin-bottom:16px;box-shadow:0 14px 36px rgba(0,0,0,0.5)}"
".card h3{font-size:15px;color:#fff;margin-bottom:12px;display:flex;align-items:center;gap:8px}"
".step{background:var(--accent);color:#fff;width:23px;height:23px;border-radius:50%;display:inline-flex;align-items:center;justify-content:center;font-size:12px}"
"label{display:block;font-size:13px;color:var(--muted);margin:10px 0 6px}"
"select,input{width:100%;padding:13px 14px;background:#070c18;color:#fff;border:1px solid rgba(255,255,255,0.16);border-radius:10px;font-size:15px;outline:none;transition:0.2s}"
"select:focus,input:focus{border-color:var(--glow);box-shadow:0 0 0 3px rgba(0,229,255,0.22)}"
".btn{width:100%;padding:14px;margin-top:12px;border:none;border-radius:11px;font-size:15px;font-weight:700;color:#fff;cursor:pointer;background:linear-gradient(135deg,var(--accent),#0051cc);box-shadow:0 4px 15px rgba(0,112,255,0.35);transition:0.2s}"
".btn:hover,.btn:focus{transform:translateY(-1px);filter:brightness(1.15);outline:2px solid var(--glow)}"
".btn-green{background:linear-gradient(135deg,#10b981,#059669);box-shadow:0 4px 15px rgba(16,185,129,0.35)}"
".btn-warn{background:linear-gradient(135deg,#f59e0b,#d97706);box-shadow:0 4px 15px rgba(245,158,11,0.3)}"
".btn-sm{padding:8px 12px;margin-top:0;width:auto;font-size:12px;border-radius:8px}"
".cats{display:grid;grid-template-columns:repeat(5,1fr);gap:8px;margin-bottom:10px}"
".cat{background:rgba(255,255,255,0.06);border:1px solid rgba(255,255,255,0.1);color:#e2e8f0;padding:10px 4px;border-radius:9px;font-size:12px;font-weight:700;cursor:pointer;text-align:center}"
".cat:hover,.cat.sel{background:rgba(0,229,255,0.22);border-color:var(--glow);color:#fff}"
".presets{display:grid;grid-template-columns:repeat(4,1fr);gap:8px;margin-top:8px}"
".preset{background:rgba(255,255,255,0.07);border:1px solid rgba(255,255,255,0.12);color:#e2e8f0;padding:9px 4px;border-radius:8px;font-size:12px;font-weight:600;cursor:pointer}"
".preset:hover{background:rgba(16,185,129,0.25);border-color:#10b981}"
".row{display:flex;align-items:center;justify-content:space-between;gap:10px;padding:10px;background:#070b14;border-radius:10px;margin-bottom:8px;border:1px solid rgba(255,255,255,0.06)}"
".hex{font-family:monospace;font-size:12px;background:#060a12;padding:12px;border-radius:8px;color:#38bdf8;overflow-x:auto;line-height:1.6;border:1px solid rgba(255,255,255,0.08)}"
".hidden{display:none}"
"</style></head><body><div class='wrap'>"
"<div class='header'><div class='logo'>PS5 SAVE STUDIO ULTIMATE</div>"
"<div class='hints'><span><b>✕</b>Выбор</span><span><b>L2/R2</b>Масштаб</span><span><b>○</b>Назад</span></div></div>"
"<div class='tabs'>"
"<div class='tab active' id='t1' tabindex='0' onclick='showTab(1)'>1. Редактор</div>"
"<div class='tab' id='t2' tabindex='0' onclick='showTab(2)'>2. Адреса и HEX</div>"
"<div class='tab' id='t3' tabindex='0' onclick='showTab(3)'>3. Мои читы</div>"
"<div class='tab' id='t4' tabindex='0' onclick='showTab(4)'>4. Настройки</div>"
"</div>";
#define PRESETS_FILE "/data/PS5SaveStudio/presets.txt"

static void save_preset_entry(const char *label, long offset, int width, int endian, int mult, int is_float, double val) {
    mkdir_p(APP_DIR);
    FILE *f = fopen(PRESETS_FILE, "a");
    if (!f) return;
    const char *gname = "Unknown";
    for (int i = 0; i < found_count; i++) {
        if (strcmp(found_saves[i].path, active_file) == 0) {
            gname = found_saves[i].game_name;
            break;
        }
    }
    fprintf(f, "%s|%s|%ld|%d|%d|%d|%d|%.4f\n", gname, label, offset, width, endian, mult, is_float, val);
    fclose(f);
}

static int apply_preset_line(int target_idx, double override_val) {
    if (!active_file[0]) return -1;
    FILE *f = fopen(PRESETS_FILE, "r");
    if (!f) return -1;
    char line[512];
    int idx = 0, ok = 0;
    while (fgets(line, sizeof(line), f)) {
        if (idx == target_idx) {
            char gname[128], label[128];
            long off = 0;
            int w = 4, end = 0, mult = 1, flt = 0;
            double pval = 0;
            if (sscanf(line, "%127[^|]|%127[^|]|%ld|%d|%d|%d|%d|%lf",
                       gname, label, &off, &w, &end, &mult, &flt, &pval) == 8) {
                if (cfg_auto_backup) backup_file(active_file);
                FILE *sf = fopen(active_file, "r+b");
                if (sf) {
                    double use_v = (override_val >= 0) ? override_val : pval;
                    fseek(sf, off, SEEK_SET);
                    if (flt) {
                        if (w == 4) { float fv = (float)use_v; fwrite(&fv, 4, 1, sf); }
                        else { fwrite(&use_v, 8, 1, sf); }
                    } else {
                        uint64_t iv = (uint64_t)use_v * (uint64_t)mult;
                        if (w == 4) {
                            uint32_t v32 = (uint32_t)iv;
                            if (end) v32 = swap32(v32);
                            fwrite(&v32, 4, 1, sf);
                        } else {
                            if (end) iv = swap64(iv);
                            fwrite(&iv, 8, 1, sf);
                        }
                    }
                    fclose(sf);
                    ok = 1;
                }
            }
            break;
        }
        idx++;
    }
    fclose(f);
    if (ok) ps5_notify("PS5 Save Studio+: Пресет применён!");
    return ok;
}

static void send_hex_preview(int client) {
    if (!active_file[0] || match_count == 0) {
        send_str(client,
            "<div class='card'><h3>HEX-инспектор байтов</h3>"
            "<p style='color:#94a3b8;font-size:13px'>Сначала выполните поиск на вкладке <b>1. Взлом</b>, чтобы увидеть точные смещения и байты в файле.</p></div>");
        return;
    }
    FILE *f = fopen(active_file, "rb");
    if (!f) return;

    send_str(client, "<div class='card'><h3>Найденные адреса в памяти файла (первые 12)</h3><div class='hex'>");
    int limit = match_count > 12 ? 12 : match_count;
    for (int i = 0; i < limit; i++) {
        long off = matches[i].offset;
        long start = off >= 8 ? off - 8 : 0;
        fseek(f, start, SEEK_SET);
        uint8_t b[24] = {0};
        size_t n = fread(b, 1, 24, f);
        char line[320];
        snprintf(line, sizeof(line),
                 "<div style='margin-bottom:8px;padding-bottom:6px;border-bottom:1px solid rgba(255,255,255,0.06)'>"
                 "<b>[0x%06lX]</b> <span style='color:#94a3b8'>(%d-bit %s%s)</span> &rarr; ",
                 off, matches[i].width * 8,
                 matches[i].is_float ? "FLOAT" : (matches[i].endian ? "BE" : "LE"),
                 matches[i].mult == 100 ? " x100" : "");
        send_str(client, line);
        for (size_t k = 0; k < n; k++) {
            char hx[16];
            if ((long)(start + k) >= off && (long)(start + k) < off + matches[i].width) {
                snprintf(hx, sizeof(hx), "<b style='color:#10b981'>%02X</b> ", b[k]);
            } else {
                snprintf(hx, sizeof(hx), "%02X ", b[k]);
            }
            send_str(client, hx);
        }
        send_str(client, "</div>");
    }
    fclose(f);
    send_str(client, "</div></div>");
}

static void send_presets_tab(int client) {
    send_str(client,
        "<div class='card'><h3>Сохранить найденный адрес как пресет</h3>"
        "<p style='color:#94a3b8;font-size:13px;margin-bottom:10px'>Когда остался 1 точный адрес (например, деньги в GTA или карма), сохраните его — в следующий раз можно менять значение в 1 клик без поиска.</p>"
        "<form method='GET' action='/savepreset'>"
        "<label>Название параметра (например: Деньги / Карма / Авто):</label>"
        "<input type='text' name='label' placeholder='Деньги (1 МЛРД)' required>"
        "<label>Значение по умолчанию:</label>"
        "<input type='number' step='any' name='val' value='1000000000' required>"
        "<button class='btn' type='submit'>Сохранить первый найденный адрес в пресеты</button></form></div>");

    send_str(client, "<div class='card'><h3>База сохранённых пресетов</h3>");
    FILE *f = fopen(PRESETS_FILE, "r");
    if (!f) {
        send_str(client, "<p style='color:#94a3b8;font-size:13px'>Пока нет сохранённых пресетов.</p></div>");
        return;
    }
    char line[512];
    int idx = 0;
    while (fgets(line, sizeof(line), f)) {
        char gname[128], label[128];
        long off = 0;
        int w = 4, end = 0, mult = 1, flt = 0;
        double pval = 0;
        if (sscanf(line, "%127[^|]|%127[^|]|%ld|%d|%d|%d|%d|%lf",
                   gname, label, &off, &w, &end, &mult, &flt, &pval) == 8) {
            char row[768];
            snprintf(row, sizeof(row),
                "<div style='background:#080d1a;padding:12px;border-radius:10px;margin-bottom:10px;border:1px solid rgba(255,255,255,0.08)'>"
                "<div style='font-size:12px;color:#00d4ff'>%s</div>"
                "<div style='font-weight:700;margin:4px 0'>%s <span style='color:#94a3b8;font-weight:400'>[0x%06lX • %.0f]</span></div>"
                "<form method='GET' action='/applypreset' style='display:flex;gap:8px;margin-top:8px'>"
                "<input type='hidden' name='idx' value='%d'>"
                "<input type='number' step='any' name='val' value='%.0f' style='flex:1;padding:8px'>"
                "<button class='btn btn-green' type='submit' style='width:auto;margin:0;padding:8px 16px'>Применить</button>"
                "</form></div>",
                gname, label, off, pval, idx, pval);
            send_str(client, row);
        }
        idx++;
    }
    if (idx == 0) send_str(client, "<p style='color:#94a3b8;font-size:13px'>Список пресетов пуст.</p>");
    fclose(f);
    send_str(client, "</div>");
}
static void send_ui(int client, const char *status_msg) {
    refresh_saves();
    send_str(client, HTML_HEAD);

    char top[2048];
    const char *short_name = strrchr(active_file, '/');
    short_name = short_name ? short_name + 1 : (active_file[0] ? active_file : "Не выбран");

    snprintf(top, sizeof(top),
        "<div class='status'>%s</div>"
        "<div class='stats'>"
        "<div class='stat'><span>Сейвов найдено</span><b>%d</b></div>"
        "<div class='stat'><span>Активный файл</span><b>%s</b></div>"
        "<div class='stat'><span>Адресов найдено</span><b>%d</b></div>"
        "</div><div id='tab1'>",
        status_msg, found_count, short_name, match_count);
    send_str(client, top);

    send_str(client,
        "<div class='card'><h3><span class='step'>1</span> Выбор игры, категории и первичный поиск</h3>"
        "<div class='cats'>"
        "<div class='cat sel' tabindex='0' onclick='pickCat(this,\"Деньги / Валюта\")'>Деньги</div>"
        "<div class='cat' tabindex='0' onclick='pickCat(this,\"Карма / Репутация\")'>Карма</div>"
        "<div class='cat' tabindex='0' onclick='pickCat(this,\"Тюнинг / Характеристики авто\")'>Тачка / Авто</div>"
        "<div class='cat' tabindex='0' onclick='pickCat(this,\"Опыт / Очки / Патроны / Здоровье\")'>Опыт / Статы</div>"
        "</div>"
        "<form method='GET' action='/scan1'>"
        "<label>Выберите игру и файл сохранения:</label>"
        "<select name='file'>");

    for (int i = 0; i < found_count; i++) {
        char opt[800];
        const char *sel = (strcmp(found_saves[i].path, active_file) == 0) ? " selected" : "";
        const char *fname = strrchr(found_saves[i].path, '/');
        fname = fname ? fname + 1 : found_saves[i].path;
        snprintf(opt, sizeof(opt), "<option value='%s'%s>%s — %s (%ld КБ)</option>",
                 found_saves[i].path, sel, found_saves[i].game_name, fname, found_saves[i].size / 1024);
        send_str(client, opt);
    }
    if (found_count == 0) {
        send_str(client, "<option value=''>Сохранения не найдены</option>");
    }

    send_str(client,
        "</select><label id='lbl_cur'>Текущее значение параметра в игре (Деньги / Валюта):</label>"
        "<input type='number' step='any' name='val' placeholder='Например: 5420' required>"
        "<button class='btn' type='submit'>Найти параметр в сохранении</button></form></div>"

        "<div class='card'><h3><span class='step'>2</span> Отсев лишних совпадений</h3>"
        "<form method='GET' action='/scan2'>"
        "<label>Измените параметр в игре (потратьте деньги, измените карму или тюнинг авто) и введите новое число:</label>"
        "<input type='number' step='any' name='val' placeholder='Например: 5410' required>"
        "<button class='btn' type='submit'>Отсеять лишние адреса</button></form></div>"

        "<div class='card'><h3><span class='step'>3</span> Установка нового значения</h3>"
        "<form method='GET' action='/patch'>"
        "<label>Новое значение параметра (или выберите быстрый пресет):</label>"
        "<input type='number' step='any' id='pval' name='val' value='1000000000' required>"
        "<div class='presets'>"
        "<button type='button' class='preset' onclick='setVal(100)'>100 (Карма/Авто)</button>"
        "<button type='button' class='preset' onclick='setVal(99999)'>99 999 (Очки)</button>"
        "<button type='button' class='preset' onclick='setVal(999999999)'>999 999 999</button>"
        "<button type='button' class='preset' onclick='setVal(1000000000)'>1 МЛРД</button>"
        "</div>"
        "<button class='btn btn-green' type='submit'>Записать в сохранение</button></form></div>"
        "</div><div id='tab2' class='hidden'>");

    send_hex_preview(client);
    send_str(client, "</div><div id='tab3' class='hidden'>");
    send_presets_tab(client);
    send_str(client, "</div><div id='tab4' class='hidden'>");

    char cfg_html[3000];
    snprintf(cfg_html, sizeof(cfg_html),
        "<div class='card'><h3>Настройки движка сканирования</h3>"
        "<form method='GET' action='/settings'>"
        "<label>Разрядность чисел:</label>"
        "<select name='mode'>"
        "<option value='0'%s>Авто (32-бит + 64-бит + Big-Endian)</option>"
        "<option value='1'%s>Только 32-бит (игры до 2 млрд)</option>"
        "<option value='2'%s>Только 64-бит (современные игры)</option>"
        "</select>"
        "<label>Поиск дробных чисел (Float/Double — для кармы, шкал и тюнинга авто):</label>"
        "<select name='flt'>"
        "<option value='1'%s>Включен</option>"
        "<option value='0'%s>Выключен</option>"
        "</select>"
        "<label>Поиск в центах/копейках (значение x100):</label>"
        "<select name='cents'>"
        "<option value='1'%s>Включен</option>"
        "<option value='0'%s>Выключен</option>"
        "</select>"
        "<label>Автоматический бэкап (.bak) перед записью:</label>"
        "<select name='bak'>"
        "<option value='1'%s>Включен (рекомендуется)</option>"
        "<option value='0'%s>Выключен</option>"
        "</select>"
        "<label>Уведомления на экране PS5:</label>"
        "<select name='ntf'>"
        "<option value='1'%s>Включены</option>"
        "<option value='0'%s>Выключены</option>"
        "</select>"
        "<label>Дополнительная папка поиска сейвов:</label>"
        "<input type='text' name='dir' value='%s'>"
        "<button class='btn' type='submit'>Сохранить настройки</button></form></div>"
        "<div class='card'><h3>Управление ярлыком и бэкапом</h3>"
        "<form method='GET' action='/reinstall' style='margin-bottom:10px'>"
        "<button class='btn' type='submit'>Повторно зарегистрировать ярлык на главном экране PS5</button></form>"
        "<form method='GET' action='/restore'>"
        "<button class='btn btn-warn' type='submit'>Восстановить активный файл из .bak</button></form></div>",
        cfg_bit_mode == 0 ? " selected" : "",
        cfg_bit_mode == 1 ? " selected" : "",
        cfg_bit_mode == 2 ? " selected" : "",
        cfg_float_mode == 1 ? " selected" : "",
        cfg_float_mode == 0 ? " selected" : "",
        cfg_cents == 1 ? " selected" : "",
        cfg_cents == 0 ? " selected" : "",
        cfg_auto_backup == 1 ? " selected" : "",
        cfg_auto_backup == 0 ? " selected" : "",
        cfg_notify == 1 ? " selected" : "",
        cfg_notify == 0 ? " selected" : "",
        cfg_custom_dir);
    send_str(client, cfg_html);

    send_str(client,
        "</div></div><script>"
        "var curTab=1;"
        "function setVal(v){document.getElementById('pval').value=v;}"
        "function pickCat(el,name){"
        "var c=document.getElementsByClassName('cat');for(var i=0;i<c.length;i++)c[i].className='cat';"
        "el.className='cat sel';document.getElementById('lbl_cur').innerText='Текущее значение параметра в игре ('+name+'):';}"
        "function showTab(n){curTab=n;"
        "for(var i=1;i<=4;i++){"
        "document.getElementById('tab'+i).className=(n===i)?'':'hidden';"
        "document.getElementById('t'+i).className=(n===i)?'tab active':'tab';"
        "}}"
        "document.addEventListener('keydown',function(e){"
        "if(e.key==='PageDown'||e.keyCode===117){showTab(curTab<4?curTab+1:1);}"
        "if(e.key==='PageUp'||e.keyCode===116){showTab(curTab>1?curTab-1:4);}"
        "});</script></body></html>");
}

int main(void) {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    register_home_screen_app();

    int server_fd = (int)socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(PORT);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) return 1;
    listen(server_fd, 5);

    while (1) {
        int client = (int)accept(server_fd, NULL, NULL);
        if (client < 0) continue;
        char req[2048] = {0};
        if (recv(client, req, sizeof(req) - 1, 0) <= 0) { close_sock(client); continue; }

        char status[256] = "Локальный режим PS5 активен. Выберите игру и параметр.";
        char *query = strchr(req, '?');

        if (strncmp(req, "GET /scan1?", 11) == 0 && query) {
            char raw_file[512] = {0}, file[512] = {0};
            double val = 0;
            sscanf(query + 1, "file=%511[^&]&val=%lf", raw_file, &val);
            url_decode(file, raw_file);
            int found = scan_first(file, val);
            snprintf(status, sizeof(status), "Поиск завершён: найдено <b>%d</b> совпадений.", found);
        } else if (strncmp(req, "GET /scan2?", 11) == 0 && query) {
            double val = 0;
            sscanf(query + 1, "val=%lf", &val);
            int left = scan_next(val);
            snprintf(status, sizeof(status), "Отсев завершён: осталось <b>%d</b> точных адресов.", left);
        } else if (strncmp(req, "GET /patch?", 11) == 0 && query) {
            double val = 0;
            sscanf(query + 1, "val=%lf", &val);
            int single_idx = -1;
            sscanf(query + 1, "val=%lf&idx=%d", &val, &single_idx);
            int patched = patch_matches(val, single_idx);
            snprintf(status, sizeof(status), "Успешно пропатчено <b>%d</b> адресов! %s",
                     patched, cfg_auto_backup ? "(Создан бэкап .bak)" : "");
        } else if (strncmp(req, "GET /savepreset?", 16) == 0 && query) {
            char raw_lbl[128] = {0}, lbl[128] = {0};
            double val = 0;
            sscanf(query + 1, "label=%127[^&]&val=%lf", raw_lbl, &val);
            url_decode(lbl, raw_lbl);
            if (active_file[0] && match_count > 0) {
                save_preset_entry(lbl, matches[0].offset, matches[0].width,
                                  matches[0].endian, matches[0].mult, matches[0].is_float, val);
                snprintf(status, sizeof(status), "Пресет <b>%s</b> [0x%06lX] сохранён в базу!", lbl, matches[0].offset);
            } else {
                snprintf(status, sizeof(status), "Сначала найдите точный адрес на вкладке <b>1. Взлом</b>.");
            }
        } else if (strncmp(req, "GET /applypreset?", 17) == 0 && query) {
            int idx = 0;
            double val = -1;
            sscanf(query + 1, "idx=%d&val=%lf", &idx, &val);
            if (apply_preset_line(idx, val) > 0) {
                snprintf(status, sizeof(status), "Пресет успешно применён к активному файлу!");
            } else {
                snprintf(status, sizeof(status), "Выберите файл сохранения на вкладке 1 перед применением пресета.");
            }
        } else if (strncmp(req, "GET /restore", 12) == 0) {
            if (restore_backup(active_file)) {
                snprintf(status, sizeof(status), "Оригинальный файл успешно восстановлен из .bak!");
                ps5_notify("PS5 Save Studio+: Бэкап восстановлен");
            } else {
                snprintf(status, sizeof(status), "Ошибка: резервная копия .bak не найдена.");
            }
        } else if (strncmp(req, "GET /reinstall", 14) == 0) {
            register_home_screen_app();
            snprintf(status, sizeof(status), "Команда регистрации ярлыка отправлена системе PS5.");
        } else if (strncmp(req, "GET /settings?", 14) == 0 && query) {
            char raw_dir[256] = {0};
            int mode = 0, flt = 1, cents = 1, bak = 1, ntf = 1;
            sscanf(query + 1, "mode=%d&flt=%d&cents=%d&bak=%d&ntf=%d&dir=%255[^& ]", &mode, &flt, &cents, &bak, &ntf, raw_dir);
            cfg_bit_mode = mode;
            cfg_float_mode = flt;
            cfg_cents = cents;
            cfg_auto_backup = bak;
            cfg_notify = ntf;
            url_decode(cfg_custom_dir, raw_dir);
            snprintf(status, sizeof(status), "Настройки сохранены и применены.");
        }

        send_ui(client, status);
        close_sock(client);
    }
    return 0;
}
