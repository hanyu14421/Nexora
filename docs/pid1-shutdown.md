# PID 1 信号与关机设计

本文记录 Nexora 如何吸收 systemd 262.2 与 OpenRC master 的成熟行为，而不是复制它们的代码。两个参考实现分别采用 LGPL 与 GPL；Nexora 只借鉴信号分类、停机顺序和失败回退的行为契约，实现保持独立。

## 参考实现的关键行为

### systemd

- PID 1 在启动早期设置 `reboot(RB_DISABLE_CAD)`，并安装 `signalfd`；SIGCHLD 保持 `SIG_DFL`，其余信号被阻塞后由事件循环读取。
- 收到 SIGCHLD 时唤醒 child 管理事件源；SIGINT 映射为 ctrl-alt-del，SIGTERM 在 system manager 中是“重新执行”语义，而不是直接退出。
- 最终由独立 shutdown 路径协调 Unit 停止，非容器场景先 `sync`，再按 verb 调用 `reboot(RB_AUTOBOOT / RB_POWER_OFF / RB_HALT_SYSTEM)`；PID namespace init 不调用宿主机 `reboot()`，同步后退出让容器结束。
- `manager_setup_cgroup()` 创建 `init.scope`、把 PID 1 放进去，并把 root cgroup 中剩余 userspace 进程迁入；Unit 仍是 `init.scope` 的兄弟。最终 shutdown 使用 `broadcast_signal()`：先 `SIGSTOP`，枚举 `/proc` 跳过 PID 1/内核线程/幸存 cgroup，再发 TERM/KILL，最后 `SIGCONT`。

### OpenRC

- `openrc-init` 只允许 PID 1；用 `sigfillset` 屏蔽大部分信号，只放行 SIGCHLD、SIGINT、SIGTERM、SIGPWR。
- SIGCHLD 由 handler 直接循环 `waitpid`；其它信号写入 self-pipe，由主循环 poll 后处理。
- SIGINT 对应 reboot，SIGTERM/SIGPWR 对应 halt。
- shutdown 先跑 runlevel 脚本，再 `kill(-1, SIGTERM)`、等待、升级 `SIGKILL`、`sync()`，最后 `reboot()`；容器或权限不足时回退。

## Nexora 的适配边界

Nexora 不复刻两套完整实现，原因是现有架构已经不同：

- Service Manager 按**精确 PID**管理直接子进程，运行期间不能用无条件 `waitpid(-1)` 或默认 `kill(-1)` 抢走管理权；孤儿回收已用 `waitid(WNOWAIT)` 加 ownership filter 解决，全局广播只出现在最终关机阶段。
- `pid1` 模块不能依赖 Service Manager；服务停止仍由 runtime 层调用 `nx_runtime_stop()` 完成。
- 没有控制器委派和资源限制，但复刻了 systemd 的 `init.scope` 归属与 `broadcast_signal` 目标筛选；不使用 `cgroup.kill` 终止 scope，因为 PID 1 也在 scope 内。
- 当前 runtime 是单线程 100ms 步进循环，不需要 self-pipe 或 signalfd 也能安全处理信号：handler 只写 `sig_atomic_t`，主循环读取后再动作。

### 信号所有权

`nx_pid1_signal_install()` 只在 PID 1 生效：

1. 为 SIGTERM、SIGINT、SIGPWR 安装只记录信号的 handler（`SA_RESTART`）；
2. `sigfillset` 后放行 SIGCHLD、SIGTERM、SIGINT、SIGPWR，其余信号保持阻塞；
3. **不安装 SIGCHLD handler**，保持 child waitable，避免破坏 Service Manager 的精确回收；
4. 主循环用 `nx_pid1_signal_take()` 取走待处理信号，再进入有序停机。

这比 OpenRC 的 self-pipe 简化，但保留了最重要的不变量：PID 1 不会因 `SIGHUP`、`SIGUSR1` 等默认动作意外死亡，SIGCHLD 语义不被劫持。

`nx_pid1_signal_forward_request()` 提供两种目标：

- `SERVICE`：向明确 pid 发送信号，拒绝 PID 1 自身和非法 pid；
- `ALL`：仅 PID 1 可用，使用 `kill(-1)`（Linux 会排除 PID 1 自身）。它是显式 API，不会被停机流程默认调用。

### 最终关机动作

`nx_pid1_shutdown_request(mode, timeout_ms)` 只做最后一步，调用前 runtime 已完成：

1. 阶段切换 `SHUTDOWN`；
2. 打印 `[shutdown] stopping services`；
3. `nx_runtime_stop()` 按 manager 顺序停止服务；
4. 服务停止成功后 `nx_pid1_shutdown_converge()` 向命名空间内其余进程发 SIGTERM、等待、升级 SIGKILL 并回收；
5. 关闭 runtime 与控制面。

随后：

- 打印 `[shutdown] services stopped; action=<mode>`；
- 在带超时的 fork 子进程里执行 `sync()`，避免系统级 flush 卡死整个停机；
- 若这是 PID namespace init，打印 `in PID namespace; exiting container` 并返回 `NX_OK`，由 runtime 返回、让容器结束；它**不调用** `reboot()`，避免嵌套 user namespace 的 `CAP_SYS_BOOT` 把宿主机当成目标；
- 仅 host init 按 mode 调用 `reboot()`：
  - `poweroff` → `RB_POWER_OFF`
  - `reboot` → `RB_AUTOBOOT`
  - `halt` → `RB_HALT_SYSTEM`
