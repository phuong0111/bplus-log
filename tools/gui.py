#!/usr/bin/env python3
"""Giao dien trinh duyet cho logidx sql.

    python3 tools/gui.py ./logidx <thu_muc_co_so_du_lieu> [--port 8710] [--no-browser]

trinh duyet  <-- HTTP, chi 127.0.0.1 -->  gui.py  <-- stdin / stdout -->  logidx sql <thu_muc> --json

Tep nay khong tu tinh ket qua nao: no chuyen cau lenh cho logidx va chuyen cau tra loi ve trang tools/gui.html.
Chi co MOT tien trinh logidx chay suot, vi INSERT va DELETE nam trong RAM cua no cho den khi SAVE.
"""
import argparse
import hmac
import json
import os
import re
import secrets
import subprocess
import sys
import threading
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PAGE = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gui.html')
DEFAULT_LIMIT = 1000   # them vao cau SELECT khong co LIMIT
MAX_LIMIT = 10000      # nhieu hon thi trinh duyet hien khong noi
MAX_BODY = 1 << 20
CONFIRM = {'delete', 'save'}  # logidx chi xoa hoac ghi tep khi tu DAU TIEN cua cau lenh la mot trong hai tu nay


class UserError(Exception):
    """Loi bao thang cho nguoi dung"""


def split(text):
    """Tach tai dau ';' ngoai chuoi. Chuoi chua dong phai bi chan o day, neu khong logidx se cho mai phan con lai."""
    out, start, inside = [], 0, False
    for i, c in enumerate(text):
        if c == "'":
            inside = not inside
        elif c == ';' and not inside:
            out.append(text[start:i])
            start = i + 1
    if inside:
        raise UserError("Câu lệnh thiếu dấu nháy đơn đóng (').")
    out.append(text[start:])
    return [x.strip() for x in out if x.strip()]


def first_word(statement):
    m = re.match(r'[A-Za-z_]+', statement)
    return m.group().lower() if m else ''


def with_limit(statement):
    """(cau lenh, da them LIMIT hay chua)"""
    if first_word(statement) != 'select':
        return statement, False
    m = re.search(r'\blimit\b\s*(\d*)', re.sub(r"'[^']*'", "''", statement), re.I)
    if not m:
        return f'{statement} LIMIT {DEFAULT_LIMIT}', True
    if m.group(1) and int(m.group(1)) > MAX_LIMIT:
        raise UserError(f'Trang này hiện tối đa {MAX_LIMIT} dòng, hãy giảm LIMIT.')
    return statement, False


