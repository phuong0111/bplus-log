// bench_struct.cpp - So sanh cac cau truc tim kiem theo noi dung tren tu dien cua mot bo log thuc
//   bench_struct <prefix>        (prefix da tao boi: logidx build)
//
//   Tim dung ca tu   : mang sap xep, bang bam, trie, trie nen (radix), tu dien theo trang tren tep
//   Tim theo tien to : mang sap xep, trie, trie nen, tu dien theo trang tren tep
//   Tim chuoi con    : quet ca tu dien, mang hau to, cay B+ hau to
//
// Du lieu: moi gia tri truong va moi tu (khac nhau) trong tep .terms. Moi ket qua duoc doi chieu voi cach don gian nhat.
#include "logquery.hpp"
#include <cstring>
#include <iostream>
#include <random>

using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static volatile uint64_t sink = 0;
using Range = std::pair<uint32_t, uint32_t>;  // cac tu so lo .. hi - 1

static std::vector<std::string> W;  // cac tu, da sap xep, khong trung
static uint32_t lowerBound(const std::string& s) { return (uint32_t)(std::lower_bound(W.begin(), W.end(), s) - W.begin()); }

// ---------------------------------------------------------------------------------------------------- trie
// Trie tinh: cac con cua mot nut nam lien nhau va xep theo ky tu dau, moi nut giu dai [lo, hi) cac tu di qua no.
// nen = false: moi canh mot ky tu.   nen = true (radix, Patricia): gop chuoi nut chi co mot con thanh mot canh.
struct Trie {
    struct Node { uint32_t word, from, len, child, kids, lo, hi; };  // nhan canh = W[word].substr(from, len)
    std::vector<Node> t;

    explicit Trie(bool compress) {
        t.push_back({0, 0, 0, 0, 0, 0, (uint32_t)W.size()});
        for (size_t q = 0; q < t.size(); ++q) {  // duyet theo tang
            const uint32_t depth = t[q].from + t[q].len, hi = t[q].hi, first = (uint32_t)t.size();
            uint32_t i = t[q].lo;
            if (W[i].size() == depth) ++i;  // tu ket thuc ngay tai nut nay
            while (i < hi) {
                const unsigned char c = (unsigned char)W[i][depth];
                const uint32_t end = (uint32_t)(std::partition_point(W.begin() + i, W.begin() + hi, [&](const std::string& w) {
                    return (unsigned char)w[depth] <= c; }) - W.begin());
                uint32_t len = 1;
                const std::string &a = W[i], &b = W[end - 1];  // tien to chung cua ca dai = tien to chung cua tu dau va tu cuoi
                if (compress) while (depth + len < a.size() && depth + len < b.size() && a[depth + len] == b[depth + len]) ++len;
                t.push_back({i, depth, len, 0, 0, i, end});
                i = end;
            }
            t[q].child = first;
            t[q].kids = (uint32_t)t.size() - first;
        }
    }
    // Cac tu bat dau bang p; whole: chi nhan neu p la mot nut tron ven (tim dung ca tu)
    Range find(const std::string& p, bool whole) const {
        uint32_t q = 0;
        size_t d = 0;
        while (d < p.size()) {
            const Node* a = &t[t[q].child], *e = a + t[q].kids;
            a = std::partition_point(a, e, [&](const Node& x) { return (unsigned char)W[x.word][x.from] < (unsigned char)p[d]; });
            if (a == e) return {0, 0};
            const size_t n = std::min<size_t>(a->len, p.size() - d);
            if (W[a->word].compare(a->from, n, p, d, n) != 0 || (whole && n < a->len)) return {0, 0};
            d += n;
            q = (uint32_t)(a - t.data());
        }
        if (whole) return W[t[q].lo].size() == d ? Range{t[q].lo, t[q].lo + 1} : Range{0, 0};
        return {t[q].lo, t[q].hi};
    }
};

// ---------------------------------------------------------------------------------------------------- mang hau to
struct SuffixArray {
    std::string text;              // cac tu noi nhau, moi tu ket thuc bang '\0'
    std::vector<uint32_t> start;   // vi tri tu thu i trong text
    std::vector<uint32_t> sa;      // vi tri cac hau to, xep theo thu tu tu dien
    SuffixArray() {
        for (auto& w : W) { start.push_back((uint32_t)text.size()); text += w; text += '\0'; }
        for (uint32_t i = 0; i < text.size(); ++i) if (text[i]) sa.push_back(i);
        std::sort(sa.begin(), sa.end(), [&](uint32_t a, uint32_t b) { return std::strcmp(&text[a], &text[b]) < 0; });
    }
    std::vector<uint32_t> find(const std::string& p) const {
        auto cmp = [&](uint32_t x) { return std::strncmp(&text[x], p.c_str(), p.size()); };
        auto a = std::partition_point(sa.begin(), sa.end(), [&](uint32_t x) { return cmp(x) < 0; });
        auto b = std::partition_point(a, sa.end(), [&](uint32_t x) { return cmp(x) == 0; });
        std::vector<uint32_t> v;
        for (; a != b; ++a) v.push_back((uint32_t)(std::upper_bound(start.begin(), start.end(), *a) - start.begin() - 1));
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
        return v;
    }
};

