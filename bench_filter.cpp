// bench_filter.cpp - So sanh truy van co loc nguon / muc do:
//   (A) cach cu : chi muc thoi gian (.idx) + doc tung ban ghi tu .dat roi loc
//   (B) cach moi: chi muc khoa ghep (.kidx), chi doc ban ghi khop
// Ca hai deu chay TRUC TIEP tren tep (DiskIndex), dem so trang chi muc va so ban ghi doc tu .dat.
//   bench_filter <prefix>      (prefix da duoc tao boi: logidx build logs.txt <prefix> 128 bulk)
#include "bptree.hpp"
#include "logstore.hpp"
#include "multiindex.hpp"
#include <chrono>
#include <cstring>
#include <iostream>
#include <map>
#include <random>
#include <sys/stat.h>

using namespace bpt;
using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static volatile uint64_t sink = 0;
static double mb(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 ? st.st_size / 1048576.0 : -1; }

struct Cost { double recs = 0, pages = 0, dat = 0, t = 0; };

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "bench_filter <prefix>\n"; return 2; }
    std::string P = argv[1];
    mix::SourceDict dict;
    dict.load(P + ".src");
    const int SSHD = dict.find("sshd");
    int64_t lo, hi;
    logs::parseTime("2026-11-01 00:00:00", lo);
    logs::parseTime("2026-11-07 23:59:59", hi);
    std::mt19937_64 rng(11);
    auto start = [&](int64_t len) { return lo + (int64_t)(rng() % (uint64_t)(hi - lo - len + 1)); };

    std::cout << "## Kich thuoc tep chi muc (MB)\nidx_thoi_gian," << mb(P + ".idx") << "\nidx_khoa_ghep," << mb(P + ".kidx") << "\n";

    // ---------------- truy van liet ke co loc
    struct LQ { const char* name; int src; int minLevel; int64_t len; };
    std::vector<LQ> lq = {
        {"sshd_ERROR+_1_gio", SSHD, logs::ERROR, 3600},
        {"moi_nguon_ERROR+_1_gio", -1, logs::ERROR, 3600},
        {"moi_nguon_CRITICAL_1_ngay", -1, logs::CRITICAL, 86400},
        {"sshd_ERROR+_1_ngay", SSHD, logs::ERROR, 86400},
        {"khong_loc_1_phut", -1, logs::INFO, 60},
    };
    std::cout << "\n## Liet ke moi su kien khop (trung binh 50 cua so ngau nhien)\n";
    std::cout << "truy_van,so_khop,A_ban_ghi_doc,A_trang_idx,A_ms,B_ban_ghi_doc,B_trang_idx,B_ms\n";
    for (auto& q : lq) {
        const int Q = 50;
        Cost A, B;
        for (int i = 0; i < Q; ++i) {
            int64_t a = start(q.len), b = a + q.len - 1;
            {   // (A) chi muc thoi gian + loc sau
                DiskIndex d(P + ".idx");
                logs::RecordFile dat(P + ".dat", "rb");
                auto t0 = Clock::now();
                uint64_t match = 0;
                d.range(a, b, [&](Key, Val id) {
                    logs::Head r = dat.head(id);
                    if (r.level >= q.minLevel && (q.src < 0 || r.src == q.src)) { ++match; sink += r.ts; }
                    return true;
                });
                A.t += ms(t0); A.recs += match; A.pages += d.pageReads; A.dat += dat.reads;
            }
            {   // (B) chi muc khoa ghep
                DiskIndex k(P + ".kidx");
                logs::RecordFile dat(P + ".dat", "rb");
                mix::Filter f; f.src = q.src; f.minLevel = q.minLevel;
                auto t0 = Clock::now();
                auto hits = mix::query(k, dict, f, a, b, SIZE_MAX);
                for (auto& h : hits) sink += dat.head(h.id).ts;
                B.t += ms(t0); B.recs += hits.size(); B.pages += k.pageReads; B.dat += dat.reads;
            }
        }
        std::cout << q.name << "," << A.recs / Q << "," << A.dat / Q << "," << A.pages / Q << "," << A.t / Q << ","
                  << B.dat / Q << "," << B.pages / Q << "," << B.t / Q << "\n";
        if ((uint64_t)A.recs != (uint64_t)B.recs) std::cout << "  !! so khop khac nhau: " << A.recs << " vs " << B.recs << "\n";
    }

    // ---------------- dem / gom nhom
    std::cout << "\n## Dem va gom nhom (khong can noi dung ban ghi)\n";
    std::cout << "truy_van,so_nhom,A_ban_ghi_doc,A_trang_idx,A_ms,B_ban_ghi_doc,B_trang_idx,B_ms\n";
    struct GQ { const char* name; int64_t len, bucket; int minLevel; int Q; };
    std::vector<GQ> gq = {
        {"dem_ERROR+_theo_nguon_1_gio", 3600, 0, logs::ERROR, 50},
        {"dem_ERROR+_theo_nguon_1_ngay", 86400, 0, logs::ERROR, 20},
        {"bieu_do_ERROR+_theo_gio_x_nguon_7_ngay", 7 * 86400, 3600, logs::ERROR, 3},
    };
    for (auto& q : gq) {
        Cost A, B;
        double groups = 0;
        for (int i = 0; i < q.Q; ++i) {
            int64_t a = q.len == 7 * 86400 ? lo : start(q.len), b = a + q.len - 1;
            int64_t bucket = q.bucket > 0 ? q.bucket : q.len;
            std::map<std::tuple<int64_t, int, int>, uint64_t> ga;
            {   // (A) duyet chi muc thoi gian, doc tung ban ghi de biet nguon / muc
                DiskIndex d(P + ".idx");
                logs::RecordFile dat(P + ".dat", "rb");
                auto t0 = Clock::now();
                d.range(a, b, [&](Key k, Val id) {
                    logs::Head r = dat.head(id);
                    if (r.level >= q.minLevel) ++ga[{a + (k - a) / bucket * bucket, r.src, r.level}];
                    return true;
                });
                A.t += ms(t0); A.pages += d.pageReads; A.dat += dat.reads;
            }
            {   // (B) moi o = mot countRange tren chi muc khoa ghep
                DiskIndex k(P + ".kidx");
                auto t0 = Clock::now();
                auto rows = mix::groupCount(k, dict, a, b, bucket, q.minLevel);
                B.t += ms(t0); B.pages += k.pageReads;
                groups += rows.size();
                bool same = rows.size() == ga.size();
                for (auto& r : rows) same = same && ga[{r.start, r.src, r.lvl}] == r.count;
                if (!same) std::cout << "  !! ket qua gom nhom khac nhau\n";
            }
        }
        std::cout << q.name << "," << groups / q.Q << "," << A.dat / q.Q << "," << A.pages / q.Q << "," << A.t / q.Q << ","
                  << 0 << "," << B.pages / q.Q << "," << B.t / q.Q << "\n";
    }
    return 0;
}
