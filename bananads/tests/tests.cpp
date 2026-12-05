// Host tests for BananaDS's own parts (no ROM needed): settings, the Wi-Fi DNS bridge, the MAC, the mic gate.
// Built and run by CMake's `ctest` (or ./bananads-tests).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <vector>
#include <unistd.h>

#include "config.h"
#include "emu.h"
#include "ffspeed.h"
#include "mic.h"
#include "wifi.h"

using namespace bananads;

static int fails = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++;                                                     \
        }                                                                \
    } while (0)

static void test_config() {
    Config c;
    CHECK(c.set_line("wifi.dns = altwfc"));
    CHECK(c.set_line("# a comment"));
    CHECK(c.set_line("mic.threshold=\"0.03\""));
    CHECK(!c.set_line("no equals sign"));
    CHECK(c.str("wifi.dns") == "altwfc");
    CHECK(std::fabs(c.real("mic.threshold", 1) - 0.03) < 1e-9);
    CHECK(c.num("missing", 7) == 7);
    CHECK(Config::env_name("mic.hold_ms") == "BANANADS_MIC_HOLD_MS");
    setenv("BANANADS_WIFI_DNS", "wiilink", 1);
    CHECK(c.str("wifi.dns") == "wiilink");  // the environment wins over the file
    unsetenv("BANANADS_WIFI_DNS");
    c.set("jit", "off");
    CHECK(!c.flag("jit", true));
    c.set("jit", "maybe");
    CHECK(c.flag("jit", true));  // not a flag: the default
}

static void test_wifi_names() {
    CHECK(wfc_dns_address("kaeru") == 0xB23E2BD4);    // 178.62.43.212
    CHECK(wfc_dns_address("altwfc") == 0xAC6858ED);   // 172.104.88.237
    CHECK(wfc_dns_address("wiilink") == 0xA7EBE524);  // 167.235.229.36
    CHECK(wfc_dns_address("1.2.3.4") == 0x01020304);
    CHECK(wfc_dns_address("system") == 0);
    CHECK(wfc_dns_address("nonsense") == 0xFFFFFFFF);

    auto a = wifi_mac_from_id("4c4c4544004e4b10805ab4c04f4e3432");
    auto b = wifi_mac_from_id("0123456789abcdef0123456789abcdef");
    CHECK(a[0] == 0x00 && a[1] == 0x09 && a[2] == 0xBF);  // Nintendo's prefix
    CHECK(a != b);                                           // two handhelds, two MACs
    CHECK(a == wifi_mac_from_id("4c4c4544004e4b10805ab4c04f4e3432"));  // and the same one every start
}

static uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

static void test_dns_frames() {
    // A DNS query from the DS (10.64.0.16:1234) to slirp's DNS (10.64.0.2:53).
    uint8_t q[14 + 20 + 8 + 12] = {};
    const uint8_t dsmac[6] = {0x00, 0x09, 0xBF, 1, 2, 3};
    memcpy(q, WfcDns::kSlirpMAC, 6);
    memcpy(q + 6, dsmac, 6);
    q[12] = 0x08;
    uint8_t* ip = q + 14;
    ip[0] = 0x45;
    ip[9] = 17;
    ip[12] = 10, ip[13] = 64, ip[14] = 0, ip[15] = 16;
    ip[16] = 10, ip[17] = 64, ip[18] = 0, ip[19] = 2;
    uint8_t* udp = ip + 20;
    udp[0] = 0x04, udp[1] = 0xD2;
    udp[3] = 53;
    udp[5] = 8 + 12;
    CHECK(WfcDns::is_dns_query(q, sizeof q));
    udp[3] = 54;
    CHECK(!WfcDns::is_dns_query(q, sizeof q));  // not DNS
    udp[3] = 53;
    ip[19] = 3;
    CHECK(!WfcDns::is_dns_query(q, sizeof q));  // not to slirp's DNS
    CHECK(!WfcDns::is_dns_query(q, 30));         // too short

    uint8_t answer[40];
    for (int i = 0; i < 40; i++) answer[i] = (uint8_t)i;
    uint8_t f[200];
    int n = WfcDns::build_reply(f, sizeof f, dsmac, 0x0A400010, 1234, answer, 40);
    CHECK(n == 14 + 20 + 8 + 40);
    CHECK(!memcmp(f, dsmac, 6));
    CHECK(!memcmp(f + 6, WfcDns::kSlirpMAC, 6));
    CHECK(be16(f + 14 + 2) == 20 + 8 + 40);
    uint32_t sum = 0;  // a valid IPv4 header sums to 0xFFFF
    for (int i = 0; i < 20; i += 2) sum += be16(f + 14 + i);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    CHECK(sum == 0xFFFF);
    CHECK(be16(f + 34) == 53 && be16(f + 36) == 1234);
    CHECK(!memcmp(f + 42, answer, 40));
    CHECK(WfcDns::build_reply(f, 50, dsmac, 1, 1, answer, 40) == 0);  // doesn't fit
}

