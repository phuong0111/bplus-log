// sql.hpp - Lop bang: moi tep log la mot bang, truy van bang mot phan nho cua SQL
//
//   CREATE TABLE ssh FROM 'ssh.txt';          SHOW TABLES;          DESCRIBE ssh;
//   SELECT time, user, ip FROM ssh WHERE event = 'failed' AND ip LIKE '%62.140%' ORDER BY time DESC LIMIT 10;
//   SELECT ip, COUNT(*) FROM ssh GROUP BY ip ORDER BY COUNT(*) DESC LIMIT 5;
//   SELECT HOUR(time), COUNT(*) FROM ssh GROUP BY HOUR(time);          EXPLAIN SELECT ...;
//   INSERT INTO ssh VALUES ('2018-01-08 00:00:01', 'INFO', 'sshd', 'thong diep', 'ip=1.2.3.4');
//   DELETE FROM ssh WHERE time < '2017-12-15';          SAVE;
//
// Lop nay KHONG tu tim du lieu. No chi dich cau lenh sang bo truy van da co trong logquery.hpp:
//   SELECT cot -> find      COUNT(*) -> count      GROUP BY cot -> top      GROUP BY HOUR(time) -> hist
//   INSERT -> add           DELETE -> purgeBefore
//
// Ba buoc:  van ban --Lexer--> cac tu --Parser--> Stmt --Database--> goi bo truy van, dua tung dong ra Sink
//
// Cot cua bang: id (khoa chinh = vi tri trong .dat), time, source, level, msg, va moi truong rieng cua log la mot cot.
// Mot dong co the co nhieu gia tri cho mot truong (vd dong HDFS co hai block): dieu kien dung neu MOT gia tri khop.
#pragma once
#include "logquery.hpp"
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <set>

namespace sql {
using Row = std::vector<std::string>;
constexpr size_t ALL = std::numeric_limits<size_t>::max();

[[noreturn]] inline void fail(const std::string& m) { throw std::runtime_error(m); }

// Noi nhan ket qua: in ra man hinh, gom lai de kiem thu, hoac bo di (EXPLAIN)
struct Sink {
    virtual ~Sink() = default;
    virtual void head(const Row&) {}
    virtual void row(const Row&) {}
    virtual void note(const std::string&) {}  // cau thong bao, khong phai du lieu
};

// ============================================================================
//  Tach tu
// ============================================================================
struct Token {
    enum Kind { WORD, NUMBER, STRING, SYMBOL, END } kind;
    std::string text;  // WORD: da doi sang chu thuong; STRING: da bo dau nhay
};

// Vi tri dau ';' ket thuc cau lenh dau tien (dau ';' trong chuoi khong tinh), npos neu cau lenh chua xong
inline size_t endOf(const std::string& s) {
    bool in = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\'') in = !in;
        else if (s[i] == ';' && !in) return i;
    }
    return std::string::npos;
}

inline bool inString(const std::string& s) { return std::count(s.begin(), s.end(), '\'') % 2 != 0; }  // con thieu dau nhay dong

inline std::vector<Token> lex(const std::string& s) {
    auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    std::vector<Token> v;
    size_t i = 0;
    while (i < s.size()) {
        const char c = s[i];
        size_t j = i;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { ++i; continue; }
        if (alpha(c)) {
            std::string w;
            while (j < s.size() && (alpha(s[j]) || digit(s[j]))) w += sfx::Like::fold(s[j++]);
            v.push_back({Token::WORD, w});
        } else if (digit(c)) {
            while (j < s.size() && (alpha(s[j]) || digit(s[j]) || s[j] == '.' || s[j] == '-' || s[j] == ':')) ++j;
            const std::string n = s.substr(i, j - i);
            if (!std::all_of(n.begin(), n.end(), digit)) fail("gia tri " + n + " phai dat trong nhay don: '" + n + "'");
            v.push_back({Token::NUMBER, n});
        } else if (c == '\'') {  // hai dau nhay lien nhau trong chuoi la mot dau nhay
            std::string t;
            for (++j;; ++j) {
                if (j >= s.size()) fail("chuoi thieu dau nhay don dong: '" + t);
                if (s[j] != '\'') { t += s[j]; continue; }
                if (j + 1 < s.size() && s[j + 1] == '\'') { t += s[j++]; continue; }
                break;
            }
            ++j;
            v.push_back({Token::STRING, t});
        } else if (c == '"') {
            fail("chuoi phai dat trong nhay don '...', khong dung nhay kep");
        } else {
            const std::string two = s.substr(i, 2);
            const bool pair = two == "<=" || two == ">=" || two == "<>" || two == "!=";
            if (!pair && !std::strchr("(),*=<>", c)) fail("ky tu khong hop le trong cau lenh: " + s.substr(i, 1));
            v.push_back({Token::SYMBOL, pair ? two : std::string(1, c)});
            j = i + v.back().text.size();
        }
        i = j;
    }
    v.push_back({Token::END, "het cau lenh"});
    return v;
}

// ============================================================================
//  Phan tich cu phap (de quy xuong, moi ham doc mot phan cua cau lenh)
// ============================================================================
struct Cond { std::string col, op; std::vector<std::string> args; };  // op: = < <= > >= between like

