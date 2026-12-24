// logquery.hpp - Truy van ket hop khoang thoi gian + nguon + muc do + truong rieng + tu trong thong diep
//
// Bon chi muc B+: byTime (.idx)  khoa = thoi gian
//                 byKey  (.kidx) khoa = (nguon, muc do, thoi gian)
//                 byTerm (.tidx) khoa = (term, thoi gian), xem termindex.hpp
//                 bySfx  (.sfx)  khoa = 8 ky tu dau cua hau to, gia tri = term, xem likeindex.hpp
//
// Cach tra loi mot truy van nhieu dieu kien (noi bang AND):
//   1. Dem so ban ghi cua tung dieu kien trong [a, b], moi phep dem O(log n).
//   2. Bat dau tu dieu kien it ban ghi nhat (danh sach ung vien).
//   3. Moi dieu kien con lai: GOP voi danh sach cua no (hai day cung thu tu), hoac KIEM TRA thang tren
//      tung ban ghi ung vien - chon cach uoc luong doc it trang hon.
//   4. Tu pho bien, tu co chu so va cum tu khong co chi muc thi doc thong diep cua cac ung vien con lai.
//  Dieu kien chuoi con (truong=*abc*): cay hau to doi mau thanh tap term, roi lam nhu dieu kien tien to.
//
// Moi ham chay duoc tren ca DiskStore (doc truc tiep tep) va RamStore (che do shell).
#pragma once
#include "bptree.hpp"
#include "likeindex.hpp"
#include "logstore.hpp"
#include "multiindex.hpp"
#include "termindex.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <istream>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lq {
using bpt::BPlusTree;
using bpt::Key;
using bpt::Val;
using mix::Way;
using tix::Span;

// ============================================================================
//  Xay dung chi muc tu tep log dang dong
// ============================================================================
struct Built {
    BPlusTree byTime, byKey, byTerm, bySfx;
    double msTime = 0, msKey = 0, msTerm = 0, msSfx = 0;
    size_t bad = 0;
    int sources = 0;
    uint32_t terms = 0, commonWords = 0;
    explicit Built(int order) : byTime(order), byKey(order), byTerm(order), bySfx(order) {}
};

inline void buildFiles(std::istream& in, const std::string& prefix, bool bulk, Built& out) {
    using Clock = std::chrono::steady_clock;
    logs::RecordFile dat(prefix + ".dat", "wb");
    mix::SourceDict dict;
    std::unordered_map<std::string, uint32_t> ids;  // ten term -> so hieu tam (thu tu gap)
    std::vector<uint64_t> freq;                     // so ban ghi chua term
    auto idOf = [&](const std::string& name) {
        auto it = ids.emplace(name, (uint32_t)freq.size());
        if (it.second) freq.push_back(0);
        ++freq[it.first->second];
        return it.first->second;
    };
    std::vector<logs::Head> heads;
    std::vector<uint32_t> list;       // term cua cac ban ghi noi tiep nhau: truong truoc, tu sau
    std::vector<uint64_t> begin{0};   // ban ghi i: list[begin[i] .. begin[i+1])
    std::unordered_set<std::string> letters;  // cac doan chu cua nhung tu khong lap chi muc
    std::string line;
    logs::LogRecord r;
    while (std::getline(in, line)) {
        if (!logs::parseLine(line, r) || r.ts < 0 || r.ts > tix::TIME_MAX || r.fields.size() > 255) { ++out.bad; continue; }
        logs::Head h{};
        h.ts = r.ts;
        h.level = r.level;
        h.src = (uint16_t)dict.id(r.source, true);
        h.len = (uint32_t)r.msg.size();
        h.off = dat.putText(r.msg);
        h.nterm = (uint8_t)r.fields.size();
        for (auto& f : r.fields) list.push_back(idOf(f));
        std::vector<std::string> ws;
        tix::tokenize(r.msg, [&](const std::string& w) {
            if (!tix::indexable(w)) sfx::lettersOf(w, [&](const std::string& x) { letters.insert(x); });
            else if (std::find(ws.begin(), ws.end(), w) == ws.end()) ws.push_back(w);
        });
        for (auto& w : ws) list.push_back(idOf("word=" + w));
        begin.push_back(list.size());
        heads.push_back(h);
    }
    const size_t N = heads.size();

    // Danh lai so hieu theo thu tu tu dien, danh dau tu pho bien
    std::vector<const std::pair<const std::string, uint32_t>*> order;
    order.reserve(ids.size());
    for (auto& e : ids) order.push_back(&e);
    std::sort(order.begin(), order.end(), [](auto x, auto y) { return x->first < y->first; });
    std::vector<uint32_t> newId(order.size());
    std::vector<std::string> names;
    std::vector<char> common;
    for (size_t i = 0; i < order.size(); ++i) {
        newId[order[i]->second] = (uint32_t)i;
        names.push_back(order[i]->first);
        bool c = order[i]->first.compare(0, 5, "word=") == 0 && freq[order[i]->second] > tix::commonLimit(N);
        common.push_back(c);
        out.commonWords += c;
    }
    order.clear();
    std::unordered_map<std::string, uint32_t>().swap(ids);

    auto load = [&](BPlusTree& t, std::vector<std::pair<Key, Val>>& kv, double& ms, const std::string& path) {
        auto t0 = Clock::now();
        if (bulk) {
            bpt::sortByKey(kv);
            t.bulkLoad(kv, 1.0);
        } else {
            for (auto& x : kv) t.insert(x.first, x.second);
        }
        ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        t.save(path);
        std::vector<std::pair<Key, Val>>().swap(kv);
    };
    std::vector<std::pair<Key, Val>> kv;
    kv.reserve(N);
    for (size_t i = 0; i < N; ++i) kv.push_back({heads[i].ts, (Val)i});
    load(out.byTime, kv, out.msTime, prefix + ".idx");
    kv.reserve(N);
    for (size_t i = 0; i < N; ++i) kv.push_back({mix::pack(heads[i].src, heads[i].level, heads[i].ts), (Val)i});
    load(out.byKey, kv, out.msKey, prefix + ".kidx");
    for (size_t i = 0; i < N; ++i) {
        for (uint64_t j = begin[i]; j < begin[i + 1]; ++j) {
            list[j] = newId[list[j]];
            if (!common[list[j]]) kv.push_back({tix::pack(list[j], heads[i].ts), (Val)i});
        }
        dat.putHead(heads[i], list.data() + begin[i], heads[i].nterm);
    }
    dat.flush();
    load(out.byTerm, kv, out.msTerm, prefix + ".tidx");
    for (auto& x : letters)  // cac dau READ_TEXT dung dau danh sach cua moi khoa
        for (Key k : sfx::keysOf(x.data(), x.size())) kv.push_back({k, sfx::READ_TEXT});
    std::sort(kv.begin(), kv.end());
    kv.erase(std::unique(kv.begin(), kv.end()), kv.end());
    for (size_t i = 0; i < names.size(); ++i)
        for (Key k : sfx::keysOfTerm(names[i])) kv.push_back({k, (Val)i});
    load(out.bySfx, kv, out.msSfx, prefix + ".sfx");

    dict.save(prefix + ".src");
    out.sources = dict.size();
    out.terms = (uint32_t)names.size();
    tix::TermDict td;
    td.assign(std::move(names), std::move(common));
    td.save(prefix + ".terms");
}

