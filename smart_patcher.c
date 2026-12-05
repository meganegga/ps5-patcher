#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/stat.h>

#define PORT 8090
#define MAX_MATCHES 8192
#define MAX_FILES 512
#define APP_TITLE_ID "PPSA99890"
#define APP_DIR "/data/PS5SaveStudio"

typedef struct {
    long offset;
    int width;
    int endian; /* 0 = LE, 1 = BE */
    int mult;   /* 1 или 100 */
} MatchEntry;

typedef struct {
    char path[512];
    char game_name[128];
    long size;
} SaveItem;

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

extern int sceKernelSendNotificationRequest(int device, OrbisNotificationRequest *req, size_t size, int blocking) __attribute__((weak));
extern int sceAppInstUtilInitialize(void) __attribute__((weak));
extern int sceAppInstUtilAppInstallTitleDir(const char *title_id, const char *install_path, void *arg) __attribute__((weak));

static MatchEntry matches[MAX_MATCHES];
static int match_count = 0;
static char active_file[512] = {0};
static SaveItem found_saves[MAX_FILES];
static int found_count = 0;

static int cfg_auto_backup = 1;
static int cfg_bit_mode = 0;
static int cfg_notify = 1;
static int cfg_cents = 1;
static char cfg_custom_dir[256] = "/data/saves";

static void ps5_notify(const char *text) {
    if (!cfg_notify || !sceKernelSendNotificationRequest) return;
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof(req));
    req.type = 0;
    req.use_icon_image_uri = 1;
    strncpy(req.message, text, sizeof(req.message) - 1);
    strncpy(req.uri, "cxml://psnotification/tex_icon_system", sizeof(req.uri) - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

/* Авто-установка иконки программы на главный экран PS5 без PKG (как ShadowMount+) */
static void register_home_screen_app(void) {
    mkdir(APP_DIR, 0777);
    mkdir(APP_DIR "/sce_sys", 0777);

    FILE *fp = fopen(APP_DIR "/sce_sys/param.json", "wb");
    if (fp) {
        const char *param =
            "{\n"
            "  \"applicationCategoryType\": 0,\n"
            "  \"attribute\": 0,\n"
            "  \"contentBadgeType\": 0,\n"
            "  \"contentId\": \"IV0000-" APP_TITLE_ID "_00-SAVESTUDIO000001\",\n"
            "  \"contentVersion\": \"01.000.000\",\n"
            "  \"localizedParameters\": {\n"
            "    \"defaultLanguage\": \"ru-RU\",\n"
            "    \"ru-RU\": { \"titleName\": \"PS5 Save Studio+\" },\n"
            "    \"en-US\": { \"titleName\": \"PS5 Save Studio+\" }\n"
            "  },\n"
            "  \"masterVersion\": \"01.00\",\n"
            "  \"titleId\": \"" APP_TITLE_ID "\"\n"
            "}\n";
        fwrite(param, 1, strlen(param), fp);
        fclose(fp);
    }

    FILE *fh = fopen(APP_DIR "/index.html", "wb");
    if (fh) {
        const char *idx =
            "<!DOCTYPE html><html><head><meta charset='utf-8'>"
            "<meta http-equiv='refresh' content='0;url=http://127.0.0'>"
            "</head><body style='background:#050811;color:#00d4ff'>Loading...</body></html>";
        fwrite(idx, 1, strlen(idx), fh);
        fclose(fh);
    }

    if (sceAppInstUtilInitialize) sceAppInstUtilInitialize();
    if (sceAppInstUtilAppInstallTitleDir) {
        sceAppInstUtilAppInstallTitleDir(APP_TITLE_ID, APP_DIR, NULL);
    }
}
static void resolve_game_title(const char *full_path, char *out_name, size_t max_len) {
    const char *ppsa = strstr(full_path, "PPSA");
    if (!ppsa) ppsa = strstr(full_path, "CUSA");
    if (!ppsa) {
        strncpy(out_name, "Системный / Локальный файл", max_len - 1);
        return;
    }

    char tid[16] = {0};
    strncpy(tid, ppsa, 9);

    /* Пытаемся прочитать название игры из системной папки метаданных PS5 */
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
                if (q2 && (size_t)(q2 - q1 - 1) < max_len - 16) {
                    char title[96] = {0};
                    strncpy(title, q1 + 1, q2 - q1 - 1);
                    snprintf(out_name, max_len, "%s [%s]", title, tid);
                    return;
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
            } else if (S_ISREG(st.st_mode) && st.st_size >= 16 && st.st_size < 120 * 1024 * 1024) {
                if (!strstr(dir->d_name, ".bak") && !strstr(dir->d_name, "param.sfo") && !strstr(dir->d_name, "sce_")) {
                    strncpy(found_saves[found_count].path, full, 511);
                    found_saves[found_count].size = (long)st.st_size;
                    resolve_game_title(full, found_saves[found_count].game_name, sizeof(found_saves[found_count].game_name));
                    found_count++;
                }
            }
        }
    }
    closedir(d);
}

