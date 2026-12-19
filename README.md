# Online Auction Server (C)

Ứng dụng đấu giá trực tuyến chạy trên TCP Socket, viết bằng C. Server sử dụng `poll()` để phục vụ nhiều kết nối trên một luồng. Client dùng `poll()` để theo dõi bàn phím và socket.

[Xem hướng dẫn đọc mã nguồn và bảo vệ đồ án](docs/CODE_GUIDE.md)

## 1. Chức năng

### Kết nối và giao thức TCP

- Server mặc định lắng nghe tại cổng `8080`; có thể chọn cổng khác bằng tham số dòng lệnh: `./auction_server [port]`.
- Mỗi lệnh kết thúc bằng ký tự xuống dòng `\n`; server xử lý được nhiều lệnh trong cùng một luồng TCP.
- Hỗ trợ nhiều client đồng thời bằng `poll()`.
- Mỗi client có bộ đệm và trạng thái nhập liệu riêng.
- Client không hoạt động quá thời gian cấu hình sẽ bị ngắt kết nối. Mặc định: 10 phút (`CLIENT_IDLE_TIMEOUT_MS`).
- Gửi dữ liệu theo kiểu non-blocking; client đọc quá chậm có thể bị ngắt để không làm nghẽn server.

### Tài khoản

- `REGISTER`: đăng ký tài khoản.
- `LOGIN` / `LOGOUT`: đăng nhập và đăng xuất.
- `CHANGE_PASSWORD`: đổi mật khẩu sau khi xác thực mật khẩu hiện tại.
- Tài khoản được lưu trong file `users.db` và được nạp lại khi server khởi động.
- File dữ liệu được tạo với quyền truy cập chỉ dành cho chủ sở hữu (`0600`) trên hệ thống hỗ trợ POSIX.
- **Khóa tạm khi đăng nhập sai:** sai mật khẩu 5 lần liên tiếp cho cùng một tài khoản thì tài khoản bị khóa 60 giây. Trong thời gian khóa, mọi lần đăng nhập (kể cả mật khẩu đúng, từ bất kỳ client nào) đều bị từ chối với `ERROR Account temporarily locked. Try again in N seconds`; các lần thử trong lúc bị khóa không được tính thêm và không kéo dài thời gian khóa. Đăng nhập đúng sẽ đặt lại bộ đếm. Tên đăng nhập không tồn tại không bao giờ bị báo là bị khóa. Trạng thái khóa chỉ nằm trong RAM nên được xóa khi restart server.

**Lưu ý bảo mật:** phiên bản hiện tại lưu mật khẩu dạng văn bản thuần trong `users.db`, chưa sử dụng thuật toán băm mật khẩu. Không dùng dữ liệu hoặc mật khẩu thật trong môi trường triển khai thực tế.

### Phòng đấu giá

- Tạo phòng, liệt kê phòng, tham gia và rời phòng.
- Mỗi tài khoản có thể sở hữu tối đa 10 phòng.
- Mỗi kết nối đã đăng nhập chỉ tham gia một phòng tại một thời điểm.
- Server phát sự kiện thành viên tham gia/rời phòng cho các thành viên còn lại. Khi vào phòng thành công, server gửi thêm một dòng `AUCTION_STATUS` mô tả vật phẩm đang đấu giá (hoặc `NO_ACTIVE_ITEM`).
- **Xóa phòng (`DELETE_ROOM`):** chỉ chủ phòng được xóa, và chỉ khi phòng không có phiên đang chạy hoặc đang chờ `NEXT_ITEM` (nếu cần, dùng `STOP_AUCTION` trước). Khi xóa, các thành viên khác nhận `EVENT ROOM_DELETED <room_id> <room_name>` và bị đưa ra khỏi phòng; toàn bộ vật phẩm của phòng (kể cả vật phẩm đã bán) được giải phóng và chỗ chứa phòng được trả lại, nên chủ phòng có thể tạo phòng mới (kể cả dùng lại tên cũ). ID phòng không bao giờ được dùng lại. Lịch sử kết quả đấu giá không bị mất khi xóa phòng.

### Vật phẩm và phiên đấu giá

