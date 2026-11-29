# PID 1 信号与关机设计

本文记录 Nexora 如何吸收 systemd 262.2 与 OpenRC master 的成熟行为，而不是复制它们的代码。两个参考实现分别采用 LGPL 与 GPL；Nexora 只借鉴信号分类、停机顺序和失败回退的行为契约，实现保持独立。

## 参考实现的关键行为

### systemd

- PID 1 在启动早期设置 `reboot(RB_DISABLE_CAD)`，并安装 `signalfd`；SIGCHLD 保持 `SIG_DFL`，其余信号被阻塞后由事件循环读取。
- 收到 SIGCHLD 时唤醒 child 管理事件源；SIGINT 映射为 ctrl-alt-del，SIGTERM 在 system manager 中是“重新执行”语义，而不是直接退出。
- 最终由独立 shutdown 路径协调 Unit 停止，非容器场景先 `sync`，再按 verb 调用 `reboot(RB_AUTOBOOT / RB_POWER_OFF / RB_HALT_SYSTEM)`；容器里没有权限时允许退出，让容器结束。
- 进程收敛依赖 cgroup 与 Unit 状态机，不是简单的全局广播。

### OpenRC

- `openrc-init` 只允许 PID 1；用 `sigfillset` 屏蔽大部分信号，只放行 SIGCHLD、SIGINT、SIGTERM、SIGPWR。
- SIGCHLD 由 handler 直接循环 `waitpid`；其它信号写入 self-pipe，由主循环 poll 后处理。
- SIGINT 对应 reboot，SIGTERM/SIGPWR 对应 halt。
- shutdown 先跑 runlevel 脚本，再 `kill(-1, SIGTERM)`、等待、升级 `SIGKILL`、`sync()`，最后 `reboot()`；容器或权限不足时回退。

## Nexora 的适配边界

Nexora 不复刻两套完整实现，原因是现有架构已经不同：

- Service Manager 按**精确 PID**管理直接子进程，不能用无条件 `waitpid(-1)` 或默认 `kill(-1)` 抢走管理权；孤儿回收已用 `waitid(WNOWAIT)` 加 ownership filter 解决。
- `pid1` 模块不能依赖 Service Manager；服务停止仍由 runtime 层调用 `nx_runtime_stop()` 完成。
- 没有实现 cgroup 委派，因此 systemd 的 cgroup 收敛流程不适用。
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
4. 关闭 runtime 与控制面。

随后：

- 打印 `[shutdown] services stopped; action=<mode>`；
- 在带超时的 fork 子进程里执行 `sync()`，避免系统级 flush 卡死整个停机；
- 按 mode 调用 `reboot()`：
  - `poweroff` → `RB_POWER_OFF`
  - `reboot` → `RB_AUTOBOOT`
  - `halt` → `RB_HALT_SYSTEM`
- 若这是 PID namespace init 且 `reboot()` 因权限失败（容器常态），打印原因并返回 `NX_OK`，由 runtime 返回、让容器结束；
- 若这是 host init 且 `reboot()` 失败，打印原因并 `pause()` 停住，**绝不从 PID 1 返回**，否则内核会 panic。

默认动作是 `poweroff`；`nx-init` / `nx-runtime` 的 `--shutdown=poweroff|reboot|halt` 可覆盖。PID 1 下 SIGTERM 使用配置动作，SIGINT 在未显式配置时映射为 `reboot`，对应 OpenRC 的交互语义。

外部也可以不依赖信号：NXIPC/1 的 `shutdown [poweroff|reboot|halt]`（客户端为
`nx ctl shutdown ...`）只设置 runtime 的待停机动作，由主循环完成服务停止和最终动作。这样
OpenRC 的 `openrc-shutdown` 式入口被收敛到同一生命周期所有权，不增加第二个关机执行者。

### 为什么不默认 `kill(-1)`

OpenRC 的全局广播适合“init 拥有整台机器”的模型。Nexora 仍有未纳入 manager 的进程和未来的 cgroup 边界；默认广播会越过管理域，并可能把日志、控制面或测试进程一起杀掉。当前约定是：

- 常规停机只停止 manager 管理的 Unit；
- 孤儿由 reaper 回收；
- `ALL` 广播只在调用方显式请求时发生；
- 后续引入 cgroup 委派后，再讨论按 cgroup 收敛，而不是扩大全局广播。

## 已知限制

- 没有 systemd 的 re-exec、SIGRTMIN 特殊目标映射和 watchdog 语义；
- 没有关机阶段的“剩余进程收敛”完整策略，依赖 Service Manager 的停止顺序与超时；
- host init 的真实 `reboot()` 路径无法在普通 CI 执行，CI 只验证非 PID 1 拒绝、模式解析和容器内退出路径；
- 孤儿**收养**（为孤儿安装新的 session/信号语义）尚未实现，只实现回收。
