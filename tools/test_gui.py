#!/usr/bin/env python3
"""Kiem thu tools/gui.py voi mot co so du lieu nho trong thu muc tam.

    python3 tools/test_gui.py ./logidx
"""
import http.client
import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
import gui  # noqa: E402

EXE = ''
# Windows khong gui duoc Ctrl-C bang send_signal: phai gan vao cua so lenh cua tien trinh do
SEND_CTRL_C = '''
import ctypes, sys
k = ctypes.windll.kernel32
k.FreeConsole()
sys.exit(not (k.AttachConsole(int(sys.argv[1])) and k.SetConsoleCtrlHandler(None, 1) and k.GenerateConsoleCtrlEvent(0, 0)))
'''
NASTY = '<img src=x onerror=alert(1)> | "quote" \\ back'


class Split(unittest.TestCase):
    def test_statements(self):
        self.assertEqual(gui.split("SELECT 1;\n INSERT 'a;b''c;' ; "), ['SELECT 1', "INSERT 'a;b''c;'"])
        self.assertEqual(gui.split(' ;; \n'), [])
        with self.assertRaises(gui.UserError):
            gui.split("SELECT * FROM t WHERE msg LIKE '%can't%'; SAVE")

    def test_limit(self):
        self.assertEqual(gui.with_limit('SELECT * FROM t'), ('SELECT * FROM t LIMIT 1000', True))
        self.assertEqual(gui.with_limit('select * from t Limit 5'), ('select * from t Limit 5', False))
        self.assertTrue(gui.with_limit("SELECT * FROM t WHERE msg LIKE '%limit 5%'")[1])  # chu limit trong chuoi khong tinh
        self.assertFalse(gui.with_limit('EXPLAIN SELECT * FROM t')[1])
        with self.assertRaises(gui.UserError):
            gui.with_limit('SELECT * FROM t LIMIT 11000000')