- Chủ phòng có thể thêm, liệt kê và xóa vật phẩm chưa đưa vào đấu giá.
- Mỗi phòng chứa tối đa 20 vật phẩm; toàn server tối đa 500 vật phẩm.
- Chủ phòng chọn danh sách vật phẩm và thứ tự đưa lên đấu giá.
- Thành viên trong phòng có thể đặt giá (`BID`) hoặc mua ngay (`BUY_NOW`). `BUY_NOW` chỉ dùng được cho vật phẩm đang được đấu giá (vật phẩm hiện tại của phòng); vật phẩm chưa đưa lên đấu giá hoặc đang xếp hàng sẽ bị từ chối với `ERROR Item is not being auctioned`.
- Server kiểm tra giá tối thiểu, cập nhật người dẫn đầu và phát sự kiện tới thành viên trong phòng.
- Có trạng thái phiên, bộ đếm gọi giá, chuyển vật phẩm tiếp theo và dừng phiên có xác nhận.
- `AUCTION_STATUS` hiển thị vật phẩm đang đấu giá, giá hiện tại, người dẫn đầu, số lần gọi và thời gian còn lại.

### Lịch sử kết quả đấu giá

- Mỗi vật phẩm kết thúc được ghi một dòng vào file `auction_history.db` (các cột cách nhau bằng tab: thời gian, ID phòng, ID vật phẩm, tên vật phẩm, người bán, kết quả, người thắng, giá). Các trường hợp được ghi:
  - `SOLD`: bán bằng ba lần gọi giá, bằng `BUY_NOW`, hoặc bằng lần đặt giá đạt giá mua ngay.
  - `NO_SALE`: chủ phòng dùng `NEXT_ITEM` bỏ qua vật phẩm không có ai đặt giá.
- Dừng phiên (`STOP_AUCTION`) hoặc hết giờ `NO_BIDS` không ghi lịch sử, vì vật phẩm quay về trạng thái `PENDING`.
- Lệnh `HISTORY` (không có tham số) hiển thị tối đa 20 bản ghi mới nhất, mới nhất trước, mà tài khoản đang đăng nhập là người bán (`ROLE SELLER`, thấy cả `NO_SALE`) hoặc người thắng (`ROLE BUYER`):

```text
HISTORY
OK HISTORY
RECORD 2026-12-04T08:30:59 ROOM 1 ITEM 1 Laptop SELLER seller RESULT SOLD WINNER buyer PRICE 500000 ROLE BUYER
END_HISTORY
```

- Chưa có bản ghi nào thì server trả `NO_RECORDS`. File lịch sử không có thì được xem như rỗng; dòng bị hỏng hoặc không hợp lệ được bỏ qua.
- Dữ liệu lịch sử được giữ sau khi restart server.

### Nhật ký và kiểm thử

- Các sự kiện server, kết nối, lệnh, tài khoản, phòng và đấu giá được ghi vào `auction_server.log`.
- Logger chỉ ghi tên lệnh, không ghi nội dung password.
- Có unit test, kiểm thử gửi non-blocking cho slow client, kiểm thử tham số cổng, đo coverage bằng gcov và kiểm thử tải TCP đồng thời.

## 2. Cấu trúc thư mục

```text
src/
├── server.c             # TCP server, poll(), tham số cổng, timeout và gửi dữ liệu
├── client.c             # Client terminal
├── client_handler.c     # Phân tích và xử lý lệnh
├── common.h             # Struct, enum và hằng số dùng chung
├── user.c / user.h      # Tài khoản, lưu trữ users.db và khóa đăng nhập
├── room.c / room.h      # Quản lý phòng (tạo, tham gia, rời, xóa)
├── item.c / item.h      # Vật phẩm và nghiệp vụ đấu giá
├── history.c / history.h # Lịch sử kết quả đấu giá (auction_history.db)
├── logger.c / logger.h  # Ghi nhật ký
├── Makefile
└── tests/
    ├── test_core.c      # Unit test nghiệp vụ lõi
    ├── test_send.c      # Kiểm thử gửi non-blocking / slow client và tham số cổng
    ├── test_poll.py     # TCP, xử lý EOF và hẹn giờ khi không có lệnh
    ├── load_test.py     # Kiểm thử tải TCP đồng thời
    └── README.md        # Hướng dẫn kiểm thử chi tiết
```

## 3. Yêu cầu

