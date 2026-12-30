# logidx — Chỉ mục log bằng cây B+

Bài tập lớn môn Cấu trúc dữ liệu và thuật toán. `logidx` lập chỉ mục cho tệp log hàng triệu dòng bằng cây B+ tự cài đặt (C++17, không dùng
thư viện ngoài), rồi trả lời truy vấn bằng SQL, trên trình duyệt hoặc trên dòng lệnh. Ví dụ, trong 11,2 triệu dòng log HDFS, tìm mọi sự kiện của
một khối mất 0,03 ms; đọc rồi lọc mất 654 ms.

![Tìm các lần đăng nhập sai từ địa chỉ có chứa 62.140 trong log OpenSSH](docs/images/gui-chuoi-con.png)

Chương trình làm được:
- lọc theo thời gian, nguồn, mức độ, trường riêng của từng loại log (IP, tài khoản, URL, mã khối...), từ hoặc chuỗi con trong thông điệp;
- đếm số dòng khớp, đếm theo phút, giờ, ngày, và xếp hạng các giá trị nhiều nhất;
- thêm dòng mới, xóa dòng cũ theo thời hạn, lưu an toàn khi bị ngắt giữa chừng;
- cho biết đã dùng chỉ mục nào và đọc bao nhiêu trang (`EXPLAIN`).