const char* const FILES[] = {".dat", ".msg", ".idx", ".kidx", ".tidx", ".sfx", ".src", ".terms"};  // cac tep cua mot chi muc

// Thay ca bo tep cua mot chi muc nhu MOT viec, du chuong trinh dung giua chung:
//   1. ghi du cac tep moi voi ten tam (them ".new")   loi o day: xoa tep tam, chi muc dang co con nguyen
//   2. tao tep danh dau ".commit"                     tu day bo tep moi la bo dung
//   3. doi ten tung tep, roi xoa tep danh dau         dung giua chung: lan mo sau lam tiep buoc 3
// Neu ghi de thang len tep cu ma dung nua duong thi cay va tu dien lech nhau, ban ghi se mang nham gia tri.
inline void finishReplace(const std::string& prefix) {
    namespace fs = std::filesystem;
    if (!fs::exists(prefix + ".commit")) return;
    for (auto e : FILES) if (fs::exists(prefix + ".new" + e)) fs::rename(prefix + ".new" + e, prefix + e);
    fs::remove(prefix + ".commit");
}
template <class Write>
void replaceFiles(const std::string& prefix, Write write) {
    namespace fs = std::filesystem;
    const std::string tmp = prefix + ".new";
    auto clean = [&] { std::error_code ignore; for (auto e : FILES) fs::remove(tmp + e, ignore); };
    finishReplace(prefix);
    clean();  // tep tam con sot cua mot lan ghi bi ngat
    try {
        write(tmp);
        std::ofstream f(prefix + ".commit");
        f << "commit\n";
        if (!f.flush()) throw std::runtime_error("loi ghi " + prefix + ".commit");
    } catch (...) {
        std::error_code ignore;
        fs::remove(prefix + ".commit", ignore);
        clean();
        throw;
    }
    finishReplace(prefix);
}

inline void buildIndex(std::istream& in, const std::string& prefix, bool bulk, Built& out) {
    replaceFiles(prefix, [&](const std::string& tmp) { buildFiles(in, tmp, bulk, out); });
}

// Moi so hieu ban ghi trong chi muc phai nam trong tep .dat
inline void checkRecords(uint64_t indexed, uint64_t stored, const std::string& prefix) {
    if (indexed > stored) throw std::runtime_error(prefix + ".dat thieu ban ghi so voi chi muc, hay chay lai: logidx build");
}

// ============================================================================
//  Hai noi luu chi muc, cung ten thanh phan de dung chung mot bo truy van
// ============================================================================
struct DiskStore {  // doc truc tiep tren tep
    logs::RecordFile dat;
    bpt::DiskIndex byTime, byKey, byTerm;
    tix::DiskTerms terms;
    bpt::DiskIndex bySfx;
    mix::SourceDict dict;
    explicit DiskStore(const std::string& p, uint32_t cache = bpt::PageFile::CACHE)  // cache = so trang dem moi tep
        : dat((finishReplace(p), p + ".dat"), "rb"), byTime(p + ".idx", cache), byKey(p + ".kidx", cache), byTerm(p + ".tidx", cache),
          terms(p + ".terms", cache), bySfx(p + ".sfx", cache) {
        dict.load(p + ".src");
        checkRecords(byTime.records(), dat.size(), p);
    }
    uint64_t records() const { return byTime.records(); }
    uint64_t indexPages() const { return byTime.pageReads + byKey.pageReads + byTerm.pageReads + bySfx.pageReads; }
    uint64_t dictPages() const { return terms.reads(); }
    uint64_t cacheHits() const {
        return byTime.cacheHits + byKey.cacheHits + byTerm.cacheHits + bySfx.cacheHits + terms.cacheHits();
    }
};

