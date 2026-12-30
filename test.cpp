// test.cpp - Kiem thu ngau nhien cay B+ so voi std::multimap (dap an chuan)
#include "bptree.hpp"
#include "logquery.hpp"
#include "sql.hpp"
#include "multiindex.hpp"
#include <cassert>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <sstream>

using namespace bpt;

static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { std::cerr << "FAIL: " << msg << "\n"; ++fails; } } while (0)

static void checkAgainst(const BPlusTree& t, const std::multimap<Key, Val>& ref, std::mt19937_64& rng, Key maxKey) {
    std::string err;
    CHECK(t.validate(&err), "validate: " << err);
    CHECK(t.size() == ref.size(), "size " << t.size() << " vs " << ref.size());
    std::uniform_int_distribution<Key> dk(-5, maxKey + 5);
    for (int q = 0; q < 30; ++q) {
        Key a = dk(rng), b = dk(rng);
        if (a > b) std::swap(a, b);
        uint64_t expect = 0;
        std::multiset<std::pair<Key, Val>> want, got;
        for (auto it = ref.lower_bound(a); it != ref.end() && it->first <= b; ++it) { ++expect; want.insert(*it); }
        CHECK(t.countRange(a, b) == expect, "countRange [" << a << "," << b << "]");
        CHECK(t.countRangeScan(a, b) == expect, "countRangeScan");
        Key last = INT64_MIN; bool sorted = true;
        t.range(a, b, [&](Key k, Val v) { got.insert({k, v}); if (k < last) sorted = false; last = k; return true; });
        CHECK(sorted && got == want, "range noi dung");
        std::multiset<std::pair<Key, Val>> rev;
        t.rangeReverse(a, b, [&](Key k, Val v) { rev.insert({k, v}); return true; });
        CHECK(rev == want, "rangeReverse");
        uint64_t sum = 0;
        bool perKey = true;
        t.rangeCounts(a, b, [&](Key k, uint64_t n) { perKey = perKey && n == ref.count(k); sum += n; });
        CHECK(perKey && sum == expect, "rangeCounts");
        CHECK(t.rankLess(a) == (uint64_t)std::distance(ref.begin(), ref.lower_bound(a)), "rankLess");
    }
    if (!ref.empty()) {
        std::uniform_int_distribution<uint64_t> di(0, ref.size() - 1);
        for (int q = 0; q < 20; ++q) {
            uint64_t i = di(rng);
            Key k = 0; Val v = 0;
            CHECK(t.kth(i, k, v), "kth tra ve false");
            CHECK(k == std::next(ref.begin(), (long)i)->first, "kth khoa");
        }
        // scanFrom (mot lan di tu goc) phai cho dung day ma goi kth tung dong cho
        for (int q = 0; q < 10; ++q) {
            uint64_t i = q == 0 ? ref.size() - 1 : di(rng), len = 1 + rng() % 60, got = 0;
            bool ok = true;
            uint64_t seen = t.scanFrom(i, [&](Key k, Val v) {
                Key k2; Val v2;
                ok = ok && t.kth(i + got, k2, v2) && k == k2 && v == v2;
                return ++got < len;
            });
            CHECK(ok && seen == std::min<uint64_t>(len, ref.size() - i), "scanFrom");
        }
    }
}

// Kiem thu chi muc khoa ghep (nguon, muc do, thoi gian) so voi loc vet can
static void testComposite(std::mt19937_64& rng) {
    struct R { int64_t ts; int src, lvl; Val id; bool alive; };
    for (int round = 0; round < 3; ++round) {
        std::vector<R> all;
        mix::LogIndex ix(round == 0 ? 2 : (round == 1 ? 8 : 64));
        for (int s = 0; s < 6; ++s) ix.dict.id("src" + std::to_string(s), true);
        const int64_t T0 = 1793000000;  // ~ 11/2026
        std::vector<mix::LogIndex::Row> rows;
        for (Val i = 0; i < 30000; ++i) {
            R r{T0 + (int64_t)(rng() % 20000), (int)(rng() % 6), (int)(rng() % 4), i, true};
            all.push_back(r);
            rows.push_back({r.ts, r.src, r.lvl, r.id});
        }
        ix.build(rows);                                  // bulk-load ca hai cay
        for (Val i = 30000; i < 33000; ++i) {            // roi chen them
            R r{T0 + (int64_t)(rng() % 20000), (int)(rng() % 6), (int)(rng() % 4), i, true};
            all.push_back(r);
            ix.insert(r.ts, r.src, r.lvl, r.id);
        }
        auto check = [&](auto& kidx, const char* tag) {
            for (int q = 0; q < 200; ++q) {
                int64_t a = T0 + (int64_t)(rng() % 20000), b = a + (int64_t)(rng() % 3000);
                mix::Filter f;
                f.src = (int)(rng() % 7) - 1;            // -1 = moi nguon
                f.minLevel = (int)(rng() % 4);
                std::vector<std::pair<int64_t, Val>> want;
                for (auto& r : all)
                    if (r.alive && r.ts >= a && r.ts <= b && (f.src < 0 || r.src == f.src) && r.lvl >= f.minLevel)
                        want.push_back({r.ts, r.id});
                std::sort(want.begin(), want.end());
                CHECK(mix::count(kidx, ix.dict, f, a, b) == want.size(), tag << " count");
                size_t lim = 1 + rng() % 60;
                auto hits = mix::query(kidx, ix.dict, f, a, b, lim);
                bool ok = hits.size() == std::min(lim, want.size());
                for (size_t i = 0; ok && i < hits.size(); ++i) ok = hits[i].ts == want[i].first && hits[i].id == want[i].second;
                CHECK(ok, tag << " query");
                // groupCount: tong cac o = so ban ghi khop moi nguon
                mix::Filter any; any.minLevel = f.minLevel;
                uint64_t sum = 0;
                for (auto& g : mix::groupCount(kidx, ix.dict, a, b, 600, f.minLevel)) sum += g.count;
                CHECK(sum == mix::count(kidx, ix.dict, any, a, b), tag << " groupCount");
                // hai cach dem theo khung phai cho ket qua giong het nhau
                int64_t bucket = 1 + (int64_t)(rng() % 900);
                auto g1 = mix::groupCount(kidx, ix.dict, a, b, bucket, f.minLevel, mix::Way::COUNT);
                auto g2 = mix::groupCount(kidx, ix.dict, a, b, bucket, f.minLevel, mix::Way::SCAN);
                bool eq = g1.size() == g2.size();
                for (size_t i = 0; eq && i < g1.size(); ++i)
                    eq = g1[i].start == g2[i].start && g1[i].src == g2[i].src && g1[i].lvl == g2[i].lvl && g1[i].count == g2[i].count;
                CHECK(eq, tag << " groupCount COUNT vs SCAN");
            }
        };
        check(ix.byKey, "RAM");
        int64_t cut = T0 + 5000;                         // purge: xoa ban ghi cu hon cut o ca hai cay
        uint64_t removed = ix.purgeBefore(cut), expect = 0;
        for (auto& r : all) if (r.ts < cut) { r.alive = false; ++expect; }
        CHECK(removed == expect, "purge so luong");
        CHECK(ix.byTime.size() == ix.byKey.size(), "hai cay lech nhau sau purge");
        std::string err;
        CHECK(ix.byKey.validate(&err), "validate kidx: " << err);
        check(ix.byKey, "RAM sau purge");
        ix.save("t");
        DiskIndex d("t.kidx");
        check(d, "DiskIndex");
    }
    std::remove("t.idx"); std::remove("t.kidx"); std::remove("t.src");
    std::cout << "chi muc khoa ghep: xong\n";
}

