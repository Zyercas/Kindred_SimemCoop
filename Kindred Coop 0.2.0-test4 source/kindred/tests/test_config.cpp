#include "check.h"
#include "core/config.h"

using namespace kindred::core;

static bool HasWarn(const ConfigResult& r, const char* sub) {
    for (auto& w : r.warnings) if (w.find(sub) != std::string::npos) return true;
    return false;
}

TEST(config_defaults_on_empty_and_garbage) {
    for (const char* t : {"", "\n\n", "garbage", "[[[", "=\x01\xff\n[", "\xEF\xBB\xBF"}) {
        ConfigResult r = ParseConfig(t);
        CHECK_EQ(r.config.session.maxGuests, 3);
        CHECK_EQ(r.config.session.hostKey, std::string("F9"));
        CHECK_EQ(r.config.session.joinKey, std::string("F10"));
        CHECK_EQ(r.config.session.leaveKey, std::string("F11"));
        CHECK(!r.config.session.HasPassword());
        CHECK(r.config.rules == Config::Rules());
        CHECK(r.config.compat.requireSameContent);
        CHECK(r.config.log.level == LogLevel::Info);
        CHECK(r.config.debug.observers);
    }
    CHECK(ParseConfig("").warnings.empty());
    CHECK(!ParseConfig("garbage").warnings.empty());
}

TEST(config_every_field) {
    ConfigResult r = ParseConfig(
        "[session]\npassword = hunter2\nmax_guests = 2\nhost_key = f1\njoin_key=Numpad5\nleave_key = pagedown\n"
        "[rules]\nsync_world_progress=no\nsend_home_on_boss_kill=yes\nsend_home_on_host_death=on\n"
        "phantom_respawn_at_bonfire=0\nallow_invasions=TRUE\n"
        "[compat]\nrequire_same_content=off\nextra_content_paths = a/b, c\\d ,,e\n"
        "[log]\nlevel=DEBUG\n[debug]\nobservers=false\n");
    CHECK(r.warnings.empty());
    const Config& c = r.config;
    CHECK_EQ(c.session.password, std::string("hunter2"));
    CHECK_EQ(c.session.maxGuests, 2);
    CHECK_EQ(c.session.hostKey, std::string("F1"));
    CHECK_EQ(c.session.joinKey, std::string("Numpad5"));
    CHECK_EQ(c.session.leaveKey, std::string("PageDown"));
    CHECK(c.session.HasPassword());
    CHECK(!c.rules.syncWorldProgress);
    CHECK(c.rules.sendHomeOnBossKill);
    CHECK(c.rules.sendHomeOnHostDeath);
    CHECK(!c.rules.phantomRespawnAtBonfire);
    CHECK(c.rules.allowInvasions);
    CHECK(!c.compat.requireSameContent);
    CHECK_EQ(c.compat.extraContentPaths.size(), size_t(3));
    CHECK_EQ(c.compat.extraContentPaths[1], std::string("c\\d"));
    CHECK(c.log.level == LogLevel::Debug);
    CHECK(!c.debug.observers);
}

TEST(config_bom_crlf_comments_quotes) {
    ConfigResult r = ParseConfig(
        "\xEF\xBB\xBF; c\r\n# c\r\n[ SESSION ]\r\n  Password = \"pa ss;#word\"  ; trailing\r\nMAX_GUESTS=1 # x\r\n");
    CHECK(r.warnings.empty());
    CHECK_EQ(r.config.session.password, std::string("pa ss;#word"));
    CHECK_EQ(r.config.session.maxGuests, 1);
    ConfigResult cr = ParseConfig("[session]\rmax_guests=2\r");
    CHECK_EQ(cr.config.session.maxGuests, 2);
    ConfigResult u = ParseConfig("[session]\npassword = abc;def\n");  // ';' without space is part of the value
    CHECK_EQ(u.config.session.password, std::string("abc;def"));
}

