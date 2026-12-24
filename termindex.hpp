// termindex.hpp - Tu dien "tu khoa" (term) va khoa cua cay B+ dung chung cho moi truong
//
// Mot term la: - mot gia tri truong:  "block=blk_123", "ip=10.0.0.1", "status=404"...
//              - hoac mot tu trong thong diep: "word=exception"
// Moi term co mot so hieu 31 bit. Cay B+ thu ba (tep .tidx) dung khoa ghep 64 bit:
//
//     bit 63 = 0 | so hieu term: 31 bit | thoi gian (giay): 32 bit
//
// nen cac ban ghi cua mot term trong [a, b] nam LIEN TIEP o tang la, giong khoa (nguon, muc, thoi gian).
// Them loai log moi chi la them ten truong, khong phai them cay hay them tep.
//
// So hieu duoc danh theo thu tu tu dien luc xay dung, nen moi term co chung tien to
// ("node=R00-M1...") chiem mot dai so hieu lien tiep, tuc la mot doan khoa lien tiep.
#pragma once
#include "bptree.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace tix {
using bpt::Key;
using bpt::Val;

constexpr int64_t TIME_MAX = UINT32_MAX;  // 1970 .. 2106
constexpr uint32_t NONE = UINT32_MAX;

inline Key pack(uint32_t term, int64_t ts) {
    return (Key(term) << 32) | Key(std::max<int64_t>(0, std::min(ts, TIME_MAX)));
}
inline int64_t tsOf(Key k) { return k & TIME_MAX; }
inline uint32_t termOf(Key k) { return uint32_t(k >> 32); }

// ------------------------------------------------------------------ tach tu
// Tu = day chu cai / chu so / '_' (o giua co the co '.' va '-'), doi sang chu thuong.
// Goi f(tu) cho tung tu theo thu tu xuat hien.
template <class F>
void tokenize(const std::string& s, F f) {
    std::string w;
    auto end = [&] {
        while (!w.empty() && (w.back() == '.' || w.back() == '-')) w.pop_back();
        if (!w.empty()) f(w);
        w.clear();
    };
    for (unsigned char c : s) {
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        bool core = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (core || (!w.empty() && (c == '.' || c == '-'))) w += (char)c;
        else end();
    }
    end();
}
inline std::vector<std::string> tokens(const std::string& s) {
    std::vector<std::string> v;
    tokenize(s, [&](const std::string& w) { v.push_back(w); });
    return v;
}
// Chi lap chi muc cho tu khong chua chu so va dai 2..64 ky tu (so, dia chi, ma so da co truong rieng)
inline bool indexable(const std::string& w) {
    if (w.size() < 2 || w.size() > 64) return false;
    return std::none_of(w.begin(), w.end(), [](char c) { return c >= '0' && c <= '9'; });
}
// Tu xuat hien trong qua 5% so ban ghi la "tu pho bien": khong lap chi muc, khi truy van thi doc thong diep
inline uint64_t commonLimit(uint64_t records) { return std::max<uint64_t>(100, records / 20); }

struct Span { uint32_t lo, hi; };  // dai so hieu term [lo, hi)

// Chuoi nho nhat lon hon moi chuoi co tien to p
inline std::string afterPrefix(std::string p) {
    while (!p.empty() && (unsigned char)p.back() == 0xFF) p.pop_back();
    if (!p.empty()) p.back() = (char)((unsigned char)p.back() + 1);
    return p;
}

// ----------------------------------------------------------- tu dien trong RAM
// [0, nSorted) xep theo thu tu tu dien; term them sau khi xay dung nam o phan duoi, tra bang bang bam.
class TermDict {
public:
    uint32_t size() const { return (uint32_t)names.size(); }
    uint32_t sorted() const { return nSorted; }  // so term da sap xep luc xay dung
    const std::string& name(uint32_t id) const { return names.at(id); }
    bool common(uint32_t id) const { return isCommon.at(id) != 0; }