// Tu dien tren tep: so voi mang da sap xep, ke ca term dai hon mot trang va term them sau
static void testTerms(std::mt19937_64& rng) {
    for (int n : {0, 1, 2, 300, 20000}) {
        std::set<std::string> s;
        while ((int)s.size() < n) {
            std::string w = rng() % 2 ? "block=blk_" + std::to_string(rng() % 1000000) : "url=/a/" + std::to_string(rng() % 5000);
            if (rng() % 100 == 0) w += std::string(rng() % 9000, 'x') + std::to_string(rng() % 100);  // dai toi hon 2 trang
            if (rng() % 50 == 0) w += "\xc4\x91\xff";
            s.insert(w);
        }
        std::vector<std::string> v(s.begin(), s.end());
        std::vector<char> common;
        for (int i = 0; i < n; ++i) common.push_back(rng() % 10 == 0);
        tix::TermDict d;
        { auto a = v; auto c = common; d.assign(std::move(a), std::move(c)); }
        for (int extra : {0, 40}) {
            for (int i = 0; i < extra; ++i) { v.push_back("url=/moi/" + std::to_string(rng()) + (i ? "" : std::string(6000, 'y'))); common.push_back(0); d.add(v.back()); }
            d.save("t.terms");
            tix::DiskTerms f("t.terms", (uint32_t)(rng() % 4));
            tix::TermDict r;
            r.load("t.terms");
            CHECK(f.size() == v.size() && r.size() == v.size() && f.sorted() == (uint32_t)n, "tu dien: so term");
            for (int q = 0; q < (n ? 2000 : 1); ++q) {
                if (v.empty()) break;
                uint32_t i = (uint32_t)(rng() % v.size());
                CHECK(f.name(i) == v[i] && f.common(i) == (common[i] != 0) && f.find(v[i]) == i, "tu dien tep: " << i);
                CHECK(r.name(i) == v[i] && r.common(i) == (common[i] != 0) && r.find(v[i]) == i, "tu dien RAM: " << i);
                std::string p = v[i].substr(0, rng() % (v[i].size() + 1));
                if (rng() % 3 == 0) p += (char)('0' + rng() % 70);
                std::vector<uint32_t> want, a, b;
                for (uint32_t j = 0; q < 60 && j < v.size(); ++j) if (v[j].compare(0, p.size(), p) == 0) want.push_back(j);
                if (q >= 60 || p.empty()) continue;
                for (auto& x : f.prefix(p)) f.each(x, [&](uint32_t id, const std::string& name) { if (name == v[id]) a.push_back(id); });
                for (auto& x : r.prefix(p)) r.each(x, [&](uint32_t id, const std::string& name) { if (name == v[id]) b.push_back(id); });
                CHECK(a == want && b == want, "tu dien: tien to " << p.substr(0, 40));
                if (std::find(v.begin(), v.end(), p) == v.end()) CHECK(f.find(p) == tix::NONE && r.find(p) == tix::NONE, "tu dien: khong co " << p.substr(0, 40));
            }
            CHECK(f.find("zzz") == tix::NONE && f.find("") == tix::NONE && f.prefix("zzz").empty(), "tu dien: khong co");
        }
    }
    { std::ofstream f("t.terms", std::ios::binary); f << "LOGTRM01" << std::string(100, 'x'); }
    for (int i = 0; i < 2; ++i) {  // tep nho hon mot trang va lon hon mot trang
        bool old = false;
        try { tix::DiskTerms f("t.terms"); } catch (std::exception& e) { old = std::string(e.what()).find("logidx build") != std::string::npos; }
        CHECK(old, "tu dien phien ban cu phai bi tu choi");
        std::ofstream f("t.terms", std::ios::binary | std::ios::app);
        f << std::string(5000, 'x');
    }
    std::remove("t.terms");
    std::cout << "tu dien theo trang: xong\n";
}

// Doc dong log: truong, thong diep dai, dong khong co truong, dong sai
static void testParse() {
    logs::LogRecord r;
    CHECK(logs::parseLine("2026-11-03 09:00:00 WARN sshd a  b\tip=1.2.3.4\tuser=two words\tip=1.2.3.4", r), "parse");
    CHECK(r.msg == "a  b" && r.source == "sshd" && r.level == 1, "parse noi dung");
    std::sort(r.fields.begin(), r.fields.end());  // thu tu cac truong khong quan trong
    CHECK((r.fields == std::vector<std::string>{"ip=1.2.3.4", "user=two words"}), "parse truong, bo truong lap");
    CHECK(logs::parseLine("2026-11-03 09:00:00 INFO app x\tkhong phai truong", r) && r.fields.empty() &&
              r.msg == "x\tkhong phai truong", "tab trong thong diep");
    CHECK(logs::parseLine("2026-11-03 09:00:00 INFO app x\tword=abc", r) && r.fields.empty(), "ten danh rieng khong phai truong");
    std::string longMsg(5000, 'z');
    CHECK(logs::parseLine("2026-11-03 09:00:00 INFO app " + longMsg, r) && r.msg == longMsg, "thong diep dai khong bi cat");
    CHECK(!logs::parseLine("2026-11-03 09:00:00 LOI app x", r), "muc do sai");
    CHECK((tix::tokens("Failed-login: BLOCK* blk_-12, a.b. x--") ==
           std::vector<std::string>{"failed-login", "block", "blk_-12", "a.b", "x"}), "tach tu");
    CHECK(!tix::indexable("port22") && !tix::indexable("a") && tix::indexable("ab"), "indexable");
    std::cout << "doc dong log, tach tu: xong\n";
}

// Kiem thu truy van ket hop (truong + tu + nguon + muc + thoi gian) so voi loc vet can
struct Rec { int64_t ts; std::string src; int lvl; std::vector<std::string> words, fields; bool alive; std::string msg = {}; };

// Dap an chuan cho LIKE: thu moi cach khop, khong toi uu
static bool likeBrute(const char* p, const char* s) {
    if (!*p) return !*s;
    if (*p == '%') return likeBrute(p + 1, s) || (*s && likeBrute(p, s + 1));
    return *s && (*p == '_' || *p == *s) && likeBrute(p + 1, s + 1);
}
static std::string lowerOf(std::string s) { for (auto& c : s) c = (char)tolower(c); return s; }
// Bien mot chuoi co that thanh mau LIKE: cat bot hai dau, thay vai ky tu bang '_' hoac '%'
static std::string likeFrom(const std::string& v, std::mt19937_64& rng) {
    if (rng() % 40 == 0) return "%";
    size_t a = rng() % (v.size() + 1), n = 1 + rng() % (rng() % 2 ? 5 : 14);
    std::string p = v.substr(a, n);
    for (auto& c : p) if (rng() % 8 == 0) c = rng() % 2 ? '_' : '%';
    if (rng() % 8) p = "%" + p;
    if (rng() % 8) p += "%";
    return p;
}

static bool hasPhrase(const Rec& r, const std::vector<std::string>& p) {
    for (size_t i = 0; i + p.size() <= r.words.size(); ++i) {
        size_t j = 0;
        while (j < p.size() && r.words[i + j] == p[j]) ++j;
        if (j == p.size()) return true;
    }
    return false;
}

struct BruteCond { std::string arg; std::function<bool(const Rec&)> ok; bool direct = false; lq::Cond cond = {}; };

