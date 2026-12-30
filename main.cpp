// main.cpp - logidx: chuong trinh luu tru va tra cuu log theo thoi gian bang cay B+
//
//   logidx gen   <N> <out.log> [so_ngay=7] [seed=1]      sinh log gia lap
//   logidx build <in.log> <prefix> [t=64] [bulk|insert] tao bon chi muc, tu dien va tep ban ghi
//   logidx count <prefix> <tu> <den> [dieu_kien...]     dem su kien, doc truc tiep tren dia
//   logidx find  <prefix> <tu> <den> [dieu_kien...] [gioi_han=20]      liet ke su kien khop
//   logidx hist  <prefix> <tu> <den> <o_phut> [dieu_kien...]           dem theo khung thoi gian
//   logidx top   <prefix> <tu> <den> <truong> <n> [dieu_kien...]       n gia tri nhieu nhat cua mot truong
//   logidx range <prefix> <tu> <den> [gioi_han=20] [muc] [nguon]
//                                     liet ke theo chi muc thoi gian, loc nguon/muc SAU khi doc (cach cu)
//   logidx query <prefix> <tu> <den> [nguon|*] [muc|*] [gioi_han=20]
//                                     liet ke + dem bang chi muc khoa ghep (nguon, muc, thoi gian)
//   logidx group <prefix> <tu> <den> [o_phut=0] [muc|*]  dem theo nguon x muc (x khung thoi gian)
//   logidx shell <prefix>                               che do tuong tac (nap chi muc vao RAM)
//   logidx sql   <thu_muc> ["cau lenh; ..."]            bang va SQL, xem sql.hpp; khong co cau lenh thi go tung cau
//   logidx sql   <thu_muc> --json                      doc cau lenh tu stdin, tra loi bang JSON (cho tools/gui.py)
//   logidx demo                                         vi du nho bac t = 2, in cay tung buoc
//
// Dieu kien (noi bang AND):  source=sshd   level>=WARN   word=exception   text="Received disconnect from"
//                            level=ERROR   truong=gia_tri (block=blk_123, ip=..., status=404...)   truong=tien_to* (node=R00-M1*)
//                            truong=*chuoi con* (ip=*62.140*)   word=*xcepti*   text="*chuoi con bat ky cua thong diep*"
//
// Thoi gian: "YYYY-MM-DD HH:MM:SS" hoac "YYYY-MM-DDTHH:MM:SS" (UTC)
#include "bptree.hpp"
#include "logquery.hpp"
#include "logstore.hpp"
#include "multiindex.hpp"
#include "sql.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>

using namespace bpt;
using namespace logs;
using Clock = std::chrono::steady_clock;