    // Dat toan bo tu dien tu danh sach DA SAP XEP
    void assign(std::vector<std::string>&& sortedNames, std::vector<char>&& commonFlags) {
        names = std::move(sortedNames);
        isCommon = std::move(commonFlags);
        nSorted = size();
        tail.clear();
    }
    uint32_t find(const std::string& s) const {
        auto e = names.begin() + nSorted, it = std::lower_bound(names.begin(), e, s);
        if (it != e && *it == s) return (uint32_t)(it - names.begin());
        auto t = tail.find(s);
        return t == tail.end() ? NONE : t->second;
    }
    uint32_t add(const std::string& s) {
        uint32_t id = find(s);
        if (id != NONE) return id;
        id = size();
        if (id >= (uint32_t)INT32_MAX) throw std::runtime_error("qua nhieu term");
        names.push_back(s);
        isCommon.push_back(0);
        tail[s] = id;
        return id;
    }
    std::vector<Span> prefix(const std::string& p) const {
        auto e = names.begin() + nSorted;
        auto a = std::lower_bound(names.begin(), e, p), b = std::lower_bound(a, e, afterPrefix(p));
        std::vector<Span> v;
        if (a < b) v.push_back({(uint32_t)(a - names.begin()), (uint32_t)(b - names.begin())});
        for (uint32_t i = nSorted; i < size(); ++i)
            if (names[i].compare(0, p.size(), p) == 0) v.push_back({i, i + 1});
        return v;
    }

    // Goi f(so_hieu, ten) cho moi term trong dai
    template <class F>
    void each(const Span& p, F f) const { for (uint32_t i = p.lo; i < p.hi; ++i) f(i, names[i]); }

    double pagesPerTerm() const { return 1.0 / 128; }  // de so sanh voi tu dien tren tep

    void save(const std::string& path) const;
    void load(const std::string& path);

private:
    std::vector<std::string> names;
    std::vector<char> isCommon;
    uint32_t nSorted = 0;
    std::unordered_map<std::string, uint32_t> tail;
};

// ============================================================================
//  Tep .terms: tu dien xep thanh cay tim kiem tinh theo trang, giong cay B+ nhung khoa la chuoi
//   Trang 0 : dau tep (TermHeader)
//   Khoi    : [so byte:u32][so muc:u32][term dau tien:u32][la co phai la:u32], roi cac muc
//     muc cua khoi la    : [co tu pho bien:u8][do dai:u32][ten]
//     muc cua khoi trong : [trang con:u32][term dau tien cua con:u32][do dai:u32][chuoi ngan cach]
//   Moi khoi bat dau o dau mot trang va thuong vua mot trang; term dai hon 4 KB thi khoi keo dai nhieu trang.
//   Chuoi ngan cach la tien to ngan nhat phan biet khoi con voi khoi truoc no -> moi khoi trong co nhieu con.
//   Cuoi tep: cac term them sau khi xay dung (chua sap xep), cung dang voi muc cua khoi la.
//  Tim theo ten va theo so hieu deu di tu goc xuong la: 2 - 3 trang cho vai tram nghin term.
// ============================================================================
struct TermHeader {
    char magic[8];
    uint32_t nSorted, nTotal, root, height, leafPages, tailPage;
    uint64_t tailBytes;
};
constexpr uint32_t BLOCK_HEAD = 16;

