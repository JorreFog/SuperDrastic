// Host tests for BananaDS's own parts (no ROM needed): settings, the Wi-Fi DNS bridge, the MAC, the mic gate.
// Built and run by CMake's `ctest` (or ./bananads-tests).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

#include "config.h"
#include "ffspeed.h"
extern "C" {
#include "lang.h"  // (the menu's language, as menu.c has it)
}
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

// the in-game Fast-forward row: the live state (Off, 2x, 3x, Max) and, while it is off, the speed saved for
// the next launch and for the hotkey (frontend_kms mh_opt_get / mh_opt_value_name / mh_opt_set, through ffspeed.h)
static void test_ff_menu() {
    static const int speeds[4] = {0, 2, 3, 99};  // the menu's Fast-forward values: Off, 2x, 3x, Max
    char label[32];
    // at a relaunch fast-forward is off: the row is Off, not the saved speed
    CHECK(ff_menu_value(speeds, 0) == 0);
    CHECK(ff_menu_value(speeds, speeds[3]) == 3);  // (Max is a value of the row, so the menu can still pick it)
    CHECK(ff_menu_value(speeds, 0) != ff_menu_value(speeds, speeds[3]));  // (the row is not the saved speed yet)
    CHECK(ff_menu_value(speeds, ff_speed_of("max")) == 3);  // (the saved "max" is the row's Max)
    // while it is off, the label names the speed saved for the next launch and for the hotkey
    ff_menu_label(label, sizeof label, speeds, 0, speeds[3]);
    CHECK(strcmp(label, "Off (Max saved)") == 0);
    ff_menu_label(label, sizeof label, speeds, 0, speeds[1]);
    CHECK(strcmp(label, "Off (2x saved)") == 0);
    ff_menu_label(label, sizeof label, speeds, 0, speeds[2]);
    CHECK(strcmp(label, "Off (3x saved)") == 0);
    // the hotkey or the row turns it on: the row follows the live speed
    CHECK(ff_menu_value(speeds, speeds[1]) == 1);
    CHECK(ff_menu_value(speeds, speeds[2]) == 2);
    CHECK(ff_menu_value(speeds, speeds[3]) == 3);
    ff_menu_label(label, sizeof label, speeds, 1, speeds[3]);
    CHECK(strcmp(label, "2x") == 0);
    ff_menu_label(label, sizeof label, speeds, 2, speeds[3]);
    CHECK(strcmp(label, "3x") == 0);
    ff_menu_label(label, sizeof label, speeds, 3, speeds[3]);
    CHECK(strcmp(label, "Max") == 0);
    // after a toggle-off (F + X, or R2 let go) the live state is off again: the same label as at a relaunch
    ff_menu_label(label, sizeof label, speeds, 0, speeds[3]);
    CHECK(strcmp(label, "Off (Max saved)") == 0);
    // the row's values: Off, 2x, 3x, Max, and the speed each one fast-forwards at
    CHECK(ff_menu_speed(speeds, 0) == 0);
    CHECK(ff_menu_speed(speeds, 1) == 2);
    CHECK(ff_menu_speed(speeds, 2) == 3);
    CHECK(ff_menu_speed(speeds, 3) == 99);
    char name[16];
    ff_menu_name(name, sizeof name, speeds, 0);
    CHECK(strcmp(name, "Off") == 0);
    ff_menu_name(name, sizeof name, speeds, 1);
    CHECK(strcmp(name, "2x") == 0);
    ff_menu_name(name, sizeof name, speeds, 2);
    CHECK(strcmp(name, "3x") == 0);
    ff_menu_name(name, sizeof name, speeds, 3);
    CHECK(strcmp(name, "Max") == 0);
    // every value fast-forwards at the speed it names, and reads back as itself
    for (int v = 1; v < 4; v++) CHECK(ff_menu_value(speeds, ff_menu_speed(speeds, v)) == v);
    // choosing a speed fast-forwards at it and saves it for the next launch; choosing Off only stops fast-forward for
    // this game, so the speed that is saved stays saved
    const FfChoice max = ff_menu_choose(speeds, 3);
    CHECK(max.speed == 99 && max.save == 99);
    const FfChoice three = ff_menu_choose(speeds, 2);
    CHECK(three.speed == 3 && three.save == 3);
    const FfChoice off = ff_menu_choose(speeds, 0);
    CHECK(off.speed == 0 && off.save == 0);
}

// the row's label in a language: it is built at runtime, so no table can hold it; it is looked up as a whole, else
// from its pieces, and the menu's own lookup of the value name must then leave the finished line alone. lang_init
// loads a language once per process, so each language runs in a child. `back` gets what the menu's lookup
// (lang_tr of the value name, menu.c) gives back for the label.
static bool label_in_language(const char* dir, const char* code, int value, int saved, char* out, size_t n,
                              char* back, size_t nb) {
    int fds[2];
    if (pipe(fds) != 0) return false;
    const pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return false; }
    if (pid == 0) {
        close(fds[0]);
        setenv("BANANA_LANGUAGE", code, 1);
        setenv("BANANA_LANG_DIR", dir, 1);
        lang_init("bananads");
        static const int speeds[4] = {0, 2, 3, 99};
        char label[FF_MENU_LABEL_MAX], buf[2 * FF_MENU_LABEL_MAX + 4];
        ff_menu_label_tr(label, sizeof label, speeds, value, saved, lang_tr, lang_keep);
        const int len = snprintf(buf, sizeof buf, "%s\n%s\n", label, lang_tr(label));
        if (len > 0 && write(fds[1], buf, (size_t)len) < 0) {}
        _exit(0);
    }
    close(fds[1]);
    char buf[2 * FF_MENU_LABEL_MAX + 4] = {0};
    const ssize_t got = read(fds[0], buf, sizeof buf - 1);
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (got <= 0) return false;
    char* nl = strchr(buf, '\n');
    if (!nl) return false;
    *nl = 0;
    char* second = nl + 1;
    if (char* nl2 = strchr(second, '\n')) *nl2 = 0;
    snprintf(out, n, "%s", buf);
    snprintf(back, nb, "%s", second);
    return true;
}

