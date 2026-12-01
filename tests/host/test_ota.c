/* 원격 갱신 받기 · 검사 (ota.c · sha256.c) 맥 시험
 * 인자 없이: 안에서 만든 파일로 흐름 시험. 인자 <파일.ota> <sha256 hex>: 파이썬(ota_srv.py)이 묶은 파일을 받아 해시가 같은지 대조 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ota.h"

static int g_pass, g_fail;
static void ok(const char *what, int cond)
{
    if (cond) {
        g_pass++;
    } else {
        g_fail++;
        printf("  실패: %s\n", what);
    }
}

#define FL_SIZE (64u * 1024u)
typedef struct {
    uint8_t mem[FL_SIZE];
    int erases, writes, activates;
    int fail_write_at;          /* 이 번째 쓰기에서 실패 (−1 = 안 함) */
    bool sig_ok;
    uint8_t hash[32];
    uint8_t sig[OTA_SIG_LEN];
} fl_t;

static int f_erase(void *c, uint32_t off, uint32_t len)
{
    fl_t *f = c;
    if (off + len > FL_SIZE) return -1;
    memset(f->mem + off, 0xFF, len);
    f->erases++;
    return 0;
}
static int f_write(void *c, uint32_t off, const uint8_t *b, size_t n)
{
    fl_t *f = c;
    if (off + n > FL_SIZE || n % 16u != 0u) return -1;
    if (f->fail_write_at >= 0 && f->writes == f->fail_write_at) return -1;
    for (size_t i = 0; i < n; i++) {
        if (f->mem[off + i] != 0xFFu) return -1;      /* 지운 자리에 한 번만 */
    }
    memcpy(f->mem + off, b, n);
    f->writes++;
    return 0;
}
static int f_read(void *c, uint32_t off, uint8_t *b, size_t n)
{
    fl_t *f = c;
    if (off + n > FL_SIZE) return -1;
    memcpy(b, f->mem + off, n);
    return 0;
}
static int f_verify(void *c, const uint8_t hash[32], const uint8_t sig[OTA_SIG_LEN])
{
    fl_t *f = c;
    memcpy(f->hash, hash, 32);
    memcpy(f->sig, sig, OTA_SIG_LEN);
    return f->sig_ok ? 0 : -1;
}
static int f_activate(void *c)
{
    ((fl_t *)c)->activates++;
    return 0;
}

static fl_t F;
static const ota_ops_t OPS = {f_erase, f_write, f_read, f_verify, f_activate, &F};

static void mk_line(const uint8_t *file, uint16_t idx, char *out)
{
    uint8_t b[2 + OTA_LINE_BYTES];
    b[0] = (uint8_t)(idx >> 8);
    b[1] = (uint8_t)idx;
    memcpy(b + 2, file + (size_t)idx * OTA_LINE_BYTES, OTA_LINE_BYTES);
    int n = snprintf(out, 128, "F,%04X,", idx);
    for (size_t i = 0; i < OTA_LINE_BYTES; i++) {
        n += snprintf(out + n, 128u - (size_t)n, "%02X", b[2 + i]);
    }
    snprintf(out + n, 128u - (size_t)n, ",%04X", ota_crc16(b, sizeof(b)));
}

/* 시험용 파일: bin(n_bin) + 설명 + 서명(아무 값) */
static size_t mk_file(uint8_t *file, size_t n_bin, uint32_t ver, uint8_t board)
{
    for (size_t i = 0; i < n_bin; i++) {
        file[i] = (uint8_t)(i * 7u + (i >> 8));
    }
    uint8_t *m = file + n_bin;
    memcpy(m, "GMOT", 4);
    m[4] = (uint8_t)(ver >> 24); m[5] = (uint8_t)(ver >> 16); m[6] = (uint8_t)(ver >> 8); m[7] = (uint8_t)ver;
    m[8] = (uint8_t)(n_bin >> 24); m[9] = (uint8_t)(n_bin >> 16); m[10] = (uint8_t)(n_bin >> 8); m[11] = (uint8_t)n_bin;
    m[12] = board; m[13] = OTA_FMT; m[14] = 0; m[15] = 0;
    for (size_t i = 0; i < OTA_SIG_LEN; i++) {
        m[16 + i] = (uint8_t)(0xA0u + i);
    }
    return n_bin + OTA_TRAILER_LEN;
}

