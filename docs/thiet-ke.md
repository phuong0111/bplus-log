# Thiết kế của logidx

Trang này dành cho người sửa mã hoặc phải giải thích chương trình: vì sao chọn cách làm này, và điều gì không được phá vỡ. Cách cài đặt và sử dụng
nằm ở [README](../README.md); định dạng tệp và thuật toán được mô tả ở đầu mỗi tệp mã nguồn; số liệu đầy đủ nằm trong
[báo cáo](Bao_cao_CTDL_Cay_B%2B_v6.docx).

## Từ dùng trong mã nguồn

| Từ | Nghĩa |
|---|---|
| bậc `t` | mỗi nút khác gốc có từ t − 1 đến 2t − 1 khóa, như trong bài giảng |
| term (từ khóa) | một giá trị của trường (`ip=1.2.3.4`) hoặc một từ trong thông điệp (`word=exception`) |
| posting list | các số hiệu bản ghi có cùng một khóa |
| từ phổ biến | từ có trong quá nhiều bản ghi nên không được lập chỉ mục |
| ứng viên | bản ghi đã khớp điều kiện đầu tiên, còn phải xét các điều kiện khác |

## Các phần và ranh giới

    giao diện     gui.html → gui.py → logidx sql
    dòng lệnh     main.cpp
    lớp bảng      sql.hpp
    truy vấn      logquery.hpp
    cách tạo khóa multiindex.hpp, termindex.hpp, likeindex.hpp
    lưu trữ       bptree.hpp (cây), logstore.hpp (bản ghi)

Tầng trên gọi tầng dưới. Ba ranh giới cần giữ:

- `gui.py` và `gui.html` không tự tính số liệu, chỉ chuyển câu lệnh và hiện câu trả lời.
- `sql.hpp` không tự tìm dữ liệu, chỉ dịch câu lệnh sang `find`, `count`, `hist`, `top`.
- Bộ truy vấn trong `logquery.hpp` chạy được trên hai nơi lưu: `DiskStore` đọc thẳng tệp và chỉ đọc; `RamStore` nạp cả bốn cây và là nơi duy nhất
  thêm, xóa được. Tính năng truy vấn mới phải chạy đúng trên cả hai.

## Điều phải giữ đúng

**Cây theo bài giảng.** Bài giảng về cây B+ là chuẩn duy nhất cho cả mã nguồn lẫn báo cáo: định nghĩa bậc `t`, chèn và xóa một lượt từ gốc xuống lá.
Sửa một bên thì phải sửa bên kia. `BPlusTree::validate()` kiểm tra các điều kiện này.

**Một lớp cây cho mọi chỉ mục.** Bốn chỉ mục chỉ khác nhau ở cách đóng gói khóa thành số nguyên 64 bit không âm. Thứ tự của số nguyên phải trùng với thứ
tự cần tìm, để các bản ghi khớp nằm liền nhau ở lá. Muốn thêm chỉ mục thì thêm cách đóng gói khóa, không sửa cây.

**Các cây luôn khớp nhau.** Mọi lần thêm, xóa đi qua `RamStore`, để bốn cây, từ điển và tệp bản ghi cùng thay đổi.

**Số hiệu bản ghi là vị trí trong `.dat`.** Vì vậy xóa chỉ gỡ bản ghi khỏi chỉ mục, không rút ngắn `.dat` và `.msg`.

**Thay cả bộ tệp như một việc.** Số hiệu từ khóa trong cây chỉ đúng với từ điển được ghi cùng lúc. Nếu cây mới đi với từ điển cũ, truy vấn vẫn chạy nhưng
trả về sai giá trị. Mọi lần ghi chỉ mục phải qua `replaceFiles`.

**Thà chậm còn hơn thiếu kết quả.** Khi chỉ mục không chứa đủ thông tin (từ phổ biến, từ có chữ số, chuỗi có dấu cách), chương trình đọc thông điệp để
kiểm tra. Không được bỏ bước này để chạy nhanh hơn.

**Đổi định dạng thì đổi mã nhận dạng.** Mỗi loại tệp nhị phân bắt đầu bằng một mã (`BPTIDX02`, `LOGDAT02`, `LOGTRM02`) để chương trình từ chối tệp cũ
thay vì đọc sai.

