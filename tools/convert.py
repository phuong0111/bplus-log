#!/usr/bin/env python3
"""Chuyen log thuc ve dinh dang chung cua logidx:

    YYYY-MM-DD HH:MM:SS MUC NGUON THONG_DIEP<TAB>truong=gia_tri<TAB>...        (thoi gian UTC)

MUC thuoc {INFO, WARN, ERROR, CRITICAL}; NGUON la mot tu khong dau cach. Thong diep giu nguyen, khong cat.
Cac truong rieng cua tung bo (dung cho dieu kien block=, ip=, status=... khi truy van):
    bgl : node, label (nhan canh bao, chi co o dong canh bao)
    hdfs: block, ip
    ssh : ip, user, event (failed | accepted)
    nasa: status, url, host (ten may khach duoc thay bang ma h000001, h000002...)

    python3 convert.py bgl   BGL.log                         > bgl.txt
    python3 convert.py hdfs  HDFS.log                        > hdfs.txt
    python3 convert.py nasa  NASA_access_log_Jul95.gz NASA_access_log_Aug95.gz > nasa.txt
    python3 convert.py ssh   SSH.log                         > ssh.txt

Bang anh xa muc do / nguon cua tung bo du lieu nam o dau moi ham ben duoi.
Thong ke (so dong doc, so dong bo qua) in ra stderr.
"""
import gzip
import re
import sys
from collections import Counter
from datetime import datetime, timedelta, timezone

UTC = timezone.utc


def fmt(dt):
    return dt.strftime('%Y-%m-%d %H:%M:%S')


def clean_src(s):
    return re.sub(r'[^A-Za-z0-9._$-]', '_', s) or 'unknown'


def opener(path):
    return gzip.open(path, 'rt', encoding='latin-1', errors='replace') if path.endswith('.gz') \
        else open(path, encoding='latin-1', errors='replace')


def emit(out, ts, lvl, src, msg, fields=()):
    msg = ' '.join(msg.split())  # mot dong, khong tab
    tail = ''
    for k, v in dict.fromkeys(fields):  # bo truong lap, giu thu tu
        v = ' '.join(v.split())
        if v:
            tail += f'\t{k}={v}'
    out.write(f'{ts} {lvl} {src} {msg}{tail}\n')


# ---------------------------------------------------------------- BGL (Loghub)
# "- 1117838570 2005.06.03 R02-M1-N0-C:J12-U11 2005-06-03-15.42.50.363779 R02-M1-N0-C:J12-U11 RAS KERNEL INFO msg"
#  nhan | epoch giay | ngay | nut | thoi diem day du | nut | loai | THANH PHAN | MUC | thong diep
# Muc goc (6 muc) -> 4 muc: INFO->INFO, WARNING->WARN, ERROR/SEVERE->ERROR, FATAL/FAILURE->CRITICAL
BGL_LEVEL = {'INFO': 'INFO', 'WARNING': 'WARN', 'ERROR': 'ERROR', 'SEVERE': 'ERROR',
             'FATAL': 'CRITICAL', 'FAILURE': 'CRITICAL'}


def bgl(paths, out, stat):
    for p in paths:
        for line in opener(p):
            f = line.rstrip('\n').split(' ', 9)
            stat['read'] += 1
            if len(f) < 9 or f[8] not in BGL_LEVEL or not f[1].isdigit():
                stat['skip'] += 1
                continue
            ts = datetime.fromtimestamp(int(f[1]), UTC)
            fields = [('node', f[3])]
            if f[0] != '-':
                fields.append(('label', f[0]))
            emit(out, fmt(ts), BGL_LEVEL[f[8]], clean_src(f[7]), f[9] if len(f) > 9 else '', fields)


# --------------------------------------------------------------- HDFS (Loghub)
# "081109 203518 143 INFO dfs.DataNode$DataXceiver: Receiving block ..."
#  yyMMdd HHmmss pid MUC thanh_phan: thong diep ; gio duoc coi la UTC (bo du lieu khong ghi mui gio)
# Nguon = thanh phan bo tien to "dfs." (vd dfs.DataNode$DataXceiver -> DataNode$DataXceiver)
HDFS_LEVEL = {'INFO': 'INFO', 'WARN': 'WARN', 'ERROR': 'ERROR', 'FATAL': 'CRITICAL'}
BLOCK_RE = re.compile(r'blk_-?\d+')
IP_RE = re.compile(r'\b\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}\b')