static void refresh_saves(void) {
    found_count = 0;
    scan_dir_recursive("/mnt/pfs", 0);
    scan_dir_recursive("/mnt/sandbox", 0);
    scan_dir_recursive("/user/home", 0);
    scan_dir_recursive(cfg_custom_dir, 0);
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

static void add_match(long off, int w, int end, int m) {
    if (match_count < MAX_MATCHES) {
        matches[match_count++] = (MatchEntry){off, w, end, m};
    }
}

static int scan_first(const char *path, uint64_t target) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 120 * 1024 * 1024) { fclose(f); return -1; }

    uint8_t *buf = malloc(size);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1, size, f) != (size_t)size) { free(buf); fclose(f); return -1; }
    fclose(f);

    match_count = 0;
    strncpy(active_file, path, sizeof(active_file) - 1);

    for (long i = 0; i <= size - 4 && match_count < MAX_MATCHES; i++) {
        if (cfg_bit_mode == 0 || cfg_bit_mode == 1) {
            uint32_t v32 = *(uint32_t *)(buf + i);
            if ((uint64_t)v32 == target) add_match(i, 4, 0, 1);
            if ((uint64_t)swap32(v32) == target) add_match(i, 4, 1, 1);
            if (cfg_cents && (uint64_t)v32 == target * 100) add_match(i, 4, 0, 100);
        }
        if ((cfg_bit_mode == 0 || cfg_bit_mode == 2) && i <= size - 8) {
            uint64_t v64 = *(uint64_t *)(buf + i);
            if (v64 == target) add_match(i, 8, 0, 1);
            if (swap64(v64) == target) add_match(i, 8, 1, 1);
            if (cfg_cents && v64 == target * 100) add_match(i, 8, 0, 100);
        }
    }
    free(buf);
    return match_count;
}