struct RamStore : mix::LogIndex {  // nap ca bon cay vao RAM, cap nhat dong thoi
    logs::RecordFile dat;
    BPlusTree byTerm, bySfx;
    tix::TermDict terms;
    explicit RamStore(const std::string& p) : dat((finishReplace(p), p + ".dat"), "rb+") {
        mix::LogIndex::load(p);
        terms.load(p + ".terms");
        byTerm.load(p + ".tidx");
        bySfx.load(p + ".sfx");
        checkRecords(byTime.size(), dat.size(), p);
    }
    void save(const std::string& p) const {
        replaceFiles(p, [&](const std::string& tmp) {
            mix::LogIndex::save(tmp);
            byTerm.save(tmp + ".tidx");
            bySfx.save(tmp + ".sfx");
            terms.save(tmp + ".terms");
        });
    }

    // Them mot dong log vao tep ban ghi va moi cay
    void add(const std::string& line) {
        logs::LogRecord r;
        if (!logs::parseLine(line, r)) throw std::runtime_error("dong log sai dinh dang");
        add(r);
    }
    void add(const logs::LogRecord& r) {
        if (r.ts < 0 || r.ts > tix::TIME_MAX) throw std::runtime_error("thoi gian ngoai khoang 1970 - 2106");
        if (r.fields.size() > 255) throw std::runtime_error("ban ghi co qua 255 truong");
        logs::Head h{};
        h.ts = r.ts;
        h.level = r.level;
        h.src = (uint16_t)dict.id(r.source, true);
        std::vector<uint32_t> t;
        for (auto& f : r.fields) t.push_back(termId(f));
        h.len = (uint32_t)r.msg.size();
        h.off = dat.putText(r.msg);
        Val id = dat.putHead(h, t.data(), t.size());
        dat.flush();
        insert(r.ts, h.src, r.level, id);
        for (auto x : t) byTerm.insert(tix::pack(x, r.ts), id);
        for (auto x : wordTerms(r.msg, true)) byTerm.insert(tix::pack(x, r.ts), id);
    }