static double msSince(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

static int64_t needTime(const std::string& s) {
    int64_t t;
    if (!parseTime(s, t)) throw std::runtime_error("thoi gian khong hop le: " + s);
    return t;
}

// ------------------------------------------------------------------ gen
// Log co tinh "thuc te": nhieu hon vao gio hanh chinh, thinh thoang co dot tan cong
// do mat khau SSH (hang nghin dong trong vai phut), ~1% dong den tre (lech thu tu).
static int cmdGen(long n, const std::string& out, int days, unsigned seed) {
    std::mt19937 rng(seed);
    const int64_t start = needTime("2026-11-01 00:00:00"), span = (int64_t)days * 86400;
    // (muc do, nguon, thong diep) - moi nguon co thong diep phu hop
    const char* info[][2] = {{"nginx", "GET /api/v1/orders 200"}, {"sshd", "session opened for user deploy"},
                             {"cron", "job backup finished"}, {"postgres", "checkpoint complete"},
                             {"app", "POST /login 200"}, {"kernel", "eth0 link up"}};
    const char* warn[][2] = {{"postgres", "slow query 1834 ms"}, {"kernel", "disk usage 85%"},
                             {"nginx", "retrying upstream"}, {"app", "certificate expires in 14 days"}};
    const char* err[][2] = {{"nginx", "upstream timed out"}, {"sshd", "Failed password for invalid user admin"},
                            {"kernel", "out of memory: kill process"}, {"app", "connection refused by postgres"}};
    std::vector<std::pair<int64_t, std::string>> rows;
    rows.reserve(n);
    std::uniform_real_distribution<double> U(0, 1);
    long bursts = std::max(1L, n / 50000);
    for (long b = 0; b < bursts && (long)rows.size() < n; ++b) {  // dot tan cong brute-force
        int64_t t0 = start + (int64_t)(U(rng) * (span - 600));
        int len = 300 + rng() % 300;
        long cnt = std::min<long>(n / 20 / bursts + 1, n - (long)rows.size());
        char ip[32];
        std::snprintf(ip, sizeof ip, "203.0.113.%u", (unsigned)(rng() % 250));
        for (long i = 0; i < cnt; ++i)
            rows.push_back({t0 + (int64_t)(U(rng) * len),
                            std::string("ERROR sshd Failed password for root from ") + ip + " port " + std::to_string(40000 + rng() % 20000)});
    }
    while ((long)rows.size() < n) {
        int64_t t = start + (int64_t)(U(rng) * span);
        int hour = (int)((t % 86400) / 3600);
        if ((hour < 7 || hour > 20) && U(rng) < 0.6) continue;  // ban dem it log hon
        double p = U(rng);
        std::string line;
        auto pick = [&](const char* lv, const char* const* e) { return std::string(lv) + " " + e[0] + " " + e[1]; };
        if (p < 0.80) line = pick("INFO", info[rng() % 6]);
        else if (p < 0.95) line = pick("WARN", warn[rng() % 4]);
        else if (p < 0.995) line = pick("ERROR", err[rng() % 4]);
        else line = "CRITICAL postgres database system is shut down";
        rows.push_back({t, line});
    }
    std::stable_sort(rows.begin(), rows.end(), [](auto& a, auto& b) { return a.first < b.first; });
    for (size_t i = 1; i + 1 < rows.size(); ++i)  // ~1% dong ghi tre -> tep khong hoan toan co thu tu
        if (U(rng) < 0.01) std::swap(rows[i], rows[std::min(rows.size() - 1, i + 1 + rng() % 50)]);
    std::ofstream f(out);
    for (auto& r : rows) f << formatTime(r.first) << " " << r.second << "\n";
    std::cout << "Da sinh " << rows.size() << " dong log vao " << out << "\n";
    return 0;
}

// ---------------------------------------------------------------- build
static void printStats(const BPlusTree& t) {
    Stats s = t.stats();
    std::cout << "  Ban ghi: " << s.records << " | khoa phan biet: " << s.distinctKeys << " | chieu cao: " << s.height
              << "\n  Nut trong: " << s.internalNodes << " | la: " << s.leaves
              << " | do lap day la: " << (int)(s.leafFill * 1000) / 10.0 << "%"
              << " | bo nho ~" << s.memoryBytes / 1024 << " KB\n";
}

static int cmdBuild(const std::string& in, const std::string& prefix, int t, bool bulk) {
    if (t < 2 || t > BPlusTree::MAX_DEGREE)  // bao ngay, khong doi xay xong moi loi
        throw std::runtime_error("bac t phai tu 2 den " + std::to_string(BPlusTree::MAX_DEGREE) + " (moi nut co t-1 den 2t-1 khoa, vua mot trang 4 KB)");
    std::ifstream f(in);
    if (!f) throw std::runtime_error("khong mo duoc " + in);
    lq::Built r(t);
    lq::buildIndex(f, prefix, bulk, r);
    std::cout << "Chi muc thoi gian (" << (bulk ? "bulk-load" : "chen tung ban ghi") << ", bac t = " << t << ") trong "
              << r.msTime << " ms, bo qua " << r.bad << " dong loi\n";
    printStats(r.byTime);
    std::cout << "Chi muc khoa ghep (nguon, muc, thoi gian) trong " << r.msKey << " ms, " << r.sources << " nguon\n";
    printStats(r.byKey);
    std::cout << "Chi muc tu khoa (term, thoi gian) trong " << r.msTerm << " ms, " << r.terms << " term, trong do "
              << r.commonWords << " tu pho bien khong lap chi muc\n";
    printStats(r.byTerm);
    std::cout << "Chi muc hau to cua cac term trong " << r.msSfx << " ms\n";
    printStats(r.bySfx);
    std::cout << "  Tep: " << prefix << ".idx/.kidx/.tidx/.sfx (chi muc), .src/.terms (tu dien), .dat/.msg (ban ghi)\n";
    return 0;
}

// --------------------------------------------------------- count / range
static int cmdCount(const std::string& prefix, int64_t a, int64_t b) {
    DiskIndex d(prefix + ".idx");
    auto t0 = Clock::now();
    uint64_t c = d.countRange(a, b);
    std::cout << c << " su kien tu " << formatTime(a) << " den " << formatTime(b) << " ("
              << d.pageReads << " trang doc, " << msSince(t0) << " ms)\n";
    return 0;
}

// Cach cu: duyet chi muc thoi gian, doc TUNG ban ghi tu .dat roi moi loc nguon / muc do
static int cmdRange(const std::string& prefix, int64_t a, int64_t b, long limit, int level, const std::string& source) {
    DiskIndex d(prefix + ".idx");
    RecordFile dat(prefix + ".dat", "rb");
    mix::SourceDict dict;
    dict.load(prefix + ".src");
    const int src = source.empty() ? -1 : dict.find(source);
    long shown = 0;
    d.range(a, b, [&](Key, Val id) {
        Head r = dat.head(id);
        if (level >= 0 && r.level < level) return true;             // loc theo muc do toi thieu
        if (!source.empty() && r.src != src) return true;            // loc theo nguon
        LogRecord rec;
        rec.ts = r.ts; rec.level = r.level; rec.msg = dat.text(r);
        std::cout << toLine(rec, dict.name(r.src)) << "\n";
        return ++shown < limit;
    });
    std::cout << "-- " << shown << " dong; " << d.pageReads << " trang chi muc, " << dat.reads << " ban ghi doc tu .dat\n";
    return 0;
}

static mix::Filter makeFilter(const mix::SourceDict& dict, const std::string& src, const std::string& lvl) {
    mix::Filter f;
    if (!src.empty() && src != "*") {
        f.src = dict.find(src);
        if (f.src < 0) throw std::runtime_error("khong co nguon: " + src);
    }
    if (!lvl.empty() && lvl != "*") {
        f.minLevel = levelFrom(lvl);
        if (f.minLevel < 0) throw std::runtime_error("muc do khong hop le: " + lvl);
    }
    return f;
}

// Cach moi: chi muc khoa ghep, chi doc tu .dat nhung ban ghi khop
static int cmdQuery(const std::string& prefix, int64_t a, int64_t b, const std::string& src, const std::string& lvl,
                    long limit) {
    mix::SourceDict dict;
    dict.load(prefix + ".src");
    mix::Filter f = makeFilter(dict, src, lvl);
    DiskIndex k(prefix + ".kidx");
    RecordFile dat(prefix + ".dat", "rb");
    auto t0 = Clock::now();
    uint64_t total = mix::count(k, dict, f, a, b);
    uint64_t countPages = k.pageReads;
    auto hits = mix::query(k, dict, f, a, b, (size_t)limit);
    for (auto& h : hits) std::cout << toLine(dat.read(h.id), dict.name(h.src)) << "\n";
    std::cout << "-- " << hits.size() << "/" << total << " su kien khop; dem: " << countPages << " trang; tong "
              << k.pageReads << " trang chi muc, " << dat.reads << " ban ghi doc tu .dat (" << msSince(t0) << " ms)\n";
    return 0;
}

// Dem theo nhom nguon x muc do (x khung thoi gian), khong doc .dat
static int cmdGroup(const std::string& prefix, int64_t a, int64_t b, long bucketMin, const std::string& lvl) {
    mix::SourceDict dict;
    dict.load(prefix + ".src");
    mix::Filter f = makeFilter(dict, "", lvl);
    DiskIndex k(prefix + ".kidx");
    auto t0 = Clock::now();
    auto rows = mix::groupCount(k, dict, a, b, bucketMin * 60, f.minLevel);
    double ms = msSince(t0);
    std::sort(rows.begin(), rows.end(), [](auto& x, auto& y) {
        return x.start != y.start ? x.start < y.start : x.count > y.count;
    });
    for (auto& r : rows) {
        if (bucketMin > 0) std::cout << formatTime(r.start) << "  ";
        std::printf("%-10s %-9s %llu\n", dict.name(r.src).c_str(), levelName(r.lvl), (unsigned long long)r.count);
    }
    std::cout << "-- " << rows.size() << " nhom khac 0; " << k.pageReads << " trang chi muc, 0 ban ghi doc tu .dat ("
              << ms << " ms)\n";
    return 0;
}

// --------------------------------------------- count / find / hist / top co dieu kien
// Dung chung cho lenh tren tep (DiskStore) va che do shell (RamStore).
// args = <tu> <den> [tham so rieng cua lenh] [dieu_kien...]
static bool isNumber(const std::string& s) {
    return !s.empty() && s.size() < 10 && s.find_first_not_of("0123456789") == std::string::npos;
}

template <class Store>
static void runQuery(Store& st, const std::string& cmd, std::vector<std::string> args) {
    size_t fixed = cmd == "hist" ? 3 : cmd == "top" ? 4 : 2;
    if (args.size() < fixed) throw std::runtime_error("thieu tham so cho lenh " + cmd);
    int64_t a = needTime(args[0]), b = needTime(args[1]);
    long n = 20;
    std::string field;
    if (cmd == "hist" || cmd == "top") {
        const std::string& s = args[fixed - 1];
        if (!isNumber(s) || std::stol(s) == 0) throw std::runtime_error("can mot so nguyen duong, khong phai: " + s);
        n = std::stol(s);
        if (cmd == "top") field = args[2];
    } else if (cmd == "find" && args.size() > fixed && isNumber(args.back())) {
        n = std::stol(args.back());
        args.pop_back();
    }
    lq::Query q = lq::parseQuery({args.begin() + (long)fixed, args.end()}, st.dict);
    lq::Engine<Store> e(st);
    uint64_t p0 = st.indexPages(), d0 = st.dictPages(), c0 = st.cacheHits(), r0 = st.dat.reads, m0 = st.dat.textReads;
    auto t0 = Clock::now();
    std::string res;
    if (cmd == "count") {
        res = std::to_string(e.count(q, a, b)) + " su kien khop";
    } else if (cmd == "find") {
        uint64_t total = 0;
        auto hits = e.find(q, a, b, (size_t)n, total);
        std::vector<uint32_t> ts;
        for (auto& h : hits) {
            Head r = st.dat.head(h.id);
            LogRecord rec;
            rec.ts = r.ts; rec.level = r.level; rec.msg = st.dat.text(r);
            std::cout << toLine(rec, st.dict.name(r.src));
            st.dat.terms(r, ts);
            for (auto x : ts) {  // truong khong nam trong thong diep (vd node, label) thi in them
                std::string f = st.terms.name(x);
                if (rec.msg.find(f.substr(f.find('=') + 1)) == std::string::npos) std::cout << "  [" << f << "]";
            }
            std::cout << "\n";
        }
        res = std::to_string(hits.size()) + "/" + std::to_string(total) + " su kien khop";
    } else if (cmd == "hist") {
        auto rows = e.hist(q, a, b, (int64_t)n * 60);
        uint64_t total = 0;
        for (auto& r : rows) { std::cout << formatTime(r.first) << "  " << r.second << "\n"; total += r.second; }
        res = std::to_string(rows.size()) + " khung khac 0, " + std::to_string(total) + " su kien khop";
    } else {
        auto t = e.top(field, (size_t)n, q, a, b);
        for (auto& r : t.rows) std::cout << r.second << "\t" << r.first << "\n";
        res = std::to_string(t.rows.size()) + "/" + std::to_string(t.distinct) + " gia tri khac nhau cua " + field;
    }
    double ms = msSince(t0);
    std::cout << "-- " << res << "\n-- " << e.plan << "\n-- " << st.indexPages() - p0 << " trang chi muc, "
              << st.dictPages() - d0 << " trang tu dien (" << st.cacheHits() - c0 << " trang lay tu bo dem), "
              << st.dat.reads - r0 << " ban ghi, " << st.dat.textReads - m0 << " thong diep doc tu tep (" << ms << " ms)\n";
}

// Tach tham so trong shell; phan nam trong dau nhay kep giu nguyen dau cach: text="a b c"
static std::vector<std::string> splitArgs(const std::string& line) {
    std::vector<std::string> v;
    std::string cur;
    bool quote = false, any = false;
    for (char c : line) {
        if (c == '"') { quote = !quote; any = true; }
        else if (!quote && (c == ' ' || c == '\t')) { if (any) v.push_back(cur); cur.clear(); any = false; }
        else { cur += c; any = true; }
    }
    if (quote) throw std::runtime_error("thieu dau nhay kep dong");
    if (any) v.push_back(cur);
    return v;
}

// ---------------------------------------------------------------- shell
static int cmdShell(const std::string& prefix) {
    lq::RamStore ix(prefix);
    BPlusTree& t = ix.byTime;
    RecordFile& dat = ix.dat;
    auto show = [&](Val id) { LogRecord r = dat.read(id); std::cout << toLine(r, ix.dict.name(r.src)) << "\n"; };
    std::cout << "Da nap chi muc vao RAM.\n";
    printStats(t);
    std::cout << "Lenh: count A B | range A B [n] | page A B so_trang co_trang | last n [B]\n"
                 "      q A B [nguon|*] [muc|*] [n] | group A B [o_phut] [muc|*]\n"
                 "      count|find A B [dieu_kien...] | hist A B o_phut [dieu_kien...] | top A B truong n [dieu_kien...]\n"
                 "      add <dong log> | purge B | stats | save | quit   (thoi gian dang 2026-11-03T10:00:00)\n";
    std::string line;
    while (std::cout << "> " && std::getline(std::cin, line)) {
        std::istringstream ss(line);
        std::string cmd, x, y;
        ss >> cmd;
        try {
            if (cmd == "quit" || cmd == "exit") break;
            std::vector<std::string> args;
            if (cmd == "count" || cmd == "find" || cmd == "hist" || cmd == "top") {
                std::string rest;
                std::getline(ss, rest);
                args = splitArgs(rest);
            }
            if (cmd == "find" || cmd == "hist" || cmd == "top" || (cmd == "count" && args.size() > 2)) {
                runQuery(ix, cmd, args);
            } else if (cmd == "count") {
                if (args.size() < 2) throw std::runtime_error("thieu tham so cho lenh count");
                std::cout << t.countRange(needTime(args[0]), needTime(args[1])) << " su kien\n";
            } else if (cmd == "range") {
                long n = 20;
                ss >> x >> y >> n;
                long k = 0;
                t.range(needTime(x), needTime(y), [&](Key, Val id) { show(id); return ++k < n; });
            } else if (cmd == "page") {  // phan trang: nhay thang den ban ghi thu (p-1)*sz trong khoang
                long p = 1, sz = 10;
                ss >> x >> y >> p >> sz;
                int64_t a = needTime(x), b = needTime(y);
                uint64_t total = t.countRange(a, b), first = t.rankLess(a) + (uint64_t)(p - 1) * sz;
                std::cout << "Trang " << p << "/" << (total + sz - 1) / sz << " (" << total << " su kien)\n";
                uint64_t left = total > first - t.rankLess(a) ? std::min<uint64_t>(sz, total - (first - t.rankLess(a))) : 0;
                if (left) t.scanFrom(first, [&](Key, Val id) { show(id); return --left > 0; });  // tim dong dau mot lan
            } else if (cmd == "last") {
                long n = 10;
                ss >> n >> x;
                int64_t b = x.empty() ? INT64_MAX : needTime(x);
                long k = 0;
                t.rangeReverse(INT64_MIN, b, [&](Key, Val id) { show(id); return ++k < n; });
            } else if (cmd == "q") {  // loc theo nguon / muc do bang chi muc khoa ghep
                std::string src, lvl;
                long n = 20;
                ss >> x >> y >> src >> lvl >> n;
                int64_t a = needTime(x), b = needTime(y);
                mix::Filter f = makeFilter(ix.dict, src, lvl);
                auto hits = mix::query(ix.byKey, ix.dict, f, a, b, (size_t)n);
                for (auto& h : hits) show(h.id);
                std::cout << "-- " << hits.size() << "/" << mix::count(ix.byKey, ix.dict, f, a, b) << " su kien khop\n";
            } else if (cmd == "group") {
                std::string lvl;
                long bm = 0;
                ss >> x >> y >> bm >> lvl;
                mix::Filter f = makeFilter(ix.dict, "", lvl);
                auto rows = mix::groupCount(ix.byKey, ix.dict, needTime(x), needTime(y), bm * 60, f.minLevel);
                std::sort(rows.begin(), rows.end(), [](auto& p, auto& q) {
                    return p.start != q.start ? p.start < q.start : p.count > q.count;
                });
                for (auto& r : rows) {
                    if (bm > 0) std::cout << formatTime(r.start) << "  ";
                    std::printf("%-10s %-9s %llu\n", ix.dict.name(r.src).c_str(), levelName(r.lvl), (unsigned long long)r.count);
                }
            } else if (cmd == "add") {
                std::string rest;
                std::getline(ss >> std::ws, rest);
                ix.add(rest);  // ghi vao tep ban ghi va cap nhat moi cay
                std::cout << "Da them, tong " << t.size() << " ban ghi\n";
            } else if (cmd == "purge") {
                ss >> x;
                uint64_t r = ix.purgeBefore(needTime(x));
                std::cout << "Da xoa " << r << " ban ghi cu hon " << x << "\n";
            } else if (cmd == "stats") { printStats(t); printStats(ix.byKey); printStats(ix.byTerm); printStats(ix.bySfx); }
            else if (cmd == "save") { ix.save(prefix); std::cout << "Da luu " << prefix << ".idx/.kidx/.tidx/.sfx/.src/.terms\n"; }
            else if (!cmd.empty()) std::cout << "Lenh khong ro\n";
        } catch (std::exception& e) { std::cout << "Loi: " << e.what() << "\n"; }
    }
    return 0;
}

// ------------------------------------------------------------------ sql
static int cmdSql(const std::string& dir, const std::string* script) {
    sql::Database db(dir);
    sql::Printer out(std::cout);
    auto run = [&](const std::string& text) {
        auto t0 = Clock::now();
        try { db.exec(text, out); } catch (...) { out.finish(); throw; }
        double ms = msSince(t0);
        long n = out.finish();
        if (n >= 0) std::cout << "-- " << n << " dong (" << ms << " ms)\n";
    };
    auto blank = [](const std::string& s) { return s.find_first_not_of(" \t\r\n;") == std::string::npos; };
    std::string buf = script ? *script : "", line;
    bool more = !script;
    if (more) std::cout << "Moi cau lenh ket thuc bang dau ;  Vi du: SHOW TABLES;  DESCRIBE ten_bang;  Thoat: exit\n";
    auto warn = [&] {
        if (!db.unsaved().empty()) std::cout << "Canh bao: thay doi cua bang " << db.unsaved() << " chua duoc luu (lenh SAVE)\n";
    };
    while (more || !blank(buf)) {
        size_t e = sql::endOf(buf);
        if (e == std::string::npos && more) {  // cau lenh chua xong: doc them dong
            if (blank(buf)) buf.clear();
            std::cout << (buf.empty() ? "sql> " : sql::inString(buf) ? "  '> " : "...> ") << std::flush;
            if (!std::getline(std::cin, line)) { more = false; continue; }
            if (buf.empty() && (line == "exit" || line == "quit" || line == "exit;" || line == "quit;")) break;
            buf += line + "\n";
            continue;
        }
        std::string text = buf.substr(0, e);
        buf = e == std::string::npos ? "" : buf.substr(e + 1);
        if (blank(text)) continue;
        try { run(text); }
        catch (std::exception& x) {
            if (script) { warn(); throw; }  // chay ca loat: dung o cau lenh sai dau tien
            std::cout << "Loi: " << x.what() << "\n";
        }
    }
    warn();
    return 0;
}

// Che do cho chuong trinh khac dieu khien: doc cau lenh tu stdin, moi dau ';' tra loi dung mot dong JSON
static int cmdSqlJson(const std::string& dir) {
    sql::Database db(dir);
    sql::JsonWriter out;
    std::string buf, line;
    while (std::getline(std::cin, line)) {
        buf += line + "\n";
        for (size_t e; (e = sql::endOf(buf)) != std::string::npos;) {
            const std::string text = buf.substr(0, e);
            buf.erase(0, e + 1);
            std::string error;
            auto t0 = Clock::now();
            try { db.exec(text, out); } catch (std::exception& x) { error = x.what(); }
            const double ms = msSince(t0);
            std::cout << out.finish(error, ms, db.unsaved()) << "\n" << std::flush;
        }
    }
    return 0;
}

// ----------------------------------------------------------------- demo
static int cmdDemo() {
    BPlusTree t(2);
    // 10 su kien, giay thu 10..80, co khoa trung (30 xuat hien 3 lan)
    Key ts[] = {30, 10, 50, 30, 70, 20, 60, 30, 40, 80};
    for (Val i = 0; i < 10; ++i) {
        t.insert(ts[i], i);
        std::cout << "Chen " << ts[i] << ":\n";
        t.print(std::cout);
    }
    std::cout << "\ncountRange(25, 65) = " << t.countRange(25, 65) << "\n";
    Key k = 0; Val v = 0;
    t.kth(4, k, v);
    std::cout << "kth(4) = khoa " << k << " (ban ghi #" << v << ")\n";
    for (Key d : {70, 80, 60, 30}) {
        t.erase(d);
        std::cout << "\nXoa " << d << ":\n";
        t.print(std::cout);
    }
    std::vector<std::pair<Key, Val>> s;
    for (Val i = 0; i < 12; ++i) s.push_back({(Key)(i + 1) * 10, i});
    BPlusTree b(2);
    b.bulkLoad(s);
    std::cout << "\nBulk-load 10..120 (bac t = 2):\n";
    b.print(std::cout);
    return 0;
}

int main(int argc, char** argv) {
    std::vector<std::string> a(argv + 1, argv + argc);
    try {
        if (a.size() >= 3 && a[0] == "gen")
            return cmdGen(std::stol(a[1]), a[2], a.size() > 3 ? std::stoi(a[3]) : 7, a.size() > 4 ? std::stoul(a[4]) : 1);
        if (a.size() >= 3 && a[0] == "build")
            return cmdBuild(a[1], a[2], a.size() > 3 ? std::stoi(a[3]) : 64, !(a.size() > 4 && a[4] == "insert"));
        if (a.size() >= 4 && a[0] != "gen" && a[0] != "build") lq::finishReplace(a[1]);  // lan ghi truoc bi ngat giua chung
        if (a.size() == 4 && a[0] == "count") return cmdCount(a[1], needTime(a[2]), needTime(a[3]));
        if (a.size() >= 4 && (a[0] == "count" || a[0] == "find" || a[0] == "hist" || a[0] == "top")) {
            lq::DiskStore st(a[1]);
            runQuery(st, a[0], {a.begin() + 2, a.end()});
            return 0;
        }
        if (a.size() >= 4 && a[0] == "range")
            return cmdRange(a[1], needTime(a[2]), needTime(a[3]), a.size() > 4 ? std::stol(a[4]) : 20,
                            a.size() > 5 && a[5] != "*" ? levelFrom(a[5]) : -1, a.size() > 6 && a[6] != "*" ? a[6] : "");
        if (a.size() >= 4 && a[0] == "query")
            return cmdQuery(a[1], needTime(a[2]), needTime(a[3]), a.size() > 4 ? a[4] : "*", a.size() > 5 ? a[5] : "*",
                            a.size() > 6 ? std::stol(a[6]) : 20);
        if (a.size() >= 4 && a[0] == "group")
            return cmdGroup(a[1], needTime(a[2]), needTime(a[3]), a.size() > 4 ? std::stol(a[4]) : 0,
                            a.size() > 5 ? a[5] : "*");
        if (a.size() == 2 && a[0] == "shell") return cmdShell(a[1]);
        if (a.size() == 3 && a[0] == "sql" && a[2] == "--json") return cmdSqlJson(a[1]);
        if ((a.size() == 2 || a.size() == 3) && a[0] == "sql") return cmdSql(a[1], a.size() == 3 ? &a[2] : nullptr);
        if (a.size() == 1 && a[0] == "demo") return cmdDemo();
    } catch (std::exception& e) {
        std::cerr << "Loi: " << e.what() << "\n";
        return 1;
    }
    std::cerr << "Cach dung: xem chu thich dau tep main.cpp\n";
    return 2;
}
