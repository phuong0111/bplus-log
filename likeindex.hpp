// likeindex.hpp - Tim chuoi con: mau LIKE va khoa cua cay B+ hau to
//
// Y tuong cua mang hau to / cay hau to: chuoi P nam trong gia tri V  <=>  P la TIEN TO cua mot HAU TO cua V.
// Vi vay chi can xep moi hau to theo thu tu tu dien, roi tim tien to P trong day do.
// O day cac hau to nam trong chinh cay B+ da co (tep .sfx), khong phai viet cau truc moi:
//
//     khoa   = 8 ky tu dau cua hau to, moi ky tu 8 bit (ky tu < 128 nen bit 63 = 0)
//     gia tri = so hieu term co hau to do
//
//     183.62.140.253  ->  "183.62.1"  "83.62.14"  "3.62.140"  ".62.140."  "62.140.2" ... "3"
//
// So sanh hai khoa nhu so nguyen <=> so sanh 8 ky tu dau, nen moi hau to bat dau bang P nam LIEN TIEP o tang la.
// P dai hon 8 ky tu: 8 ky tu dau cho danh sach ung vien, phan con lai kiem tra tren ten term trong tu dien.
//
// Hau to lay tu TU DIEN (moi gia tri mot lan), khong phai tu toan van: tu dien nho hon toan van hang chuc lan.
#pragma once
#include "termindex.hpp"
#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

