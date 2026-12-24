// multiindex.hpp - Chi muc khoa ghep (nguon, muc do, thoi gian) tren cay B+
//
// Khao sat cach truy van log thuc te (Splunk, Loki, CloudWatch, Kibana, journalctl) cho thay
// thoi gian hiem khi la dieu kien duy nhat: nguoi dung loc them theo nguon (dich vu, may chu),
// theo muc do (ERROR tro len), roi dem / gom nhom ket qua.
// Module nay them mot cay B+ thu hai co khoa ghep 64 bit:
//
//     bit 63 = 0 | nguon: 7 bit | muc do: 4 bit | thoi gian: 52 bit
//
// So sanh hai khoa nhu so nguyen <=> so sanh theo thu tu tu dien (nguon, muc do, thoi gian),
// nen cac ban ghi "sshd + ERROR + trong [a, b]" nam LIEN TIEP o tang la: mot lan quet khoang.
// Cay van la BPlusTree cu (khong sua mot dong), nen bo dem cay con, khoa trung lap,
// bulk-load va tep trang 4 KB deu dung lai duoc.
#pragma once
#include "bptree.hpp"
#include "logstore.hpp"
#include <algorithm>
#include <fstream>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace mix {
using bpt::Key;
using bpt::Val;

constexpr int SRC_SHIFT = 56, LVL_SHIFT = 52;
constexpr int64_t TS_MAX = (int64_t(1) << 52) - 1;  // ~ nam 142 trieu, du cho moc giay
constexpr int MAX_SOURCES = 128, NUM_LEVELS = 4;

inline Key pack(int src, int lvl, int64_t ts) {
    ts = std::max<int64_t>(0, std::min(ts, TS_MAX));
    return (Key(src) << SRC_SHIFT) | (Key(lvl) << LVL_SHIFT) | ts;
}
inline int64_t tsOf(Key k) { return k & TS_MAX; }
inline int srcOf(Key k) { return int(k >> SRC_SHIFT); }
inline int lvlOf(Key k) { return int((k >> LVL_SHIFT) & 15); }

// Tu dien ten nguon <-> so hieu nguon (0..127), luu thanh tep van ban prefix.src
class SourceDict {
public:
    int find(const std::string& name) const {
        auto it = ids.find(name);
        return it == ids.end() ? -1 : it->second;
    }
    int id(const std::string& name, bool create = false) {
        int f = find(name);
        if (f >= 0 || !create) return f;
        if ((int)names.size() >= MAX_SOURCES) throw std::runtime_error("qua 128 nguon log");
        ids[name] = (int)names.size();
        names.push_back(name);
        return (int)names.size() - 1;
    }
    const std::string& name(int i) const { return names.at(i); }
    int size() const { return (int)names.size(); }
    void save(const std::string& path) const {
        std::ofstream f(path);
        for (auto& n : names) f << n << "\n";
        if (!f.flush()) throw std::runtime_error("loi ghi " + path);
    }
    void load(const std::string& path) {
        std::ifstream f(path);
        if (!f) throw std::runtime_error("khong mo duoc " + path);
        names.clear(); ids.clear();
        std::string n;
        while (std::getline(f, n)) id(n, true);  // ten rong cung chiem mot so hieu
    }
private:
    std::vector<std::string> names;
    std::map<std::string, int> ids;
};

// Bo loc: src < 0 = moi nguon; muc do trong [minLevel, maxLevel] (mac dinh moi muc)
struct Filter {
    int src = -1;
    int minLevel = 0, maxLevel = NUM_LEVELS - 1;
};

// Cac nhom (nguon, muc do) phai quet cho mot bo loc
inline std::vector<std::pair<int, int>> groups(const SourceDict& d, const Filter& f) {
    std::vector<std::pair<int, int>> g;
    int s0 = f.src < 0 ? 0 : f.src, s1 = f.src < 0 ? d.size() - 1 : f.src;
    for (int s = s0; s <= s1; ++s)
        for (int l = std::max(0, f.minLevel); l <= f.maxLevel; ++l) g.push_back({s, l});
    return g;
}

// Dem ban ghi khop bo loc trong [a, b]: tong cac countRange, moi nhom O(log n).
// Tree = BPlusTree (trong RAM) hoac DiskIndex (truc tiep tren tep).
template <class Tree>
uint64_t count(Tree& kidx, const SourceDict& d, const Filter& f, int64_t a, int64_t b) {
    if (a > b || b < 0) return 0;
    uint64_t c = 0;
    for (auto [s, l] : groups(d, f)) c += kidx.countRange(pack(s, l, a), pack(s, l, b));
    return c;
}

struct Hit {
    int64_t ts;
    Val id;
    int src, lvl;
};

// Lay toi da `limit` ban ghi khop bo loc trong [a, b], theo thu tu thoi gian
// (cung giay thi theo so hieu ban ghi = thu tu trong tep log, giong chi muc thoi gian).
// Moi nhom la mot doan lien tiep o tang la; lay toi da `limit` ban ghi moi nhom roi gop.
template <class Tree>
std::vector<Hit> query(Tree& kidx, const SourceDict& d, const Filter& f, int64_t a, int64_t b, size_t limit) {
    std::vector<Hit> out;
    if (a > b || b < 0 || limit == 0) return out;
    for (auto [s, l] : groups(d, f)) {
        size_t got = 0;
        int ss = s, ll = l;
        kidx.range(pack(s, l, a), pack(s, l, b), [&](Key k, Val id) {
            out.push_back({tsOf(k), id, ss, ll});
            return ++got < limit;
        });
    }
    std::sort(out.begin(), out.end(), [](const Hit& x, const Hit& y) { return x.ts != y.ts ? x.ts < y.ts : x.id < y.id; });
    if (out.size() > limit) out.resize(limit);
    return out;
}

