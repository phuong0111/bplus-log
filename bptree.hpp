// bptree.hpp - Cay B+ bac t cho chi muc log theo thoi gian
// Dinh nghia (t >= 2): moi nut khac goc co it nhat t-1 khoa, moi nut co nhieu nhat 2t-1 khoa, moi la o cung muc.
// Nut "day" co dung 2t-1 khoa, nut "toi thieu" co dung t-1 khoa. Chen va xoa chi di MOT luot tu goc xuong la:
//   chen: gap nut day thi tach truoc khi di tiep;  xoa: gap nut toi thieu thi tang khoa truoc khi di tiep.
// Mo rong so voi cay B+ co ban:
//   (1) Khoa trung lap: moi khoa o la mang theo mot danh sach ban ghi (posting list)
//   (2) Dem / xep hang: moi nut trong luu so ban ghi cua tung cay con
//       -> countRange(a,b), rankLess(k), kth(i) chay trong O(log n)
//   (3) Bulk-loading: xay cay tu du lieu da sap xep tu duoi len trong O(n)
//   (4) Luu / doc ra tep theo trang co dinh 4 KB, truy van truc tiep tren dia qua bo dem trang LRU
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ostream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bpt {

using Key = int64_t;   // moc thoi gian (epoch giay)
using Val = uint32_t;  // so hieu ban ghi log trong tep du lieu

struct Node {
    bool leaf;
    std::vector<Key> keys;
    // --- nut trong ---
    std::vector<Node*> child;          // child.size() == keys.size() + 1
    std::vector<uint64_t> cnt;         // cnt[i] = so ban ghi trong cay con child[i]
    // --- nut la ---
    std::vector<std::vector<Val>> vals;  // vals[i] = cac ban ghi co khoa keys[i]
    Node* next = nullptr;
    Node* prev = nullptr;

    explicit Node(bool isLeaf) : leaf(isLeaf) {}

    uint64_t total() const {
        uint64_t s = 0;
        if (leaf) for (auto& v : vals) s += v.size();
        else      for (auto c : cnt) s += c;
        return s;
    }
};

// Sap xep on dinh theo khoa truoc khi bulk-load; bo qua neu day da co thu tu
// (log thuc hau nhu luon den dung thu tu thoi gian). Tra ve true neu phai sap xep.
inline bool sortByKey(std::vector<std::pair<Key, Val>>& v) {
    auto less = [](const std::pair<Key, Val>& x, const std::pair<Key, Val>& y) { return x.first < y.first; };
    if (std::is_sorted(v.begin(), v.end(), less)) return false;
    std::stable_sort(v.begin(), v.end(), less);
    return true;
}

struct Stats {
    int height = 0;
    size_t internalNodes = 0, leaves = 0, distinctKeys = 0;
    uint64_t records = 0;
    double leafFill = 0;  // ti le lap day trung binh cua la (0..1)
    size_t memoryBytes = 0;
};

class BPlusTree {
public:
    explicit BPlusTree(int degree = 64) : t(degree) {
        if (t < 2) throw std::invalid_argument("bac t cua cay phai >= 2");
        root = new Node(true);
    }
    ~BPlusTree() { freeTree(root); }
    BPlusTree(const BPlusTree&) = delete;
    BPlusTree& operator=(const BPlusTree&) = delete;

    int degree() const { return t; }
    uint64_t size() const { return nrec; }
    uint64_t distinctKeys() const { return nkey; }
    // Uoc luong so trang la trung binh cho moi ban ghi (dung de chon cach truy van)
    double pagesPerRecord() const { return nrec ? (double)nkey / maxKeys() / nrec : 0; }
    bool empty() const { return nrec == 0; }

    void clear() { freeTree(root); root = new Node(true); nrec = nkey = 0; }

    // ---------------------------------------------------------------- tim kiem
    const std::vector<Val>* find(Key k) const {
        const Node* x = findLeaf(k);
        auto it = std::lower_bound(x->keys.begin(), x->keys.end(), k);
        if (it == x->keys.end() || *it != k) return nullptr;
        return &x->vals[it - x->keys.begin()];
    }

    // Duyet moi ban ghi co khoa trong [a, b] theo thu tu tang dan.
    // f(key, val) tra ve false de dung som. Tra ve so ban ghi da duyet.
    template <class F>
    uint64_t range(Key a, Key b, F f) const {
        if (a > b) return 0;
        const Node* x = findLeaf(a);
        size_t i = std::lower_bound(x->keys.begin(), x->keys.end(), a) - x->keys.begin();
        uint64_t seen = 0;
        for (; x; x = x->next, i = 0)
            for (; i < x->keys.size(); ++i) {
                if (x->keys[i] > b) return seen;
                for (Val v : x->vals[i]) { ++seen; if (!f(x->keys[i], v)) return seen; }
            }
        return seen;
    }

    // Duyet nguoc tu b ve a (dung con tro prev) - "N su kien gan nhat truoc thoi diem b".
    template <class F>
    uint64_t rangeReverse(Key a, Key b, F f) const {
        if (a > b) return 0;
        const Node* x = findLeaf(b);
        long i = (long)(std::upper_bound(x->keys.begin(), x->keys.end(), b) - x->keys.begin()) - 1;
        uint64_t seen = 0;
        while (x) {
            for (; i >= 0; --i) {
                if (x->keys[i] < a) return seen;
                auto& p = x->vals[i];
                for (auto it = p.rbegin(); it != p.rend(); ++it) {
                    ++seen; if (!f(x->keys[i], *it)) return seen;
                }
            }
            x = x->prev;
            if (x) i = (long)x->keys.size() - 1;
        }
        return seen;
    }

    // Duyet tung KHOA trong [a, b] kem so ban ghi cua khoa, khong cham toi tung ban ghi.
    template <class F>
    void rangeCounts(Key a, Key b, F f) const {
        if (a > b) return;
        const Node* x = findLeaf(a);
        size_t i = std::lower_bound(x->keys.begin(), x->keys.end(), a) - x->keys.begin();
        for (; x; x = x->next, i = 0)
            for (; i < x->keys.size(); ++i) {
                if (x->keys[i] > b) return;
                f(x->keys[i], (uint64_t)x->vals[i].size());
            }
    }

    // Duyet tu ban ghi thu idx (dem tu 0) tro di: di tu goc xuong MOT lan roi di ngang theo la.
    // f(key, val) tra ve false de dung. Lay mot trang s dong: O(log n + s) thay vi O(s log n).
    template <class F>
    uint64_t scanFrom(uint64_t idx, F f) const {
        if (idx >= nrec) return 0;
        const Node* x = descendToRank(idx);  // idx con lai la vi tri trong la x
        uint64_t seen = 0;
        for (; x; x = x->next)
            for (size_t i = 0; i < x->keys.size(); ++i) {
                auto& p = x->vals[i];
                if (idx >= p.size()) { idx -= p.size(); continue; }
                for (; idx < p.size(); ++idx) { ++seen; if (!f(x->keys[i], p[idx])) return seen; }
                idx = 0;
            }
        return seen;
    }

    // ------------------------------------------------- dem / xep hang O(log n)
    uint64_t rankLess(Key k) const { return rank(k, false); }    // so ban ghi co khoa <  k
    uint64_t rankLessEq(Key k) const { return rank(k, true); }   // so ban ghi co khoa <= k
    uint64_t countRange(Key a, Key b) const { return a > b ? 0 : rankLessEq(b) - rankLess(a); }

    // Cach dem "ngay tho": duyet het cac la trong khoang (dung de so sanh)
    uint64_t countRangeScan(Key a, Key b) const {
        if (a > b) return 0;
        const Node* x = findLeaf(a);
        size_t i = std::lower_bound(x->keys.begin(), x->keys.end(), a) - x->keys.begin();
        uint64_t c = 0;
        for (; x; x = x->next, i = 0)
            for (; i < x->keys.size(); ++i) {
                if (x->keys[i] > b) return c;
                c += x->vals[i].size();
            }
        return c;
    }

    // Ban ghi thu idx (dem tu 0) theo thu tu thoi gian. O(log n + t).
    bool kth(uint64_t idx, Key& key, Val& val) const {
        if (idx >= nrec) return false;
        const Node* x = descendToRank(idx);
        for (size_t i = 0; i < x->keys.size(); ++i) {
            if (idx < x->vals[i].size()) { key = x->keys[i]; val = x->vals[i][idx]; return true; }
            idx -= x->vals[i].size();
        }
        return false;
    }

    // ------------------------------------------------------------------- chen
    // Mot luot tu goc xuong la. Nut day tren duong di duoc tach truoc, nen nut cha luon con cho cho khoa phan cach.
    void insert(Key k, Val v) {
        if (full(root)) {  // tach goc -> cay cao them 1 tang
            Node* r = new Node(false);
            r->child = {root};
            r->cnt = {root->total()};
            root = r;
            splitChild(r, 0);
        }
        Node* x = root;
        while (!x->leaf) {
            size_t i = childIndex(x, k);
            if (full(x->child[i])) {
                splitChild(x, i);
                if (k >= x->keys[i]) ++i;
            }
            x->cnt[i] += 1;
            x = x->child[i];
        }
        size_t i = std::lower_bound(x->keys.begin(), x->keys.end(), k) - x->keys.begin();
        if (i < x->keys.size() && x->keys[i] == k) x->vals[i].push_back(v);  // khoa trung: them vao posting list
        else {
            x->keys.insert(x->keys.begin() + i, k);
            x->vals.insert(x->vals.begin() + i, std::vector<Val>{v});
            ++nkey;
        }
        ++nrec;
    }

    // -------------------------------------------------------------------- xoa
    // Xoa moi ban ghi co khoa k. Tra ve so ban ghi da xoa.
    // Mot luot tu goc xuong la. Nut toi thieu tren duong di duoc tang khoa truoc, nen xoa o la khong lam thieu khoa.
    // Neu k con la khoa phan cach o nut trong thi thay bang khoa trai cung cua cay con phai.
    size_t erase(Key k) {
        std::vector<uint64_t*> path;  // bo dem cua cac cay con tren duong di
        Key* separator = nullptr;     // khoa phan cach bang k, neu co
        Node* x = root;
        while (!x->leaf) {
            size_t i = childIndex(x, k);
            if (minimal(x->child[i])) i = growChild(x, i);
            if (x->keys.empty()) {  // hai con cua goc vua gop lam mot -> cay thap di 1 tang
                root = x->child[0];
                x->child.clear();
                delete x;
                x = root;
                continue;
            }
            if (i > 0 && x->keys[i - 1] == k) separator = &x->keys[i - 1];
            path.push_back(&x->cnt[i]);
            x = x->child[i];
        }
        size_t i = std::lower_bound(x->keys.begin(), x->keys.end(), k) - x->keys.begin();
        if (i == x->keys.size() || x->keys[i] != k) return 0;
        size_t r = x->vals[i].size();
        x->keys.erase(x->keys.begin() + i);
        x->vals.erase(x->vals.begin() + i);
        if (separator) *separator = x->keys[0];  // k la khoa trai cung cua cay con phai, nay la khoa ke tiep
        for (uint64_t* c : path) *c -= r;
        --nkey;
        nrec -= r;
        return r;
    }

    // Xoa moi ban ghi co khoa trong [a, b] (chinh sach luu tru: xoa log cu)
    uint64_t eraseRange(Key a, Key b) {
        std::vector<Key> ks;
        Key last = 0; bool has = false;
        range(a, b, [&](Key k, Val) { if (!has || k != last) { ks.push_back(k); last = k; has = true; } return true; });
        uint64_t r = 0;
        for (Key k : ks) r += erase(k);
        return r;
    }

    // ------------------------------------------------------------ bulk-loading
    // Xay cay tu day (khoa, gia tri) DA SAP XEP theo khoa, trong O(n).
    // fill = ti le lap day mong muon cua moi nut (0.5 .. 1.0).
    void bulkLoad(const std::vector<std::pair<Key, Val>>& sorted, double fill = 1.0) {
        clear();
        if (sorted.empty()) return;
        for (size_t i = 1; i < sorted.size(); ++i)
            if (sorted[i].first < sorted[i - 1].first) throw std::invalid_argument("bulkLoad: du lieu chua sap xep");
        // B1: gom khoa trung lap
        std::vector<Key> keys;
        std::vector<std::vector<Val>> posts;
        for (auto& kv : sorted) {
            if (keys.empty() || keys.back() != kv.first) { keys.push_back(kv.first); posts.emplace_back(); }
            posts.back().push_back(kv.second);
        }
        // B2: tao tang la
        auto groups = partition(keys.size(), capacity(maxKeys(), minKeys(), fill), minKeys());
        std::vector<Node*> level;
        std::vector<Key> lowKey;  // khoa nho nhat cua moi cay con
        size_t pos = 0;
        Node* prevLeaf = nullptr;
        for (size_t g : groups) {
            Node* lf = new Node(true);
            lf->keys.assign(keys.begin() + pos, keys.begin() + pos + g);
            lf->vals.assign(std::make_move_iterator(posts.begin() + pos), std::make_move_iterator(posts.begin() + pos + g));
            lf->prev = prevLeaf;
            if (prevLeaf) prevLeaf->next = lf;
            prevLeaf = lf;
            level.push_back(lf);
            lowKey.push_back(keys[pos]);
            pos += g;
        }
        // B3: dung cac tang nut trong tu duoi len
        while (level.size() > 1) {
            auto gs = partition(level.size(), capacity(maxKeys() + 1, minKeys() + 1, fill), minKeys() + 1);
            std::vector<Node*> up;
            std::vector<Key> upLow;
            size_t p = 0;
            for (size_t g : gs) {
                Node* in = new Node(false);
                for (size_t j = 0; j < g; ++j) {
                    in->child.push_back(level[p + j]);
                    in->cnt.push_back(level[p + j]->total());
                    if (j) in->keys.push_back(lowKey[p + j]);  // khoa phan cach = khoa nho nhat cua cay con phai
                }
                up.push_back(in);
                upLow.push_back(lowKey[p]);
                p += g;
            }
            level.swap(up);
            lowKey.swap(upLow);
        }
        delete root;
        root = level[0];
        nrec = sorted.size();
        nkey = keys.size();
    }

    // ------------------------------------------------------------- thong ke
    int height() const { int h = 1; for (Node* x = root; !x->leaf; x = x->child[0]) ++h; return h; }

    Stats stats() const {
        Stats s;
        s.height = height();
        s.records = nrec;
        size_t used = 0;
        statsRec(root, s, used);
        s.leafFill = s.leaves ? (double)used / (s.leaves * (double)maxKeys()) : 0;
        return s;
    }

    // Kiem tra toan bo bat bien cua cay (dung trong kiem thu)
    bool validate(std::string* err = nullptr) const {
        int leafDepth = -1;
        const Node* prevLeaf = nullptr;
        uint64_t cntOut = 0;
        bool ok = validateRec(root, 0, nullptr, nullptr, leafDepth, prevLeaf, cntOut, err);
        if (ok && prevLeaf && prevLeaf->next) { if (err) *err = "la cuoi co next != null"; return false; }
        if (ok && cntOut != nrec) { if (err) *err = "tong so ban ghi sai"; return false; }
        if (ok && stats().distinctKeys != nkey) { if (err) *err = "so khoa phan biet sai"; return false; }
        return ok;
    }

    // In cay theo tung tang (cho vi du nho trong bao cao)
    void print(std::ostream& os) const {
        std::vector<const Node*> lv{root};
        int depth = 0;
        while (!lv.empty()) {
            os << "Tang " << depth++ << ": ";
            std::vector<const Node*> nx;
            for (auto x : lv) {
                os << "[";
                for (size_t i = 0; i < x->keys.size(); ++i) {
                    os << (i ? " " : "") << x->keys[i];
                    if (x->leaf && x->vals[i].size() > 1) os << "x" << x->vals[i].size();
                }
                os << "]";
                if (!x->leaf) {
                    os << "(";
                    for (size_t i = 0; i < x->cnt.size(); ++i) os << (i ? "," : "") << x->cnt[i];
                    os << ") ";
                    for (auto c : x->child) nx.push_back(c);
                } else os << (x->next ? " -> " : "");
            }
            os << "\n";
            lv.swap(nx);
        }
    }

    // ------------------------------------------------------ luu / doc tep trang
    static constexpr uint32_t PAGE = 4096;
    static constexpr uint32_t INLINE_VALS = 2;          // <= 2 ban ghi: luu ngay trong o la
    static constexpr uint32_t LEAF_ENTRY = 8 + 4 + 8;   // key + count + (2 gia tri | vi tri vung posting) = 20 byte
    static constexpr uint32_t MAX_LEAF_ON_DISK = (PAGE - 12) / LEAF_ENTRY;  // 204 khoa / la
    static constexpr uint32_t MAX_INT_ON_DISK = (PAGE - 16) / 20;           // 204 khoa / nut trong
    static constexpr int MAX_DEGREE = (int)(std::min(MAX_LEAF_ON_DISK, MAX_INT_ON_DISK) + 1) / 2;  // 2t-1 <= 204 -> t <= 102
    static constexpr uint32_t POST_PER_PAGE = PAGE / 4;                     // 1024 gia tri / trang posting

    void save(const std::string& path) const;
    void load(const std::string& path);

private:
    int t;  // bac cua cay
    Node* root;
    uint64_t nrec = 0;
    uint64_t nkey = 0;  // so khoa phan biet

    int maxKeys() const { return 2 * t - 1; }
    int minKeys() const { return t - 1; }
    bool full(const Node* x) const { return (int)x->keys.size() == maxKeys(); }
    bool minimal(const Node* x) const { return (int)x->keys.size() == minKeys(); }
    // Con chua khoa k: K_i <= k < K_{i+1}
    static size_t childIndex(const Node* x, Key k) { return std::upper_bound(x->keys.begin(), x->keys.end(), k) - x->keys.begin(); }

    static void freeTree(Node* x) {
        if (!x) return;
        if (!x->leaf) for (auto c : x->child) freeTree(c);
        delete x;
    }

    const Node* findLeaf(Key k) const {
        const Node* x = root;
        while (!x->leaf) x = x->child[std::upper_bound(x->keys.begin(), x->keys.end(), k) - x->keys.begin()];
        return x;
    }

    // Di xuong la chua ban ghi thu idx; idx duoc doi thanh vi tri tinh trong la do
    const Node* descendToRank(uint64_t& idx) const {
        const Node* x = root;
        while (!x->leaf) {
            size_t i = 0;
            while (idx >= x->cnt[i]) { idx -= x->cnt[i]; ++i; }
            x = x->child[i];
        }
        return x;
    }

    uint64_t rank(Key k, bool inclusive) const {
        uint64_t r = 0;
        const Node* x = root;
        while (!x->leaf) {
            size_t i = std::upper_bound(x->keys.begin(), x->keys.end(), k) - x->keys.begin();
            for (size_t j = 0; j < i; ++j) r += x->cnt[j];  // cac cay con ben trai deu < k
            x = x->child[i];
        }
        for (size_t i = 0; i < x->keys.size(); ++i) {
            if (x->keys[i] > k || (!inclusive && x->keys[i] == k)) break;
            r += x->vals[i].size();
        }
        return r;
    }

    // Tach con day thu i cua x (x chua day) thanh hai nut, moi nut con it nhat t-1 khoa.
    void splitChild(Node* x, size_t i) {
        Node* c = x->child[i];
        Node* r = new Node(c->leaf);
        const size_t mid = t - 1;
        const Key sep = c->keys[mid];
        if (c->leaf) {  // la: khoa giua o lai la phai (t khoa), chi SAO CHEP len cha
            r->keys.assign(c->keys.begin() + mid, c->keys.end());
            r->vals.assign(std::make_move_iterator(c->vals.begin() + mid), std::make_move_iterator(c->vals.end()));
            c->vals.resize(mid);
            r->next = c->next;
            if (r->next) r->next->prev = r;
            r->prev = c;
            c->next = r;
        } else {        // nut trong: khoa giua duoc DAY len cha, khong giu lai o hai nua
            r->keys.assign(c->keys.begin() + mid + 1, c->keys.end());
            r->child.assign(c->child.begin() + mid + 1, c->child.end());
            r->cnt.assign(c->cnt.begin() + mid + 1, c->cnt.end());
            c->child.resize(mid + 1);
            c->cnt.resize(mid + 1);
        }
        c->keys.resize(mid);
        const uint64_t moved = r->total();
        x->keys.insert(x->keys.begin() + i, sep);
        x->child.insert(x->child.begin() + i + 1, r);
        x->cnt[i] -= moved;
        x->cnt.insert(x->cnt.begin() + i + 1, moved);
    }

    // Tang khoa cho con toi thieu thu i cua x: muon mot khoa tu anh em ke ben, neu ca hai deu toi thieu thi gop.
    // Tra ve vi tri moi cua con do trong x.
    size_t growChild(Node* x, size_t i) {
        Node* c = x->child[i];
        Node* L = i > 0 ? x->child[i - 1] : nullptr;
        Node* R = i + 1 < x->child.size() ? x->child[i + 1] : nullptr;
        if (c->leaf) {
            if (L && !minimal(L)) {          // muon tu la trai
                uint64_t mv = L->vals.back().size();
                c->keys.insert(c->keys.begin(), L->keys.back());
                c->vals.insert(c->vals.begin(), std::move(L->vals.back()));
                L->keys.pop_back(); L->vals.pop_back();
                x->keys[i - 1] = c->keys[0];
                x->cnt[i - 1] -= mv; x->cnt[i] += mv;
            } else if (R && !minimal(R)) {   // muon tu la phai
                uint64_t mv = R->vals.front().size();
                c->keys.push_back(R->keys.front());
                c->vals.push_back(std::move(R->vals.front()));
                R->keys.erase(R->keys.begin()); R->vals.erase(R->vals.begin());
                x->keys[i] = R->keys[0];
                x->cnt[i + 1] -= mv; x->cnt[i] += mv;
            } else if (L) mergeLeaves(x, --i);   // gop c vao L
            else          mergeLeaves(x, i);     // gop R vao c
        } else {
            if (L && !minimal(L)) {         // xoay phai qua cha
                uint64_t mv = L->cnt.back();
                c->keys.insert(c->keys.begin(), x->keys[i - 1]);
                c->child.insert(c->child.begin(), L->child.back());
                c->cnt.insert(c->cnt.begin(), mv);
                x->keys[i - 1] = L->keys.back();
                L->keys.pop_back(); L->child.pop_back(); L->cnt.pop_back();
                x->cnt[i - 1] -= mv; x->cnt[i] += mv;
            } else if (R && !minimal(R)) {  // xoay trai qua cha
                uint64_t mv = R->cnt.front();
                c->keys.push_back(x->keys[i]);
                c->child.push_back(R->child.front());
                c->cnt.push_back(mv);
                x->keys[i] = R->keys.front();
                R->keys.erase(R->keys.begin()); R->child.erase(R->child.begin()); R->cnt.erase(R->cnt.begin());
                x->cnt[i + 1] -= mv; x->cnt[i] += mv;
            } else if (L) mergeInternal(x, --i);
            else          mergeInternal(x, i);
        }
        return i;
    }

    // Gop la child[j+1] vao child[j]
    void mergeLeaves(Node* x, size_t j) {
        Node* a = x->child[j]; Node* b = x->child[j + 1];
        a->keys.insert(a->keys.end(), b->keys.begin(), b->keys.end());
        for (auto& p : b->vals) a->vals.push_back(std::move(p));
        a->next = b->next;
        if (a->next) a->next->prev = a;
        x->cnt[j] += x->cnt[j + 1];
        x->keys.erase(x->keys.begin() + j);
        x->child.erase(x->child.begin() + j + 1);
        x->cnt.erase(x->cnt.begin() + j + 1);
        delete b;
    }

    // Gop nut trong child[j+1] vao child[j], keo khoa phan cach tu cha xuong
    void mergeInternal(Node* x, size_t j) {
        Node* a = x->child[j]; Node* b = x->child[j + 1];
        a->keys.push_back(x->keys[j]);
        a->keys.insert(a->keys.end(), b->keys.begin(), b->keys.end());
        a->child.insert(a->child.end(), b->child.begin(), b->child.end());
        a->cnt.insert(a->cnt.end(), b->cnt.begin(), b->cnt.end());
        x->cnt[j] += x->cnt[j + 1];
        x->keys.erase(x->keys.begin() + j);
        x->child.erase(x->child.begin() + j + 1);
        x->cnt.erase(x->cnt.begin() + j + 1);
        b->child.clear();
        delete b;
    }

    static size_t capacity(int maxSize, int minSize, double fill) {
        long c = (long)(fill * maxSize + 0.5);
        return (size_t)std::max<long>(std::max(minSize, 1), std::min<long>(maxSize, c));
    }

    // Chia N phan tu thanh cac nhom deu nhau, moi nhom <= cap va >= minSize (tru khi chi co 1 nhom)
    static std::vector<size_t> partition(size_t N, size_t cap, size_t minSize) {
        size_t g = (N + cap - 1) / cap;
        while (g > 1 && N / g < minSize) --g;
        std::vector<size_t> out(g, N / g);
        for (size_t i = 0; i < N % g; ++i) ++out[i];
        return out;
    }

    void statsRec(const Node* x, Stats& s, size_t& used) const {
        s.memoryBytes += sizeof(Node) + x->keys.capacity() * sizeof(Key);
        if (x->leaf) {
            ++s.leaves;
            s.distinctKeys += x->keys.size();
            used += x->keys.size();
            for (auto& p : x->vals) s.memoryBytes += sizeof(std::vector<Val>) + p.capacity() * sizeof(Val);
            return;
        }
        ++s.internalNodes;
        s.memoryBytes += x->child.capacity() * sizeof(Node*) + x->cnt.capacity() * sizeof(uint64_t);
        for (auto c : x->child) statsRec(c, s, used);
    }

    bool validateRec(const Node* x, int depth, const Key* lo, const Key* hi, int& leafDepth,
                     const Node*& prevLeaf, uint64_t& total, std::string* err) const {
        auto fail = [&](const char* msg) { if (err) *err = msg; return false; };
        for (size_t i = 1; i < x->keys.size(); ++i)
            if (!(x->keys[i - 1] < x->keys[i])) return fail("khoa trong nut khong tang dan");
        for (Key k : x->keys) {
            if (lo && k < *lo) return fail("khoa nho hon can duoi");
            if (hi && k >= *hi) return fail("khoa khong nho hon can tren");
        }
        bool isRoot = (x == root);
        if (x->leaf) {
            if (x->vals.size() != x->keys.size()) return fail("so posting list != so khoa");
            if ((int)x->keys.size() > maxKeys()) return fail("la qua day");
            if (!isRoot && (int)x->keys.size() < minKeys()) return fail("la qua vang");
            for (auto& p : x->vals) if (p.empty()) return fail("posting list rong");
            if (leafDepth < 0) leafDepth = depth;
            else if (leafDepth != depth) return fail("cac la khong cung do sau");
            if (x->prev != prevLeaf) return fail("con tro prev sai");
            if (prevLeaf && prevLeaf->next != x) return fail("con tro next sai");
            prevLeaf = x;
            total += x->total();
            return true;
        }
        if (x->child.size() != x->keys.size() + 1 || x->cnt.size() != x->child.size()) return fail("so con sai");
        if ((int)x->keys.size() > maxKeys()) return fail("nut trong qua day");
        if (!isRoot && (int)x->keys.size() < minKeys()) return fail("nut trong qua vang");
        if (isRoot && x->child.size() < 2) return fail("goc co it hon 2 con");
        for (size_t i = 0; i < x->child.size(); ++i) {
            const Key* l = i ? &x->keys[i - 1] : lo;
            const Key* h = i < x->keys.size() ? &x->keys[i] : hi;
            uint64_t sub = 0;
            if (!validateRec(x->child[i], depth + 1, l, h, leafDepth, prevLeaf, sub, err)) return false;
            if (sub != x->cnt[i]) return fail("bo dem cay con sai");
            total += sub;
        }
        return true;
    }

    friend class DiskIndex;
};


// ============================================================================
//  Dinh dang tep chi muc (moi trang 4096 byte)
//   Trang 0  : header "BPTIDX02", so con toi da 2t, rootPage, height, numPages, firstLeaf, postStart, records, ...
//   Nut trong: [type=1][pad][n:u16] keys[n]:i64  child[n+1]:u32  cnt[n+1]:u64
//   Nut la   : [type=2][pad][n:u16][next:u32][prev:u32], n o x 20 byte:
//                key:i64  count:u32  payload:8 byte
//                count <= 2 : payload = 2 so hieu ban ghi (luu ngay trong o)
//                count >  2 : payload = vi tri (u64) trong VUNG POSTING
//   Vung posting: cac trang cuoi tep, moi trang 1024 so hieu ban ghi (u32) xep lien tiep;
//                 posting cua nhieu khoa dung chung trang -> khong lang phi trang.
// ============================================================================
namespace detail {
template <class T> inline void put(std::vector<char>& b, size_t& o, T v) { std::memcpy(&b[o], &v, sizeof v); o += sizeof v; }
template <class T> inline T get(const char* b, size_t o) { T v; std::memcpy(&v, b + o, sizeof v); return v; }
struct Header {
    char magic[8];
    uint32_t maxChildren, pageSize, rootPage, height, numPages, firstLeaf, postStart, pad;
    uint64_t records, distinct, postValues;
};
}  // namespace detail

inline void BPlusTree::save(const std::string& path) const {
    using namespace detail;
    if (t > MAX_DEGREE) throw std::runtime_error("bac t qua lon cho trang 4 KB (toi da " + std::to_string(MAX_DEGREE) + ")");
    // Danh so trang theo chieu rong (BFS): goc = trang 1
    std::unordered_map<const Node*, uint32_t> id;
    std::vector<const Node*> order{root};
    for (size_t i = 0; i < order.size(); ++i) {
        id[order[i]] = (uint32_t)i + 1;
        if (!order[i]->leaf) for (auto c : order[i]->child) order.push_back(c);
    }
    std::vector<std::vector<char>> pages(order.size() + 1, std::vector<char>(PAGE, 0));
    std::vector<uint32_t> post;  // vung posting
    uint32_t firstLeaf = 0;
    uint64_t distinct = 0;
    for (const Node* x : order) {
        auto& pg = pages[id[x]];
        size_t o = 0;
        uint16_t n = (uint16_t)x->keys.size();
        if (!x->leaf) {
            put<uint8_t>(pg, o, 1); put<uint8_t>(pg, o, 0); put<uint16_t>(pg, o, n);
            for (Key k : x->keys) put<int64_t>(pg, o, k);
            for (auto c : x->child) put<uint32_t>(pg, o, id[c]);
            for (auto c : x->cnt) put<uint64_t>(pg, o, c);
            continue;
        }
        if (!x->prev) firstLeaf = id[x];
        distinct += n;
        put<uint8_t>(pg, o, 2); put<uint8_t>(pg, o, 0); put<uint16_t>(pg, o, n);
        put<uint32_t>(pg, o, x->next ? id[x->next] : 0);
        put<uint32_t>(pg, o, x->prev ? id[x->prev] : 0);
        for (size_t i = 0; i < n; ++i) {
            const auto& p = x->vals[i];
            put<int64_t>(pg, o, x->keys[i]);
            put<uint32_t>(pg, o, (uint32_t)p.size());
            if (p.size() <= INLINE_VALS) {
                put<uint32_t>(pg, o, p.size() > 0 ? p[0] : 0);
                put<uint32_t>(pg, o, p.size() > 1 ? p[1] : 0);
            } else {
                put<uint64_t>(pg, o, (uint64_t)post.size());
                post.insert(post.end(), p.begin(), p.end());
            }
        }
    }
    uint32_t postStart = (uint32_t)pages.size();
    for (size_t i = 0; i < post.size(); i += POST_PER_PAGE) {
        pages.emplace_back(PAGE, 0);
        size_t take = std::min<size_t>(POST_PER_PAGE, post.size() - i);
        std::memcpy(pages.back().data(), post.data() + i, take * 4);
    }
    Header h{};
    std::memcpy(h.magic, "BPTIDX02", 8);
    h.maxChildren = 2 * t; h.pageSize = PAGE; h.rootPage = 1; h.height = height();
    h.numPages = (uint32_t)pages.size(); h.firstLeaf = firstLeaf; h.postStart = postStart;
    h.records = nrec; h.distinct = distinct; h.postValues = post.size();
    std::memcpy(pages[0].data(), &h, sizeof h);
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) throw std::runtime_error("khong mo duoc tep " + path);
    bool ok = true;
    for (auto& pg : pages) ok = ok && std::fwrite(pg.data(), 1, PAGE, f) == PAGE;
    if (std::fclose(f) != 0 || !ok) throw std::runtime_error("loi ghi " + path);  // vd dia day
}