def hdfs(paths, out, stat):
    for p in paths:
        for line in opener(p):
            f = line.rstrip('\n').split(' ', 5)
            stat['read'] += 1
            if len(f) < 5 or f[3] not in HDFS_LEVEL or len(f[0]) != 6 or len(f[1]) != 6:
                stat['skip'] += 1
                continue
            d, t = f[0], f[1]
            ts = f'20{d[0:2]}-{d[2:4]}-{d[4:6]} {t[0:2]}:{t[2:4]}:{t[4:6]}'
            comp = f[4].rstrip(':')
            if comp.startswith('dfs.'):
                comp = comp[4:]
            msg = f[5] if len(f) > 5 else ''
            fields = [('block', b) for b in BLOCK_RE.findall(msg)] + [('ip', i) for i in IP_RE.findall(msg)]
            emit(out, ts, HDFS_LEVEL[f[3]], clean_src(comp), msg, fields)


# ---------------------------------------------------- NASA-HTTP (LBL Internet Traffic Archive)
# 'host - - [01/Jul/1995:00:00:01 -0400] "GET /history/apollo/ HTTP/1.0" 200 6245'
# Muc tu ma trang thai HTTP: 1xx-3xx -> INFO, 4xx -> WARN, 5xx -> ERROR (khong co CRITICAL)
# Trang ITA de nghi khong phan tich qua muc luu luong chung, nen ten / dia chi may khach duoc thay bang ma
# theo thu tu xuat hien; bang doi ma KHONG duoc luu lai. Mot so trinh duyet gui kem dia chi email cua nguoi dung
# trong dong yeu cau ("... HTTP/1.0From: <ten@may>"), co khi lo ca ten may khach -> thay bang chu "email".
# Nguon = thu muc cap 1 cua duong dan (/shuttle/... -> shuttle; tep o goc -> root);
#         15 thu muc pho bien nhat giu nguyen ten, con lai gop vao "other"
NASA_RE = re.compile(r'^(\S+) \S+ \S+ \[(\d\d)/(\w\w\w)/(\d{4}):(\d\d):(\d\d):(\d\d) ([+-]\d{4})\] "([^"]*)" (\d{3}) (\S+)')
NASA_EMAIL = re.compile(r'[^\s/:<>?=&]*@[^\s/<>?&]+')
MON = {m: i + 1 for i, m in enumerate(['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'])}


def nasa_seg(req):
    parts = req.split(' ')
    path = parts[1] if len(parts) > 1 else parts[0]
    path = path.split('?')[0].lstrip('/')
    segs = path.split('/')
    if len(segs) <= 1:
        return 'root'
    return segs[0].lower() or 'root'


def nasa(paths, out, stat):
    cnt = Counter()
    for p in paths:  # lan 1: dem thu muc cap 1
        for line in opener(p):
            m = NASA_RE.match(line)
            if m:
                cnt[nasa_seg(m.group(9))] += 1
    keep = {s for s, _ in cnt.most_common(15)}
    code_of = {}
    for p in paths:  # lan 2: chuyen doi
        for line in opener(p):
            stat['read'] += 1
            m = NASA_RE.match(line)
            if not m or m.group(3) not in MON:
                stat['skip'] += 1
                continue
            host, dd, mon, yy, hh, mi, ss, tz, req, code, size = m.groups()
            local = datetime(int(yy), MON[mon], int(dd), int(hh), int(mi), int(ss))
            off = (1 if tz[0] == '+' else -1) * (int(tz[1:3]) * 60 + int(tz[3:5]))
            ts = (local - timedelta(minutes=off)).replace(tzinfo=UTC)
            req = NASA_EMAIL.sub('email', req)
            c = int(code)
            lvl = 'INFO' if c < 400 else ('WARN' if c < 500 else 'ERROR')
            seg = nasa_seg(req)
            src = clean_src(seg if seg in keep else 'other')
            hid = code_of.setdefault(host, f'h{len(code_of) + 1:06d}')
            parts = req.split(' ')
            url = parts[1] if len(parts) > 1 else parts[0]
            emit(out, fmt(ts), lvl, src, f'{code} {req} {size} {hid}', [('status', code), ('url', url), ('host', hid)])


