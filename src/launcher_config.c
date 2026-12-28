/*
 * Launcher Configuration & INI Persistence for The Sims: Bustin' Out
 * Cross-platform (Windows, Linux, macOS)
 */
#if !defined(_WIN32)
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define CFG_SEP '\\'
#else
#include <ctype.h>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#define CFG_SEP '/'
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "launcher_config.h"
#include "xiso_extract.h"

static void copy_str(char *dst, size_t dst_sz, const char *src)
{
    size_t n;
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void join_path(char *dst, size_t dst_sz, const char *a, char sep, const char *b)
{
    size_t pos = 0, max_len;
    if (!dst || dst_sz == 0) return;
    max_len = dst_sz - 1;
    if (a) {
        size_t la = strlen(a);
        if (la > max_len) la = max_len;
        if (la > 0) {
            memcpy(dst, a, la);
            pos = la;
        }
    }
    if (pos < max_len)
        dst[pos++] = sep;
    if (b && pos < max_len) {
        size_t lb = strlen(b);
        size_t rem = max_len - pos;
        if (lb > rem) lb = rem;
        if (lb > 0) {
            memcpy(dst + pos, b, lb);
            pos += lb;
        }
    }
    dst[pos] = '\0';
}

static int dir_exists(const char *path)
{
#ifdef _WIN32
    DWORD a = GetFileAttributesA(path);
    return (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
#else
    struct stat st;
    return (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) ? 1 : 0;
#endif
}

static int file_exists(const char *path)
{
#ifdef _WIN32
    DWORD a = GetFileAttributesA(path);
    return (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
#else
    struct stat st;
    return (stat(path, &st) == 0 && S_ISREG(st.st_mode)) ? 1 : 0;
#endif
}

static void make_dir_one(const char *path)
{
#ifdef _WIN32
    CreateDirectoryA(path, NULL);
#else
    mkdir(path, 0755);
#endif
}

static void make_dir_recursive(const char *path)
{
    char tmp[LAUNCHER_PATH_MAX * 2];
    size_t len, i;

    if (!path || !*path) return;
    len = strlen(path);
    if (len >= sizeof(tmp)) return;
    memcpy(tmp, path, len + 1);

    for (i = 0; i < len; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\')
            tmp[i] = CFG_SEP;
    }
    for (i = 1; i < len; i++) {
        if (tmp[i] == CFG_SEP) {
#ifdef _WIN32
            if (i == 2 && tmp[1] == ':') continue; /* drive root like C:\ */
#endif
            tmp[i] = '\0';
            make_dir_one(tmp);
            tmp[i] = CFG_SEP;
        }
    }
    make_dir_one(tmp);
}

static void path_parent(char *path)
{
    char *s = strrchr(path, '\\');
    char *f = strrchr(path, '/');
    if (f && (!s || f > s)) s = f;
    if (s) *s = '\0';
}

static void get_exe_dir(char *out, size_t out_sz)
{
    out[0] = '\0';
#ifdef _WIN32
    GetModuleFileNameA(NULL, out, (DWORD)out_sz);
    path_parent(out);
#elif defined(__APPLE__)
    uint32_t sz = (uint32_t)out_sz;
    if (_NSGetExecutablePath(out, &sz) == 0) {
        out[out_sz - 1] = '\0';
        path_parent(out);
    }
#else
    ssize_t n = readlink("/proc/self/exe", out, out_sz - 1);
    if (n > 0) {
        out[n] = '\0';
        path_parent(out);
    }
#endif
    if (!out[0]) {
#ifdef _WIN32
        GetCurrentDirectoryA((DWORD)out_sz, out);
#else
        if (!getcwd(out, out_sz))
            snprintf(out, out_sz, ".");
#endif
    }
}

static int has_game_xbe(const char *root_dir)
{
    char gdir[LAUNCHER_PATH_MAX * 2];
    char xbe[LAUNCHER_PATH_MAX * 2];
    join_path(gdir, sizeof(gdir), root_dir, CFG_SEP, "game");
    return xiso_find_default_xbe(gdir, xbe, sizeof(xbe));
}

/* Determine a sensible project root:
 * If running from build/Release/ or build/ and parent has game/default.xbe or
 * CMakeLists.txt, use that project root; otherwise use the exe's directory. */
static void detect_base_dir(char *out, size_t out_sz)
{
    char exe_dir[LAUNCHER_PATH_MAX];
    char cand[LAUNCHER_PATH_MAX];
    char probe[LAUNCHER_PATH_MAX * 2];

    get_exe_dir(exe_dir, sizeof(exe_dir));

    /* 1) Executable directory itself already has game/default.xbe or sims_launcher.ini */
    if (has_game_xbe(exe_dir)) { copy_str(out, out_sz, exe_dir); return; }
    snprintf(probe, sizeof(probe), "%s%csims_launcher.ini", exe_dir, CFG_SEP);
    if (file_exists(probe)) { copy_str(out, out_sz, exe_dir); return; }

    /* 2) Check 1 level up (typical POSIX build/ layout) */
    copy_str(cand, sizeof(cand), exe_dir);
    path_parent(cand);
    if (cand[0]) {
        if (has_game_xbe(cand)) { copy_str(out, out_sz, cand); return; }
        snprintf(probe, sizeof(probe), "%s%cCMakeLists.txt", cand, CFG_SEP);
        if (file_exists(probe)) { copy_str(out, out_sz, cand); return; }
    }

    /* 3) Check 2 levels up (typical MSVC build\Release\ layout) */
    path_parent(cand);
    if (cand[0]) {
        if (has_game_xbe(cand)) { copy_str(out, out_sz, cand); return; }
        snprintf(probe, sizeof(probe), "%s%cCMakeLists.txt", cand, CFG_SEP);
        if (file_exists(probe)) { copy_str(out, out_sz, cand); return; }
    }

    /* 4) Current working directory if it has game/default.xbe */
#ifdef _WIN32
    if (GetCurrentDirectoryA((DWORD)sizeof(cand), cand) > 0)
#else
    if (getcwd(cand, sizeof(cand)) != NULL)
#endif
    {
        if (has_game_xbe(cand)) { copy_str(out, out_sz, cand); return; }
    }

    copy_str(out, out_sz, exe_dir);
}

#ifndef _WIN32
static int has_iso_ext(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    return (strcasecmp(dot, ".iso") == 0 || strcasecmp(dot, ".xiso") == 0) ? 1 : 0;
}
#endif

static int find_xbox_iso_in_dir(const char *dir, char *out, size_t out_sz, int *out_exact_match)
{
    char fallback[LAUNCHER_PATH_MAX];
    fallback[0] = '\0';

#ifdef _WIN32
    {
        static const char *k_pats[2] = { "%s\\*.iso", "%s\\*.xiso" };
        char pattern[LAUNCHER_PATH_MAX * 2];
        WIN32_FIND_DATAA fd;
        HANDLE h;
        int p;

        for (p = 0; p < 2; p++) {
            snprintf(pattern, sizeof(pattern), k_pats[p], dir);
            h = FindFirstFileA(pattern, &fd);
            if (h == INVALID_HANDLE_VALUE)
                continue;
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                    char cand[LAUNCHER_PATH_MAX];
                    XisoInfo info;
                    snprintf(cand, sizeof(cand), "%s\\%s", dir, fd.cFileName);
                    if (xiso_inspect(cand, &info)) {
                        if (info.title_id_matches) {
                            snprintf(out, out_sz, "%s", cand);
                            if (out_exact_match) *out_exact_match = 1;
                            FindClose(h);
                            return 1;
                        }
                        if (!fallback[0])
                            snprintf(fallback, sizeof(fallback), "%s", cand);
                    }
                }
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
#else
    {
        DIR *dp = opendir(dir);
        if (dp) {
            struct dirent *de;
            while ((de = readdir(dp)) != NULL) {
                char cand[LAUNCHER_PATH_MAX * 2];
                struct stat st;
                XisoInfo info;
                if (!has_iso_ext(de->d_name)) continue;
                join_path(cand, sizeof(cand), dir, '/', de->d_name);
                if (stat(cand, &st) == 0 && S_ISREG(st.st_mode) && xiso_inspect(cand, &info)) {
                    if (info.title_id_matches) {
                        copy_str(out, out_sz, cand);
                        if (out_exact_match) *out_exact_match = 1;
                        closedir(dp);
                        return 1;
                    }
                    if (!fallback[0])
                        copy_str(fallback, sizeof(fallback), cand);
                }
            }
            closedir(dp);
        }
    }
#endif

    if (fallback[0]) {
        snprintf(out, out_sz, "%s", fallback);
        if (out_exact_match) *out_exact_match = 0;
        return 1;
    }
    return 0;
}

static void detect_nearby_iso(const char *base_dir, char *out, size_t out_sz)
{
    char parent[LAUNCHER_PATH_MAX];
    char fallback[LAUNCHER_PATH_MAX];
    int exact = 0;

    out[0] = '\0';
    fallback[0] = '\0';

    if (find_xbox_iso_in_dir(base_dir, out, out_sz, &exact)) {
        if (exact) return;
        snprintf(fallback, sizeof(fallback), "%s", out);
        out[0] = '\0';
    }

    snprintf(parent, sizeof(parent), "%s", base_dir);
    path_parent(parent);
    if (!parent[0]) {
        if (fallback[0]) snprintf(out, out_sz, "%s", fallback);
        return;
    }

    if (find_xbox_iso_in_dir(parent, out, out_sz, &exact)) {
        if (exact) return;
        if (!fallback[0]) snprintf(fallback, sizeof(fallback), "%s", out);
        out[0] = '\0';
    }

    /* Check immediate subdirectories of parent */
#ifdef _WIN32
    {
        char sub[LAUNCHER_PATH_MAX * 2];
        WIN32_FIND_DATAA fd;
        HANDLE h;
        snprintf(sub, sizeof(sub), "%s\\*", parent);
        h = FindFirstFileA(sub, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                 && strcmp(fd.cFileName, ".") != 0
                 && strcmp(fd.cFileName, "..") != 0) {
                    char child[LAUNCHER_PATH_MAX * 2];
                    snprintf(child, sizeof(child), "%s\\%s", parent, fd.cFileName);
                    if (find_xbox_iso_in_dir(child, out, out_sz, &exact)) {
                        if (exact) { FindClose(h); return; }
                        if (!fallback[0]) snprintf(fallback, sizeof(fallback), "%s", out);
                        out[0] = '\0';
                    }
                }
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
#else
    {
        DIR *dp = opendir(parent);
        if (dp) {
            struct dirent *de;
            while ((de = readdir(dp)) != NULL) {
                char child[LAUNCHER_PATH_MAX * 2];
                struct stat st;
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                    continue;
                snprintf(child, sizeof(child), "%s/%s", parent, de->d_name);
                if (stat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
                    if (find_xbox_iso_in_dir(child, out, out_sz, &exact)) {
                        if (exact) { closedir(dp); return; }
                        if (!fallback[0]) snprintf(fallback, sizeof(fallback), "%s", out);
                        out[0] = '\0';
                    }
                }
            }
            closedir(dp);
        }
    }
#endif

    if (fallback[0])
        snprintf(out, out_sz, "%s", fallback);
}

void launcher_config_defaults(LauncherConfig *cfg, const char *override_ini_path)
{
    char base[LAUNCHER_PATH_MAX];

    memset(cfg, 0, sizeof(*cfg));
    detect_base_dir(base, sizeof(base));

    if (override_ini_path && *override_ini_path)
        copy_str(cfg->config_path, sizeof(cfg->config_path), override_ini_path);
    else
        join_path(cfg->config_path, sizeof(cfg->config_path), base, CFG_SEP, "sims_launcher.ini");

    join_path(cfg->game_dir, sizeof(cfg->game_dir), base, CFG_SEP, "game");
    join_path(cfg->save_dir, sizeof(cfg->save_dir), base, CFG_SEP, "saves");
    detect_nearby_iso(base, cfg->iso_path, sizeof(cfg->iso_path));

    cfg->win_width       = 1280;
    cfg->win_height      = 960;
    cfg->fullscreen      = 0;
    cfg->aspect_stretch  = 0;
    cfg->vsync           = 1;

    cfg->software_gpu    = 0;
    cfg->gpu_vsh         = 1;
    cfg->target_fps      = 30;
    cfg->backface_cull   = 0;
    cfg->vsh_threads     = 0;
    cfg->gpu_profile     = 0;

    cfg->audio_enable    = 1;
    cfg->keyboard_enable = 1;
    cfg->skip_launcher   = 0;
}

#ifndef _WIN32
static void trim_ws(char *s)
{
    size_t len = strlen(s);
    char *p = s;
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static void posix_load_ini(LauncherConfig *cfg, const char *ini_path)
{
    FILE *f = fopen(ini_path, "r");
    char line[LAUNCHER_PATH_MAX + 128];
    char sec[64] = "";
    if (!f) return;

    while (fgets(line, (int)sizeof(line), f)) {
        char *eq, *k, *v;
        trim_ws(line);
        if (!line[0] || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            char *rb = strchr(line, ']');
            if (rb) {
                *rb = '\0';
                copy_str(sec, sizeof(sec), line + 1);
                trim_ws(sec);
            }
            continue;
        }
        eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        k = line; v = eq + 1;
        trim_ws(k); trim_ws(v);

        if (strcasecmp(sec, "Paths") == 0) {
            if (strcasecmp(k, "game_dir") == 0 && v[0]) copy_str(cfg->game_dir, sizeof(cfg->game_dir), v);
            else if (strcasecmp(k, "iso_path") == 0 && v[0]) copy_str(cfg->iso_path, sizeof(cfg->iso_path), v);
            else if (strcasecmp(k, "save_dir") == 0 && v[0]) copy_str(cfg->save_dir, sizeof(cfg->save_dir), v);
        } else if (strcasecmp(sec, "Display") == 0) {
            if (strcasecmp(k, "width") == 0) cfg->win_width = atoi(v);
            else if (strcasecmp(k, "height") == 0) cfg->win_height = atoi(v);
            else if (strcasecmp(k, "fullscreen") == 0) cfg->fullscreen = atoi(v) ? 1 : 0;
            else if (strcasecmp(k, "aspect_stretch") == 0) cfg->aspect_stretch = atoi(v) ? 1 : 0;
            else if (strcasecmp(k, "vsync") == 0) cfg->vsync = atoi(v) ? 1 : 0;
        } else if (strcasecmp(sec, "Graphics") == 0) {
            if (strcasecmp(k, "software_gpu") == 0) cfg->software_gpu = atoi(v) ? 1 : 0;
            else if (strcasecmp(k, "gpu_vsh") == 0) cfg->gpu_vsh = atoi(v) ? 1 : 0;
            else if (strcasecmp(k, "target_fps") == 0) cfg->target_fps = atoi(v);
            else if (strcasecmp(k, "backface_cull") == 0) cfg->backface_cull = atoi(v) ? 1 : 0;
            else if (strcasecmp(k, "vsh_threads") == 0) cfg->vsh_threads = atoi(v);
            else if (strcasecmp(k, "gpu_profile") == 0) cfg->gpu_profile = atoi(v) ? 1 : 0;
        } else if (strcasecmp(sec, "Audio") == 0) {
            if (strcasecmp(k, "audio_enable") == 0) cfg->audio_enable = atoi(v) ? 1 : 0;
        } else if (strcasecmp(sec, "Input") == 0) {
            if (strcasecmp(k, "keyboard_enable") == 0) cfg->keyboard_enable = atoi(v) ? 1 : 0;
        } else if (strcasecmp(sec, "Launcher") == 0) {
            if (strcasecmp(k, "skip_launcher") == 0) cfg->skip_launcher = atoi(v) ? 1 : 0;
        }
    }
    fclose(f);
}
#endif

void launcher_config_load(LauncherConfig *cfg)
{
    const char *ini = cfg->config_path;

    if (file_exists(ini)) {
#ifdef _WIN32
        char buf[LAUNCHER_PATH_MAX];
        GetPrivateProfileStringA("Paths", "game_dir", cfg->game_dir, buf, sizeof(buf), ini);
        if (buf[0]) snprintf(cfg->game_dir, sizeof(cfg->game_dir), "%s", buf);

        GetPrivateProfileStringA("Paths", "iso_path", cfg->iso_path, buf, sizeof(buf), ini);
        if (buf[0]) snprintf(cfg->iso_path, sizeof(cfg->iso_path), "%s", buf);

        GetPrivateProfileStringA("Paths", "save_dir", cfg->save_dir, buf, sizeof(buf), ini);
        if (buf[0]) snprintf(cfg->save_dir, sizeof(cfg->save_dir), "%s", buf);

        cfg->win_width       = (int)GetPrivateProfileIntA("Display", "width", cfg->win_width, ini);
        cfg->win_height      = (int)GetPrivateProfileIntA("Display", "height", cfg->win_height, ini);
        cfg->fullscreen      = GetPrivateProfileIntA("Display", "fullscreen", cfg->fullscreen, ini) ? 1 : 0;
        cfg->aspect_stretch  = GetPrivateProfileIntA("Display", "aspect_stretch", cfg->aspect_stretch, ini) ? 1 : 0;
        cfg->vsync           = GetPrivateProfileIntA("Display", "vsync", cfg->vsync, ini) ? 1 : 0;

        cfg->software_gpu    = GetPrivateProfileIntA("Graphics", "software_gpu", cfg->software_gpu, ini) ? 1 : 0;
        cfg->gpu_vsh         = GetPrivateProfileIntA("Graphics", "gpu_vsh", cfg->gpu_vsh, ini) ? 1 : 0;
        cfg->target_fps      = (int)GetPrivateProfileIntA("Graphics", "target_fps", cfg->target_fps, ini);
        cfg->backface_cull   = GetPrivateProfileIntA("Graphics", "backface_cull", cfg->backface_cull, ini) ? 1 : 0;
        cfg->vsh_threads     = (int)GetPrivateProfileIntA("Graphics", "vsh_threads", cfg->vsh_threads, ini);
        cfg->gpu_profile     = GetPrivateProfileIntA("Graphics", "gpu_profile", cfg->gpu_profile, ini) ? 1 : 0;

        cfg->audio_enable    = GetPrivateProfileIntA("Audio", "audio_enable", cfg->audio_enable, ini) ? 1 : 0;
        cfg->keyboard_enable = GetPrivateProfileIntA("Input", "keyboard_enable", cfg->keyboard_enable, ini) ? 1 : 0;
        cfg->skip_launcher   = GetPrivateProfileIntA("Launcher", "skip_launcher", cfg->skip_launcher, ini) ? 1 : 0;
#else
        posix_load_ini(cfg, ini);
#endif
        if (cfg->win_width < 320 || cfg->win_width > 7680)   cfg->win_width  = 1280;
        if (cfg->win_height < 240 || cfg->win_height > 4320) cfg->win_height = 960;
        if (cfg->target_fps != 30 && cfg->target_fps != 60)  cfg->target_fps = 30;
        if (cfg->vsh_threads < 0 || cfg->vsh_threads > 8)    cfg->vsh_threads = 0;
    }

    if (!dir_exists(cfg->save_dir))
        make_dir_recursive(cfg->save_dir);
}

#ifdef _WIN32
static int write_ini_int(const char *sec, const char *key, int val, const char *ini)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", val);
    return WritePrivateProfileStringA(sec, key, buf, ini) ? 1 : 0;
}
#endif

int launcher_config_save(const LauncherConfig *cfg)
{
    const char *ini = cfg->config_path;
    {
        char parent[LAUNCHER_PATH_MAX];
        copy_str(parent, sizeof(parent), ini);
        path_parent(parent);
        if (parent[0] && !dir_exists(parent))
            make_dir_recursive(parent);
    }
#ifdef _WIN32
    int ok = 1;
    ok &= WritePrivateProfileStringA("Paths", "game_dir", cfg->game_dir, ini) ? 1 : 0;
    ok &= WritePrivateProfileStringA("Paths", "iso_path", cfg->iso_path, ini) ? 1 : 0;
    ok &= WritePrivateProfileStringA("Paths", "save_dir", cfg->save_dir, ini) ? 1 : 0;

    ok &= write_ini_int("Display", "width", cfg->win_width, ini);
    ok &= write_ini_int("Display", "height", cfg->win_height, ini);
    ok &= write_ini_int("Display", "fullscreen", cfg->fullscreen, ini);
    ok &= write_ini_int("Display", "aspect_stretch", cfg->aspect_stretch, ini);
    ok &= write_ini_int("Display", "vsync", cfg->vsync, ini);

    ok &= write_ini_int("Graphics", "software_gpu", cfg->software_gpu, ini);
    ok &= write_ini_int("Graphics", "gpu_vsh", cfg->gpu_vsh, ini);
    ok &= write_ini_int("Graphics", "target_fps", cfg->target_fps, ini);
    ok &= write_ini_int("Graphics", "backface_cull", cfg->backface_cull, ini);
    ok &= write_ini_int("Graphics", "vsh_threads", cfg->vsh_threads, ini);
    ok &= write_ini_int("Graphics", "gpu_profile", cfg->gpu_profile, ini);

    ok &= write_ini_int("Audio", "audio_enable", cfg->audio_enable, ini);
    ok &= write_ini_int("Input", "keyboard_enable", cfg->keyboard_enable, ini);
    ok &= write_ini_int("Launcher", "skip_launcher", cfg->skip_launcher, ini);
    return ok;
#else
    FILE *f = fopen(ini, "w");
    if (!f) return 0;
    fprintf(f,
            "[Paths]\n"
            "game_dir=%s\n"
            "iso_path=%s\n"
            "save_dir=%s\n\n"
            "[Display]\n"
            "width=%d\n"
            "height=%d\n"
            "fullscreen=%d\n"
            "aspect_stretch=%d\n"
            "vsync=%d\n\n"
            "[Graphics]\n"
            "software_gpu=%d\n"
            "gpu_vsh=%d\n"
            "target_fps=%d\n"
            "backface_cull=%d\n"
            "vsh_threads=%d\n"
            "gpu_profile=%d\n\n"
            "[Audio]\n"
            "audio_enable=%d\n\n"
            "[Input]\n"
            "keyboard_enable=%d\n\n"
            "[Launcher]\n"
            "skip_launcher=%d\n",
            cfg->game_dir, cfg->iso_path, cfg->save_dir,
            cfg->win_width, cfg->win_height, cfg->fullscreen, cfg->aspect_stretch, cfg->vsync,
            cfg->software_gpu, cfg->gpu_vsh, cfg->target_fps, cfg->backface_cull,
            cfg->vsh_threads, cfg->gpu_profile,
            cfg->audio_enable, cfg->keyboard_enable, cfg->skip_launcher);
    fclose(f);
    return 1;
#endif
}

static void set_env_if_unset(const char *name, const char *val)
{
    if (!getenv(name)) {
#ifdef _WIN32
        _putenv_s(name, val);
#else
        setenv(name, val, 0);
#endif
    }
}

static void set_env_force(const char *name, const char *val)
{
#ifdef _WIN32
    _putenv_s(name, val);
#else
    setenv(name, val, 1);
#endif
}

void launcher_config_apply_env(const LauncherConfig *cfg)
{
    char buf[32];

    if (cfg->save_dir[0])
        set_env_if_unset("RECOMP_SAVE_DIR", cfg->save_dir);

    snprintf(buf, sizeof(buf), "%d", cfg->win_width);
    set_env_if_unset("RECOMP_WINDOW_WIDTH", buf);
    snprintf(buf, sizeof(buf), "%d", cfg->win_height);
    set_env_if_unset("RECOMP_WINDOW_HEIGHT", buf);

    set_env_if_unset("RECOMP_FULLSCREEN",     cfg->fullscreen ? "1" : "0");
    set_env_if_unset("RECOMP_ASPECT_STRETCH", cfg->aspect_stretch ? "1" : "0");
    set_env_if_unset("RECOMP_VSYNC",          cfg->vsync ? "1" : "0");
    set_env_if_unset("RECOMP_PRESENT_VSYNC",  cfg->vsync ? "1" : "0");

    if (cfg->software_gpu)
        set_env_if_unset("RECOMP_SOFTWARE_GPU", "1");
    if (!cfg->gpu_vsh)
        set_env_if_unset("RECOMP_CPU_VSH", "1");
    if (cfg->target_fps == 60)
        set_env_if_unset("RECOMP_MAX_SWAP_INTERVAL", "1");
    set_env_if_unset("RECOMP_D3D11_CULL", cfg->backface_cull ? "1" : "0");
    if (cfg->vsh_threads > 0) {
        snprintf(buf, sizeof(buf), "%d", cfg->vsh_threads);
        set_env_if_unset("RECOMP_VSH_THREADS", buf);
    }
    if (cfg->gpu_profile)
        set_env_if_unset("RECOMP_GPU_PROFILE", "1");

    /* Keep the emulated MCPX APU / DirectSound handshake active so the title
     * never crashes or stalls on audio init; when disabled, mute host output. */
    set_env_if_unset("RECOMP_AC97_READY", "1");
    if (!cfg->audio_enable)
        set_env_if_unset("RECOMP_AUDIO_MUTE", "1");

    if (cfg->keyboard_enable)
        set_env_if_unset("RECOMP_KEYBOARD", "1");
    else
        set_env_force("RECOMP_KEYBOARD", "0");
}
