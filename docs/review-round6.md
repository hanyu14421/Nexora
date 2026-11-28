# 第二十五节审查修复状态

审查基线：main `5e64384fb5e1d2769153f95ad2c906b8373df9d6`（issue #1 第二十五节）。
执行环境：Linux 本地 GCC Debug；`ctest --test-dir build -j4` 67 项通过、1 项既有 skip
（`test_exec_stop_cleanup`）；`tools/check-file-size.sh` 与 `tools/check-core-boundary.sh` 通过。
GitHub main workflow 另行验证。

## A. 第二十四节修复复核

- 裸相对路径：`base` 字段是权威 basename，`close` 不再从原路径反推。测试
  `nx_test_fdholder_bare_relative_cleanup` 覆盖裸名与 `./name`。
- bind/dirfd 一致：bind 与探活使用 `/proc/self/fd/<dirfd>/<base>`。测试
  `nx_test_fdholder_cleanup_survives_parent_rename` 覆盖父目录改名后 close。

## B. procfs dirfd 路径拼接的截断检测

状态：已修复。

- `proc_dir_path()` 改为检查 `snprintf()` 返回值：`n < 0 || (size_t)n >= cap` 即失败。
  不再用 `strlen(out) < cap`（截断时 `strlen` 永远小于 cap，无法发现截断）。
- 失败发生在任何 `bind()` 之前，返回 `NX_ERR_INVALID_ARGUMENT`，不会创建缩短 basename 的
  socket。
- bind 后身份登记失败的回滚：只有当同一 dirfd 下的目录项仍可见且是 socket 时才
  `unlinkat()`；非 socket 的替换对象不删除。若目录项已消失则只关闭 listener。
- 测试：`tests/unit/test_path_ownership.c`
  `nx_test_fdholder_proc_path_length_boundary`：
  - `d/` + 105 字符 basename（原始路径 107 字节、仍合法）→ open 返回
    `NX_ERR_INVALID_ARGUMENT`，目录中不存在该 pathname，也不存在 40 字符前缀的缩短 socket；
  - `d/` + 70 字符 basename（procfs 路径可容纳）→ open 成功、close 删除节点。

## C. 未覆盖项（不标 PASS）

- procfs 不可用、`/proc/self/fd` 被替换或权限受限只做了 fail-closed 代码路径，没有动态故障
  注入测试。
- 并发“父目录目录项被替换”的窗口仍依赖可信目录写权限边界；未做可控竞态注入。
- Service Lifecycle、Socket `Accept=yes` 实例监督、冲突停止失败传播与真实 cgroup v1/v2
  内核 placement 未在本轮检查或动态验证，不标为通过。