TEST(config_clamp_and_invalid) {
    ConfigResult r = ParseConfig("[session]\nmax_guests=9\n");
    CHECK_EQ(r.config.session.maxGuests, 3);
    CHECK(HasWarn(r, "clamped"));
    r = ParseConfig("[session]\nmax_guests=0\n");
    CHECK_EQ(r.config.session.maxGuests, 1);
    r = ParseConfig("[session]\nmax_guests=-5\n");
    CHECK_EQ(r.config.session.maxGuests, 1);
    r = ParseConfig("[session]\nmax_guests=abc\n");
    CHECK_EQ(r.config.session.maxGuests, 3);
    CHECK(!r.warnings.empty());
    r = ParseConfig("[session]\nmax_guests=99999999999999999999999\n");
    CHECK_EQ(r.config.session.maxGuests, 3);
    r = ParseConfig("[session]\nhost_key=Q\n");
    CHECK_EQ(r.config.session.hostKey, std::string("F9"));
    CHECK(!r.warnings.empty());
    r = ParseConfig("[rules]\nallow_invasions=maybe\nsync_world_progress=maybe\n");
    CHECK(!r.config.rules.allowInvasions);
    CHECK(r.config.rules.syncWorldProgress);  // default restored
    CHECK_EQ(r.warnings.size(), size_t(2));
    r = ParseConfig("[log]\nlevel=loud\n");
    CHECK(r.config.log.level == LogLevel::Info);
    CHECK(!r.warnings.empty());
    r = ParseConfig("[session]\npassword=" + std::string(100, 'x') + "\n");
    CHECK_EQ(r.config.session.password.size(), size_t(64));
    CHECK(!r.warnings.empty());
}

TEST(config_unknown_and_duplicates) {
    ConfigResult r = ParseConfig("a=1\n[nope]\nx=1\n[session]\nzzz=1\nmax_guests=1\nmax_guests=2\n");
    CHECK_EQ(r.config.session.maxGuests, 2);
    CHECK(HasWarn(r, "outside any"));
    CHECK(HasWarn(r, "unknown section"));
    CHECK(HasWarn(r, "unknown key"));
    CHECK(HasWarn(r, "duplicate"));
    r = ParseConfig("[session\nmax_guests=1\n");
    CHECK(HasWarn(r, "malformed"));
    CHECK_EQ(r.config.session.maxGuests, 3);
}

TEST(config_extra_paths_validated) {
    ConfigResult r = ParseConfig("[compat]\nextra_content_paths = ok, C:\\x, ..\\up, a/../b, /abs, fine/dir\n");
    CHECK_EQ(r.config.compat.extraContentPaths.size(), size_t(2));
    CHECK_EQ(r.config.compat.extraContentPaths[0], std::string("ok"));
    CHECK_EQ(r.config.compat.extraContentPaths[1], std::string("fine/dir"));
    CHECK_EQ(r.warnings.size(), size_t(4));
}

TEST(config_virtual_keys) {
    CHECK_EQ(VirtualKeyFromName("F1"), 0x70);
    CHECK_EQ(VirtualKeyFromName("f12"), 0x7B);
    CHECK_EQ(VirtualKeyFromName("Insert"), 0x2D);
    CHECK_EQ(VirtualKeyFromName("home"), 0x24);
    CHECK_EQ(VirtualKeyFromName("PageUp"), 0x21);
    CHECK_EQ(VirtualKeyFromName("Delete"), 0x2E);
    CHECK_EQ(VirtualKeyFromName("End"), 0x23);
    CHECK_EQ(VirtualKeyFromName("PageDown"), 0x22);
    CHECK_EQ(VirtualKeyFromName("Numpad0"), 0x60);
    CHECK_EQ(VirtualKeyFromName("Numpad9"), 0x69);
    CHECK_EQ(VirtualKeyFromName("F13"), 0);
    CHECK_EQ(VirtualKeyFromName(""), 0);
    CHECK_EQ(CanonicalKeyName("pageup"), std::string("PageUp"));
}