template <class Store>
static void checkQueries(Store& st, const std::vector<Rec>& all, std::mt19937_64& rng, int64_t T0, int64_t span, const char* tag, int Q) {
    auto pick = [&]() -> const Rec& { return all[rng() % all.size()]; };
    for (int it = 0; it < Q; ++it) {
        std::vector<BruteCond> cs;
        int nc = (int)(rng() % 4);
        const bool exactLevel = rng() % 10 == 0;
        bool haveSrc = false;
        for (int i = 0; i < nc; ++i) {
            const Rec& r = pick();  // lay dieu kien tu mot ban ghi co that de ket qua thuong khac rong
            int kind = (int)(rng() % 11);
            if (kind == 7 && !r.fields.empty()) {  // truong=*chuoi con*
                std::string f = r.fields[rng() % r.fields.size()], name = f.substr(0, f.find('=')), v = f.substr(name.size() + 1);
                size_t at = rng() % v.size();
                std::string x = v.substr(at, 1 + rng() % 11);
                if (rng() % 12 == 0) x += "khongco";
                cs.push_back({name + "=*" + x + "*", [=](const Rec& y) {
                    return std::any_of(y.fields.begin(), y.fields.end(), [&](auto& g) {
                        return g.compare(0, name.size() + 1, name + "=") == 0 && g.find(x, name.size() + 1) != std::string::npos; }); }});
                continue;
            }
            if (kind == 8 && !r.msg.empty()) {     // text=*chuoi con bat ky*, word=*mot phan cua tu*
                std::string x = r.msg.substr(rng() % r.msg.size(), 1 + rng() % 10);
                if (rng() % 2 && !r.words.empty()) { auto& w = r.words[rng() % r.words.size()]; x = w.substr(rng() % w.size(), 1 + rng() % 5); }
                if (rng() % 12 == 0) x += "qzq";
                std::string low = lowerOf(x);
                bool oneWord = tix::tokens(x) == std::vector<std::string>{low};
                if (rng() % 2) for (auto& c : x) c = (char)toupper(c);
                cs.push_back({(oneWord && rng() % 2 ? "word=*" : "text=*") + x + "*", [low](const Rec& y) { return lowerOf(y.msg).find(low) != std::string::npos; }});
                continue;
            }
            if (kind == 9 && !r.fields.empty()) {  // truong LIKE mau tong quat
                std::string f = r.fields[rng() % r.fields.size()], name = f.substr(0, f.find('=')), p = likeFrom(f.substr(name.size() + 1), rng);
                cs.push_back({name + " LIKE " + p, [=](const Rec& y) {
                    return std::any_of(y.fields.begin(), y.fields.end(), [&](auto& g) {
                        return g.compare(0, name.size() + 1, name + "=") == 0 && likeBrute(p.c_str(), g.c_str() + name.size() + 1); }); },
                    true, lq::likeField(name, sfx::Like::sql(p), name + " LIKE " + p)});
                continue;
            }
            if (kind == 10 && !r.msg.empty()) {    // msg LIKE mau tong quat
                std::string p = likeFrom(r.msg, rng), low = lowerOf(p);
                cs.push_back({"msg LIKE " + p, [low](const Rec& y) { return likeBrute(low.c_str(), lowerOf(y.msg).c_str()); },
                    true, lq::likeMsg(sfx::Like::sql(p), "msg LIKE " + p)});
                continue;
            }
            kind %= 7;
            if (kind == 0 && !haveSrc) {
                haveSrc = true;
                std::string v = r.src;
                cs.push_back({"source=" + v, [v](const Rec& x) { return x.src == v; }});
            } else if (kind == 1) {
                int l = (int)(rng() % 4);
                cs.push_back({std::string("level>=") + logs::levelName((uint8_t)l), [l](const Rec& x) { return x.lvl >= l; }});
            } else if (kind <= 3 && !r.fields.empty()) {
                std::string f = r.fields[rng() % r.fields.size()];
                if (rng() % 2) {
                    cs.push_back({f, [f](const Rec& x) { return std::count(x.fields.begin(), x.fields.end(), f) > 0; }});
                } else {
                    std::string p = f.substr(0, f.find('=') + 1 + rng() % (f.size() - f.find('=')));
                    cs.push_back({p + "*", [p](const Rec& x) {
                        return std::any_of(x.fields.begin(), x.fields.end(), [&](auto& y) { return y.compare(0, p.size(), p) == 0; }); }});
                }
            } else if (!r.words.empty()) {
                size_t a = rng() % r.words.size(), n = kind == 6 ? 1 + rng() % 3 : 1;
                std::vector<std::string> p(r.words.begin() + (long)a, r.words.begin() + (long)std::min(a + n, r.words.size()));
                if (rng() % 15 == 0) p.push_back("khongco");
                std::string s;
                for (auto& w : p) s += (s.empty() ? "" : " ") + w;
                if (rng() % 2) for (auto& c : s) c = (char)toupper(c);
                cs.push_back({(p.size() == 1 ? "word=" : "text=") + s, [p](const Rec& x) { return hasPhrase(x, p); }});
            }
        }
        int64_t a = T0 + (int64_t)(rng() % (uint64_t)span) - 50, b = a + (int64_t)(rng() % (uint64_t)(it % 3 ? span / 8 : span * 2));
        std::vector<std::string> args;
        std::string desc;
        if (exactLevel) {
            int l = (int)(rng() % 4);
            cs.push_back({std::string("level=") + logs::levelName((uint8_t)l), [l](const Rec& x) { return x.lvl == l; }});
        }
        for (auto& c : cs) { if (!c.direct) args.push_back(c.arg); desc += " [" + c.arg + "]"; }
        std::vector<lq::Hit> want;
        for (size_t i = 0; i < all.size(); ++i) {
            const Rec& r = all[i];
            if (r.alive && r.ts >= a && r.ts <= b && std::all_of(cs.begin(), cs.end(), [&](auto& c) { return c.ok(r); }))
                want.push_back({(uint32_t)r.ts, (Val)i});
        }
        std::sort(want.begin(), want.end());
        auto q = lq::parseQuery(args, st.dict);
        for (auto& c : cs) if (c.direct) q.conds.push_back(c.cond);
        size_t lim = 1 + rng() % 40;
        int64_t bucket = 1 + (int64_t)(rng() % 700);
        std::map<int64_t, uint64_t> hw;
        for (auto& h : want) ++hw[a + (h.ts - a) / bucket * bucket];
        const char* fields[] = {"ip", "user", "url", "source", "level"};
        std::string fld = fields[rng() % 5];
        std::map<std::string, uint64_t> tw;
        for (auto& h : want) {
            const Rec& r = all[h.id];
            if (fld == "source") ++tw[r.src];
            else if (fld == "level") ++tw[logs::levelName((uint8_t)r.lvl)];
            else for (auto& f : r.fields) if (f.compare(0, fld.size() + 1, fld + "=") == 0) ++tw[f.substr(fld.size() + 1)];
        }
        std::vector<uint64_t> best;
        for (auto& x : tw) best.push_back(x.second);
        std::sort(best.rbegin(), best.rend());
        for (auto [j, w] : {std::pair{lq::Join::AUTO, mix::Way::AUTO}, {lq::Join::MERGE, mix::Way::SCAN}, {lq::Join::CHECK, mix::Way::COUNT},
                            {lq::Join::TIME_ONLY, mix::Way::AUTO}}) {
            lq::Engine<Store> e(st, j, w);
            std::string at = std::string(tag) + " cach " + std::to_string((int)j) + desc;
            CHECK(e.count(q, a, b) == want.size(), at << " count");
            uint64_t total = 0;
            auto got = e.find(q, a, b, lim, total);
            CHECK(total == want.size() && got.size() == std::min(lim, want.size()) && std::equal(got.begin(), got.end(), want.begin()),
                  at << " find (" << e.plan << ")");
            auto h = e.hist(q, a, b, bucket);
            CHECK((h == std::vector<std::pair<int64_t, uint64_t>>(hw.begin(), hw.end())), at << " hist");
            auto t = e.top(fld, 5, q, a, b);
            bool ok = t.distinct == tw.size() && t.rows.size() == std::min<size_t>(5, tw.size());
            for (size_t i = 0; ok && i < t.rows.size(); ++i) ok = t.rows[i].second == best[i] && tw[t.rows[i].first] == best[i];
            CHECK(ok, at << " top " << fld);
        }
    }
}

static std::string lineOf(Rec& r, std::mt19937_64& rng) {
    const char* sep[] = {" ", ", ", ": ", " [", "/"};
    std::string s;
    for (size_t i = 0; i < r.words.size(); ++i) {
        std::string w = r.words[i];
        if (rng() % 3 == 0) w[0] = (char)toupper(w[0]);
        s += (i ? sep[rng() % 5] : "") + w;
    }
    r.msg = s;
    s = logs::formatTime(r.ts) + " " + logs::levelName((uint8_t)r.lvl) + " " + r.src + " " + s;
    for (auto& f : r.fields) s += "\t" + f;
    return s;
}

static void testRealQueries(std::mt19937_64& rng) {
    const int64_t T0 = 1793000000, span = 6000;
    // "the", "from": pho bien; tu co chu so khong lap chi muc; con lai hiem dan
    std::vector<std::string> vocab = {"the", "from", "port22", "x1", "a", "error-code", "disk.full", "wab9error.x", "full-3-disk", std::string(70, 'q')};
    for (int i = 0; i < 40; ++i) vocab.push_back(std::string("w") + (char)('a' + i % 26) + (char)('a' + i / 26));
    int next = 0;
    auto make = [&](int64_t ts) {
        Rec r{ts, "src" + std::to_string(rng() % 4), (int)(rng() % 4), {}, {}, true};
        for (size_t n = rng() % 9; n > 0; --n) r.words.push_back(rng() % 3 == 0 ? vocab[rng() % 3] : vocab[(rng() % vocab.size()) * (rng() % 100) / 100]);
        auto field = [&](const std::string& f) { if (std::find(r.fields.begin(), r.fields.end(), f) == r.fields.end()) r.fields.push_back(f); };
        for (size_t n = rng() % 4; n > 0; --n) field("ip=10.0." + std::to_string(rng() % 3) + "." + std::to_string(rng() % 12));
        if (rng() % 2) field(rng() % 9 ? "user=u" + std::to_string(rng() % 8) : "user=hai tu");
        if (rng() % 3 == 0) field("url=/a/" + std::string(1, (char)('a' + rng() % 5)) + "/" + std::to_string(rng() % 6) + (rng() % 5 ? "" : "?q=1&z=2"));
        return r;
    };
    int round = 0;
    for (int deg : {2, 8, 64, 64}) {
        const bool bulk = round != 3;  // vong cuoi: xay bang chen tung ban ghi
        std::vector<Rec> all;
        std::stringstream in;
        in << "dong sai dinh dang\n";
        for (int i = 0; i < 4000; ++i) {
            int64_t ts = T0 + i * span / 4000 - (rng() % 50 == 0 ? (int64_t)(rng() % 300) : 0);  // ~2% den tre
            all.push_back(make(ts));
            in << lineOf(all.back(), rng) << "\n";
        }
        lq::Built built(deg);
        lq::buildIndex(in, "t", bulk, built);
        std::string err;
        CHECK(built.bad == 1 && built.byTerm.validate(&err), "xay chi muc term: " << err);
        CHECK(built.commonWords > 0, "phai co tu pho bien de kiem thu nhanh doc thong diep");
        { lq::DiskStore d("t"); checkQueries(d, all, rng, T0, span, "tep", 60); }
        {
            lq::RamStore m("t");
            checkQueries(m, all, rng, T0, span, "RAM", 60);
            for (int i = 0; i < 300; ++i) {  // them ban ghi, co ca tu va gia tri truong moi
                Rec r = make(T0 + (int64_t)(rng() % (span + 500)));
                if (i % 10 == 0) { r.words.push_back("moi" + std::string(1, (char)('a' + next % 26))); r.fields.push_back("ip=10.9.9." + std::to_string(next++)); }
                if (i % 10 == 5) r.words.push_back("lamoi" + std::string(1, (char)('a' + next % 26)) + "7tail");  // tu co chu so, doan chu moi
                m.add(lineOf(r, rng));
                all.push_back(r);
            }
            checkQueries(m, all, rng, T0, span, "RAM sau add", 60);
            int64_t cut = T0 + 1500;
            uint64_t expect = 0;
            for (auto& r : all) if (r.ts < cut) { r.alive = false; ++expect; }
            CHECK(m.purgeBefore(cut) == expect, "purge so luong");
            CHECK(m.byTerm.validate(&err), "validate tidx sau purge: " << err);
            uint64_t entries = 0;  // moi truong / tu con song phai con dung mot muc trong cay term
            for (auto& r : all) if (r.alive) {
                entries += r.fields.size();
                std::set<std::string> w(r.words.begin(), r.words.end());
                for (auto& x : w) if (tix::indexable(x) && !m.terms.common(m.terms.find("word=" + x))) ++entries;
            }
            CHECK(m.byTerm.size() == entries, "so muc trong cay term sau purge " << m.byTerm.size() << " vs " << entries);
            checkQueries(m, all, rng, T0, span, "RAM sau purge", 60);
            m.save("t");
        }
        { lq::DiskStore d("t"); checkQueries(d, all, rng, T0, span, "tep sau save", 60); }
        ++round;
    }
    lq::DiskStore d("t");
    auto throws = [&](std::vector<std::string> a) {
        try { auto q = lq::parseQuery(a, d.dict); lq::Engine<lq::DiskStore>(d).count(q, T0, T0 + span); } catch (std::exception&) { return true; }
        return false;
    };
    CHECK(throws({"blok=1"}) && throws({"level>=LOI"}) && throws({"source=khongco"}) && throws({"word=hai tu"}) && throws({"text="}) &&
          throws({"abc"}) && !throws({"ip=khongco"}) && throws({"blok=*1*"}) && throws({"word=*hai tu*"}) && throws({"source=*a*"}) &&
          throws({"abc*"}) && !throws({"ip=*khongco*"}) && throws({"level=LOI"}), "bao loi dieu kien sai");
    { std::ofstream f("t.dat", std::ios::binary); f << std::string(256, 'x'); }
    bool old = false;
    try { logs::RecordFile f("t.dat", "rb"); } catch (std::exception& e) { old = std::string(e.what()).find("phien ban cu") != std::string::npos; }
    CHECK(old, "tep .dat phien ban cu phai bi tu choi");
    for (auto x : {"idx", "kidx", "tidx", "sfx", "src", "terms", "dat", "msg"}) std::remove((std::string("t.") + x).c_str());
    std::cout << "truy van theo truong va tu: xong\n";
}

