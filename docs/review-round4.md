# 第二十三节审查修复状态

审查基线：main `fb4515470899156cd58a89d4c29500500f6ea128`（issue #1 第二十三节）。
执行环境：Linux 本地 GCC Debug；`ctest --test-dir build -j4` 67 项通过、1 项既有 skip
（`test_exec_stop_cleanup`）；`tools/check-file-size.sh`（600 行）与
`tools/check-core-boundary.sh` 通过。CI 另由 main 常规 workflow 在 GitHub 上验证。
未在本机执行 Sanitizer / clang-tidy（Deep CI 范畴）。

## A. ACK 已提交但确认响应丢失时客户端关闭唯一 FD

状态：已修复。

- `src/activation/fdholder-client.c:nx_fdholder_retrieve()`：`recvmsg` 成功取得 FD 之后，
  ACK 发送失败或确认响应丢失只意味着“提交状态未知”；客户端不再关闭已收到的 FD，而是把 FD
  交给调用者并返回 `NX_OK`。Holder 若已处理 ACK 则 entry 已删除；若未处理，lease 到期后
  条目回滚为可见（at-least-once）。两种情况都不会出现“Holder 与客户端都释放 FD”。
- 测试：`tests/integration/test_fdholder_ack_loss.c`。假的 holder 子进程发送 FD + token、
  读取 ACK（模拟提交）后直接退出、不发送确认帧；客户端仍返回 `NX_OK`，收到的 FD 可正常
  `read()` 到数据。

## B. inode 检查与 pathname unlink 之间的 TOCTOU

状态：已修复到“可信父目录 + dirfd 相对操作”的边界，并按该边界记录威胁模型。

- `src/activation/fdholder-owner.c`：新增 `open_trusted_parent()`，用
  `open(O_RDONLY|O_CLOEXEC|O_NOFOLLOW)` 打开父目录并 `fstat` 验证：真实目录、owner 为当前
  euid、group/other 不可写；不满足返回 `NX_ERR_PERMISSION`，不创建 socket。
- Holder 保存该目录 FD（`nx_fdholder.dir_fd`）；bind 后的身份登记、close 前复核、stale 清理
  的复核与删除全部改为 `fstatat(dirfd, basename, AT_SYMLINK_NOFOLLOW)` / `unlinkat(dirfd, basename)`，
  不再重新解析绝对路径。
- bind 后 `fstatat` 若发现目录项不是 socket，关闭 listener 并失败，不把替换节点登记为自身
  所有；stale 清理在最后一次探活后仍需 `fstatat` 复核同一 inode 才 `unlinkat`。
- 明确边界：Linux 没有“inode 仍匹配才 unlink”的原子操作，安全性最终来自父目录写权限；
  dev/ino 复核是一致性检查，不能单独证明无竞态。该表述已写入 `docs/service-manager.md`。
- 测试：`tests/unit/test_path_ownership.c` 新增
  `nx_test_fdholder_rejects_untrusted_parent`（0777 父目录打开失败，改为 0700 后成功）；
  既有 close/stale 替换测试继续通过。并发替换窗口无法在不引入生产 hook 的前提下稳定注入，
  本节不宣称已对该窗口做动态复现。

## C. Timer stamp 写入失败路径泄漏 FD

状态：已修复。

- `src/timer/timer-stamp.c:nx_timer_stamp_write()` 不再用短路表达式串联 write/fsync/close：
  先分别求值 `fsync` 与 `close`，再根据 write 结果统一判断，失败时临时文件 FD 恰好关闭一次，
  随后才 unlink 临时文件并关闭目录 FD。
- 测试：`tests/integration/test_timer_persist_recovery.c` 新增
  `nx_test_stamp_write_failure_no_fd_leak`：`RLIMIT_FSIZE=0` 使 `write()` 返回 `EFBIG`，
  连续 6 次失败写入前后 `/proc/self/fd` 数量不变，恢复限额后写入成功。

## D. 未覆盖项（明确记录，不标 PASS）

- 父目录并发替换的“探活后、unlink 前”窗口没有做可控竞态注入测试；安全性依赖目录权限
  前置条件，测试只验证该前置条件被强制执行。
- `fsync` 失败、`close` 失败的具体 errno 注入未分别覆盖；本轮覆盖的是 write 失败路径。
- Sanitizer / 静态分析未在本机执行，留给 Deep CI。