- GCC hỗ trợ C11.
- GNU Make.
- Linux hoặc WSL (một số API được sử dụng thuộc POSIX).
- Python 3 nếu chạy kiểm thử tải.

## 4. Biên dịch và chạy

Tại thư mục gốc, chạy `make -B` rồi mở `./server` và `./client` ở hai terminal riêng. Nếu dùng Makefile trong `src/`, hãy vào thư mục này trên cả hai terminal. Các lệnh bên dưới dùng thư mục `src/`.

```bash
cd src
make -B
```

Lệnh trên tạo hai chương trình `auction_server` và `client`. Server đọc `users.db` theo thư mục chạy chương trình.

**Terminal 1 – chạy server:**

```bash
./auction_server
```

Mặc định server nghe tại cổng `8080`. Để chọn cổng khác, truyền cổng làm tham số:

```bash
./auction_server 5753
```

Cổng phải là số nguyên từ 1 đến 65535. Cổng sai hoặc thừa tham số thì server in thông báo lỗi kèm dòng `Usage: ./auction_server [port]` ra stderr và thoát với mã 1, trước khi mở socket hay ghi log. Cổng mặc định khi không truyền tham số có thể đổi lúc biên dịch bằng `-DPORT=<port>`.

**Terminal 2 – chạy client:**

```bash
./client
```

Hoặc chỉ định địa chỉ IPv4 và cổng:

```bash
./client 127.0.0.1 8080
```

Client không tự biết server đang chạy ở cổng nào: chạy `./client` không tham số sẽ nối vào cổng mặc định `8080`. Nếu server chạy cổng khác, hãy truyền cổng đó, ví dụ `./client 127.0.0.1 5753`. Khi chạy server trên máy chủ từ xa (ví dụ AWS EC2), dùng địa chỉ IPv4 công khai của máy và mở cổng tương ứng (TCP, chiều vào) trong Security Group.

Dừng server bằng `Ctrl+C`. Sau khi thay đổi mã nguồn, dừng server cũ và chạy lại `make` trước khi khởi động server mới.

## 5. Sử dụng các lệnh

Gõ lệnh viết hoa trong client.

**Quy tắc nhập lệnh:** mọi lệnh cần tham số bắt buộc đều có hai cách dùng: gõ đủ tham số trên một dòng, hoặc chỉ gõ tên lệnh rồi nhấn Enter để server hỏi lần lượt từng tham số (ví dụ `REGISTER` hỏi `New username:` rồi `New password:`). Nhập sai ở bước nào thì server báo lỗi và hỏi lại đúng bước đó; lỗi nghiệp vụ (ví dụ không phải chủ phòng) thì kết thúc lệnh. Các lệnh có tham số tùy chọn và đã có giá trị mặc định (`LIST_ITEMS`, `AUCTION_STATUS`) chạy ngay khi gõ không tham số.