// Doc toan bo tep chi muc va dung lai cay trong bo nho
inline void BPlusTree::load(const std::string& path) {
    using namespace detail;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("khong mo duoc tep " + path);
    Header h;
    if (std::fread(&h, sizeof h, 1, f) != 1 || std::memcmp(h.magic, "BPTIDX02", 8) != 0) {
        std::fclose(f);
        throw std::runtime_error("sai dinh dang tep chi muc");
    }
    std::vector<char> all((size_t)h.numPages * PAGE);
    std::fseek(f, 0, SEEK_SET);
    size_t got = std::fread(all.data(), 1, all.size(), f);
    std::fclose(f);
    if (got != all.size()) throw std::runtime_error("tep bi cat cut");
    auto page = [&](uint32_t p) { return all.data() + (size_t)p * PAGE; };
    const uint32_t* post = reinterpret_cast<const uint32_t*>(page(h.postStart));

    if (h.maxChildren < 4 || h.maxChildren % 2) throw std::runtime_error("tep chi muc co so con toi da khong phai 2t, hay xay lai bang logidx build");

    freeTree(root);
    t = (int)h.maxChildren / 2;
    nrec = h.records;
    nkey = h.distinct;
    std::vector<Node*> leaves;
    auto build = [&](auto&& self, uint32_t pid) -> Node* {
        if (pid >= h.numPages) throw std::runtime_error("tep chi muc bi hong");
        const char* b = page(pid);
        uint8_t type = get<uint8_t>(b, 0);
        uint16_t n = get<uint16_t>(b, 2);
        if (type == 1) {
            Node* x = new Node(false);
            for (size_t i = 0; i < n; ++i) x->keys.push_back(get<int64_t>(b, 4 + 8 * i));
            size_t co = 4 + 8 * (size_t)n, no = co + 4 * ((size_t)n + 1);
            for (size_t i = 0; i <= n; ++i) x->cnt.push_back(get<uint64_t>(b, no + 8 * i));
            for (size_t i = 0; i <= n; ++i) x->child.push_back(self(self, get<uint32_t>(b, co + 4 * i)));
            return x;
        }
        Node* x = new Node(true);
        for (size_t i = 0; i < n; ++i) {
            size_t e = 12 + i * LEAF_ENTRY;
            x->keys.push_back(get<int64_t>(b, e));
            uint32_t c = get<uint32_t>(b, e + 8);
            std::vector<Val> p;
            if (c <= INLINE_VALS) for (uint32_t t = 0; t < c; ++t) p.push_back(get<uint32_t>(b, e + 12 + 4 * t));
            else { uint64_t off = get<uint64_t>(b, e + 12); p.assign(post + off, post + off + c); }
            x->vals.push_back(std::move(p));
        }
        leaves.push_back(x);
        return x;
    };
    root = build(build, h.rootPage);
    for (size_t i = 0; i < leaves.size(); ++i) {  // thu tu DFS = thu tu khoa -> noi lai danh sach la
        leaves[i]->prev = i ? leaves[i - 1] : nullptr;
        leaves[i]->next = i + 1 < leaves.size() ? leaves[i + 1] : nullptr;
    }
}

