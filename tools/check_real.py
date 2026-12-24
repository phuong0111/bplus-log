#!/usr/bin/env python3
"""Doi chieu ket qua cua logidx voi mot lan quet DOC LAP tren tep log goc (khong dung convert.py).

    python3 -I tools/check_real.py <logidx> <bo> <prefix> <tep_log_goc>...        bo = bgl | hdfs | ssh | nasa

Voi moi truy van mau: find so sanh tung ban ghi (thoi gian, muc, nguon, thong diep), count so tong,
hist so tung khung, top so tung gia tri. Truy van nao viet duoc bang SQL thi chay ca cau SQL tuong ung va so voi cung lan
quet do. Rieng cac truong chinh (block, node, ip, url...) thi so so ban ghi cua
MOI gia tri trong tep, khong chi mot mau. Gia tri truong duoc gop khoang trang, gia tri rong khong tinh la truong.
Voi nasa con kiem tra tep sinh ra: khong ban ghi nao chua ten may khach cua chinh no, khong con dia chi email, va
chu trung ten mot may khach chi duoc nam trong dong yeu cau (vd /elv/TITAN/titan.gif, /spacelink.msfc.nasa.gov).
"""
import gzip
import os
import re
import subprocess
import sys
import tempfile
from calendar import timegm
from collections import Counter
from multiprocessing import Pool
from time import gmtime, strftime

WORD = re.compile(r'[a-z0-9_][a-z0-9_.-]*')
IP = re.compile(r'(?<![A-Za-z0-9_])\d{1,3}(?:\.\d{1,3}){3}(?![A-Za-z0-9_])')
MONTHS = 'Jan Feb Mar Apr May Jun Jul Aug Sep Oct Nov Dec'.split()
LEVELS = ['INFO', 'WARN', 'ERROR', 'CRITICAL']


def safe(s):
    return ''.join(c if c.isascii() and (c.isalnum() or c in '._$-') else '_' for c in s) or 'unknown'


# ------------------------------------------------ doc tung bo log goc -> (ts, muc, nguon, thong diep, {truong: [gia tri]})
def read_bgl(line):
    p = line.split(' ', 9)
    lv = {'INFO': 0, 'WARNING': 1, 'ERROR': 2, 'SEVERE': 2, 'FATAL': 3, 'FAILURE': 3}.get(p[8] if len(p) > 8 else '')
    if lv is None or not p[1].isdigit():
        return
    yield int(p[1]), lv, safe(p[7]), p[9] if len(p) > 9 else '', {'node': [p[3]], 'label': [p[0]] if p[0] != '-' else []}


DAYS = {}


def read_hdfs(line):
    day, tm, _, lv, comp, msg = (line.split(' ', 5) + [''])[:6]
    if day not in DAYS:
        DAYS[day] = timegm((2000 + int(day[:2]), int(day[2:4]), int(day[4:]), 0, 0, 0))
    ts = DAYS[day] + int(tm[:2]) * 3600 + int(tm[2:4]) * 60 + int(tm[4:])
    blocks = ['blk_' + re.match(r'-?\d+', x).group() for x in msg.split('blk_')[1:]] if 'blk_' in msg else []
    yield ts, {'INFO': 0, 'WARN': 1, 'ERROR': 2, 'FATAL': 3}[lv], safe(comp.removesuffix(':').removeprefix('dfs.')), msg, \
        {'block': blocks, 'ip': IP.findall(msg)}


def read_ssh(line):
    mon, day, tm, _, proc, msg = line.split(None, 5)
    h, m, s = map(int, tm.split(':'))
    ts = timegm((2017 if mon == 'Dec' else 2018, MONTHS.index(mon) + 1, int(day), h, m, s))
    n = 1
    if msg.startswith('message repeated '):
        n = int(msg.split(' ')[2])
        msg = msg[msg.index('[ ') + 2:].rstrip()[:-1]
    lv = 0
    for bad in ('Failed password', 'nvalid user', 'authentication failure', 'POSSIBLE BREAK-IN',
                'Did not receive identification', 'Bad protocol', 'maximum authentication attempts'):
        lv = max(lv, bad in msg)
    if 'error:' in msg or 'fatal:' in msg:
        lv = 2
    f = {'ip': IP.findall(msg), 'event': [], 'user': []}
    if msg.startswith(('Failed ', 'Accepted ')) and ' for ' in msg and ' from ' in msg:
        f['event'] = ['failed' if msg[0] == 'F' else 'accepted']
        f['user'] = [msg.split(' for ', 1)[1].removeprefix('invalid user ').split(' from ')[0]]
    elif msg.startswith('Invalid user '):
        f['user'] = [msg[13:].split(' from ')[0]]
    for _ in range(n):
        yield ts, lv, proc.split('[')[0].rstrip(':'), msg, f


