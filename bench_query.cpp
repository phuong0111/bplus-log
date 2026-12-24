// bench_query.cpp - So sanh truy van theo truong / tu / nguon / muc tren bo log thuc, chay truc tiep tren tep
//   bench_query <prefix> <bgl|hdfs|ssh|nasa>        (prefix da tao boi: logidx build ... bulk)
//
// Cach CU : chi muc thoi gian, doc MOI ban ghi trong khoang roi loc.
// Cach MOI: bo truy van tu chon chi muc; kem hai cach ep buoc (luon gop / luon kiem tra) de danh gia viec chon.
// Truy van co cua so 1 gio / 1 ngay: trung binh tren 20 cua so bat dau tai mot ban ghi ngau nhien.
// Thoi gian la trung vi cac lan chay, tep da nam trong bo dem cua he dieu hanh nhu nhau cho moi cach.
#include "sql.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <map>
#include <random>
#include <sys/stat.h>

using namespace bpt;
using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static volatile uint64_t sink = 0;
static double mb(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 ? st.st_size / 1048576.0 : -1; }
static double median(std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; }

// Chay f nhieu lan (it nhat 3, dung khi qua 0,6 giay), tra ve trung vi ms.
// Mot lan da qua 2 giay (20 cua so, moi cua so doc hang tram nghin ban ghi) thi mot lan la du.
template <class F>
static double timeIt(F f) {
    std::vector<double> v;
    auto t0 = Clock::now();
    while (v.empty() || (v.size() < 3 && ms(t0) < 2000) || (v.size() < 25 && ms(t0) < 600)) { auto t = Clock::now(); f(); v.push_back(ms(t)); }
    return median(v);
}

struct BQ { const char* cmd; int64_t len; std::string field; std::vector<std::string> conds; };  // len = 0: toan bo tep
static const int64_t H = 3600, D = 86400;

static const std::map<std::string, std::vector<BQ>> QUERIES = {
    {"hdfs", {
        {"find", 0, "", {"block=blk_3520557540227964233"}},
        {"find", 0, "", {"block=blk_8846*"}},
        {"find", H, "", {"ip=10.251.43.21"}},
        {"find", H, "", {"level>=WARN", "word=exception"}},
        {"find", D, "", {"ip=10.251.43.*", "level>=WARN"}},
        {"find", H, "", {"text=Got exception while serving"}},
        {"count", H, "", {"ip=10.250.*", "word=received"}},
        {"count", H, "", {"word=block"}},
        {"hist", 0, "", {"ip=10.251.43.21"}},
        {"top", 0, "ip", {"level>=WARN"}},
        {"top", 0, "block", {}},
        {"find", 0, "", {"block=*8846*"}},
        {"find", H, "", {"ip=*251.43.2*"}},
        {"count", D, "", {"word=*xcepti*"}},
        {"count", H, "", {"text=*Receiving blo*"}}}},
    {"bgl", {
        {"find", 0, "", {"node=R00-M1-ND*"}},
        {"find", D, "", {"label=KERNDTLB"}},
        {"find", D, "", {"node=R0*", "level>=CRITICAL"}},
        {"find", D, "", {"source=APP", "level>=CRITICAL", "word=socket"}},
        {"count", 0, "", {"label=KERN*"}},
        {"count", D, "", {"text=machine check interrupt"}},
        {"count", D, "", {"word=error"}},
        {"hist", 0, "", {"label=APPREAD"}},
        {"top", 0, "node", {"label=KERNDTLB"}},
        {"top", 0, "label", {}},
        {"find", 0, "", {"node=*M1-ND*"}},
        {"count", 0, "", {"label=*TLB*"}},
        {"count", D, "", {"word=*arity*"}},
        {"count", D, "", {"text=*ache parity err*"}}}},
    {"ssh", {
        {"find", 0, "", {"event=accepted"}},
        {"find", H, "", {"event=failed", "user=root"}},
        {"find", D, "", {"event=failed", "user=admin"}},
        {"find", D, "", {"ip=5.*", "word=password"}},
        {"count", D, "", {"text=POSSIBLE BREAK-IN ATTEMPT"}},
        {"count", D, "", {"word=preauth", "level>=ERROR"}},
        {"hist", 0, "", {"event=failed"}},
        {"top", 0, "ip", {"event=failed"}},
        {"top", 0, "user", {}},
        {"find", 0, "", {"ip=*62.140*"}},
        {"count", 0, "", {"user=*dmi*"}},
        {"count", D, "", {"word=*xceptio*"}},
        {"count", D, "", {"text=*entication fail*"}}}},
    {"nasa", {
        {"find", H, "", {"status=404"}},
        {"find", D, "", {"status=404", "source=shuttle"}},
        {"find", 0, "", {"host=h000492"}},
        {"find", D, "", {"url=/shuttle/missions/sts-70/*", "status=200"}},
        {"count", H, "", {"status=200"}},
        {"count", D, "", {"level>=WARN", "word=apollo"}},
        {"hist", 0, "", {"status=404"}},
        {"top", 0, "url", {"status=404"}},
        {"top", D, "host", {"source=shuttle"}},
        {"top", H, "url", {}},
        {"find", 0, "", {"url=*apollo-13*"}},
        {"count", D, "", {"url=*.mpg*", "status=200"}},
        {"count", D, "", {"word=*atellit*"}},
        {"count", H, "", {"text=*mission*"}}}},
};

