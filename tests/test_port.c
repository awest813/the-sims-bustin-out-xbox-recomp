/*
 * Cross-Platform Port Unit & Integration Tests (Windows, Linux, macOS)
 *
 * Tests without any copyrighted game assets:
 *   1. Native XISO (XDVDFS) inspector & extractor (synthetic XISO with Default.xbe)
 *   2. Case-insensitive Default.xbe discovery & game directory validation
 *   3. LauncherConfig INI round-trip persistence, clamping & runtime env mapping
 *   4. NV2A PVIDEO YUY2 video overlay scanout & color-key masking
 */

#if !defined(_WIN32)
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <sys/stat.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiso_extract.h"
#include "launcher_config.h"
#include "pvideo_scanout.h"

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg)); \
        g_failures++; \
    } \
} while (0)

static void wr_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static const char *get_tmp_dir(void)
{
#ifdef _WIN32
    static char buf[MAX_PATH];
    DWORD n = GetTempPathA((DWORD)sizeof(buf), buf);
    if (n > 0 && n < sizeof(buf)) {
        if (buf[n - 1] == '\\' || buf[n - 1] == '/') buf[n - 1] = '\0';
        return buf;
    }
    return ".";
#else
    const char *t = getenv("TMPDIR");
    return (t && *t) ? t : "/tmp";
#endif
}

/* Build a minimal valid synthetic Original Xbox XISO containing Default.xbe
 * (intentionally mixed-case to test Linux case-insensitive lookup!) plus 5
 * small data files so xiso_validate_game_dir() passes. */