HOSTS = {}
IN_REQUEST = set()  # moi chu xuat hien trong cac dong yeu cau, sau khi thay email
EMAIL = re.compile(r'[A-Za-z0-9._-]+@[A-Za-z0-9-]+\.[A-Za-z0-9.-]+')


def chunks(s):
    return re.split(r'[^a-z0-9._*-]+', s.lower())


TOP_DIRS = set()


def nasa_parts(line):
    try:
        host, rest = line.split(' ', 1)
        when = rest[rest.index('[') + 1:rest.index(']')]
        a, b = rest.index('"'), rest.rindex('"')
        code, size = rest[b + 1:].split()[:2]
        req = rest[a + 1:b]
        if '"' in req or len(code) != 3 or not code.isdigit():
            return None
    except ValueError:
        return None
    if '@' in req:
        req = re.sub(r'[^\s/:<>?=&]*@[^\s/<>?&]+', 'email', req)
    w = req.split(' ')
    url = w[1] if len(w) > 1 else w[0]
    path = url.split('?')[0].lstrip('/')
    return host, when, req, code, size, url, (path.split('/')[0].lower() or 'root') if '/' in path else 'root'


def read_nasa(line):
    p = nasa_parts(line)
    if not p:
        return
    host, when, req, code, size, url, top = p
    d, mon, rest = when.split('/')
    y, h, m, s = rest.split(' ')[0].split(':')
    ts = timegm((int(y), MONTHS.index(mon) + 1, int(d), int(h), int(m), int(s))) + 4 * 3600  # tep ghi gio -0400
    hid = 'h%06d' % HOSTS.setdefault(host, len(HOSTS) + 1)
    IN_REQUEST.update(chunks(req))
    c = int(code)
    yield ts, 0 if c < 400 else 1 if c < 500 else 2, safe(top) if top in TOP_DIRS else 'other', \
        f'{code} {req} {size} {hid}', {'status': [code], 'url': [url], 'host': [hid]}


READ = {'bgl': read_bgl, 'hdfs': read_hdfs, 'ssh': read_ssh, 'nasa': read_nasa}
MAIN_FIELDS = {'bgl': ['node', 'label'], 'hdfs': ['block', 'ip'], 'ssh': ['ip', 'user', 'event'], 'nasa': ['status', 'url', 'host']}