# ----------------------------------------------------------- OpenSSH (Loghub)
# "Dec 10 06:55:46 LabSZ sshd[24200]: Invalid user webmaster from 173.234.31.186"
# Tep khong ghi nam: tu 10/12 den 07/01 (28,4 ngay) -> thang 12 la 2017, thang 1 la 2018 (theo ngay tep, 07/01/2018).
# Log OpenSSH khong co truong muc do; nhom gan muc theo QUY TAC tren thong diep:
#   ERROR : "error:", "fatal:"
#   WARN  : Failed password, Invalid user, invalid user, authentication failure, POSSIBLE BREAK-IN,
#           Did not receive identification, Bad protocol, maximum authentication attempts
#   INFO  : con lai (Accepted, session opened/closed, Received disconnect, Connection closed...)
# syslog gop dong lap: "message repeated 5 times: [ X ]" -> ghi lai thanh 5 ban ghi X de dem dung so lan thu.
# event = failed ("Failed password for ... from ...") | accepted ("Accepted password for ... from ...")
SSH_RE = re.compile(r'^(\w\w\w)\s+(\d+) (\d\d):(\d\d):(\d\d) \S+ (\w+)(?:\[\d+\])?: (.*)$')
SSH_WARN = ('Failed password', 'Invalid user', 'invalid user', 'authentication failure', 'POSSIBLE BREAK-IN',
            'Did not receive identification', 'Bad protocol', 'maximum authentication attempts')

SSH_REPEAT = re.compile(r'^message repeated (\d+) times: \[ (.*)\]$')
SSH_FAILED = re.compile(r'^Failed \S+ for (?:invalid user )?(.*?) from (\S+) port')
SSH_ACCEPTED = re.compile(r'^Accepted \S+ for (\S+) from (\S+)')
SSH_INVALID = re.compile(r'^Invalid user (.*?) from (\S+)')


def ssh(paths, out, stat):
    for p in paths:
        for line in opener(p):
            stat['read'] += 1
            m = SSH_RE.match(line.rstrip('\n'))
            if not m or m.group(1) not in MON:
                stat['skip'] += 1
                continue
            mon, dd, hh, mi, ss, proc, msg = m.groups()
            times, rep = 1, SSH_REPEAT.match(msg.rstrip())
            if rep:
                times, msg = int(rep.group(1)), rep.group(2)
            year = 2017 if MON[mon] == 12 else 2018
            ts = datetime(year, MON[mon], int(dd), int(hh), int(mi), int(ss))
            if 'error:' in msg or 'fatal:' in msg:
                lvl = 'ERROR'
            elif any(k in msg for k in SSH_WARN):
                lvl = 'WARN'
            else:
                lvl = 'INFO'
            fields = []
            for name, rx in (('failed', SSH_FAILED), ('accepted', SSH_ACCEPTED), ('', SSH_INVALID)):
                e = rx.match(msg)
                if e:
                    fields += [('event', name), ('user', e.group(1))]
            fields += [('ip', i) for i in IP_RE.findall(msg)]
            for _ in range(times):
                emit(out, fmt(ts), lvl, clean_src(proc), msg, fields)
            stat['extra'] += times - 1


if __name__ == '__main__':
    if len(sys.argv) < 3 or sys.argv[1] not in ('bgl', 'hdfs', 'nasa', 'ssh'):
        sys.exit(__doc__)
    stat = Counter()
    out = sys.stdout
    {'bgl': bgl, 'hdfs': hdfs, 'nasa': nasa, 'ssh': ssh}[sys.argv[1]](sys.argv[2:], out, stat)
    print(f"{sys.argv[1]}: doc {stat['read']} dong, bo qua {stat['skip']} dong khong hop le"
          + (f", them {stat['extra']} ban ghi tu dong lap" if stat['extra'] else ''), file=sys.stderr)