inline void TermDict::save(const std::string& path) const {
    constexpr uint32_t PAGE = bpt::BPlusTree::PAGE;
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) throw std::runtime_error("khong mo duoc " + path);
    bool ok = true;
    uint32_t page = 1;
    auto u32 = [](std::string& s, uint32_t v) { s.append((const char*)&v, 4); };
    auto pad = [&](std::string b) {  // ghi b vao cac trang tiep theo
        b.resize((b.size() + PAGE - 1) / PAGE * PAGE);
        ok = ok && std::fwrite(b.data(), 1, b.size(), f) == b.size();
        page += (uint32_t)(b.size() / PAGE);
    };
    struct Child { uint32_t page, first; std::string sep; };
    std::vector<Child> level;
    // Gom cac muc 0..n-1 thanh khoi; moi khoi co it nhat `least` muc
    auto pack = [&](uint32_t n, uint32_t least, bool leaf, auto entry, auto first, auto sep) {
        std::vector<Child> up;
        std::string body;
        uint32_t from = 0;
        for (uint32_t i = 0; i <= n; ++i) {
            std::string e = i < n ? entry(i) : "";
            if (i > from && (i == n || (i - from >= least && BLOCK_HEAD + body.size() + e.size() > PAGE))) {
                std::string b;
                u32(b, (uint32_t)(BLOCK_HEAD + body.size())); u32(b, i - from); u32(b, first(from)); u32(b, leaf);
                up.push_back({page, first(from), sep(from)});
                pad(b + body);
                body.clear();
                from = i;
            }
            body += e;
        }
        level = std::move(up);
    };
    auto item = [&](uint32_t i) {
        std::string e(1, (char)isCommon[i]);
        u32(e, (uint32_t)names[i].size());
        return e + names[i];
    };

    TermHeader h{};
    ok = std::fwrite(std::string(PAGE, '\0').data(), 1, PAGE, f) == PAGE;  // cho trang 0, ghi sau cung
    pack(nSorted, 1, true, item, [](uint32_t i) { return i; }, [&](uint32_t i) {
        if (!i) return std::string();
        size_t k = 0;
        while (k < names[i - 1].size() && names[i - 1][k] == names[i][k]) ++k;
        return names[i].substr(0, k + 1);
    });
    h.leafPages = page - 1;
    h.height = !level.empty();
    while (level.size() > 1) {
        const std::vector<Child> c = std::move(level);
        pack((uint32_t)c.size(), 2, false, [&](uint32_t i) {
            std::string e;
            u32(e, c[i].page); u32(e, c[i].first); u32(e, (uint32_t)c[i].sep.size());
            return e + c[i].sep;
        }, [&](uint32_t i) { return c[i].first; }, [&](uint32_t i) { return c[i].sep; });
        ++h.height;
    }
    std::memcpy(h.magic, "LOGTRM02", 8);
    h.nSorted = nSorted;
    h.nTotal = size();
    h.root = level.empty() ? 0 : level[0].page;
    h.tailPage = page;
    std::string rest;
    for (uint32_t i = nSorted; i < size(); ++i) rest += item(i);
    h.tailBytes = rest.size();
    pad(rest);
    ok = ok && std::fseek(f, 0, SEEK_SET) == 0 && std::fwrite(&h, sizeof h, 1, f) == 1;
    if (std::fclose(f) != 0 || !ok) throw std::runtime_error("loi ghi " + path);
}

// ------------------------------------------------------ tu dien doc truc tiep tren tep
// Khong nap hang tram nghin term vao RAM cho moi lenh; chi cac term them sau khi xay dung duoc nap.
class DiskTerms {
public:
    explicit DiskTerms(const std::string& p, uint32_t cachePages = bpt::PageFile::CACHE)
        : path(p), file(open(p, cachePages)), buf(PAGE) {
        if (file->read(0, buf.data())) std::memcpy(&h, buf.data(), sizeof h);
        if (std::memcmp(h.magic, "LOGTRM02", 8) != 0 || h.nSorted > h.nTotal || (h.nSorted > 0) != (h.height > 0))
            throw std::runtime_error(path + " thuoc phien ban cu hoac bi hong, hay chay lai: logidx build");
        std::string t;
        for (uint32_t q = h.tailPage; t.size() < h.tailBytes; ++q) { page(q); t.append(buf.data(), PAGE); }
        t.resize((size_t)h.tailBytes);
        size_t o = 0;
        for (uint32_t i = h.nSorted; i < h.nTotal; ++i) { rest.push_back(leafItem(t, o)); tail[rest.back().name] = i; }
        file->reads = file->hits = 0;
    }

    uint32_t size() const { return h.nTotal; }
    uint32_t sorted() const { return h.nSorted; }        // so term da sap xep luc xay dung
    uint64_t reads() const { return file->reads; }      // so trang tu dien can dung
    uint64_t cacheHits() const { return file->hits; }   // trong do lay duoc tu bo dem
    double pagesPerTerm() const { return h.nSorted ? (double)h.leafPages / h.nSorted : 0; }

    std::string name(uint32_t id) { return item(id).name; }
    bool common(uint32_t id) { return item(id).common; }
    uint32_t find(const std::string& s) {
        bool same = false;
        uint32_t i = lowerBound(s, &same);
        if (same) return i;
        auto t = tail.find(s);
        return t == tail.end() ? NONE : t->second;
    }
    std::vector<Span> prefix(const std::string& p) {
        std::vector<Span> v;
        uint32_t a = lowerBound(p), b = lowerBound(afterPrefix(p));
        if (a < b) v.push_back({a, b});
        for (uint32_t i = h.nSorted; i < h.nTotal; ++i)
            if (rest[i - h.nSorted].name.compare(0, p.size(), p) == 0) v.push_back({i, i + 1});
        return v;
    }
    // Goi f(so_hieu, ten) cho moi term trong dai; doc lan luot cac khoi la
    template <class F>
    void each(const Span& p, F f) { for (uint32_t i = p.lo; i < p.hi; ++i) f(i, name(i)); }

private:
    static constexpr uint32_t PAGE = bpt::BPlusTree::PAGE;
    struct Item { bool common = false; std::string name; };
    struct Block { uint32_t page = 0, count = 0, first = 0; bool leaf = false; std::string bytes; };