// ============================================================================
//  PageFile: doc tep theo trang 4 KB qua bo dem LRU (giu cac trang vua dung gan day nhat).
//  Moi trang trong bo dem nam trong mot khung; cac khung noi thanh danh sach vong hai chieu
//  theo do moi: ngay sau `head` la trang moi dung nhat, ngay truoc la trang lau khong dung nhat.
// ============================================================================
class PageFile {
public:
    static constexpr uint32_t PAGE = BPlusTree::PAGE;
    static constexpr uint32_t CACHE = 2048;  // mac dinh 2048 trang = 8 MB moi tep; 0 = khong dem

    explicit PageFile(const std::string& path, uint32_t cachePages = CACHE) : cap(cachePages), next{0}, prev{0} {
        f = std::fopen(path.c_str(), "rb");
        if (!f) throw std::runtime_error("khong mo duoc tep " + path);
    }
    ~PageFile() { std::fclose(f); }
    PageFile(const PageFile&) = delete;
    PageFile& operator=(const PageFile&) = delete;

    uint64_t reads = 0;  // so trang duoc yeu cau
    uint64_t hits = 0;   // trong do so trang co san trong bo dem

    // Chep trang pid vao dst; false neu tep khong co tron trang do
    bool read(uint32_t pid, char* dst) {
        ++reads;
        auto it = where.find(pid);
        if (it != where.end()) {
            ++hits;
            std::memcpy(dst, frame(it->second), PAGE);
            unlink(it->second);
            pushFront(it->second);
            return true;
        }
        if (std::fseek(f, (long)pid * PAGE, SEEK_SET) != 0 || std::fread(dst, 1, PAGE, f) != PAGE) return false;
        if (cap) std::memcpy(frame(place(pid)), dst, PAGE);
        return true;
    }

private:
    FILE* f;
    uint32_t cap;
    std::vector<char> data;                         // khung i (tu 1) o vi tri (i - 1) * PAGE
    std::vector<uint32_t> next, prev, page{0};      // o 0 la dau danh sach vong
    std::unordered_map<uint32_t, uint32_t> where;   // so trang -> khung

