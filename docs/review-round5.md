# 第二十四节审查修复状态

审查基线：main `7c3397b43bfd53d610db87b0eaf1c0dccba31f43`（issue #1 第二十四节）。
执行环境：Linux 本地 GCC Debug；`ctest --test-dir build -j4` 67 项通过、1 项既有 skip
（`test_exec_stop_cleanup`）；`tools/check-file-size.sh` 与 `tools/check-core-boundary.sh` 通过。
GitHub main workflow 另行验证。未在本机执行 Sanitizer / clang-tidy（Deep CI 范畴）。

## A. 裸相对路径下 close 无法提取 basename

状态：已修复。

- `nx_fdholder` 增加 `base[NX_FDHOLDER_PATH_MAX]` 字段，`open_trusted_parent()` 解析出的
  basename 直接保存在 Holder 对象中；`holder_path_is_owned()` 与 `nx_fdholder_close()` 只使用
  该字段，cleanup 阶段不再 `strrchr(holder->path, '/')`。
- 因此 `holder.sock`、`./holder.sock`、`subdir/holder.sock`、绝对路径四种写法具有一致行为：
  close 删除且只删除自己创建的 socket 目录项，同名路径可以立即重新 open。
- 测试：`tests/unit/test_path_ownership.c`
  - `nx_test_fdholder_bare_relative_cleanup`：在临时目录 chdir 后用裸文件名 open/close，
    断言路径消失、可立即重新 open；`./holder.sock` 同样验证。
  - `nx_test_fdholder_cleanup_survives_parent_rename`：open 后把父目录改名为 `moved`，
    close 仍在原目录对象内删除 socket，`moved/h.sock` 不存在，原路径名保持消失。

## B. bind 按原始 pathname 解析、ownership 按 dirfd 解析的不一致

状态：已修复到“bind/探测与 dirfd 绑定”的边界，并明确平台限制。

- Linux AF_UNIX 没有 `bindat()`。`bind()` 与 stale 探活改为通过
  `/proc/self/fd/<dirfd>/<basename>` 进行：路径解析的最后一跳固定为打开时验证过的目录对象，
  祖先目录被重命名/替换不会让 bind 落到另一个目录。`fstatat`/`unlinkat` 继续使用同一 dirfd +
  basename，两套操作现在指向同一个目录对象。
- 该方案的前置条件是 `/proc` 已挂载；不满足时 `proc_dir_path()` 组装失败会以
  `NX_ERR_INVALID_ARGUMENT` 拒绝启动，而不是退回原始路径。
- bind 后仍用 `fstatat(dirfd, base, AT_SYMLINK_NOFOLLOW)` 确认目录项是 socket，否则关闭
  listener 并失败，不登记替换节点。
- 残余边界：unlink 无法原子地“仅当 inode 匹配才删除”，安全性仍依赖父目录不可被其他主体写入；
  文档已明确这一威胁模型，不宣称已消除所有竞态。
- 测试：上述父目录改名用例同时覆盖 bind 与 close 的目录对象一致性；不可信父目录拒绝测试
  （`nx_test_fdholder_rejects_untrusted_parent`）继续保留。

## C. 第二十三节修复复核

- ACK 响应丢失保留 FD：`tests/integration/test_fdholder_ack_loss.c` 仍在，且本轮 `ctest`
  通过。
- 可信父目录、`fstatat`/`unlinkat`、bind 后身份检查：保留并扩展为 `/proc` dirfd 路径。
- Timer stamp 失败路径 FD 关闭：`RLIMIT_FSIZE` 测试保留并通过。

## D. 未覆盖项（不标 PASS）

- `/proc` 不可用、`/proc/self/fd` 被替换或 procfs 权限受限的场景没有做故障注入测试；
  实现选择 fail-closed，但未动态验证。
- 真正的并发“父目录在 open dirfd 后被替换”测试仍只能验证改名后的对象一致性；不能稳定注入
  “同一路径名指向新目录对象”的窗口，因此不宣称竞态已被动态复现。
- Sanitizer、静态分析与真实内核 cgroup placement 验证仍属于 Deep CI / 发行版环境。