struct Stmt {
    enum Kind { CREATE, SHOW, DESCRIBE, SELECT, INSERT, DELETE, SAVE } kind = SHOW;
    bool explain = false;
    std::string table, file;
    // SELECT: moi muc viet dang chuan: "ip", "COUNT(*)", "HOUR(time)"; items rong = SELECT *
    std::vector<std::string> items;
    std::vector<Cond> where;
    std::string group, order;
    bool desc = false;
    size_t limit = ALL;
    std::vector<std::string> values;  // INSERT
};

const char* const COUNT = "COUNT(*)";
inline int64_t bucketOf(const std::string& item) {  // so giay cua mot khung, 0 neu khong phai ham thoi gian
    return item == "MINUTE(time)" ? 60 : item == "HOUR(time)" ? 3600 : item == "DAY(time)" ? 86400 : 0;
}

class Parser {
public:
    explicit Parser(const std::string& s) : t(lex(s)) {}

    Stmt statement() {
        Stmt s;
        if (word("explain")) {
            if (peek().text != "select") fail("EXPLAIN chi dung truoc SELECT");
            s.explain = true;
        }
        if (word("select")) select(s);
        else if (word("create")) {
            s.kind = Stmt::CREATE;
            need("table");
            s.table = name("ten bang");
            need("from");
            s.file = str("duong dan tep log");
        } else if (word("show")) {
            need("tables");
        } else if (word("describe") || word("desc")) {
            s.kind = Stmt::DESCRIBE;
            s.table = name("ten bang");
        } else if (word("insert")) {
            s.kind = Stmt::INSERT;
            need("into");
            s.table = name("ten bang");
            need("values");
            needSym("(");
            do s.values.push_back(value()); while (sym(","));
            needSym(")");
        } else if (word("delete")) {
            s.kind = Stmt::DELETE;
            need("from");
            s.table = name("ten bang");
            if (word("where")) where(s);
            if (s.where.size() != 1 || s.where[0].col != "time" || s.where[0].op != "<")
                fail("DELETE chi nhan dung mot dieu kien: WHERE time < 'YYYY-MM-DD ...'");
        } else if (word("save")) {
            s.kind = Stmt::SAVE;
        } else {
            fail("khong ho tro lenh '" + peek().text + "'; cac lenh: CREATE TABLE, SHOW TABLES, DESCRIBE, SELECT, EXPLAIN, INSERT, DELETE, SAVE");
        }
        if (peek().kind != Token::END) unexpected("het cau lenh");
        return s;
    }

private:
    std::vector<Token> t;
    size_t i = 0;

    const Token& peek() const { return t[i]; }
    bool is(Token::Kind k, const char* x) const { return t[i].kind == k && t[i].text == x; }
    bool word(const char* w) { return is(Token::WORD, w) && ++i; }
    bool sym(const char* w) { return is(Token::SYMBOL, w) && ++i; }
    [[noreturn]] void unexpected(const std::string& want) const {
        const std::string& x = t[i].text;
        if (t[i].kind == Token::WORD && x == "or") fail("chua ho tro OR, cac dieu kien noi voi nhau bang AND");
        if (t[i].kind == Token::WORD && (x == "join" || x == "having" || x == "union" || x == "offset")) fail("chua ho tro " + upper(x));
        fail("can " + want + (t[i].kind == Token::END ? ", nhung cau lenh da het" : ", nhung gap '" + x + "'"));
    }
    static std::string upper(std::string s) { for (auto& c : s) if (c >= 'a' && c <= 'z') c = (char)(c - 32); return s; }
    void need(const char* w) { if (!word(w)) unexpected(upper(w)); }
    void needSym(const char* w) { if (!sym(w)) unexpected(std::string("dau ") + w); }
    std::string name(const std::string& what) {
        static const std::set<std::string> reserved = {"select", "from", "where", "and", "group", "by", "order", "limit", "values", "into", "table"};
        if (peek().kind != Token::WORD || reserved.count(peek().text)) unexpected(what);
        return t[i++].text;
    }
    std::string str(const std::string& what) {
        if (peek().kind != Token::STRING) unexpected(what + " trong nhay don");
        return t[i++].text;
    }
    std::string value() {
        if (peek().kind != Token::STRING && peek().kind != Token::NUMBER) unexpected("mot gia tri trong nhay don");
        return t[i++].text;
    }
    // Mot cot, COUNT(*), hoac MINUTE / HOUR / DAY(time)
    std::string item() {
        std::string n = name("ten cot");
        if (!sym("(")) return n;
        n = upper(n);
        if (n == "COUNT") {
            if (!sym("*")) fail("chi ho tro COUNT(*), khong dem rieng mot cot");
            needSym(")");
            return COUNT;
        }
        if (n != "MINUTE" && n != "HOUR" && n != "DAY") fail("khong ho tro ham " + n + "(); chi co COUNT(*), MINUTE(time), HOUR(time), DAY(time)");
        if (!word("time")) fail(n + "() chi nhan cot time");
        needSym(")");
        return n + "(time)";
    }
    void select(Stmt& s) {
        s.kind = Stmt::SELECT;
        if (!sym("*")) do s.items.push_back(item()); while (sym(","));
        need("from");
        s.table = name("ten bang");
        if (is(Token::SYMBOL, ",")) fail("moi cau SELECT chi truy van mot bang");
        if (word("where")) where(s);
        if (word("group")) { need("by"); s.group = item(); }
        if (word("order")) {
            need("by");
            s.order = item();
            if (word("desc")) s.desc = true;
            else word("asc");
        }
        if (word("limit")) {
            if (peek().kind != Token::NUMBER || peek().text.size() > 15) unexpected("so dong sau LIMIT");
            s.limit = (size_t)std::stoull(t[i++].text);
        }
    }
    void where(Stmt& s) {
        do {
            Cond c;
            c.col = name("ten cot");
            if (word("between")) {
                c.op = "between";
                c.args.push_back(value());
                need("and");
                c.args.push_back(value());
            } else if (word("like")) {
                c.op = "like";
                c.args.push_back(str("mau"));
            } else {
                for (auto op : {"=", "<", "<=", ">", ">="}) if (sym(op)) { c.op = op; break; }
                if (c.op.empty()) unexpected("mot trong =, <, <=, >, >=, BETWEEN, LIKE sau cot " + c.col);
                c.args.push_back(value());
            }
            s.where.push_back(c);
        } while (word("and"));
    }
};

