// bench_real.cpp - Do hieu nang tren bo log THUC (da chuyen doi bang tools/convert.py va logidx build ... bulk)
//   bench_real <prefix> <ten_bo_du_lieu>
//
// Cac truy van tuong ung voi:
//   - khao sat cach truy van log (loc theo nguon / muc, dem theo nhom, theo khung gio)
//   - cac phep do cua bo benchmark http_logs (Elastic Rally): range, 200s/400s-in-range, hourly_agg,
//     desc_sort_timestamp, phan trang sau (search_after)
// Cua so truy van bat dau tai THOI DIEM CUA MOT BAN GHI NGAU NHIEN (khong rong, ty le voi mat do log).
#include "bptree.hpp"
#include "logstore.hpp"
#include "multiindex.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <map>
#include <random>
#include <sys/stat.h>

using namespace bpt;
using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static volatile uint64_t sink = 0;
static double mb(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 ? st.st_size / 1048576.0 : -1; }

struct Cost { double recs = 0, dat = 0, pages = 0, t = 0; };

int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "bench_real <prefix> <ten>\n"; return 2; }
    const std::string P = argv[1], NAME = argv[2];
    mix::SourceDict dict;
    dict.load(P + ".src");

    // ---------------------------------------------------------- doc lai du lieu tu .dat
    std::vector<mix::LogIndex::Row> rows;
    {
        logs::RecordFile f(P + ".dat", "rb");
        for (Val id = 0; id < f.size(); ++id) {
            logs::Head r = f.head(id);
            rows.push_back({r.ts, r.src, r.level, id});
        }
    }
    const size_t N = rows.size();
    uint64_t late = 0, lvlCnt[4] = {0, 0, 0, 0};
    std::vector<uint64_t> srcCnt(dict.size()), srcWarn(dict.size());
    int64_t mx = INT64_MIN;
    std::vector<int64_t> ts;
    ts.reserve(N);
    for (auto& r : rows) {
        if (r.ts < mx) ++late;
        mx = std::max(mx, r.ts);
        ++lvlCnt[r.lvl]; ++srcCnt[r.src];
        if (r.lvl >= logs::WARN) ++srcWarn[r.src];
        ts.push_back(r.ts);
    }
    std::sort(ts.begin(), ts.end());
    uint64_t distinct = 0, maxPerSec = 0, run = 0;
    for (size_t i = 0; i < N; ++i) {
        run = (i && ts[i] == ts[i - 1]) ? run + 1 : 1;
        if (run == 1) ++distinct;
        maxPerSec = std::max(maxPerSec, run);
    }
    const int64_t lo = ts.front(), hi = ts.back();
    std::cout << "## " << NAME << "\n";
    std::cout << "so_ban_ghi," << N << "\ntu," << logs::formatTime(lo) << "\nden," << logs::formatTime(hi)
              << "\nkhoang_ngay," << (hi - lo) / 86400.0 << "\nso_giay_co_log," << distinct
              << "\ntb_ban_ghi_moi_giay_co_log," << (double)N / distinct << "\nmax_ban_ghi_cung_giay," << maxPerSec
              << "\nban_ghi_den_tre," << late << "\nty_le_den_tre_pct," << 100.0 * late / N << "\nso_nguon," << dict.size()
              << "\nmuc_INFO_WARN_ERROR_CRITICAL," << lvlCnt[0] << "/" << lvlCnt[1] << "/" << lvlCnt[2] << "/" << lvlCnt[3] << "\n";

    // ---------------------------------------------------------- xay dung chi muc (trong RAM)
    std::cout << "\n# xay_dung,ms,chieu_cao,so_la,lap_day_la_pct,tep_MB\n";
    auto report = [&](const char* name, BPlusTree& t, double tms) {
        Stats s = t.stats();
        t.save("bench_tmp.idx");
        std::cout << name << "," << tms << "," << s.height << "," << s.leaves << "," << s.leafFill * 100 << ","
                  << mb("bench_tmp.idx") << "\n";
    };
    {
        BPlusTree t(128);
        auto t0 = Clock::now();
        for (auto& r : rows) t.insert(r.ts, r.id);
        report("thoi_gian_chen_theo_thu_tu_tep", t, ms(t0));
    }
    BPlusTree T(128);  // cay thoi gian dung cho cac phep do trong RAM
    {
        std::vector<std::pair<Key, Val>> v;
        v.reserve(N);
        auto t0 = Clock::now();
        for (auto& r : rows) v.push_back({r.ts, r.id});
        std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first < b.first; });
        T.bulkLoad(v, 1.0);
        report("thoi_gian_bulk_load", T, ms(t0));
    }
    {
        std::vector<std::pair<Key, Val>> v;
        v.reserve(N);
        auto t0 = Clock::now();
        for (auto& r : rows) v.push_back({mix::pack(r.src, r.lvl, r.ts), r.id});
        std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first < b.first; });
        BPlusTree K(128);
        K.bulkLoad(v, 1.0);
        report("khoa_ghep_bulk_load", K, ms(t0));
        std::string err;
        std::cout << "validate," << (T.validate(&err) && K.validate(&err) ? "ok" : err) << "\n";
    }
    std::remove("bench_tmp.idx");

    // ---------------------------------------------------------- tham so truy van rut ra tu du lieu
    int topSrc = 0;  // nguon co nhieu ban ghi >= WARN nhat (bo qua nhom gop "other")
    for (int s = 0; s < dict.size(); ++s)
        if (dict.name(s) != "other" && (dict.name(topSrc) == "other" || srcWarn[s] > srcWarn[topSrc])) topSrc = s;
    int rare = -1;
    for (int l = 0; l < 4; ++l)
        if (lvlCnt[l] && (rare < 0 || lvlCnt[l] < lvlCnt[rare])) rare = l;
    std::mt19937_64 rng(2026);
    auto startAt = [&]() { return ts[rng() % N]; };  // bat dau tai mot ban ghi ngau nhien
    std::cout << "\nnguon_loc," << dict.name(topSrc) << "\nmuc_hiem," << logs::levelName(rare) << "\n";

    // ---------------------------------------------------------- B1: dem trong khoang (RAM)
    std::cout << "\n# dem_khoang,so_ban_ghi_tb,dem_tang_cuong_us,duyet_la_us\n";
    for (auto [nm, len, Q] : std::vector<std::tuple<const char*, int64_t, int>>{
             {"1_gio", 3600, 500}, {"1_ngay", 86400, 100}, {"7_ngay", 7 * 86400, 20}}) {
        std::vector<int64_t> st(Q);
        for (auto& s : st) s = startAt();
        uint64_t tot = 0;
        auto t0 = Clock::now();
        for (auto a : st) tot += T.countRange(a, a + len - 1);
        double c1 = ms(t0) * 1000 / Q;
        t0 = Clock::now();
        for (auto a : st) sink += T.countRangeScan(a, a + len - 1);
        double c2 = ms(t0) * 1000 / Q;
        std::cout << nm << "," << tot / Q << "," << c1 << "," << c2 << "\n";
    }

    // ---------------------------------------------------------- B2: liet ke co loc (tren dia)
    std::cout << "\n# liet_ke,so_khop_tb,cu_ban_ghi_doc,cu_trang,cu_ms,moi_ban_ghi_doc,moi_trang,moi_ms\n";
    struct LQ { std::string name; int src, minLevel, exact; int64_t len; int Q; };
    std::vector<LQ> lq = {
        {"khong_loc_1_phut", -1, 0, -1, 60, 200},
        {"muc_ge_WARN_moi_nguon_1_gio", -1, logs::WARN, -1, 3600, 100},
        {"muc_ge_WARN_moi_nguon_1_ngay", -1, logs::WARN, -1, 86400, 10},
        {"nguon_" + dict.name(topSrc) + "_ge_WARN_1_ngay", topSrc, logs::WARN, -1, 86400, 10},
        {std::string("chi_muc_") + logs::levelName(rare) + "_7_ngay", -1, rare, rare, 7 * 86400, 5},
    };
    for (auto& q : lq) {
        Cost A, B;
        bool same = true;
        for (int i = 0; i < q.Q; ++i) {
            int64_t a = startAt(), b = a + q.len - 1;
            uint64_t ma = 0;
            {
                DiskIndex d(P + ".idx");
                logs::RecordFile dat(P + ".dat", "rb");
                auto t0 = Clock::now();
                d.range(a, b, [&](Key, Val id) {
                    logs::Head r = dat.head(id);
                    bool ok = (q.exact >= 0 ? r.level == q.exact : r.level >= q.minLevel) &&
                              (q.src < 0 || r.src == q.src);
                    if (ok) { ++ma; sink += r.ts; }
                    return true;
                });
                A.t += ms(t0); A.dat += dat.reads; A.pages += d.pageReads; A.recs += ma;
            }
            {
                DiskIndex k(P + ".kidx");
                logs::RecordFile dat(P + ".dat", "rb");
                mix::Filter f; f.src = q.src; f.minLevel = q.minLevel;
                auto t0 = Clock::now();
                std::vector<mix::Hit> hits;
                if (q.exact >= 0) {  // dung mot muc: chi mot nhom moi nguon
                    for (int s = 0; s < dict.size(); ++s)
                        k.range(mix::pack(s, q.exact, a), mix::pack(s, q.exact, b),
                                [&](Key kk, Val id) { hits.push_back({mix::tsOf(kk), id, s, q.exact}); return true; });
                } else hits = mix::query(k, dict, f, a, b, SIZE_MAX);
                for (auto& h : hits) sink += dat.head(h.id).ts;
                B.t += ms(t0); B.dat += dat.reads; B.pages += k.pageReads; B.recs += hits.size();
                same = same && hits.size() == ma;
            }
        }
        std::cout << q.name << "," << A.recs / q.Q << "," << A.dat / q.Q << "," << A.pages / q.Q << "," << A.t / q.Q
                  << "," << B.dat / q.Q << "," << B.pages / q.Q << "," << B.t / q.Q << (same ? "" : ",KHAC_NHAU") << "\n";
    }

    // ---------------------------------------------------------- B3: dem theo khung / nhom (tren dia)
    std::cout << "\n# gom_nhom,so_o_khac_0,cu_ban_ghi_doc,cu_trang,cu_ms,moi_trang,moi_ms\n";
    {   // hourly_agg (Rally): so ban ghi moi gio tren TOAN BO khoang thoi gian
        std::map<int64_t, uint64_t> ga, gb;
        Cost A, B;
        int64_t a0 = lo - lo % 3600;
        {
            DiskIndex d(P + ".idx");
            auto t0 = Clock::now();
            d.range(lo, hi, [&](Key k, Val) { ++ga[k - (k - a0) % 3600]; return true; });
            A.t = ms(t0); A.pages = d.pageReads;
        }
        {
            DiskIndex d(P + ".idx");
            auto t0 = Clock::now();
            for (int64_t t = a0; t <= hi; t += 3600) {
                uint64_t c = d.countRange(t, t + 3599);
                if (c) gb[t] = c;
            }
            B.t = ms(t0); B.pages = d.pageReads;
        }
        std::cout << "dem_theo_gio_toan_bo(hourly_agg)," << gb.size() << ",0," << A.pages << "," << A.t << ","
                  << B.pages << "," << B.t << (ga == gb ? "" : ",KHAC_NHAU") << "\n";
    }
    {   // dem theo ngay x nguon x muc (>= WARN) tren toan bo khoang thoi gian
        std::map<std::tuple<int64_t, int, int>, uint64_t> ga;
        Cost A, B;
        int64_t a0 = lo - lo % 86400;
        {
            DiskIndex d(P + ".idx");
            logs::RecordFile dat(P + ".dat", "rb");
            auto t0 = Clock::now();
            d.range(lo, hi, [&](Key k, Val id) {
                logs::Head r = dat.head(id);
                if (r.level >= logs::WARN) ++ga[{k - (k - a0) % 86400, r.src, r.level}];
                return true;
            });
            A.t = ms(t0); A.pages = d.pageReads; A.dat = dat.reads;
        }
        DiskIndex k(P + ".kidx");
        auto t0 = Clock::now();
        auto g = mix::groupCount(k, dict, a0, hi, 86400, logs::WARN);
        B.t = ms(t0); B.pages = k.pageReads;
        bool same = g.size() == ga.size();
        for (auto& r : g) same = same && ga[{r.start, r.src, r.lvl}] == r.count;
        std::cout << "dem_ge_WARN_theo_ngay_x_nguon_x_muc," << g.size() << "," << A.dat << "," << A.pages << "," << A.t
                  << "," << B.pages << "," << B.t << (same ? "" : ",KHAC_NHAU") << "\n";
    }

    // ---------------------------------------------------------- B4: sap xep / phan trang (RAM)
    std::cout << "\n# phan_trang,us_kth,us_bo_qua_tuan_tu\n";
    {   // 50 su kien moi nhat truoc mot thoi diem (desc_sort_timestamp)
        const int Q = 500;
        auto t0 = Clock::now();
        for (int i = 0; i < Q; ++i) {
            int k = 0;
            T.rangeReverse(INT64_MIN, startAt(), [&](Key, Val v) { sink += v; return ++k < 50; });
        }
        std::cout << "50_moi_nhat_truoc_t(desc_sort)," << ms(t0) * 1000 / Q << ",\n";
    }
    for (uint64_t page : {10ULL, 1000ULL, 10000ULL}) {  // trang thu p (50 dong) tinh tu dau du lieu (search_after)
        uint64_t skip = (page - 1) * 50;
        if (skip + 50 > N) continue;
        const int Q = 100;
        auto t0 = Clock::now();
        for (int i = 0; i < Q; ++i) {
            Key k; Val v;
            for (int j = 0; j < 50; ++j) if (T.kth(skip + j, k, v)) sink += v;
        }
        double a = ms(t0) * 1000 / Q;
        int Q2 = page >= 1000 ? 10 : Q;
        t0 = Clock::now();
        for (int i = 0; i < Q2; ++i) {
            uint64_t c = 0;
            T.range(lo, hi, [&](Key, Val v) { if (c >= skip) sink += v; return ++c < skip + 50; });
        }
        std::cout << "trang_" << page << "," << a << "," << ms(t0) * 1000 / Q2 << "\n";
    }

    std::cout << "\n# tep_chi_muc_MB,idx," << mb(P + ".idx") << ",kidx," << mb(P + ".kidx") << ",dat," << mb(P + ".dat") << "\n";
    return 0;
}