// Feeds `blocks` blocks of 1024 samples: noise at `level` (full scale 1) plus a speaker output at `out`.
static int feed(Mic& m, int blocks, double level, double out, uint32_t& seed) {
    std::vector<int16_t> in(1024), spk(512), got(4096);
    int nonzero = 0;
    for (int b = 0; b < blocks; b++) {
        for (auto& s : spk) s = (int16_t)(out * 32767 * ((b + (&s - spk.data())) % 2 ? 1 : -1));
        // A 1024-sample block at 44.1 kHz is ~23 ms: the sound thread hands over four 256-frame chunks meanwhile.
        for (int c = 0; c < 4; c++) m.note_output(spk.data(), (int)spk.size());
        for (auto& s : in) {
            seed = seed * 1664525u + 1013904223u;
            double v = level * 32767 * ((int32_t)seed / 2147483648.0) * 1.7320508;  // uniform: RMS = level
            s = (int16_t)std::max(-32768.0, std::min(32767.0, v));
        }
        m.push(in.data(), (int)in.size(), 44100);
        int n = m.read(got.data(), (int)got.size());
        for (int i = 0; i < n; i++) nonzero += got[i] != 0;
    }
    return nonzero;
}

static void test_mic() {
    uint32_t seed = 1;
    {
        Mic m;  // default gate, threshold 0.15
        CHECK(feed(m, 70, 0.005, 0, seed) == 0);  // learning the floor, then a quiet room: the game hears silence
        CHECK(feed(m, 5, 0.6, 0, seed) > 0);      // a blow: it hears it
        CHECK(m.meter().open);
        feed(m, 30, 0.005, 0, seed);              // quiet again: closes after the hold
        CHECK(!m.meter().open);
    }
    {
        Mic m;
        feed(m, 70, 0.005, 0, seed);
        // The game's own sound leaking into the mic, louder than the threshold alone (0.4 of the speaker's level):
        // learned in the first blocks, then kept out.
        feed(m, 60, 0.2, 0.5, seed);
        CHECK(feed(m, 40, 0.25, 0.6, seed) == 0);
        // Someone blowing while the game plays: still heard.
        int heard = feed(m, 5, 0.6, 0.2, seed);
        if (!heard) fprintf(stderr, "  meter: level %.3f floor %.3f bar %.3f\n", m.meter().level, m.meter().floor, m.meter().bar);
        CHECK(heard > 0);
    }
    {
        // BananaOS #14 (Nintendogs): speech on the RG DS Plus. The rk817 at its 18 dB gain gives a ~0.0001 noise floor
        // (measured: -77 dBFS) and speech far below a blow; at Settings' Medium the game must hear a voice at 0.008
        // (-42 dBFS), not only a blow. Before mic.gain the gate wanted floor + 0.05 and gave the game silence.
        Mic m;
        feed(m, 70, 0.0001, 0, seed);
        std::vector<int16_t> in(1024), got(4096);
        int heard = 0;
        double sum = 0;
        for (int b = 0; b < 10; b++) {
            for (size_t i = 0; i < in.size(); i++)
                in[i] = (int16_t)(0.008 * 1.4142 * 32767 * std::sin(2 * M_PI * 300 * (b * 1024 + i) / 44100.0));
            m.push(in.data(), (int)in.size(), 44100);
            int n = m.read(got.data(), (int)got.size());
            for (int i = 0; i < n; i++) heard += got[i] != 0, sum += (double)got[i] * got[i];
        }
        if (!heard) fprintf(stderr, "  speech: level %.4f floor %.4f bar %.4f\n", m.meter().level, m.meter().floor, m.meter().bar);
        CHECK(heard > 0);
        // and loud enough to count: the game gets it with the gain (10x: ~0.08 RMS), as a DS's own mic amp would
        CHECK(heard > 0 && std::sqrt(sum / heard) / 32768.0 > 0.05);
    }
    {
        // a blow at the gain: clipped to full scale, never wrapped round to the other sign
        Mic m;
        feed(m, 70, 0.0001, 0, seed);
        std::vector<int16_t> in(1024, 20000), got(4096);
        int wrapped = 0, n = 0;
        for (int b = 0; b < 4; b++) {
            m.push(in.data(), (int)in.size(), 44100);
            n = m.read(got.data(), (int)got.size());
        }
        // (the DC high-pass lets a held level sag; the first block after the step is what a sign wrap would show in)
        for (int i = 0; i < n; i++) wrapped += got[i] < -100;
        CHECK(wrapped == 0);
    }
    {
        MicTuning t;
        t.threshold = 0;  // gate off: everything passes
        Mic m(t);
        CHECK(feed(m, 3, 0.01, 0, seed) > 0);
    }
    {
        Mic m;
        m.blow(100);  // the menu's Blow, without a mic
        std::vector<int16_t> got(8192);
        int n = m.read(got.data(), (int)got.size());
        CHECK(n == (int)(100 * Mic::kDSRate / 1000));
        double sum = 0;
        for (int i = 0; i < n; i++) sum += (double)got[i] * got[i];
        CHECK(std::sqrt(sum / n) > 2000);  // loud enough for a game's blow check
        CHECK(m.read(got.data(), 100) == 0);
    }
    {
        Mic m;  // resampling: 44.1 kHz in, ~47.7 kHz out
        MicTuning t;
        t.threshold = 0;
        m.set_tuning(t);
        std::vector<int16_t> in(1024, 1000), got(60000);
        int n = 0;
        for (int i = 0; i < 43; i++) {  // a second, read as it comes (as the emulator does)
            m.push(in.data(), (int)in.size(), 44100);
            n += m.read(got.data(), (int)got.size());
        }
        CHECK(std::abs(n - (int)(44032 * Mic::kDSRate / 44100)) < 64);
    }
    {
        Mic m;  // a second recorded while the game reads nothing: it then gets the newest kMaxLag samples, not
        MicTuning t;  // the whole second late
        t.threshold = 0;
        m.set_tuning(t);
        std::vector<int16_t> in(44100, 1000), got(60000);
        m.push(in.data(), (int)in.size(), 44100);
        CHECK(m.read(got.data(), (int)got.size()) == Mic::kMaxLag);
        CHECK(m.read(got.data(), (int)got.size()) == 0);
    }
}