static bool write_text_file(const std::string& path, const std::string& text) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    return fclose(f) == 0 && ok;
}

// R065: no language may be left with an English Fast-forward row. The row's label is built at runtime ("Off (Max
// saved)"), which no table holds, so it is looked up here: as a whole when a language has a row for it, else from its
// pieces -- and the words the row is built from ("Off", "Max") are in every language's table.
static void test_ff_menu_language() {
    char dir_tmpl[] = "/tmp/bananads-lang-XXXXXX";
    char* dir = mkdtemp(dir_tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string d = dir;
    // a row for the composed line in a language whose words run long: the line is drawn whole, not cut short
    CHECK(write_text_file(d + "/ww.tsv", "bananads\t\tOff\tВыкл\nbananads\t\tMax\tМакс\n"
                                         "bananads\t\tOff (%s saved)\tВыкл (сохранена скорость %s)\n"));
    // an exact row for the English line, and no pattern
    CHECK(write_text_file(d + "/vv.tsv",
                          "bananads\t\tOff\tVVOFF\nbananads\t\tMax\tVVMAX\nbananads\t\tOff (Max saved)\tVVWHOLE\n"));
    // a language with the two words the row is built from and no row for the composed line: every language today
    CHECK(write_text_file(d + "/zz.tsv", "bananads\t\tOff\tZZOFF\nbananads\t\tMax\tZZMAX\n"));
    // a language that has a row for the composed line, as a pattern (one row translates every saved speed)
    CHECK(write_text_file(d + "/yy.tsv",
                          "bananads\t\tOff\tYYOFF\nbananads\t\tMax\tYYMAX\nbananads\t\tOff (%s saved)\tYYOFF %s YYSAVED\n"));
    // a language whose own words, put together, would match a row of its own if the finished line were looked up
    // again: a line the frontend composed is drawn as it is
    CHECK(write_text_file(d + "/xx.tsv",
                          "bananads\t\tOff\tXXOFF\nbananads\t\tMax\tXXMAX\nbananads\t\tXXOFF (%s)\tXXROW %s XXEND\n"));

    char label[64], back[64];
    // English: the line as it is
    CHECK(label_in_language(d.c_str(), "en", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "Off (Max saved)") == 0);
    // a language with the words but no row for the line: both translated, no English word left in the row
    CHECK(label_in_language(d.c_str(), "zz", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "ZZOFF (ZZMAX)") == 0);
    CHECK(strstr(label, "saved") == nullptr);
    CHECK(strcmp(back, label) == 0);  // the menu's own lookup gives the finished line back unchanged
    // at another saved speed too; and a live value is one piece, which the menu translates itself
    CHECK(label_in_language(d.c_str(), "zz", 0, 2, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "ZZOFF (2x)") == 0);
    CHECK(label_in_language(d.c_str(), "zz", 3, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "Max") == 0);
    CHECK(strcmp(back, "ZZMAX") == 0);
    // a language with a row for the line: one piece, and the saved speed's name in the language fills it in
    CHECK(label_in_language(d.c_str(), "yy", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "YYOFF YYMAX YYSAVED") == 0);  // the speed's name in the language, not the English "Max"
    CHECK(strcmp(back, label) == 0);
    CHECK(label_in_language(d.c_str(), "yy", 0, 2, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "YYOFF 2x YYSAVED") == 0);  // a name with no translation fills the row as it is
    CHECK(label_in_language(d.c_str(), "ww", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "Выкл (сохранена скорость Макс)") == 0);
    CHECK(strcmp(back, label) == 0);
    CHECK(label_in_language(d.c_str(), "vv", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "VVWHOLE") == 0);
    // the finished line is not looked up again: a row that would match it must not rewrite what the row shows
    CHECK(label_in_language(d.c_str(), "xx", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "XXOFF (XXMAX)") == 0);
    CHECK(strcmp(back, label) == 0);

    unlink((d + "/zz.tsv").c_str());
    unlink((d + "/yy.tsv").c_str());
    unlink((d + "/xx.tsv").c_str());
    unlink((d + "/ww.tsv").c_str());
    unlink((d + "/vv.tsv").c_str());
    rmdir(d.c_str());
}

int main() {
    test_config();
    test_wifi_names();
    test_dns_frames();
    test_mic();
    test_ff_speed();
    test_ff_menu();
    test_ff_menu_language();
    if (fails) {
        fprintf(stderr, "%d check(s) failed\n", fails);
        return 1;
    }
    printf("all BananaDS host tests passed\n");
    return 0;
}