static int scan_next(uint64_t new_target) {
    if (!active_file[0] || match_count == 0) return 0;
    FILE *f = fopen(active_file, "rb");
    if (!f) return -1;
    int kept = 0;
    for (int i = 0; i < match_count; i++) {
        fseek(f, matches[i].offset, SEEK_SET);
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

static int patch_matches(uint64_t new_value) {
    if (!active_file[0] || match_count == 0) return -1;
    if (cfg_auto_backup) backup_file(active_file);
    FILE *f = fopen(active_file, "r+b");
    if (!f) return -1;
    for (int i = 0; i < match_count; i++) {
        fseek(f, matches[i].offset, SEEK_SET);
        uint64_t val = new_value * (uint64_t)matches[i].mult;
        if (matches[i].width == 4) {
            uint32_t v32 = (uint32_t)val;
            if (matches[i].endian) v32 = swap32(v32);
            if (fwrite(&v32, 4, 1, f) != 1) break;
        } else {
            if (matches[i].endian) val = swap64(val);
            if (fwrite(&val, 8, 1, f) != 1) break;
        }
    }
    fclose(f);
    ps5_notify("PS5 Save Studio+: Сохранение успешно пропатчено!");
    return match_count;
}
static void send_str(int client, const char *s) {
    if (s) send(client, s, strlen(s), 0);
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
"<title>PS5 Save Studio+</title><style>"
":root{--bg:#050811;--card:rgba(16,24,44,0.9);--accent:#0070f3;--glow:#00d4ff;--text:#f8fafc;--muted:#94a3b8}"
"*{box-sizing:border-box;margin:0;padding:0}"
"body{background:radial-gradient(circle at 50% 0%,#0e224d 0%,var(--bg) 75%);color:var(--text);font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;min-height:100vh;padding:24px 16px}"
".wrap{max-width:760px;margin:0 auto}"
".header{display:flex;align-items:center;justify-content:space-between;margin-bottom:20px;padding-bottom:14px;border-bottom:1px solid rgba(255,255,255,0.08)}"
".logo{font-size:23px;font-weight:800;letter-spacing:0.6px;background:linear-gradient(90deg,#fff,var(--glow));-webkit-background-clip:text;-webkit-text-fill-color:transparent}"
".badge{background:rgba(0,212,255,0.14);color:var(--glow);padding:5px 12px;border-radius:20px;font-size:12px;font-weight:700;border:1px solid rgba(0,212,255,0.3)}"
".tabs{display:flex;gap:10px;margin-bottom:18px}"
".tab{flex:1;padding:12px;text-align:center;background:rgba(255,255,255,0.05);border-radius:12px;cursor:pointer;font-weight:600;color:var(--muted);border:1px solid transparent;transition:0.2s}"
".tab.active{background:rgba(0,112,243,0.22);color:#fff;border-color:var(--accent);box-shadow:0 0 18px rgba(0,112,243,0.28)}"
".status{background:linear-gradient(90deg,rgba(0,112,243,0.25),rgba(0,212,255,0.08));border-left:4px solid var(--glow);padding:14px 16px;border-radius:10px;margin-bottom:18px;font-size:14px;line-height:1.5}"
".stats{display:grid;grid-template-columns:repeat(3,1fr);gap:10px;margin-bottom:18px}"
".stat{background:var(--card);padding:12px;border-radius:12px;text-align:center;border:1px solid rgba(255,255,255,0.06)}"
".stat b{display:block;font-size:16px;color:var(--glow);margin-top:4px;word-break:break-all}"
".stat span{font-size:11px;color:var(--muted);text-transform:uppercase}"
".card{background:var(--card);backdrop-filter:blur(12px);border:1px solid rgba(255,255,255,0.08);border-radius:16px;padding:18px;margin-bottom:16px;box-shadow:0 12px 32px rgba(0,0,0,0.45)}"
".card h3{font-size:15px;color:#fff;margin-bottom:12px;display:flex;align-items:center;gap:8px}"
".step{background:var(--accent);color:#fff;width:22px;height:22px;border-radius:50%;display:inline-flex;align-items:center;justify-content:center;font-size:12px}"
"label{display:block;font-size:13px;color:var(--muted);margin:10px 0 6px}"
"select,input{width:100%;padding:13px 14px;background:#090e1c;color:#fff;border:1px solid rgba(255,255,255,0.14);border-radius:10px;font-size:14px;outline:none;transition:0.2s}"
"select:focus,input:focus{border-color:var(--glow);box-shadow:0 0 0 3px rgba(0,212,255,0.16)}"
".btn{width:100%;padding:14px;margin-top:12px;border:none;border-radius:11px;font-size:15px;font-weight:700;color:#fff;cursor:pointer;background:linear-gradient(135deg,var(--accent),#0051cc);box-shadow:0 4px 15px rgba(0,112,243,0.35);transition:0.2s}"
".btn:hover{transform:translateY(-1px);filter:brightness(1.1)}"
".btn-green{background:linear-gradient(135deg,#10b981,#059669);box-shadow:0 4px 15px rgba(16,185,129,0.35)}"
".btn-warn{background:linear-gradient(135deg,#f59e0b,#d97706);box-shadow:0 4px 15px rgba(245,158,11,0.3)}"
".presets{display:grid;grid-template-columns:repeat(4,1fr);gap:8px;margin-top:8px}"
".preset{background:rgba(255,255,255,0.07);border:1px solid rgba(255,255,255,0.1);color:#e2e8f0;padding:9px 4px;border-radius:8px;font-size:12px;font-weight:600;cursor:pointer}"
".preset:hover{background:rgba(0,212,255,0.2);border-color:var(--glow)}"
".hidden{display:none}"
"</style></head><body><div class='wrap'>"
"<div class='header'><div class='logo'>PS5 SAVE STUDIO+</div><div class='badge'>APP REGISTERED • :8090</div></div>"
"<div class='tabs'>"
"<div class='tab active' id='t1' onclick='showTab(1)'>Редактор денег</div>"
"<div class='tab' id='t2' onclick='showTab(2)'>Настройки и Бэкап</div>"
"</div>";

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
        "<div class='card'><h3><span class='step'>1</span> Выбор игры и первичный поиск</h3>"
        "<form method='GET' action='/scan1'>"
        "<label>Выберите игру и файл сохранения (распознаётся автоматически):</label>"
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
        "</select><label>Текущее количество денег в игре:</label>"
        "<input type='number' name='val' placeholder='Например: 5420' required>"
        "<button class='btn' type='submit'>Найти значение в файле</button></form></div>"

        "<div class='card'><h3><span class='step'>2</span> Отсев лишних совпадений</h3>"
        "<form method='GET' action='/scan2'>"
        "<label>Потратьте или заработайте деньги в игре и введите новое число:</label>"
        "<input type='number' name='val' placeholder='Например: 5410' required>"
        "<button class='btn' type='submit'>Отсеять лишние адреса</button></form></div>"

        "<div class='card'><h3><span class='step'>3</span> Установка новой суммы</h3>"
        "<form method='GET' action='/patch'>"
        "<label>Желаемая сумма (или выберите быстрый шаблон):</label>"
        "<input type='number' id='pval' name='val' value='1000000000' required>"
        "<div class='presets'>"
        "<button type='button' class='preset' onclick='setVal(1000000)'>1 МЛН</button>"
        "<button type='button' class='preset' onclick='setVal(100000000)'>100 МЛН</button>"
        "<button type='button' class='preset' onclick='setVal(999999999)'>999 999 999</button>"
        "<button type='button' class='preset' onclick='setVal(1000000000)'>1 МЛРД</button>"
        "</div>"
        "<button class='btn btn-green' type='submit'>Записать сумму в сохранение</button></form></div>"
        "</div><div id='tab2' class='hidden'>");

    char cfg_html[2600];
    snprintf(cfg_html, sizeof(cfg_html),
        "<div class='card'><h3>Умный сканер и параметры плагина</h3>"
        "<form method='GET' action='/settings'>"
        "<label>Разрядность чисел при поиске:</label>"
        "<select name='mode'>"
        "<option value='0'%s>Авто (32-бит + 64-бит + Big-Endian)</option>"
        "<option value='1'%s>Только 32-бит (игры до 2 млрд)</option>"
        "<option value='2'%s>Только 64-бит (современные игры)</option>"
        "</select>"
        "<label>Поиск в центах/копейках (значение x100):</label>"
        "<select name='cents'>"
        "<option value='1'%s>Включен (для игр с дробной валютой)</option>"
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
        "<label>Дополнительная папка поиска сейвов на PS5:</label>"
        "<input type='text' name='dir' value='%s'>"
        "<button class='btn' type='submit'>Сохранить настройки</button></form></div>"
        "<div class='card'><h3>Восстановление резервной копии</h3>"
        "<p style='font-size:13px;color:#94a3b8;margin-bottom:10px'>Если после правки игра выдаёт ошибку, верните исходный файл из .bak:</p>"
        "<form method='GET' action='/restore'>"
        "<button class='btn btn-warn' type='submit'>Восстановить активный файл из .bak</button></form></div>",
        cfg_bit_mode == 0 ? " selected" : "",
        cfg_bit_mode == 1 ? " selected" : "",
        cfg_bit_mode == 2 ? " selected" : "",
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
        "function setVal(v){document.getElementById('pval').value=v;}"
        "function showTab(n){"
        "document.getElementById('tab1').className=(n===1)?'':'hidden';"
        "document.getElementById('tab2').className=(n===2)?'':'hidden';"
        "document.getElementById('t1').className=(n===1)?'tab active':'tab';"
        "document.getElementById('t2').className=(n===2)?'tab active':'tab';"
        "}</script></body></html>");
}

int main(void) {
    register_home_screen_app();

    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_addr.s_addr = INADDR_ANY, .sin_port = htons(PORT) };
    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) return 1;
    listen(server_fd, 5);

    ps5_notify("PS5 Save Studio+ добавлен на главный экран!");

    while (1) {
        int client = accept(server_fd, NULL, NULL);
        if (client < 0) continue;
        char req[2048] = {0};
        if (recv(client, req, sizeof(req) - 1, 0) <= 0) { close(client); continue; }

        char status[256] = "Плитка программы зарегистрирована на главном экране PS5.";
        char *query = strchr(req, '?');

        if (strncmp(req, "GET /scan1?", 11) == 0 && query) {
            char raw_file[512] = {0}, file[512] = {0};
            unsigned long long val = 0;
            sscanf(query + 1, "file=%511[^&]&val=%llu", raw_file, &val);
            url_decode(file, raw_file);
            int found = scan_first(file, (uint64_t)val);
            snprintf(status, sizeof(status), "Поиск завершён: найдено <b>%d</b> совпадений.", found);
        } else if (strncmp(req, "GET /scan2?", 11) == 0 && query) {
            unsigned long long val = 0;
            sscanf(query + 1, "val=%llu", &val);
            int left = scan_next((uint64_t)val);
            snprintf(status, sizeof(status), "Отсев завершён: осталось <b>%d</b> точных адресов.", left);
        } else if (strncmp(req, "GET /patch?", 11) == 0 && query) {
            unsigned long long val = 0;
            sscanf(query + 1, "val=%llu", &val);
            int patched = patch_matches((uint64_t)val);
            snprintf(status, sizeof(status), "Успешно пропатчено <b>%d</b> адресов! %s",
                     patched, cfg_auto_backup ? "(Создан бэкап .bak)" : "");
        } else if (strncmp(req, "GET /restore", 12) == 0) {
            if (restore_backup(active_file)) {
                snprintf(status, sizeof(status), "Оригинальный файл успешно восстановлен из .bak!");
                ps5_notify("PS5 Save Studio+: Бэкап восстановлен");
            } else {
                snprintf(status, sizeof(status), "Ошибка: резервная копия .bak не найдена.");
            }
        } else if (strncmp(req, "GET /settings?", 14) == 0 && query) {
            char raw_dir[256] = {0};
            int mode = 0, cents = 1, bak = 1, ntf = 1;
            sscanf(query + 1, "mode=%d&cents=%d&bak=%d&ntf=%d&dir=%255[^& ]", &mode, &cents, &bak, &ntf, raw_dir);
            cfg_bit_mode = mode;
            cfg_cents = cents;
            cfg_auto_backup = bak;
            cfg_notify = ntf;
            url_decode(cfg_custom_dir, raw_dir);
            snprintf(status, sizeof(status), "Настройки сохранены и применены.");
        }

        send_ui(client, status);
        close(client);
    }
    return 0;
}