**Dữ liệu cá nhân.** `convert.py` thay tên máy khách và email trong log NASA, và không lưu bảng đổi mã, vì
[nơi cung cấp](https://ita.ee.lbl.gov/html/contrib/NASA-HTTP.html) yêu cầu chỉ phân tích xu hướng truy cập chung. Không thêm tùy chọn để giữ lại tên gốc.

**Giao diện chỉ dùng trên máy này.** `gui.py` có thể xóa và ghi đè dữ liệu, nên chỉ nghe ở `127.0.0.1`, đòi khóa ngẫu nhiên, kiểm tra tên máy trong yêu
cầu, và hỏi lại trước `DELETE`, `SAVE`.

## Các lựa chọn

| Vấn đề | Đã chọn | Không chọn, và lý do | Cái giá phải trả |
|---|---|---|---|
| Đếm trong khoảng thời gian | bộ đếm của từng cây con, đặt ở nút cha | đặt ở chính nút con: phải đọc thêm các nút anh em | mọi lần chèn, xóa phải cập nhật bộ đếm |
| Nhiều sự kiện trong cùng một giây | posting list | ghép số thứ tự vào khóa: cây có nhiều khóa hơn | khóa có hơn 2 bản ghi phải đọc thêm trang |
| Lưu posting list dài | một vùng chung ở cuối tệp | trang riêng cho từng khóa: phần lớn trang bị bỏ trống | thêm bản ghi thì phải ghi lại cả tệp |
| Lọc theo nguồn, mức độ | khóa (nguồn, mức độ, thời gian) | đặt thời gian lên đầu: bản ghi khớp nằm rải rác | thêm một cây; tối đa 128 nguồn |
| Trường có rất nhiều giá trị | một cây chung, khóa (từ khóa, thời gian) | mỗi trường một cây: mỗi loại log lại thêm cây và tệp | thời gian chỉ đến năm 2106, vì chỉ còn 32 bit |
| Từ phổ biến | không lập chỉ mục từ có trong hơn 5% số bản ghi | ngưỡng 1%: có truy vấn phải đọc nhiều thông điệp; ngưỡng 10%: tệp lớn hơn mà các truy vấn đã đo không nhanh hơn | truy vấn chỉ có từ phổ biến phải đọc thông điệp |
| Tìm chuỗi con | hậu tố của từ điển, đặt trong cây B+ | trie: chỉ tìm được từ đầu giá trị; mảng hậu tố trên toàn văn: quá lớn | tệp `.sfx` lớn khi có nhiều giá trị khác nhau |
| Chọn chỉ mục | cách ước lượng đọc ít trang nhất | luôn gộp danh sách, hoặc luôn kiểm tra trên bản ghi: mỗi cách chậm hơn hẳn ở một số truy vấn | khi tệp đã nằm trong RAM, đôi khi chọn cách chậm hơn |
| Sửa dữ liệu | nạp bảng vào RAM, ghi lại khi `SAVE` | sửa từng trang trên tệp: cần nhật ký ghi trước để an toàn | bảng lớn phải nạp lâu; thay đổi chưa `SAVE` sẽ mất |
| Dòng "message repeated N times" của OpenSSH | ghi thành N bản ghi | giữ một dòng: đếm thiếu số lần thử mật khẩu | nhiều bản ghi hơn tệp gốc |

Số liệu dẫn tới lựa chọn: ngưỡng từ phổ biến ở [nguong_tu_pho_bien.txt](../results_v6/nguong_tu_pho_bien.txt), các cấu trúc tìm chuỗi ở
[struct_hdfs.txt](../results_v6/struct_hdfs.txt), so với cơ sở dữ liệu khác ở [so_voi_csdl.txt](../results_v6/so_voi_csdl.txt). Lý do đầy đủ nằm ở mục
2.2.3 của báo cáo.

## Khi sửa mã

1. Chạy cả hai lệnh ở mục [Kiểm thử](../README.md#kiểm-thử). Nếu sửa cách đọc log hoặc truy vấn, chạy thêm `check_real.py` trên ít nhất một bộ log thực.
2. Mã phải chạy được trên cả macOS và Windows, vì nhóm dùng cả hai.
3. Giữ nguyên `results/`, `bench_result.txt` và `bench_filter_result.txt`: chúng được đo trên máy khác nên không đo lại được. Số liệu mới ghi vào `results_v6/`.
4. Nếu thay đổi làm sai một câu, một hình hoặc một con số trong báo cáo, sửa báo cáo trong cùng lần đó.
5. Không đưa log thực, chỉ mục và cơ sở dữ liệu lên GitHub.