// Tim chuoi con: cac truong hop ma chi muc co the bo sot neu lam sai
static void testLikeEdges() {
    const std::string day = "2026-11-03 09:00:0";
    std::string text = day + "1 INFO app exception42 raised\tip=10.0.0.12\turl=/a%b\n" + day + "2 INFO app plain exception\tip=10.0.0.1\turl=/axb\n" +
                       day + "3 INFO app " + std::string(80, 'k') + "\tip=110.0.0.1\turl=/" + std::string(5000, 'u') + "dich\n" +
                       day + "4 INFO app \xc4\x91\xe1\xbb\x93ng h\xe1\xbb\x93\tip=1\tuser=\xc4\x91\xe1\xba\xa1t\n";
    std::stringstream in(text);
    lq::Built b(4);
    lq::buildIndex(in, "t", true, b);
    auto n = [](auto& st, const std::string& arg) {
        lq::Engine<std::decay_t<decltype(st)>> e(st);
        return e.count(lq::parseQuery({arg}, st.dict), 0, tix::TIME_MAX);
    };
    auto like = [](auto& st, const lq::Cond& c) {
        lq::Query q;
        q.conds.push_back(c);
        return lq::Engine<std::decay_t<decltype(st)>>(st).count(q, 0, tix::TIME_MAX);
    };
    auto all = [&](auto& st, const char* tag) {
        CHECK(n(st, "word=*xcept*") == 2 && n(st, "word=*exception*") == 2 && n(st, "word=exception") == 1, tag << " tu co chu so khong bi bo sot");
        CHECK(n(st, "word=*kkkkkkkkkk*") == 1, tag << " tu qua dai khong lap chi muc");
        CHECK(n(st, "text=*TION42 RAI*") == 1 && n(st, "text=*2 r*") == 1 && n(st, "text=*n r*") == 0 && n(st, "text=* *") == 3, tag << " chuoi con co dau cach, chu so");
        CHECK(n(st, "ip=*10.0.0.1*") == 3 && n(st, "ip=*10.0.0.12*") == 1 && n(st, "ip=*0.0.0.1*") == 3 && n(st, "ip=*20.0.0.1*") == 0, tag << " chuoi con dai hon 8 ky tu");
        CHECK(n(st, "url=*dich*") == 1 && n(st, "url=*uuuuuuuuuuuu*") == 1 && n(st, "url=*%*") == 1 && n(st, "url=*_*") == 0, tag << " gia tri dai, ky tu dac biet");
        CHECK(like(st, lq::likeField("url", sfx::Like::sql("/a%b"), "")) == 2 && like(st, lq::likeField("url", sfx::Like::sql("/a_b"), "")) == 2 &&
              like(st, lq::likeField("ip", sfx::Like::sql("%.1"), "")) == 2 && like(st, lq::likeField("ip", sfx::Like::sql("1%0.1"), "")) == 2 &&
              like(st, lq::likeField("ip", sfx::Like::sql("1"), "")) == 1 && like(st, lq::likeField("ip", sfx::Like::sql("%"), "")) == 4 &&
              like(st, lq::likeField("ip", sfx::Like::sql(""), "")) == 0, tag << " LIKE");
        CHECK(like(st, lq::likeField("user", sfx::Like::sql("_\xe1\xba\xa1t"), "")) == 1 && n(st, "user=*\xe1\xba\xa1*") == 1 && n(st, "text=*\xe1\xbb\x93ng*") == 1,
              tag << " chu co dau");
    };
    { lq::DiskStore d("t"); all(d, "tep"); }
    {
        lq::RamStore m("t");
        all(m, "RAM");
        m.add(day + "5 INFO app loi zkw7.vqh8 moi\tip=77.8.9.1\tnut=a77");
        CHECK(n(m, "word=*zkw*") == 1 && n(m, "word=*vq*") == 1 && n(m, "word=*zkw7*") == 1 && n(m, "word=*mo*") == 1 && n(m, "ip=*7.8.9*") == 1 && n(m, "nut=*77*") == 1,
              "chuoi con trong ban ghi vua them");
        m.purgeBefore(logs::daysFromCivil(2026, 11, 3) * 86400 + 9 * 3600 + 5);
        CHECK(n(m, "ip=*10.0*") == 0 && n(m, "ip=*77*") == 1 && n(m, "word=*xcept*") == 0, "chuoi con sau khi xoa");
        m.save("t");
    }
    { lq::DiskStore d("t"); CHECK(n(d, "word=*zkw*") == 1 && n(d, "nut=*77*") == 1 && n(d, "ip=*10.0*") == 0, "chuoi con sau khi luu"); }
    for (auto x : {"idx", "kidx", "tidx", "sfx", "src", "terms", "dat", "msg"}) std::remove((std::string("t.") + x).c_str());
    std::cout << "tim chuoi con: xong\n";
}

// Ghi chi muc bi ngat o bat ky buoc nao: lan mo sau phai thay tron ven bo cu hoac tron ven bo moi
static void testInterruptedSave() {
    namespace fs = std::filesystem;
    const std::string day = "2026-11-03 09:00:0";
    auto ips = [](const std::string& ip) {  // cac thong diep co ip do, va tong so ban ghi
        lq::DiskStore d("t");
        uint64_t n = 0;
        std::string s;
        lq::Engine<lq::DiskStore> e(d);
        for (auto& h : e.find(lq::parseQuery({"ip=" + ip}, d.dict), 0, tix::TIME_MAX, 100, n)) s += d.dat.text(d.dat.head(h.id)) + ";";
        return s + std::to_string(d.records());
    };
    auto fresh = [&] {
        std::stringstream in(day + "1 INFO a mot\tip=1.1.1.1\n");
        lq::Built b(4);
        lq::buildIndex(in, "t", true, b);
    };
    // 1. Loi khi dang ghi tep moi: bo cu con nguyen; them va luu lai sau do khong lan gia tri
    fresh();
    fs::create_directories("t.new.terms/x");
    {
        lq::RamStore m("t");
        m.add(day + "2 INFO a hai\tip=8.8.8.8");
        bool failed = false;
        try { m.save("t"); } catch (std::exception&) { failed = true; }
        CHECK(failed && !fs::exists("t.commit") && !fs::exists("t.new.idx"), "save hong phai bao loi va don tep tam");
    }
    CHECK(ips("8.8.8.8") == "1" && ips("1.1.1.1") == "mot;1", "save hong phai giu bo cu");
    fs::remove_all("t.new.terms");
    { lq::RamStore m("t"); m.add(day + "3 INFO a ba\tip=7.7.7.7"); m.save("t"); }
    CHECK(ips("7.7.7.7") == "ba;2" && ips("8.8.8.8") == "2", "ban ghi khong duoc mang gia tri cua ban ghi khac");

    // 2. Dung sau khi da co tep danh dau va da doi ten k tep: lan mo sau lam not
    const std::vector<std::string> saved = {".idx", ".kidx", ".tidx", ".sfx", ".src", ".terms"};
    for (size_t k = 0; k <= saved.size(); ++k) {
        fresh();
        for (auto& e : saved) fs::copy_file("t" + e, "cu" + e, fs::copy_options::overwrite_existing);
        { lq::RamStore m("t"); m.add(day + "2 INFO a hai\tip=8.8.8.8"); m.save("t"); }
        for (size_t i = k; i < saved.size(); ++i) { fs::rename("t" + saved[i], "t.new" + saved[i]); fs::rename("cu" + saved[i], "t" + saved[i]); }
        { std::ofstream f("t.commit"); }
        CHECK(ips("8.8.8.8") == "hai;2" && ips("1.1.1.1") == "mot;2" && !fs::exists("t.commit"), "lam not viec doi ten, da xong " << k);
    }
    // 3. Tep tam con sot (chua co tep danh dau) khong duoc lan vao lan ghi sau
    { std::ofstream f("t.new.dat"); f << "rac"; }
    CHECK(ips("1.1.1.1") == "mot;2", "tep tam chua xong phai bi bo qua");
    { lq::RamStore m("t"); m.save("t"); }
    CHECK(ips("1.1.1.1") == "mot;2" && !fs::exists("t.new.dat"), "tep tam con sot khong duoc thay tep that");
    for (auto e : lq::FILES) { fs::remove("t" + std::string(e)); fs::remove("cu" + std::string(e)); }
    std::cout << "ghi chi muc bi ngat: xong\n";
}