// ============================================================================
//  Co so du lieu = mot thu muc co tep danh muc catalog.txt: moi dong "ten bang <tab> tien to cua cac tep chi muc"
// ============================================================================
class Database {
public:
    explicit Database(const std::string& directory) : dir(directory) {
        std::ifstream f(catalog());
        std::string line;
        while (std::getline(f, line)) {
            size_t t = line.find('\t');
            if (t == std::string::npos || t == 0 || t + 1 == line.size()) fail("sai dinh dang " + catalog() + ": " + line);
            tables[line.substr(0, t)].path = line.substr(t + 1);
        }
    }

    void exec(const std::string& text, Sink& out) {
        const Stmt s = Parser(text).statement();
        switch (s.kind) {
            case Stmt::CREATE: return create(s, out);
            case Stmt::SHOW: return show(out);
            case Stmt::DESCRIBE: return describe(s, out);
            case Stmt::INSERT: return insert(s, out);
            case Stmt::DELETE: return erase(s, out);
            case Stmt::SAVE: return save(out);
            case Stmt::SELECT: break;
        }
        Table& t = open(s.table);
        with(t, [&](auto& st) { s.explain ? explain(t, st, s, out) : (void)select(t, st, s, out); });
    }

    // Ten cac bang co thay doi chua luu
    std::string unsaved() const {
        std::string v;
        for (auto& t : tables) if (t.second.dirty) v += (v.empty() ? "" : ", ") + t.first;
        return v;
    }

private:
    struct Column { std::string name; uint64_t values; };  // truong rieng cua log va so gia tri khac nhau trong tu dien
    struct Table {
        std::string path;                      // tuong doi thi tinh tu thu muc co so du lieu
        std::unique_ptr<lq::DiskStore> disk;   // doc thang tren tep, cho den thay doi dau tien
        std::unique_ptr<lq::RamStore> ram;     // sau INSERT / DELETE
        bool dirty = false, fresh = false;     // fresh: ba dong duoi con dung
        std::vector<Column> fields;
        std::string hidden;                    // truong cua log trung ten cot co san: SQL khong thay duoc
        int64_t first = 0, last = -1;          // thoi gian cua ban ghi dau va cuoi
    };
    std::string dir;
    std::map<std::string, Table> tables;

    std::string catalog() const { return dir + "/catalog.txt"; }
    std::string prefixOf(const Table& t) const { return t.path[0] == '/' ? t.path : dir + "/" + t.path; }

    template <class F>
    static void with(Table& t, F f) { if (t.ram) f(*t.ram); else f(*t.disk); }

    Table& open(const std::string& name) {
        auto it = tables.find(name);
        if (it == tables.end()) fail("khong co bang " + name + (tables.empty() ? "; hay tao bang bang CREATE TABLE" : " (xem SHOW TABLES)"));
        Table& t = it->second;
        if (!t.ram && !t.disk) t.disk = std::make_unique<lq::DiskStore>(prefixOf(t));
        if (!t.fresh) with(t, [&](auto& st) { refresh(t, st); });
        return t;
    }

    // Tim cac cot va khoang thoi gian cua bang tu chi muc
    template <class Store>
    static void refresh(Table& t, Store& st) {
        std::map<std::string, uint64_t> m;
        for (uint32_t i = 0; i < st.terms.size();) {  // term cung truong nam lien nhau: nhay tung truong
            const std::string x = st.terms.name(i), f = x.substr(0, x.find('='));
            uint32_t next = i + 1;
            if (i < st.terms.sorted()) {
                next = st.terms.prefix(f + "=")[0].hi;
                m[f] += next - i;
            } else ++m[f];
            i = next;
        }
        m.erase("word");
        t.fields.clear();
        t.hidden.clear();
        for (auto& f : m) {
            if (builtin(f.first)) t.hidden += (t.hidden.empty() ? "" : ", ") + f.first;
            else t.fields.push_back({f.first, f.second});
        }
        t.first = 0;
        t.last = -1;
        if (const uint64_t n = st.records()) {
            st.byTime.range(0, tix::TIME_MAX, [&](Key k, Val) { t.first = k; return false; });
            int64_t lo = t.first, hi = tix::TIME_MAX;  // thoi diem nho nhat ma tu do ve truoc co du n ban ghi
            while (lo < hi) {
                int64_t mid = lo + (hi - lo) / 2;
                if (st.byTime.countRange(0, mid) == n) hi = mid; else lo = mid + 1;
            }
            t.last = lo;
        }
        t.fresh = true;
    }
    using Key = bpt::Key;
    using Val = bpt::Val;