class Engine:
    """Tien trinh logidx; moi cau lenh gui di nhan lai dung mot dong JSON"""

    def __init__(self, exe, db):
        self.cmd = [exe, 'sql', db, '--json']
        self.lock = threading.Lock()
        self.unsaved = ''
        self.warned = False  # da nhac ve cac thay doi chua luu hien co
        self.start()

    def start(self):
        # Nhom tien trinh rieng: Ctrl-C o cua so lenh khong tat logidx khi con thay doi chua luu
        own = {'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP} if os.name == 'nt' else {'start_new_session': True}
        self.p = subprocess.Popen(self.cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, **own)

    def ask(self, statement):
        try:
            self.p.stdin.write(statement.encode('utf-8') + b';\n')
            self.p.stdin.flush()
            line = self.p.stdout.readline()
        except OSError:
            line = b''
        if not line:
            code, lost = self.p.wait(), self.unsaved
            self.unsaved = ''
            self.start()
            raise UserError(f'logidx đã dừng (mã {code}) và được mở lại.' + (f' Thay đổi chưa lưu của bảng {lost} đã mất.' if lost else ''))
        r = json.loads(line.decode('utf-8', 'replace'))  # log co the chua byte khong phai UTF-8
        self.unsaved = r['unsaved']
        self.warned = self.warned and bool(self.unsaved)
        return r

    def run(self, text, confirmed, single):
        """Chay lan luot cac cau lenh, dung o cau dau tien bi loi. single: bieu do chi duoc gui dung mot cau SELECT"""
        plan = [(s, *with_limit(s)) for s in split(text)]
        if not plan:
            raise UserError('Chưa có câu lệnh nào.')
        if single and (len(plan) > 1 or first_word(plan[0][0]) != 'select'):
            raise UserError('Ô điều kiện chỉ nhận phần sau WHERE của một câu SELECT, không có dấu chấm phẩy.')
        risky = [s for s, _, _ in plan if first_word(s) in CONFIRM]
        if risky and not confirmed:
            return {'confirm': risky}
        results = []
        with self.lock:
            for original, statement, added in plan:
                r = self.ask(statement)
                r['sql'] = original
                r['limited'] = DEFAULT_LIMIT if added and len(r['rows']) == DEFAULT_LIMIT else 0
                results.append(r)
                if r['error']:
                    break
        return {'results': results}

    def close(self):
        self.p.stdin.close()
        self.p.wait()


class Handler(BaseHTTPRequestHandler):
    engine = key = hosts = None

    def log_message(self, *args):
        pass

    def reply(self, code, body, kind, extra=()):
        self.send_response(code)
        for k, v in (('Content-Type', kind + '; charset=utf-8'), ('Content-Length', str(len(body))), ('Cache-Control', 'no-store'),
                     ('X-Content-Type-Options', 'nosniff'), ('Referrer-Policy', 'no-referrer'), *extra):
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def allowed(self, key):
        """Ten may dung (chan trang web khac tro ten mien ve 127.0.0.1) va dung khoa cua lan chay nay"""
        return self.headers.get('Host') in self.hosts and hmac.compare_digest(key.encode(), self.key.encode())

    def do_GET(self):
        path, _, query = self.path.partition('?')
        if path != '/' or not self.allowed(query.removeprefix('key=')):
            return self.reply(403, 'Hãy mở đúng địa chỉ mà gui.py in ra trong cửa sổ lệnh.'.encode(), 'text/plain')
        nonce = secrets.token_urlsafe(16)
        with open(PAGE, encoding='utf-8') as f:
            body = f.read().replace('NONCE', nonce).encode()
        policy = f"default-src 'none'; script-src 'nonce-{nonce}'; style-src 'unsafe-inline'; connect-src 'self'; img-src data:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'"
        self.reply(200, body, 'text/html', [('Content-Security-Policy', policy)])

    def do_POST(self):
        if self.path != '/sql' or not self.allowed(self.headers.get('X-Key', '')):
            return self.reply(403, b'{"error": "Kh\\u00f4ng \\u0111\\u01b0\\u1ee3c ph\\u00e9p."}', 'application/json')
        try:
            size = int(self.headers.get('Content-Length', 0))
            if not 0 < size <= MAX_BODY:
                while size > 0 and (part := self.rfile.read(min(size, 65536))):
                    size -= len(part)  # khong doc het thi trinh duyet bao mat ket noi thay vi loi duoi day
                raise UserError('Câu lệnh rỗng hoặc quá dài.')
            q = json.loads(self.rfile.read(size))
            if not isinstance(q, dict) or not isinstance(q.get('sql'), str):
                raise UserError('Yêu cầu sai định dạng.')
            answer = self.engine.run(q['sql'], q.get('confirm') is True, q.get('single') is True)
        except UserError as e:
            answer = {'error': str(e)}
        except ValueError:
            answer = {'error': 'Yêu cầu sai định dạng.'}
        answer['unsaved'] = self.engine.unsaved
        self.reply(200, json.dumps(answer, ensure_ascii=False).encode('utf-8', 'replace'), 'application/json')


class Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = os.name != 'nt'  # tren Windows, co nay cho hai chuong trinh cung giu mot cong


def main():
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(errors='replace')  # cua so lenh cua Windows co the khong co du chu tieng Viet
    a = argparse.ArgumentParser(description='Giao diện trình duyệt cho logidx sql')
    a.add_argument('exe', help='chương trình logidx đã biên dịch')
    a.add_argument('db', help='thư mục cơ sở dữ liệu (tạo mới khi có bảng đầu tiên)')
    a.add_argument('--port', type=int, default=8710)
    a.add_argument('--no-browser', action='store_true', help='không tự mở trình duyệt')
    a = a.parse_args()
    exe = os.path.abspath(a.exe)
    if os.name == 'nt' and not os.path.isfile(exe):
        exe += '.exe'  # g++ tren Windows tao logidx.exe
    if not os.path.isfile(exe):
        sys.exit(f'Không có {a.exe}, hãy biên dịch: g++ -std=c++17 -O2 main.cpp -o logidx')
    try:
        server = Server(('127.0.0.1', a.port), Handler)
    except OSError as e:
        sys.exit(f'Không mở được cổng {a.port} ({e.strerror}); hãy tắt chương trình đang dùng nó hoặc chọn --port khác.')
    port = server.server_address[1]
    try:
        Handler.engine = engine = Engine(exe, a.db)
    except OSError as e:
        sys.exit(f'Không chạy được {a.exe}: {e.strerror}')
    Handler.key = secrets.token_urlsafe(24)
    Handler.hosts = {f'127.0.0.1:{port}', f'localhost:{port}'}
    url = f'http://127.0.0.1:{port}/?key={Handler.key}'
    print(f'Mở trong trình duyệt: {url}\nNhấn Ctrl-C để dừng.', flush=True)
    if not a.no_browser:
        webbrowser.open(url)
    while True:
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        try:
            if engine.lock.locked():
                print('\nĐang chờ câu lệnh chạy xong; nhấn Ctrl-C lần nữa để dừng ngay.', flush=True)
            # Cau lenh dang chay co the dang sua du lieu; khi dung thi giu khoa luon. Cho tung doan vi tren Windows Ctrl-C khong ngat duoc acquire()
            while not engine.lock.acquire(timeout=0.5):
                pass
        except KeyboardInterrupt:
            break
        if not engine.unsaved or engine.warned:
            break
        print(f'\nBảng {engine.unsaved} còn thay đổi chưa lưu. Hãy chạy SAVE trên trang, hoặc nhấn Ctrl-C lần nữa để bỏ.', flush=True)
        engine.warned = True
        engine.lock.release()
    server.server_close()
    engine.close()


if __name__ == '__main__':
    main()