    std::string path;
    std::unique_ptr<bpt::PageFile> file;
    std::vector<char> buf;
    TermHeader h{};
    std::vector<Item> rest;                          // cac term them sau
    std::unordered_map<std::string, uint32_t> tail;  // ten -> so hieu cua chung
    std::vector<Item> items;                         // noi dung khoi la dang mo
    uint32_t openFirst = 0;

    static std::unique_ptr<bpt::PageFile> open(const std::string& p, uint32_t cache) {
        try { return std::make_unique<bpt::PageFile>(p, cache); }
        catch (std::exception& e) { throw std::runtime_error(std::string(e.what()) + " (hay chay lai: logidx build)"); }
    }
    [[noreturn]] void bad() const { throw std::runtime_error("sai dinh dang tep " + path); }
    void page(uint32_t p) { if (!file->read(p, buf.data())) bad(); }
    uint32_t u32(const std::string& s, size_t& o) const {
        if (o + 4 > s.size()) bad();
        uint32_t v;
        std::memcpy(&v, &s[o], 4);
        o += 4;
        return v;
    }
    std::string text(const std::string& s, size_t& o) const {
        size_t n = u32(s, o);
        if (o + n > s.size()) bad();
        o += n;
        return s.substr(o - n, n);
    }
    Item leafItem(const std::string& s, size_t& o) const {
        if (o >= s.size()) bad();
        bool c = s[o++] != 0;
        return {c, text(s, o)};
    }

    Block block(uint32_t p) {
        page(p);
        Block b;
        b.page = p;
        b.bytes.assign(buf.data(), PAGE);
        size_t o = 0;
        const size_t len = u32(b.bytes, o);
        b.count = u32(b.bytes, o);
        b.first = u32(b.bytes, o);
        b.leaf = u32(b.bytes, o) != 0;
        if (len < BLOCK_HEAD || !b.count) bad();
        while (b.bytes.size() < len) { page(++p); b.bytes.append(buf.data(), PAGE); }
        b.bytes.resize(len);
        return b;
    }
    // Di tu goc xuong la; right(ngan_cach, term_dau) = con nay con nam ben trai (hoac chua) cho can tim
    template <class Right>
    void descend(Right right) {
        uint32_t p = h.root;
        for (uint32_t d = 0; d < h.height; ++d) {
            Block b = block(p);
            size_t o = BLOCK_HEAD;
            if (b.leaf) {
                items.clear();
                for (uint32_t i = 0; i < b.count; ++i) items.push_back(leafItem(b.bytes, o));
                openFirst = b.first;
                return;
            }
            for (uint32_t i = 0; i < b.count; ++i) {
                uint32_t child = u32(b.bytes, o), first = u32(b.bytes, o);
                std::string sep = text(b.bytes, o);
                if (i && !right(sep, first)) break;
                p = child;
            }
        }
        bad();
    }
    const Item& item(uint32_t id) {
        if (id >= h.nTotal) throw std::runtime_error("so hieu term khong hop le");
        if (id >= h.nSorted) return rest[id - h.nSorted];
        if (id < openFirst || id - openFirst >= items.size()) descend([&](const std::string&, uint32_t first) { return first <= id; });
        if (id < openFirst || id - openFirst >= items.size()) bad();
        return items[id - openFirst];
    }
    uint32_t lowerBound(const std::string& s, bool* same = nullptr) {
        if (!h.nSorted) return 0;
        descend([&](const std::string& sep, uint32_t) { return sep <= s; });
        auto it = std::lower_bound(items.begin(), items.end(), s, [](const Item& x, const std::string& y) { return x.name < y; });
        if (same) *same = it != items.end() && it->name == s;
        return openFirst + (uint32_t)(it - items.begin());
    }
};

// Nap ca tu dien vao RAM
inline void TermDict::load(const std::string& path) {
    DiskTerms d(path, 0);
    names.clear();
    isCommon.clear();
    tail.clear();
    nSorted = d.sorted();
    for (uint32_t i = 0; i < d.size(); ++i) {
        names.push_back(d.name(i));
        isCommon.push_back(d.common(i));
        if (i >= nSorted) tail[names[i]] = i;
    }
}

}  // namespace tix