    static bool builtin(const std::string& c) { return c == "id" || c == "time" || c == "source" || c == "level" || c == "msg"; }
    static bool isField(const Table& t, const std::string& c) {
        return std::any_of(t.fields.begin(), t.fields.end(), [&](auto& f) { return f.name == c; });
    }
    static std::vector<std::string> columns(const Table& t) {
        std::vector<std::string> v = {"id", "time", "source", "level"};
        for (auto& f : t.fields) v.push_back(f.name);
        v.push_back("msg");
        return v;
    }
    static void needColumn(const Table& t, const std::string& table, const std::string& c) {
        if (builtin(c) || isField(t, c)) return;
        std::string all;
        for (auto& x : columns(t)) all += (all.empty() ? "" : ", ") + x;
        fail("bang " + table + " khong co cot " + c + "; cac cot: " + all);
    }

    // 'YYYY-MM-DD', 'YYYY-MM-DD HH:MM' hoac 'YYYY-MM-DD HH:MM:SS'; ngay khong co that (30/2) bi tu choi
    static int64_t timeOf(std::string s) {
        const std::string raw = s;
        int64_t t = 0;
        if (s.size() > 10 && s[10] == 'T') s[10] = ' ';
        if ((s.size() != 10 && s.size() != 16 && s.size() != 19) || !logs::parseTime(s, t) || logs::formatTime(t).compare(0, s.size(), s) != 0)
            fail("thoi gian khong hop le: '" + raw + "', can dang 'YYYY-MM-DD' hoac 'YYYY-MM-DD HH:MM:SS'");
        return t;
    }

    // ------------------------------------------------------------ WHERE -> lq::Query
    struct Bound {
        lq::Query q;
        int64_t a = 0, b = tix::TIME_MAX;
        bool byId = false, none = false;  // none: dieu kien mau thuan, khong the co ket qua
        uint32_t id = 0;
    };
    template <class Store>
    static Bound bind(const Table& t, Store& st, const Stmt& s) {
        Bound r;
        for (auto& c : s.where) {
            needColumn(t, s.table, c.col);
            const std::string &v = c.args[0], text = c.col + (c.op == "like" ? " LIKE " : c.op) + "'" + v + "'";
            auto only = [&](std::initializer_list<const char*> ops, const char* say) {
                if (std::none_of(ops.begin(), ops.end(), [&](const char* o) { return c.op == o; })) fail("cot " + c.col + " chi dung duoc voi " + say);
            };
            if (c.col == "time") {
                only({"=", "<", "<=", ">", ">=", "between"}, "=, <, <=, >, >=, BETWEEN");
                const int64_t x = timeOf(v);
                if (c.op == "between") { r.a = std::max(r.a, x); r.b = std::min(r.b, timeOf(c.args[1])); }
                if (c.op == "=" || c.op == ">=") r.a = std::max(r.a, x);
                if (c.op == ">") r.a = std::max(r.a, x + 1);
                if (c.op == "=" || c.op == "<=") r.b = std::min(r.b, x);
                if (c.op == "<") r.b = std::min(r.b, x - 1);
            } else if (c.col == "level") {
                only({"=", ">="}, "= va >=");
                const int l = logs::levelFrom(v);
                if (l < 0) fail("muc do khong hop le: '" + v + "'; cac muc: INFO, WARN, ERROR, CRITICAL");
                r.q.minLevel = std::max(r.q.minLevel, l);
                if (c.op == "=") r.q.maxLevel = std::min(r.q.maxLevel, l);
            } else if (c.col == "source") {
                only({"="}, "=");
                const int x = st.dict.find(v);
                if (x < 0 || (r.q.src >= 0 && r.q.src != x)) r.none = true;
                else { r.q.src = x; r.q.srcName = v; }
            } else if (c.col == "id") {
                only({"="}, "=");
                if (v.empty() || v.size() > 10 || v.find_first_not_of("0123456789") != std::string::npos) fail("id phai la so nguyen, khong phai '" + v + "'");
                const uint64_t x = std::stoull(v);
                if (x >= st.dat.size() || (r.byId && r.id != x)) { r.none = true; continue; }
                r.byId = true;  // biet thoi gian cua ban ghi thi chi can tim trong dung giay do
                r.id = (uint32_t)x;
                const int64_t at = st.dat.head(r.id).ts;
                r.a = std::max(r.a, at);
                r.b = std::min(r.b, at);
            } else if (c.col == "msg") {
                only({"like"}, "LIKE");
                r.q.conds.push_back(lq::likeMsg(sfx::Like::sql(v), text));
            } else {
                only({"=", "like"}, "= va LIKE");
                if (c.op == "=") r.q.conds.push_back({lq::Cond::EXACT, text, c.col + "=" + v, {}});
                else r.q.conds.push_back(lq::likeField(c.col, sfx::Like::sql(v), text));
            }
        }
        r.a = std::max(r.a, t.first);  // ngoai khoang nay khong co ban ghi nao
        r.b = std::min(r.b, t.last);
        if (r.none) r.b = r.a - 1;
        return r;
    }

