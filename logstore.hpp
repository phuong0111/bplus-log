// logstore.hpp - Ban ghi log, doc/ghi tep du lieu, chuyen doi thoi gian
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace logs {

// "YYYY-MM-DD HH:MM:SS" (UTC) <-> so giay ke tu 1970-01-01
inline int64_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

inline bool parseTime(const std::string& s, int64_t& out) {
    int Y, M, D, h = 0, mi = 0, se = 0;
    int n = std::sscanf(s.c_str(), "%d-%d-%d%*c%d:%d:%d", &Y, &M, &D, &h, &mi, &se);
    if (n < 3) return false;
    out = daysFromCivil(Y, (unsigned)M, (unsigned)D) * 86400 + h * 3600 + mi * 60 + se;
    return true;
}

inline std::string formatTime(int64_t t) {
    int64_t z = (t >= 0 ? t : t - 86399) / 86400, sec = t - z * 86400;
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t y = (int64_t)yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    char b[64];
    std::snprintf(b, sizeof b, "%04lld-%02u-%02u %02lld:%02lld:%02lld", (long long)(y + (m <= 2)), m, d,
                  (long long)(sec / 3600), (long long)(sec / 60 % 60), (long long)(sec % 60));
    return b;
}

enum Level : uint8_t { INFO = 0, WARN = 1, ERROR = 2, CRITICAL = 3 };
inline const char* levelName(uint8_t l) {
    static const char* n[] = {"INFO", "WARN", "ERROR", "CRITICAL"};
    return l < 4 ? n[l] : "?";
}
inline int levelFrom(const std::string& s) {
    for (int i = 0; i < 4; ++i) if (s == levelName(i)) return i;
    return -1;
}

// Mot dong log trong bo nho. `fields` la cac truong rieng cua tung loai log, dang "ten=gia_tri"
// (vd "block=blk_123", "ip=10.0.0.1"); thong diep giu nguyen do dai, khong cat.
struct LogRecord {
    int64_t ts = 0;
    uint8_t level = 0;
    int src = -1;                     // so hieu nguon (khi doc tu .dat)
    std::string source;               // ten nguon (khi doc tu dong van ban)
    std::string msg;
    std::vector<std::string> fields;
};

// Truong hop le: ten [a-z][a-z0-9_]*, khong trung voi cac dieu kien co san, gia tri khac rong
inline bool isField(const std::string& s) {
    size_t e = s.find('=');
    if (e == std::string::npos || e == 0 || e + 1 == s.size() || !(s[0] >= 'a' && s[0] <= 'z')) return false;
    for (size_t i = 0; i < e; ++i)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return false;
    const std::string k = s.substr(0, e);
    return k != "word" && k != "text" && k != "source" && k != "level";
}

// Dong log dang: "YYYY-MM-DD HH:MM:SS LEVEL source thong diep..." va, neu co, cac truong o cuoi dong,
// moi truong dung sau mot dau tab: "...\tblock=blk_123\tip=10.0.0.1". Dong khong co truong van hop le.
inline bool parseLine(const std::string& full, LogRecord& r) {
    r.fields.clear();
    size_t end = full.size();
    if (end && full[end - 1] == '\r') --end;
    for (;;) {  // tach cac truong tu cuoi dong len
        size_t t = end ? full.rfind('\t', end - 1) : std::string::npos;
        if (t == std::string::npos) break;
        std::string f = full.substr(t + 1, end - t - 1);
        if (!isField(f)) break;
        if (std::find(r.fields.begin(), r.fields.end(), f) == r.fields.end()) r.fields.push_back(f);
        end = t;
    }
    std::reverse(r.fields.begin(), r.fields.end());
    const std::string line = full.substr(0, end);
    if (line.size() < 21) return false;
    if (!parseTime(line.substr(0, 19), r.ts)) return false;
    size_t p = 20, q = line.find(' ', p);
    if (q == std::string::npos) return false;
    int lv = levelFrom(line.substr(p, q - p));
    if (lv < 0) return false;
    r.level = (uint8_t)lv;
    size_t s = line.find(' ', q + 1);
    r.source = line.substr(q + 1, s == std::string::npos ? std::string::npos : s - q - 1);
    r.msg = s == std::string::npos ? "" : line.substr(s + 1);
    return true;
}

inline std::string toLine(const LogRecord& r, const std::string& source) {
    return formatTime(r.ts) + " " + levelName(r.level) + " " + source + " " + r.msg;
}

// ============================================================================
//  Luu ban ghi thanh hai tep:
//   .dat : phan dau 32 byte ("LOGDAT02"), roi moi ban ghi mot o co dinh 32 byte
//          -> ban ghi id nam tai vi tri (id + 1) * 32
//   .msg : noi dung thong diep, dai ngan tuy y, moi thong diep mot dong
//  Giong o la cua cay B+: <= 2 so hieu truong thi luu ngay trong o, nhieu hon thi o giu vi tri
//  cua danh sach trong tep .msg.
// ============================================================================
struct Head {
    int64_t ts;
    uint64_t off;    // vi tri thong diep trong .msg
    uint32_t len;    // do dai thong diep
    uint16_t src;    // so hieu nguon (tep .src)
    uint8_t level;
    uint8_t nterm;   // so truong cua ban ghi
    uint64_t terms;  // nterm <= 2: hai so hieu 32 bit; nterm > 2: vi tri danh sach trong .msg
};
static_assert(sizeof(Head) == 32, "Head phai 32 byte");
constexpr uint32_t INLINE_TERMS = 2;

class RecordFile {
public:
    // path = duong dan tep .dat; mode: "rb" (chi doc), "rb+" (doc va ghi them), "wb" (tao moi)
    RecordFile(const std::string& path, const char* mode) {
        size_t dot = path.rfind(".dat");
        if (dot == std::string::npos || dot + 4 != path.size())
            throw std::runtime_error("tep ban ghi phai co duoi .dat: " + path);
        const std::string tx = path.substr(0, dot) + ".msg";
        const bool create = mode[0] == 'w';
        dat.open(path, mode);
        char h[sizeof(Head)] = {};
        if (create) {
            std::memcpy(h, "LOGDAT02", 8);
            dat.write(0, h, sizeof h);
        } else {
            uint64_t bytes = dat.size();
            if (bytes >= sizeof h) dat.read(0, h, sizeof h);
            if (std::memcmp(h, "LOGDAT02", 8) != 0)
                throw std::runtime_error(path + " thuoc phien ban cu hoac bi hong, hay chay lai: logidx build");
            n = (uint32_t)(bytes / sizeof(Head) - 1);
            dat.pages = 0;
        }
        txt.open(tx, mode);
        textEnd = create ? 0 : txt.size();
    }

    uint32_t size() const { return n; }

    // Ghi thong diep vao cuoi .msg, tra ve vi tri
    uint64_t putText(const std::string& msg) {
        uint64_t at = textEnd;
        txt.write(at, msg.data(), msg.size());
        txt.write(at + msg.size(), "\n", 1);
        textEnd = at + msg.size() + 1;
        return at;
    }
    // Ghi o ban ghi vao cuoi .dat (danh sach truong dai thi ghi vao .msg truoc), tra ve so hieu ban ghi
    uint32_t putHead(Head h, const uint32_t* t, size_t nt) {
        if (nt > 255) throw std::runtime_error("ban ghi co qua 255 truong");
        h.nterm = (uint8_t)nt;
        h.terms = 0;
        if (nt > INLINE_TERMS) {
            h.terms = textEnd;
            txt.write(textEnd, t, nt * 4);
            textEnd += nt * 4;
        } else if (nt) std::memcpy(&h.terms, t, nt * 4);
        dat.write(((uint64_t)n + 1) * sizeof(Head), &h, sizeof h);
        return n++;
    }
    void flush() {  // .msg truoc .dat: o ban ghi khong bao gio tro toi thong diep chua ghi
        if (std::fflush(txt.f) != 0 || std::fflush(dat.f) != 0) throw std::runtime_error("loi ghi tep ban ghi");
    }

    Head head(uint32_t id) {
        Head h;
        dat.read(((uint64_t)id + 1) * sizeof(Head), &h, sizeof h);
        ++reads;
        return h;
    }
    std::string text(const Head& h) {
        std::string s(h.len, '\0');
        if (h.len) txt.read(h.off, &s[0], h.len);
        ++textReads;
        return s;
    }
    void terms(const Head& h, std::vector<uint32_t>& out) {
        out.resize(h.nterm);
        if (h.nterm > INLINE_TERMS) txt.read(h.terms, out.data(), h.nterm * 4u);
        else if (h.nterm) std::memcpy(out.data(), &h.terms, h.nterm * 4u);
    }
    LogRecord read(uint32_t id) {
        Head h = head(id);
        LogRecord r;
        r.ts = h.ts; r.level = h.level; r.src = h.src;
        r.msg = text(h);
        return r;
    }

    uint64_t reads = 0, textReads = 0;                            // so o ban ghi / thong diep da doc
    uint64_t pageReads() const { return dat.pages + txt.pages; }  // so trang 4 KB da cham toi

private:
    struct File {
        FILE* f = nullptr;
        uint64_t pos = UINT64_MAX, page = UINT64_MAX, pages = 0;
        bool writing = false;
        File() = default;
        File(const File&) = delete;
        File& operator=(const File&) = delete;
        ~File() { if (f) std::fclose(f); }
        void open(const std::string& path, const char* mode) {
            f = std::fopen(path.c_str(), mode);
            if (!f) throw std::runtime_error("khong mo duoc " + path);
        }
        uint64_t size() {
            std::fseek(f, 0, SEEK_END);
            pos = UINT64_MAX;
            return (uint64_t)std::ftell(f);
        }
        // Doc / ghi tuan tu thi khong can fseek; C bat buoc fseek khi doi giua doc va ghi
        void seek(uint64_t at, bool w) {
            if (pos != at || writing != w) std::fseek(f, (long)at, SEEK_SET);
            writing = w;
        }
        void read(uint64_t at, void* p, size_t len) {
            // Cach vi tri hien tai chua den mot trang: doc luot qua, vi fseek lam mat vung dem cua stdio
            if (!writing && at > pos && at - pos < 4096) {
                char skip[4096];
                size_t gap = (size_t)(at - pos);
                pos = std::fread(skip, 1, gap, f) == gap ? at : UINT64_MAX;
            }
            seek(at, false);
            if (std::fread(p, 1, len, f) != len) { pos = UINT64_MAX; throw std::runtime_error("loi doc ban ghi"); }
            pos = at + len;
            uint64_t a = at / 4096, b = (at + len - 1) / 4096;
            pages += b - a + (a != page);
            page = b;
        }
        void write(uint64_t at, const void* p, size_t len) {
            if (!len) return;
            seek(at, true);
            if (std::fwrite(p, 1, len, f) != len) { pos = UINT64_MAX; throw std::runtime_error("loi ghi tep ban ghi"); }
            pos = at + len;
        }
    } dat, txt;
    uint32_t n = 0;
    uint64_t textEnd = 0;
};

}  // namespace logs