    // Xoa moi ban ghi cu hon t. Tu dien va cay hau to giu nguyen (term het ban ghi thi danh sach rong). Cay term chi xoa dung cac khoa ma ban ghi het han co mat
    // (doc lai tu .dat), khong phai duyet qua moi term.
    uint64_t purgeBefore(int64_t t) {
        std::vector<Val> old;
        if (t > INT64_MIN) byTime.range(INT64_MIN, t - 1, [&](Key, Val id) { old.push_back(id); return true; });
        std::sort(old.begin(), old.end());
        std::vector<Key> keys;
        std::vector<uint32_t> ts;
        for (Val id : old) {
            logs::Head h = dat.head(id);
            dat.terms(h, ts);
            for (auto x : ts) keys.push_back(tix::pack(x, h.ts));
            for (auto x : wordTerms(dat.text(h), false)) keys.push_back(tix::pack(x, h.ts));
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        for (Key k : keys) byTerm.erase(k);
        return mix::LogIndex::purgeBefore(t);
    }
    uint64_t records() const { return byTime.size(); }
    uint64_t indexPages() const { return 0; }
    uint64_t dictPages() const { return 0; }
    uint64_t cacheHits() const { return 0; }

private:
    // So hieu cua mot term; term moi thi them ca cac hau to cua no
    uint32_t termId(const std::string& name) {
        uint32_t n = terms.size(), id = terms.add(name);
        if (id == n) for (Key k : sfx::keysOfTerm(name)) bySfx.insert(k, id);
        return id;
    }
    void markLetters(const std::string& w) {  // tu khong lap chi muc: danh dau cac hau to chua co dau
        sfx::lettersOf(w, [&](const std::string& x) {
            for (Key k : sfx::keysOf(x.data(), x.size())) {
                bool has = false;
                bySfx.range(k, k, [&](Key, Val v) { has = v == sfx::READ_TEXT; return !has; });
                if (!has) bySfx.insert(k, sfx::READ_TEXT);
            }
        });
    }
    // So hieu cac tu co lap chi muc trong thong diep (moi tu mot lan)
    std::vector<uint32_t> wordTerms(const std::string& msg, bool create) {
        std::vector<uint32_t> v;
        tix::tokenize(msg, [&](const std::string& w) {
            if (!tix::indexable(w)) { if (create) markLetters(w); return; }
            uint32_t id = create ? termId("word=" + w) : terms.find("word=" + w);
            if (id != tix::NONE && !terms.common(id) && std::find(v.begin(), v.end(), id) == v.end()) v.push_back(id);
        });
        return v;
    }
};

// ============================================================================
//  Dieu kien truy van
// ============================================================================
struct Cond {
    enum Kind { EXACT, PREFIX, WORDS, LIKE, MSG_LIKE } kind;
    std::string text;                // nhu nguoi dung go, de in ra
    std::string term;                // EXACT / PREFIX: "ten=gia_tri" (PREFIX: khong co dau *); LIKE: "ten="
    std::vector<std::string> words;  // WORDS: mot tu, hoac cac tu lien tiep cua mot cum tu
    sfx::Like like = {};             // LIKE: mau cua gia tri truong; MSG_LIKE: mau cua ca thong diep, chu thuong
    bool inText() const { return kind == WORDS || kind == MSG_LIKE; }  // muon kiem tra phai doc thong diep
};
// Dieu kien "gia tri truong khop mau"; mau khong co ky tu dai dien la so sanh bang
inline Cond likeField(const std::string& field, const sfx::Like& l, const std::string& text) {
    if (l.plain()) return {Cond::EXACT, text, field + "=" + l.text(), {}};
    if (l.isPrefix()) return {Cond::PREFIX, text, field + "=" + l.head(), {}};
    return {Cond::LIKE, text, field + "=", {}, l};
}
// Dieu kien "thong diep khop mau", khong phan biet hoa thuong nhu word= va text=
inline Cond likeMsg(sfx::Like l, const std::string& text) {
    l.lower();
    return {Cond::MSG_LIKE, text, "", {}, l};
}

struct Query {
    int src = -1;      // -1 = moi nguon
    int minLevel = 0, maxLevel = mix::NUM_LEVELS - 1;  // muc do trong [minLevel, maxLevel]
    std::string srcName;
    std::vector<Cond> conds;
    bool hasKey() const { return src >= 0 || minLevel > 0 || maxLevel < mix::NUM_LEVELS - 1; }
};

//  source=X   level>=WARN   level=WARN   truong=gia_tri   truong=tien_to*   word=tu   text=nhieu tu lien tiep
//  truong=*chuoi con*   word=*chuoi con*   text=*chuoi con cua thong diep*
inline Query parseQuery(const std::vector<std::string>& args, const mix::SourceDict& dict) {
    Query q;
    for (auto& s : args) {
        const size_t e = s.find('=');
        if (s.compare(0, 7, "level>=") == 0) {
            int l = logs::levelFrom(s.substr(7));
            if (l < 0) throw std::runtime_error("muc do khong hop le: " + s.substr(7));
            q.minLevel = std::max(q.minLevel, l);
        } else if (s.compare(0, 6, "level=") == 0) {
            int l = logs::levelFrom(s.substr(6));
            if (l < 0) throw std::runtime_error("muc do khong hop le: " + s.substr(6));
            q.minLevel = std::max(q.minLevel, l);
            q.maxLevel = std::min(q.maxLevel, l);
        } else if (s.compare(0, 7, "source=") == 0) {
            std::string name = s.substr(7);
            if (q.src >= 0 && name != q.srcName) throw std::runtime_error("chi dung duoc mot dieu kien source=");
            q.src = dict.find(name);
            if (q.src < 0) throw std::runtime_error("khong co nguon: " + name);
            q.srcName = name;
        } else if (e != std::string::npos && s.size() > e + 3 && s[e + 1] == '*' && s.back() == '*') {  // ten=*chuoi*
            const std::string name = s.substr(0, e), x = s.substr(e + 2, s.size() - e - 3);
            std::string low = x;
            for (auto& c : low) c = sfx::Like::fold(c);
            if (name == "word" && tix::tokens(x) != std::vector<std::string>{low}) throw std::runtime_error("word=*...* chi nhan mot phan cua mot tu, hay dung text=\"*...*\"");
            if (name == "word" || name == "text") q.conds.push_back(likeMsg(sfx::Like::contains(x), s));
            else if (logs::isField(s)) q.conds.push_back(likeField(name, sfx::Like::contains(x), s));
            else throw std::runtime_error("dieu kien khong hop le: " + s);
        } else if (s.compare(0, 5, "word=") == 0 || s.compare(0, 5, "text=") == 0) {
            if (std::any_of(s.begin(), s.end(), [](unsigned char x) { return x >= 0x80; }))
                throw std::runtime_error("word= va text= chi nhan chu khong dau: " + s);
            Cond c{Cond::WORDS, s, "", tix::tokens(s.substr(5))};
            if (c.words.empty()) throw std::runtime_error("dieu kien khong co tu nao: " + s);
            if (s[0] == 'w' && c.words.size() > 1) throw std::runtime_error("word= chi nhan mot tu, hay dung text=\"...\"");
            q.conds.push_back(c);
        } else if (logs::isField(s)) {
            bool star = s.back() == '*';
            q.conds.push_back({star ? Cond::PREFIX : Cond::EXACT, s, star ? s.substr(0, s.size() - 1) : s, {}});
        } else throw std::runtime_error("dieu kien khong hop le: " + s);
    }
    return q;
}

// ============================================================================
//  Bo truy van
// ============================================================================
struct Hit {
    uint32_t ts;
    Val id;
    bool operator<(const Hit& o) const { return ts != o.ts ? ts < o.ts : id < o.id; }
    bool operator==(const Hit& o) const { return ts == o.ts && id == o.id; }
};
// AUTO: tu chon. Ba cach con lai de kiem thu va do hieu nang: MERGE luon gop, CHECK luon kiem tra tren ban ghi,
// TIME_ONLY chi dung chi muc thoi gian roi doc moi ban ghi trong khoang (cach lam truoc khi co chi muc khac).
enum class Join { AUTO, MERGE, CHECK, TIME_ONLY };

template <class Store>
class Engine {
public:
    explicit Engine(Store& store, Join j = Join::AUTO, Way w = Way::AUTO) : s(store), join(j), way(w) {}

    std::string plan;  // mo ta cach da chon cho truy van gan nhat

    uint64_t count(const Query& q, int64_t a, int64_t b) {
        Prep p;
        if (!prepare(q, a, b, p)) return 0;
        if (const List* one = single(p)) { plan = "dem tren " + one->name; return one->est; }
        return run(p).size();
    }