    // ------------------------------------------------------------ SELECT
    struct Report { std::string how, plan; int64_t a, b; uint64_t rows; };  // cho EXPLAIN

    template <class Store>
    Report select(Table& t, Store& st, const Stmt& s, Sink& out) {
        for (auto& x : s.items) if (x != COUNT && !bucketOf(x)) needColumn(t, s.table, x);
        const bool counts = std::find(s.items.begin(), s.items.end(), COUNT) != s.items.end();
        if (!s.group.empty()) checkGroup(t, s);
        else if (counts && s.items.size() > 1) fail("COUNT(*) di cung cot khac thi can GROUP BY cot do");
        else for (auto& x : s.items) if (bucketOf(x)) fail(x + " chi dung cung GROUP BY " + x);
        if (s.group.empty() && !s.order.empty() && (s.order != "time" || counts))
            fail("ORDER BY " + s.order + " khong dung duoc o day: SELECT cot chi sap theo time, cau co GROUP BY sap theo cot nhom hoac COUNT(*)");

        const Bound w = bind(t, st, s);
        lq::Engine<Store> e(st);
        Report r{"", "", w.a, w.b, 0};
        auto emit = [&](const Row& x) { ++r.rows; out.row(x); };
        if (!s.group.empty()) {
            r.how = bucketOf(s.group) ? "hist" : "top";
            const auto rows = groups(t, e, s, w);
            out.head(s.items);
            for (auto& g : rows) {
                Row x;
                for (auto& i : s.items) x.push_back(i == COUNT ? std::to_string(g.second) : g.first);
                emit(x);
            }
        } else if (counts) {
            r.how = "count";
            const uint64_t n = w.byId ? hits(e, s, w).size() : e.count(w.q, w.a, w.b);
            out.head(s.items);
            if (s.limit) emit({std::to_string(n)});
        } else {
            r.how = "find";
            const auto cols = s.items.empty() ? columns(t) : s.items;
            const auto v = hits(e, s, w);
            out.head(cols);
            records(st, cols, v, emit);
        }
        r.plan = w.a > w.b ? "khong co ban ghi nao trong khoang thoi gian" : e.plan;
        return r;
    }

    static void checkGroup(const Table& t, const Stmt& s) {
        const std::string& g = s.group;
        if (g == COUNT || g == "id" || g == "time" || g == "msg")
            fail("khong GROUP BY duoc " + g + (g == "time" ? "; hay dung MINUTE(time), HOUR(time) hoac DAY(time)" : ""));
        if (!bucketOf(g)) needColumn(t, s.table, g);
        if (s.items.empty()) fail("SELECT * khong di cung GROUP BY; hay viet SELECT " + g + ", COUNT(*)");
        for (auto& x : s.items) if (x != g && x != COUNT) fail("cot " + x + " phai nam trong GROUP BY");
        if (!s.order.empty() && s.order != g && s.order != COUNT) fail("ORDER BY chi nhan " + g + " hoac COUNT(*) khi co GROUP BY " + g);
        for (auto& c : s.where) if (c.col == "id") fail("dieu kien id chi dung voi SELECT cot hoac COUNT(*)");
    }

    // Cac ban ghi khop, theo thu tu can in
    template <class Store>
    static std::vector<lq::Hit> hits(lq::Engine<Store>& e, const Stmt& s, const Bound& w) {
        uint64_t total = 0;
        if (w.a > w.b) return {};
        std::vector<lq::Hit> v;
        const size_t limit = s.items == std::vector<std::string>{COUNT} ? ALL : s.limit;
        if (w.byId) {
            v = e.find(w.q, w.a, w.b, ALL, total);
            v.erase(std::remove_if(v.begin(), v.end(), [&](auto& h) { return h.id != w.id; }), v.end());
        } else if (!s.desc) {
            return e.find(w.q, w.a, w.b, limit, total);
        } else {
            // Moi nhat truoc: tim trong doan cuoi cung, noi rong dan den khi du so dong
            int64_t from = w.a;
            if (limit != ALL)
                for (int64_t len = (w.b - w.a) / 4096 + 1; w.b - len > w.a; len *= 8)
                    if (e.count(w.q, w.b - len, w.b) >= limit) { from = w.b - len; break; }
            v = e.find(w.q, from, w.b, ALL, total);
            std::reverse(v.begin(), v.end());
        }
        if (v.size() > limit) v.resize(limit);
        return v;
    }