static void reset_fl(void)
{
    memset(&F, 0, sizeof(F));
    memset(F.mem, 0x00, sizeof(F.mem));     /* 안 지우고 쓰면 걸리게 */
    F.fail_write_at = -1;
    F.sig_ok = true;
}

/* 서버 흉내: 달라는 대로 줄을 줌. drop_every 번째 줄마다 빼먹음 (0 = 안 뺌) */
static uint32_t run_fetch(ota_t *o, const uint8_t *file, uint32_t *now, unsigned drop_every, unsigned max_s)
{
    unsigned served = 0;
    for (unsigned t = 0; t < max_s && (ota_active(o)); t++) {
        (*now)++;
        ota_step(o, *now);
        uint16_t idx;
        uint8_t n;
        if (ota_want(o, &idx, &n, *now)) {
            for (uint8_t i = 0; i < n; i++) {
                served++;
                if (drop_every != 0u && served % drop_every == 0u) {
                    continue;
                }
                char line[128];
                mk_line(file, (uint16_t)(idx + i), line);
                (void)ota_line(o, line, *now);
            }
        }
    }
    return served;
}

static int file_mode(const char *path, const char *want_hex)
{
    static uint8_t file[FL_SIZE];
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        printf("파일을 못 엶: %s\n", path);
        return 1;
    }
    const size_t n = fread(file, 1, sizeof(file), fp);
    fclose(fp);
    reset_fl();
    static ota_t o;
    ota_init(&o, &OPS, file[n - OTA_TRAILER_LEN + 12], 1u);
    const uint32_t ver = (uint32_t)file[n - 76] << 24 | (uint32_t)file[n - 75] << 16 | (uint32_t)file[n - 74] << 8 | file[n - 73];
    uint32_t now = 0;
    if (ota_begin(&o, ver, (uint32_t)n, file[n - OTA_TRAILER_LEN + 12], now) != OTA_E_NONE) {
        printf("시작 못 함\n");
        return 1;
    }
    run_fetch(&o, file, &now, 0u, 100000u);
    char hex[65];
    for (int i = 0; i < 32; i++) {
        snprintf(hex + 2 * i, 3, "%02x", F.hash[i]);
    }
    if (o.state != OTA_READY || strcmp(hex, want_hex) != 0 || memcmp(F.sig, file + n - OTA_SIG_LEN, OTA_SIG_LEN) != 0) {
        printf("파이썬 묶음 대조 실패: 상태 %d · 오류 %d · 해시 %s\n", (int)o.state, (int)o.err, hex);
        return 1;
    }
    printf("  파이썬 묶음(.ota) 받기 · 해시 대조: 통과\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3) {
        return file_mode(argv[1], argv[2]);
    }
    static uint8_t file[FL_SIZE];
    static ota_t o;
    uint32_t now = 100;

    {   /* SHA-256 알려진 값 */
        sha256_t s;
        uint8_t h[32];
        sha256_init(&s);
        sha256_update(&s, (const uint8_t *)"abc", 3);
        sha256_final(&s, h);
        static const uint8_t abc[32] = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
                                        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
        ok("SHA-256(\"abc\")", memcmp(h, abc, 32) == 0);
        sha256_init(&s);
        for (int i = 0; i < 1000; i++) {
            sha256_update(&s, (const uint8_t *)"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 100);
        }
        sha256_final(&s, h);                 /* 'a' 10만 개 */
        static const uint8_t a100k[4] = {0x6d, 0x1c, 0xf2, 0x2d};
        ok("SHA-256('a' × 100000) 앞 4 B", memcmp(h, a100k, 4) == 0);
        ok("CRC-16/CCITT-FALSE(\"123456789\") = 29B1", ota_crc16((const uint8_t *)"123456789", 9) == 0x29B1u);
    }

    const size_t n_bin = 48u * 400u - OTA_TRAILER_LEN;      /* 전체 400 줄 = 19200 B */
    const size_t n = mk_file(file, n_bin, 0x12345678u, 2u);

    {   /* 거절 */
        reset_fl();
        ota_init(&o, &OPS, 2u, 0x11111111u);
        ok("다른 보드용이면 거절", ota_begin(&o, 0x12345678u, (uint32_t)n, 3u, now) == OTA_E_BOARD);
        ok("지금 판과 같으면 거절", ota_begin(&o, 0x11111111u, (uint32_t)n, 2u, now) == OTA_E_VERSION);
        ok("48 의 배수가 아니면 거절", ota_begin(&o, 0x12345678u, (uint32_t)n + 16u, 2u, now) == OTA_E_SIZE);
        ok("너무 크면 거절", ota_begin(&o, 0x12345678u, OTA_MAX_SIZE + 48u, 2u, now) == OTA_E_SIZE);
        ok("꼬리뿐이면 거절", ota_begin(&o, 0x12345678u, 48u, 2u, now) == OTA_E_SIZE);
        ok("거절 뒤엔 쉬는 채", o.state == OTA_IDLE && F.erases == 0);
    }
    {   /* 그대로 받기 */
        reset_fl();
        ota_init(&o, &OPS, 2u, 0x11111111u);
        ok("받기 시작", ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now) == OTA_E_NONE && o.state == OTA_ERASE);
        ok("같은 것을 또 알리면 그대로 이어감", ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now) == OTA_E_NONE && o.state == OTA_ERASE);
        ok("받는 중 다른 판은 거절", ota_begin(&o, 0x22222222u, (uint32_t)n, 2u, now) == OTA_E_BUSY);
        uint16_t idx;
        uint8_t k;
        ok("지우기 전엔 줄을 안 달라고 함", !ota_want(&o, &idx, &k, now));
        const uint32_t served = run_fetch(&o, file, &now, 0u, 2000u);
        ok("다 받고 검사 통과 → 준비됨", o.state == OTA_READY && o.err == OTA_E_NONE);
        ok("플래시 내용 = 파일", memcmp(F.mem, file, n) == 0);
        ok("줄 수만큼만 달라고 함 (400)", served == 400u && o.got == 400u && F.writes == 400);
        ok("16 KB 씩 2번에 지움", F.erases == 2);
        ok("서명 검사에 꼬리의 서명이 감", memcmp(F.sig, file + n - OTA_SIG_LEN, OTA_SIG_LEN) == 0);
        {
            sha256_t s;
            uint8_t h[32];
            sha256_init(&s);
            sha256_update(&s, file, n - OTA_SIG_LEN);
            sha256_final(&s, h);
            ok("해시 = SHA-256(bin ‖ 설명)", memcmp(h, F.hash, 32) == 0);
        }
        ok("진행 100 %", ota_progress(&o) == 100u);
        ok("준비되면 바꾸기", ota_activate(&o) && F.activates == 1);
    }
    {   /* 줄이 빠져도 · 순서가 바뀌어도 */
        reset_fl();
        ota_init(&o, &OPS, 2u, 0x11111111u);
        (void)ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now);
        const uint32_t served = run_fetch(&o, file, &now, 5u, 20000u);     /* 5줄마다 하나 빠짐 */
        ok("5줄마다 하나씩 빠져도 다 받음", o.state == OTA_READY && memcmp(F.mem, file, n) == 0);
        ok("빠진 만큼만 더 달라고 함", served > 400u && served < 520u);
    }
    {
        reset_fl();
        ota_init(&o, &OPS, 2u, 0x11111111u);
        (void)ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now);
        ota_step(&o, ++now);
        ota_step(&o, ++now);
        ok("지우기 끝 → 받는 중", o.state == OTA_FETCH);
        char line[128];
        mk_line(file, 399, line);
        ok("달라고 안 한 뒤쪽 줄도 받음 (순서 상관없음)", ota_line(&o, line, now) && o.got == 1u);
        ok("같은 줄 또 오면 안 씀", !ota_line(&o, line, now) && o.dup_lines == 1u && F.writes == 1);
        mk_line(file, 3, line);
        line[20] = line[20] == '0' ? '1' : '0';
        ok("내용이 깨진 줄은 버림 (CRC)", !ota_line(&o, line, now) && o.bad_lines == 1u);
        mk_line(file, 3, line);
        line[60] = '\0';
        ok("끊긴 줄은 버림", !ota_line(&o, line, now) && o.bad_lines == 2u);
        mk_line(file, 3, line);
        line[30] = 'G';
        ok("hex 가 아닌 줄은 버림", !ota_line(&o, line, now) && o.bad_lines == 3u);
        ok("F 줄이 아니면 셈에도 안 넣음", !ota_line(&o, "HTTP/1.1 200 OK", now) && o.bad_lines == 3u);
        {   /* 줄 번호가 범위를 넘음 — CRC 는 맞게 */
            uint8_t b[2 + OTA_LINE_BYTES] = {0x01, 0x90};       /* 400 */
            int m = snprintf(line, sizeof(line), "F,0190,");
            for (size_t i = 0; i < OTA_LINE_BYTES; i++) m += snprintf(line + m, sizeof(line) - (size_t)m, "00");
            snprintf(line + m, sizeof(line) - (size_t)m, ",%04X", ota_crc16(b, sizeof(b)));
            ok("범위 밖 줄 번호는 버림", !ota_line(&o, line, now) && o.bad_lines == 4u);
        }
        uint16_t idx;
        uint8_t k;
        ok("처음 달라는 것 = 0번부터 16줄", ota_want(&o, &idx, &k, now) && idx == 0u && k == OTA_REQ_LINES);
        ok("대답 오기 전엔 또 안 달라고 함", !ota_want(&o, &idx, &k, now + 3u));
        for (uint16_t i = 0; i < 10; i++) {
            mk_line(file, i, line);
            (void)ota_line(&o, line, now);
        }
        ok("일부만 왔으면 8 s 까지 기다림", !ota_want(&o, &idx, &k, now + 7u));
        ok("8 s 지나면 빠진 데(10번)부터 다시", ota_want(&o, &idx, &k, now + 8u) && idx == 10u && k == OTA_REQ_LINES);
        for (uint16_t i = 10; i < 26; i++) {
            mk_line(file, i, line);
            (void)ota_line(&o, line, now + 8u);
        }
        ok("달라고 한 게 다 오면 바로 다음 것", ota_want(&o, &idx, &k, now + 8u) && idx == 26u);
        now += 8u;
        /* 멈춤 */
        for (uint32_t t = 0; t < OTA_STALL_S - 1u; t++) {
            ota_step(&o, ++now);
        }
        ok("줄이 안 와도 5분 전엔 기다림", o.state == OTA_FETCH);
        ota_step(&o, ++now);
        ok("5분 동안 새 줄이 없으면 그만둠", o.state == OTA_FAILED && o.err == OTA_E_STALL);
        ok("실패한 뒤엔 줄을 안 받음", !ota_line(&o, line, now) && !ota_want(&o, &idx, &k, now));
        ok("실패 뒤 다시 시작할 수 있음", ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now) == OTA_E_NONE && o.state == OTA_ERASE && o.got == 0u);
    }
    {   /* 서명 틀림 */
        reset_fl();
        F.sig_ok = false;
        ota_init(&o, &OPS, 2u, 0x11111111u);
        (void)ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now);
        run_fetch(&o, file, &now, 0u, 2000u);
        ok("서명이 틀리면 실패 · 바꾸기 안 됨", o.state == OTA_FAILED && o.err == OTA_E_SIG && !ota_activate(&o) && F.activates == 0);
    }
    {   /* 꼬리가 알린 것과 다름 */
        static uint8_t f2[FL_SIZE];
        const size_t n2 = mk_file(f2, n_bin, 0x12345678u, 3u);     /* 파일은 보드 3 용인데 */
        reset_fl();
        ota_init(&o, &OPS, 2u, 0x11111111u);
        (void)ota_begin(&o, 0x12345678u, (uint32_t)n2, 2u, now);    /* 보드 2 용이라고 알림 */
        run_fetch(&o, f2, &now, 0u, 2000u);
        ok("꼬리의 보드가 다르면 실패 (서명 검사 전)", o.state == OTA_FAILED && o.err == OTA_E_META);
        const size_t n3 = mk_file(f2, n_bin, 0x99999999u, 2u);
        reset_fl();
        ota_init(&o, &OPS, 2u, 0x11111111u);
        (void)ota_begin(&o, 0x12345678u, (uint32_t)n3, 2u, now);
        run_fetch(&o, f2, &now, 0u, 2000u);
        ok("꼬리의 판이 다르면 실패", o.state == OTA_FAILED && o.err == OTA_E_META);
    }
    {   /* 쓰기 실패 · 그만두기 */
        reset_fl();
        F.fail_write_at = 20;
        ota_init(&o, &OPS, 2u, 0x11111111u);
        (void)ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now);
        run_fetch(&o, file, &now, 0u, 2000u);
        ok("쓰기가 실패하면 그만둠", o.state == OTA_FAILED && o.err == OTA_E_FLASH);
        reset_fl();
        ota_init(&o, &OPS, 2u, 0x11111111u);
        (void)ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now);
        ota_step(&o, ++now);
        ota_abort(&o, OTA_E_ABORT);
        ok("부르는 쪽이 그만둘 수 있음", o.state == OTA_FAILED && o.err == OTA_E_ABORT && !ota_active(&o));
        ota_abort(&o, OTA_E_STALL);
        ok("이미 끝난 것은 그대로", o.err == OTA_E_ABORT);
    }

    {   /* 되돌린 판 거절 (12/1 검수 c-9) */
        reset_fl();
        ota_init(&o, &OPS, 2u, 0x11111111u);
        ota_refuse(&o, 0x12345678u);
        ok("c-9 되돌린 판을 또 알리면 거절 (까닭 12) · 아무것도 안 지움", ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now) == OTA_E_ROLLED &&
           o.state == OTA_IDLE && F.erases == 0);
        ok("c-9 더 옛 판 · 같은 판은 그대로 까닭 3", ota_begin(&o, 0x11111111u, (uint32_t)n, 2u, now) == OTA_E_VERSION);
        ok("c-9 다른 새 판은 받음", ota_begin(&o, 0x12345679u, (uint32_t)n, 2u, now) == OTA_E_NONE && o.state == OTA_ERASE);
        ota_abort(&o, OTA_E_ABORT);
        ok("c-9 받기를 새로 시작해도 거절할 판은 그대로", o.refuse_ver == 0x12345678u &&
           ota_begin(&o, 0x12345678u, (uint32_t)n, 2u, now) == OTA_E_ROLLED);
        ok("c-9 이름", strcmp(ota_err_name(OTA_E_ROLLED), "방금 되돌린 판") == 0);
    }
    {   /* 시험 기한 (12/1 검수 c-8) */
        ok("c-8 10분 전엔 보고가 나가도 기다림", ota_trial_check(OTA_CONFIRM_S - 1u, true) == OTA_TRIAL_WAIT);
        ok("c-8 10분 · 보고 나감 → 확정", ota_trial_check(OTA_CONFIRM_S, true) == OTA_TRIAL_CONFIRM);
        ok("c-8 보고가 안 나가면 30분 전까진 기다림", ota_trial_check(OTA_CONFIRM_S, false) == OTA_TRIAL_WAIT &&
           ota_trial_check(OTA_TRIAL_MAX_S - 1u, false) == OTA_TRIAL_WAIT);
        ok("c-8 30분까지 보고 못 냄 → 다시 켬 (켠 횟수가 세어져 되돌림으로)", ota_trial_check(OTA_TRIAL_MAX_S, false) == OTA_TRIAL_RESET &&
           ota_trial_check(OTA_TRIAL_MAX_S * 10u, false) == OTA_TRIAL_RESET);
        ok("c-8 기한 넘어서라도 보고가 나갔으면 확정", ota_trial_check(OTA_TRIAL_MAX_S + 5u, true) == OTA_TRIAL_CONFIRM);
    }

    printf("%d / %d 통과\n", g_pass, g_pass + g_fail);
    return g_fail == 0 ? 0 : 1;
}