// kms.ff_speed as the in-game menu saves it ("max" for Max) and as numbers (BananaLinux: Max came back as 2x)
static void test_ff_speed() {
    CHECK(ff_speed_of("max") == 99);
    CHECK(ff_speed_of("3") == 3);
    CHECK(ff_speed_of("2") == 2);
    CHECK(ff_speed_of("99") == 99);
    CHECK(ff_speed_of("4") == 99);
    CHECK(ff_speed_of("") == 2);
    CHECK(ff_speed_of("fast") == 2);
}

// DSiWare saves (R043): an external save of the wrong length must not replace the NAND's, and an export must never
// leave half a save where the good one was.
static std::string read_bytes(const std::string& path) {
    std::string out;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
        fclose(f);
    }
    return out;
}

static bool write_bytes(const std::string& path, size_t n, char c) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    std::vector<char> b(n, c);
    const bool ok = n == 0 || fwrite(b.data(), 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

static bool write_str(const std::string& path, const std::string& b) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = b.empty() || fwrite(b.data(), 1, b.size(), f) == b.size();
    return fclose(f) == 0 && ok;
}

// the bytes are in one of the files of the folder (a save that was replaced is kept beside the new one)
static bool bytes_in_dir(const std::string& dir, const std::string& bytes) {
    DIR* dp = opendir(dir.c_str());
    if (!dp) return false;
    bool found = false;
    while (dirent* e = readdir(dp)) {
        if (read_bytes(dir + "/" + e->d_name) == bytes) {
            found = true;
            break;
        }
    }
    closedir(dp);
    return found;
}