| Lệnh | Chức năng / cú pháp |
|---|---|
| `PING` | Kiểm tra kết nối |
| `HELP` | Hiển thị danh sách lệnh |
| `REGISTER` hoặc `REGISTER <username> <password>` | Đăng ký tài khoản; dạng không tham số sẽ hỏi username/password |
| `LOGIN` hoặc `LOGIN <username> <password>` | Đăng nhập; sai mật khẩu 5 lần liên tiếp thì tài khoản bị khóa 60 giây |
| `LOGOUT` | Đăng xuất và tự rời phòng nếu đang tham gia |
| `CHANGE_PASSWORD` | Đổi mật khẩu qua các bước xác thực mật khẩu cũ và nhập mật khẩu mới |
| `CREATE_ROOM` hoặc `CREATE_ROOM <room_name>` | Tạo phòng |
| `LIST_ROOMS` | Liệt kê phòng, chủ phòng và số thành viên |
| `JOIN_ROOM` hoặc `JOIN_ROOM <room_id>` | Tham gia phòng |
| `LEAVE_ROOM` | Rời phòng hiện tại |
| `DELETE_ROOM` hoặc `DELETE_ROOM <room_id>` | Chủ phòng xóa phòng không có phiên đang chạy; thành viên được thông báo và vật phẩm của phòng được giải phóng |
| `ADD_ITEM` hoặc `ADD_ITEM <name> <start_price> <buy_now_price> ["detail"]` | Chủ phòng thêm vật phẩm. Mô tả tối đa 255 byte, có thể chứa khoảng trắng. Khi nhập từng bước, server hỏi tên, giá khởi điểm, giá mua ngay rồi mô tả. Với lệnh một dòng, đặt mô tả trong dấu ngoặc kép. |
| `MORE_INF_ITEM [item_id]` | Người đã đăng nhập xem mô tả theo ID. Gõ riêng tên lệnh để nhập ID ở dòng tiếp theo. |
| `LIST_ITEMS` | Liệt kê vật phẩm trong phòng hiện tại |
| `LIST_ITEMS <room_id>` | Liệt kê vật phẩm của phòng chỉ định |
| `REMOVE_ITEM` hoặc `REMOVE_ITEM <item_id>` | Chủ phòng xóa vật phẩm còn ở trạng thái `PENDING`; dạng không tham số sẽ hỏi `Item ID:` |
| `AUCTION_STATUS` | Xem trạng thái đấu giá của phòng hiện tại |
| `AUCTION_STATUS <room_id>` | Xem trạng thái đấu giá của phòng chỉ định |
| `START_AUCTION <item_id> [item_id ...]` | Chủ phòng chọn vật phẩm và thứ tự đấu giá |
| `START_AUCTION f` | Chủ phòng mở đấu giá tất cả vật phẩm PENDING trong phòng đang tham gia. |
| `START_AUCTION` | Nhập danh sách ID ở dòng tiếp theo; dùng `f` để chọn tất cả vật phẩm đang `PENDING` |
| `BID` hoặc `BID <item_id> <price>` | Đặt giá cho vật phẩm đang đấu giá; dạng không tham số sẽ hỏi `Item ID:` rồi `Price:` |
| `BUY_NOW` hoặc `BUY_NOW <item_id>` | Mua vật phẩm đang đấu giá theo giá mua ngay; dạng không tham số sẽ hỏi `Item ID:` |
| `NEXT_ITEM` | Chủ phòng chuyển sang vật phẩm tiếp theo trong danh sách đã chọn |
| `STOP_AUCTION` | Chủ phòng đang ở trong phòng yêu cầu dừng phiên hiện tại và xác nhận `y` hoặc `n` |
| `HISTORY` | Xem tối đa 20 kết quả đấu giá gần nhất mà bạn là người bán hoặc người thắng |
| `QUIT` | Đóng kết nối client |

### Ví dụ một luồng sử dụng

```text
REGISTER
New username: seller
New password:

LOGIN
Username: seller
Password:

CREATE_ROOM DemoRoom
OK ROOM_CREATED ID: 1
JOIN_ROOM 1
OK JOINED_ROOM DemoRoom
ADD_ITEM Laptop 1000000 3000000
OK ITEM_ADDED ID: 1
LIST_ITEMS
START_AUCTION 1
```

Một client khác đăng ký/đăng nhập, tham gia phòng rồi đặt giá (dạng một dòng hoặc dạng hỏi từng tham số):

```text
LOGIN buyer password123
JOIN_ROOM 1
BID 1 1100000

BID
Item ID: 1
Price: 1200000
OK BID_ACCEPTED 1 PRICE 1200000
```

Các thành viên khác trong phòng nhận những dòng sự kiện `EVENT` do server phát. Có thể dùng `AUCTION_STATUS` để kiểm tra giá hiện tại và người đang dẫn đầu, và `HISTORY` để xem kết quả các vật phẩm đã kết thúc.

Khi phiên kết thúc và không cần dùng phòng nữa, chủ phòng có thể xóa phòng để giải phóng chỗ:

```text
STOP_AUCTION
Stop auction? (y/n): y
DELETE_ROOM
Room ID: 1
OK ROOM_DELETED ID: 1
```

**Quy tắc giá:** giá khởi điểm và giá mua ngay phải là số nguyên dương; giá mua ngay phải lớn hơn giá khởi điểm. Mỗi lần đặt giá thông thường phải cao hơn giá hiện tại ít nhất `10.000` VND (lần đặt đầu tiên phải cao hơn giá khởi điểm ít nhất `10.000` VND). Đặt giá đạt hoặc vượt giá mua ngay sẽ chốt mua ngay theo giá `BUYNOW` đã niêm yết. `BUY_NOW` chỉ áp dụng cho vật phẩm đang được đấu giá.

