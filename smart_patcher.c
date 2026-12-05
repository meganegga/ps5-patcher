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
#define MAX_MATCHES 4096
#define MAX_FILES 512

typedef struct {
    long offset;
    int width;
} MatchEntry;

static MatchEntry matches[MAX_MATCHES];
static int match_count = 0;
static char active_file[512] = {0};
static char found_saves[MAX_FILES][512];
static int found_count = 0;

static void scan_dir_recursive(const char *base_path, int depth) {
    if (depth > 4 || found_count >= MAX_FILES) return;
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
            } else if (S_ISREG(st.st_mode) && st.st_size >= 16 && st.st_size < 100 * 1024 * 1024) {
                if (strstr(dir->d_name, ".bak") == NULL && strstr(dir->d_name, "param.sfo") == NULL) {
                    strncpy(found_saves[found_count++], full, 511);
                }
            }
        }
    }
    closedir(d);
}

static void refresh_saves(void) {
    found_count = 0;
    scan_dir_recursive("/mnt/pfs", 0);
    scan_dir_recursive("/user/home", 0);
}

static void backup_file(const char *path) {
    char bak[520];
    snprintf(bak, sizeof(bak), "%s.bak", path);
    FILE *src = fopen(path, "rb");
    if (!src) return;
    FILE *dst = fopen(bak, "wb");
    if (!dst) { fclose(src); return; }
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), src)) > 0) fwrite(buf, 1, n, dst);
    fclose(src);
    fclose(dst);
}

static int scan_first(const char *path, uint64_t target) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 100 * 1024 * 1024) { fclose(f); return -1; }

    uint8_t *buf = malloc(size);
    if (!buf) { fclose(f); return -1; }
    fread(buf, 1, size, f);
    fclose(f);

    match_count = 0;
    strncpy(active_file, path, sizeof(active_file) - 1);

    for (long i = 0; i <= size - 4 && match_count < MAX_MATCHES; i++) {
        uint32_t v32 = *(uint32_t *)(buf + i);
        if ((uint64_t)v32 == target) matches[match_count++] = (MatchEntry){i, 4};
        if (i <= size - 8 && match_count < MAX_MATCHES) {
            uint64_t v64 = *(uint64_t *)(buf + i);
            if (v64 == target) matches[match_count++] = (MatchEntry){i, 8};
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
        if (matches[i].width == 4) {
            uint32_t v32 = 0;
            if (fread(&v32, 4, 1, f) == 1 && (uint64_t)v32 == new_target) matches[kept++] = matches[i];
        } else {
            uint64_t v64 = 0;
            if (fread(&v64, 8, 1, f) == 1 && v64 == new_target) matches[kept++] = matches[i];
        }
    }
    fclose(f);
    match_count = kept;
    return match_count;
}

static int patch_matches(uint64_t new_value) {
    if (!active_file[0] || match_count == 0) return -1;
    backup_file(active_file);
    FILE *f = fopen(active_file, "r+b");
    if (!f) return -1;
    for (int i = 0; i < match_count; i++) {
        fseek(f, matches[i].offset, SEEK_SET);
        if (matches[i].width == 4) {
            uint32_t v32 = (uint32_t)new_value;
            fwrite(&v32, 4, 1, f);
        } else {
            fwrite(&new_value, 8, 1, f);
        }
    }
    fclose(f);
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

static void send_ui(int client, const char *status_msg) {
    refresh_saves();
    char html[32768];
    char options[16384] = {0};

    for (int i = 0; i < found_count; i++) {
        char line[600];
        snprintf(line, sizeof(line), "<option value=\"%s\">%s</option>", found_saves[i], found_saves[i]);
        strncat(options, line, sizeof(options) - strlen(options) - 1);
    }

    snprintf(html, sizeof(html),
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n\r\n"
        "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<style>body{background:#0f172a;color:#f8fafc;font-family:sans-serif;padding:20px;max-width:650px;margin:auto}"
        "select,input,button{width:100%%;padding:12px;margin:8px 0;font-size:16px;border-radius:8px;border:none}"
        "button{background:#2563eb;color:#fff;font-weight:bold;cursor:pointer}"
        ".box{background:#1e293b;padding:15px;border-radius:10px;margin-top:15px}"
        ".msg{background:#0284c7;padding:12px;border-radius:8px;margin-bottom:15px}</style></head><body>"
        "<h2>PS5 Auto Save Patcher</h2>"
        "<div class='msg'>%s<br>Найдено файлов на PS5: <b>%d</b> | Совпадений: <b>%d</b></div>"
        "<div class='box'><form method='GET' action='/scan1'>"
        "<label>1. Выберите игру / файл сохранения:</label>"
        "<select name='file'>%s</select>"
        "<label>Текущая сумма денег в игре:</label>"
        "<input type='number' name='val' placeholder='Например: 5000' required>"
        "<button type='submit'>Найти деньги в сейве</button></form></div>"
        "<div class='box'><form method='GET' action='/scan2'>"
        "<label>2. Потратьте немного в игре и введите новое число:</label>"
        "<input type='number' name='val' placeholder='Например: 4950' required>"
        "<button type='submit'>Отсеять лишние адреса</button></form></div>"
        "<div class='box'><form method='GET' action='/patch'>"
        "<label>3. Сколько денег поставить:</label>"
        "<input type='number' name='val' value='1000000000' required>"
        "<button type='submit' style='background:#16a34a'>Поставить миллиард</button></form></div>"
        "</body></html>",
        status_msg, found_count, match_count,
        options[0] ? options : "<option>Сохранения не найдены</option>");

    send(client, html, strlen(html), 0);
}

int main(void) {
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_addr.s_addr = INADDR_ANY, .sin_port = htons(PORT) };
    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) return 1;
    listen(server_fd, 5);

    while (1) {
        int client = accept(server_fd, NULL, NULL);
        if (client < 0) continue;
        char req[2048] = {0};
        recv(client, req, sizeof(req) - 1, 0);
        char status[256] = "Автоматический поиск сохранений выполнен.";
        char *query = strchr(req, '?');

        if (strncmp(req, "GET /scan1?", 11) == 0 && query) {
            char raw_file[512] = {0}, file[512] = {0};
            uint64_t val = 0;
            sscanf(query + 1, "file=%511[^&]&val=%llu", raw_file, (unsigned long long *)&val);
            url_decode(file, raw_file);
            int found = scan_first(file, val);
            snprintf(status, sizeof(status), "Найдено совпадений: %d", found);
        } else if (strncmp(req, "GET /scan2?", 11) == 0 && query) {
            uint64_t val = 0;
            sscanf(query + 1, "val=%llu", (unsigned long long *)&val);
            int left = scan_next(val);
            snprintf(status, sizeof(status), "После отсева осталось: %d", left);
        } else if (strncmp(req, "GET /patch?", 11) == 0 && query) {
            uint64_t val = 0;
            sscanf(query + 1, "val=%llu", (unsigned long long *)&val);
            int patched = patch_matches(val);
            snprintf(status, sizeof(status), "Готово! Пропатчено %d адресов (бэкап .bak создан).", patched);
        }
        send_ui(client, status);
        close(client);
    }
    return 0;
}