    // Doc cac cot can in; chi doc .dat, .msg va tu dien khi co cot can den
    template <class Store, class Emit>
    static void records(Store& st, const std::vector<std::string>& cols, const std::vector<lq::Hit>& v, Emit emit) {
        std::vector<std::vector<tix::Span>> spans;
        bool head = false, fields = false;
        for (auto& c : cols) {
            spans.push_back(builtin(c) ? std::vector<tix::Span>() : st.terms.prefix(c + "="));
            fields = fields || !builtin(c);
            head = head || (c != "id" && c != "time");
        }
        std::vector<uint32_t> ts;
        for (auto& h : v) {
            logs::Head r{};
            if (head) r = st.dat.head(h.id);
            if (fields) st.dat.terms(r, ts);
            Row x;
            for (size_t i = 0; i < cols.size(); ++i) {
                const std::string& c = cols[i];
                if (c == "id") x.push_back(std::to_string(h.id));
                else if (c == "time") x.push_back(logs::formatTime(h.ts));
                else if (c == "source") x.push_back(st.dict.name(r.src));
                else if (c == "level") x.push_back(logs::levelName(r.level));
                else if (c == "msg") x.push_back(st.dat.text(r));
                else {
                    std::string all;
                    for (auto id : ts) if (sfx::inSpans(spans[i], id)) all += (all.empty() ? "" : ", ") + st.terms.name(id).substr(c.size() + 1);
                    x.push_back(all.empty() ? "NULL" : all);
                }
            }
            emit(x);
        }
    }