class Web(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.log = os.path.join(self.tmp.name, 'a.log')
        with open(self.log, 'wb') as f:
            for i in range(1500):
                f.write(f'2026-11-0{1 + i % 3} 0{i % 10}:00:00 {"ERROR" if i % 5 == 0 else "INFO"} app dong {i}\tip=10.0.0.{i % 7}\n'.encode())
            f.write(f'2026-11-04 00:00:00 WARN web {NASTY}\tip=<b>x</b>\n'.encode())
            f.write(b'2026-11-04 00:00:01 WARN web byte \xff\xfe hong\tip=9.9.9.9\n')
        self.db = os.path.join(self.tmp.name, 'db')
        self.start()
        r = self.sql(f"CREATE TABLE a FROM '{self.log}'")
        self.assertIn('1502 dong', r['results'][0]['notes'][0])

    def start(self):
        self.p = subprocess.Popen([sys.executable, '-B', os.path.join(HERE, 'gui.py'), EXE, self.db, '--port', '0', '--no-browser'],
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, encoding='utf-8',
                                  env={**os.environ, 'PYTHONIOENCODING': 'utf-8'},
                                  creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
        m = re.search(r'127\.0\.0\.1:(\d+)/\?key=(\S+)', self.p.stdout.readline())
        self.port, self.key = int(m.group(1)), m.group(2)

    def tearDown(self):
        if self.p.poll() is None:
            self.p.terminate()
        self.p.wait(10)
        self.p.stdout.close()
        for _ in range(50):  # Windows khong xoa duoc tep khi logidx chua kip dung
            try:
                return self.tmp.cleanup()
            except PermissionError:
                time.sleep(0.1)
        self.tmp.cleanup()

    def ctrl_c(self):
        if os.name == 'nt':
            subprocess.run([sys.executable, '-c', SEND_CTRL_C, str(self.p.pid)], check=True)
        else:
            self.p.send_signal(signal.SIGINT)

    def children(self):
        find = ['pgrep', '-P', str(self.p.pid)]
        if os.name == 'nt':
            find = ['powershell', '-NoProfile', '-Command',
                    f'Get-CimInstance Win32_Process -Filter "ParentProcessId={self.p.pid} AND Name=\'logidx.exe\'" | % ProcessId']
        return [int(x) for x in subprocess.run(find, capture_output=True, text=True).stdout.split()]

    def http(self, method, path, body=None, **headers):
        c = http.client.HTTPConnection('127.0.0.1', self.port, timeout=30)
        c.request(method, path, body, {k.replace('_', '-'): v for k, v in headers.items()})
        r = c.getresponse()
        data = r.read().decode()
        c.close()
        return r, data

    def sql(self, text, **more):
        r, data = self.http('POST', '/sql', json.dumps({'sql': text, **more}).encode(), X_Key=self.key)
        self.assertEqual(r.status, 200)
        return json.loads(data)

    def rows(self, text):
        r = self.sql(text)['results'][-1]
        self.assertEqual(r['error'], '')
        return r['rows']

    def test_queries(self):
        self.assertEqual(self.rows('SELECT COUNT(*) FROM a'), [['1502']])
        r = self.sql('SELECT id FROM a')['results'][0]
        self.assertEqual((len(r['rows']), r['limited'], r['sql']), (1000, 1000, 'SELECT id FROM a'))
        self.assertEqual(self.sql('SELECT id FROM a LIMIT 1000')['results'][0]['limited'], 0)
        self.assertEqual(self.rows('SELECT ip, msg FROM a WHERE source = \'web\' ORDER BY time LIMIT 1'), [['<b>x</b>', NASTY]])
        self.assertEqual(self.rows("SELECT msg FROM a WHERE ip = '9.9.9.9'"), [['byte \ufffd\ufffd hong']])
        self.assertEqual(self.rows('SELECT DAY(time), COUNT(*) FROM a GROUP BY DAY(time)')[3], ['2026-11-04', '2'])
        self.assertEqual(len(self.sql('SHOW TABLES; SELECT COUNT(*)\nFROM a;')['results']), 2)

    def test_statements_of_the_filter_bar(self):
        self.sql("INSERT INTO a VALUES ('2026-11-05', 'INFO', 'web', 'it''s 5% done; SAVE', 'user=o''brien; SAVE', 'ip=1.1.1.1', 'ip=2.2.2.2')")
        for where, n in (("time >= '2026-11-04 00:00' AND time <= '2026-11-04 00:00:01'", 2),  # o chon thoi gian bo giay khi giay bang 0
                         ("level >= 'WARN' AND source = 'web'", 2), ("user = 'o''brien; SAVE'", 1),
                         ("ip = '1.1.1.1' AND ip = '2.2.2.2'", 1), ("ip LIKE '%<b>%' AND msg LIKE '%<IMG%'", 1), ("msg LIKE '%it''s 5% done; S%'", 1),
                         ("time >= '2026-11-05' AND time <= '2026-11-04'", 0)):
            for select, tail in (('time, level, source, ip, user, msg', 'ORDER BY time DESC LIMIT 100'), ('time', 'ORDER BY time LIMIT 100')):
                r = self.sql(f'SELECT {select} FROM a WHERE {where} {tail}', single=True)['results'][0]
                self.assertEqual((r['error'], len(r['rows'])), ('', n), where)
            self.assertEqual(self.sql(f'SELECT COUNT(*) FROM a WHERE {where}', single=True)['results'][0]['rows'], [[str(n)]], where)
            r = self.sql(f'SELECT ip, COUNT(*) FROM a WHERE {where} GROUP BY ip ORDER BY COUNT(*) DESC LIMIT 10', single=True)['results'][0]
            self.assertEqual(r['error'], '', where)

    def test_errors_do_not_stop_the_page(self):
        r = self.sql('SELECT x FROM a; SELECT COUNT(*) FROM a')['results']
        self.assertEqual(len(r), 1)  # dung o cau sai
        self.assertIn('khong co cot x', r[0]['error'])
        self.assertIn('nháy', self.sql("SELECT * FROM a WHERE msg LIKE 'x")['error'])
        self.assertIn('Chưa có', self.sql(' ; ')['error'])
        self.assertIn('10000', self.sql('SELECT * FROM a LIMIT 99999')['error'])
        for text in ('SELCT * FROM a', '-- ghi chu\nSELECT * FROM a', 'EXPLAIN DELETE FROM a'):  # loi cua logidx, khong phai hop xac nhan
            self.assertNotEqual(self.sql(text)['results'][0]['error'], '')
        self.assertIn('quá dài', self.sql('x' * (3 << 20))['error'])
        for text in ("SELECT id FROM a; INSERT INTO a VALUES ('2026-11-05', 'INFO', 's', 'm')", 'SHOW TABLES', 'SAVE'):  # o dieu kien cua bieu do
            self.assertIn('WHERE', self.sql(text, single=True, confirm=True)['error'])
        self.assertIn('exit', self.sql('exit', confirm=True)['results'][0]['error'])  # khong duoc tat logidx
        for body in (b'[]', b'{"sql": 5}', b'{', b'\xff'):
            r, data = self.http('POST', '/sql', body, X_Key=self.key)
            self.assertIn('error', json.loads(data))
        self.assertEqual(self.rows('SELECT COUNT(*) FROM a'), [['1502']])

    def test_confirmation_is_enforced_by_the_server(self):
        delete = "DELETE FROM a WHERE time < '2026-11-02'"
        for text in (delete, '  \n' + delete.lower(), 'SELECT COUNT(*) FROM a; ' + delete):
            self.assertEqual(len(self.sql(text)['confirm']), 1)
        self.assertEqual(self.sql(delete, confirm='yes').get('results'), None)  # chi chap nhan true
        self.assertEqual(self.rows('SELECT COUNT(*) FROM a'), [['1502']])  # chua cau nao chay
        r = self.sql(delete, confirm=True)['results'][0]
        self.assertEqual((r['error'], r['unsaved']), ('', 'a'))
        self.assertEqual(self.rows('SELECT COUNT(*) FROM a'), [['1002']])
        self.assertEqual(self.sql('SAVE')['confirm'], ['SAVE'])
        self.assertEqual(self.sql('SAVE', confirm=True)['results'][0]['unsaved'], '')
        self.p.terminate()
        self.p.wait(10)
        self.p.stdout.close()
        self.start()
        self.assertEqual(self.rows('SELECT COUNT(*) FROM a'), [['1002']])

    def test_only_this_page_may_ask(self):
        body = json.dumps({'sql': 'SHOW TABLES'}).encode()
        page = '/?key=' + self.key
        self.assertEqual(self.http('POST', '/sql', body)[0].status, 403)
        self.assertEqual(self.http('POST', '/sql', body, X_Key='sai')[0].status, 403)
        self.assertEqual(self.http('POST', '/sql', body, X_Key=self.key, Host=f'evil.example:{self.port}')[0].status, 403)
        self.assertEqual(self.http('GET', page, Host='evil.example')[0].status, 403)
        for path in ('/', '/?key=sai', '/gui.py', '/../gui.py', '/%2e%2e/main.cpp'):
            self.assertEqual(self.http('GET', path)[0].status, 403)
        r, data = self.http('GET', page)
        self.assertEqual(r.status, 200)
        nonce = re.search(r"script-src 'nonce-([^']+)'", r.getheader('Content-Security-Policy')).group(1)
        self.assertIn(f'<script nonce="{nonce}">', data)
        self.assertNotIn('http://', data.replace('http://www.w3.org/2000/svg', ''))  # khong tai gi tu ben ngoai
        self.assertNotIn('https://', data)
        self.assertNotIn('innerHTML', data)  # noi dung log chi duoc dua vao trang duoi dang chu

    def test_logidx_restart_is_reported(self):
        self.sql("INSERT INTO a VALUES ('2026-11-05', 'INFO', 's', 'm')")
        children = self.children()
        self.assertEqual(len(children), 1)
        os.kill(children[0], signal.SIGTERM if os.name == 'nt' else signal.SIGKILL)
        r = self.sql('SHOW TABLES')
        self.assertIn('bảng a đã mất', r['error'])
        self.assertEqual(r['unsaved'], '')
        self.assertEqual(self.rows('SELECT COUNT(*) FROM a'), [['1502']])

    def test_ctrl_c_waits_for_the_running_statement(self):
        self.p.stdout.readline()
        answers = []
        text = 'SELECT COUNT(*) FROM a;' * 20000 + "INSERT INTO a VALUES ('2026-11-05', 'INFO', 's', 'm')"
        t = threading.Thread(target=lambda: answers.append(self.sql(text)))
        t.start()
        time.sleep(0.3)
        self.ctrl_c()
        t.join()
        self.assertEqual(answers[0]['results'][-1]['unsaved'], 'a')
        said = ''
        while 'chưa lưu' not in said and self.p.poll() is None:
            said = self.p.stdout.readline()
        self.assertIn('chưa lưu', said)

    def test_ctrl_c_warns_about_unsaved_changes(self):
        self.sql("INSERT INTO a VALUES ('2026-11-05', 'INFO', 's', 'm')")
        self.p.stdout.readline()  # dong "Nhan Ctrl-C de dung"
        self.ctrl_c()
        self.assertEqual(self.p.stdout.readline(), '\n')
        self.assertIn('chưa lưu', self.p.stdout.readline())
        self.assertEqual(self.rows('SELECT COUNT(*) FROM a'), [['1503']])  # van phuc vu, thay doi con nguyen
        self.sql('SAVE', confirm=True)
        self.sql("INSERT INTO a VALUES ('2026-11-05', 'INFO', 's', 'm')")
        self.ctrl_c()  # thay doi moi sau khi luu: phai nhac lai
        self.assertEqual(self.p.stdout.readline(), '\n')
        self.assertIn('chưa lưu', self.p.stdout.readline())
        self.ctrl_c()
        self.assertEqual(self.p.wait(10), 0)


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    EXE = os.path.abspath(sys.argv.pop(1))
    signal.signal(signal.SIGINT, signal.default_int_handler)  # chay nen thi shell bo qua Ctrl-C, va gui.py se thua ke dieu do
    if os.name == 'nt':
        import ctypes
        ctypes.windll.kernel32.SetConsoleCtrlHandler(None, 0)  # nhu tren
    unittest.main()