// Cac truong hop bien da tung gay loi: nguon rong, dong qua nhieu truong, xay dung that bai, moc 2106
static void testBuildEdges() {
    const std::string day = "2026-11-03 09:00:0";
    auto build = [](const std::string& text) {
        std::stringstream in(text);
        lq::Built b(4);
        lq::buildIndex(in, "t", true, b);
        return b.bad;
    };
    auto srcOf = [](Val id) { lq::DiskStore d("t"); return d.dict.name(d.dat.head(id).src); };
    std::string many = day + "3 INFO x nhieu truong";
    for (int i = 0; i < 300; ++i) many += "\tip=" + std::to_string(i);
    CHECK(build(day + "1 INFO alpha mot\n" + day + "2 INFO  hai\n" + many + "\n" + day + "4 INFO gamma ba\n") == 1, "dong qua 255 truong la dong loi");
    CHECK(srcOf(0) == "alpha" && srcOf(1).empty() && srcOf(2) == "gamma", "nguon rong khong lam lech so hieu nguon");

    std::string tooMany;  // 129 nguon: khong xay duoc
    for (int i = 0; i < 129; ++i) tooMany += day + "1 INFO s" + std::to_string(i) + " x\n";
    bool failed = false;
    try { build(tooMany); } catch (std::exception&) { failed = true; }
    CHECK(failed && srcOf(2) == "gamma" && !std::ifstream("t.new.dat"), "xay dung that bai phai giu nguyen chi muc cu");

    { logs::RecordFile f("t.dat", "wb"); }  // tep ban ghi bi mat noi dung
    int refused = 0;
    try { lq::DiskStore d("t"); } catch (std::exception&) { ++refused; }
    try { lq::RamStore m("t"); } catch (std::exception&) { ++refused; }
    CHECK(refused == 2, ".dat it ban ghi hon chi muc phai bi tu choi");

    std::string last;  // ban ghi o dung giay cuoi cung bieu dien duoc
    for (int i = 0; i < 2000; ++i) last += logs::formatTime(tix::TIME_MAX - (i % 2) * 5) + " WARN a tu\tip=1\n";
    build(last);
    lq::DiskStore d("t");
    for (auto w : {mix::Way::COUNT, mix::Way::SCAN, mix::Way::AUTO})
        for (auto c : {"ip=1", "level>=WARN", "source=a"}) {
            uint64_t n = 0;
            for (auto& x : lq::Engine<lq::DiskStore>(d, lq::Join::AUTO, w).hist(lq::parseQuery({c}, d.dict), tix::TIME_MAX - 100, tix::TIME_MAX + 5000, 60)) n += x.second;
            CHECK(n == 2000, "hist qua moc 2106 voi " << c << ": " << n);
        }
    bool accent = false;
    try { lq::parseQuery({"word=\xc4\x91" "a"}, d.dict); } catch (std::exception&) { accent = true; }
    CHECK(accent, "tu co dau phai bao loi thay vi khop nham");
    for (auto x : {"idx", "kidx", "tidx", "sfx", "src", "terms", "dat", "msg"}) std::remove((std::string("t.") + x).c_str());
    std::cout << "truong hop bien khi xay dung: xong\n";
}

// ---------------------------------------------------------------- lop bang (sql.hpp)
struct Collect : sql::Sink {
    sql::Row title;
    std::vector<sql::Row> rows;
    std::string said;
    void head(const sql::Row& r) override { title = r; }
    void row(const sql::Row& r) override { rows.push_back(r); }
    void note(const std::string& s) override { said = s; }
};
static Collect ask(sql::Database& db, const std::string& s) { Collect c; db.exec(s, c); return c; }
static std::string errorOf(sql::Database& db, const std::string& s) {
    try { ask(db, s); } catch (std::exception& e) { return e.what(); }
    return "";
}
static std::string quote(const std::string& s) {
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("''") : std::string(1, c);
    return r + "'";
}
// Gia tri cac cot cua ban ghi thu id, tinh thang tu Rec
static std::vector<std::string> valuesOf(const Rec& r, size_t id, const std::string& col) {
    if (col == "id") return {std::to_string(id)};
    if (col == "time") return {logs::formatTime(r.ts)};
    if (col == "source") return {r.src};
    if (col == "level") return {logs::levelName((uint8_t)r.lvl)};
    if (col == "msg") return {r.msg};
    std::vector<std::string> v;
    for (auto& f : r.fields) if (f.compare(0, col.size() + 1, col + "=") == 0) v.push_back(f.substr(col.size() + 1));
    return v;
}

