# 第十二轮审查修复：Dinit 式目标状态与 §29 资源收尾

基线：main `f2aff5e`（服务 stdout/stderr 接入结构化日志）。本轮处理 issue #1 第二十九节的
B、C 两项确定缺陷，并按第十四节把统一生命周期扩展为“当前状态 + 目标状态 + 激活来源”的
Dinit 参考模型。五值状态集合不变。

## 1. 释放责任从实例数组移到 Manager

第二十八节的反向释放顺序在正常路径正确，但失败路径把 `lease_deps` 中更早的所有条目都标记
`release_pending`；这些条目可能属于另一条并行依赖分支。旧 `poll_once()` 只在服务已经
`STOPPED` 时处理该标记，仍 `RUNNING` 的独立分支不会被主动停止。

修复：

- `poll_once()` 对 `release_pending` 分四种情况处理：
  - `STOPPING`：让进行中的停止继续；
  - 仍有 owner（显式 lease、实例租约、活跃 Requires）：清除过期标记；
  - 已 `STOPPED`：释放其依赖闭包；
  - `RUNNING/FAILED` 且无 owner：主动执行 `nx_mgr_stop_with_release(..., true)`。
- 停止失败保留 `release_pending`，并记录 `release_retry_at_ms`，500ms 后重试；责任不再
  依赖实例 `lease_deps` 数组，`close_instance()` 清空数组也不会丢失。
- 新增 `test_instance_leases` 两个场景：并行分支 `handler -> {A->B, C->D}` 中 C 的停止首次
  失败，恢复后 A/B/C/D 全部 `STOPPED`；显式启动 B 时 A/C/D 释放而 B 保持 `RUNNING`。

## 2. 实例退出前完整排空 stdout/stderr

旧 `close_instance()` 只再调用一次 `nx_output_drain(..., budget=0)`（64 KiB 总预算），随后关闭
读端。管道容量可达每路 1 MiB，两次预算无法覆盖退出瞬间的积压，尾部记录静默丢失。

修复：

- 新增 `nx_output_flush()`：每轮仍以 64 KiB 保证公平，但持续循环到 EOF/EAGAIN；安全上限
  8 MiB，达到上限仍可读时写入 `type="service-output-truncated"` 告警并计数，不再静默丢弃。
- `close_instance()` 与 `nx_mgr_close_outputs()` 使用完整 flush；普通 poll 仍保留 64 KiB
  单轮预算，避免单个高输出实例饿死其他实例。
- `test_service_output` 新增真实 Accept=yes handler：退出前 stdout/stderr 各写 600 行、约
  234 KiB，且首轮 poll 前不消费；断言两路各 600 条记录和 `out-599`/`err-599` 尾标记都进入
  JSONL sink。

## 3. Dinit 式当前状态与目标状态

- `nx_lifecycle` 新增目标状态（`none/started/stopped`），当前五值状态不变；生命周期仍由
  `src/service/state.c` 单一所有者维护。
- `STOPPING` 中收到启动请求：保持当前状态，目标改为 `started`，`start_queued=true`，返回已接受；
  `poll_once()` 在 `STOPPED` 后按完整依赖计划重新启动。
- `STARTING` 中收到停止请求：记录 `target=stopped` 与 `stop_queued`，`STARTING -> RUNNING`
  后由下一轮 poll 执行停止；不提前伪报 `STOPPED`。
- 同向重复请求合并；停止请求清除排队启动，启动请求清除排队停止。目标状态是请求语义，
  不构成第二状态机，也不改变合法迁移表。
- 新增激活来源位：`explicit/socket/timer/restart`；`transient_leases` 与活跃 Requires 仍表示
  实例/依赖来源。`explicit_active` 仍是唯一 owner 判定。`nx status/list` 输出 `target=` 与
  `active=`。
- 新增 `test_lifecycle_target`：停止中启动、启动中停止两个真实 manager 场景；
  `test_service_state` 增加目标状态持久性断言。

## 4. 验证

- `ctest --test-dir build -j4`：72 项，71 通过、1 项既有 skip（`test_exec_stop_cleanup`，
  编号 34）。
- `test_instance_leases`：10 场景、138 checks。
- `test_service_output`：5 场景、49 checks。
- `test_lifecycle_target`：2 场景、34 checks。
- `tools/check-file-size.sh`、`tools/check-core-boundary.sh`、`tools/check-gcc-analyzer.sh` 通过。
- 为满足 600 行限制，`nx_manager_start/start_from/start_all` 从 `manager.c` 拆到
  `manager-start.c`；没有新增公开状态值。

