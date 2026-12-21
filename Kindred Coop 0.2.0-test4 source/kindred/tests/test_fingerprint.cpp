#include "check.h"
#include "core/fingerprint.h"

using namespace kindred::core;

static Entry E(const char* p, uint64_t size, uint8_t d) {
    Entry e; e.path = p; e.size = size; e.digest.fill(d); return e;
}

TEST(fp_normalize_path) {
    CHECK_EQ(NormalizePath("\\SeekerOfFire\\Map\\A.MSB"), std::string("seekeroffire/map/a.msb"));
    CHECK_EQ(NormalizePath("./a//b/./c/"), std::string("a/b/c"));
    CHECK_EQ(NormalizePath(""), std::string(""));
    CHECK_EQ(NormalizePath("/"), std::string(""));
    CHECK_EQ(NormalizePath("a/../b"), std::string("a/../b"));
}

TEST(fp_order_and_path_style_independent) {
    std::vector<Entry> a = {E("A/b.bin", 5, 1), E("c.bin", 6, 2), E("d/e", 0, 3)};
    std::vector<Entry> b = {E("d\\E", 0, 3), E("a\\B.BIN", 5, 1), E("C.bin", 6, 2)};
    CHECK(Fingerprint(a) == Fingerprint(b));
    auto dup1 = std::vector<Entry>{E("x", 1, 1), E("X", 1, 2)};
    auto dup2 = std::vector<Entry>{E("X", 1, 2), E("x", 1, 1)};
    CHECK(Fingerprint(dup1) == Fingerprint(dup2));
}

TEST(fp_any_change_changes_fingerprint) {
    std::vector<Entry> a = {E("a", 5, 1), E("b", 6, 2)};
    Digest base = Fingerprint(a);
    auto size = a; size[0].size = 6;
    auto dig = a; dig[1].digest[31] ^= 1;
    auto path = a; path[0].path = "a2";
    auto extra = a; extra.push_back(E("c", 0, 0));
    auto fewer = a; fewer.pop_back();
    CHECK(Fingerprint(size) != base);
    CHECK(Fingerprint(dig) != base);
    CHECK(Fingerprint(path) != base);
    CHECK(Fingerprint(extra) != base);
    CHECK(Fingerprint(fewer) != base);
    CHECK(Fingerprint(a, "salt") != base);
    CHECK(Fingerprint({}) != Fingerprint({}, "x"));
    CHECK(Fingerprint({}) == Fingerprint({}));
    // boundary ambiguity: ("ab",...) vs ("a","b"...) cannot collide because of length prefixes
    CHECK(Fingerprint({E("ab", 0, 0)}) != Fingerprint({E("a", 0, 0), E("b", 0, 0)}));
}

TEST(fp_diff) {
    std::vector<Entry> mine = {E("a", 1, 1), E("b", 2, 2), E("c", 3, 3), E("only", 1, 1)};
    std::vector<Entry> theirs = {E("A", 1, 1), E("b", 9, 2), E("c", 3, 4), E("new", 1, 1)};
    DiffResult d = Diff(mine, theirs, 10);
    CHECK_EQ(d.total, size_t(4));
    CHECK_EQ(d.lines.size(), size_t(4));
    CHECK_EQ(d.lines[0], std::string("different: b (size 2 vs 9)"));
    CHECK_EQ(d.lines[1], std::string("different: c (contents)"));
    CHECK_EQ(d.lines[2], std::string("missing on your side: new"));
    CHECK_EQ(d.lines[3], std::string("only on your side: only"));
    DiffResult capped = Diff(mine, theirs, 2);
    CHECK_EQ(capped.total, size_t(4));
    CHECK_EQ(capped.lines.size(), size_t(2));
    CHECK_EQ(Diff(mine, mine).total, size_t(0));
    CHECK_EQ(Diff({}, {}).total, size_t(0));
}