// Hai cach dem theo khung thoi gian tren mot doan khoa lien tiep:
//   COUNT: moi o mot countRange, ton 2h trang moi o
//   SCAN : quet tang la mot lan roi cong don vao tung o
enum class Way { AUTO, COUNT, SCAN };

// Dem ban ghi theo khung `bucket` giay trong [a, b]. key(t) = khoa ung voi thoi diem t (t >= 0),
// timeOf(k) = thoi diem cua khoa k. Goi out(thoi_diem_dau_khung, so_ban_ghi) cho moi khung khac 0.
template <class Tree, class KeyOf, class TimeOf, class Out>
void countBuckets(Tree& tr, KeyOf key, TimeOf timeOf, int64_t a, int64_t b, int64_t bucket, Out out, Way way = Way::AUTO) {
    if (a > b || b < 0) return;
    if (bucket <= 0) bucket = b - a + 1;
    const int64_t a0 = std::max<int64_t>(a, 0), cells = (b - a0) / bucket + 1;
    uint64_t total = tr.countRange(key(a0), key(b));
    if (!total) return;
    if (cells == 1 && a == a0) { out(a, total); return; }
    if (way == Way::AUTO)
        way = tr.height() + total * tr.pagesPerRecord() < 2.0 * tr.height() * cells ? Way::SCAN : Way::COUNT;
    if (way == Way::COUNT) {
        for (int64_t t = a + (a0 - a) / bucket * bucket; t <= b; t += bucket) {
            uint64_t c = tr.countRange(key(std::max(t, a0)), key(std::min(b, t + bucket - 1)));
            if (c) out(t, c);
        }
        return;
    }
    int64_t cur = 0;
    uint64_t c = 0;
    tr.rangeCounts(key(a0), key(b), [&](Key k, uint64_t n) {
        int64_t t = a + (timeOf(k) - a) / bucket * bucket;
        if (c && t != cur) { out(cur, c); c = 0; }
        cur = t;
        c += n;
    });
    if (c) out(cur, c);
}

// Dem theo nhom (kieu "stats count by source, level, bin(1h)"). bucket <= 0: ca khoang la mot o.
// Moi nhom (nguon, muc) la mot doan khoa lien tiep, tu chon cach dem re hon.
struct GroupRow {
    int64_t start;
    int src, lvl;
    uint64_t count;
};
template <class Tree>
std::vector<GroupRow> groupCount(Tree& kidx, const SourceDict& d, int64_t a, int64_t b, int64_t bucket, int minLevel,
                                 Way way = Way::AUTO) {
    std::vector<GroupRow> rows;
    for (auto [s, l] : groups(d, Filter{-1, minLevel, NUM_LEVELS - 1})) {
        int ss = s, ll = l;
        countBuckets(kidx, [=](int64_t t) { return pack(ss, ll, t); }, tsOf, a, b, bucket,
                     [&](int64_t t, uint64_t c) { rows.push_back({t, ss, ll, c}); }, way);
    }
    std::sort(rows.begin(), rows.end(), [](const GroupRow& x, const GroupRow& y) {
        return std::tie(x.start, x.src, x.lvl) < std::tie(y.start, y.src, y.lvl);
    });
    return rows;
}

// Cap chi muc trong RAM: theo thoi gian + theo khoa ghep, luon cap nhat dong thoi
class LogIndex {
public:
    bpt::BPlusTree byTime, byKey;
    SourceDict dict;

    explicit LogIndex(int order = 128) : byTime(order), byKey(order) {}

    struct Row { int64_t ts; int src, lvl; Val id; };

    // Xay ca hai cay bang bulk-load tu danh sach ban ghi (theo thu tu tep)
    void build(const std::vector<Row>& rows) {
        std::vector<std::pair<Key, Val>> t, k;
        t.reserve(rows.size()); k.reserve(rows.size());
        for (auto& r : rows) { t.push_back({r.ts, r.id}); k.push_back({pack(r.src, r.lvl, r.ts), r.id}); }
        bpt::sortByKey(t);
        bpt::sortByKey(k);
        byTime.bulkLoad(t, 1.0);
        byKey.bulkLoad(k, 1.0);
    }

    void insert(int64_t ts, int src, int lvl, Val id) {
        byTime.insert(ts, id);
        byKey.insert(pack(src, lvl, ts), id);
    }

    // Xoa moi ban ghi cu hon t o ca hai cay
    uint64_t purgeBefore(int64_t t) {
        uint64_t r = byTime.eraseRange(INT64_MIN, t - 1);
        if (t > 0)
            for (int s = 0; s < dict.size(); ++s)
                for (int l = 0; l < NUM_LEVELS; ++l) byKey.eraseRange(pack(s, l, 0), pack(s, l, t - 1));
        return r;
    }

    void save(const std::string& prefix) const {
        byTime.save(prefix + ".idx");
        byKey.save(prefix + ".kidx");
        dict.save(prefix + ".src");
    }
    void load(const std::string& prefix) {
        byTime.load(prefix + ".idx");
        byKey.load(prefix + ".kidx");
        dict.load(prefix + ".src");
    }
};

}  // namespace mix