    // GROUP BY. Dong khong co truong dang nhom thi khong duoc dem (nhu lenh top).
    using Groups = std::vector<std::pair<std::string, uint64_t>>;
    template <class Store>
    static Groups groups(const Table& t, lq::Engine<Store>& e, const Stmt& s, const Bound& w) {
        Groups v;
        const bool byCount = s.order == COUNT;
        if (w.a > w.b) return v;
        if (const int64_t len = bucketOf(s.group)) {
            // hist chia khung tu a; o day khung phai bat dau dung dau phut / gio / ngay
            int64_t a = w.a / len * len;
            auto put = [&](int64_t at, uint64_t n) { if (n) v.push_back({logs::formatTime(at).substr(0, len == 86400 ? 10 : 19), n}); };
            if (a < w.a && w.a > t.first) {  // khung dau bi cat: dem rieng
                const int64_t end = std::min(w.b, a + len - 1);
                put(a, e.count(w.q, w.a, end));
                a = end + 1;
            }
            if (a <= w.b) for (auto& x : e.hist(w.q, a, w.b, len)) put(x.first, x.second);
            if (byCount) std::stable_sort(v.begin(), v.end(), [&](auto& x, auto& y) { return s.desc ? x.second > y.second : x.second < y.second; });
            else if (s.desc) std::reverse(v.begin(), v.end());
        } else {
            const bool best = s.order.empty() || (byCount && s.desc);  // khong co ORDER BY thi nhieu nhat truoc
            v = e.top(s.group, best ? s.limit : ALL, w.q, w.a, w.b).rows;
            if (byCount && !s.desc) std::stable_sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.second < y.second; });
            if (!best && !byCount) std::sort(v.begin(), v.end(), [&](auto& x, auto& y) {
                const bool lvl = s.group == "level";
                const int c = lvl ? logs::levelFrom(x.first) - logs::levelFrom(y.first) : x.first.compare(y.first);
                return s.desc ? c > 0 : c < 0;
            });
        }
        if (v.size() > s.limit) v.resize(s.limit);
        return v;
    }

    // Chay cau SELECT, bo cac dong ket qua, chi bao cach lam va so lan doc
    template <class Store>
    void explain(Table& t, Store& st, const Stmt& s, Sink& out) {
        Sink nothing;
        const uint64_t p = st.indexPages(), d = st.dictPages(), c = st.cacheHits(), r = st.dat.reads, m = st.dat.textReads;
        const auto t0 = std::chrono::steady_clock::now();
        const Report x = select(t, st, s, nothing);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        out.head({"muc", "gia tri"});
        out.row({"lenh tuong ung", x.how});
        out.row({"khoang thoi gian", x.a > x.b ? "rong" : logs::formatTime(x.a) + " .. " + logs::formatTime(x.b)});
        out.row({"cach lam", x.plan});
        out.row({"so dong ket qua", std::to_string(x.rows)});
        out.row({"trang chi muc", std::to_string(st.indexPages() - p)});
        out.row({"trang tu dien", std::to_string(st.dictPages() - d)});
        out.row({"trong do tu bo dem", std::to_string(st.cacheHits() - c)});
        out.row({"ban ghi doc tu .dat", std::to_string(st.dat.reads - r)});
        out.row({"thong diep da doc", std::to_string(st.dat.textReads - m)});
        out.row({"thoi gian (ms)", std::to_string(ms)});
    }

    // ------------------------------------------------------------ cac lenh ve bang
    void create(const Stmt& s, Sink& out) {
        namespace fs = std::filesystem;
        if (tables.count(s.table)) fail("da co bang " + s.table);
        Table t;
        std::string note;
        bool built = false;
        if (fs::exists(s.file)) {
            std::ifstream in(s.file);
            if (!in || fs::is_directory(s.file)) fail("khong doc duoc tep " + s.file);
            fs::create_directories(dir);
            t.path = s.table;
            const std::string p = prefixOf(t);
            for (auto e : lq::FILES) if (fs::exists(p + e)) fail("da co tep " + p + e + " khong thuoc bang nao; hay chon ten bang khac");
            lq::Built b(128);
            lq::buildIndex(in, p, true, b);
            if (!b.byTime.size()) {
                for (auto e : lq::FILES) fs::remove(p + e);  // cac tep vua tao o tren
                fail("tep " + s.file + " khong co dong log nao dung dinh dang");
            }
            built = true;
            note = std::to_string(b.byTime.size()) + " dong, bo qua " + std::to_string(b.bad) + " dong loi";
        } else if (fs::exists(s.file + ".idx")) {  // da co chi muc do logidx build tao: dung luon, khong sao chep
            t.path = fs::weakly_canonical(fs::absolute(s.file)).string();
            for (auto& x : tables) {  // hoi he dieu hanh: hai duong dan khac nhau (hoa thuong, lien ket) co the la mot tep
                std::error_code missing;
                if (fs::equivalent(t.path + ".idx", prefixOf(x.second) + ".idx", missing)) fail("chi muc nay da la bang " + x.first);
            }
            t.disk = std::make_unique<lq::DiskStore>(t.path);
            fs::create_directories(dir);
            note = std::to_string(t.disk->records()) + " dong, dung chi muc co san " + t.path;
        } else fail("khong co tep " + s.file);
        try {
            if (t.path.find_first_of("\t\n") != std::string::npos) fail("duong dan khong duoc co dau tab hoac xuong dong");
            std::ofstream f(catalog() + ".new");
            for (auto& x : tables) f << x.first << "\t" << x.second.path << "\n";
            f << s.table << "\t" << t.path << "\n";
            if (!f.flush()) fail("khong ghi duoc " + catalog());
            f.close();
            fs::rename(catalog() + ".new", catalog());
        } catch (...) {  // khong vao duoc danh muc thi bo chi muc vua xay, de con tao lai duoc
            if (built) for (auto e : lq::FILES) fs::remove(prefixOf(t) + e);
            throw;
        }
        tables[s.table] = std::move(t);
        out.note("Da tao bang " + s.table + ": " + note);
        const std::string& hidden = open(s.table).hidden;
        if (!hidden.empty()) out.note("Chu y: truong " + hidden + " cua log trung ten cot co san nen khong dung duoc trong SQL");
    }

    void show(Sink& out) {
        out.head({"bang", "so dong", "tu", "den", "tep"});
        for (auto& x : tables) {
            const std::string p = prefixOf(x.second);
            try {
                Table& t = open(x.first);
                uint64_t n = 0;
                with(t, [&](auto& st) { n = st.records(); });
                out.row({x.first + (t.dirty ? " (chua luu)" : ""), std::to_string(n), n ? logs::formatTime(t.first) : "", n ? logs::formatTime(t.last) : "", p});
            } catch (std::exception& e) { out.row({x.first, "loi", "", "", e.what()}); }  // mot bang hong khong che cac bang khac
        }
    }

    void describe(const Stmt& s, Sink& out) {
        Table& t = open(s.table);
        out.head({"cot", "kieu", "chi muc", "so gia tri"});
        uint64_t n = 0, sources = 0;
        with(t, [&](auto& st) { n = st.records(); sources = (uint64_t)st.dict.size(); });
        out.row({"id", "so nguyen, khoa chinh", "vi tri trong .dat", std::to_string(n)});
        out.row({"time", "thoi gian", "cay 1: thoi gian", ""});
        out.row({"source", "chuoi", "cay 2: nguon, muc, thoi gian", std::to_string(sources)});
        out.row({"level", "INFO < WARN < ERROR < CRITICAL", "cay 2: nguon, muc, thoi gian", std::to_string(mix::NUM_LEVELS)});
        for (auto& f : t.fields) out.row({f.name, "chuoi, co the nhieu gia tri", "cay 3: term, thoi gian; cay 4: hau to", std::to_string(f.values)});
        out.row({"msg", "chuoi", "cay 3 va 4 cho cac tu khong pho bien", ""});
    }

    void insert(const Stmt& s, Sink& out) {
        Table& t = open(s.table);
        const auto& v = s.values;
        if (v.size() < 4) fail("INSERT can it nhat 4 gia tri: time, level, source, msg, roi den cac truong 'ten=gia_tri'");
        logs::LogRecord r;
        r.ts = timeOf(v[0]);
        const int l = logs::levelFrom(v[1]);
        if (l < 0) fail("muc do khong hop le: '" + v[1] + "'; cac muc: INFO, WARN, ERROR, CRITICAL");
        r.level = (uint8_t)l;
        r.source = v[2];
        r.msg = v[3];
        for (auto& x : v) if (x.find_first_of("\t\n\r") != std::string::npos) fail("gia tri khong duoc co dau tab hoac xuong dong");
        if (r.source.empty() || r.source.find(' ') != std::string::npos) fail("source phai khac rong va khong co dau cach");
        std::string created;
        for (size_t i = 4; i < v.size(); ++i) {
            const std::string f = v[i].substr(0, v[i].find('='));
            if (!logs::isField(v[i]) || builtin(f)) fail("truong khong hop le: '" + v[i] + "', can dang 'ten=gia_tri', ten khac cac cot co san");
            if (!isField(t, f) && (created + " ").find(" " + f + " ") == std::string::npos) created += " " + f;
            if (std::find(r.fields.begin(), r.fields.end(), v[i]) == r.fields.end()) r.fields.push_back(v[i]);
        }
        change(t).add(r);
        t.dirty = true;
        out.note("Da them 1 dong vao " + s.table + (created.empty() ? "" : ", them cot moi:" + created) + " (chua luu, dung SAVE de luu)");
    }

    void erase(const Stmt& s, Sink& out) {
        const int64_t at = timeOf(s.where[0].args[0]);
        Table& t = open(s.table);
        const uint64_t n = change(t).purgeBefore(at);
        t.dirty = t.dirty || n;
        out.note("Da xoa " + std::to_string(n) + " dong khoi " + s.table + " (chua luu, dung SAVE de luu)");
    }

    // Thay doi dau tien: nap ca bang vao RAM, tu day moi cau lenh dung ban trong RAM
    lq::RamStore& change(Table& t) {
        if (!t.ram) t.ram = std::make_unique<lq::RamStore>(prefixOf(t));
        t.disk.reset();
        t.fresh = false;
        return *t.ram;
    }

    void save(Sink& out) {
        const std::string v = unsaved();
        for (auto& t : tables) if (t.second.dirty) { t.second.ram->save(prefixOf(t.second)); t.second.dirty = false; }
        out.note(v.empty() ? "Khong co thay doi nao can luu" : "Da luu " + v);
    }
};