    // Toi da `limit` ban ghi khop dau tien theo thoi gian; total = tong so ban ghi khop
    std::vector<Hit> find(const Query& q, int64_t a, int64_t b, size_t limit, uint64_t& total) {
        Prep p;
        total = 0;
        if (!prepare(q, a, b, p)) return {};
        std::vector<Hit> v;
        if (const List* one = single(p)) {
            plan = "duyet " + one->name;
            total = one->est;
            if (!limit) return v;
            auto take = [&](Key k, Val id) { v.push_back({(uint32_t)(k & tix::TIME_MAX), id}); return v.size() < limit; };
            if (one->kind == List::TIME) s.byTime.range(p.a, p.b, take);
            else if (one->kind == List::TERM) s.byTerm.range(tix::pack(one->spans[0].lo, p.a), tix::pack(one->spans[0].lo, p.b), take);
            else for (auto& h : mix::query(s.byKey, s.dict, filter(q), p.a, p.b, limit)) v.push_back({(uint32_t)h.ts, h.id});
            return v;
        }
        v = run(p);
        total = v.size();
        if (v.size() > limit) v.resize(limit);
        return v;
    }

    // So ban ghi khop theo tung khung `bucket` giay (chi tra ve khung khac 0)
    std::vector<std::pair<int64_t, uint64_t>> hist(const Query& q, int64_t a, int64_t b, int64_t bucket) {
        std::map<int64_t, uint64_t> m;
        Prep p;
        if (prepare(q, a, b, p)) {
            if (bucket <= 0) bucket = b - a + 1;
            auto out = [&](int64_t t, uint64_t c) { m[t] += c; };
            if (const List* one = single(p)) {
                plan = "dem theo khung tren " + one->name;
                if (one->kind == List::TIME) {
                    auto same = [](int64_t t) { return t; };
                    mix::countBuckets(s.byTime, same, same, a, b, bucket, out, way);
                } else if (one->kind == List::TERM) {
                    uint32_t id = one->spans[0].lo;
                    mix::countBuckets(s.byTerm, [=](int64_t t) { return tix::pack(id, t); }, tix::tsOf, a, p.b, bucket, out, way);
                } else {
                    for (auto g : mix::groups(s.dict, filter(q)))
                        mix::countBuckets(s.byKey, [=](int64_t t) { return mix::pack(g.first, g.second, t); }, mix::tsOf, a, p.b,
                                          bucket, out, way);
                }
            } else {
                for (auto& h : run(p)) ++m[a + ((int64_t)h.ts - a) / bucket * bucket];
            }
        }
        return {m.begin(), m.end()};
    }

    struct Top { std::vector<std::pair<std::string, uint64_t>> rows; uint64_t distinct = 0; };

    // n gia tri xuat hien nhieu nhat cua mot truong (hoac "source", "level") trong cac ban ghi khop
    Top top(const std::string& field, size_t n, const Query& q, int64_t a, int64_t b) {
        const bool bySrc = field == "source", byLvl = field == "level";
        std::vector<Span> spans;
        if (!bySrc && !byLvl) spans = fieldSpans(field);
        std::unordered_map<uint32_t, uint64_t> c;
        Prep p;
        if (prepare(q, a, b, p)) {
            if ((bySrc || byLvl) && q.conds.empty()) {
                plan = "dem tren chi muc (nguon, muc, thoi gian)";
                for (auto g : mix::groups(s.dict, filter(q)))
                    if (uint64_t k = s.byKey.countRange(mix::pack(g.first, g.second, p.a), mix::pack(g.first, g.second, p.b)))
                        c[bySrc ? g.first : g.second] += k;
            } else if (q.conds.empty() && !q.hasKey() && countValues(field, spans, p, c)) {
                // da dem xong tren chi muc
            } else {
                std::vector<uint32_t> t;
                auto hits = run(p);
                plan += "; doc truong " + field + " cua " + std::to_string(hits.size()) + " ban ghi khop";
                byRecord(hits);
                for (auto& h : hits) {
                    logs::Head r = s.dat.head(h.id);
                    if (bySrc) { ++c[r.src]; continue; }
                    if (byLvl) { ++c[r.level]; continue; }
                    s.dat.terms(r, t);
                    for (auto x : t) if (sfx::inSpans(spans, x)) ++c[x];
                }
            }
        }
        std::vector<std::pair<uint32_t, uint64_t>> v(c.begin(), c.end());
        Top r;
        r.distinct = v.size();
        n = std::min(n, v.size());
        std::partial_sort(v.begin(), v.begin() + n, v.end(), [](auto& x, auto& y) {
            return x.second != y.second ? x.second > y.second : x.first < y.first;
        });
        for (size_t i = 0; i < n; ++i)
            r.rows.push_back({bySrc ? s.dict.name(v[i].first) : byLvl ? std::string(logs::levelName((uint8_t)v[i].first))
                                                                    : s.terms.name(v[i].first).substr(field.size() + 1),
                              v[i].second});
        return r;
    }

private:
    Store& s;
    Join join;
    Way way;

    struct List {  // mot danh sach ban ghi lay duoc tu chi muc
        enum Kind { TIME, KEY, TERM } kind;
        std::string name;
        uint64_t est;                  // so ban ghi trong [a, b] (chan tren neu !exact)
        bool exact = true;
        std::vector<Span> spans = {};  // TERM, xep tang dan
        uint64_t all = 0;              // TERM nhieu gia tri: so ban ghi o moi thoi diem
        int cond = -1;                 // dieu kien ma danh sach nay tra loi tron ven (-1: khong)
        bool sweep = false;            // TERM qua nhieu dai: quet mot lan tu dai dau den dai cuoi, bo term khong can
    };
    struct Prep {
        const Query* q;
        int64_t a, b;
        std::vector<List> lists;  // lists[0] luon la chi muc thoi gian
        std::vector<char> done;   // dieu kien i da duoc bao dam boi danh sach da gop
        bool keyDone = false;
    };

