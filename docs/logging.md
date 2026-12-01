# 日志子系统

Nexora 的持久化日志是**纯文本、每条记录一行 JSON**（JSON Lines）。功能与使用体验参考 systemd-journald，但存储格式不是 journal 的二进制文件，也不宣称兼容 `journalctl`：任何 `cat`、`grep`、`jq`、`tail` 都能直接处理。

本文区分**已实现**、**部分实现**与**不支持**，避免把预留能力当成已交付功能。

## 记录格式

每行是一个自包含的 JSON 对象：

```json
{"ts":"2026-11-28T06:53:22.481Z","level":"info","module":"manager","unit":"web","type":"state","old":"starting","new":"running","phase":"active","result":"ok","pid":4321,"request":7,"msg":"started"}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `ts` | string | UTC 时间，`YYYY-MM-DDTHH:MM:SS.mmmZ` |
| `level` | string | `debug` / `info` / `notice` / `warn` / `error` |
| `module` | string | 来源组件，例如 `manager`、`socket`、`timer` |
| `unit` | string | 关联 Unit；非 Unit 记录省略 |
| `type` | string | 记录类别，例如 `state`、`operation`、`activation` |
| `old` / `new` | string | 状态迁移前后的主状态 |
| `phase` | string | 生命周期相位 |
| `result` | string | 操作结果（错误码名） |
| `stream` | string | 受管进程输出时标记 `stdout` / `stderr` |
| `pid` | number | 相关进程 PID；无意义时省略 |
| `request` | number | 关联的 Job 请求号；无意义时省略 |
| `msg` | string | 自由文本，转义后始终位于同一物理行 |

规则：

- 可选字段为空时**省略**，不输出 `null`。
- 字符串按 JSON 规则转义（`"`、`\`、控制字符），保证一条记录恰好一行。
- 单行超过内部上限时该记录**被丢弃并计数**，不做半行截断——否则 JSON Lines 的分帧会被破坏。
- 写入顺序由单个写入方保证；多进程追加时每行的原子性依赖 `write()` 单次写入。
- 受管服务的 stdout/stderr 会转换成 `type="service-output"`、`stream="stdout"|"stderr"` 的记录；`msg` 是去掉行尾换行后的完整一行，`pid` 是服务组长 PID。

## 服务输出采集

Manager 在加载到结构化 sink 后，为每个受管服务建立两组匿名管道：stdout 与 stderr 各自独立，子进程保持阻塞写，manager 只把读端设为非阻塞。这样服务不会因为日志系统而丢失输出：管道写满时服务承受正常背压，而不是静默丢行。

- 每次 `nx_manager_poll()` 从两个读端按 64 KiB/服务的预算读取，按换行切分后写入 sink；跨多次 `write()` 的半行会拼成一条记录。
- Accept=yes 实例的进程组确认退出后，不在一轮 poll 中阻塞等待输出：实例槽位保留 `output_closing` 状态和两个读端，后续 poll 继续排空；即使 `setsid` 后代脱离原进程组并继承写端，迟到尾部仍会进入 sink。2 秒 grace 到期仍无 EOF 时，写一条 `service-output-abandoned` 警告并关闭读端，明确标记剩余输出被放弃，而不是静默丢失。
- Manager 自身关闭时仍使用 `nx_output_flush()` 做有界同步收尾（8 MiB 安全上限）；正常 Runtime poll 不进入这条同步路径。
- 管道全部关闭（进程及仍持有写端的子进程都退出）时，缓冲区里最后一条没有换行的输出会补发一条记录，不丢尾部。
- 单行超过 `NX_LOG_LINE_MAX` 时整行丢弃并计数，随后重新同步到下一行；不会把一行拆成多条 JSON 记录。
- 默认管道容量 1 MiB/流（内核允许时）。这是同步事件循环下的有界缓冲：持续高吞吐写满后服务会阻塞，而不是无限占用内存。
- `Accept=yes` handler 使用同一套采集；若设置了 `LogDirectory`，manager 同时把原始字节镜像到 `<LogDirectory>/<instance>.log`，保持既有排障文件兼容。`LogDirectory` 不可写仍使 handler 启动失败。
- manager 没有配置 sink（NULL 或 `nx_log_open` 未启用）时保持历史行为：普通服务继承 manager stdio，实例按 `LogDirectory` 直写文件。

## 写入与轮转