# ------------------------------------------------------------ truy van mau: (lenh, tu, den, tham so rieng, dieu kien)
ALL = ('1990-01-01 00:00:00', '2030-01-01 00:00:00')
Q = {
    'hdfs': [
        ('find', *ALL, [], ['block=blk_3520557540227964233']),
        ('find', *ALL, [], ['block=blk_8846*']),
        ('find', '2008-11-10 00:00:00', '2008-11-10 11:59:59', [], ['block=blk_-11*', 'word=terminating']),
        ('find', '2008-11-09 21:00:00', '2008-11-09 21:29:59', [], ['ip=10.251.43.*', 'level>=WARN']),
        ('find', '2008-11-10 08:00:00', '2008-11-10 08:09:59', [], ['source=FSNamesystem', 'text=NameSystem.addStoredBlock: blockMap updated']),
        ('find', *ALL, [], ['word=java.io.ioexception', 'level>=WARN']),
        ('count', '2008-11-10 03:00:00', '2008-11-10 08:59:59', [], ['ip=10.250.*', 'word=received']),
        ('count', *ALL, [], ['text=Got exception while serving']),
        ('hist', '2008-11-10 00:00:00', '2008-11-10 23:59:59', ['60'], ['level>=WARN', 'word=exception']),
        ('hist', *ALL, ['720'], ['ip=10.251.43.21']),
        ('top', *ALL, ['ip', '10'], ['level>=WARN']),
        ('top', '2008-11-10 00:00:00', '2008-11-10 05:59:59', ['source', '9'], ['word=block']),
        ('find', *ALL, [], ['block=*884620*']),
        ('find', '2008-11-10 08:00:00', '2008-11-10 08:29:59', [], ['ip=*251.43.2*', 'level>=WARN']),
        ('count', *ALL, [], ['word=*xcepti*']),
        ('count', '2008-11-10 03:00:00', '2008-11-10 08:59:59', [], ['text=*Receiving blo*', 'ip=*.19.102*']),
        ('count', *ALL, [], ['block=*99*', 'level>=WARN']),
        ('hist', '2008-11-10 00:00:00', '2008-11-10 23:59:59', ['60'], ['text=*XCEPTION WHILE serv*']),
        ('top', *ALL, ['ip', '10'], ['block=*1234*']),
    ],
    'bgl': [
        ('find', *ALL, [], ['node=R00-M1-ND*']),
        ('find', *ALL, [], ['label=KERNDTLB', 'node=R30-M0*']),
        ('find', '2005-08-01 00:00:00', '2005-08-31 23:59:59', [], ['text=machine check interrupt', 'level>=CRITICAL']),
        ('find', '2005-06-10 00:00:00', '2005-06-20 23:59:59', [], ['source=APP', 'level>=CRITICAL', 'word=ciod', 'word=socket']),
        ('count', '2005-07-01 00:00:00', '2005-09-30 23:59:59', [], ['label=KERN*']),
        ('count', *ALL, [], ['node=R00-M1*', 'word=error']),
        ('hist', '2005-06-01 00:00:00', '2005-07-31 23:59:59', ['1440'], ['label=APPREAD']),
        ('hist', *ALL, ['10080'], ['word=parity', 'level>=INFO']),
        ('top', *ALL, ['label', '10'], []),
        ('top', '2005-06-01 00:00:00', '2005-06-30 23:59:59', ['node', '10'], ['label=KERNDTLB']),
        ('top', *ALL, ['source', '10'], ['word=error']),
        ('find', '2005-08-01 00:00:00', '2005-08-31 23:59:59', [], ['node=*M1-NC*', 'level>=ERROR']),
        ('count', *ALL, [], ['label=*TLB*']),
        ('count', *ALL, [], ['word=*arity*']),
        ('count', *ALL, [], ['word=*r0*']),
        ('count', *ALL, [], ['text=*: 0x0*', 'source=KERNEL']),
        ('hist', '2005-06-01 00:00:00', '2005-07-31 23:59:59', ['1440'], ['text=*ache parity err*']),
        ('top', *ALL, ['node', '10'], ['word=*ocket*']),
    ],
    'ssh': [
        ('find', *ALL, [], ['event=accepted']),
        ('find', '2017-12-10 00:00:00', '2017-12-12 23:59:59', [], ['event=failed', 'user=admin', 'ip=5.*']),
        ('find', *ALL, [], ['text=POSSIBLE BREAK-IN ATTEMPT', 'ip=173.234.31.186']),
        ('find', '2017-12-20 00:00:00', '2017-12-20 23:59:59', [], ['word=preauth', 'level>=ERROR']),
        ('count', *ALL, [], ['event=failed']),
        ('count', *ALL, [], ['word=password', 'user=root', 'ip=183.*']),
        ('hist', *ALL, ['1440'], ['event=failed', 'user=root']),
        ('hist', '2017-12-15 00:00:00', '2017-12-15 23:59:59', ['60'], ['event=failed']),
        ('top', *ALL, ['ip', '10'], ['event=failed']),
        ('top', '2017-12-12 00:00:00', '2017-12-18 23:59:59', ['user', '10'], ['event=failed']),
        ('top', *ALL, ['level', '4'], ['text=invalid user admin']),
        ('find', *ALL, [], ['event=accepted', 'ip=*.1*']),
        ('count', *ALL, [], ['ip=*62.140*']),
        ('count', *ALL, [], ['user=*dmi*', 'event=failed']),
        ('count', *ALL, [], ['word=*xceptio*']),
        ('count', *ALL, [], ['text=*port 22*']),
        ('hist', '2017-12-15 00:00:00', '2017-12-15 23:59:59', ['60'], ['text=*ENTICATION FAIL*']),
        ('top', *ALL, ['user', '10'], ['ip=*3.62.14*', 'event=failed']),
    ],
    'nasa': [
        ('find', '1995-07-05 00:00:00', '1995-07-05 23:59:59', [], ['status=404', 'source=shuttle']),
        ('find', *ALL, [], ['host=h000492']),
        ('find', *ALL, [], ['status=5*', 'url=/shuttle/*']),
        ('find', '1995-08-10 00:00:00', '1995-08-20 23:59:59', [], ['level>=WARN', 'text=apollo 13']),
        ('count', *ALL, [], ['status=404']),
        ('count', '1995-07-10 00:00:00', '1995-07-20 23:59:59', [], ['url=/shuttle/missions/sts-70/*', 'status=200']),
        ('hist', '1995-07-13 00:00:00', '1995-07-13 23:59:59', ['60'], ['url=/shuttle/missions/sts-70/*']),
        ('hist', *ALL, ['10080'], ['status=404']),
        ('top', *ALL, ['url', '10'], ['status=404']),
        ('top', '1995-07-13 00:00:00', '1995-07-13 23:59:59', ['host', '10'], ['source=shuttle']),
        ('top', *ALL, ['source', '10'], ['word=mpg']),
        ('find', '1995-07-05 00:00:00', '1995-07-05 23:59:59', [], ['url=*pollo-13*', 'level>=WARN']),
        ('count', *ALL, [], ['url=*.mpg*', 'status=200']),
        ('count', *ALL, [], ['word=*atellit*']),
        ('count', '1995-08-01 04:00:00', '1995-08-05 03:59:59', [], ['text=*sts-7*']),
        ('count', *ALL, [], ['url=*%20*']),
        ('hist', '1995-07-13 00:00:00', '1995-07-13 23:59:59', ['60'], ['url=*sts-70*']),
        ('top', *ALL, ['url', '10'], ['url=*count*', 'level>=WARN']),
    ],
}