**Chu kỳ đấu giá:** nếu không có giá hợp lệ trong 5 phút kể từ khi vật phẩm bắt đầu, server dừng vật phẩm với lý do `NO_BIDS`. Sau giá hợp lệ gần nhất, server chờ 3 phút rồi phát lần lượt `Going once`, `Going twice`, `Going three times` cách nhau 1 phút; sau lần gọi thứ ba, vật phẩm được chốt và thông báo người thắng. Giá hợp lệ mới sẽ đặt lại bộ đếm gọi giá. Sau khi bán, chủ phòng cần dùng `NEXT_ITEM`; nếu không chuyển trong 5 phút, server dừng phiên với lý do `NEXT_ITEM_TIMEOUT`.

## 6. Thử giao thức bằng netcat

Có thể dùng `nc` thay cho client terminal:

```bash
nc 127.0.0.1 8080
```

Ví dụ:

```text
PING
HELP
REGISTER buyer password123
LOGIN buyer password123
LIST_ROOMS
HISTORY
QUIT
```

`nc` không ẩn password khi nhập. Để nhập password ẩn, hãy dùng chương trình `./client`.

TCP là luồng byte: một lần `send()` ở client không đảm bảo tương ứng với một lần `recv()` ở server. Vì vậy, giao thức dùng `\n` để phân tách các lệnh, không dựa vào ranh giới gói tin.

## 7. Nhật ký

Server tạo `auction_server.log` trong thư mục làm việc hiện tại. Xem log:

```bash
cat auction_server.log
```

Theo dõi log liên tục:

```bash
tail -f auction_server.log
```

Log có timestamp và các sự kiện như khởi động/dừng server (kèm cổng đang dùng, ví dụ `SERVER_START port=5753`), client kết nối/ngắt kết nối/timeout, lệnh nhận được, đăng ký/đăng nhập, đăng nhập thất bại và khóa tài khoản (`LOGIN_FAILED`, `ACCOUNT_LOCKED`, `LOGIN_BLOCKED`), thao tác phòng (kể cả `ROOM_DELETED`), thêm/xóa vật phẩm, đặt giá, gọi giá, và lỗi ghi lịch sử (`HISTORY_WRITE_FAILED`). Password không được ghi vào log.

## 8. Kiểm thử

Chạy toàn bộ unit test và kiểm thử slow-client (kèm kiểm thử xử lý tham số cổng):

```bash
make test
python3 tests/test_poll.py
python3 ../tests/test_auth.py
```

Chạy đo coverage bằng gcov:

```bash
make coverage
```

Coverage hiện áp dụng cho các phần được biên dịch trong target `test_core`: `test_core.c`, `client_handler.c`, `user.c`, `room.c`, `item.c` và `history.c`; không đại diện cho độ phủ toàn bộ server/client.

Kiểm thử tải cần server đang chạy ở terminal khác:

```bash
make
./auction_server
```

Sau đó tại terminal khác:

```bash
make load-test
```

Hoặc chỉ định số client, host và port:

```bash
python3 tests/load_test.py --host 127.0.0.1 --port 8080 --clients 50
```

Bài kiểm thử tải mở nhiều kết nối đồng thời, kiểm tra lời chào kết nối và `PING`/`PONG`, sau đó báo tỷ lệ thành công và độ trễ phản hồi. Đây là smoke/load test cơ bản, không phải benchmark hiệu năng đấu giá trong môi trường production. Xem `tests/README.md` để biết thêm chi tiết.

`make test` và `make coverage` tự xóa `users.db` và `auction_history.db` trong thư mục `tests/` trước khi chạy để không bị dữ liệu cũ ảnh hưởng.

Dọn các file build:

```bash
make clean
make clean-coverage
```

## 9. Dữ liệu được lưu và giới hạn hiện tại

| Dữ liệu | Cách lưu | Sau khi restart server |
|---|---|---|
| Tài khoản | `users.db` | Được nạp lại |
| Lịch sử kết quả đấu giá | `auction_history.db` | Được giữ nguyên |
| Phòng đấu giá | RAM | Mất |
| Vật phẩm | RAM | Mất |
| Trạng thái phiên, giá và người thắng | RAM | Mất |
| Trạng thái khóa đăng nhập | RAM | Mất |
| Nhật ký | `auction_server.log` | Được giữ trong file |