    static mix::Filter filter(const Query& q) { mix::Filter f; f.src = q.src; f.minLevel = q.minLevel; f.maxLevel = q.maxLevel; return f; }
    static uint64_t width(const std::vector<Span>& v) { uint64_t n = 0; for (auto& p : v) n += p.hi - p.lo; return n; }
    static void byRecord(std::vector<Hit>& v) {  // doc .dat theo thu tu vi tri
        std::sort(v.begin(), v.end(), [](const Hit& x, const Hit& y) { return x.id < y.id; });
    }
    std::vector<Span> fieldSpans(const std::string& field) {
        auto v = s.terms.prefix(field + "=");
        if (v.empty() || field == "word") throw std::runtime_error("khong co truong: " + field);
        return v;
    }
    uint64_t countSpans(const std::vector<Span>& v) {
        uint64_t n = 0;
        for (auto& p : v) n += s.byTerm.countRange(tix::pack(p.lo, 0), tix::pack(p.hi - 1, tix::TIME_MAX));
        return n;
    }

    // Buoc 1: tra tu dien va dem tung dieu kien. Tra ve false neu chac chan khong co ket qua.
    bool prepare(const Query& q, int64_t a, int64_t b, Prep& p) {
        plan = "khong co ban ghi nao khop";
        p.q = &q;
        p.a = std::max<int64_t>(a, 0);
        p.b = std::min(b, tix::TIME_MAX);
        p.done.assign(q.conds.size(), 0);
        for (auto& c : q.conds)  // sai ten truong la loi cua nguoi dung, khong phai "0 ket qua"
            if (!c.inText()) fieldSpans(c.term.substr(0, c.term.find('=')));
        if (a > b || p.a > p.b) return false;
        p.lists.push_back({List::TIME, "chi muc thoi gian", s.byTime.countRange(p.a, p.b)});
        if (!p.lists[0].est || q.minLevel > q.maxLevel) return false;
        if (q.hasKey())
            p.lists.push_back({List::KEY, "chi muc (nguon, muc, thoi gian)", mix::count(s.byKey, s.dict, filter(q), p.a, p.b)});
        for (size_t i = 0; i < q.conds.size(); ++i) {
            const Cond& c = q.conds[i];
            if (c.kind == Cond::WORDS) {
                for (auto& w : c.words) {
                    if (!tix::indexable(w)) continue;
                    uint32_t id = s.terms.find("word=" + w);
                    if (id == tix::NONE) return false;  // tu chua tung xuat hien
                    if (s.terms.common(id)) continue;
                    addTerm(p, "word=" + w, id, c.words.size() == 1 ? (int)i : -1);
                }
            } else if (c.kind == Cond::EXACT) {
                uint32_t id = s.terms.find(c.term);
                if (id == tix::NONE) return false;
                addTerm(p, c.text, id, (int)i);
            } else if (c.kind == Cond::PREFIX) {
                if (!addTerms(p, c.text, s.terms.prefix(c.term), (int)i)) return false;
            } else if (c.kind == Cond::LIKE) {
                const std::string head = c.term + c.like.head();  // mau "abc%x": chi can xet cac gia tri bat dau bang abc
                if (!addTerms(p, c.text, sfx::lookup(s.bySfx, s.terms, s.terms.prefix(head), c.like).spans, (int)i)) return false;
            } else if (!addPieces(p, c, (int)i)) return false;
        }
        for (auto& l : p.lists) if (!l.est) return false;
        return true;
    }
    // Danh sach cua nhieu term. Tra ve false neu khong co term nao.
    bool addTerms(Prep& p, const std::string& name, std::vector<Span> spans, int cond) {
        if (spans.empty()) return false;
        List l{List::TERM, name, 0, false, std::move(spans), 0, cond};
        if (l.spans.size() > 32) {
            const uint64_t n = s.byTerm.countRange(tix::pack(l.spans.front().lo, 0), tix::pack(l.spans.back().hi - 1, tix::TIME_MAX));
            if ((double)n * s.byTerm.pagesPerRecord() < 2.0 * s.byTerm.height() * (double)l.spans.size()) {  // dem tung dai con ton hon
                l.sweep = true;
                l.est = l.all = n;
                p.lists.push_back(l);
                return true;
            }
        }
        l.est = l.all = countSpans(l.spans);
        if (width(l.spans) <= 32) {  // it gia tri: dem dung khoang thoi gian
            l.est = 0;
            for (auto& x : l.spans)
                for (uint32_t t = x.lo; t < x.hi; ++t) l.est += s.byTerm.countRange(tix::pack(t, p.a), tix::pack(t, p.b));
        }
        p.lists.push_back(l);
        return true;
    }
    // Mau tren thong diep: moi doan chu lien nhau P cua mau (khong co chu so) phai nam gon trong mot tu cua thong diep.
    //   tu do co trong tu dien        -> hop danh sach cua cac tu chua P
    //   tu do khong lap chi muc / pho bien -> khong loc duoc bang P, de buoc kiem tra tren thong diep lo
    // Tra ve false neu khong tu nao chua P, tuc la chac chan khong co ket qua.
    bool addPieces(Prep& p, const Cond& c, int cond) {
        for (auto& piece : c.like.pieces()) {
            bool possible = true;
            for (auto& w : tix::tokens(piece)) sfx::lettersOf(w, [&](const std::string& x) {
                if (!possible) return;
                const auto like = sfx::Like::contains(x);
                if (s.bySfx.countRange(sfx::pack(x.data(), x.size()), sfx::pack(x.data(), x.size(), 127)) > 50000) return;  // qua ngan de loc
                bool read = false;
                s.bySfx.range(sfx::pack(x.data(), x.size()), sfx::pack(x.data(), x.size(), 127), [&](Key, Val v) { read = v == sfx::READ_TEXT; return !read; });
                if (read) return;
                auto f = sfx::lookup(s.bySfx, s.terms, s.terms.prefix("word="), like);
                for (auto& sp : f.spans) for (uint32_t t = sp.lo; t < sp.hi; ++t) if (s.terms.common(t)) return;
                possible = addTerms(p, "word=*" + x + "*", f.spans, x == piece && c.like.isContains() ? cond : -1);
            });
            if (!possible) return false;
        }
        return true;
    }
    void addTerm(Prep& p, const std::string& name, uint32_t id, int cond) {
        List l{List::TERM, name, s.byTerm.countRange(tix::pack(id, p.a), tix::pack(id, p.b)), true, {{id, id + 1}}, 0, cond};
        p.lists.push_back(l);
    }