## 5. 未处理

- 第二十九节 D 仍是发行形态核对：`nx` 是统一入口但部分子命令 execv 到相邻 ELF；本轮不改变
  安装集合。
- 当前 `STARTING` 仍是 fork/exec 同步握手，目标状态队列用于处理短窗口和停止中的启动；
  `Type=notify` 等就绪类型不在本轮范围。
- shutdown 的安全上限是 8 MiB/输出；持续产生输出的后代会在上限后收到明确的
  `service-output-truncated` 记录，而不是无限阻塞关机。

## 6. Nexora 原生生命周期声明

新增 `[Lifecycle]` section，不把 systemd `Type=` 继续扩张成兼容层：

- `Kind=process`：一个受监督长驻进程，`Ready=exec`。
- `Kind=scripted`：ExecStart 是启动事务，退出 0 后 ready，之后无进程但保持 active；停止执行可选 ExecStop。
- `Kind=internal`：无进程锚点，立即 ready。
- `Kind=group`：无进程聚合单元，启动依赖闭包并保持 active。
- `Ready=exec|exit|immediate` 必须与 Kind 一致，否则解析失败。
- `internal/group` 拒绝任何 `Exec*`、`Restart=`、`RunInCgroup=`；非 process 拒绝 Restart/RunInCgroup；`@` 实例模板必须是 process。
- `Type=simple` 只保留为 `Kind=process` 的历史等价写法，不能与 Kind 同时出现。
- `nx status/list` 增加 `kind=`、`ready=` 输出。

新增 `test_lifecycle_kinds`：scripted 成功/失败、internal、group 聚合与释放、process 对 scripted 的就绪顺序。
`test_unit_config` 增加 Kind/Ready 组合、冲突和非法指令解析测试。

## 7. 事件驱动 Job 队列

- 新增 `src/service/job.c`：start job 持有依赖计划并按 level 推进；stop job 持有反向依赖闭包
  并按顺序逐 Unit 推进。`nx_manager_poll()` 每轮调用 `nx_mgr_jobs_step()`，不在调用线程里等待
  scripted 启动或 STOPPING 进程退出。
- `scripted` 的 `STARTING` 由 poll 观察：启动脚本退出 0 才转 `RUNNING`，非 0/超时转 `FAILED`；
  依赖方在脚本就绪前保持在 `STOPPED`，不会提前启动。
- STOPPING 改为非阻塞 step：进入 `STOPPING`、启动 ExecStop/终止进程、超时 SIGKILL、
  containment 清理、最终 `STOPPED` 都由 poll 推进；ExecReload helper 的清理也由
  `nx_mgr_reload_step()` 推进，stop 路径不再同步等待。
- 新增 `nx_manager_start_async()` / `nx_manager_stop_async()` / `nx_manager_job_count()`；
  同步 API 保留，内部用 `nx_mgr_wait_jobs()` 驱动同一队列。
- 重复 start 合并到已有 start job；`start_queued` / `stop_queued` 仍处理反向请求。
- 修复：STOPPING 重试时仍会重试失败的 ExecReload 清理，不再第二次跳过失败直接停服务；
  `start` 对已经 `RUNNING` 的 Unit 返回成功，不误报“仍持有进程组”；已运行的 timer 重复触发
  不会失败。
- 修复实例租约分支的释放停滞：stop job 在目标自身失败后曾清掉 `release_pending`，目标留在
  `STOPPING` 且没有 job 覆盖，`poll_once()` 又无条件跳过 `STOPPING`，导致并行 Requires 分支
  永远不再回收。现在失败目标保留释放责任；`release_pending` 的 `STOPPING` 分支只让位给真正
  覆盖该 Unit 的活动 job，否则按 `release_retry_at_ms` 重新入队 stop。依赖先失败时仍不允许
  停目标，只重试失败的依赖。
- 修复实例租约反向释放提前中断：实例租约数组现在在开始反向停止前把**所有**租约依赖标为
  `release_pending`。旧逻辑只在某个分支返回错误时补标剩余项；如果该分支只是停在 `STOPPING`
  （例如 ExecReload 尚未清理完），反向遍历会 break，排在它后面的 ownerless RUNNING 分支就
  永久丢失释放责任。现在无论第一个分支是失败、停顿还是成功，剩余依赖都已有 Manager 级责任，
  会由后续 poll 回收。