Các giới hạn chính được định nghĩa trong `common.h` (và trong `user.c`, `history.h` cho các mục tương ứng):

- Tối đa 100 tài khoản.
- Username tối đa 31 byte; password tối đa 63 byte.
- Tối đa 100 phòng; mỗi tài khoản sở hữu tối đa 10 phòng (xóa phòng sẽ trả lại chỗ).
- Tối đa 500 vật phẩm toàn server; mỗi phòng tối đa 20 vật phẩm.
- Tên phòng và tên vật phẩm tối đa 49 byte.
- Giá tối đa `1.000.000.000.000` VND; bước tăng giá tối thiểu `10.000` VND.
- Dòng lệnh tối đa 1023 byte (với `BUFFER_SIZE` bằng 1024 byte, dành một byte cho `\0`).
- Timeout client không hoạt động mặc định là 600.000 ms (10 phút).
- Khóa đăng nhập: 5 lần sai liên tiếp thì khóa 60 giây (`MAX_LOGIN_FAILURES`, `LOGIN_LOCK_MS` trong `user.c`).
- `HISTORY` hiển thị tối đa 20 bản ghi (`HISTORY_LIMIT` trong `history.h`).
- Cổng server: số nguyên từ 1 đến 65535.

## 10. Các commit đã triển khai

1. **Reset client state và broadcast sự kiện thành viên:** làm sạch trạng thái client khi đóng kết nối; thông báo `MEMBER_JOINED` / `MEMBER_LEFT`.
2. **Trạng thái đấu giá:** bổ sung thông tin giá hiện tại, người dẫn đầu và lệnh `AUCTION_STATUS`; ghi log sự kiện đặt giá/gọi giá.
3. **Lưu tài khoản và đổi mật khẩu:** đọc/ghi `users.db`, hỗ trợ `CHANGE_PASSWORD`.
4. **Xử lý client chậm và timeout:** gửi non-blocking, ngắt client đọc quá chậm và client không hoạt động quá lâu.
5. **Kiểm thử và coverage:** unit test, slow-client test, gcov coverage và TCP load test.
6. **Giới hạn `BUY_NOW`:** chỉ cho phép mua ngay vật phẩm đang được đấu giá (vật phẩm hiện tại của phòng); thêm unit test cho các trường hợp bị từ chối và được chấp nhận.
7. **Nhập từng tham số cho `BID`, `BUY_NOW`, `REMOVE_ITEM`:** gõ lệnh không tham số thì server hỏi lần lượt từng giá trị, đồng bộ với `REGISTER`, `ADD_ITEM`...; dạng một dòng vẫn hoạt động; thêm test cho các luồng hỏi tham số.
8. **Lưu kết quả đấu giá và lệnh `HISTORY`:** ghi mỗi vật phẩm đã kết thúc vào `auction_history.db`; `HISTORY` liệt kê tối đa 20 bản ghi mới nhất của người bán hoặc người thắng; bỏ qua dòng hỏng.
9. **Khóa tạm khi đăng nhập sai nhiều lần:** khóa tài khoản 60 giây sau 5 lần sai mật khẩu liên tiếp, áp dụng cho cả `LOGIN` một dòng và dạng hỏi từng trường; ghi log `LOGIN_FAILED`, `ACCOUNT_LOCKED`, `LOGIN_BLOCKED`.
10. **`DELETE_ROOM`:** chủ phòng xóa phòng không có phiên đang chạy; thông báo `ROOM_DELETED` cho thành viên, giải phóng vật phẩm và chỗ chứa phòng.
11. **Cổng cấu hình được:** `./auction_server [port]`, kiểm tra cổng hợp lệ và in hướng dẫn sử dụng khi sai tham số; thêm test cho `parse_port` và xử lý tham số.

Các commit message gợi ý được lưu trong `COMMIT_MESSAGES.md`. Source ZIP ban đầu không có thư mục `.git`, vì vậy các mục trên mô tả các nhóm thay đổi, không phải lịch sử commit Git đã được tạo sẵn.