- 文件以 `O_APPEND | O_CLOEXEC` 打开，权限 `0640`。写入是普通 `write(2)`，因此**慢速磁盘仍可能阻塞调用线程**：实现不做异步队列，也不声称非阻塞；调用方按“一次写入一条记录”使用，靠 `dropped` 计数观察丢失。
- 写入失败或短写只增加 `dropped`；**短写后 sink 会标记 `partial_pending`，下一次写入先补一个换行**，保证文件里不留下无法解析的半行。
- 默认策略：单文件 4 MiB，保留 3 个轮转文件（`<path>.1` … `<path>.3`）。
- 大小判定使用 `fstat(2)` 读取当前描述符的真实大小，而不是进程内累加：多个进程追加同一文件时，“该不该轮转”的结论一致。
- 写入前会比较描述符 inode 与 `<path>` 的 inode；若其他进程已经轮转，先重新打开当前文件再写，避免长期写入已轮转的旧文件。
- 轮转在 `<path>.lock` 上取 `flock(LOCK_EX | LOCK_NB)`：
  - 拿不到锁时不阻塞、不丢记录，继续写当前文件，由下一个写入方再尝试；
  - `rename` 失败（例如目标被占用）时**不关闭现有描述符**，返回 `NX_ERR_IO`，调用方继续写当前文件；
  - 新文件 `open` 失败时把已重命名的当前文件改回原名，描述符仍指向原文件，日志不会“写到 `<path>.1` 而 `<path>` 消失”；
  - `keep = 0` 表示不保留历史，原地截断。
- 进程重启后打开已有文件会读取其大小，避免在超限文件上继续无限追加。

## 查询日志（`nx logs`）

```text
./build/bin/nx logs --file /run/nexora/logs/manager.log [--unit web] [--source socket] \
       [--level warn] [--since 2026-11-28T00:00:00] [--until ...] \
       [-n 20] [--follow] [--json]

nx logs [--unit-dir=DIR | --state-dir=DIR] [same options]
```

`nx-runtime` 的默认日志是 `<state>/runtime.log`；`nx logs` 在没有 `--file` 时按
`DIR/.nexora-state/runtime.log`（`--unit-dir`）或 `DIR/runtime.log`（`--state-dir`）解析，
默认 `./.nexora-state/runtime.log`。显式 `--file` 仍具有最高优先级。

- 过滤维度：Unit、来源组件、最低级别、时间范围；多个条件同时生效。
- `-n N` 输出最后 N 条匹配记录。
- `--json` 原样输出，便于脚本与 CI 消费；默认输出紧凑的人类可读行。
- `--follow` 持续跟踪：**与普通查询使用同一套过滤逻辑**（Unit、来源、级别、时间范围都生效）；给定 `-n N` 时先输出最近 N 条匹配记录再接着跟踪，未给 `-n` 时先输出全部匹配历史。每 200 ms 检查一次，检测到轮转（inode 变化）后切换到新文件并从开头继续，等待文件创建同样支持。
- 退出码：`0` 成功，`1` 读取/参数错误，`2` 用法错误。
- 查询过程只读：不创建运行时资源、不触发激活、不改变 Manager 状态。

## 当前边界

已实现：

- JSON Lines 持久化、级别/来源/Unit 过滤、轮转与保留、`dropped`/`partial_pending` 计数；
- Manager 生命周期事件的结构化输出（状态、操作、激活、Timer 事件均复用同一记录格式）；
- 受管服务与 `Accept=yes` handler 的 stdout/stderr 按行汇入同一 sink，带 `stream` 与 `pid`；实例可选保留原始 `*.log` 镜像；
- 查询、跟踪、机器可读输出。

部分实现：

- 日志的磁盘空间保护依赖单文件上限与轮转保留数，尚未实现基于总配额或磁盘剩余空间的动态限制。
- 写入仍是同步 `write(2)`：服务输出管道提供背压，但 sink 本身没有异步队列、去重或速率限制；慢盘会阻塞 manager 事件循环。

不支持（明确报告，不伪装）：

- journald 二进制 `journal` 文件格式、`journalctl` 兼容接口；
- 日志远程转发、加密签名；
- 日志游标持久化：`--follow` 会话中断后不记录上次位置；
- `StandardOutput=` / `StandardError=` 的完整 systemd 取值（`null`、`tty`、`file:`、`append:` 等）；当前受管服务统一进入 sink，handler 另有 `LogDirectory` 原始镜像。