    char* frame(uint32_t i) { return &data[(size_t)(i - 1) * PAGE]; }
    void unlink(uint32_t i) { next[prev[i]] = next[i]; prev[next[i]] = prev[i]; }
    void pushFront(uint32_t i) { prev[i] = 0; next[i] = next[0]; prev[next[0]] = i; next[0] = i; }
    // Tim khung cho trang moi: con cho thi them khung, day thi thay trang lau khong dung nhat
    uint32_t place(uint32_t pid) {
        uint32_t i;
        if (page.size() <= cap) {
            i = (uint32_t)page.size();
            data.resize((size_t)i * PAGE);
            next.push_back(0); prev.push_back(0); page.push_back(pid);
        } else {
            i = prev[0];
            unlink(i);
            where.erase(page[i]);
            page[i] = pid;
        }
        pushFront(i);
        where[pid] = i;
        return i;
    }
};

// ============================================================================
//  DiskIndex: truy van TRUC TIEP tren tep chi muc, chi doc nhung trang can thiet
//  (khong nap ca cay vao RAM). pageReads dem so trang 4 KB can dung, cacheHits dem so trang
//  trong do lay duoc tu bo dem, khong phai doc tep.
// ============================================================================
class DiskIndex {
public:
    explicit DiskIndex(const std::string& path, uint32_t cachePages = PageFile::CACHE)
        : file(path, cachePages), node(BPlusTree::PAGE), postBuf(BPlusTree::PAGE) {
        if (!file.read(0, node.data())) throw std::runtime_error("sai dinh dang tep chi muc");
        std::memcpy(&h, node.data(), sizeof h);
        if (std::memcmp(h.magic, "BPTIDX02", 8) != 0) throw std::runtime_error("sai dinh dang tep chi muc");
    }