def seconds(s):
    return timegm((int(s[:4]), int(s[5:7]), int(s[8:10]), int(s[11:13]), int(s[14:16]), int(s[17:19])))


def matcher(conds):
    """Tra ve ham (muc, nguon, thong diep, truong) -> bool; re nhat truoc, thong diep sau cung"""
    fs, words, parts = [], [], []
    for c in conds:
        k, v = c.split('=', 1)
        if k == 'level>':
            fs.append(lambda l, s, m, f, v=LEVELS.index(v): l >= v)
        elif k == 'source':
            fs.append(lambda l, s, m, f, v=v: s == v)
        elif k in ('word', 'text') and v.startswith('*'):
            parts.append(v[1:-1].lower())
        elif k in ('word', 'text'):
            words.append([w.rstrip('.-') for w in WORD.findall(v.lower())])
        elif v.startswith('*'):
            fs.append(lambda l, s, m, f, k=k, v=v[1:-1]: any(v in x for x in f[k]))
        elif v.endswith('*'):
            fs.append(lambda l, s, m, f, k=k, v=v[:-1]: any(x.startswith(v) for x in f[k]))
        else:
            fs.append(lambda l, s, m, f, k=k, v=v: v in f[k])

    def ok(l, s, m, f):
        if not all(g(l, s, m, f) for g in fs):
            return False
        if parts and not all(p in ' '.join(m.split()).lower() for p in parts):
            return False
        if words:
            low = m.lower()
            if not all(w in low for p in words for w in p):
                return False
            t = [w.rstrip('.-') for w in WORD.findall(low)]
            return all(any(t[i:i + len(p)] == p for i in range(len(t))) for p in words)
        return True
    return ok