- 若 host init 的 `reboot()` 失败，打印原因并 `pause()` 停住，**绝不从 PID 1 返回**，否则内核会 panic。
- `nx_runtime_main()` 在 PID 1 上还有最后一层返回护栏：入口和返回各保存一次作用域快照，
  **只有两次都明确是 `NAMESPACE_INIT`** 才允许按容器退出契约返回；`HOST_INIT` 和 `UNKNOWN`
  都 `pause()` 停驻，避免身份暂不可读时把真实 host init 放行后触发内核 panic。普通进程不受影响。

默认动作是 `poweroff`；`nx-init` / `nx-runtime` 的 `--shutdown=poweroff|reboot|halt` 可覆盖。PID 1 下 SIGTERM 使用配置动作，SIGINT 在未显式配置时映射为 `reboot`，对应 OpenRC 的交互语义。

外部也可以不依赖信号：NXIPC/1 的 `shutdown [poweroff|reboot|halt]`（客户端为
`nx ctl shutdown ...`）只设置 runtime 的待停机动作，由主循环完成服务停止和最终动作。这样
OpenRC 的 `openrc-shutdown` 式入口被收敛到同一生命周期所有权，不增加第二个关机执行者。

Dinit 风格的 `poweroff`、`reboot`、`halt`、`shutdown` 命令不是独立关机程序，而是安装成指向
`nx` 的符号链接。`nx` 在读取子命令前先按 `argv[0]` 识别这些名字，再等价调用
`nx ctl shutdown <action>`：`poweroff`/`reboot`/`halt` 固定动作，`shutdown` 默认 `poweroff`
并接受 `-p`/`-r`/`-h`。默认控制路径为 `/run/nexora/control.sock`，可用 `--control`、
`--state-dir`、`--unit-dir` 或 `NEXORA_CONTROL` 覆盖。别名只提交请求，仍由 runtime 完成
服务停止、收敛和最终 `reboot(2)`，因此不会出现第二个关机执行者，也不会绕过 manager 直接
`kill` 进程。安装可用 `cmake --build build --target uninstall-shutdown-aliases` 撤销；该目标
只删除仍指向 `nx` 的符号链接，普通文件或指向其他目标的链接会被保留。

### 为什么把全局广播放在最后一步

OpenRC 的全局广播适合“init 拥有整台机器”的模型。Nexora 吸收这个行为，但把广播限制在**不可逆的最终关机阶段**：

- runtime 正常运行时从不广播；常规 `stop`/`restart` 只影响 manager 管理的 Unit；
- 孤儿回收继续使用 ownership filter，不靠广播抢 manager 的 child；
- 只有服务停止成功、阶段进入 `SHUTDOWN` 后，才调用 `nx_pid1_shutdown_converge()`；
- 广播先 `SIGSTOP`，再用 `/proc` 枚举跳过 PID 1、内核线程和空 cmdline 进程后发送 TERM/KILL，最后 `SIGCONT`；范围是当前可见 PID namespace；
- 先 SIGTERM，窗口结束再 SIGKILL；每轮回收直接 child，并用 `/proc` 统计仍存活的非 PID 1 进程，避免只凭 child 数提前判定收敛完成；
- `/proc` 不属于当前 PID namespace 时不读取 `/proc/1`，避免把宿主 init 的 children 当成本命名空间进程。
- `/proc/1/task/1/children` 读取失败返回 `-1`，与“成功读到零个 child”严格区分；只有
  `live == 0 && children == 0` 才确认收敛，读取失败转入保守等待和独立存活探测，不会把错误
  当成空集。
- 收敛超时后仍继续最终 shutdown 是**有意的 best-effort**：SIGTERM/SIGKILL 已发出，继续停住
  PID 1 可能让不可杀任务永久占用机器；失败原因会通过 console/log 保留，不能被当成成功收敛。
- `sync_with_timeout()` 在 fork 失败时跳过本次 `sync` 并记录原因，不再回退到无界 `sync()`；
  PID 1 的关机路径不接受新的无限阻塞分支。

`nx_pid1_shutdown_request()` 使用显式三态作用域：只有可信 `HOST_INIT` 才执行 `sync()` 和
`reboot(2)`；`NAMESPACE_INIT` 直接退出容器，不执行宿主级 `sync`；`UNKNOWN` 拒绝危险动作并
返回 `NX_ERR_UNSUPPORTED`，不再默认按 Host 处理。

控制面 `shutdown` 只负责提交动作，不直接广播，也不创建第二个关机执行者。

## 已知限制

- 没有 systemd 的 re-exec、SIGRTMIN 特殊目标映射和 watchdog 语义；
- 关机收敛覆盖可见 PID namespace；其他 PID namespace 不可见，cgroup 仅用于 `init.scope` 收养，不是信号选择边界；不可杀进程在 `poweroff` 下由内核最终清理；
- host init 的真实 `reboot()` 路径无法在普通 CI 执行，CI 只验证非 PID 1 拒绝、模式解析和容器内退出路径；
- 孤儿 **session ID/控制终端**语义尚未实现；`init.scope` 成员收养、回收和停机收敛已实现。