static void test_dsi_saves() {
    char dir_tmpl[] = "/tmp/bananads-save-test-XXXXXX";
    char* dir = mkdtemp(dir_tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string d = dir;
    const std::string save = d + "/game.public.sav";
    const std::string tmp = save + ".tmp";
    const uint32_t full = 0x2000, half = full / 2;

    uint64_t actual = 1;
    CHECK(!dsi_save_file_ok(save, full));  // no file: nothing to import
    CHECK(write_bytes(save, 0, 0));
    CHECK(!dsi_save_file_ok(save, full, &actual));
    CHECK(actual == 0);  // a zero-length export is not this title's save
    CHECK(write_bytes(save, half, 'h'));
    CHECK(!dsi_save_file_ok(save, full, &actual));
    CHECK(actual == half);  // half of one isn't either
    CHECK(write_bytes(save, full, 'f'));
    CHECK(dsi_save_file_ok(save, full, &actual));
    CHECK(actual == full);
    CHECK(!dsi_save_file_ok(save, full + 1));  // nor is a longer file
    CHECK(!dsi_save_file_ok(save, 0));         // a title with no public save takes none

    // Until the whole save is in the temporary, the old file stays; a failure leaves no partial destination and
    // moves nothing aside.
    CHECK(write_bytes(save, 3, 'o'));  // a file this title never wrote
    const std::string bak = save + ".bak", rej = save + ".rejected";
    CHECK(!dsi_save_export_atomic(save, full, [&](const std::string& t) {
        return write_bytes(t, full, 'n') && false;  // the write failed after writing a whole save
    }));
    CHECK(read_bytes(save) == std::string(3, 'o'));
    CHECK(access(tmp.c_str(), F_OK) != 0);
    CHECK(access(bak.c_str(), F_OK) != 0);
    CHECK(access(rej.c_str(), F_OK) != 0);
    CHECK(!dsi_save_export_atomic(save, full, [&](const std::string& t) { return write_bytes(t, half, 'n'); }));
    CHECK(read_bytes(save) == std::string(3, 'o'));
    CHECK(access(tmp.c_str(), F_OK) != 0);
    CHECK(access(rej.c_str(), F_OK) != 0);
    // A good export replaces it, and a file the title never wrote goes to a name no export rotates: ".bak" is the
    // previous save of this title and the next export overwrites it.
    std::string kept_as;
    CHECK(dsi_save_export_atomic(save, full, [&](const std::string& t) { return write_bytes(t, full, 'n'); }, &kept_as));
    CHECK(read_bytes(save) == std::string(full, 'n'));
    CHECK(kept_as == rej);
    CHECK(read_bytes(rej) == std::string(3, 'o'));
    CHECK(access(bak.c_str(), F_OK) != 0);
    CHECK(access(tmp.c_str(), F_OK) != 0);
    // The next one replaces a save of this title's own length: that one becomes ".bak", and ".rejected" stays.
    CHECK(dsi_save_export_atomic(save, full, [&](const std::string& t) { return write_bytes(t, full, 'm'); }, &kept_as));
    CHECK(read_bytes(save) == std::string(full, 'm'));
    CHECK(kept_as == bak);
    CHECK(read_bytes(bak) == std::string(full, 'n'));
    CHECK(read_bytes(rej) == std::string(3, 'o'));
    bool called = false;
    CHECK(!dsi_save_export_atomic(save, 0, [&](const std::string&) { called = true; return true; }));
    CHECK(!called);
    // a first save has nothing to keep aside
    unlink(save.c_str());
    unlink(bak.c_str());
    unlink(rej.c_str());
    CHECK(dsi_save_export_atomic(save, full, [&](const std::string& t) { return write_bytes(t, full, 'z'); }));
    CHECK(read_bytes(save) == std::string(full, 'z'));
    CHECK(access(bak.c_str(), F_OK) != 0);
    CHECK(access(rej.c_str(), F_OK) != 0);

    unlink(save.c_str());
    rmdir(d.c_str());
}

// The whole lifecycle, more than once (R043): an external save of the wrong length is refused at the setup, the game
// plays on the NAND's own save, and the export at the quit must not destroy the user's file -- not in the first
// session and not in any later one. The first correction kept it for exactly one session, because every successful
// export rotated ".bak" over it, so this runs several import -> play -> quit -> export cycles.
static void test_dsi_save_cycles() {
    char dir_tmpl[] = "/tmp/bananads-save-rt-XXXXXX";
    char* dir = mkdtemp(dir_tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string d = dir;
    const std::string save = d + "/game.public.sav", kept = save + ".rejected";
    const uint32_t title_size = 0x2000;  // the title header's save size
    const size_t other = 0x1000;         // the user's file: of another tool's making, of another length
    const std::string user(other, 'u');  // the user's only copy

    CHECK(write_str(save, user));

    std::string nand(title_size, '\0');  // the NAND's save, as the game found it: blank
    for (int session = 1; session <= 5; session++) {
        // the setup: the external file is not this title's save, so it is not imported and the NAND's save is kept
        uint64_t actual = 0;
        const bool admitted = dsi_save_file_ok(save, title_size, &actual);
        if (admitted) nand = read_bytes(save);
        if (session == 1) {
            CHECK(!admitted);
            CHECK(actual == other);                       // the file was measured, not taken
            CHECK(nand == std::string(title_size, '\0'));  // the NAND's save is as it was
        }
        // the game plays: it writes its own save into the NAND (a different one every session)
        nand.assign(title_size, (char)('a' + session - 1));
        // the export at the quit
        std::string kept_as;
        CHECK(dsi_save_export_atomic(
            save, title_size, [&](const std::string& tmp) { return write_str(tmp, nand); }, &kept_as));
        CHECK(read_bytes(save) == nand);  // the game's save is in place
        CHECK(access((save + ".tmp").c_str(), F_OK) != 0);
        // the user's bytes must still be recoverable in every session, byte for byte
        CHECK(bytes_in_dir(d, user));
        CHECK(read_bytes(kept) == user);
    }

    // A foreign file the setup never even looked at -- older than the NAND's copy, so the import gate is skipped --
    // is still the export's to preserve: nothing may destroy it either.
    const std::string save2 = d + "/other.public.sav";
    const std::string user2(0x800, 'v');
    CHECK(write_str(save2, user2));
    for (int session = 1; session <= 3; session++) {
        const std::string nand2(title_size, (char)('x' + session - 1));
        CHECK(dsi_save_export_atomic(save2, title_size, [&](const std::string& tmp) { return write_str(tmp, nand2); }));
        CHECK(read_bytes(save2) == nand2);
        CHECK(bytes_in_dir(d, user2));
    }
    CHECK(read_bytes(save2 + ".rejected") == user2);

    // A second foreign file, later, must not overwrite the copy already kept.
    const std::string second(other, 'w');
    CHECK(write_str(save, second));
    std::string kept_as;
    CHECK(dsi_save_export_atomic(
        save, title_size, [&](const std::string& tmp) { return write_str(tmp, std::string(title_size, 'q')); },
        &kept_as));
    CHECK(kept_as == save + ".rejected.1");
    CHECK(read_bytes(kept) == user);  // the first copy is untouched
    CHECK(read_bytes(save + ".rejected.1") == second);

    for (const char* n : {"/game.public.sav", "/game.public.sav.bak", "/game.public.sav.rejected",
                          "/game.public.sav.rejected.1", "/other.public.sav", "/other.public.sav.bak",
                          "/other.public.sav.rejected"})
        unlink((d + n).c_str());
    rmdir(d.c_str());
}

int main() {
    test_config();
    test_wifi_names();
    test_dns_frames();
    test_mic();
    test_ff_speed();
    test_dsi_saves();
    test_dsi_save_cycles();
    if (fails) {
        fprintf(stderr, "%d check(s) failed\n", fails);
        return 1;
    }
    printf("all BananaDS host tests passed\n");
    return 0;
}