// Cau SELECT ngau nhien so voi vet can
static void checkSelects(sql::Database& db, const std::vector<Rec>& all, std::mt19937_64& rng, const char* tag, int Q) {
    const std::vector<std::string> names = {"id", "time", "source", "level", "ip", "url", "user", "msg"};
    auto kw = [&](std::string s) { if (rng() % 3 == 0) for (auto& c : s) c = (char)tolower(c); return s; };
    for (int it = 0; it < Q; ++it) {
        const int form = (int)(rng() % 4);  // 0: cot, 1: COUNT(*), 2: GROUP BY cot, 3: GROUP BY khung thoi gian
        std::vector<std::pair<std::string, std::function<bool(const Rec&, size_t)>>> cs;
        for (int n = (int)(rng() % 4); n > 0; --n) {
            const size_t at = rng() % all.size();
            const Rec& r = all[at];
            const int kind = (int)(rng() % 12);
            const std::string t = logs::formatTime(r.ts);
            const int64_t x = r.ts;
            if (kind == 0) cs.push_back({"time >= " + quote(t), [x](const Rec& y, size_t) { return y.ts >= x; }});
            else if (kind == 1) cs.push_back({"time < " + quote(t), [x](const Rec& y, size_t) { return y.ts < x; }});
            else if (kind == 2) {
                const int64_t z = x + (int64_t)(rng() % 3000) - 200;
                cs.push_back({"time " + kw("BETWEEN ") + quote(t) + kw(" AND ") + quote(logs::formatTime(z)), [x, z](const Rec& y, size_t) { return y.ts >= x && y.ts <= z; }});
            } else if (kind == 3) {
                if (rng() % 3) cs.push_back({"time <= " + quote(t), [x](const Rec& y, size_t) { return y.ts <= x; }});
                else if (rng() % 2) cs.push_back({"time > " + quote(t), [x](const Rec& y, size_t) { return y.ts > x; }});
                else cs.push_back({"time = " + quote(t), [x](const Rec& y, size_t) { return y.ts == x; }});
            } else if (kind == 4) {
                const int l = r.lvl;
                if (rng() % 2) cs.push_back({"level >= " + quote(logs::levelName((uint8_t)l)), [l](const Rec& y, size_t) { return y.lvl >= l; }});
                else cs.push_back({"level = " + quote(logs::levelName((uint8_t)l)), [l](const Rec& y, size_t) { return y.lvl == l; }});
            } else if (kind == 5) {
                const std::string v = rng() % 12 ? r.src : "khongco";
                cs.push_back({"source = " + quote(v), [v](const Rec& y, size_t) { return y.src == v; }});
            } else if (kind == 6 && form < 2) {
                cs.push_back({"id = " + std::to_string(at), [at](const Rec&, size_t i) { return i == at; }});
            } else if (kind <= 9 && !r.fields.empty()) {
                const std::string f = r.fields[rng() % r.fields.size()], name = f.substr(0, f.find('=')), v = f.substr(name.size() + 1);
                if (rng() % 2) {
                    const std::string w = rng() % 12 ? v : v + "x";
                    cs.push_back({name + " = " + quote(w), [name, w](const Rec& y, size_t i) { auto a = valuesOf(y, i, name); return std::count(a.begin(), a.end(), w) > 0; }});
                } else {
                    const std::string p = rng() % 3 ? likeFrom(v, rng) : v.substr(0, 1 + rng() % v.size()) + "%";
                    cs.push_back({name + kw(" LIKE ") + quote(p), [name, p](const Rec& y, size_t i) {
                        for (auto& a : valuesOf(y, i, name)) if (likeBrute(p.c_str(), a.c_str())) return true;
                        return false; }});
                }
            } else if (!r.msg.empty()) {
                const std::string p = rng() % 2 ? "%" + r.msg.substr(rng() % r.msg.size(), 1 + rng() % 8) + "%" : likeFrom(r.msg, rng), low = lowerOf(p);
                cs.push_back({"msg LIKE " + quote(p), [low](const Rec& y, size_t) { return likeBrute(low.c_str(), lowerOf(y.msg).c_str()); }});
            }
        }
        std::string tail;
        for (size_t i = 0; i < cs.size(); ++i) tail += kw(i ? " AND " : " WHERE ") + cs[i].first;
        std::vector<size_t> hit;
        for (size_t i = 0; i < all.size(); ++i)
            if (all[i].alive && std::all_of(cs.begin(), cs.end(), [&](auto& c) { return c.second(all[i], i); })) hit.push_back(i);
        std::stable_sort(hit.begin(), hit.end(), [&](size_t x, size_t y) { return all[x].ts < all[y].ts; });

        const size_t limit = rng() % 3 == 0 ? sql::ALL : rng() % 30;
        const std::string lim = limit == sql::ALL ? "" : kw(" LIMIT ") + std::to_string(limit);
        const bool desc = rng() % 2;
        std::string s;
        std::vector<sql::Row> want;
        std::map<std::string, uint64_t> g;  // GROUP BY
        bool byCount = false;
        if (form == 0) {
            std::vector<std::string> cols;
            for (auto& c : names) if (rng() % 3 == 0) cols.push_back(c);
            std::shuffle(cols.begin(), cols.end(), rng);
            std::string list;
            for (auto& c : cols) list += (list.empty() ? "" : ", ") + c;
            if (cols.empty()) { cols = names; list = "*"; }
            const int order = (int)(rng() % 3);
            s = kw("SELECT ") + list + kw(" FROM ") + "nhat_ky" + tail + (order == 0 ? "" : kw(" ORDER BY ") + "time" + (desc ? kw(" DESC") : order == 1 ? " ASC" : "")) + lim;
            if (order && desc) std::reverse(hit.begin(), hit.end());
            for (size_t k = 0; k < std::min(limit, hit.size()); ++k) {
                sql::Row x;
                for (auto& c : cols) {
                    std::string v;
                    for (auto& y : valuesOf(all[hit[k]], hit[k], c)) v += (v.empty() ? "" : ", ") + y;
                    x.push_back(v.empty() && c != "msg" ? "NULL" : v);
                }
                want.push_back(x);
            }
        } else if (form == 1) {
            s = kw("SELECT COUNT(*) FROM ") + "nhat_ky" + tail;
            want = {{std::to_string(hit.size())}};
        } else {
            const char* by[] = {"ip", "user", "url", "source", "level"}, *fn[] = {"MINUTE(time)", "HOUR(time)", "DAY(time)"};
            const size_t cut[] = {17, 14, 10};
            const size_t f = rng() % 3;
            const std::string key = form == 2 ? by[rng() % 5] : fn[f];
            for (size_t i : hit) {
                if (form == 2) for (auto& v : valuesOf(all[i], i, key)) ++g[v];
                else ++g[logs::formatTime(all[i].ts).substr(0, cut[f]) + (f == 0 ? "00" : f == 1 ? "00:00" : "")];
            }
            const int order = (int)(rng() % 3);  // 0: khong co, 1: theo nhom, 2: theo COUNT(*)
            byCount = order == 2 || (order == 0 && form == 2);
            const bool down = order == 0 ? form == 2 : desc;
            s = kw("SELECT ") + key + ", COUNT(*)" + kw(" FROM ") + "nhat_ky" + tail + kw(" GROUP BY ") + key +
                (order == 0 ? "" : kw(" ORDER BY ") + (order == 1 ? key : std::string("COUNT(*)")) + (desc ? " DESC" : "")) + lim;
            for (auto& x : g) want.push_back({x.first, std::to_string(x.second)});
            std::stable_sort(want.begin(), want.end(), [&](auto& x, auto& y) {
                int64_t a, b;
                if (byCount) { a = std::stoll(x[1]); b = std::stoll(y[1]); }
                else if (key == "level") { a = logs::levelFrom(x[0]); b = logs::levelFrom(y[0]); }
                else { a = x[0].compare(y[0]); b = 0; }
                return down ? a > b : a < b;
            });
            if (want.size() > limit) want.resize(limit);
        }
        auto got = ask(db, s);
        bool ok = got.rows.size() == want.size();
        std::set<std::string> seen;
        for (size_t i = 0; ok && i < want.size(); ++i)  // cung so luong thi thu tu cac nhom khong quy dinh
            ok = byCount ? got.rows[i][1] == want[i][1] && std::to_string(g[got.rows[i][0]]) == want[i][1] && seen.insert(got.rows[i][0]).second
                         : got.rows[i] == want[i];
        CHECK(ok, tag << " [" << s << "] " << got.rows.size() << " dong, can " << want.size());
        if (it % 5 == 0) {
            auto e = ask(db, "EXPLAIN " + s);
            CHECK(e.rows.size() == 10 && e.rows[3][1] == std::to_string(want.size()), tag << " EXPLAIN " << s);
        }
    }
}