// ============================================================================
//  In ket qua thanh bang thang cot. Do rong cot lay theo cac dong dau, de khong phai giu ca ket qua trong RAM.
// ============================================================================
class Printer : public Sink {
public:
    explicit Printer(std::ostream& o) : os(o) {}
    void head(const Row& r) override { rows.push_back(r); titled = true; }
    void row(const Row& r) override {
        ++n;
        if (width.empty()) { rows.push_back(r); if (rows.size() > 200) flush(); }
        else line(r);
    }
    void note(const std::string& s) override { os << s << "\n"; }
    // Goi sau moi cau lenh; tra ve so dong da in, hoac -1 neu cau lenh khong co bang ket qua
    long finish() {
        if (titled && width.empty()) flush();
        const long r = titled ? (long)n : -1;
        width.clear();
        n = 0;
        titled = false;
        return r;
    }

private:
    std::ostream& os;
    std::vector<Row> rows;
    std::vector<size_t> width;
    size_t n = 0;
    bool titled = false;

    static size_t len(const std::string& s) {  // so ky tu, khong phai so byte UTF-8
        return (size_t)std::count_if(s.begin(), s.end(), [](unsigned char c) { return (c & 0xC0) != 0x80; });
    }
    void line(const Row& r) {
        for (size_t i = 0; i < r.size(); ++i) {
            os << (i ? " | " : "") << r[i];
            if (i + 1 < r.size() && len(r[i]) < width[i]) os << std::string(width[i] - len(r[i]), ' ');
        }
        os << "\n";
    }
    void flush() {
        width.assign(rows[0].size(), 0);
        for (auto& r : rows) for (size_t i = 0; i < r.size(); ++i) width[i] = std::max(width[i], std::min<size_t>(len(r[i]), 60));
        for (size_t k = 0; k < rows.size(); ++k) {
            line(rows[k]);
            if (k) continue;
            for (size_t i = 0; i < width.size(); ++i) os << (i ? "-+-" : "") << std::string(width[i], '-');
            os << "\n";
        }
        rows.clear();
    }
};

// ============================================================================
//  Ket qua dang JSON cho chuong trinh khac doc (tools/gui.py): moi cau lenh dung MOT dong
//  {"columns": [...], "rows": [[...], ...], "notes": [...], "error": "...", "ms": 1.2, "unsaved": "..."}
//  Khong tach duoc bang chu cua Printer mot cach chac chan, vi thong diep log co the chua " | ".
// ============================================================================
class JsonWriter : public Sink {
public:
    void head(const Row& r) override { cols = list(r); }
    void row(const Row& r) override { rows += (rows.empty() ? "" : ", ") + list(r); }
    void note(const std::string& s) override { notes.push_back(s); }
    // Goi sau moi cau lenh; error rong neu cau lenh chay dung
    std::string finish(const std::string& error, double ms, const std::string& unsaved) {
        if (!error.empty()) cols = rows = "";
        const std::string line = "{\"columns\": " + (cols.empty() ? "[]" : cols) + ", \"rows\": [" + rows + "], \"notes\": " + list(notes) +
                                 ", \"error\": " + text(error) + ", \"ms\": " + std::to_string(ms) + ", \"unsaved\": " + text(unsaved) + "}";
        cols = rows = "";
        notes.clear();
        return line;
    }

private:
    std::string cols, rows;
    Row notes;

    static std::string text(const std::string& s) {
        std::string r = "\"";
        for (char c : s) {
            if (c == '"' || c == '\\') { r += '\\'; r += c; }
            else if ((unsigned char)c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", (unsigned)c); r += b; }
            else r += c;  // byte UTF-8 giu nguyen
        }
        return r + "\"";
    }
    static std::string list(const Row& v) {
        std::string r = "[";
        for (auto& x : v) r += (r.size() > 1 ? ", " : "") + text(x);
        return r + "]";
    }
};

}  // namespace sql
