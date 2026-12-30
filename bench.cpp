// bench.cpp - Do hieu nang cho phan danh gia
//   bench <logs.txt>
#include "bptree.hpp"
#include "logstore.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <sys/stat.h>

using namespace bpt;
using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static volatile uint64_t sink = 0;
static long fileSize(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 ? (long)st.st_size : -1; }

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "bench <logs.txt>\n"; return 2; }
    std::ifstream f(argv[1]);
    std::string line;
    std::vector<std::pair<Key, Val>> fileOrder;
    while (std::getline(f, line)) {
        int64_t t;
        if (logs::parseTime(line.substr(0, 19), t)) fileOrder.push_back({t, (Val)fileOrder.size()});
    }
    const size_t N = fileOrder.size();
    const Key lo = std::min_element(fileOrder.begin(), fileOrder.end())->first;
    const Key hi = std::max_element(fileOrder.begin(), fileOrder.end())->first;
    std::cout << "N=" << N << " ban ghi, tu " << logs::formatTime(lo) << " den " << logs::formatTime(hi) << "\n\n";
    std::mt19937_64 rng(7);
    auto shuffled = fileOrder;
    std::shuffle(shuffled.begin(), shuffled.end(), rng);

    // ------------------------------------------------ B1: xay dung chi muc
    std::cout << "## B1. Xay dung chi muc (bac t = 64)\n";
    std::cout << "phuong_an,thoi_gian_ms,chieu_cao,so_la,lap_day_la_pct,tep_idx_MB\n";
    auto report = [&](const char* name, BPlusTree& t, double tms) {
        Stats s = t.stats();
        t.save("bench.idx");
        std::cout << name << "," << tms << "," << s.height << "," << s.leaves << "," << s.leafFill * 100 << ","
                  << fileSize("bench.idx") / 1048576.0 << "\n";
    };
    {
        BPlusTree t(64);
        auto t0 = Clock::now();
        for (auto& kv : fileOrder) t.insert(kv.first, kv.second);
        report("chen_theo_thu_tu_tep", t, ms(t0));
    }
    {
        BPlusTree t(64);
        auto t0 = Clock::now();
        for (auto& kv : shuffled) t.insert(kv.first, kv.second);
        report("chen_thu_tu_ngau_nhien", t, ms(t0));
    }
    {
        BPlusTree t(64);
        auto t0 = Clock::now();
        auto v = shuffled;
        std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first < b.first; });
        t.bulkLoad(v, 1.0);
        report("bulk_load_ke_ca_sap_xep", t, ms(t0));
    }
    {
        auto t0 = Clock::now();
        std::multimap<Key, Val> mm;
        for (auto& kv : shuffled) mm.insert(kv);
        std::cout << "std::multimap_ngau_nhien," << ms(t0) << ",,,,\n";
    }

    // ---------------------------------- cay chuan cho cac phep do tiep theo
    auto sorted = fileOrder;
    std::stable_sort(sorted.begin(), sorted.end(), [](auto& a, auto& b) { return a.first < b.first; });
    BPlusTree T(64);
    T.bulkLoad(sorted, 1.0);
    std::multimap<Key, Val> MM(sorted.begin(), sorted.end());
    std::vector<Key> SV;  // mang da sap xep (phuong an tinh, khong chen/xoa duoc)
    for (auto& kv : sorted) SV.push_back(kv.first);

    struct Win { const char* name; Key len; };
    std::vector<Win> wins = {{"1_phut", 60}, {"1_gio", 3600}, {"1_ngay", 86400}, {"7_ngay", 7 * 86400}};
    auto randStart = [&](Key len) { return lo + (Key)(rng() % (uint64_t)std::max<Key>(1, hi - lo - len + 1)); };

    // ----------------------------------------- B2: dem so su kien trong khoang
    std::cout << "\n## B2. Dem so su kien trong khoang - thoi gian trung binh moi truy van (micro giay)\n";
    std::cout << "khoang,so_ban_ghi_tb,bpt_dem_tang_cuong,bpt_duyet_la,multimap_distance\n";
    for (auto& w : wins) {
        const int Q = w.len >= 86400 ? 50 : 2000;
        std::vector<Key> st(Q);
        for (auto& s : st) s = w.len == 7 * 86400 ? lo : randStart(w.len);
        uint64_t total = 0;
        auto t0 = Clock::now();
        for (Key a : st) total += T.countRange(a, a + w.len - 1);
        double c1 = ms(t0) * 1000 / Q;
        t0 = Clock::now();
        for (Key a : st) sink += T.countRangeScan(a, a + w.len - 1);
        double c2 = ms(t0) * 1000 / Q;
        t0 = Clock::now();
        for (Key a : st) sink += std::distance(MM.lower_bound(a), MM.upper_bound(a + w.len - 1));
        double c3 = ms(t0) * 1000 / Q;
        std::cout << w.name << "," << total / Q << "," << c1 << "," << c2 << "," << c3 << "\n";
    }

    // ------------------------------------- B3: lay toan bo su kien trong khoang
    std::cout << "\n## B3. Lay danh sach su kien trong khoang - micro giay / truy van\n";
    std::cout << "khoang,so_ban_ghi_tb,bpt_range,multimap_iterate\n";
    for (int wi = 0; wi < 3; ++wi) {
        auto& w = wins[wi];
        const int Q = w.len >= 86400 ? 50 : 1000;
        std::vector<Key> st(Q);
        for (auto& s : st) s = randStart(w.len);
        uint64_t total = 0;
        auto t0 = Clock::now();
        for (Key a : st) total += T.range(a, a + w.len - 1, [&](Key, Val v) { sink += v; return true; });
        double r1 = ms(t0) * 1000 / Q;
        t0 = Clock::now();
        for (Key a : st)
            for (auto it = MM.lower_bound(a), e = MM.upper_bound(a + w.len - 1); it != e; ++it) sink += it->second;
        double r2 = ms(t0) * 1000 / Q;
        std::cout << w.name << "," << total / Q << "," << r1 << "," << r2 << "\n";
    }

    // ------------------------------------------------------ B4: phan trang
    std::cout << "\n## B4. Phan trang (50 dong/trang) trong cua so 7 ngay - micro giay / trang\n";
    std::cout << "trang_so,bpt_kth,bpt_bo_qua_tuan_tu\n";
    for (long p : {1L, 100L, 1000L, 10000L, 19999L}) {
        const int Q = 200;
        uint64_t skip = (uint64_t)(p - 1) * 50;
        auto t0 = Clock::now();
        for (int q = 0; q < Q; ++q) {
            uint64_t first = T.rankLess(lo) + skip;
            Key k; Val v;
            for (int i = 0; i < 50; ++i) if (T.kth(first + i, k, v)) sink += v;
        }
        double a1 = ms(t0) * 1000 / Q;
        int Q2 = p >= 1000 ? 20 : Q;
        t0 = Clock::now();
        for (int q = 0; q < Q2; ++q) {
            uint64_t i = 0;
            T.range(lo, hi, [&](Key, Val v) { if (i >= skip) sink += v; return ++i < skip + 50; });
        }
        double a2 = ms(t0) * 1000 / Q2;
        std::cout << p << "," << a1 << "," << a2 << "\n";
    }

    // ----------------------------------------- B5: so trang doc tu dia (I/O)
    std::cout << "\n## B5. So trang 4 KB doc tu tep chi muc (DiskIndex, bac t = 64, bulk-load)\n";
    T.save("bench.idx");
    {
        DiskIndex d("bench.idx");
        std::cout << "tong_so_trang_tep," << d.numPages() << "\n";
        std::cout << "truy_van,so_ban_ghi_tb,trang_doc_tb\n";
        auto run = [&](const char* name, Key len, bool count) {
            const int Q = 200;
            uint64_t pages = 0, recs = 0;
            for (int q = 0; q < Q; ++q) {
                Key a = len == 7 * 86400 ? lo : randStart(len);
                d.pageReads = 0;
                if (count) recs += d.countRange(a, a + len - 1);
                else recs += d.range(a, a + len - 1, [&](Key, Val v) { sink += v; return true; });
                pages += d.pageReads;
            }
            std::cout << name << "," << recs / Q << "," << (double)pages / Q << "\n";
        };
        run("tim_1_giay", 1, false);
        run("liet_ke_1_phut", 60, false);
        run("liet_ke_1_gio", 3600, false);
        run("dem_1_gio", 3600, true);
        run("dem_1_ngay", 86400, true);
        run("dem_7_ngay", 7 * 86400, true);
        std::cout << "quet_tuan_tu_tep_.dat_(khong_chi_muc)," << N << "," << N * sizeof(logs::Head) / 4096 << "\n";
    }

    // ------------------------------------------------- B6: anh huong cua bac t
    std::cout << "\n## B6. Anh huong cua bac t (N ban ghi, chen thu tu ngau nhien)\n";
    std::cout << "t,chieu_cao,chen_ms,dem_1_gio_us,liet_ke_1_gio_us\n";
    for (int deg : {2, 4, 8, 16, 32, 64, 102}) {
        BPlusTree t(deg);
        auto t0 = Clock::now();
        for (auto& kv : shuffled) t.insert(kv.first, kv.second);
        double ins = ms(t0);
        std::vector<Key> st(2000);
        for (auto& s : st) s = randStart(3600);
        t0 = Clock::now();
        for (Key a : st) sink += t.countRange(a, a + 3599);
        double c = ms(t0) * 1000 / st.size();
        t0 = Clock::now();
        for (Key a : st) t.range(a, a + 3599, [&](Key, Val v) { sink += v; return true; });
        double r = ms(t0) * 1000 / st.size();
        std::cout << deg << "," << t.height() << "," << ins << "," << c << "," << r << "\n";
    }

    // ------------------------- B7: posting list vs khoa ghep (khong gom trung lap)
    std::cout << "\n## B7. Gom khoa trung lap bang posting list vs khoa ghep (ts, so thu tu)\n";
    std::cout << "phuong_an,so_khoa_o_la,so_la,chieu_cao,tep_idx_MB\n";
    {
        Stats s = T.stats();
        std::cout << "posting_list," << s.distinctKeys << "," << s.leaves << "," << s.height << ","
                  << fileSize("bench.idx") / 1048576.0 << "\n";
        std::vector<std::pair<Key, Val>> comp;
        for (size_t i = 0; i < sorted.size(); ++i) comp.push_back({sorted[i].first * 1000000 + (Key)(i % 1000000), sorted[i].second});
        std::stable_sort(comp.begin(), comp.end(), [](auto& a, auto& b) { return a.first < b.first; });
        BPlusTree c(64);
        c.bulkLoad(comp, 1.0);
        c.save("bench.idx");
        Stats s2 = c.stats();
        std::cout << "khoa_ghep," << s2.distinctKeys << "," << s2.leaves << "," << s2.height << ","
                  << fileSize("bench.idx") / 1048576.0 << "\n";
    }
    std::remove("bench.idx");
    return 0;
}