- 新增 `test_job_queue` 七场景 62 checks；`test_conflicts`、timer 运行时、lifecycle 测试全部回归。
  `test_instance_leases` 并行释放两场景增加确定性断言：失败目标必须停在 `STOPPING` 并最终被
  retry 回收，显式激活的 tail 保持 `RUNNING`。

## 8. Unit 语法统一与跨类型引用

Service、Socket、Timer 现在共用 `src/config/unit-syntax.c` 的词法层：BOM 只在文件头被接受，
CRLF 归一，整行注释规则一致，section/key 名称、控制字符、行号与错误文案统一。三种解析器只保留
各自的 section / key / value 语义，不再各写一套 `strtok` 循环。正式文法写入 `docs/unit-syntax.md`。

跨类型引用按实际能力收敛：

- Service 的 `Requires/Wants/After/Before/Conflicts` 现在可以指向 Service、Socket、Timer：
  `db.service` 归一为 `db`，`web.socket` / `job.timer` 保留后缀。`nx-runtime` 在
  `nx_activation_prepare()` / `nx_timers_start()` 之后把 Socket/Timer 注册为 prepared internal
  节点并重建依赖图，因此 `Requires=web.socket` 先等 prepared 节点 RUNNING 再启动服务；节点停止
  不关闭 runtime 级 listener/timer。独立 Manager 没有外部激活引擎，这类依赖在计划阶段报缺失。
- Socket 的 `Service=web.service`、Timer 的 `Unit=backup.service` 同样归一为无后缀名字；
  指向 `.socket` / `.timer` 的值被拒绝。跨类型方向固定为 Socket/Timer → Service，与统一运行时
  的实际能力一致。
- 文件 stem 规则统一为 `nx_unit_stem_valid()`：非空、不以 `.` 开头、`[A-Za-z0-9_.@-]`；
  Service 以前接受 `.hidden.service`，现在与 Socket/Timer 一样拒绝。
- `nx_manager_register_prepared_units()` 增加 prepared 节点标记；`nx_manager_service_count()`
  只统计真实 `.service`，`nx_runtime_service_count()` 与 IPC list 的 services 计数不再包含
  `dep.socket` / `dep.timer`，Socket/Timer 仍各自单独列出。

验证：`test_unit_config` 112 checks（新增 BOM/CRLF/bad key/control char/outside section/
依赖后缀），`test_socket_config` 88 checks，`test_timer_config` 162 checks，
`test_check_unit` 55 checks（Service→Socket/Timer 依赖与 `.service` 后缀通过）。
`test_runtime` 92 checks，新增 Service `Requires=dep.socket` 与 `Requires=tick.timer` 两场景：
prepared 节点先 RUNNING、服务随后启动，服务停止后节点 STOPPED 且 runtime 级 listener/timer 不关闭；
`nx_runtime_service_count()` 不计 prepared 节点。
全量 74 项通过，1 项既有 skip；ASan/UBSan `test_runtime` 通过；文件大小、核心边界通过。

## 9. Environment 变量展开与默认 PATH

Service 的 `Environment=` value 以前是字面文本，`WorkingDirectory=` 也只接受写死的绝对路径。
本轮加入**解析期受控展开**，范围限定在这两项；`ExecStart/ExecStop/ExecReload` 仍交给
`/bin/sh -c`，由 shell 做自己的展开，避免双重语义。

- 语法：`$NAME`、`${NAME}`、`${NAME:-default}`、`$$`（字面 `$`）。不做递归展开、命令替换或
  反引号求值。`$` 后不是名称/`{`/`$` 时保持字面。
- 解析顺序：先查本 Unit 前面已展开的 `Environment` 条目（后写覆盖先写），再查解析进程环境；
  `PATH` 固定解析为 `NX_DEFAULT_PATH`，不依赖调用者的 PATH。
- 未定义且没有 `:-default` 的变量是解析错误，错误定位到行号；`WorkingDirectory=` 展开后仍必须
  是绝对路径并落入 `NX_UNIT_CWD_MAX`。
- `nx verify` 与运行时共用同一个解析函数，因此检查期展开和运行期解析同源；使用宿主环境变量的
  配置仍会依赖启动环境，文档建议写成 `${VAR:-default}`。

默认 PATH：

- `nx_mgr_exec_options()` 在 Unit 没有显式 `PATH=` 时追加
  `PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin`；显式 `Environment=PATH=`
  按行序覆盖默认值。
- 默认 PATH 作为一条普通 spawn 环境传入，`NX_PROC_ENV_MAX` 由 16 调到 20，仍能容纳 16 条
  Unit 环境加默认项；`nx_proc_apply_options()` 的 `LISTEN_*` 拒绝逻辑不变。