TEST(config_bool_int_helpers) {
    bool b = false;
    for (const char* t : {"1", "true", "YES", "On"}) { b = false; CHECK(ParseBool(t, b)); CHECK(b); }
    for (const char* t : {"0", "false", "No", "OFF"}) { b = true; CHECK(ParseBool(t, b)); CHECK(!b); }
    CHECK(!ParseBool("2", b));
    CHECK(!ParseBool("", b));
    long long n = 0;
    CHECK(ParseInt(" -12 ", n)); CHECK_EQ(n, -12LL);
    CHECK(!ParseInt("1.5", n));
    CHECK(!ParseInt("-", n));
}

TEST(rules_roundtrip) {
    for (int m = 0; m < 32; ++m) {
        Config::Rules r;
        r.syncWorldProgress = m & 1; r.sendHomeOnBossKill = m & 2; r.sendHomeOnHostDeath = m & 4;
        r.phantomRespawnAtBonfire = m & 8; r.allowInvasions = m & 16;
        auto bytes = EncodeRules(r);
        CHECK(bytes.size() <= kMaxRulesBytes);
        Config::Rules d;
        CHECK(DecodeRules(bytes, d));
        CHECK(d == r);
        CHECK(EncodeRules(r) == bytes);  // stable
    }
    CHECK((EncodeRules(Config::Rules()) == std::vector<uint8_t>{1, 4, 0, 9, 0, 0, 0}));  // wire format is frozen
}

TEST(rules_decode_strict) {
    Config::Rules d;
    std::string err;
    auto good = EncodeRules(Config::Rules());
    CHECK(!DecodeRules(nullptr, 0, d, &err));
    CHECK(!err.empty());
    CHECK(!DecodeRules(good.data(), 2, d));
    auto v = good; v[0] = 2; CHECK(!DecodeRules(v, d));
    v = good; v.push_back(0); CHECK(!DecodeRules(v, d));          // length mismatch
    v = good; v.pop_back(); CHECK(!DecodeRules(v, d));
    v = {1, 3, 0, 1, 0, 0}; CHECK(!DecodeRules(v, d));           // body too short
    std::vector<uint8_t> big(600, 0); big[0] = 1; big[1] = 0x55; big[2] = 0x02;
    CHECK(!DecodeRules(big, d));                                  // > 512
    // newer minor: extra body bytes and unknown flag bits are tolerated
    v = {1, 6, 0, 0xFF, 0xFF, 0, 0, 0xAA, 0xBB};
    Config::Rules want; want.syncWorldProgress = want.sendHomeOnBossKill = want.sendHomeOnHostDeath =
        want.phantomRespawnAtBonfire = want.allowInvasions = true;
    CHECK(DecodeRules(v, d));
    CHECK(d == want);
}

TEST(config_save_extension) {
    using namespace kindred::core;
    CHECK(ParseConfig("").config.save.extension == "kc2");
    auto ok = [](const char* v) { return ParseConfig(std::string("[save]\nextension = ") + v + "\n"); };
    CHECK(ok("kc2sof").config.save.extension == "kc2sof");
    CHECK(ok("kc2sof").warnings.empty());
    CHECK(ok("KC2SOF").config.save.extension == "kc2sof");  // canonical lower case
    CHECK(ok(".abc").config.save.extension == "abc");       // leading dot tolerated
    CHECK(ok("ab").config.save.extension == "ab");
    CHECK(ok("abcdefgh").config.save.extension == "abcdefgh");
    for (const char* bad : {"a", "abcdefghi", "sl2", "SL2", "co2", "Co2", "k c2", "kc-2", "kc2.", "k\xC3\xA9", "\"\""}) {
        auto r = ok(bad);
        CHECK(r.config.save.extension == "kc2");
        CHECK(!r.warnings.empty());
    }
    CHECK(ParseConfig("[save]\nextension =\n").config.save.extension == "kc2");
    CHECK(!ParseConfig("[save]\nbogus = 1\n").warnings.empty());
    CHECK(IsValidSaveExtension("kc2") && !IsValidSaveExtension("sl2") && !IsValidSaveExtension("Co2"));
}