    // Truy van chi can MOT danh sach va so dem cua no chinh xac?
    const List* single(const Prep& p) const {
        size_t need = p.q->conds.size() + p.q->hasKey();
        if (need == 0) return &p.lists[0];
        if (join == Join::TIME_ONLY) return nullptr;
        if (need > 1 || p.lists.size() != 2) return nullptr;
        const List& l = p.lists[1];
        return l.exact && (l.kind == List::KEY || l.cond >= 0) ? &l : nullptr;
    }

    // Uoc luong so trang phai doc de lay danh sach
    double cost(const List& l, const Query& q) {
        auto entries = [&](double n, double perRec) { return n * (perRec + 1.0 / BPlusTree::POST_PER_PAGE); };
        if (l.kind == List::TIME) return s.byTime.height() + entries((double)l.est, s.byTime.pagesPerRecord());
        if (l.kind == List::KEY)
            return (double)mix::groups(s.dict, filter(q)).size() * s.byKey.height() + entries((double)l.est, s.byKey.pagesPerRecord());
        double h = s.byTerm.height(), r = s.byTerm.pagesPerRecord();
        if (l.sweep) return h + entries((double)l.all, r);
        double each = h * (double)width(l.spans) + entries((double)l.est, r);
        return l.exact ? each : std::min(each, h * (double)l.spans.size() + entries((double)l.all, r));
    }

    // Uoc luong so trang .dat phai doc de xem n ban ghi nam rai trong [a, b]
    static double dataPages(double n, const Prep& p) {
        return std::min(n, (double)p.lists[0].est * sizeof(logs::Head) / BPlusTree::PAGE + 1);
    }

    std::vector<Hit> fetch(const List& l, const Prep& p) {
        std::vector<Hit> v;
        v.reserve((size_t)std::min<uint64_t>(l.est, 1u << 24));
        auto put = [&](Key k, Val id) { v.push_back({(uint32_t)(k & tix::TIME_MAX), id}); return true; };
        if (l.kind == List::TIME) {
            s.byTime.range(p.a, p.b, put);
        } else if (l.kind == List::KEY) {
            for (auto g : mix::groups(s.dict, filter(*p.q)))
                s.byKey.range(mix::pack(g.first, g.second, p.a), mix::pack(g.first, g.second, p.b), put);
            std::sort(v.begin(), v.end());
        } else {
            // Nhieu gia tri: hoac di tu goc cho tung gia tri, hoac quet ca doan khoa roi loc theo thoi gian
            double h = s.byTerm.height();
            bool whole = !l.exact && h * (double)l.spans.size() + l.all * s.byTerm.pagesPerRecord() < h * (double)width(l.spans);
            auto inTime = [&](Key k, Val id) { return tix::tsOf(k) < p.a || tix::tsOf(k) > p.b ? true : put(k, id); };
            if (l.sweep)
                s.byTerm.range(tix::pack(l.spans.front().lo, 0), tix::pack(l.spans.back().hi - 1, tix::TIME_MAX), [&](Key k, Val id) {
                    return sfx::inSpans(l.spans, tix::termOf(k)) ? inTime(k, id) : true;
                });
            else for (auto& x : l.spans) {
                if (whole) {
                    s.byTerm.range(tix::pack(x.lo, 0), tix::pack(x.hi - 1, tix::TIME_MAX), inTime);
                } else {
                    for (uint32_t t = x.lo; t < x.hi; ++t) s.byTerm.range(tix::pack(t, p.a), tix::pack(t, p.b), put);
                }
            }
            if (!l.exact) {  // mot ban ghi co the co hai gia tri cung tien to
                std::sort(v.begin(), v.end());
                v.erase(std::unique(v.begin(), v.end()), v.end());
            }
        }
        return v;
    }

