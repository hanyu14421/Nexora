# PID 1 启动失败 recovery

Nexora 的 recovery 采用 **Dinit 式 boot-failure recovery**：启动事务失败后，停止已启动的
部分服务，再启动一个配置好的 `recovery` Unit。它不是 systemd 的 target 状态机，也不是
OpenRC 的 `single` runlevel；后者仍可作为运维人员的手动入口，但不是自动策略。

## 适用范围

- 只在 **host PID 1** 自动启用；`ns-PID`/容器 init 不进入 recovery，服务停止后按容器语义
  退出，绝不拉 recovery shell，也不调用宿主 `reboot()`。
- `nx-runtime` 非 PID 1 进程可以通过显式 `--boot`/`--recovery` 使用同一机制做集成测试，
  但默认不启用。
- recovery 只负责“进入一个配置好的 recovery Unit”，不在 PID 1 里硬编码 shell、密码提示或
  `reboot` 命令。

## 配置

- `boot`：启动目标 Unit。PID 1 下默认使用名为 `boot` 的 Unit（存在时），否则不自动启动。
  `--boot=UNIT` 显式指定，`--boot=none` 关闭自动启动。
- `recovery`：启动失败后的兜底 Unit。默认使用名为 `recovery` 的 Unit（存在且 boot 启用时）。
  `--recovery=UNIT` 显式指定，`--recovery=none` 关闭。
- `boot` 与 `recovery` 必须是已加载的 Unit，且不能同名；配置错误在启动阶段 fail fast。
- `recovery` Unit 应只依赖早期挂载和最小控制台资源，不依赖正常业务服务；它由 root 拥有，
  且只有显式配置时才生效。
- `--recovery-mode=auto|prompt`：默认 `auto`；`prompt` 只在 host PID 1 且控制台可写时安装
  交互菜单，无控制台时回退到 `auto`。

## 状态机

`nx_runtime_configure_boot()` 记录 boot/recovery 名字，`nx_runtime_start_boot()` 通过
`nx_manager_start_runtime_async()` 异步启动 boot。`nx_runtime_recovery_step()` 在每次
`nx_runtime_poll()` 后检查：

1. boot 到达 `RUNNING`：记录 boot 成功；
2. boot 在到达 `RUNNING` 前进入 `FAILED`：进入 recovery；
3. boot 启动请求被拒绝：进入 recovery；
4. boot 在启动预算（10 秒）内仍是 `STOPPED` 且 manager 不忙：进入 recovery；
5. boot 在启动预算（10 秒）到期时仍未到达 `RUNNING`，包括长期停留在 `STARTING`：进入 recovery；
6. boot 曾经 `RUNNING`，之后进入 `FAILED`：进入 recovery。

正常 `shutdown` 请求不触发 recovery。boot 成功后被操作者显式 `stop` 也不当成启动失败；
只有 `FAILED` 才视为启动事务失败。

## 交互恢复

`--recovery-mode=prompt` 在 boot failure 时调用 `nx_recovery_prompt_console()`：

- 有 recovery Unit：显示 `[e]nter recovery [r]eboot [p]oweroff [h]alt`；
- 无 recovery Unit：只显示 `[r]eboot [p]oweroff [h]alt`；
- 读取 `/dev/console` 或 `/dev/tty`，用 `CLOCK_MONOTONIC` 绝对 deadline，30 秒无输入按可用
  recovery/`poweroff` 回退；`poll()` 被 `EINTR` 中断后重算剩余时间，不会延长等待；
- PID 1 生命周期信号到达时，prompt 通过 `nx_pid1_signal_peek()` 放弃读取并返回
  `NX_RECOVERY_PROMPT_ABORTED`，主循环优先处理 shutdown/reboot，而不是继续阻塞菜单；
- `poll()` 返回可读事件后、消费用户输入前会再次检查 pending signal，覆盖“信号与按键同时到达”
  的竞争窗口；
- 回调只能返回一个字符，不能直接执行命令；runtime 再走 `nx_runtime_request_recovery()` 或
  `nx_runtime_request_shutdown()`，保持单一生命周期所有者。
- `nx ctl recovery` 是同一入口的控制面命令，用于 OpenRC 式手动进入 recovery。

## 进入 recovery

- 先 `nx_manager_shutdown()` 停掉失败启动留下的全部 Unit；这一步同时取消部分启动的依赖。
- 再对 `recovery` 做一次独立的异步启动。
- 进入 recovery 后，runtime 暂停 socket/timer 激活，避免普通服务被重新拉起。
- 如果没有配置 recovery，或 recovery 启动失败，采取 fail-closed：请求 `poweroff`，由 runtime
  的正常停机路径停止服务并执行最终动作，不留下“所有服务都停了但 PID 1 继续空转”的状态。
- recovery Unit 正常到达 `RUNNING` 后退出，或进入 `FAILED`，只记录 `recovery_done`，不自动
  重启 boot；由操作者通过控制面选择下一步，避免 recovery shell 意外退出造成重启环。
- 如果 recovery Unit 在首次到达 `RUNNING` 前就落到 `STOPPED`（例如依赖失败），视为 recovery
  启动失败并 fail-closed 到 `poweroff`，不会让 `recovery_active` 永久挂起。
- 显式 shutdown/reboot 请求优先于正在进行的 recovery：请求会结束 recovery 活跃状态，随后由
  manager 统一停止 recovery 与其余 Unit，不允许两套生命周期事务交错。

## 与三种参考实现的关系

| 参考 | 采用的部分 | 不采用的部分 |
| --- | --- | --- |
| Dinit | boot transaction 失败后启动专用 `recovery` service；停止失败启动后再进入 recovery | `s`（重启 boot 序列）暂未实现；交互式 `e/r/p/h` 已实现 |
| OpenRC | `single`/手动恢复作为未来控制面入口的语义参考 | OpenRC runlevel 不是自动 boot-failure 检测器 |
| systemd | 只吸收 fail-closed、有限重试、控制面可观察三条安全原则 | 不引入 target 图、`OnFailure`、transaction/generator |

## 测试

`tests/integration/test_runtime_recovery.c` 覆盖：

- boot 启动失败后停掉 boot 并启动 recovery，且不触发 shutdown；
- 无 recovery 时 boot 失败 fail-closed 到 `poweroff`；
- 显式 shutdown 不会被误判为 boot failure；
- 手动 `nx_runtime_request_recovery()` 先停 boot 再进入 recovery；
- `prompt` 回调选择 `e` 进入 recovery、选择 `r` 请求 reboot；
- group boot 的依赖启动失败也会进入 recovery；
- recovery 在到达 `RUNNING` 前停止时 fail-closed 到 `poweroff`；
- recovery active 时显式 shutdown 胜出，并清除 recovery 活跃状态；
- prompt 返回 `NX_RECOVERY_PROMPT_ABORTED` 时不进入 recovery，等待主循环处理生命周期信号。

`tests/integration/test_real_environment.c` 继续覆盖 namespace init 的退出路径；真实 host
`reboot()` 和 recovery 交互式提示仍需宿主机/一次性测试机验收。

## 仍未实现

- boot 尝试次数持久化、连续失败后的策略升级；
- logind 式 session 收养和 recovery session 的控制终端语义；
- recovery 期间对网络、认证、凭据的最小化策略。
