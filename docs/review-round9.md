# 老源码静态分析加固项回迁状态

审查基线：main `bdad14c`。老源码是未推送本地快照；其 `docs/static-analysis.md`
与完成清单中的 7 类修复被逐项对照，当前 main 缺失项已回迁。

## A. accept 与 FD_CLOEXEC

状态：已修复。

- `Accept=yes` 的 `accept(2)` + `fcntl(FD_CLOEXEC)` 改为
  `accept4(..., SOCK_CLOEXEC)`，消除 accept 与 fcntl 之间 fork/exec 继承窗口。
- FD Holder 服务的接入路径同样改为 `accept4(..., SOCK_CLOEXEC)`。
- `tests/integration/test_socket_accept.c` 新增 `nx_test_accept_fd_is_cloexec`：
  直接调用 `nx_activation_wait()` 后断言 `req.fds[0]` 带 `FD_CLOEXEC`。

## B. GCC `-fanalyzer` 所有权误报

状态：已恢复函数级豁免。

- `nx_ipc_start()`：listener fd 转交给 `nx_ipc_server`，由 `nx_ipc_close()` 关闭。
- `nx-fdholder retrieve ... -- command`：fd 0 是子进程 stdin，进程随后 exec 或退出。
- 仅 GCC 12+ 且非 clang 时 `#pragma GCC diagnostic push/ignored/pop`，不使用全局
  `-Wno-*`。

## C. clang-tidy 告警

状态：已修复。

- `calendar-next.c` 的候选时间在各分量乘法前逐项转 `int64_t`；`days_in_month()`
  恢复月份范围检查，避免 `dim[m-1]` 越界。
- FD Holder CDB 哈希表偏移先转 `size_t`，CDB 上限宏改为 `size_t` 运算。
- `manager-process.c` / `manager-stop.c` 的 10ms 纳秒常量改用 `long` 运算。
- IPC 事件与命令日志全部改用 `PRIu64`，去掉无效的 `unsigned long long` 强转。
- FD Holder client 的 `store_many`、`retrieve`、`delete`、`setdump` 校验拆出
  `if` 内赋值。

## D. 回归结果

- `ctest --test-dir build -j4`：68 项通过，1 项既有 skip。
- `tools/check-gcc-analyzer.sh`：`gcc -O2 -fanalyzer -Werror` 通过。
- `tools/check-file-size.sh`、`tools/check-core-boundary.sh` 通过。

## E. 未回迁项

老源码 `docs/static-analysis.md` 仍是唯一独有文档，保留为 Deep CI 策略参考；
clang-tidy、ASan/TSan、musl/Alpine/Chimera 继续由 ChatGPT 的 Deep CI 承担。
