# SyncSpace · Kiểm thử trước bảo vệ

Mốc nguồn 8ddefa3 cộng bộ test đi kèm. Môi trường đo ngày 20/12/2026 là Debian 13 x86-64, GCC và gcov 14.2.0, Python 3.12.16, SQLite 3. Các lệnh chạy từ thư mục gốc. Không cần khởi động server trước.

## Chạy lại

- `make clean && make test` chạy bộ C và kiểm thử tích hợp bằng Python. Bản đo có 29 dòng PASS, gồm cả các lần khởi động lại.
- `make coverage` chạy riêng bộ C trong thư mục tạm, ghi kết quả vào `build/coverage.md`. Lệnh báo lỗi nếu tổng số dòng được chạy không vượt 90%.
- `make load-test` khởi động từng server trên 127.0.0.1, dùng cổng động và thư mục tạm độc lập. Lệnh báo lỗi nếu có yêu cầu sai hoặc thiếu.

Trên Ubuntu hoặc Debian, cài build-essential, libsqlite3-dev và python3. Trên Mac, dùng Xcode Command Line Tools cho test và tải. Đo bằng GNU GCC cùng gcov tương ứng. Nếu chỉ có Apple Clang, cài GCC qua Homebrew rồi chạy các lệnh sau.

```sh
brew install gcc
v=$(brew list --versions gcc | awk '{print $2}' | cut -d. -f1)
COVERAGE_CC="gcc-$v" COVERAGE_GCOV="gcov-$v" make coverage
```

## Các ca bổ sung

| File | Hành vi được kiểm tra |
| --- | --- |
| tests/check_client.c | Giả lập server, kiểm tra phản hồi sai, giới hạn nhập, file trùng tên và tải thiếu byte |
| tests/check_server.c | Gọi hàm xử lý lệnh, kiểm tra vòng đời nhóm, lỗi thread, SQLite rollback và phục hồi dữ liệu |
| tests/check_disk.c | Mô phỏng đầy ổ đĩa, lỗi thao tác, ngắt I/O và dọn bản sao dở |
| tests/check_io.c | Socket ngắt, đường dẫn sai, symlink, thư mục đầy và dọn file tạm |

Các test cố ý tạo lỗi như từ chối kết nối, FOREIGN KEY, EMFILE và thiếu thư mục. Đọc dòng PASS tương ứng và mã thoát của make. Một số test đưa tệp C vào chương trình test để gọi trực tiếp hàm static hoặc thay lời gọi hệ điều hành bằng hàm giả. Việc thay thế chỉ có trong chương trình test.

## Kết quả bao phủ dòng

Đo bằng GCC --coverage và gcov -j cho make test-c, gồm unit test và test thành phần C có socket, file hoặc SQLite tạm. Loại mã test, mock và thư viện ngoài. Bao gồm cả hai main và các dòng thực thi trong common. Mỗi dòng nguồn chỉ đếm một lần theo đường dẫn và số dòng. Dòng được tính đã chạy khi có ít nhất một lần thực thi. Bản build ứng dụng chưa chạy vẫn góp dòng vào mẫu số. Không cộng kết quả Python E2E hay load test. Đây là line coverage tổng hợp, chưa đo branch coverage hay tỷ lệ riêng của các unit test cô lập hoàn toàn.

Source | Lines hit | Executable | Line coverage
---|---:|---:|---:
client/main.c | 176 | 192 | 91.67%
common/commands.h | 7 | 7 | 100.00%
common/net.c | 48 | 50 | 96.00%
server/audit.c | 60 | 65 | 92.31%
server/auth.c | 43 | 46 | 93.48%
server/commands_audit.c | 17 | 17 | 100.00%
server/commands_groups.c | 98 | 100 | 98.00%
server/commands_storage.c | 215 | 231 | 93.07%
server/groups.c | 253 | 263 | 96.20%
server/main.c | 143 | 158 | 90.51%
server/persistence.c | 164 | 170 | 96.47%
server/storage.c | 367 | 397 | 92.44%
server/transfer.c | 174 | 188 | 92.55%
**Total** | 1765 | 1884 | **93.68%**

## Tải TCP cục bộ

Mỗi luồng dùng tài khoản và kết nối riêng. Barrier đồng bộ sau đăng ký và đăng nhập. Mỗi client gửi tuần tự 25 PING và 25 LIST_GROUPS xen kẽ. Lượt file dùng 10 nhóm riêng, mỗi client upload 5 file và tải lại cả 5 để so sánh byte. Đo từ sau khi chuẩn bị, tính số phản hồi đúng trên giây và p95 theo thứ tự tăng dần. p95 là mốc mà ít nhất 95% yêu cầu thành công có độ trễ nhỏ hơn hoặc bằng. Các số liệu dưới đây là một lần chạy trên localhost, chưa xác định sức tải cực đại hoặc độ trễ Internet.

```text
Local TCP | PING + LIST_GROUPS | setup excluded
 1 clients | 50/50 OK | failed/skipped 0 | 45.3 req/s | p95 43.95 ms
10 clients | 500/500 OK | failed/skipped 0 | 446.0 req/s | p95 44.28 ms
32 clients | 1600/1600 OK | failed/skipped 0 | 1399.3 req/s | p95 45.76 ms
50 clients | 2500/2500 OK | failed/skipped 0 | 2105.1 req/s | p95 47.70 ms
Local TCP | UPLOAD + DOWNLOAD | 64 KiB per file | one group per client
10 clients | 100/100 OK | failed/skipped 0 | 3477.1 req/s | p95 4.51 ms
```