int main(int argc, char** argv) {
    if (argc < 3 || !QUERIES.count(argv[2])) { std::cerr << "bench_query <prefix> <bgl|hdfs|ssh|nasa>\n"; return 2; }
    const std::string P = argv[1], NAME = argv[2];
    lq::DiskStore st(P);
    const uint32_t N = st.dat.size();
    std::mt19937_64 rng(2026);
    std::cout << "## " << NAME << ", " << N << " ban ghi, " << st.terms.size() << " term\n";
    std::cout << "\n# tep,MB\n";
    for (auto e : {".idx", ".kidx", ".tidx", ".sfx", ".terms", ".dat", ".msg"}) std::cout << e << "," << mb(P + e) << "\n";

    // ------------------------------------------------------------------ truy van
    struct Mode { const char* name; lq::Join join; };
    const Mode modes[] = {{"cu", lq::Join::TIME_ONLY}, {"moi", lq::Join::AUTO}, {"luon_gop", lq::Join::MERGE}, {"luon_kiem_tra", lq::Join::CHECK}};
    std::cout << "\n# truy_van,so_khop_tb";
    for (auto& m : modes) std::cout << "," << m.name << "_ban_ghi," << m.name << "_thong_diep," << m.name << "_trang_chi_muc," << m.name << "_trang_du_lieu," << m.name << "_ms";
    std::cout << ",cu/moi,cach_chon_o_cua_so_cuoi\n";
    int slower = 0, regret = 0;
    for (auto& q : QUERIES.at(NAME)) {
        std::string label = std::string(q.cmd) + (q.field.empty() ? "" : " " + q.field);
        for (auto& c : q.conds) label += " " + c;
        label += q.len == 0 ? " (toan bo)" : q.len == H ? " (1 gio)" : " (1 ngay)";
        auto cond = lq::parseQuery(q.conds, st.dict);
        std::vector<std::pair<int64_t, int64_t>> win;
        if (q.len == 0) win.push_back({0, tix::TIME_MAX});
        else for (int i = 0; i < 20; ++i) { int64_t a = st.dat.head((Val)(rng() % N)).ts; win.push_back({a, a + q.len - 1}); }
        auto run = [&](lq::Engine<lq::DiskStore>& e, int64_t a, int64_t b) -> uint64_t {
            uint64_t n = 0;
            if (q.cmd == std::string("find")) e.find(cond, a, b, SIZE_MAX, n);
            else if (q.cmd == std::string("count")) n = e.count(cond, a, b);
            else if (q.cmd == std::string("hist")) for (auto& x : e.hist(cond, a, b, H)) n += x.second;
            else n = e.top(q.field, 10, cond, a, b).distinct;  // so gia tri khac nhau; ca hai cach deu lay 10 ten dau
            return n;
        };
        std::vector<double> t;
        std::string line, plan;
        uint64_t match = 0;
        for (auto& m : modes) {
            // top theo cach cu: MOT luot doc, vua loc vua dem (khong de cach cu bi doc hai lan mot ban ghi)
            const bool oldTop = m.join == lq::Join::TIME_ONLY && q.cmd == std::string("top");
            lq::Engine<lq::DiskStore> e(st, m.join);
            auto one = [&](int64_t a, int64_t b) -> uint64_t {
                if (!oldTop) return run(e, a, b);
                std::unordered_map<uint32_t, uint64_t> c;
                std::vector<uint32_t> ts;
                auto sp = st.terms.prefix(q.field + "=");
                std::vector<uint32_t> need;
                for (auto& x : cond.conds) {
                    if (x.kind != lq::Cond::EXACT) throw std::runtime_error("cach cu cua top chi ho tro dieu kien truong=gia_tri");
                    need.push_back(st.terms.find(x.term));
                }
                st.byTime.range(a, b, [&](Key, Val id) {
                    logs::Head h = st.dat.head(id);
                    if (h.level < cond.minLevel || (cond.src >= 0 && h.src != cond.src)) return true;
                    st.dat.terms(h, ts);
                    for (auto x : need) if (std::find(ts.begin(), ts.end(), x) == ts.end()) return true;
                    for (auto x : ts) for (auto& s : sp) if (x >= s.lo && x < s.hi) ++c[x];
                    return true;
                });
                std::vector<std::pair<uint64_t, uint32_t>> v;
                for (auto& x : c) v.push_back({x.second, x.first});
                size_t k = std::min<size_t>(10, v.size());
                std::partial_sort(v.begin(), v.begin() + (long)k, v.end(), std::greater<>());
                for (size_t i = 0; i < k; ++i) sink += st.terms.name(v[i].second).size();
                return v.size();
            };
            uint64_t n = 0, p0 = st.indexPages(), r0 = st.dat.reads, m0 = st.dat.textReads, d0 = st.dat.pageReads();
            for (auto& w : win) n += one(w.first, w.second);
            const double k = (double)win.size();
            line += "," + std::to_string((uint64_t)((double)(st.dat.reads - r0) / k)) + "," + std::to_string((uint64_t)((double)(st.dat.textReads - m0) / k)) +
                    "," + std::to_string((uint64_t)((double)(st.indexPages() - p0) / k)) + "," + std::to_string((uint64_t)((double)(st.dat.pageReads() - d0) / k));
            double x = timeIt([&] { for (auto& w : win) sink += one(w.first, w.second); }) / k;
            t.push_back(x);
            line += "," + std::to_string(x);
            if (m.join == lq::Join::TIME_ONLY) match = n;
            else if (n != match) line += "(KHAC_NHAU)";
            if (m.join == lq::Join::AUTO) plan = e.plan;
        }
        std::replace(plan.begin(), plan.end(), ',', ' ');
        std::cout << label << "," << (double)match / (double)win.size() << line << "," << t[0] / t[1] << "," << plan << std::endl;
        slower += t[1] > t[0] * 1.05;
        regret += t[1] > std::min(t[2], t[3]) * 1.5;
    }
    std::cout << "so_truy_van_cach_moi_cham_hon_cach_cu," << slower << "\nso_truy_van_chon_cham_hon_1.5_lan_cach_tot_nhat," << regret << "\n";

    // ------------------------------------------------------------------ dem theo nhom: COUNT / SCAN / AUTO
    const int64_t lo = st.dat.head(0).ts, hi = st.dat.head(N - 1).ts;
    std::cout << "\n# gom_nhom_toan_bo_ge_INFO,so_o,moi_o_mot_countRange_trang,ms,quet_mot_lan_trang,ms,tu_chon_trang,ms\n";
    for (auto [nm, bucket] : std::vector<std::pair<const char*, int64_t>>{{"1_phut", 60}, {"1_gio", H}, {"1_ngay", D}}) {
        std::cout << nm;
        size_t cells = 0;
        std::string line;
        for (auto w : {mix::Way::COUNT, mix::Way::SCAN, mix::Way::AUTO}) {
            uint64_t p0 = st.byKey.pageReads;
            cells = mix::groupCount(st.byKey, st.dict, lo, hi, bucket, 0, w).size();
            line += "," + std::to_string(st.byKey.pageReads - p0);
            line += "," + std::to_string(timeIt([&] { sink += mix::groupCount(st.byKey, st.dict, lo, hi, bucket, 0, w).size(); }));
        }
        std::cout << "," << cells << line << std::endl;
    }

    // ------------------------------------------------------------------ tra tu dien, phan trang, sap xep, cap nhat
    {
        std::vector<std::string> names;
        for (int i = 0; i < 2000; ++i) names.push_back(st.terms.name((uint32_t)(rng() % st.terms.size())));
        uint64_t r0 = st.terms.reads();
        double x = timeIt([&] { r0 = st.terms.reads(); for (auto& s : names) sink += st.terms.find(s); });
        std::cout << "\n# tra_tu_dien_tren_dia,us,so_lan_doc\ntb_2000_term," << x * 1000 / 2000 << "," << (double)(st.terms.reads() - r0) / 2000 << "\n";
    }
    {   // 1000 truy van nho lien tiep (dem ban ghi cua mot gia tri truong), co va khong co bo dem trang
        const std::string f = NAME == "hdfs" ? "block" : NAME == "bgl" ? "node" : NAME == "ssh" ? "ip" : "host";
        const auto sp = st.terms.prefix(f + "=")[0];
        std::vector<std::string> v;
        for (int i = 0; i < 1000; ++i) v.push_back(st.terms.name(sp.lo + (uint32_t)(rng() % (sp.hi - sp.lo))));
        std::cout << "\n# 1000_lan_dem_" << f << "_bat_ky,us_moi_truy_van,trang_moi_truy_van,ty_le_lay_tu_bo_dem\n";
        for (uint32_t cache : {0u, 64u, PageFile::CACHE}) {
            lq::DiskStore d(P, cache);
            auto go = [&] { for (auto& s : v) sink += lq::Engine<lq::DiskStore>(d).count(lq::parseQuery({s}, d.dict), 0, tix::TIME_MAX); };
            const double x = timeIt(go);
            const uint64_t p0 = d.indexPages() + d.dictPages(), c0 = d.cacheHits();
            go();
            const double p = (double)(d.indexPages() + d.dictPages() - p0);
            std::cout << "bo_dem_" << cache << "_trang_moi_tep," << x << "," << p / 1000 << "," << (double)(d.cacheHits() - c0) / p << "\n";
        }
        const std::string text = "SELECT time, source FROM t WHERE time BETWEEN '2008-11-09' AND '2008-11-10' AND " + f + " = 'x' ORDER BY time DESC LIMIT 10";
        const double x = timeIt([&] { for (int i = 0; i < 1000; ++i) sink += sql::Parser(text).statement().items.size(); });
        std::cout << "\n# phan_tich_mot_cau_SQL_us," << x << "\n";
    }
    lq::RamStore ram(P);
    std::cout << "\n# trang_50_dong,kth_tung_dong_us,tim_mot_lan_roi_di_theo_la_us\n";
    for (uint64_t pg : {1ULL, 1000ULL, 10000ULL}) {
        uint64_t at = (pg - 1) * 50;
        if (at + 50 > N) continue;
        double a = timeIt([&] { for (int r = 0; r < 200; ++r) for (uint64_t i = 0; i < 50; ++i) { Key k = 0; Val v = 0; ram.byTime.kth(at + i, k, v); sink += v; } });
        double b = timeIt([&] { for (int r = 0; r < 200; ++r) { int n = 0; ram.byTime.scanFrom(at, [&](Key, Val v) { sink += v; return ++n < 50; }); } });
        std::cout << "trang_" << pg << "," << a * 1000 / 200 << "," << b * 1000 / 200 << "\n";
    }
    {
        std::vector<std::pair<Key, Val>> v;
        for (Val i = 0; i < N; ++i) v.push_back({st.dat.head(i).ts, i});
        const bool ordered = std::is_sorted(v.begin(), v.end(), [](auto& x, auto& y) { return x.first < y.first; });
        double s1 = 0, s2 = 0;
        std::vector<double> a, b;
        for (int i = 0; i < 5; ++i) {
            auto w = v;
            auto t0 = Clock::now();
            std::stable_sort(w.begin(), w.end(), [](auto& x, auto& y) { return x.first < y.first; });
            a.push_back(ms(t0));
            w = v;
            t0 = Clock::now();
            sortByKey(w);
            b.push_back(ms(t0));
        }
        s1 = median(a); s2 = median(b);
        std::cout << "\n# buoc_sap_xep_truoc_bulk_load,dau_vao_da_co_thu_tu,luon_sap_xep_ms,kiem_tra_truoc_ms\nthoi_gian," << (ordered ? "co" : "khong") << "," << s1 << "," << s2 << "\n";
    }
    {   // cap nhat trong RAM: chen lai khoa cua cac ban ghi co that vao tung bo cay, roi xoa 1% cu nhat
        const int K = 20000;
        std::vector<uint32_t> ts;
        std::vector<std::pair<Key, Val>> tk, kk, xk;
        for (int i = 0; i < K; ++i) {
            Val id = (Val)(rng() % N);
            logs::Head h = ram.dat.head(id);
            tk.push_back({h.ts, id}); kk.push_back({mix::pack(h.src, h.level, h.ts), id});
            ram.dat.terms(h, ts);
            for (auto x : ts) xk.push_back({tix::pack(x, h.ts), id});
            for (auto& w : tix::tokens(ram.dat.text(h))) {
                uint32_t x = tix::indexable(w) ? ram.terms.find("word=" + w) : tix::NONE;
                if (x != tix::NONE && !ram.terms.common(x)) xk.push_back({tix::pack(x, h.ts), id});
            }
        }
        BPlusTree extra(128);
        extra.load(P + ".tidx");
        auto ins = [&](BPlusTree& t, auto& v) { auto t0 = Clock::now(); for (auto& x : v) t.insert(x.first, x.second); return ms(t0) * 1000 / K; };
        double x = ins(extra, xk);
        int64_t cut = 0; Key k = 0; Val v = 0;
        ram.byTime.kth(N / 100, k, v); cut = k;
        uint64_t olds = ram.byTime.countRange(INT64_MIN, cut - 1);
        auto t0 = Clock::now();
        ram.purgeBefore(cut);
        double p = ms(t0);
        lq::RamStore ram2(P);
        t0 = Clock::now();
        static_cast<mix::LogIndex&>(ram2).purgeBefore(cut);
        double pOld = ms(t0);
        double a = ins(ram.byTime, tk) + ins(ram.byKey, kk);
        // Ban ghi mang gia tri truong MOI: them term, nay them ca cac hau to cua no
        std::vector<std::pair<uint32_t, std::string>> fresh;
        t0 = Clock::now();
        for (int i = 0; i < K; ++i) { std::string n = "block=blk_" + std::to_string((int64_t)(rng() | 1ULL << 62)); fresh.push_back({ram.terms.add(n), n}); }
        const double t1 = ms(t0) * 1000 / K;
        t0 = Clock::now();
        for (auto& e : fresh) for (Key s : sfx::keysOfTerm(e.second)) ram.bySfx.insert(s, e.first);
        std::cout << "\n# them_mot_gia_tri_truong_moi_us,chi_tu_dien," << t1 << ",them_cay_hau_to," << t1 + ms(t0) * 1000 / K << "\n";
        std::cout << "\n# cap_nhat_trong_RAM,hai_cay_cu,them_cay_term\nchen_us_moi_ban_ghi," << a << "," << a + x
                  << "\nxoa_1pct_cu_nhat_ms(" << olds << " ban ghi)," << pOld << "," << p << "\n";
    }
    return 0;
}