namespace sfx {
using bpt::Key;
using bpt::Val;

constexpr size_t WIDTH = 8;           // so ky tu trong khoa
constexpr Val READ_TEXT = tix::NONE;  // danh dau: hau to cua mot tu KHONG lap chi muc -> phai doc thong diep

// Khoa cua n ky tu dau tu s; thieu cho thi dien `pad` (0 = can duoi, 127 = can tren cua moi chuoi co tien to s)
inline Key pack(const char* s, size_t n, unsigned char pad = 0) {
    uint64_t k = 0;
    for (size_t i = 0; i < WIDTH; ++i) {
        unsigned char c = i < n ? (unsigned char)s[i] : pad;
        k = k << 8 | std::min<unsigned char>(c, 127);  // ky tu ngoai ASCII gop vao 127, kiem tra lai tren ten term
    }
    return (Key)k;
}
// Khoa cua moi hau to cua v, moi khoa mot lan
inline std::vector<Key> keysOf(const char* v, size_t n) {
    std::vector<Key> k;
    k.reserve(n);
    for (size_t i = 0; i < n; ++i) k.push_back(pack(v + i, n - i));
    std::sort(k.begin(), k.end());
    k.erase(std::unique(k.begin(), k.end()), k.end());
    return k;
}
inline std::vector<Key> keysOfTerm(const std::string& term) {  // hau to cua phan gia tri trong "ten=gia_tri"
    size_t e = term.find('=') + 1;
    return keysOf(term.data() + e, term.size() - e);
}

inline bool isCore(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }

// Cac doan khong co chu so cua mot tu, bo dau '.' va '-' o hai dau: "a1.exception42" -> "a", "exception"
template <class F>
void lettersOf(const std::string& w, F f) {
    size_t i = 0;
    while (i < w.size()) {
        size_t j = i;
        while (j < w.size() && !(w[j] >= '0' && w[j] <= '9')) ++j;
        size_t a = i, b = j;
        while (a < b && !isCore(w[a])) ++a;
        while (b > a && !isCore(w[b - 1])) --b;
        if (a < b) f(w.substr(a, b - a));
        i = j + 1;
    }
}

// ============================================================================
//  Mau LIKE: day cac ky tu thuong, '_' (dung mot ky tu) va '%' (day ky tu bat ky, co the rong)
// ============================================================================
class Like {
public:
    static Like sql(const std::string& p) {  // theo cu phap SQL
        Like l;
        for (char c : p) l.push(c, c == '%' || c == '_' ? c : 'c');
        return l;
    }
    static Like contains(const std::string& x) {  // %x%, moi ky tu cua x deu la ky tu thuong
        Like l;
        l.push('%', '%');
        for (char c : x) l.push(c, 'c');
        l.push('%', '%');
        return l;
    }
    static char fold(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
    void lower() { for (auto& c : ch) c = fold(c); }

    bool plain() const { return op.find_first_not_of('c') == std::string::npos; }  // khong co ky tu dai dien
    const std::string& text() const { return ch; }
    // Dang %P% voi P la chu thuong: chi can chua P la khop
    bool isContains() const {
        return op.size() > 2 && op.front() == '%' && op.back() == '%' && op.find_first_not_of('c', 1) == op.size() - 1;
    }
    bool isPrefix() const { return !op.empty() && op.find_first_not_of('c') == op.size() - 1 && op.back() == '%'; }  // dang P%
    std::string head() const { return ch.substr(0, std::min(op.find_first_not_of('c'), op.size())); }  // phan chu dung dau mau
    std::vector<std::string> pieces() const {  // cac doan chu lien tiep
        std::vector<std::string> v;
        bool in = false;
        for (size_t i = 0; i < op.size(); ++i) {
            if (op[i] != 'c') { in = false; continue; }
            if (!in) v.emplace_back();
            in = true;
            v.back() += ch[i];
        }
        return v;
    }

    // So khop tu trai sang; gap sai thi quay lai dau '%' gan nhat va cho no nuot them mot ky tu
    bool match(const std::string& s) const {
        size_t i = 0, j = 0, star = std::string::npos, back = 0;
        while (i < s.size()) {
            if (j < op.size() && op[j] == '%') { star = j++; back = i; }
            else if (j < op.size() && op[j] == '_') { i = after(s, i); ++j; }
            else if (j < op.size() && ch[j] == s[i]) { ++i; ++j; }
            else if (star != std::string::npos) { j = star + 1; i = ++back; }
            else return false;
        }
        while (j < op.size() && op[j] == '%') ++j;
        return j == op.size();
    }

private:
    std::string ch, op;  // op[i] = 'c' (dung ky tu ch[i]), '_' hoac '%'
    void push(char c, char o) { ch += c; op += o; }
    static size_t after(const std::string& s, size_t i) {  // het mot ky tu UTF-8
        ++i;
        while (i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) ++i;
        return i;
    }
};

// Gop cac so hieu DA SAP XEP thanh cac dai lien tiep
inline std::vector<tix::Span> spansOf(const std::vector<uint32_t>& ids) {
    std::vector<tix::Span> v;
    for (uint32_t i : ids) {
        if (!v.empty() && v.back().hi == i) ++v.back().hi;
        else v.push_back({i, i + 1});
    }
    return v;
}
inline bool inSpans(const std::vector<tix::Span>& v, uint32_t x) {  // v xep tang dan
    auto it = std::upper_bound(v.begin(), v.end(), x, [](uint32_t a, const tix::Span& s) { return a < s.lo; });
    return it != v.begin() && x < std::prev(it)->hi;
}

// Cac term trong `base` (cac term cua mot truong, hoac cua "word=") co gia tri khop mau.
struct Found { std::vector<tix::Span> spans; bool scanned = false; };  // scanned: da doc lan luot tu dien, khong dung cay hau to

template <class Tree, class Terms>
Found lookup(Tree& tree, Terms& terms, const std::vector<tix::Span>& base, const Like& like) {
    Found r;
    std::string p;
    for (auto& x : like.pieces()) if (x.size() > p.size()) p = x;  // doan dai nhat loc duoc nhieu nhat
    const Key lo = pack(p.data(), p.size()), hi = pack(p.data(), p.size(), 127);
    double width = 0;
    for (auto& s : base) width += s.hi - s.lo;
    std::vector<uint32_t> ids;
    auto valueOf = [](const std::string& name) { return name.substr(name.find('=') + 1); };
    // Mau qua ngan (vd "%1%") thi doc lan luot ca doan tu dien cua truong con re hon doc danh sach hau to
    r.scanned = p.empty() || (double)tree.countRange(lo, hi) * tree.pagesPerRecord() > width * terms.pagesPerTerm() + 1;
    if (r.scanned) {
        for (auto& s : base) terms.each(s, [&](uint32_t id, const std::string& n) { if (like.match(valueOf(n))) ids.push_back(id); });
    } else {
        tree.range(lo, hi, [&](Key, Val id) {
            if (id != READ_TEXT && inSpans(base, id)) ids.push_back(id);
            return true;
        });
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        const bool sure = like.isContains() && p.size() <= WIDTH &&
                          std::all_of(p.begin(), p.end(), [](unsigned char c) { return c < 127; });
        if (!sure) ids.erase(std::remove_if(ids.begin(), ids.end(), [&](uint32_t id) { return !like.match(valueOf(terms.name(id))); }), ids.end());
    }
    r.spans = spansOf(ids);
    return r;
}
}  // namespace sfx
