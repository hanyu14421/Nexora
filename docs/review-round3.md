# 第二十二节审查修复状态

审查基线：main `a205cb760ac452c4f7d0b6916e08cfa8d79a3a74`（issue #1 第二十二节）。
本节逐项记录核实、修复与回归测试。执行环境：Linux（Ubuntu 系）本地 GCC Debug，
`ctest --test-dir build -j4` 共 66 项通过、1 项既有 skip（`test_exec_stop_cleanup`）；
`tools/check-file-size.sh`（600 行）与 `tools/check-core-boundary.sh` 通过。未在本机执行
Sanitizer / clang-tidy（Deep CI 范畴）。

## A. Timer stamp 固定临时文件可能跟随符号链接

状态：已修复。

- `src/timer/timer-stamp.c` 不再使用 `<state-dir>/<name>.stamp.tmp`。每次写入使用
  `.<name>.<pid>.<seq>.tmp`，通过目录 FD 的 `openat(O_CREAT|O_EXCL|O_NOFOLLOW|O_WRONLY, 0600)`
  创建；预置同名节点会因 `O_EXCL` 失败，不会跟随符号链接。
- 目录以 `open(O_RDONLY|O_CLOEXEC|O_NOFOLLOW)` 打开并 `fstat` 验证：真实目录、owner 为当前
  euid、group/other 不可写。`nx_timers_start()` 通过 `nx_timer_state_dir_check()` 以此作为启动
  前置条件，不再只做 `stat()`。读写 stamp 全部走目录 FD 相对路径，`O_NOFOLLOW`。
- 提交前 `fstatat(..., AT_SYMLINK_NOFOLLOW)` 检查目标 stamp 是普通文件且属主为本进程；预置的
  `.stamp` 符号链接使提交失败（游标保持 pending / degraded），而不是截断受害者文件。
- 并发：临时名唯一化避免两个写入者互相覆盖；同一 Unit 的提交仍应只有一个 Timer writer
  （运行时约束已写入 `docs/service-manager.md`）。
- 回归测试（`tests/integration/test_timer_persist_recovery.c`）：
  `nx_test_stamp_symlink_is_not_followed`（预置旧固定临时名符号链接 + 预置 stamp 符号链接，
  受害者内容不变、stamp 写入失败可诊断）；`nx_test_state_dir_trust_check`（0777 目录与目录
  符号链接被拒绝）。

## B. FD Holder pathname 清理缺少 inode 身份绑定

状态：已修复。

- `nx_fdholder` 增加 `path_identity_valid/path_dev/path_ino`；`bind()` 成功后立即 `lstat` 记录
  socket 节点身份。`nx_fdholder_close()` 只在路径仍指向同一 inode 时 unlink。
- stale socket 清理改为：`lstat` → `connect()` 探活 → 重新 `lstat` 核对同一 inode 且仍为死连接
  才 unlink。`bind()` 遇 `EADDRINUSE` 只允许对新的死 socket 再清理并重试一次，活动监听端返回
  `NX_ERR_CONFLICT`。
- 代码从 `src/activation/fdholder.c` 拆到 `src/activation/fdholder-owner.c`（保持 600 行约束）。
- 回归测试：`tests/unit/test_path_ownership.c` 新增 `nx_test_fdholder_close_keeps_replacement`
  （bind 后路径替换为普通文件，close 不删除）与 `nx_test_fdholder_stale_probe_keeps_replacement`
  （非 socket 路径打开失败且原文件保留）。

## C. consume retrieve 的提交点只是 sendmsg 成功

状态：已修复（新增确认提交协议，同时保留 s6 原语义）。

- 线协议扩展：`R` 的 delete 标志为 `2` 表示 “consume + 确认”。holder 发送 FD 时附带 4 字节
  lease token（big endian），条目进入 60 秒 lease；lease 期间 list/getdump 不导出、其它 retrieve
  返回 `EBUSY`、delete 与 store 覆盖返回 `EBUSY`。客户端 `recvmsg` 成功后在同一连接发送
  `A` + token；服务端收到 ACK 才关闭本地副本并删除条目。
- ACK 丢失、客户端在确认前崩溃或连接断开时 lease 到期自动回滚：条目恢复可见、FD 仍由 holder
  持有。语义因此是 at-least-once（可能重复交付）而不是 “send 成功即客户端已收到”。
- delete 标志 `0/1` 保持 s6 原生语义：consume 的提交点是“帧已排入对端 socket 队列”，该窗口
  已在 `docs/service-manager.md` 明确写出，不再使用 “descriptor actually reached the client”
  这类过强表述。
- 实现位置：`src/activation/fdholder.c`（lease/ACK 处理与同连接 ACK 读取）、
  `fdholder-client.c`（consume 使用模式 2 并回 ACK）、`fdholder-entry.c` / `fdholder-dump.c`
  （lease 条目隔离）。
- 回归测试：
  - `tests/unit/test_fdholder_lease.c`：ACK 前条目仍存在且不可重复 retrieve、ACK 后条目删除、
    本地副本关闭、重放 ACK 返回 `ENOENT`；lease 到期回滚为可见条目且 FD 仍有效。
  - `tests/integration/test_fdholder_ack.c`：真实 holder 子进程 + 客户端，consume 后读取数据，
    第二次 consume 得到 `NX_ERR_NOT_FOUND`。
  - 原有 `nx_test_consume_retrieve_failure_keeps_fd`（sendmsg 失败保留 entry）继续通过。

## D. 上轮改动复核

第二十二节 D 列出的上轮改动（启动后提交游标、fsync/rename、quit 丢弃、IPC inode 身份、
deadline 范围检查、SETDUMP 整帧校验）在本轮基线与测试中仍然成立；本轮未改动其语义。

## 附带：main 常规 CI 增加容器行为作业

`.github/workflows/main-ci.yml` 新增 `container-behaviour` 作业（沿用旧项目 `ci.yml` 的思路，
按本仓库 Debug 构建与测试布局适配）：在 runner 上构建一次，随后在 `ubuntu:24.04` 容器内运行
`test_real_environment` 与 `build/tests/{unit,integration,scenario}` 下的全部测试程序；退出码 77 记为 notice（明确 SKIP），其它
非零失败使作业失败，并上传 `container-build.log` / `container-test.log`。