Mục lục: [Cài đặt](#cài-đặt) · [Tải dữ liệu](#tải-dữ-liệu) · [Sử dụng](#sử-dụng) · [SQL](#sql) · [Dòng lệnh](#dòng-lệnh) · [Các bộ dữ liệu](#các-bộ-dữ-liệu) ·
[Cách hoạt động](#cách-hoạt-động) · [Kiểm thử](#kiểm-thử) · [Kết quả đo](#kết-quả-đo) · [Các tệp](#các-tệp)

## Cài đặt
Cần trình biên dịch C++17, Git và Python 3.9 trở lên. Python chỉ dùng cho giao diện và bước chuyển đổi log, không phải cài thêm gói nào.

### 1. Cài công cụ

| Hệ điều hành | Cách cài |
|---|---|
| macOS | `xcode-select --install` |
| Ubuntu, Debian | `sudo apt install g++ git python3 curl unzip` |
| Windows | [Git cho Windows](https://git-scm.com/download/win), [Python](https://www.python.org/downloads/) và g++ (bản MinGW-w64, ví dụ qua [MSYS2](https://www.msys2.org/)) |

Trên Windows, gõ mọi lệnh trong tài liệu này bằng **Git Bash** và thay `python3` bằng `python`. Giao diện đã chạy thử trên macOS và Windows.

### 2. Tải mã nguồn và biên dịch
    git clone https://github.com/phuong0111/bplus-log.git
    cd bplus-log
    g++ -std=c++17 -O2 main.cpp -o logidx

Kiểm tra: `./logidx demo` in ra các bước xây một cây B+ nhỏ. Các lệnh từ đây về sau đều gõ trong thư mục `bplus-log`.

<details>
<summary>Khi gặp vấn đề trên Windows</summary>

- Các lệnh cũng chạy được trong PowerShell. Riêng bước chuyển đổi log thực (`convert.py ... > tệp`) nên chạy trong Git Bash, vì
  PowerShell 5.1 có sẵn trong Windows ghi tệp bằng bảng mã UTF-16 mà `logidx` không đọc được.
- Nếu máy báo thiếu tệp `.dll` khi chạy `logidx`, hãy biên dịch lại với `-static`.
- Dùng Visual Studio: mở "x64 Native Tools Command Prompt" và chạy `cl /std:c++17 /O2 /EHsc main.cpp /Fe:logidx.exe`.

</details>

## Tải dữ liệu
### Dữ liệu mẫu (không cần tải)
    ./logidx gen 200000 logs.txt 7 42

Lệnh `gen` sinh 200.000 dòng log giả lập trong 7 ngày (từ 01 đến 07/11/2026), có vài đợt dò mật khẩu SSH. Số 42 là hạt giống: dùng cùng số thì được
cùng dữ liệu như trong các ảnh dưới đây. Chỉ cần tệp này là làm được phần [Sử dụng](#sử-dụng).

### Dữ liệu thực
Bốn bộ log công khai, để ngoài thư mục mã nguồn, trong `../datasets`. Nên bắt đầu với OpenSSH vì nhỏ nhất.

| Bộ | Số bản ghi | Tải về | Chỗ trống cần có | Nguồn |
|---|---|---|---|---|
| OpenSSH | 802.191 | 5 MB | 0,4 GB | [Loghub](https://zenodo.org/records/8196385) |
| NASA-HTTP | 3.461.580 | 37 MB | 1,5 GB | [Internet Traffic Archive](https://ita.ee.lbl.gov/html/contrib/NASA-HTTP.html) |
| BGL | 4.747.647 | 57 MB | 2 GB | [Loghub](https://zenodo.org/records/8196385) |
| HDFS | 11.175.629 | 187 MB | 6 GB | [Loghub](https://zenodo.org/records/8196385) |

Mỗi bộ gồm ba bước: tải và giải nén, chuyển về định dạng chung, lập chỉ mục.

**OpenSSH**

    mkdir -p ../datasets/ssh
    curl -fL -o ../datasets/ssh/SSH.tar.gz "https://zenodo.org/records/8196385/files/SSH.tar.gz?download=1"
    tar -xzf ../datasets/ssh/SSH.tar.gz -C ../datasets/ssh
    python3 tools/convert.py ssh ../datasets/ssh/SSH.log > ../datasets/ssh/ssh.txt
    ./logidx build ../datasets/ssh/ssh.txt ../datasets/ssh/ssh 64 bulk

**NASA-HTTP** (không cần giải nén)

    mkdir -p ../datasets/nasa
    curl -fL -o ../datasets/nasa/NASA_access_log_Jul95.gz https://ita.ee.lbl.gov/traces/NASA_access_log_Jul95.gz
    curl -fL -o ../datasets/nasa/NASA_access_log_Aug95.gz https://ita.ee.lbl.gov/traces/NASA_access_log_Aug95.gz
    python3 tools/convert.py nasa ../datasets/nasa/NASA_access_log_Jul95.gz ../datasets/nasa/NASA_access_log_Aug95.gz > ../datasets/nasa/nasa.txt
    ./logidx build ../datasets/nasa/nasa.txt ../datasets/nasa/nasa 64 bulk

**BGL**

    mkdir -p ../datasets/bgl
    curl -fL -o ../datasets/bgl/BGL.zip "https://zenodo.org/records/8196385/files/BGL.zip?download=1"
    unzip ../datasets/bgl/BGL.zip BGL.log -d ../datasets/bgl
    python3 tools/convert.py bgl ../datasets/bgl/BGL.log > ../datasets/bgl/bgl.txt
    ./logidx build ../datasets/bgl/bgl.txt ../datasets/bgl/bgl 64 bulk

**HDFS**

    mkdir -p ../datasets/hdfs
    curl -fL -o ../datasets/hdfs/HDFS_v1.zip "https://zenodo.org/records/8196385/files/HDFS_v1.zip?download=1"
    unzip ../datasets/hdfs/HDFS_v1.zip HDFS.log -d ../datasets/hdfs
    python3 tools/convert.py hdfs ../datasets/hdfs/HDFS.log > ../datasets/hdfs/hdfs.txt
    ./logidx build ../datasets/hdfs/hdfs.txt ../datasets/hdfs/hdfs 64 bulk

Đưa một bộ vào giao diện (làm trước khi mở giao diện, hoặc gõ câu `CREATE TABLE` trong tab **SQL**):

    ./logidx sql db "CREATE TABLE ssh FROM '../datasets/ssh/ssh'"

Bảng dùng luôn chỉ mục vừa lập, nên đừng xóa hay chuyển `../datasets`. Các trường của từng bộ và ví dụ truy vấn nằm ở mục [Các bộ dữ liệu](#các-bộ-dữ-liệu).

## Sử dụng
Phần này dùng tệp `logs.txt` đã sinh ở mục [Dữ liệu mẫu](#dữ-liệu-mẫu-không-cần-tải).

### 1. Mở giao diện
    python3 tools/gui.py ./logidx db

Trang tự mở trong trình duyệt. `db` là thư mục cơ sở dữ liệu, được tạo khi có bảng đầu tiên. Nhấn Ctrl-C trong cửa sổ lệnh để dừng.
Tùy chọn: `--port` (mặc định 8710), `--no-browser`.

### 2. Tạo bảng từ tệp log
Bấm **Thêm bảng từ tệp log** ở cột trái. Trang chuyển sang tab **SQL**; sửa câu lệnh mẫu thành câu sau rồi bấm **Chạy** (hoặc Ctrl + Enter):

    CREATE TABLE logs FROM 'logs.txt'

Cột trái hiện bảng mới, các cột và khoảng thời gian của nó.

![Tạo bảng logs từ tệp logs.txt](docs/images/gui-tao-bang.png)

### 3. Lọc bản ghi
Tab **Bản ghi** hiện các dòng mới nhất của bảng. Lọc bằng các ô phía trên, không cần viết SQL; các bộ lọc nối với nhau bằng AND:
- khoảng thời gian (giờ UTC), mức độ, nguồn, và chuỗi có trong thông điệp;
- **Thêm bộ lọc**: trường riêng của log (`ip`, `user`, `block`...), bằng hoặc chứa một giá trị. Trang gợi ý 10 giá trị nhiều nhất trong các dòng đang lọc;
- bấm vào một giá trị trong bảng để chỉ giữ các dòng có giá trị đó.

![Lọc bảng logs theo mức độ và thông điệp](docs/images/gui-loc.png)

Câu SQL tương ứng nằm dưới bảng; **Mở bằng SQL** chuyển nó sang tab **SQL** để sửa tiếp. Trong bộ lọc "chứa", `%` và `_` là ký tự đại diện như trong `LIKE`.

Các ảnh từ bước này có thêm bảng `ssh` là dữ liệu thực, xem mục [Tải dữ liệu](#dữ-liệu-thực).

### 4. Xem biểu đồ
Tab **Biểu đồ** dùng chung bộ lọc với tab **Bản ghi**, vẽ số bản ghi theo giờ hoặc theo ngày và các giá trị nhiều nhất của một cột. Bấm vào một khung
thời gian hoặc một giá trị để lọc theo nó. Bốn đỉnh trong ảnh là bốn giờ có đợt dò mật khẩu. Câu SQL đã dùng nằm dưới mỗi biểu đồ.

![Số lỗi theo giờ và theo nguồn](docs/images/gui-bieu-do.png)

### 5. Viết SQL
Tab **SQL** nhận mọi câu lệnh ở mục [SQL](#sql), hoặc bấm một câu ví dụ. Có thể chạy nhiều câu một lần, cách nhau bằng dấu `;`.

![Hai câu truy vấn và kết quả](docs/images/gui-truy-van.png)

### 6. Thay đổi dữ liệu
Ví dụ xóa mọi dòng trước ngày 02/11, trong tab **SQL**:

    DELETE FROM logs WHERE time < '2026-11-02'

`DELETE` và `SAVE` chỉ chạy sau khi xác nhận. Thay đổi nằm trong RAM cho đến `SAVE`; trang và Ctrl-C đều nhắc khi còn thay đổi chưa lưu.

![Hộp xác nhận trước khi xóa](docs/images/gui-xac-nhan.png)

Cần biết khi dùng giao diện:
- Tab **Bản ghi** hiện 100 dòng, bấm **Hiện thêm** để xem đến 2.000 dòng. Trong tab **SQL**, câu `SELECT` không có `LIMIT` chỉ lấy 1.000 dòng đầu và
  trang có ghi rõ; nhiều nhất là `LIMIT 10000`.
- Đừng mở cùng một cơ sở dữ liệu bằng hai chương trình khi có ghi: bản `SAVE` sau sẽ đè lên bản trước.
- Máy chủ chỉ nhận yêu cầu từ chính máy này và phải có khóa trong địa chỉ; khóa đổi sau mỗi lần chạy.

## SQL
Không cần trình duyệt: `./logidx sql <thư mục>` nhận từng câu lệnh kết thúc bằng `;`, hoặc chạy cả loạt câu trong tham số thứ ba.
Nếu chưa tạo bảng `logs` ở trên:

    ./logidx sql db "CREATE TABLE logs FROM 'logs.txt'"

Các câu dưới đây chạy được theo thứ tự trong `./logidx sql db`:

```sql
SHOW TABLES;
DESCRIBE logs;
SELECT time, source, msg FROM logs WHERE level >= 'ERROR' AND msg LIKE '%password%' ORDER BY time DESC LIMIT 5;
SELECT COUNT(*) FROM logs WHERE time BETWEEN '2026-11-03 09:00:00' AND '2026-11-03 10:00:00' AND source = 'sshd';
SELECT source, COUNT(*) FROM logs WHERE level >= 'WARN' GROUP BY source ORDER BY COUNT(*) DESC LIMIT 3;
SELECT HOUR(time), COUNT(*) FROM logs WHERE level = 'ERROR' GROUP BY HOUR(time) ORDER BY COUNT(*) DESC LIMIT 5;
EXPLAIN SELECT id, time FROM logs WHERE source = 'sshd' AND msg LIKE '%password%' LIMIT 5;

INSERT INTO logs VALUES ('2026-11-08 00:00:01', 'ERROR', 'sshd', 'Failed password for root', 'ip=1.2.3.4', 'user=root');
SELECT time, ip, user, msg FROM logs WHERE ip LIKE '%2.3%';
DELETE FROM logs WHERE time < '2026-11-02';
SAVE;
```

Sau `FROM` của `CREATE TABLE` là một tệp log (xây chỉ mục mới trong thư mục cơ sở dữ liệu) hoặc tiền tố của chỉ mục đã `build` (dùng luôn, không sao chép).
Mỗi câu lệnh được dịch sang một lệnh ở mục [Dòng lệnh](#dòng-lệnh):

| Câu lệnh | Thực hiện bằng |
|---|---|
| `SELECT cột, ...` / `SELECT *` | `find` |
| `SELECT COUNT(*)` | `count` |
| `GROUP BY cột` | `top` |
| `GROUP BY MINUTE(time)`, `HOUR(time)`, `DAY(time)` | `hist` |
| `INSERT`, `DELETE ... WHERE time < ...`, `SAVE` | `add`, `purge`, `save` của `shell` |

Cột của bảng: `id` (khóa chính, là vị trí trong `.dat`), `time`, `source`, `level`, `msg`, và mỗi trường riêng của log là một
cột. Điều kiện nối bằng `AND`:

| Cột | Phép so sánh |
|---|---|
| `time` | `=` `<` `<=` `>` `>=` `BETWEEN` |
| `level` | `=` `>=` |
| `source`, `id` | `=` |
| trường của log (`ip`, `user`, `block`...) | `=`, `LIKE` (phân biệt hoa thường) |
| `msg` | `LIKE` (không phân biệt hoa thường) |

<details>
<summary>Khác biệt so với SQL thông thường</summary>

- Một dòng có thể có nhiều giá trị cho một trường (dòng HDFS có hai khối). `block = 'X'` đúng nếu một trong các giá trị là X, và
  `GROUP BY block` đếm dòng đó một lần cho mỗi giá trị. Dòng không có trường thì in `NULL` và không được đếm khi `GROUP BY`.
- `HOUR(time)` là từng giờ của từng ngày, không phải giờ trong ngày. Khung không có bản ghi nào thì không in ra.
- `BETWEEN '2017-12-22' AND '2017-12-23'` dừng ở 0 giờ ngày 23.
- `INSERT` với một trường chưa có sẽ tạo cột mới. Thay đổi nằm trong RAM cho đến `SAVE`; câu `INSERT` hoặc `DELETE` đầu tiên phải nạp
  cả bảng vào RAM. Bảng gắn vào chỉ mục có sẵn thì `SAVE` ghi thẳng vào chỉ mục đó.
- `DELETE` chỉ gỡ dòng khỏi chỉ mục: sau `SAVE`, nội dung các dòng đã xóa vẫn còn trong `.dat` và `.msg`. Muốn bỏ hẳn thì xóa chúng khỏi tệp log rồi lập
  chỉ mục lại.
- Không có `OR`, `JOIN`, câu lệnh con, `UPDATE`, `DROP TABLE` (muốn bỏ bảng thì xóa dòng của nó trong `catalog.txt`, và cả các tệp
  mang tên bảng nếu bảng được xây trong thư mục cơ sở dữ liệu).
- Trong mẫu `LIKE`, `%` và `_` luôn là ký tự đại diện, không có cách viết để tìm chính hai ký tự này; khi cần thì dùng `find` với `"url=*%20*"`.
- Trường của log tên là `id`, `time` hoặc `msg` bị cột có sẵn che mất (`CREATE TABLE` sẽ báo); trường trùng từ khóa như `from`, `group`, `order`
  chỉ hiện trong `SELECT *`. Các trường này vẫn dùng được bằng `find`, `count`, `hist`, `top`.
- `SAVE` ghi ra tệp mới rồi mới thay tệp cũ; nếu bị ngắt giữa chừng, lần mở sau sẽ làm nốt hoặc giữ nguyên bản cũ.

</details>

## Dòng lệnh
Tạo chỉ mục một lần, sau đó truy vấn trực tiếp trên tệp:

    ./logidx build logs.txt idx 64 bulk
    ./logidx find  idx "2026-11-03 09:00:00" "2026-11-03 10:00:00" word=password "level>=ERROR" 5
    ./logidx count idx "2026-11-03 09:00:00" "2026-11-03 10:00:00" source=sshd
    ./logidx hist  idx "2026-11-03 00:00:00" "2026-11-03 23:59:59" 60 word=password
    ./logidx top   idx "2026-11-03 00:00:00" "2026-11-03 23:59:59" source 3 "level>=WARN"

Số `64` là bậc t của cây B+ (từ 2 đến 102, mặc định 64): mỗi nút khác gốc có từ t − 1 đến 2t − 1 khóa. Lệnh cũ ghi `128` (số con tối đa 2t) nay
bị từ chối, hãy đổi thành `64`; chỉ mục đã lập với `128` vẫn dùng được, không cần lập lại. Chỉ phải `build` lại khi chương trình báo chỉ mục sai định dạng,
thuộc phiên bản cũ, hoặc có số con tối đa không phải 2t.

Cú pháp:

    ./logidx find  <chỉ mục> <từ> <đến> [điều kiện...] [giới hạn=20]     # liệt kê
    ./logidx count <chỉ mục> <từ> <đến> [điều kiện...]                   # đếm
    ./logidx hist  <chỉ mục> <từ> <đến> <số phút mỗi khung> [điều kiện...]
    ./logidx top   <chỉ mục> <từ> <đến> <trường> <n> [điều kiện...]      # n giá trị xuất hiện nhiều nhất

Các điều kiện nối với nhau bằng AND:

| Điều kiện | Ý nghĩa |
|---|---|
| `source=sshd` | đúng nguồn |
| `"level>=WARN"` | mức độ tối thiểu (cần dấu nháy, vì `>` là ký hiệu chuyển hướng) |
| `ip=10.251.43.21` | trường có đúng giá trị này |
| `node=R00-M1*` | giá trị của trường bắt đầu bằng `R00-M1` (đặt trong dấu nháy khi gõ trên shell của hệ điều hành) |
| `word=exception` | thông điệp có từ này, không phân biệt hoa thường |
| `text="Got exception while serving"` | các từ này đứng liền nhau, đúng thứ tự |
| `level=ERROR` | đúng mức độ này |
| `"ip=*62.140*"` | giá trị của trường chứa chuỗi `62.140` |
| `"word=*xcepti*"` | thông điệp có từ chứa `xcepti` |
| `"text=*port 22*"` | thông điệp chứa đúng chuỗi ký tự này, kể cả dấu cách và chữ số |

Từ là dãy chữ cái, chữ số, `_`, ở giữa có thể có `.` và `-`; vì vậy `NameSystem.addStoredBlock` là một từ và
`word=addStoredBlock` không khớp với nó, còn `"word=*addStoredBlock*"` thì khớp. Từ chỉ gồm chữ không dấu.
Không hỗ trợ biểu thức chính quy.
Giá trị trường kết thúc bằng `*` luôn được hiểu là tiền tố. `find` luôn đếm đủ tổng số bản ghi khớp, nên giới hạn nhỏ
không làm truy vấn trên từ phổ biến nhanh hơn.

Các lệnh khác:

    ./logidx range idx "2026-11-03 09:00:00" "2026-11-03 10:00:00" 5 ERROR sshd     # lọc sau khi đọc, để so sánh
    ./logidx query idx "2026-11-03 09:00:00" "2026-11-03 10:00:00" sshd ERROR 5     # chỉ mục khóa ghép
    ./logidx group idx "2026-11-03 00:00:00" "2026-11-03 23:59:59" 60 ERROR         # đếm theo giờ x nguồn x mức
    ./logidx shell idx      # tương tác, có thêm page, last, add, purge, stats, save
    ./logidx demo           # cây bậc t = 2, in từng bước

Thời gian có dạng `YYYY-MM-DD HH:MM:SS` (UTC); trong `shell` viết `YYYY-MM-DDTHH:MM:SS`.

Trong `shell`, các lệnh trên được gõ không có tên chỉ mục. Riêng `query` viết là `q`, và `range` chỉ nhận giới hạn, không lọc theo mức độ hay nguồn.

## Các bộ dữ liệu
Cách tải và lập chỉ mục nằm ở mục [Tải dữ liệu](#dữ-liệu-thực).

Biểu đồ dưới đây trả lời câu hỏi "ngày nào bị dò mật khẩu nhiều nhất, từ địa chỉ nào":

![Số lần đăng nhập sai theo ngày và các địa chỉ IP nhiều nhất trong log OpenSSH](docs/images/gui-ssh-bieu-do.png)

Các trường của từng bộ dữ liệu:

| Bộ | Trường |
|---|---|
| HDFS | `block`, `ip` |
| BGL | `node`, `label` (nhãn cảnh báo) |
| OpenSSH | `event` (`failed`, `accepted`), `user`, `ip` |
| NASA-HTTP | `status`, `url`, `host` |

Loại log khác: thêm vào cuối dòng log các đoạn `<TAB>tên=giá_trị`; không phải sửa chương trình C++.

`convert.py` thay đổi dữ liệu ở hai chỗ:
- OpenSSH: dòng `message repeated N times: [ X ]` được ghi thành N bản ghi X, nên 655.147 dòng gốc thành 802.191 bản ghi
  và số lần đăng nhập sai đếm được là số lần thử thật.
- NASA: tên máy khách thay bằng mã `h000001`, `h000002`... theo thứ tự xuất hiện (bảng đổi mã không được lưu), và địa
  chỉ email nằm trong dòng yêu cầu thay bằng chữ `email`.

<details>
<summary>Ví dụ dòng lệnh cho từng bộ dữ liệu</summary>

HDFS:

    # toàn bộ sự kiện của một khối
    ./logidx find ../datasets/hdfs/hdfs "2008-11-09 00:00:00" "2008-11-12 00:00:00" block=blk_3520557540227964233 5
    # lỗi khi phục vụ khối, theo từng giờ
    ./logidx hist ../datasets/hdfs/hdfs "2008-11-10 00:00:00" "2008-11-10 11:59:59" 60 "level>=WARN" text="Got exception while serving"
    # máy nào xuất hiện nhiều nhất trong các cảnh báo
    ./logidx top ../datasets/hdfs/hdfs "2008-11-09 00:00:00" "2008-11-12 00:00:00" ip 5 "level>=WARN"

BGL:

    # mọi sự kiện trên bo mạch nút ND của midplane R00-M1
    ./logidx count ../datasets/bgl/bgl "2005-06-01 00:00:00" "2006-01-31 00:00:00" "node=R00-M1-ND*"
    # lỗi nghiêm trọng của ứng dụng có từ "socket"
    ./logidx find ../datasets/bgl/bgl "2005-06-10 00:00:00" "2005-06-20 23:59:59" source=APP "level>=CRITICAL" word=socket 3
    # các nhãn cảnh báo nhiều nhất
    ./logidx top ../datasets/bgl/bgl "2005-06-01 00:00:00" "2006-01-31 00:00:00" label 5

OpenSSH:

    # địa chỉ đăng nhập sai nhiều nhất
    ./logidx top ../datasets/ssh/ssh "2017-12-10 00:00:00" "2018-01-08 00:00:00" ip 5 event=failed
    # số lần thử mật khẩu của root từ dải 183.* mỗi ngày
    ./logidx hist ../datasets/ssh/ssh "2017-12-20 00:00:00" "2017-12-26 23:59:59" 1440 event=failed user=root "ip=183.*"
    # các lần đăng nhập thành công
    ./logidx find ../datasets/ssh/ssh "2017-12-10 00:00:00" "2018-01-08 00:00:00" event=accepted 3

NASA-HTTP:

    # URL bị lỗi 404 nhiều nhất
    ./logidx top ../datasets/nasa/nasa "1995-07-01 00:00:00" "1995-09-01 23:59:59" url 5 status=404
    # lượt xem thành công các trang về STS-70 trong ngày phóng
    ./logidx count ../datasets/nasa/nasa "1995-07-13 04:00:00" "1995-07-14 03:59:59" "url=/shuttle/missions/sts-70/*" status=200
    # hoạt động của một máy khách (đã ẩn danh)
    ./logidx find ../datasets/nasa/nasa "1995-07-01 00:00:00" "1995-09-01 23:59:59" host=h000492 3

</details>

## Cách hoạt động
![Kiến trúc: giao diện, lớp bảng, bộ chọn chỉ mục và các tệp chỉ mục](docs/images/kien-truc.png)

Bốn chỉ mục dùng chung một lớp cây B+, lưu theo trang 4 KB và truy vấn được mà không nạp vào RAM:

| Tệp | Khóa | Dùng cho |
|---|---|---|
| `.idx` | thời gian | khoảng thời gian, phân trang |
| `.kidx` | (nguồn, mức độ, thời gian) | lọc và đếm theo nguồn, mức độ |
| `.tidx` | (từ khóa, thời gian) | trường riêng và từ trong thông điệp |
| `.sfx` | 8 ký tự đầu của mỗi hậu tố | tìm chuỗi con |

Từ khóa là một giá trị của trường (`ip=1.2.3.4`) hoặc một từ trong thông điệp. Ngoài ra có `.dat` và `.msg` (bản ghi và thông điệp), `.src` và `.terms` (từ điển).

Cây theo đúng định nghĩa và thuật toán của bài giảng: chèn và xóa chỉ đi một lượt từ gốc xuống lá, tách nút đầy hoặc tăng khóa cho nút tối thiểu ngay trên đường đi. Ngoài ra, cây có thêm:
- bộ đếm số bản ghi của mỗi cây con, nên đếm và nhảy tới bản ghi thứ k chỉ mất O(log n);
- danh sách bản ghi cho khóa trùng, vì log có nhiều sự kiện trong cùng một giây;
- xây dựng từ dưới lên (bulk-loading) trong O(n) khi dữ liệu đã có thứ tự.

Sau mỗi kết quả, chương trình in chỉ mục đã chọn và số trang, số bản ghi đã đọc. Nó đếm trước số bản ghi khớp của từng
điều kiện (O(log n) mỗi điều kiện), bắt đầu từ điều kiện ít bản ghi nhất, rồi với mỗi điều kiện còn lại chọn giữa gộp
hai danh sách và kiểm tra thẳng trên bản ghi, theo ước lượng số trang phải đọc. Từ xuất hiện trong hơn 5% số bản ghi và
từ có chữ số không được lập chỉ mục; chúng được kiểm tra bằng cách đọc thông điệp.

Tìm chuỗi con dùng cây hậu tố (`.sfx`): mọi hậu tố của mọi giá trị trong từ điển là một khóa gồm 8 ký tự đầu của hậu tố đó, nên các giá trị
chứa `62.140` có hậu tố bắt đầu bằng `62.140` và nằm liền nhau trong cây. Kết quả là một tập giá trị, sau đó làm như điều kiện
tiền tố. Với thông điệp, chuỗi có chữ số, có dấu cách ở giữa, hoặc nằm trong từ không được lập chỉ mục thì phải đọc thông điệp.

Lý do của từng lựa chọn và những điều cần giữ khi sửa mã: [docs/thiet-ke.md](docs/thiet-ke.md).

## Kiểm thử
    g++ -std=c++17 -O2 test.cpp -o test && ./test        # hoặc từng phần: ./test cay | log | sql
    python3 tools/test_gui.py ./logidx

`test.cpp` chạy thao tác ngẫu nhiên và so với `std::multimap` và với lọc vét cạn. `tools/check_real.py` đối chiếu kết quả trên log thực với một
lần quét độc lập trên tệp gốc:

    python3 -I tools/check_real.py ./logidx ssh ../datasets/ssh/ssh ../datasets/ssh/SSH.log

## Kết quả đo
Đo trên Apple M2 Max, 64 GB RAM, macOS, tệp đã nằm trong bộ đệm của hệ điều hành. "Cách cũ" là dùng chỉ mục thời gian rồi đọc mọi bản ghi trong
khoảng. Hai cách cho cùng kết quả ở mọi truy vấn.

| Truy vấn | Số khớp | Cách cũ | Cách mới |
|---|---|---|---|
| HDFS: mọi sự kiện của một khối | 19 | 654 ms | 0,03 ms |
| HDFS: `block=*8846*` | 17.694 | 988 ms | 2,0 ms |
| HDFS: `word=*xcepti*`, 1 ngày | 105.704 | 1.499 ms | 5,5 ms |
| BGL: `node=*M1-ND*` | 121.025 | 287 ms | 6,8 ms |
| OpenSSH: `ip=*62.140*` | 32.953 | 59 ms | 0,55 ms |
| OpenSSH: IP đăng nhập sai nhiều nhất | 1.010 IP | 48 ms | 34 ms |
| NASA: `url=*apollo-13*` | 92.321 | 341 ms | 3,6 ms |

So với hệ quản trị cơ sở dữ liệu trên cùng máy, cùng dữ liệu (trung vị 5 lần chạy, ms; đủ 16 truy vấn ở [so_voi_csdl.txt](results_v6/so_voi_csdl.txt)):

| Truy vấn | logidx | PostgreSQL 16.15 | SQLite 3.47 |
|---|---|---|---|
| OpenSSH: đăng nhập sai theo giờ | **3,4** | 103 | 41 |
| HDFS: mức WARN trở lên và có từ `exception`, 1 giờ | **2,0** | 293 | 91 |
| HDFS: lịch sử một khối | 0,37 | 0,085 | **0,014** |
| OpenSSH: chuỗi con `uthentication fail` trong thông điệp | 223 | **124** | 317 |

So sánh này có lợi cho `logidx`: hai hệ kia còn hỗ trợ giao dịch, nhiều người ghi đồng thời và mọi câu SQL.

<details>
<summary>Khi nào cách mới không nhanh hơn</summary>

- Từ phổ biến (`word=block`, `"text=*Receiving blo*"`), và chuỗi con cũng nằm trong một từ không được lập chỉ mục vì có chữ số hoặc quá dài
  (`"word=*arity*"` của BGL, `"word=*atellit*"` của NASA): phải đọc thông điệp để không bỏ sót, nên bằng cách cũ.
- `ip=10.250.* word=received` trong 1 giờ (HDFS): 81 so với 76 ms, vì bộ chọn vẫn đọc thông điệp như cách cũ; gộp hai danh sách chỉ mất 52 ms.
- `top url` trong 1 giờ, không kèm điều kiện (NASA): 0,37 so với 0,36 ms.
- Lệnh `query` (chỉ mục khóa ghép) chậm hơn chỉ mục thời gian khi bộ lọc loại được ít bản ghi: OpenSSH `level>=WARN`
  trong 1 ngày mất 4,6 so với 2,9 ms; không lọc trong 1 phút thì chậm hơn ở cả bốn bộ (`res_*.txt`).
- Bộ chọn tối thiểu số trang đọc, không phải thời gian. Khi tệp đã nằm trong RAM, nó có lúc chọn cách chậm hơn cách tốt
  nhất (NASA: `url=/shuttle/missions/sts-70/* status=200` mất 5,1 ms, trong khi gộp chỉ mất 1,1 ms).

</details>

<details>
<summary>So sánh các cấu trúc tìm chuỗi trên từ điển của HDFS (575.397 từ)</summary>

Cột bộ nhớ chưa tính danh sách từ (30 MB), trừ bảng băm vì nó giữ bản sao riêng của các từ.

| Cấu trúc (trong RAM) | Bộ nhớ thêm | Xây dựng | Đúng cả từ | Tiền tố | Chuỗi con |
|---|---|---|---|---|---|
| Mảng sắp xếp | 0 | 0 | 0,35 µs | 0,52 µs | quét: 13.587 µs |
| Bảng băm | 48 MB | 113 ms | 0,10 µs | không | không |
| Trie | 215 MB | 72 ms | 2,2 µs | 0,63 µs | không |
| Trie nén (radix) | 22 MB | 15 ms | 0,51 µs | 0,50 µs | không |
| Mảng hậu tố | 67 MB | 3,4 s | không đo | không đo | 861 µs |
| Cây B+ hậu tố | 341 MB | 1,4 s | không đo | không đo | 217 µs |

Thời gian tìm chuỗi con gồm cả việc đổi ra danh sách từ (trung bình 15.968 từ khớp mỗi chuỗi).

</details>

Đổi lại, chỉ mục lớn và xây lâu hơn khi một trường có rất nhiều giá trị: với HDFS (575.061 mã khối), chỉ mục và từ điển chiếm 736 MB và xây mất 33 giây.

Chạy lại phép đo trên log thực:

    g++ -std=c++17 -O2 bench_query.cpp -o bench_query
    ./bench_query ../datasets/ssh/ssh ssh

## Các tệp
| Tệp | Nội dung |
|---|---|
| `bptree.hpp` | cây B+ trong RAM, truy vấn trên tệp, bộ đệm trang |
| `multiindex.hpp` | khóa ghép (nguồn, mức độ, thời gian), đếm theo nhóm |
| `termindex.hpp` | tách từ, từ điển theo trang, khóa (từ khóa, thời gian) |
| `likeindex.hpp` | mẫu `LIKE` và cây hậu tố |
| `logquery.hpp` | xây chỉ mục, chọn chỉ mục, `find`, `count`, `hist`, `top` |
| `sql.hpp` | lớp bảng: phân tích câu SQL và dịch sang bộ truy vấn |
| `logstore.hpp` | đọc dòng log, tệp bản ghi, chuyển đổi thời gian |
| `main.cpp` | chương trình `logidx` |
| `test.cpp` | kiểm thử |
| `bench*.cpp` | đo hiệu năng: `bench` và `bench_filter` trên dữ liệu giả lập; `bench_real`, `bench_query`, `bench_struct` trên log thực |
| `tools/convert.py`, `tools/check_real.py` | chuyển đổi log thực; đối chiếu với log gốc |
| `tools/gui.py`, `tools/gui.html`, `tools/test_gui.py` | giao diện trình duyệt và kiểm thử của nó |
| [`docs/thiet-ke.md`](docs/thiet-ke.md) | lý do thiết kế và quy tắc khi sửa mã |
| [`docs/Bao_cao_CTDL_Cay_B+_v6.docx`](docs/Bao_cao_CTDL_Cay_B%2B_v6.docx) | báo cáo môn học |

Kết quả đo nằm ở hai nơi, trên hai máy khác nhau nên không so sánh trực tiếp với nhau:
- `results_v6/`: phiên bản hiện tại, Apple M2 Max. `query_*`, `res_*`, `struct_*` là kết quả của ba chương trình đo; `check_*` là đối chiếu với log gốc;
  `so_voi_*` là so với phiên bản trước và với cơ sở dữ liệu; `nguong_tu_pho_bien.txt` là thử ngưỡng 1%, 5%, 10%;
  `chen_xoa_mot_luot.txt` là các số liệu chèn và xóa, thay cho số liệu chèn, xóa và lập `.idx` trong `query_*` và `res_*`.
- `results/`, `bench_result.txt`, `bench_filter_result.txt`: phiên bản đầu chỉ có hai chỉ mục, máy Xeon chạy Linux.