static std::vector<uint32_t> scanAll(const std::string& p) {
    std::vector<uint32_t> v;
    for (uint32_t i = 0; i < W.size(); ++i) if (W[i].find(p) != std::string::npos) v.push_back(i);
    return v;
}
static double textMB() {  // bo nho cua chinh danh sach tu: doi tuong string va phan nam ngoai no
    double b = 0;
    for (auto& w : W) b += sizeof(std::string) + (w.capacity() > 22 ? (double)w.capacity() + 1 : 0);
    return b / 1048576;
}
static void wrong(const std::string& what) { std::cerr << "SAI KET QUA: " << what << "\n"; std::exit(1); }

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "bench_struct <prefix>\n"; return 2; }
    tix::DiskTerms disk(std::string(argv[1]) + ".terms");
    std::vector<std::string> full;  // ten day du trong tu dien, vd "ip=10.0.0.1"
    disk.each({0, disk.size()}, [&](uint32_t, const std::string& n) { full.push_back(n); });
    for (auto& n : full) {
        std::string v = n.substr(n.find('=') + 1);
        if (v.find('\0') == std::string::npos) W.push_back(v);
    }
    std::sort(W.begin(), W.end());
    W.erase(std::unique(W.begin(), W.end()), W.end());
    if (W.empty()) return 1;
    size_t bytes = 0;
    for (auto& w : W) bytes += w.size();
    std::cout << "## " << argv[1] << ": " << W.size() << " tu khac nhau, " << bytes / 1048576.0 << " MB van ban\n";

    std::mt19937_64 rng(2026);
    const int Q = 200000, QS = 2000;
    std::vector<std::string> exact, prefix, sub;
    for (int i = 0; i < Q; ++i) {
        const std::string& w = W[rng() % W.size()];
        exact.push_back(w);
        prefix.push_back(w.substr(0, (w.size() + 1) / 2));
    }
    for (int i = 0; i < QS; ++i) {  // doan 3 - 10 ky tu o giua mot tu co that
        const std::string& w = W[rng() % W.size()];
        const size_t n = std::min<size_t>(w.size(), 3 + rng() % 8);
        sub.push_back(w.substr(rng() % (w.size() - n + 1), n));
    }
    auto prefixOf = [](const std::string& p) { return Range{lowerBound(p), lowerBound(tix::afterPrefix(p))}; };

    // Thoi gian tinh cho mot lan tim; f tra ve mot so de trinh bien dich khong bo qua vic tim
    auto each = [&](const std::vector<std::string>& q, double unit, auto f) {
        std::vector<double> v;
        for (int r = 0; r < 5; ++r) {
            uint64_t s = 0;
            auto t0 = Clock::now();
            for (auto& x : q) s += f(x);
            v.push_back(ms(t0));
            sink += s;
        }
        std::sort(v.begin(), v.end());
        return std::to_string(v[2] * unit / (double)q.size());
    };
    const double NS = 1e6, US = 1e3;
    std::cout << "\n# cau_truc,MB_ngoai_danh_sach_tu,xay_ms,dung_ca_tu_ns,tien_to_ns\n";
    std::cout << "mang_sap_xep(danh sach tu: " << textMB() << " MB),0,0," << each(exact, NS, [](auto& s) { return lowerBound(s); }) << ","
              << each(prefix, NS, [&](auto& s) { auto r = prefixOf(s); return r.second - r.first; }) << "\n";
    {
        auto t0 = Clock::now();
        std::unordered_map<std::string, uint32_t> h;
        h.reserve(W.size());
        for (uint32_t i = 0; i < W.size(); ++i) h.emplace(W[i], i);
        const double b = ms(t0);
        const double mb = textMB() + ((double)h.bucket_count() * 8 + (double)W.size() * 24) / 1048576;  // o bang + con tro, ma bam, so hieu
        std::cout << "bang_bam," << mb << "," << b << "," << each(exact, NS, [&](auto& s) { return h.find(s)->second; }) << ",khong_ho_tro\n";
    }
    for (bool compress : {false, true}) {
        auto t0 = Clock::now();
        Trie t(compress);
        const double b = ms(t0);
        for (int i = 0; i < 5000; ++i) {
            if (t.find(exact[i], true) != Range{lowerBound(exact[i]), lowerBound(exact[i]) + 1} || t.find(prefix[i], false) != prefixOf(prefix[i])) wrong("trie: " + exact[i]);
            if (t.find(exact[i] + "\x01", true).second) wrong("trie tu khong co: " + exact[i]);
        }
        std::cout << (compress ? "trie_nen(" : "trie(") << t.t.size() << " nut)," << (double)(t.t.size() * sizeof(Trie::Node)) / 1048576 << "," << b << ","
                  << each(exact, NS, [&](auto& s) { return t.find(s, true).first; }) << ","
                  << each(prefix, NS, [&](auto& s) { auto r = t.find(s, false); return r.second - r.first; }) << std::endl;
    }
    {   // tu dien that cua chuong trinh, doc tren tep; tim ca ten truong
        std::vector<std::string> e, p;
        for (int i = 0; i < 20000; ++i) { e.push_back(full[rng() % full.size()]); p.push_back(e.back().substr(0, (e.back().find('=') + e.back().size() + 2) / 2)); }
        for (uint32_t cache : {bpt::PageFile::CACHE, 0u}) {
            tix::DiskTerms d(std::string(argv[1]) + ".terms", cache);
            std::cout << "tu_dien_theo_trang_tren_tep(bo dem " << cache << " trang),0,0," << each(e, NS, [&](auto& s) { return d.find(s); }) << ","
                      << each(p, NS, [&](auto& s) { auto r = d.prefix(s); return r.empty() ? 0 : r[0].hi - r[0].lo; }) << std::endl;
        }
    }

    std::cout << "\n# cau_truc,MB_ngoai_danh_sach_tu,xay_ms,tim_chuoi_con_us\n";
    const std::vector<std::string> few(sub.begin(), sub.begin() + (long)std::max<size_t>(20, std::min<size_t>(200, 20000000 / W.size())));
    std::cout << "quet_ca_tu_dien,0,0," << each(few, US, [](auto& s) { return scanAll(s).size(); }) << std::endl;
    {
        auto t0 = Clock::now();
        SuffixArray a;
        const double b = ms(t0);
        for (auto& s : few) if (a.find(s) != scanAll(s)) wrong("mang hau to: " + s);
        std::cout << "mang_hau_to(" << a.sa.size() << " hau to)," << (double)(a.sa.size() * 4 + a.text.size() + a.start.size() * 4) / 1048576 << "," << b << ","
                  << each(sub, US, [&](auto& s) { return a.find(s).size(); }) << std::endl;
    }
    {
        std::vector<std::string> names;
        for (auto& w : W) names.push_back("x=" + w);
        tix::TermDict d;
        d.assign(std::move(names), std::vector<char>(W.size(), 0));
        auto t0 = Clock::now();
        std::vector<std::pair<bpt::Key, bpt::Val>> kv;
        for (uint32_t i = 0; i < W.size(); ++i) for (auto k : sfx::keysOf(W[i].data(), W[i].size())) kv.push_back({k, i});
        bpt::sortByKey(kv);
        bpt::BPlusTree t(128);
        t.bulkLoad(kv, 1.0);
        const double b = ms(t0);
        auto find = [&](const std::string& s) { return sfx::lookup(t, d, {{0, (uint32_t)W.size()}}, sfx::Like::contains(s)).spans; };
        auto ids = [&](const std::string& s) {
            std::vector<uint32_t> v;
            for (auto& r : find(s)) for (uint32_t i = r.lo; i < r.hi; ++i) v.push_back(i);
            return v;
        };
        for (auto& s : few) if (scanAll(s) != ids(s)) wrong("cay B+ hau to: " + s);
        uint64_t n = 0;
        for (auto& s : sub) for (auto& r : find(s)) n += r.hi - r.lo;
        std::cout << "cay_B+_hau_to(" << kv.size() << " khoa)," << (double)t.stats().memoryBytes / 1048576 << "," << b << ","
                  << each(sub, US, [&](auto& s) { return find(s).size(); }) << "\n";
        std::vector<std::string> fresh;  // them tu moi vao cay dang co
        for (int i = 0; i < 20000; ++i) fresh.push_back("blk_" + std::to_string((int64_t)rng()));
        t0 = Clock::now();
        for (uint32_t i = 0; i < fresh.size(); ++i) for (auto k : sfx::keysOf(fresh[i].data(), fresh[i].size())) t.insert(k, (uint32_t)W.size() + i);
        std::cout << "# them_mot_tu_moi_dai_~24_ky_tu_vao_cay_B+_hau_to_us," << ms(t0) * 1000 / (double)fresh.size()
                  << "\n# so_tu_khop_trung_binh_cua_mot_chuoi_con," << (double)n / QS << "\n";
    }
    return 0;
}