    uint64_t pageReads = 0, cacheHits = 0;
    uint64_t records() const { return h.records; }
    uint32_t height() const { return h.height; }
    uint32_t numPages() const { return h.numPages; }
    double pagesPerRecord() const { return h.records ? (double)h.distinct / (h.maxChildren - 1) / h.records : 0; }

    // Dem so ban ghi trong [a,b]: 2 lan di tu goc xuong la = 2h trang
    uint64_t countRange(Key a, Key b) { return a > b ? 0 : rank(b, true) - rank(a, false); }

    // Duyet moi ban ghi trong [a,b] theo thu tu; fn(key,val) tra ve false de dung
    template <class F>
    uint64_t range(Key a, Key b, F fn) {
        using detail::get;
        if (a > b) return 0;
        uint32_t pid = descend(a);  // node dang chua la dau tien
        uint64_t seen = 0;
        for (;;) {
            const char* b0 = node.data();
            uint16_t n = get<uint16_t>(b0, 2);
            uint32_t next = get<uint32_t>(b0, 4);
            for (size_t i = 0; i < n; ++i) {
                size_t e = 12 + i * BPlusTree::LEAF_ENTRY;
                Key k = get<int64_t>(b0, e);
                if (k < a) continue;
                if (k > b) return seen;
                uint32_t c = get<uint32_t>(b0, e + 8);
                if (c <= BPlusTree::INLINE_VALS) {
                    for (uint32_t t = 0; t < c; ++t) { ++seen; if (!fn(k, get<uint32_t>(b0, e + 12 + 4 * t))) return seen; }
                } else {
                    uint64_t off = get<uint64_t>(b0, e + 12);
                    for (uint32_t t = 0; t < c; ++t) { ++seen; if (!fn(k, postValue(off + t))) return seen; }
                }
            }
            if (!next) return seen;
            pid = next;
            readPage(pid, node);
        }
    }

