# Đọc mã nguồn và bảo vệ đồ án đấu giá TCP

Nếu chỉ có 15 phút, hãy mở [vòng lặp server](../src/server.c#L260), đọc mục 2, lần theo một lệnh ở mục 6 rồi chạy kịch bản ở mục 9. Khi cần tìm chi tiết, dùng Ctrl+F với đúng tên biến hoặc hàm. Số dòng trong bảng tính theo bản chuyển sang poll, có thể dùng Ctrl+G trong VS Code.

## 1. Bản đồ chương trình

Server giữ dữ liệu và quyết định một lệnh có hợp lệ hay không. Mỗi người chạy một tiến trình client. Server có **một luồng xử lý nhiều kết nối TCP**. Mỗi lượt, hệ điều hành báo socket nào sẵn sàng, server xử lý lần lượt các socket đó. Người bán có thể đang gõ tên món hàng trong khi người mua ở phòng khác vẫn nhận thông báo.

```text
Bàn phím → client.c → TCP → server.c → client_handler.c
              ↑                ↑            ├── user.c  ↔ users.db
              │                │            ├── room.c  ↔ rooms[], clients[]
              │                │            └── item.c  ↔ items[], rooms[]
              └──── TCP ← send_message ← phản hồi riêng hoặc broadcast_to_room
                             logger.c → auction_server.log
```

| File | Nên tìm gì ở đây |
|---|---|
| [common.h](../src/common.h) | Hằng số, enum, struct và khai báo extern của server. Đọc trước khi xem nghiệp vụ. |
| [server.c](../src/server.c) | Cấp phát dữ liệu dùng chung, mở cổng, poll, nhận và ghép dòng, gửi, đóng kết nối. |
| [client.c](../src/client.c) | Chương trình riêng có main riêng. Đọc bàn phím, nhận tin và điều khiển echo trên terminal. |
| [client_handler.c](../src/client_handler.c) | Nhận một dòng, xác định bước hỏi đáp, tách tham số, kiểm tra cú pháp và gọi hàm nghiệp vụ. |
| [user.c](../src/user.c) | Tài khoản, phiên đăng nhập và lưu file. |
| [room.c](../src/room.c) | Quyền chủ phòng, thành viên và gửi sự kiện. |
| [item.c](../src/item.c) | Kho, thứ tự bán, giá, mua ngay, gọi giá, chốt và dừng. |
| [logger.c](../src/logger.c) | Ghi từng sự kiện kèm thời gian. |

Các file [client_handler.h](../src/client_handler.h), [user.h](../src/user.h), [room.h](../src/room.h), [item.h](../src/item.h) và [logger.h](../src/logger.h) khai báo hàm cho module khác gọi. Hàm có `static` ở phạm vi file chỉ dùng nội bộ file đó. `extern` trong common.h cho các file cùng tham chiếu đến vùng nhớ do server.c định nghĩa. Hai hàm cùng tên `main` và hai hàm `send_all` của client và server thuộc hai chương trình được liên kết riêng.

## 2. Giải thích poll ngay trên code

### Đối chiếu với hai bài thi thử

Trong bài đặt hàng, xem khối MAIN ở dòng mã mẫu 155–186. Trong bài bãi đỗ xe, xem vòng lặp server dòng 188 trở đi và client ở mục 6.4. Cả hai server đặt listener ở ô đầu, đăng ký POLLIN, gọi poll rồi kiểm tra revents. [Server của đồ án](../src/server.c#L260) giữ thứ tự này. [Client](../src/client.c#L150) dùng hai ô như bài bãi đỗ xe.

| Trong bài mẫu | Trong đồ án | Lý do |
|---|---|---|
| listener | server_fd ở fds[0] | Socket chuyên nhận kết nối mới. |
| logged_in và buffer | clients[i].user_index, buffer, length, input_state | Mỗi người có nhiều bước hỏi đáp, phòng và dòng đang nhập riêng. |
| Dồn phần tử cuối vào ô vừa trống | Giữ vị trí, đặt socket_fd bằng -1 khi reset | Dễ theo dõi cùng một client qua các lần gọi và khi ngắt vì timeout. |
| poll chờ vô hạn | Server tính timeout theo mili giây, client chờ vô hạn | Server còn phải chủ động gọi giá kể cả khi phòng im lặng. |

### main của server tại dòng 210

1. Bỏ qua SIGPIPE để lỗi gửi tới peer đã đóng được xử lý qua giá trị trả về. Khởi tạo các ô bằng reset_client, xóa mảng phòng và vật phẩm, nạp users.db.
2. `socket(AF_INET, SOCK_STREAM, 0)` tạo socket TCP IPv4. `option = 1` bật SO_REUSEADDR. `server_address` giữ họ địa chỉ, INADDR_ANY và cổng qua htons. `bind` gắn địa chỉ, `listen(server_fd, 10)` mở hàng chờ kết nối. Số 10 là tham số backlog. Số phiên đã nhận được quản lý riêng bằng MAX_CLIENTS.
3. Đặt listener vào fds[0]. Mỗi vòng xử lý phiên hết hạn, xử lý timer đấu giá rồi lấy thời gian hiện tại. Duyệt clients để dựng lại phần còn lại của fds và chọn thời gian chờ.
4. Gọi `poll(fds, nfds, timeout)` tại dòng 287. Nếu hết thời gian, quay lại đầu vòng ngay để chạy các timer. Nếu có hoạt động, nhận kết nối mới rồi duyệt các ô từ 1 đến nfds - 1. Client mới được theo dõi từ vòng sau.
5. Khi vòng lặp bị thoát bởi lỗi poll hoặc listener, server dọn các client, ghi SERVER_STOP và đóng listener. Server chỉ xử lý riêng SIGPIPE. Nhấn Ctrl+C có thể kết thúc tiến trình trực tiếp.

| Biến / cờ | Ý nghĩa khi đọc code |
|---|---|
| fds | Mảng MAX_CLIENTS + 1 phần tử struct pollfd. Mỗi phần tử có fd, events, revents. |
| fd | Số hiệu do hệ điều hành cấp. Giá trị âm được poll bỏ qua. |
| events | Cờ muốn theo dõi, ở đây là POLLIN. |
| revents | Các bit hệ điều hành trả về trong lần chờ vừa xong. Dùng phép AND bit vì nhiều cờ có thể xuất hiện cùng lúc. |
| nfds | Độ dài phần đầu mảng cần đưa cho poll, ít nhất 1. Nếu client cuối còn mở là clients[i], nó ở fds[i+1], nên cần i+2 ô kể cả listener. |
| ready | Số ô có sự kiện. 0 là hết thời gian, âm là lỗi. EINTR cho phép quay lại vòng lặp khi bị tín hiệu ngắt. |
| POLLIN | Ở listener thì gọi accept. Ở client thì đọc, có thể nhận dữ liệu hoặc gặp EOF. |
| POLLHUP, POLLERR, POLLNVAL | Đầu kia ngắt, lỗi I/O hoặc descriptor không hợp lệ. Nếu có cả POLLIN, ưu tiên đọc phần còn lại. Các vòng sau tiếp tục cho đến khi hết dữ liệu hoặc đóng. |
| wait_ms, now_ms, idle_left | Thời gian tới hạn gần nhất, mốc hiện tại và số ms trước khi một client bị ngắt vì im lặng. |
| timeout | Kiểu int truyền vào poll, chặn trên ở INT_MAX. -1 chờ vô hạn, 0 kiểm tra ngay, số dương là số ms chờ tối đa. |

Ví dụ A, B, C có fd lần lượt là 5, 8, 12. B thoát trong lúc C đang nhập mật khẩu. Ở vòng kế tiếp có thể thấy bảng sau.

| Ô poll | fd | Dữ liệu tương ứng |
|---|---|---|
| fds[0] | 3 | listener |
| fds[1] | 5 | clients[0] của A |
| fds[2] | -1 | clients[1] trống |
| fds[3] | 12 | clients[2] của C vẫn ở LOGIN_PASSWORD |

Ở đây nfds bằng 4 dù chỉ có hai khách. Khi fds[3] báo POLLIN, vòng đọc dùng `read_client(3 - 1)`. Khách mới có thể dùng clients[1] sau khi reset. Không được dùng số 12 làm chỉ số vào clients.

### Các hàm trong server.c

| Dòng | Hàm | Đầu vào, biến chính và tác dụng |
|---|---|---|
| 32 | server_monotonic_ms | Đọc CLOCK_MONOTONIC vào now, đổi giây và nano giây thành ms, lỗi trả -1. Dùng đo khoảng thời gian. |
| 39 | send_all | Gửi length byte từ data tới socket_fd. total là số byte đã gửi, sent là kết quả lần gần nhất. MSG_DONTWAIT giúp tránh chờ client chậm. EINTR thử lại. Khi EAGAIN, EWOULDBLOCK hoặc ENOBUFS, ghi CLIENT_SLOW_DROPPED một lần và shutdown hai chiều. Trả tổng byte hoặc -1. |
| 69 | send_message | Lấy strlen(message) rồi gọi send_all. Chuỗi phản hồi tự chứa ký tự xuống dòng. |
| 74 | reset_client | Dọn ô index, đặt fd, tài khoản, phòng bằng -1, trở lại INPUT_COMMAND và xóa dữ liệu tạm. |
| 90 | close_client | Lưu username, old_room_id để ghi log, rời phòng, giải phóng phiên User, close rồi reset. Thứ tự này giữ đủ thông tin để báo MEMBER_LEFT. |
| 116 | process_client_timeouts | So now_ms với last_activity_ms từng kết nối. Đủ 10 phút thì log CLIENT_TIMEOUT và đóng. |
| 134 | accept_client | accept trả client_fd riêng. Chọn ô trống đầu tiên, ghi giờ, gửi lời chào. Hết ô thì gửi ERROR Server is full và đóng kết nối mới. |
| 156 | read_client | Nhận một khối incoming bằng recv với MSG_DONTWAIT. received dương cập nhật hoạt động, 0 là EOF, lỗi tạm thời thì chờ lượt sau. Duyệt j và ch để ghép từng dòng. |
| 210 | main | Sở hữu listener và vòng lặp poll, điều phối các hàm trên. |

### TCP truyền dòng ra sao

Giả sử nhận hai khối `"BI"` và `"D 2 110000\nPING\nLO"`. Sau khối đầu, buffer của client chứa BI và length bằng 2. Khi gặp LF đầu tiên ở khối sau, server chèn byte kết thúc chuỗi `\0`, gọi handle_command cho BID, rồi xóa buffer. PING cũng được xử lý ngay. LO còn lại cho lần sau. Mỗi lần recv có thể mang một phần dòng hoặc nhiều dòng.

`line` trỏ tới phần sau khoảng trắng đầu dòng. `should_close` được tính trước khi bộ tách token sửa chuỗi. QUIT đúng cú pháp ở INPUT_COMMAND mới đóng kết nối sau khi trả OK Goodbye. QUIT tại bước nhập mật khẩu là dữ liệu. Dòng vượt 1023 byte trước LF bị báo lỗi và đóng kết nối. Trước mỗi dòng hoàn chỉnh, server chạy lại process_auction_timers để một loạt lệnh liên tục vẫn phải tuân theo hạn chốt giá.

## 3. Dữ liệu trong common.h và server.c

### Các giới hạn

| Hằng số | Giá trị mặc định | Ý nghĩa |
|---|---|---|
| PORT | 8080 | Cổng server. Có thể đổi khi biên dịch với -DPORT. |
| MAX_CLIENTS | 1024 | Số ô kết nối kể cả guest. Khả năng mở thực tế còn phụ thuộc giới hạn descriptor của hệ điều hành. |
| BUFFER_SIZE, RESPONSE_SIZE | 1024, 2048 | Khối nhận và vùng ghép lệnh mỗi phiên, vùng tạo phản hồi trong handler. Client có BUFFER_SIZE riêng bằng 4096. |
| CLIENT_IDLE_TIMEOUT_MS | 600000 | Hạn im lặng tính từ lúc kết nối hoặc lần gần nhất server nhận được byte. Nhận thông báo thụ động không làm mới hạn này. |
| MAX_USERS, USERNAME_SIZE, PASSWORD_SIZE | 100, 32, 64 | Tối đa 100 tài khoản, username 31 byte, password 63 byte, dành một byte cuối cho ký tự kết thúc. |
| MAX_ROOMS, MAX_ROOMS_PER_USER, ROOM_NAME_SIZE | 100, 10, 50 | 100 phòng toàn hệ thống, 10 phòng mỗi chủ, tên tối đa 49 byte. |
| MAX_ITEMS, MAX_ITEMS_PER_ROOM, ITEM_NAME_SIZE | 500, 20, 50 | 500 món toàn hệ thống, 20 món mỗi phòng, tên tối đa 49 byte. Món ENDED còn chiếm ô. |
| MAX_PRICE, MIN_BID_INCREMENT | 1000000000000, 10000 | Giá trần và bước tối thiểu bằng VND. Giá dùng long long, hậu tố LL chỉ hằng số kiểu long long. |

Độ dài tính theo byte. Chữ tiếng Việt mã hóa UTF-8 có thể tốn nhiều byte. Giao thức dùng khoảng trắng phân cách tham số, nên khi demo hãy dùng tên như `Laptop_Dell`.

### Bốn mảng và các biến đếm

`clients[]` quản lý kết nối, `users[]` quản lý tài khoản, `rooms[]` quản lý phòng, `items[]` quản lý vật phẩm. `user_count` là số tài khoản đang lưu, kể cả người offline. `next_room_id` và `next_item_id` bắt đầu bằng 1 và tăng sau mỗi lần cấp ID. Khi xóa món, ô nhớ có thể tái sử dụng với ID mới. Vì vậy phải dùng find_item_by_id trước khi truy cập mảng theo ID giao thức.

| Trường của Client | Vai trò và lúc thay đổi |
|---|---|
| socket_fd | Socket trả về từ accept. -1 đánh dấu ô trống. |
| buffer, length | Dòng đang ghép và số byte đã lưu. Xóa sau mỗi dòng hoàn chỉnh. |
| user_index | Chỉ số users, -1 là guest. Login gán chỉ số, logout hoặc đóng kết nối xóa liên kết. |
| current_room_id | ID duy nhất của phòng đang tham gia, -1 khi ở ngoài. |
| input_state | Xác định dòng tiếp theo là lệnh, tên, giá, mật khẩu hay xác nhận. |
| pending_username | Giữ username giữa hai câu hỏi tên và mật khẩu. |
| pending_item_name, pending_start_price | Giữ dữ liệu ADD_ITEM cho tới khi có giá mua ngay. |
| pending_stop_item_id | Ghi nhớ món ở thời điểm hỏi y/n để xác nhận đúng phiên. 0 khi không chờ. |
| last_activity_ms | Mốc monotonic khi accept hoặc recv được dữ liệu. |
| slow_drop_logged | Cờ tránh ghi trùng sự kiện ngắt client chậm, xóa khi reset. |

| Trường của User | Vai trò |
|---|---|
| username, password | Chuỗi tên duy nhất và mật khẩu, được lưu qua lần khởi động. |
| is_logged_in, client_fd | Cờ đang đăng nhập và socket tương ứng. Khi offline là 0 và -1. Hai giá trị này chỉ tồn tại trong RAM. |

| Trường của AuctionRoom | Vai trò |
|---|---|
| room_id, room_name, owner | ID, tên phòng và username của chủ. Quyền sở hữu vẫn còn khi chủ rời phòng. |
| member_count | Số người đang ở trong phòng. Danh sách thực tế suy ra từ clients[].current_room_id. |
| current_item_id | 0 khi không có phiên. Khác 0 khi đang bán hoặc đã bán và chờ NEXT_ITEM. |
| auction_item_ids | Dãy ID theo thứ tự người bán chọn. |
| auction_item_count | Số phần tử hợp lệ trong dãy. Khi bằng 0, dữ liệu cũ trong mảng bị bỏ qua. |
| next_auction_item | Vị trí kế tiếp cần xét trong dãy, bắt đầu từ 0. Sau khi lấy món đầu tiên thường bằng 1. |
| is_active | Ô đang chứa phòng tồn tại. Phòng rỗng vẫn tồn tại. |

| Trường của AuctionItem | Vai trò |
|---|---|
| item_id, room_id, name | ID món duy nhất toàn server, ID phòng sở hữu và tên món. |
| start_price, buy_now_price | Giá khởi điểm và giá bán ngay. Giá mua ngay phải lớn hơn giá khởi điểm. |
| current_price | Ban đầu bằng start_price, sau đó là giá dẫn đầu hoặc giá chốt. |
| highest_bidder | Chỉ số trong users của người dẫn đầu hoặc người mua. -1 khi chưa có người đặt. Người dùng mất kết nối không làm mất giá đã đặt. |
| deadline_ms | Thời điểm tuyệt đối trên đồng hồ monotonic. 0 khi không hẹn xử lý tự động. Ý nghĩa phụ thuộc status và highest_bidder. |
| calls_sent | Số lần đã gọi giá sau BID gần nhất, từ 0 đến 3. |
| status | ITEM_PENDING trong kho, ITEM_AUCTIONING đang bán, ITEM_ENDED đã kết thúc. |
| is_active | 1 khi ô chứa món hợp lệ, kể cả đã kết thúc. Xóa bằng REMOVE_ITEM trả ô về 0. |

Ví dụ `clients[4].user_index = 2`, `clients[4].current_room_id = 7`, `items[0].highest_bidder = 2`. Người đặt giá có tên `users[2].username`. Muốn tìm chủ phòng phải lấy `r = find_room_by_id(7)`, kiểm tra r hợp lệ rồi đọc `rooms[r].owner`.

## 4. Client terminal và bộ phân tích lệnh

### client.c

| Dòng | Hàm | Vai trò và biến cần nhớ |
|---|---|---|
| 22 | restore_terminal | Nếu password_hidden đang bật, dùng saved_terminal phục hồi cài đặt terminal, in xuống dòng, flush và xóa cờ. |
| 31 | handle_signal | Nhận signum, đặt interrupted bằng 1. Kiểu volatile sig_atomic_t phù hợp cho cờ thay đổi trong signal handler. Vòng chính thực hiện dọn dẹp. |
| 36 | hide_password | Kiểm tra isatty. Sao chép thuộc tính vào terminal, tắt ECHO và ECHONL bằng tcsetattr. Khi stdin là pipe thì bỏ qua. |
| 52 | send_all | Gửi input cho tới khi total bằng length, gặp lỗi hoặc có tín hiệu. Thành công trả 0. |
| 68 | display_response | So khớp dòng với password_prompt, username_prompt, room_prompt. Câu hỏi được in kèm một khoảng trắng. Các dòng khác dùng puts. Chỉ yêu cầu mật khẩu mới tắt echo. |
| 95 | main | Đọc argc, argv, kiểm tra port bằng strtol và con trỏ end, đăng ký action xử lý tín hiệu, tạo socket client, điền addr, inet_pton chuyển IPv4 và connect. |

`host` và `port` mặc định lấy từ SERVER_IP và SERVER_PORT là 127.0.0.1 và 8080. Có thể gọi `./client 127.0.0.1 8080`. Tại dòng 161, `poll(fds, 2, -1)` chờ một trong hai nguồn.

- `fds[1]` là socket. Client ưu tiên nhận trước để kịp tắt echo. `incoming` giữ received byte vừa nhận, `response` và `response_length` ghép dòng tới LF rồi gọi display_response. Dòng dài quá bộ đệm làm client thoát với result bằng 1.
- `fds[0]` là STDIN_FILENO. `read` trả length byte vào input. Client khôi phục terminal, gửi và xóa input. EOF như Ctrl+D khi dòng rỗng dẫn đến shutdown với SHUT_WR và đặt fd bàn phím thành -1. Client vẫn nhận nốt phản hồi trước khi close.
- Muốn ẩn mật khẩu hãy nhập riêng LOGIN hoặc REGISTER rồi đợi câu hỏi. Gõ cả mật khẩu trên cùng dòng lệnh sẽ hiện trên màn hình. Việc tắt echo chỉ tác động terminal. TCP hiện truyền văn bản rõ.

### client_handler.c

| Dòng | Hàm | Vai trò |
|---|---|---|
| 13 | split_tokens | p chạy trên command, thay khoảng trắng phân cách bằng byte 0, tokens chứa con trỏ tới đầu từng từ. Trả count, hoặc max_tokens + 1 nếu quá nhiều. |
| 46 | valid_auth_input | Kiểm tra text có độ dài từ 1 đến limit - 1 và không chứa khoảng trắng. Được dùng cả cho tên phòng và tên món trong luồng hỏi đáp. |
| 60 | handle_auth_input | Dựa vào state và registering để tiếp tục đăng ký, đăng nhập hoặc đổi mật khẩu. Kiểm tra lại trùng tên sau khi nhận password vì client khác có thể đã đăng ký trước. |
| 135, 185 | parse_room_id, parse_item_id | Dùng strtol, kiểm tra errno, end và khoảng 1 đến 2147483647. ID món dùng lại cùng quy tắc. Sai trả -1. |
| 146 | parse_price | Chỉ chấp nhận 1 đến 13 chữ số, chuyển bằng strtoll rồi kiểm tra 0 < price ≤ MAX_PRICE. |
| 165, 173 | require_login, require_joined_room | Kiểm tra user_index, sau đó kiểm tra current_room_id nếu lệnh cần vào phòng. Tự gửi lỗi, trả 0 khi thiếu điều kiện. |
| 190 | handle_room_input | Kiểm tra tên trùng hoặc ID không tồn tại và hỏi lại, hợp lệ thì gọi create_room hoặc join_room. |
| 225 | handle_item_input | Nhận lần lượt tên, giá đầu và giá mua ngay. Khi hợp lệ gọi add_item rồi xóa dữ liệu tạm. |
| 279 | handle_auction_selection | Phân biệt f hoặc F kèm tùy chọn room_id với danh sách item_ids, kiểm tra số lượng và chuyển cho start_auction. |
| 314 | handle_command | Cắt CR/LF, kiểm tra input_state trước, sau đó mới tách lệnh. tokens[0] là tên lệnh, tokens[1] trở đi là tham số. response chứa thông báo lỗi khi cần. |

### InputState quyết định dòng kế tiếp

| Lệnh nhập riêng | Chuỗi trạng thái khi nhập đúng |
|---|---|
| REGISTER | REGISTER_USERNAME → REGISTER_PASSWORD → INPUT_COMMAND |
| LOGIN | LOGIN_USERNAME → LOGIN_PASSWORD → INPUT_COMMAND |
| CHANGE_PASSWORD | CHANGE_PASSWORD_CURRENT → CHANGE_PASSWORD_NEW → INPUT_COMMAND |
| CREATE_ROOM, JOIN_ROOM | CREATE_ROOM_NAME hoặc JOIN_ROOM_ID → INPUT_COMMAND |
| ADD_ITEM | ADD_ITEM_NAME → ADD_ITEM_START_PRICE → ADD_ITEM_BUY_NOW_PRICE → INPUT_COMMAND |
| START_AUCTION | START_AUCTION_ITEMS → INPUT_COMMAND |
| STOP_AUCTION có hoặc không có ID | STOP_AUCTION_CONFIRM → INPUT_COMMAND sau y hoặc n |

Ví dụ A gửi REGISTER. Server gửi câu hỏi, lưu REGISTER_USERNAME rồi quay lại poll. B gửi PING vẫn nhận OK PONG ngay. Khi A gửi tên, server chỉ đổi trạng thái A sang REGISTER_PASSWORD. Lệnh một dòng như `LOGIN alice pw` đi thẳng tới hàm nghiệp vụ. HELP, PING và QUIT là lệnh độc lập ở INPUT_COMMAND. Tên lệnh phân biệt chữ hoa và chữ thường.

## 5. Tài khoản, phòng và log

### user.c

| Dòng | Hàm | Cách xử lý |
|---|---|---|
| 15 | valid_field | Kiểm tra value theo capacity, loại chuỗi rỗng, khoảng trắng và dấu hai chấm vì file phân cách bằng dấu này. |
| 26 | find_user | Duyệt từ 0 đến user_count - 1, so username bằng strcmp. Trả chỉ số hoặc -1. |
| 33 | load_users | Đọc USERS_DB từng line, separator tách tên và password. Kiểm tra trùng, định dạng và giới hạn trên mảng tạm loaded. Chỉ chép count bản ghi sang users sau khi đọc thành công. File chưa tồn tại là lần chạy đầu. |
| 81 | save_users | Ghi USERS_DB_TMP với quyền 0600, fflush, fsync, fclose rồi rename sang USERS_DB. write_error đánh dấu lỗi ghi. Lỗi thì dọn file tạm. |
| 109 | register_user | Chỉ guest, dữ liệu hợp lệ, tên chưa tồn tại và còn chỗ. Tạo user ở cuối mảng. Nếu lưu thất bại thì giảm user_count và xóa ô vừa thêm. Đăng ký xong vẫn cần LOGIN. |
| 144 | login_user | Kiểm tra phiên hiện tại, tìm index, so password, chặn tài khoản đang đăng nhập ở nơi khác. Cập nhật cả User và Client. |
| 166 | verify_current_password | Kiểm tra chỉ số hợp lệ và mật khẩu hiện tại cho CHANGE_PASSWORD. |
| 172 | set_new_password | Sao lưu old_password, thay mật khẩu rồi lưu. Lỗi ghi thì khôi phục giá trị cũ. |
| 192 | logout_user | Lưu old_room_id để ghi log, rời phòng, xóa liên kết tài khoản và đưa phiên về guest. Socket vẫn hoạt động. |

`users.db` và `auction_server.log` nằm trong **thư mục làm việc khi chạy server**. Nếu chạy từ gốc rồi đổi sang chạy trong src, hai chương trình có thể thấy hai bộ dữ liệu khác nhau. Tài khoản lưu dạng `username:password` rõ. Phòng, vật phẩm, lịch sử giá trong RAM và đăng nhập không được nạp lại sau restart. Log là nhật ký, chương trình không đọc log để khôi phục phiên.

### room.c

| Dòng | Hàm | Cách xử lý |
|---|---|---|
| 8, 18 | find_room_by_id, find_room_by_name | Duyệt phòng có is_active, trả chỉ số hoặc -1. |
| 30 | remove_client_from_room | Lấy old_room_id, giảm member_count nếu dương, phát MEMBER_LEFT cho người còn lại, bỏ liên kết phòng và xóa pending_stop_item_id. Dùng chung khi rời, logout và ngắt kết nối. |
| 57, 68 | count_owned_rooms, is_room_owner | Đếm số phòng có owner khớp username hoặc kiểm tra quyền trong một phòng cụ thể. |
| 72 | create_room | Kiểm tra login, hạn mức, trùng tên, tìm slot trống, cấp ID, gán owner. Tạo xong member_count bằng 0. Chủ cũng phải JOIN_ROOM để thêm món. |
| 120 | list_rooms | Guest cũng xem được. Gửi OK ROOM_LIST, các dòng ROOM hoặc NO_ROOMS, cuối cùng END_ROOM_LIST. room_count đếm số dòng phòng. |
| 149 | join_room | Chặn vào phòng thứ hai. Gán ID, tăng số người, trả OK JOINED_ROOM kèm tên, báo MEMBER_JOINED cho người khác, gửi trạng thái hiện tại cho người mới. |
| 189 | leave_room | Yêu cầu đang trong phòng, gọi hàm dọn chung, log và trả OK LEFT_ROOM. |
| 211 | broadcast_to_room | Quét clients, bỏ ô trống và except_client_index, chỉ gửi cho các kết nối có đúng room_id. Truyền -1 để gửi cả phòng. |

### logger.c dòng 10

`log_event(format, ...)` mở LOG_FILE ở chế độ nối thêm. now là giờ hệ thống, time_info là thời gian địa phương, timestamp là chuỗi hiển thị. args gom tham số cho vfprintf. Mỗi sự kiện ghi một dòng rồi đóng file. Handler log tên lệnh ở tokens[0], các câu trả lời trong luồng hỏi đáp được xử lý trước bước ghi tên lệnh. Khi demo có thể mở terminal khác chạy `tail -f auction_server.log`.

## 6. Theo dấu một lệnh BID

Giả sử phòng Shop có món ID 2 giá đầu 100000, mua ngay 500000. Bob đã vào phòng và gửi `BID 2 110000`.

1. [client.c](../src/client.c#L161) thấy bàn phím sẵn sàng, đọc cả ký tự LF và gửi các byte tới server.
2. [server.c](../src/server.c#L301) thấy POLLIN ở ô kết nối, gọi read_client. Khi nhận đủ một dòng, server chạy timer trước rồi gọi handle_command.
3. [client_handler.c](../src/client_handler.c#L314) xác nhận đang ở INPUT_COMMAND, tách ba token BID, 2, 110000. Kiểm tra đăng nhập, ID và giá, gọi place_bid.
4. [item.c](../src/item.c#L652) tìm món và phòng, kiểm tra Bob là thành viên và không phải chủ. Món phải là ITEM_AUCTIONING và trùng current_item_id của phòng.
5. 110000 nhỏ hơn giá mua ngay. Hàm tính `minimum = 100000 + 10000`. Giá bằng minimum nên hợp lệ. Server cập nhật current_price, highest_bidder, đặt calls_sent về 0 và deadline_ms bằng thời điểm hiện tại cộng 180000.
6. Bob nhận `OK BID_ACCEPTED 2 PRICE 110000`. Người khác trong phòng nhận `EVENT BID_PLACED 2 BIDDER bob PRICE 110000`. Server ghi BID_ACCEPTED.

Nếu Alice cùng gửi 110000, ai được xử lý đầu tiên sẽ được ghi nhận. Lệnh sau đọc giá mới và nhận `ERROR Bid must be at least 120000`. Khi nhiều socket cùng sẵn sàng, vòng lặp duyệt theo thứ tự ô, một khối recv có thể chứa nhiều lệnh. Server không xác định ai bấm Enter trước theo đồng hồ máy khách. Không cần mutex cho cập nhật này vì chỉ có một luồng thực thi đoạn kiểm tra và ghi giá.

Nếu Bob gửi 600000, nhánh `price >= buy_now_price` chạy trước kiểm tra bước giá và chốt đúng 500000. Khi giá hiện tại đã là 495000, BID 500000 vẫn mua ngay được. Giá vượt MAX_PRICE bị trình phân tích từ chối trước khi vào nhánh này.

### Tra cứu toàn bộ item.c

| Dòng | Hàm | Cách xử lý và biến cục bộ |
|---|---|---|
| 22 | monotonic_ms | Cùng đơn vị ms với server_monotonic_ms. Dùng cho đồng hồ đấu giá trong module này. |
| 30, 40 | find_item_by_id, item_status_name | Tìm chỉ số ô hợp lệ theo ID hoặc -1. Chuyển ItemStatus sang PENDING, AUCTIONING, ENDED cho giao thức. |
| 50 | count_room_items | Đếm tất cả ô is_active của phòng, kể cả món đã kết thúc. |
| 62 | find_next_item | Tìm best có ID nhỏ nhất lớn hơn after_id trong phòng. Dùng để liệt kê theo ID tăng dần và chọn toàn bộ bằng f. |
| 78 | take_next_auction_item | Đọc ID ở next_auction_item rồi tăng con trỏ. Bỏ qua món đã xóa hoặc không còn PENDING. Trả chỉ số món, hết dãy trả -1. |
| 89 | describe_item | Ghi ID, tên, START và BUYNOW vào output có kích thước size. Dùng chung cho thông báo bắt đầu. |
| 95 | begin_item | Đặt hạn chờ người mua đầu tiên, đổi status sang ITEM_AUCTIONING, ghi current_item_id và log. |
| 106 | add_item | Kiểm tra quyền chủ phòng, mức giá và giới hạn. Tìm slot trống, cấp ID, tạo món PENDING với current_price bằng start_price. ADD_ITEM_OWNER_ERROR được khai báo trong item.h. |
| 184 | list_items | Duyệt bằng last_id và index, gửi OK ITEM_LIST, các dòng ITEM hoặc NO_ITEMS, rồi END_ITEM_LIST. item_count đếm số món. |
| 230 | send_auction_status | Tra current_item_id, trả NO_ACTIVE_ITEM nếu trống. leader là username hoặc NONE. remaining là số giây tới mốc kế tiếp, làm tròn lên bằng cách cộng 999 trước khi chia 1000. |
| 262 | remove_item | Tra món và phòng, kiểm tra quyền và trạng thái PENDING. Ghi log trước khi memset xóa ô. |
| 305 | start_auction | Xác định phòng, kiểm tra chủ và phòng đang rảnh. Dựng selected_ids và selected_count tạm, kiểm tra ID tồn tại, đúng phòng, PENDING và không trùng. Chỉ chép vào phòng sau khi cả dãy hợp lệ. Mở món đầu và phát ITEM_STARTED. |
| 420 | next_item | Xác định current_index. Chặn bỏ qua món đang có bid. Nếu chưa có bid thì kết thúc món theo NO_SALE. Nếu đã bán thì tránh phát lặp kết quả. Lấy next_index hoặc báo AUCTION_FINISHED. |
| 496 | stop_auction | requester là chỉ số người yêu cầu hoặc -1 nếu tự động. reason ghi lý do. Trả món đang đấu về kho, giữ nguyên món đã kết thúc, xóa hạn và đặt current_item_id, auction_item_count bằng 0. Trường hợp tự động còn tìm chủ online ở ngoài phòng để báo. |
| 535 | request_stop_auction | Nếu thiếu room_id thì tìm phiên đang chạy của chủ. Nhiều phiên cần chỉ rõ phòng. Lưu pending_stop_item_id và gửi STOP_AUCTION_PROMPT. |
| 571 | confirm_stop_auction | yes và no chấp nhận cả chữ hoa. Sai thì hỏi lại. n hủy yêu cầu, y kiểm tra lại item_id trước khi gọi stop_auction với SELLER_STOPPED. |
| 598 | find_item_for_buyer | Dùng chung cho BID và BUY_NOW. Kiểm tra món, phòng, thành viên, cấm chủ tự mua. owner_error là thông báo tùy lệnh. room_index_out cho phép trả thêm chỉ số phòng khi cần. Lỗi trả NULL. |
| 627 | complete_buy_now | Gán giá niêm yết, người mua và ENDED trước khi gửi OK BUY_NOW và EVENT ITEM_SOLD. Món đang đấu chuyển sang chờ NEXT_ITEM. Món trong kho bán trực tiếp có deadline_ms bằng 0. |
| 652 | place_bid | Xử lý luồng ở trên. minimum là giá tối thiểu, response cho người đặt, event cho các thành viên còn lại. |
| 723 | buy_now | Kiểm tra quyền người mua, từ chối ENDED. Mua trực tiếp được cả PENDING và AUCTIONING. |
| 744 | process_auction_timers | Duyệt các deadline khác 0, xử lý mốc đã tới, trả số ms tới hạn sớm nhất. Xem mục 7. |

### Phân biệt kho và danh sách đấu

Kho có ID 1, 2, 3. Chủ nhập `START_AUCTION 3 1`. Dãy auction_item_ids bắt đầu bằng [3, 1], auction_item_count bằng 2. Sau begin_item, current_item_id bằng 3 và next_auction_item bằng 1. Món 2 vẫn ở kho. NEXT_ITEM sẽ xét ID 1. Nếu ID 1 được mua thẳng hoặc rút trước lượt, take_next_auction_item bỏ qua nó. Phiên kết thúc nếu không còn món hợp lệ.

| Lệnh | Phòng và quyền áp dụng |
|---|---|
| ADD_ITEM tên giá_đầu giá_mua, NEXT_ITEM | Phải vào phòng hiện tại và là chủ. |
| LIST_ITEMS, AUCTION_STATUS | Không tham số dùng phòng hiện tại. Có ID phòng thì người đã đăng nhập có thể xem từ ngoài phòng. |
| REMOVE_ITEM id | Xác định phòng từ món, kiểm tra chủ và PENDING. |
| START_AUCTION id1 id2 … | Lấy phòng từ món đầu. Giới hạn code hiện tại là MAX_ITEMS_PER_ROOM, tức 20 ID. |
| START_AUCTION f hoặc f kèm ID phòng | Chọn toàn bộ PENDING theo ID tăng dần. Khi thiếu ID, ưu tiên phòng đang tham gia nếu là chủ, sau đó xét trường hợp chỉ sở hữu một phòng. |
| STOP_AUCTION hoặc STOP_AUCTION id_phòng | Chủ xác nhận y/n. Dừng ngang đưa món chưa bán về PENDING, giá về ban đầu và xóa người dẫn. |
| BID id giá, BUY_NOW id | Người mua phải ở đúng phòng của món và khác chủ phòng. |

Một điểm dễ nhầm khi demo là NEXT_ITEM với món chưa có bid đánh dấu ENDED và báo NO_SALE. STOP_AUCTION khi đang đấu hoặc tự dừng vì NO_BIDS đưa món về PENDING để có thể mở lại.

## 7. Đồng hồ gọi giá và timeout

Ba hằng trong [item.c](../src/item.c#L10) có thể thay bằng cờ -D khi biên dịch test. BID_IDLE_MS bằng 180000, BID_CALL_INTERVAL_MS bằng 60000, AUCTION_STOP_MS bằng 300000. Mỗi món có một deadline_ms. Biết trạng thái sẽ biết phải làm gì tại mốc này.

| Trạng thái khi hết hạn | Hành động |
|---|---|
| AUCTIONING và highest_bidder bằng -1 | Sau 5 phút chưa có giá, tự dừng với NO_BIDS. |
| AUCTIONING có người dẫn và calls_sent bằng 0 | Sau 3 phút tính từ bid hợp lệ cuối, phát Going once rồi đặt hạn thêm một phút. |
| AUCTIONING và calls_sent bằng 1 | Phát Going twice rồi đặt hạn thêm một phút. |
| AUCTIONING và calls_sent bằng 2 | Phát Going three times, chuyển ENDED và báo ITEM_SOLD với winner và giá. Giữ liên kết phòng với món vừa bán. |
| ENDED còn hạn chờ | Sau 5 phút chưa NEXT_ITEM, dừng với NEXT_ITEM_TIMEOUT. Món đã bán giữ ENDED. |

Ví dụ bid lúc 14h00 thì gọi lúc khoảng 14h03, 14h04, 14h05. Nếu có bid mới hợp lệ lúc 14h03m30, lần gọi đầu của giá mới sẽ là khoảng 14h06m30. Bid sai không gia hạn. Mua ngay chấm dứt các lần gọi giá.

Trong process_auction_timers, `calls[]` chứa ba câu tiếng Anh. `call = item->calls_sent++` lấy chỉ số cũ rồi tăng số lần đã gọi. `sent_at` giúp tính mốc tiếp theo sau khi phát thông báo. `next_deadline` giữ mốc tuyệt đối nhỏ nhất. Cuối hàm lấy lại `current_ms` để tính phần thời gian còn phải đợi, trả 0 nếu đã tới hạn, -1 nếu không có mốc. Nếu đọc đồng hồ ban đầu lỗi, hàm hẹn kiểm tra lại sau 1000 ms.

Giả sử phòng A còn 12 giây, phòng B còn 6 giây, một client còn 4 giây trước khi bị ngắt. Server truyền timeout 4000 cho poll. Nếu 1 giây sau có PING thì poll trả sớm, server xử lý PING rồi tính lại. Nếu không có gì xảy ra, sau khoảng 4 giây server xử lý client hết hạn. Một lệnh sleep kéo dài trong vòng lặp sẽ khiến phòng khác cũng phải đợi.

## 8. Đối chiếu tiêu chí bảo vệ

| Tiêu chí | Điểm | Đoạn nên mở và cách chứng minh |
|---|---|---|
| Truyền dòng | 1 | read_client, gửi một lệnh tách đôi rồi hai lệnh ghép chung. |
| I/O server | 2 | main, accept_client, send_all. Mở hai client, để một bên dừng ở prompt và bên kia PING. |
| Tài khoản | 2 | register_user, save_users, load_users. Khởi động lại cùng thư mục rồi LOGIN. |
| Đăng nhập và phiên | 2 | login_user, logout_user, close_client. Đăng nhập trùng ở terminal khác rồi thử lại sau logout. |
| Quyền phòng | 1 | is_room_owner, find_item_for_buyer. Thử người mua ADD_ITEM, chủ tự BID. |
| Tạo phòng | 1 | create_room, thử tên trùng. |
| Liệt kê phòng | 1 | list_rooms, xem MEMBERS trước và sau JOIN_ROOM. |
| Tạo vật phẩm | 3 | handle_item_input, add_item, list_items. Thử giá mua thấp hơn giá đầu. |
| Xóa vật phẩm | 1 | remove_item, thử một món PENDING và một món AUCTIONING. |
| Tham gia phòng | 2 | join_room, remove_client_from_room. Thử vào hai phòng và xem sự kiện khi rời. |
| Tố giá | 2 | place_bid, broadcast_to_room, process_auction_timers. Thử mức tăng 9999 rồi 10000. |
| Mua trực tiếp | 1 | buy_now, complete_buy_now. Mua lần nữa phải bị từ chối. |
| Ghi log | 1 | log_event và tail -f. Chỉ ra hoạt động vừa diễn ra. |

Đây là bảng chỉ vị trí minh họa cho 20 điểm trong đề. Điểm thực tế phụ thuộc yêu cầu chi tiết và kết quả trình bày.

## 9. Chạy demo và kiểm thử

Từ thư mục chứa README.md, dùng terminal đầu tiên để build và chạy server.

```sh
make -B
./server
```

Hai terminal khác cùng chạy `./client`. Nếu dùng [Makefile trong src](../src/Makefile), chạy `make -B -C src` rồi `./src/auction_server` và `./src/client` từ thư mục gốc để vẫn dùng cùng users.db. Build lại giúp tránh chạy nhầm binary cũ. Nếu cổng bị chiếm, kiểm tra `jobs -l` và `ss -ltnp | grep 8080`. Ctrl+Z chỉ tạm dừng tiến trình. Với job server của mình, dùng fg rồi Ctrl+C để dừng hẳn.

Kịch bản sau dùng thông tin giả trên server vừa khởi động. Nếu tài khoản đã tồn tại hãy bỏ qua REGISTER. Dùng đúng ID từ ROOM_CREATED và ITEM_ADDED. Nhập từng dòng, nhấn Enter và chờ phản hồi.

**Người bán** tạo phòng và chuẩn bị hai món.

```text
REGISTER seller demo123
LOGIN seller demo123
CREATE_ROOM Shop
JOIN_ROOM 1
ADD_ITEM Laptop 100000 500000
ADD_ITEM Mouse 20000 90000
LIST_ITEMS
```

**Người mua** vào phòng trước khi chủ mở phiên.

```text
REGISTER buyer demo456
LOGIN buyer demo456
JOIN_ROOM 1
```

| Ai gõ | Lệnh | Điều cần quan sát |
|---|---|---|
| Chủ | START_AUCTION 1 2 | Người mua nhận EVENT ITEM_STARTED dù chưa gõ gì. |
| Người mua | BID 1 109999 | Bị từ chối và gợi ý 110000. |
| Người mua | BID 1 110000 | Chủ nhận BID_PLACED. |
| Chủ | AUCTION_STATUS | LEADER buyer, xem REMAINING_SECONDS. |
| Người mua | BID 1 600000 | Chốt đúng 500000. |
| Chủ | NEXT_ITEM | Bắt đầu Mouse. |
| Người mua | BUY_NOW 2 | Chốt 90000. |
| Chủ | NEXT_ITEM | Hết danh sách, báo AUCTION_FINISHED. |

Để minh họa đồng hồ, dừng sau BID 110000 và giữ kết nối. Để minh họa dừng ngang, thử STOP_AUCTION rồi y lúc món còn đang đấu và xem lại LIST_ITEMS.

### Bộ kiểm thử

Chạy tại gốc repo. Các bài TCP tự khởi động server tạm trừ load_test.py cần server đang chạy.

```sh
make -C src test
python3 tests/test_auth.py
python3 src/tests/test_poll.py
python3 src/tests/load_test.py --host 127.0.0.1 --port 8080 --clients 50
```

- [test_core.c](../src/tests/test_core.c) dùng setup để đặt lại dữ liệu, thay send_all, send_message và log_event bằng hàm giả. output chứa phản hồi, reset_output xóa nó. test_user_persistence kiểm tra lưu tài khoản, test_room_and_auction kiểm tra phòng và đấu giá. main tổng hợp assertions và failures.
- [test_send.c](../src/tests/test_send.c) dùng main tạo socketpair, giảm SO_SNDBUF, thử gửi payload lớn khi đầu kia chưa đọc. check báo kết quả và cộng số lỗi.
- [test_auth.py](../tests/test_auth.py) biên dịch hai chương trình, dùng socket thật và terminal giả để kiểm tra đăng nhập, hỏi đáp, echo, EOF và tín hiệu ngắt.
- [test_poll.py](../src/tests/test_poll.py) dùng setUp tạo thư mục tạm và cổng thử, connect đọc lời chào, expect kiểm tra từng dòng. test_slot_reuse_and_eof kiểm tra ô trống, ghép dòng và 300 PING khi đóng đầu gửi. test_deadlines_without_input kiểm tra gọi giá, chốt, hai lý do dừng, hết hạn phiên và mở lại món. Chỉ bản test rút ngắn thời gian.
- [load_test.py](../src/tests/load_test.py) có one_client mở kết nối, nhận lời chào và đo tới PONG. main tổng hợp latencies và errors. Các luồng Python ở phía tạo tải. Server C vẫn đơn luồng.
- Các thư mục dưới tests/ có tên theo từng giai đoạn phát triển lưu thêm các bài cũ. Khi đọc test cũ chú ý JOIN_ROOM hiện trả thêm một dòng AUCTION_STATUS và còn có sự kiện thành viên. `make -C src coverage` đo phần được liên kết vào test_core, chưa bao gồm toàn bộ vòng poll và client.

### Câu hỏi dễ gặp

**Vì sao chọn poll?** Bài có nhiều thời gian chờ người dùng. Một vòng poll theo dõi nhiều socket và dùng timeout cho timer. Mỗi lệnh được xử lý tuần tự trên cùng dữ liệu. Cách tổ chức gần hai đề mẫu và không cần khóa giữa các luồng server.

**Dùng poll có tự làm mọi thao tác thành non-blocking không?** Không. poll thông báo khả năng I/O. Server dùng MSG_DONTWAIT riêng ở send và recv. Khi client quá chậm, chính sách hiện tại là ngắt kết nối. File log và lưu tài khoản vẫn là I/O đồng bộ, có thể trì hoãn các kết nối khác.

**Giới hạn mở rộng nằm ở đâu?** Mỗi lượt phải quét mảng client và timer, broadcast cũng duyệt các kết nối. MAX_CLIENTS giới hạn số ô, MAX_USERS giới hạn số tài khoản. Thử tải PING chỉ đo kết nối và phản hồi cơ bản. Không thể suy ra có 1024 người đăng nhập và đấu giá cùng lúc.

**Làm thế nào kiểm tra đang chạy đúng bản?** Build lại và khởi động lại cả hai chương trình. Trên Linux có thể dùng `nm -D server client | grep poll` để kiểm tra cả hai binary có tham chiếu hàm poll. Khi trình bày, chỉ trực tiếp hai dòng gọi poll trong server.c và client.c.