def scan(args):
    """Quet mot doan [lo, hi) cua tep goc, tra ve ket qua rieng phan cua moi truy van"""
    ds, path, lo, hi = args
    plan = [(q[0], seconds(q[1]), seconds(q[2]), q[3], matcher(q[4])) for q in Q[ds]]
    res = [Counter() for _ in plan]
    allv = {k: Counter() for k in MAIN_FIELDS[ds]}
    n = 0
    f = gzip.open(path, 'rb') if path.endswith('.gz') else open(path, 'rb')
    if lo:
        f.seek(lo - 1)
        f.readline()
    pos = f.tell()
    for raw in f:
        if pos >= hi:
            break
        pos += len(raw)
        for ts, lv, src, msg, fl in READ[ds](raw.decode('latin-1').rstrip('\n')):
            n += 1
            fl = {k: [y for y in (' '.join(x.split()) for x in v) if y] for k, v in fl.items()}
            for k, c in allv.items():
                for v in set(fl[k]):
                    c[v] += 1
            for (cmd, a, b, extra, ok), r in zip(plan, res):
                if ts < a or ts > b or not ok(lv, src, msg, fl):
                    continue
                if cmd == 'find':
                    r[strftime('%Y-%m-%d %H:%M:%S', gmtime(ts)), LEVELS[lv], src, ' '.join(msg.split())] += 1
                elif cmd == 'count':
                    r['n'] += 1
                elif cmd == 'hist':
                    w = int(extra[0]) * 60
                    r[strftime('%Y-%m-%d %H:%M:%S', gmtime(a + (ts - a) // w * w))] += 1
                else:
                    for v in {src} if extra[0] == 'source' else {LEVELS[lv]} if extra[0] == 'level' else set(fl[extra[0]]):
                        r[v] += 1
    f.close()
    return n, res, allv


def logidx(*args):
    p = subprocess.run([EXE, *args], capture_output=True)
    if p.returncode:
        sys.exit(f'logidx {args}: {p.stderr.decode()}')
    lines = p.stdout.decode('utf-8').split('\n')
    return [x for x in lines if x and not x.startswith('-- ')], [x[3:] for x in lines if x.startswith('-- ')]


BAD = 0


def report(ok, what, detail=''):
    global BAD
    BAD += not ok
    print(('DUNG  ' if ok else 'SAI   ') + what + (f'   | {detail}' if detail else ''), flush=True)


def compare(q, want, prefix):
    cmd, a, b, extra, conds = q
    name = f'{cmd} [{a} .. {b}] {" ".join(extra + conds)}'
    if cmd == 'find':
        out, info = logidx('find', prefix, a, b, *conds, '9999999')
        got = Counter()
        for x in out:
            x = re.sub(r'(  \[[a-z]+=[^\]]*\])+$', '', x)
            p = x[20:].split(' ', 2)
            got[x[:19], p[0], p[1], p[2] if len(p) > 2 else ''] += 1
        ordered = [x[:19] for x in out] == sorted(x[:19] for x in out)
        report(got == want and ordered, name, f'{sum(want.values())} ban ghi; {info[1]}')
    elif cmd == 'count':
        _, info = logidx('count', prefix, a, b, *conds)
        report(int(info[0].split()[0]) == want['n'], name, f"{want['n']}; {info[1]}")
    elif cmd == 'hist':
        out, info = logidx('hist', prefix, a, b, *extra, *conds)
        report({x[:19]: int(x[19:]) for x in out} == dict(want), name, f'{len(want)} khung; {info[1]}')
    else:
        out, info = logidx('top', prefix, a, b, *extra, *conds)
        got = [(int(x.split('\t')[0]), x.split('\t')[1]) for x in out]
        best = sorted(want.values(), reverse=True)[:int(extra[1])]
        ok = [c for c, _ in got] == best and all(want[v] == c for c, v in got) and f'/{len(want)} gia tri' in info[0]
        report(ok, name, f'{len(want)} gia tri khac nhau; {info[1]}')


def to_sql(q):
    """Cau SQL tuong ung, hoac None neu khong viet duoc (tim ca tu / cum tu, khung khac phut / gio / ngay)"""
    cmd, a, b, extra, conds = q
    where = [f"time BETWEEN '{a}' AND '{b}'"]
    for c in conds:
        k, v = c.split('=', 1)
        if '%' in v or "'" in v or k in ('word', 'text') and not v.startswith('*'):
            return None
        if k in ('word', 'text'):
            where.append(f"msg LIKE '%{v[1:-1]}%'")
        elif k == 'level>':
            where.append(f"level >= '{v}'")
        else:
            where.append(f"{k} LIKE '{v.replace('*', '%')}'" if '*' in v else f"{k} = '{v}'")
    tail = 'FROM t WHERE ' + ' AND '.join(where)
    if cmd == 'find':
        return 'SELECT time, level, source, msg ' + tail
    if cmd == 'count':
        return 'SELECT COUNT(*) ' + tail
    if cmd == 'hist':
        fn = {'1': 'MINUTE(time)', '60': 'HOUR(time)', '1440': 'DAY(time)'}.get(extra[0])
        return fn and f'SELECT {fn}, COUNT(*) {tail} GROUP BY {fn}'
    return f'SELECT {extra[0]}, COUNT(*) {tail} GROUP BY {extra[0]} ORDER BY COUNT(*) DESC LIMIT {extra[1]}'


def compare_sql(q, want, db):
    s = to_sql(q)
    if not s:
        return
    out, _ = logidx('sql', db, s)
    rows = [[y.strip() for y in x.split(' | ', 3 if q[0] == 'find' else 1)] for x in out[2:]]  # bo dong ten cot va dong ke
    if q[0] == 'find':
        ok = Counter((r[0], r[1], r[2], ' '.join(r[3].split())) for r in rows) == want
    elif q[0] == 'count':
        ok = int(rows[0][0]) == want['n']
    elif q[0] == 'hist':
        ok = {(r[0] + ' 00:00:00')[:19]: int(r[1]) for r in rows} == dict(want)
    else:
        ok = [int(r[1]) for r in rows] == sorted(want.values(), reverse=True)[:int(q[3][1])] and all(want[r[0]] == int(r[1]) for r in rows)
    report(ok, 'SQL: ' + s)


def main():
    global EXE
    if len(sys.argv) < 5 or sys.argv[2] not in Q:
        sys.exit(__doc__)
    EXE, ds, prefix, paths = os.path.abspath(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4:]
    if ds == 'nasa':  # 15 thu muc cap 1 pho bien nhat giu ten rieng
        cnt = Counter()
        for p in paths:
            with gzip.open(p, 'rt', encoding='latin-1', newline='\n') as f:
                for line in f:
                    x = nasa_parts(line.rstrip('\n'))
                    if x:
                        cnt[x[6]] += 1
        TOP_DIRS.update(k for k, _ in cnt.most_common(15))
    jobs = []
    for p in paths:
        size = os.path.getsize(p)
        k = 8 if ds in ('hdfs', 'bgl') else 1
        jobs += [(ds, p, size * i // k, size * (i + 1) // k if k > 1 else 1 << 62) for i in range(k)]
    if len(jobs) > 2:
        with Pool(8) as pool:
            parts = pool.map(scan, jobs, chunksize=1)
    else:
        parts = [scan(j) for j in jobs]  # nasa: ma may khach phu thuoc thu tu dong
    n = sum(p[0] for p in parts)
    _, info = logidx('count', prefix, *ALL)
    print(f'== {ds}: {n} ban ghi trong log goc')
    _, info = logidx('count', prefix, *ALL, 'level>=INFO')
    report(int(info[0].split()[0]) == n, 'tong so ban ghi', info[0])
    with tempfile.TemporaryDirectory() as db:
        logidx('sql', db, f"CREATE TABLE t FROM '{prefix}'")
        for i, q in enumerate(Q[ds]):
            want = sum((p[1][i] for p in parts), Counter())
            compare(q, want, prefix)
            compare_sql(q, want, db)
    for k in MAIN_FIELDS[ds]:
        want = Counter()
        for p in parts:
            want.update(p[2][k])
        out, _ = logidx('top', prefix, *ALL, k, '99999999')
        got = {x.split('\t')[1]: int(x.split('\t')[0]) for x in out}
        report(got == dict(want), f'so ban ghi cua MOI gia tri truong {k}', f'{len(want)} gia tri')
    if ds == 'nasa':  # khong tep sinh ra nao duoc chua ten may khach that
        real = {h.lower() for h in HOSTS}
        name_of = {'h%06d' % i: h.lower() for h, i in HOSTS.items()}

        def names(s):
            return real.intersection(chunks(s))
        own = 0
        with open(prefix + '.txt', encoding='utf-8', newline='\n') as fh:
            for line in fh:
                own += name_of[line.rstrip('\n').rsplit('\thost=', 1)[1]] in names(line)
        report(own == 0, 'khong ban ghi nao chua ten may khach cua chinh no', f'{len(real)} ten da kiem tra, {own} dong vi pham')
        for f in [prefix + e for e in ('.txt', '.msg', '.terms', '.src')]:
            found, mail = set(), 0
            with open(f, 'rb') as fh:
                for line in fh:  # .msg va .terms co xen so nhi phan: chi xet cac doan van ban
                    for t in re.findall(rb'[\x20-\x7e\t]{8,}', line):
                        t = t.decode('ascii')
                        found |= names(t)
                        mail += EMAIL.search(t) is not None
            report(found <= IN_REQUEST and not mail, f'{os.path.basename(f)}: khong lo ten may khach, khong con email',
                   f'{len(found & IN_REQUEST)} chu trong dong yeu cau trung ten may; ngoai ra: {len(found - IN_REQUEST)}; email: {mail}')
    print(f'== {ds}: ' + ('TAT CA DEU DUNG' if not BAD else f'{BAD} muc SAI'))
    sys.exit(BAD > 0)


if __name__ == '__main__':
    main()