    // Duyet tung khoa trong [a,b] kem so ban ghi: chi doc trang la, khong doc vung posting
    template <class F>
    void rangeCounts(Key a, Key b, F fn) {
        using detail::get;
        if (a > b) return;
        descend(a);
        for (;;) {
            uint16_t n = get<uint16_t>(node.data(), 2);
            uint32_t next = get<uint32_t>(node.data(), 4);
            for (size_t i = 0; i < n; ++i) {
                size_t e = 12 + i * BPlusTree::LEAF_ENTRY;
                Key k = get<int64_t>(node.data(), e);
                if (k < a) continue;
                if (k > b) return;
                fn(k, (uint64_t)get<uint32_t>(node.data(), e + 8));
            }
            if (!next) return;
            readPage(next, node);
        }
    }

private:
    PageFile file;
    detail::Header h{};
    std::vector<char> node, postBuf;
    uint32_t postPid = 0;  // trang posting dang nam trong postBuf

    void readPage(uint32_t p, std::vector<char>& dst) {
        uint64_t had = file.hits;
        if (!file.read(p, dst.data())) throw std::runtime_error("loi doc trang");
        ++pageReads;
        cacheHits += file.hits - had;
    }
    uint32_t postValue(uint64_t idx) {
        uint32_t p = h.postStart + (uint32_t)(idx / BPlusTree::POST_PER_PAGE);
        if (p != postPid) { readPage(p, postBuf); postPid = p; }
        return detail::get<uint32_t>(postBuf.data(), 4 * (idx % BPlusTree::POST_PER_PAGE));
    }
    // Chi so con can di xuong trong nut trong (dang o trong `node`) cho khoa k
    size_t childIndex(Key k, uint16_t n) const {
        size_t i = 0;
        while (i < n && detail::get<int64_t>(node.data(), 4 + 8 * i) <= k) ++i;
        return i;
    }
    uint32_t descend(Key k) {
        uint32_t pid = h.rootPage;
        for (;;) {
            readPage(pid, node);
            uint16_t n = detail::get<uint16_t>(node.data(), 2);
            if (node[0] == 2) return pid;
            pid = detail::get<uint32_t>(node.data(), 4 + 8 * (size_t)n + 4 * childIndex(k, n));
        }
    }
    uint64_t rank(Key k, bool inclusive) {
        using detail::get;
        uint32_t pid = h.rootPage;
        uint64_t r = 0;
        for (;;) {
            readPage(pid, node);
            uint16_t n = get<uint16_t>(node.data(), 2);
            if (node[0] == 2) {
                for (size_t i = 0; i < n; ++i) {
                    size_t e = 12 + i * BPlusTree::LEAF_ENTRY;
                    Key key = get<int64_t>(node.data(), e);
                    if (key > k || (!inclusive && key == k)) break;
                    r += get<uint32_t>(node.data(), e + 8);
                }
                return r;
            }
            size_t i = childIndex(k, n), cntBase = 4 + 8 * (size_t)n + 4 * ((size_t)n + 1);
            for (size_t j = 0; j < i; ++j) r += get<uint64_t>(node.data(), cntBase + 8 * j);  // cong bo dem cay con trai
            pid = get<uint32_t>(node.data(), 4 + 8 * (size_t)n + 4 * i);
        }
    }
};

}  // namespace bpt