static void testSql(std::mt19937_64& rng) {
    namespace fs = std::filesystem;
    fs::remove_all("tsql");
    fs::remove("tsql.log");
    fs::remove("tlink.idx");
    const int64_t T0 = logs::daysFromCivil(2026, 11, 3) * 86400 + 20 * 3600 + 1234;
    const char* words[] = {"the", "Failed", "password", "error42", "it's", "50%", "a_b", "connection", "Reset", "x9"};
    auto make = [&](int64_t ts) {
        Rec r{ts, "src" + std::to_string(rng() % 3), (int)(rng() % 4), {}, {}, true, {}};
        for (size_t n = rng() % 6; n > 0; --n) r.msg += (r.msg.empty() ? "" : " ") + std::string(words[rng() % 10]);
        auto field = [&](const std::string& f) { if (std::find(r.fields.begin(), r.fields.end(), f) == r.fields.end()) r.fields.push_back(f); };
        for (size_t n = rng() % 4; n > 0; --n) field("ip=10.0." + std::to_string(rng() % 3) + "." + std::to_string(rng() % 12));
        if (rng() % 2) field(rng() % 5 ? "user=u" + std::to_string(rng() % 8) : "user=o'hai tu");
        if (rng() % 3 == 0) field("url=/a_" + std::string(1, (char)('a' + rng() % 5)) + "/" + std::to_string(rng() % 6) + "%20");
        return r;
    };
    std::vector<Rec> all;
    {
        std::ofstream f("tsql.log");
        f << "dong sai dinh dang\n";
        for (int i = 0; i < 1500; ++i) {
            Rec r = make(T0 + i / 4 * 240 + (int64_t)(rng() % 5) * 60);  // nhieu ban ghi cung mot giay
            f << logs::formatTime(r.ts) << " " << logs::levelName((uint8_t)r.lvl) << " " << r.src << " " << r.msg;
            for (auto& x : r.fields) f << "\t" << x;
            f << "\n";
            all.push_back(r);
        }
    }
    {
        sql::Database db("tsql");
        CHECK(ask(db, "show tables").rows.empty(), "co so du lieu moi khong co bang");
        CHECK(ask(db, "CREATE TABLE nhat_ky FROM 'tsql.log'").said.find("1500 dong, bo qua 1") != std::string::npos, "CREATE TABLE");
        checkSelects(db, all, rng, "tep", 250);
        auto insert = [&](const Rec& r) {
            std::string s = "INSERT INTO nhat_ky VALUES (" + quote(logs::formatTime(r.ts)) + ", " + quote(logs::levelName((uint8_t)r.lvl)) + ", " + quote(r.src) + ", " + quote(r.msg);
            for (auto& x : r.fields) s += ", " + quote(x);
            ask(db, s + ")");
            all.push_back(r);
        };
        for (int i = 0; i < 100; ++i) {
            Rec r = make(T0 - 5000 + (int64_t)(rng() % 100000));
            if (i % 7 == 0) r.fields.push_back("ip=172.16.0." + std::to_string(i));
            insert(r);
        }
        checkSelects(db, all, rng, "sau INSERT", 250);
        const int64_t cut = T0 + 20000;
        size_t dead = 0;
        for (auto& r : all) if (r.ts < cut) { r.alive = false; ++dead; }
        CHECK(ask(db, "DELETE FROM nhat_ky WHERE time < " + quote(logs::formatTime(cut))).said.find("Da xoa " + std::to_string(dead) + " dong") == 0, "DELETE");
        checkSelects(db, all, rng, "sau DELETE", 250);
        CHECK(db.unsaved() == "nhat_ky" && ask(db, "SAVE").said == "Da luu nhat_ky" && db.unsaved().empty(), "SAVE");
        CHECK(ask(db, "INSERT INTO nhat_ky VALUES ('2026-12-01', 'INFO', 's', 'm', 'moi=1', 'moi2=1', 'moi=1')").said.find("cot moi: moi moi2 (") != std::string::npos, "INSERT cot moi");
        CHECK(ask(db, "SELECT moi FROM nhat_ky WHERE moi = 1").rows.size() == 1, "cot moi dung duoc ngay");
    }  // khong SAVE: hai cot moi phai mat, con lai giu nguyen
    {
        sql::Database db("tsql");
        CHECK(ask(db, "SHOW TABLES").rows.size() == 1 && ask(db, "DESCRIBE nhat_ky").rows.size() == 8, "mo lai co so du lieu");
        checkSelects(db, all, rng, "mo lai", 150);

        // Gan bang vao chi muc da co
        CHECK(errorOf(db, "CREATE TABLE khac FROM 'tsql/nhat_ky'").find("da la bang nhat_ky") != std::string::npos, "mot chi muc chi thuoc mot bang");
        { std::ifstream f("tsql.log"); lq::Built b(16); lq::buildIndex(f, "t", true, b); }
        ask(db, "CREATE TABLE khac FROM 't'");
        CHECK(ask(db, "SELECT COUNT(*) FROM khac").rows == std::vector<sql::Row>{{"1500"}}, "bang dung chi muc co san");
        sql::Database again("tsql");
        CHECK(ask(again, "SHOW TABLES").rows.size() == 2, "danh muc co hai bang");
        std::remove("t.idx");
        sql::Database broken("tsql");
        auto v = ask(broken, "SHOW TABLES").rows;
        CHECK(v.size() == 2 && v[0][1] == "loi" && v[1][1] != "loi", "mot bang hong khong anh huong bang khac");

        // Hai cach viet cua cung mot duong dan
        CHECK(errorOf(db, "CREATE TABLE nua FROM 'tsql/../tsql/nhat_ky'").find("da la bang nhat_ky") != std::string::npos, "duong dan khac, cung mot chi muc");
        fs::create_hard_link("tsql/nhat_ky.idx", "tlink.idx");
        CHECK(errorOf(db, "CREATE TABLE nua FROM 'tlink'").find("da la bang nhat_ky") != std::string::npos, "ten khac cua cung mot tep");
        fs::remove("tlink.idx");

        // Truong trung ten cot co san phai duoc bao
        { std::ofstream f("t.log"); f << "2026-11-03 09:00:00 INFO app x\tid=77\ttime=5ms\tok=1\n"; }
        struct Notes : sql::Sink { std::string all; void note(const std::string& s) override { all += s + "\n"; } } notes;
        db.exec("CREATE TABLE trung FROM 't.log'", notes);
        CHECK(notes.all.find("truong id, time ") != std::string::npos, "bao truong bi che: " << notes.all);

        // Khong ghi duoc danh muc thi tao lai duoc sau do
        fs::create_directories("tsql/catalog.txt.new/x");
        CHECK(!errorOf(db, "CREATE TABLE lai FROM 't.log'").empty() && !fs::exists("tsql/lai.idx"), "danh muc hong khong de lai tep");
        fs::remove_all("tsql/catalog.txt.new");
        CHECK(errorOf(db, "CREATE TABLE lai FROM 't.log'").empty(), "tao lai bang sau loi");

        // Moi cau sai phai bao loi neu dung van de
        { std::ofstream f("t.log"); f << "khong co gi\n"; }
        const std::vector<std::pair<std::string, std::string>> bad = {
            {"SELECT * FROM khong", "khong co bang khong"}, {"SELECT ipp FROM nhat_ky", "khong co cot ipp"}, {"SELECT * FROM nhat_ky WHERE ipp = 1", "khong co cot ipp"},
            {"SELECT * FROM nhat_ky GROUP BY ipp", "khong co cot ipp"}, {"SELECT ip FROM nhat_ky ORDER BY ip", "ORDER BY ip"}, {"SELECT ip, COUNT(*) FROM nhat_ky", "can GROUP BY"},
            {"SELECT user, COUNT(*) FROM nhat_ky GROUP BY ip", "cot user phai nam trong GROUP BY"}, {"SELECT * FROM nhat_ky GROUP BY ip", "SELECT *"},
            {"SELECT time, COUNT(*) FROM nhat_ky GROUP BY time", "HOUR(time)"}, {"SELECT HOUR(time) FROM nhat_ky", "GROUP BY HOUR(time)"},
            {"SELECT HOUR(ip) FROM nhat_ky", "chi nhan cot time"}, {"SELECT SUM(id) FROM nhat_ky", "SUM()"}, {"SELECT COUNT(ip) FROM nhat_ky", "COUNT(*)"},
            {"SELECT * FROM nhat_ky WHERE time = '2026-02-30'", "2026-02-30"}, {"SELECT * FROM nhat_ky WHERE time > 'hom qua'", "hom qua"}, {"SELECT * FROM nhat_ky WHERE time > '2026-11-03 25:00:00'", "25:00"},
            {"SELECT * FROM nhat_ky WHERE time LIKE '2026%'", "cot time"}, {"SELECT * FROM nhat_ky WHERE level = 'LOI'", "LOI"}, {"SELECT * FROM nhat_ky WHERE level < 'WARN'", "cot level"},
            {"SELECT * FROM nhat_ky WHERE msg = 'x'", "cot msg"}, {"SELECT * FROM nhat_ky WHERE ip > '1'", "cot ip"}, {"SELECT * FROM nhat_ky WHERE id = 'x'", "id phai la so"},
            {"SELECT * FROM nhat_ky WHERE source LIKE 's%'", "cot source"}, {"SELECT * FROM nhat_ky WHERE ip = 10.0.0.1", "nhay don"}, {"SELECT * FROM nhat_ky WHERE ip = \"1\"", "nhay kep"},
            {"SELECT * FROM nhat_ky WHERE ip = '1", "dau nhay don dong"}, {"SELECT * FROM nhat_ky WHERE ip = '1' OR ip = '2'", "OR"}, {"SELECT * FROM nhat_ky WHERE ip != '1'", "'!='"},
            {"SELECT * FROM nhat_ky WHERE ip = < '1'", "'<'"}, {"SELECT * FROM nhat_ky WHERE ip", "da het"}, {"SELECT * FROM nhat_ky, khac", "mot bang"}, {"SELECT * FROM nhat_ky JOIN khac", "JOIN"},
            {"SELECT * FROM nhat_ky LIMIT -1", "cau lenh: -"}, {"SELECT * FROM nhat_ky LIMIT x", "LIMIT"}, {"SELECT FROM nhat_ky", "ten cot"}, {"SELECT * nhat_ky", "FROM"}, {"SELECT * FROM nhat_ky WHERE ip = '1' 5", "'5'"},
            {"SELECT ip, COUNT(*) FROM nhat_ky WHERE id = 1 GROUP BY ip", "dieu kien id"}, {"UPDATE nhat_ky", "'update'"}, {"EXPLAIN DELETE FROM nhat_ky", "EXPLAIN"},
            {"DELETE FROM nhat_ky", "DELETE"}, {"DELETE FROM nhat_ky WHERE ip = '1'", "DELETE"}, {"DELETE FROM nhat_ky WHERE time < '2026-11-04' AND ip = '1'", "DELETE"}, {"DELETE FROM nhat_ky WHERE time > '2026-11-04'", "DELETE"},
            {"INSERT INTO nhat_ky VALUES ('2026-11-04', 'INFO', 's')", "4 gia tri"}, {"INSERT INTO nhat_ky VALUES ('2026-11-04', 'INFO', 's s', 'm')", "source"},
            {"INSERT INTO nhat_ky VALUES ('2026-11-04', 'INFO', 's', 'm', 'ip')", "'ip'"}, {"INSERT INTO nhat_ky VALUES ('2026-11-04', 'INFO', 's', 'm', 'time=1')", "'time=1'"},
            {"INSERT INTO nhat_ky VALUES ('2026-11-04', 'INFO', 's', 'a\nb')", "xuong dong"}, {"INSERT INTO nhat_ky VALUES ('1950-01-01', 'INFO', 's', 'm')", "1970"},
            {"CREATE TABLE nhat_ky FROM 'tsql.log'", "da co bang"}, {"CREATE TABLE moi FROM 'khong.log'", "khong.log"}, {"CREATE TABLE moi FROM 't.log'", "khong co dong log"},
            {"CREATE TABLE khac2 (id INT)", "FROM"}, {"", "khong ho tro lenh"}};
        for (auto& b : bad) {
            const std::string e = errorOf(db, b.first);
            CHECK(e.find(b.second) != std::string::npos, "[" << b.first << "] phai bao loi co \"" << b.second << "\", nhan duoc: " << e);
        }
        CHECK(db.unsaved().empty() && !fs::exists("tsql/moi.idx") && !fs::exists("tsql/moi.dat"), "cau lenh sai khong de lai thay doi");
        CHECK(ask(db, "SELECT COUNT(*) FROM nhat_ky").rows == ask(db, "SELECT COUNT(*) FROM nhat_ky WHERE time >= '1970-01-01' AND time <= '2106-01-01'").rows, "khoang thoi gian rat rong");
    }
    {   // JSON: ky tu dac biet, loi thi khong co dong nao, moi cau lenh bat dau lai tu dau
        sql::JsonWriter j;
        j.head({"a", "b\"c"});
        j.row({"x\\y", "tab\there"});
        j.row({"", "\xc4\x91 | <b>"});
        j.note("xong");
        CHECK(j.finish("", 1.5, "t").find("{\"columns\": [\"a\", \"b\\\"c\"], \"rows\": [[\"x\\\\y\", \"tab\\u0009here\"], [\"\", \"\xc4\x91 | <b>\"]], "
                                          "\"notes\": [\"xong\"], \"error\": \"\", \"ms\": 1.5") == 0, "JSON co ky tu dac biet");
        j.head({"a"});
        j.row({"1"});
        CHECK(j.finish("hong", 0, "").find("{\"columns\": [], \"rows\": [], \"notes\": [], \"error\": \"hong\"") == 0, "JSON khi co loi");
        CHECK(j.finish("", 0, "").find("{\"columns\": [], \"rows\": [], \"notes\": [], \"error\": \"\"") == 0, "JSON khong lan cau truoc");
    }
    CHECK(sql::endOf("a ';' b") == std::string::npos && sql::endOf("a 'x;''' ; b") == 9, "dau ; trong chuoi");
    for (auto e : lq::FILES) std::remove(("t" + std::string(e)).c_str());
    fs::remove("t.log");
    fs::remove("tsql.log");
    fs::remove_all("tsql");
    std::cout << "lop bang SQL: xong\n";
}