TEST(fp_sampling_policy) {
    CHECK(SamplingRanges(0).empty());
    auto r = SamplingRanges(1);
    CHECK_EQ(r.size(), size_t(1)); CHECK_EQ(r[0].offset, 0ull); CHECK_EQ(r[0].length, 1ull);
    r = SamplingRanges(kFullHashLimit);
    CHECK_EQ(r.size(), size_t(1)); CHECK_EQ(r[0].length, kFullHashLimit);
    for (uint64_t size : {kFullHashLimit + 1, uint64_t(100) << 20, uint64_t(3) << 30, uint64_t(5) << 40}) {
        r = SamplingRanges(size);
        CHECK_EQ(r.size(), size_t(8));
        CHECK_EQ(r.front().offset, 0ull);
        CHECK_EQ(r.front().length, 1ull << 20);
        CHECK_EQ(r.back().offset + r.back().length, size);
        CHECK_EQ(r.back().length, 1ull << 20);
        for (size_t i = 1; i < r.size(); ++i) {
            CHECK(r[i].offset >= r[i - 1].offset + r[i - 1].length);  // ascending, no overlap
            CHECK(r[i].offset + r[i].length <= size);
            if (i < 7) CHECK_EQ(r[i].length, 256ull << 10);
        }
    }
}

TEST(modengine_ini_variants) {
    ModEngineInfo m = ParseModEngineIni(
        "[files]\r\nuseModOverrideDirectory=1\r\nmodOverrideDirectory=\"\\SeekerOfFire\"\r\nloadLooseParams=1\r\n"
        "chainDInput8DLLPath=\"\"\r\n[online]\r\nblockNetworkAccess=1\r\n");
    CHECK(m.useOverride);
    CHECK(m.overrideDir.has_value());
    CHECK_EQ(*m.overrideDir, std::string("seekeroffire"));
    CHECK(!m.absolute);
    CHECK(m.loadLooseParams);
    CHECK(m.blockNetworkAccess);

    m = ParseModEngineIni("[files]\nuseModOverrideDirectory=0\nmodOverrideDirectory=\"\\mod\"\n");
    CHECK(!m.useOverride);
    CHECK(!m.overrideDir.has_value());
    CHECK(!m.reason.empty());
    CHECK(!m.blockNetworkAccess);

    m = ParseModEngineIni("; comment\n[files]\nmodOverrideDirectory = mod/sub ; note\n");
    CHECK(m.overrideDir && *m.overrideDir == "mod/sub");

    m = ParseModEngineIni("[files]\nOverrideDir=\"\\x\"\n");               // generic key
    CHECK(m.overrideDir && *m.overrideDir == "x");
    m = ParseModEngineIni("[files]\nmyDirectory=\\y\nchainDirectory=\\z\n");  // generic directory key, chain ignored
    CHECK(m.overrideDir && *m.overrideDir == "y");
    m = ParseModEngineIni("[files]\nOverrideDir=\"\\x\"\nmodOverrideDirectory=\"\\exact\"\n");
    CHECK(m.overrideDir && *m.overrideDir == "exact");

    m = ParseModEngineIni("[files]\nmodOverrideDirectory=\"D:\\Mods\\SoF\"\n");
    CHECK(m.absolute);
    CHECK(m.overrideDir && *m.overrideDir == "D:\\Mods\\SoF");

    m = ParseModEngineIni("");
    CHECK(!m.overrideDir.has_value());
    CHECK(m.useOverride);
    m = ParseModEngineIni("[files]\nmodOverrideDirectory=\"\"\n");
    CHECK(!m.overrideDir.has_value());
    m = ParseModEngineIni("[files]\nmodOverrideDirectory=\"\\\"\n");
    CHECK(!m.overrideDir.has_value());
    m = ParseModEngineIni("\xff\xfe junk \x00\x01");
    CHECK(!m.overrideDir.has_value());
}

TEST(modengine_salt) {
    CHECK_EQ(ModEngineFingerprintSalt(ParseModEngineIni("")), std::string(""));
    auto a = ParseModEngineIni("[files]\nmodOverrideDirectory=\"\\SeekerOfFire\"\nloadLooseParams=1\n[online]\nblockNetworkAccess=1\n");
    auto b = ParseModEngineIni("[files]\nmodOverrideDirectory=\"\\seekeroffire\"\nloadLooseParams=1\nchainDInput8DLLPath=\"x.dll\"\n[online]\nblockNetworkAccess=0\n");
    auto c = ParseModEngineIni("[files]\nmodOverrideDirectory=\"E:\\games\\SeekerOfFire\"\nloadLooseParams=1\n");
    auto d = ParseModEngineIni("[files]\nmodOverrideDirectory=\"\\SeekerOfFire\"\nloadLooseParams=0\n");
    CHECK_EQ(ModEngineFingerprintSalt(a), ModEngineFingerprintSalt(b));  // local settings don't matter
    CHECK_EQ(ModEngineFingerprintSalt(a), ModEngineFingerprintSalt(c));
    CHECK(ModEngineFingerprintSalt(a) != ModEngineFingerprintSalt(d));
}