static int create_synthetic_xiso(const char *path)
{
    enum { SECTOR = 2048, TOTAL_SECTORS = 48 };
    static uint8_t img[SECTOR * TOTAL_SECTORS];
    uint8_t *vol, *dir;
    uint32_t off = 0;
    const char *names[6] = {
        "Default.xbe", "a.arc", "b.arc", "c.arc", "d.arc", "e.arc"
    };
    const uint32_t sectors[6] = { 34, 36, 37, 38, 39, 40 };
    const uint32_t sizes[6]   = { 2048, 32, 32, 32, 32, 32 };
    uint32_t offsets[6];
    int i;
    FILE *f;

    memset(img, 0, sizeof(img));

    /* Sector 32: XDVDFS volume descriptor */
    vol = img + 32 * SECTOR;
    memcpy(vol, "MICROSOFT*XBOX*MEDIA", 20);
    wr_u32(vol + 20, 33u);   /* root dir sector */
    wr_u32(vol + 24, 2048u); /* root dir size */
    memcpy(vol + 0x7EC, "MICROSOFT*XBOX*MEDIA", 20);

    /* Sector 33: Binary search tree of 6 files (right-linked chain for simplicity) */
    dir = img + 33 * SECTOR;
    for (i = 0; i < 6; i++) {
        uint8_t nlen = (uint8_t)strlen(names[i]);
        offsets[i] = off;
        off += (14u + nlen + 3u) & ~3u;
    }
    for (i = 0; i < 6; i++) {
        uint8_t *node = dir + offsets[i];
        uint8_t nlen = (uint8_t)strlen(names[i]);
        wr_u16(node + 0, 0u);
        wr_u16(node + 2, (i + 1 < 6) ? (uint16_t)(offsets[i + 1] / 4u) : 0u);
        wr_u32(node + 4, sectors[i]);
        wr_u32(node + 8, sizes[i]);
        node[12] = 0x20u; /* normal file */
        node[13] = nlen;
        memcpy(node + 14, names[i], nlen);
    }

    /* Sector 34: Synthetic XBE header with Sims Title ID 0x45410043 */
    {
        uint8_t *xbe = img + 34 * SECTOR;
        const char *title = "The Sims: Bustin' Out";
        size_t k;
        memcpy(xbe, "XBEH", 4);
        wr_u32(xbe + 0x104, 0x00010000u); /* base addr */
        wr_u32(xbe + 0x118, 0x00010180u); /* cert addr -> offset 0x180 */
        wr_u32(xbe + 0x180 + 0x08, SIMS_EXPECTED_TITLE_ID);
        for (k = 0; title[k]; k++)
            wr_u16(xbe + 0x180 + 0x0C + k * 2, (uint16_t)(unsigned char)title[k]);
    }

    /* Sectors 36..40: Payload markers */
    for (i = 1; i < 6; i++) {
        uint8_t *p = img + sectors[i] * SECTOR;
        snprintf((char *)p, 32, "SIMS_TEST_FILE_%d", i);
    }

    f = fopen(path, "wb");
    if (!f) return 0;
    if (fwrite(img, 1, sizeof(img), f) != sizeof(img)) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

static void test_xiso_and_case_lookup(void)
{
    const char *tmp = get_tmp_dir();
    char iso_path[512];
    char out_dir[512];
    char xbe_found[640];
    char sample_path[640];
    char err[256];
    XisoInfo info;
    GameDirInfo ginfo;
    FILE *f;
    char buf[32];

#ifdef _WIN32
    snprintf(iso_path, sizeof(iso_path), "%s\\sims_ci_synth.iso", tmp);
    snprintf(out_dir, sizeof(out_dir), "%s\\sims_ci_extracted", tmp);
    snprintf(sample_path, sizeof(sample_path), "%s\\a.arc", out_dir);
#else
    snprintf(iso_path, sizeof(iso_path), "%s/sims_ci_synth.iso", tmp);
    snprintf(out_dir, sizeof(out_dir), "%s/sims_ci_extracted", tmp);
    snprintf(sample_path, sizeof(sample_path), "%s/a.arc", out_dir);
#endif

    CHECK(create_synthetic_xiso(iso_path), "create_synthetic_xiso");
    CHECK(xiso_inspect(iso_path, &info) == 1, "xiso_inspect valid");
    CHECK(info.valid_xiso == 1, "info.valid_xiso");
    CHECK(info.has_default_xbe == 1, "info.has_default_xbe");
    CHECK(info.title_id == SIMS_EXPECTED_TITLE_ID, "info.title_id matches 0x45410043");
    CHECK(info.title_id_matches == 1, "info.title_id_matches");
    CHECK(info.file_count == 6u, "info.file_count == 6");
    CHECK(strcmp(info.title_name, "The Sims: Bustin' Out") == 0, "info.title_name");

    CHECK(xiso_extract_all(iso_path, out_dir, NULL, NULL, NULL, err, sizeof(err)) == 1,
          "xiso_extract_all succeeds");

    /* Case-insensitive Default.xbe lookup (crucial on Linux ext4/btrfs) */
    CHECK(xiso_find_default_xbe(out_dir, xbe_found, sizeof(xbe_found)) == 1,
          "xiso_find_default_xbe finds mixed-case Default.xbe");
    CHECK(xiso_validate_game_dir(out_dir, &ginfo) == 1,
          "xiso_validate_game_dir passes");
    CHECK(ginfo.title_id_matches == 1 && ginfo.has_data_dir == 1,
          "ginfo title_id_matches & has_data_dir");

    /* Verify extracted file bytes */
    memset(buf, 0, sizeof(buf));
    f = fopen(sample_path, "rb");
    CHECK(f != NULL, "extracted a.arc opens");
    if (f) {
        size_t n = fread(buf, 1, 16, f);
        fclose(f);
        CHECK(n == 16 && memcmp(buf, "SIMS_TEST_FILE_1", 16) == 0,
              "extracted payload matches");
    }
}

static void test_launcher_config(void)
{
    const char *tmp = get_tmp_dir();
    char ini_path[512];
    LauncherConfig a, b;
    const char *v;

#ifdef _WIN32
    snprintf(ini_path, sizeof(ini_path), "%s\\sims_ci_nested\\cfg\\sims_ci_launcher.ini", tmp);
#else
    snprintf(ini_path, sizeof(ini_path), "%s/sims_ci_nested/cfg/sims_ci_launcher.ini", tmp);
#endif

    launcher_config_defaults(&a, ini_path);
#ifdef _WIN32
    snprintf(a.save_dir, sizeof(a.save_dir), "%s\\sims_ci_nested\\user\\saves", tmp);
#else
    snprintf(a.save_dir, sizeof(a.save_dir), "%s/sims_ci_nested/user/saves", tmp);
#endif
    a.win_width       = 1920;
    a.win_height      = 1080;
    a.fullscreen      = 1;
    a.aspect_stretch  = 1;
    a.vsync           = 0;
    a.target_fps      = 60;
    a.audio_enable    = 0;
    a.keyboard_enable = 0;

    CHECK(launcher_config_save(&a) == 1, "launcher_config_save succeeds");

    launcher_config_defaults(&b, ini_path);
    launcher_config_load(&b);

    CHECK(b.win_width == 1920 && b.win_height == 1080, "INI width/height round-trip");
    CHECK(b.fullscreen == 1, "INI fullscreen round-trip");
    CHECK(b.aspect_stretch == 1, "INI aspect_stretch round-trip");
    CHECK(b.vsync == 0, "INI vsync round-trip");
    CHECK(b.target_fps == 60, "INI target_fps round-trip");
    CHECK(b.audio_enable == 0, "INI audio_enable round-trip");
    CHECK(b.keyboard_enable == 0, "INI keyboard_enable round-trip");

    launcher_config_apply_env(&b);
    v = getenv("RECOMP_AUDIO_MUTE");
    CHECK(v && strcmp(v, "1") == 0, "RECOMP_AUDIO_MUTE=1 when audio disabled");
    v = getenv("RECOMP_AC97_READY");
    CHECK(v && strcmp(v, "1") == 0, "RECOMP_AC97_READY=1 stays active when muted");
    v = getenv("RECOMP_MAX_SWAP_INTERVAL");
    CHECK(v && strcmp(v, "1") == 0, "RECOMP_MAX_SWAP_INTERVAL=1 for 60 FPS");
    v = getenv("RECOMP_ASPECT_STRETCH");
    CHECK(v && strcmp(v, "1") == 0, "RECOMP_ASPECT_STRETCH=1");
    v = getenv("RECOMP_KEYBOARD");
    CHECK(v && strcmp(v, "0") == 0, "RECOMP_KEYBOARD=0 when keyboard disabled");
}

static void test_pvideo_scanout(void)
{
    uint32_t regs[0x1000 / 4];
    uint8_t yuy2[4 * 4 * 2];
    uint32_t dst[4 * 4];
    int i;

    memset(regs, 0, sizeof(regs));
    memset(dst, 0, sizeof(dst));

    /* Pure white in YUY2: Y=235, U=128, V=128 */
    for (i = 0; i < 4 * 4 * 2; i += 4) {
        yuy2[i + 0] = 235;
        yuy2[i + 1] = 128;
        yuy2[i + 2] = 235;
        yuy2[i + 3] = 128;
    }

    regs[NV_PVIDEO_BUFFER / 4]    = 1u; /* bank 0 active */
    regs[NV_PVIDEO_STOP / 4]      = 0u;
    regs[NV_PVIDEO_LIMIT / 4]     = sizeof(yuy2);
    regs[NV_PVIDEO_OFFSET / 4]    = 0u;
    regs[NV_PVIDEO_SIZE_IN / 4]   = 4u | (4u << 16);
    regs[NV_PVIDEO_POINT_IN / 4]  = 0u;
    regs[NV_PVIDEO_DS_DX / 4]     = 1u << 20;
    regs[NV_PVIDEO_DT_DY / 4]     = 1u << 20;
    regs[NV_PVIDEO_POINT_OUT / 4] = 0u;
    regs[NV_PVIDEO_SIZE_OUT / 4]  = 4u | (4u << 16);
    regs[NV_PVIDEO_FORMAT / 4]    = (4u * 2u) | (1u << 16); /* YUY2, pitch 8 */

    CHECK(pvideo_scanout(regs, yuy2, sizeof(yuy2), dst, 4, 4, 0) == 1,
          "pvideo_scanout active YUY2 succeeds");
    CHECK((dst[0] & 0xFFFFFFu) == 0xFFFFFFu,
          "pvideo_scanout converts white YUY2 to 0xFFFFFF");

    /* Color-key masking: only pixels matching color key get overwritten */
    for (i = 0; i < 16; i++) dst[i] = 0xFF112233u;
    dst[5] = 0xFFAA5500u;
    regs[NV_PVIDEO_FORMAT / 4] |= NV_PVIDEO_FORMAT_DISPLAY;
    regs[NV_PVIDEO_COLOR_KEY / 4] = 0x00AA5500u;
    CHECK(pvideo_scanout(regs, yuy2, sizeof(yuy2), dst, 4, 4, 0) == 1,
          "pvideo_scanout color-key pass succeeds");
    CHECK(dst[0] == 0xFF112233u, "non-key pixel preserved");
    CHECK((dst[5] & 0xFFFFFFu) == 0xFFFFFFu, "color-key pixel replaced");

    /* Stopped overlay must return 0 */
    regs[NV_PVIDEO_STOP / 4] = 1u;
    CHECK(pvideo_scanout(regs, yuy2, sizeof(yuy2), dst, 4, 4, 0) == 0,
          "pvideo_scanout rejects stopped overlay");
}

int main(void)
{
    test_xiso_and_case_lookup();
    test_launcher_config();
    test_pvideo_scanout();

    if (g_failures > 0) {
        fprintf(stderr, "[TEST] %d failure(s) detected!\n", g_failures);
        return 1;
    }
    printf("[TEST] All cross-platform port unit tests passed (XISO, case-insensitive XBE, INI/env, PVIDEO).\n");
    return 0;
}