static std::string drawn(const BPlusTree& t) { std::ostringstream o; t.print(o); return o.str(); }

// Dinh nghia va hai thuat toan mot luot cua cay B+ bac t: moi nut khac goc co t-1 .. 2t-1 khoa;
// chen tach nut day tren duong di xuong, xoa tang khoa cho nut toi thieu tren duong di xuong.
static void testDefinition() {
    for (int bad : {-1, 0, 1}) {
        bool refused = false;
        try { BPlusTree t(bad); } catch (std::invalid_argument&) { refused = true; }
        CHECK(refused, "bac t = " << bad << " phai bi tu choi");
    }
    {   // t = 2: nut day co 3 khoa; la tach thanh t-1 va t khoa, khoa dau la phai duoc sao chep len cha
        BPlusTree t(2);
        for (Key k : {10, 20, 30}) t.insert(k, 0);
        CHECK(drawn(t) == "Tang 0: [10 20 30]\n", "2t-1 khoa van vua mot nut\n" << drawn(t));
        t.insert(40, 0);
        CHECK(drawn(t) == "Tang 0: [20](1,3) \nTang 1: [10] -> [20 30 40]\n", "tach la day\n" << drawn(t));
        for (Key k : {50, 60}) t.insert(k, 0);
        CHECK(drawn(t) == "Tang 0: [20 30 40](1,1,1,3) \nTang 1: [10] -> [20] -> [30] -> [40 50 60]\n", "goc day\n" << drawn(t));
        // goc day bi tach ngay khi di qua, du la can chen con cho
        t.insert(15, 0);
        CHECK(drawn(t) == "Tang 0: [30](3,4) \nTang 1: [20](2,1) [40](1,3) \nTang 2: [10 15] -> [20] -> [30] -> [40 50 60]\n", "tach goc tren duong di xuong\n" << drawn(t));
        CHECK(t.validate(), "validate");
    }
    {   // xoa: la con t-1 khoa van hop le; khoa phan cach bi xoa duoc thay bang khoa nho nhat cua cay con phai
        BPlusTree t(2);
        for (Key k : {10, 20, 30, 40}) t.insert(k, 0);
        t.erase(20);
        CHECK(drawn(t) == "Tang 0: [30](1,2) \nTang 1: [10] -> [30 40]\n", "khoa thay the\n" << drawn(t));
        t.erase(40);
        CHECK(drawn(t) == "Tang 0: [30](1,1) \nTang 1: [10] -> [30]\n", "la toi thieu\n" << drawn(t));
        t.erase(10);
        CHECK(drawn(t) == "Tang 0: [30]\n", "gop hai la, cay thap di\n" << drawn(t));
        CHECK(t.erase(99) == 0 && t.size() == 1 && t.validate(), "xoa khoa khong co");
    }
    {   // xoa khoa khong co van phai giu nguyen du lieu va bo dem, du duong di co the bi sap xep lai
        BPlusTree t(2);
        for (Key k = 1; k <= 40; ++k) t.insert(k * 2, (Val)k);
        for (Key k = 1; k <= 81; k += 2) CHECK(t.erase(k) == 0 && t.validate() && t.size() == 40, "xoa khoa khong co " << k);
    }
    std::cout << "dinh nghia va thuat toan mot luot: xong\n";
}

// test [cay|log|sql] : khong co tham so thi chay tat ca; moi phan ghi tep tam vao thu muc hien tai
int main(int argc, char** argv) {
    const std::string part = argc > 1 ? argv[1] : "";
    auto want = [&](const char* p) { return part.empty() || part == p; };
    std::mt19937_64 rng(argc > 2 ? std::stoull(argv[2]) : 2026);
    if (want("cay")) testDefinition();
    if (want("cay")) for (int deg : {2, 3, 4, 8, 32, 102}) {
        BPlusTree t(deg);
        std::multimap<Key, Val> ref;
        const Key maxKey = 400;
        std::uniform_int_distribution<Key> dk(0, maxKey);
        Val id = 0;
        for (int step = 0; step < 6000; ++step) {
            int op = rng() % 10;
            if (op < 6) { Key k = dk(rng); t.insert(k, id); ref.insert({k, id}); ++id; }
            else if (op < 9) {
                Key k = dk(rng);
                size_t r = t.erase(k);
                CHECK(r == ref.count(k), "erase so luong t=" << deg);
                ref.erase(k);
            } else {
                Key a = dk(rng), b = a + rng() % 20;
                uint64_t r = t.eraseRange(a, b);
                uint64_t c = 0;
                for (auto it = ref.lower_bound(a); it != ref.end() && it->first <= b;) { it = ref.erase(it); ++c; }
                CHECK(r == c, "eraseRange");
            }
            if (step % 500 == 0) checkAgainst(t, ref, rng, maxKey);
        }
        checkAgainst(t, ref, rng, maxKey);
        // xoa het
        for (Key k = 0; k <= maxKey; ++k) { t.erase(k); ref.erase(k); }
        checkAgainst(t, ref, rng, maxKey);
        CHECK(t.height() == 1, "cay rong phai con 1 tang");

        // bulk-load voi nhieu muc lap day + luu/doc tep
        {
            for (double fill : {0.5, 0.7, 1.0}) {
                std::vector<std::pair<Key, Val>> data;
                std::multimap<Key, Val> ref2;
                for (Val i = 0; i < 20000; ++i) { Key k = (Key)(i / 7) * 3 + (rng() % 2); data.push_back({k, i}); }
                for (Val i = 0; i < 2500; ++i) data.push_back({4242, 500000 + i});  // 1 khoa -> nhieu trang tran
                std::stable_sort(data.begin(), data.end(), [](auto& x, auto& y) { return x.first < y.first; });
                for (auto& kv : data) ref2.insert(kv);
                BPlusTree b(deg);
                b.bulkLoad(data, fill);
                checkAgainst(b, ref2, rng, 9000);
                // sau bulk-load van chen/xoa duoc
                for (int s = 0; s < 500; ++s) { Key k = rng() % 9000; b.insert(k, 999999); ref2.insert({k, 999999}); }
                for (int s = 0; s < 500; ++s) { Key k = rng() % 9000; b.erase(k); ref2.erase(k); }
                checkAgainst(b, ref2, rng, 9000);
                b.save("t.idx");
                BPlusTree c(2);
                c.load("t.idx");
                checkAgainst(c, ref2, rng, 9000);
                DiskIndex d("t.idx");
                for (int q = 0; q < 50; ++q) {
                    Key a = rng() % 9000, z = a + rng() % 500;
                    CHECK(d.countRange(a, z) == b.countRange(a, z), "DiskIndex countRange");
                    std::multiset<std::pair<Key, Val>> x, y;
                    d.range(a, z, [&](Key k, Val v) { x.insert({k, v}); return true; });
                    b.range(a, z, [&](Key k, Val v) { y.insert({k, v}); return true; });
                    CHECK(x == y, "DiskIndex range");
                }
                // bo dem trang khong duoc lam doi ket qua, ke ca khi chi co 1 - 3 trang
                for (uint32_t cap : {0u, 1u, 3u}) {
                    DiskIndex e("t.idx", cap);
                    for (int q = 0; q < 40; ++q) {
                        Key a = rng() % 9000, z = a + rng() % 500;
                        std::vector<std::pair<Key, Val>> x, y;
                        e.range(a, z, [&](Key k, Val v) { x.push_back({k, v}); return true; });
                        d.range(a, z, [&](Key k, Val v) { y.push_back({k, v}); return true; });
                        CHECK(x == y && e.countRange(a, z) == x.size(), "DiskIndex voi bo dem " << cap << " trang");
                    }
                    CHECK(cap ? e.cacheHits < e.pageReads : e.cacheHits == 0, "dem so trang lay tu bo dem");
                }
                CHECK(d.cacheHits > 0 && d.pageReads > d.cacheHits, "bo dem phai co tac dung");
            }
        }
        std::cout << "bac t=" << deg << ": xong\n";
    }
    if (want("cay")) { testComposite(rng); testTerms(rng); }
    if (want("log")) { testParse(); testBuildEdges(); testLikeEdges(); testInterruptedSave(); testRealQueries(rng); }
    if (want("sql")) testSql(rng);
    std::remove("t.idx");
    std::cout << (fails ? "CO LOI: " : "TAT CA DEU DUNG, so loi = ") << fails << "\n";
    return fails ? 1 : 0;
}