验证：`test_unit_config` 130 checks，新增 `$VAR`/`${VAR}`/`$$`/`:-default`/`${PATH}` 默认值、
行序引用、`WorkingDirectory` 展开和未定义变量失败；`test_service_manager` 113 checks，真实子进程
回读 `$CTX_ENV`、默认 `$PATH`、展开后的 `WorkingDirectory` 和 `umask`。
全量 74 项通过，1 项既有 skip；文件大小、核心边界、`gcc -fanalyzer` 通过。

## 10. `nx verify --fix` 安全语法纠错

配置检查默认仍只读；新增显式 `--fix`，只改词法/拼写层，不替用户做语义决策。

- 修复范围：section/指令名大小写；大小写不敏感唯一匹配或编辑距离为 1 且目标唯一的拼写；
  `:`/全角 `＝`、`：` 分隔符；UTF-8 BOM；CRLF/CR 行尾。未知 section 会立即结束上一个
  section 的 key 上下文，避免把后续 key 按旧 section 误改。
- 明确不修：缺失指令、重复指令、值内容、依赖关系、未知 key。修复后仍用同一解析器复查，
  残留错误保持 error 和退出码 1。
- 写回：`realpath` 目标 + 同目录临时文件 + `rename`，保留权限位；没有实际改动的文件不重写。
- `--fix` 与 `--json` 互斥，避免在稳定机器接口中混入人类可读的修复日志；I/O 失败计入退出码。
- 实现拆为 `src/check/check-fix.c`（词法变换与规范表）和 `src/check/check-fix-io.c`
  （文件读写、目录遍历、原子替换），避免单文件越过 600 行上限。

验证：`test_check_fix` 48 checks，覆盖 section/指令 typo、大小写、`:`/全角分隔符、BOM/CRLF、
未知 key 保持原样、目录只处理 Unit、未改动文件 inode 不变；`test_nx_cli` 29 checks，
新增 `--fix` 实际 CLI 与 `--fix --json` 用法错误。全量 75 项通过，1 项既有 skip；
文件大小、核心边界、`gcc -fanalyzer` 通过。

## 11. `nx ctl` 与统一运行时联动

新增内建 `nx ctl`（`src/cli/nx-ctl.c`），把已有的 NXIPC/1 控制面接到用户入口：

- `nx ctl` 只做客户端：不加载 Unit、不启动进程、不创建 listener，所有生命周期命令都发给
  `nx-runtime` 的 Manager。
- 支持 `ping`、`list`、`status`、`start`、`stop`、`restart`、`reload`；默认
  `./.nexora-state/control.sock`，可用 `--control=`、`--unit-dir=` 或 `--state-dir=` 覆盖。
- 客户端消费连接时的 `OK welcome` 帧；`list` 读到 `END`；`ERR`/断连退出 1，用法错误 2。
- 响应按协议原样输出，不在客户端发明第二套状态语义。

验证：

- 新增 `test_nx_ctl`：真实启动 `nx-runtime`，用 `nx ctl` 完成 ping/list/start/status/stop，
  并验证未知 Unit 返回 1；`test_nx_cli` 增加 `ctl` 帮助与缺参用例。
- 全部本地测试与 CI 结果见提交记录；`nx ctl` 不改变既有 Manager 状态机与 IPC 服务端语义。

## 12. 事件流与日志入口联动

在 `nx ctl` 基础上补齐两个自然联动点：

- `nx ctl subscribe [since=N]`：消费 NXIPC/1 的 `EVENT`/`EVENT gap` 流，Ctrl-C/SIGTERM
  干净退出；`--once` 输出下一条事件后退出。事件仍由 runtime 事件环产生，客户端只读。
- `nx-runtime` 默认日志改为 `<state>/runtime.log`（`--log=-` 回 stdout，`--log=none` 关闭），
  `nx logs` 按 `--unit-dir`/`--state-dir` 自动补 `--file`，查询语法仍完全复用 `nx-log`。
- `nx logs` 是 `nx` 内建包装，不复制过滤/跟随逻辑；显式 `--file` 或 `nx log` 保持原行为。

验证：`test_nx_ctl` 真实 runtime 上增加 `--once subscribe since=0` 和 `nx logs` 默认路径断言；
`test_nx_cli` 增加 `nx logs`/`nx ctl` 帮助与用法检查。全量测试与 CI 结果见提交记录。