    // Buoc 2 - 4
    std::vector<Hit> run(Prep& p) {
        const Query& q = *p.q;
        const double inTime = (double)p.lists[0].est;
        std::vector<List*> order;
        for (auto& l : p.lists) if (join != Join::TIME_ONLY || l.kind == List::TIME) order.push_back(&l);
        std::stable_sort(order.begin(), order.end(), [](List* x, List* y) { return x->est < y->est; });

        auto mark = [&](const List& l) {
            if (l.kind == List::KEY) p.keyDone = true;
            if (l.cond >= 0) p.done[l.cond] = 1;
        };
        // So lan doc moi ung vien neu dung lai o day: 0, 1 (o ban ghi) hoac 2 (them thong diep)
        auto need = [&] {
            int w = q.hasKey() && !p.keyDone ? 1 : 0;
            for (size_t i = 0; i < q.conds.size(); ++i)
                if (!p.done[i]) w = std::max(w, q.conds[i].inText() ? 2 : 1);
            return w;
        };
        std::vector<Hit> v = fetch(*order[0], p);
        mark(*order[0]);
        plan = "bat dau tu " + order[0]->name + " (" + std::to_string(v.size()) + " ung vien)";
        for (size_t i = 1; i < order.size() && !v.empty(); ++i) {
            const List& l = *order[i];
            if (l.kind == List::TIME) continue;  // moi danh sach deu da gioi han trong [a, b]
            bool merge = join == Join::MERGE;
            if (join == Join::AUTO) {
                double now = dataPages((double)v.size(), p) * need();
                char key = p.keyDone, c = l.cond >= 0 ? p.done[l.cond] : 0;
                mark(l);  // thu: neu gop thi con phai doc bao nhieu
                double after = dataPages((double)v.size() * std::min(1.0, (double)l.est / inTime), p) * need();
                p.keyDone = key != 0;
                if (l.cond >= 0) p.done[l.cond] = c;
                merge = cost(l, q) + after < now;
            }
            if (!merge) continue;
            std::vector<Hit> o = fetch(l, p), r;
            std::set_intersection(v.begin(), v.end(), o.begin(), o.end(), std::back_inserter(r));
            v.swap(r);
            mark(l);
            plan += "; gop " + l.name;
        }
        if (need() && !v.empty()) {
            plan += "; kiem tra tren ban ghi:";
            if (q.hasKey() && !p.keyDone) plan += " nguon/muc";
            for (size_t i = 0; i < q.conds.size(); ++i) if (!p.done[i]) plan += " " + q.conds[i].text;
            check(p, v);
        }
        return v;
    }

    // Doc tung ung vien de kiem tra cac dieu kien chua duoc chi muc bao dam
    void check(const Prep& p, std::vector<Hit>& v) {
        const Query& q = *p.q;
        std::vector<std::vector<Span>> spans(q.conds.size());
        for (auto& l : p.lists) if (l.cond >= 0) spans[l.cond] = l.spans;
        bool needText = false, needTerms = false, needWords = false, needLower = false;  // chi doc phan can den
        for (size_t i = 0; i < q.conds.size(); ++i) {
            if (p.done[i]) continue;
            (q.conds[i].inText() ? needText : needTerms) = true;
            needWords = needWords || q.conds[i].kind == Cond::WORDS;
            needLower = needLower || q.conds[i].kind == Cond::MSG_LIKE;
        }
        byRecord(v);
        std::vector<uint32_t> t;
        auto bad = [&](const Hit& x) {
            logs::Head h = s.dat.head(x.id);
            if (!p.keyDone && (h.level < q.minLevel || h.level > q.maxLevel || (q.src >= 0 && h.src != q.src))) return true;
            if (needTerms) s.dat.terms(h, t);
            for (size_t i = 0; i < q.conds.size(); ++i) {
                if (p.done[i] || q.conds[i].inText()) continue;
                if (std::none_of(t.begin(), t.end(), [&](uint32_t y) { return sfx::inSpans(spans[i], y); })) return true;
            }
            if (!needText) return false;
            std::string m = s.dat.text(h);
            std::vector<std::string> w;
            if (needWords) w = tix::tokens(m);
            if (needLower) for (auto& x : m) x = sfx::Like::fold(x);
            for (size_t i = 0; i < q.conds.size(); ++i) {
                auto& c = q.conds[i];
                if (p.done[i] || !c.inText()) continue;
                if (c.kind == Cond::MSG_LIKE) { if (!c.like.match(m)) return true; continue; }
                if (std::search(w.begin(), w.end(), c.words.begin(), c.words.end()) == w.end()) return true;
            }
            return false;
        };
        v.erase(std::remove_if(v.begin(), v.end(), bad), v.end());
        std::sort(v.begin(), v.end());
    }

    // top khong kem dieu kien: moi gia tri mot countRange, hoac quet ca doan khoa cua truong.
    // Tra ve false (khong lam gi) neu doc thang cac ban ghi trong [a, b] it trang hon ca hai cach do.
    bool countValues(const std::string& field, const std::vector<Span>& spans, const Prep& p,
                     std::unordered_map<uint32_t, uint64_t>& c) {
        const double h = s.byTerm.height();
        const double each = 2 * h * (double)width(spans), all = h + (double)countSpans(spans) * s.byTerm.pagesPerRecord();
        if (join == Join::TIME_ONLY) return false;
        if (way == Way::AUTO && cost(p.lists[0], *p.q) + dataPages((double)p.lists[0].est, p) < std::min(each, all)) return false;
        const bool scan = way == Way::SCAN || (way == Way::AUTO && all < each);
        plan = (scan ? "quet doan khoa cua truong " : "dem tung gia tri cua truong ") + field;
        for (auto& x : spans) {
            if (scan) {  // khoa cung term nam lien nhau: cong don roi moi ghi vao bang bam
                uint32_t cur = x.lo;
                uint64_t sum = 0;
                s.byTerm.rangeCounts(tix::pack(x.lo, 0), tix::pack(x.hi - 1, tix::TIME_MAX), [&](Key k, uint64_t m) {
                    if (tix::termOf(k) != cur) {
                        if (sum) c[cur] += sum;
                        cur = tix::termOf(k);
                        sum = 0;
                    }
                    int64_t t = tix::tsOf(k);
                    if (t >= p.a && t <= p.b) sum += m;
                });
                if (sum) c[cur] += sum;
            } else {
                for (uint32_t t = x.lo; t < x.hi; ++t)
                    if (uint64_t m = s.byTerm.countRange(tix::pack(t, p.a), tix::pack(t, p.b))) c[t] += m;
            }
        }
        return true;
    }
};

}  // namespace lq
