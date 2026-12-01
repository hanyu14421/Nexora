# Nexora Socket Activation 与 FDHolder 架构 v1

本文是针对 Issue #8 的 Nexora 适配版设计。目标不是把 systemd 或 s6 的内部结构搬进来，而是以现有 `nx_activation` / `nx_fdholder`、Manager 请求身份和固定容量模型为基础，补齐生命周期、所有权、失败回滚和可验证性。

## 1. 总体决策

1. **统一 Socket Manager**：保留 `nx_activation` 作为 Socket 配置、端点、监听、Accept 和激活请求的唯一入口；Service Manager 仍只负责进程生命周期。
2. **不引入新的事件循环或新守护进程**：继续使用现有 `poll()` 驱动，`nx_activation_wait()` 与 `nx_fdholder_step()` 是可被现有 runtime/CLI 轮询的边界面。不照搬 sd-event，也不拆出独立 Binder。
3. **固定容量优先**：`NX_SOCKET_MAX`、`NX_ACTIVATION_FD_MAX`、`NX_FDHOLDER_MAX` 仍是硬上限。FDHolder 只有 16 个条目，暂不引入 AVL；先以 O(n) 证明正确，只有实测容量/延迟不足再升级索引。
4. **不破坏已验证行为**：Lease + Token + ACK、FDHolder 的 s6 wire、Unix 路径 inode 所有权、`nx_activation_close()` 失败后 `cleanup_pending`、Accept=yes 的 `max_handlers` 语义都保留。
5. **状态机与 FD 所有权显式化**：新增的枚举/字段只作为现有 bool 的正式化，不推翻公开 API。旧字段继续可用，避免一次性大重构。

## 2. 当前能力盘点

| 区域 | 已有能力 | 代码位置 | 结论 |
|---|---|---|---|
| Socket 配置 | `ListenStream` / `ListenDatagram`，TCP IPv4/IPv6、Unix stream/datagram；每个 Unit 最多 4 个 endpoint | `src/activation/socket-config.c` | 保留；端点仍是配置层数组 |
| Socket 来源 | `BIND`、`FDHOLDER`、`IMPORTED` | `include/nexora/activation/socket.h` | 保留；来源不改变 readiness/交付语义 |
| Socket 运行时 | 每个监听端点一个 flat `sockets[]` 项；`armed`、`backpressure`、`owns_path`、dev/ino | `socket-runtime.c`、`socket.c` | 需要补 `state`、`generation`、unit/endpoint 索引 |
| 启动/回滚 | `nx_activation_prepare()` 任一端点失败即关闭本次创建的所有 listener | `socket.c` | 保留；需要区分“关闭成功但仍有旧所有权”与“清理失败” |
| Ready / Accept | `nx_activation_wait()` 一次 poll；Accept=yes 接受一个连接；Accept=no 为整个 service 复制 listener fd | `socket.c` | 保留；需要轮转公平、错误状态和连接计数 |
| 重武装 | `nx_activation_rearm(service)` 在服务退出/可再次激活时恢复 | `socket.c` | 保留；需要和 service generation 绑定 |
| 背压 | 外部按 manager active handler 数调用 `nx_activation_set_backpressure()` | `cli/activation.c` | 机制存在，但计数不在 activation 内，按 socket name 会作用到同名多端点 |
| 路径安全 | bind 后记录 dev/ino；chmod/unlink 前核对同一 inode；失败保留 ownership 供重试 | `socket-close.c`、`socket-owner.c` | 保留，属于已实现的安全边界 |
| FDHolder 存储 | 固定 16 条；Store/Retrieve/Delete/List/Getdump/Setdump | `fdholder.c`、`fdholder-dump.c` | 保留；资源上限仍是编译期常量 |
| FDHolder 交付 | consume-with-ACK lease；60 秒 lease；发送成功不等于提交；ACK 精确 token | `fdholder.c`、`fdholder-client.c` | 保留；补 entry generation 和 dump 原子性 |
| FDHolder 安全 | s6 rules 子集、SO_PEERCRED UID/GID、STORE/RETRIEVE 正则、LIST/GETDUMP/SETDUMP 权限 | `fdholder-access.c` | 保留；把授权检查固定在敏感操作前 |
| 协议边界 | 6 字节帧头、4096 字节 payload、最多 16 个 SCM_RIGHTS FD、CLOEXEC、截断/未知命令 fail-closed | `fdholder-wire.c` | 保留；不做不兼容的“自定义版本号” |
| 测试 | Socket config/activation/accept/faults/template；FDHolder lease/ACK/ACK-loss/dump/access/wire | `tests/unit`、`tests/integration` | 保留并扩展；Fuzz 只留 deep 分支 |

## 3. 当前主要缺口

### P0：语义与可观测性

- `nx_socket_runtime` 没有明确生命周期状态，只有 `armed` / `backpressure` / `owns_path` / `path_identity_valid` 等布尔量；无法从对象本身判断“已 bind 未 listen”“已暂停”“正在停止”“失败待清理”。
- `nx_socket_runtime` 没有 generation，`nx_activation_rearm(service)` 只按 service 名称恢复，旧请求/旧 service 实例没有可校验的身份。
- `nx_activation_wait()` 的 `timeout_ms` 直接转 `int` 传给 `poll(2)`；超过 `INT_MAX` 会变负值并被解释为无限等待。
- `poll()` 返回 `EINTR` 时只给 `NX_OK + ready=false`，调用方无法区分“超时”和“被信号打断”；`POLLNVAL` / `POLLERR` / `POLLHUP` 直接返回 `NX_ERR_IO`，但没有记录失败端点状态。
- 多个可读 listener 时按数组顺序处理，靠前的 busy listener 可能反复先被选中，缺少稳定轮转。
- `nx_fdholder_step()` 的 `timeout_ms` 同样直接转 `int`。
- `nx_fdholder_entry` 只有 `used` / `leased`，没有 slot generation；ACK 依赖 32 位 token，token 回绕和旧 lease 的区分依赖 `lease_seq` 单调性。

### P1：资源与交付

- `max_connections` 在 Socket 侧只作为 `max_handlers` 传给 Manager，activation 自身不维护 active connection 计数；背压依赖 CLI 轮询 Manager，存在窗口。
- `nx_activation_set_backpressure()` 按 `socket_name` 遍历所有同名 runtime；同一 Unit 多个 endpoint 时会一起暂停，无法表达“仅某个 endpoint 满”。
- FDHolder 没有 `RLIMIT_NOFILE` 联动，也没有全局/客户端级 FD 预算；固定 16 条是安全上限，但不是运行时预算检查。
- `setdump` 在提交阶段才检查目标 id 是否 leased；如果前几条已提交、后面遇到 `EBUSY`，会留下部分恢复状态。Issue 要求“恢复失败不得留下半可用状态”。
- FDHolder 的 lameduck/优雅退出没有独立接口；`nx_fdholder_close()` 直接关闭 listener 和条目，无法先停止接收新请求、再排空在途 lease。

### P2：测试与 Fuzz

- 现有 Socket Fuzz 只覆盖 import/ownership，不覆盖 accept、poll 错误序列、backpressure 恢复和 close 并发。
- 现有 FDHolder Fuzz 只覆盖 wire 帧，不覆盖 lease/ACK 状态序列与 dump 事务。
- 没有 TSan 目标覆盖 Socket/FDHolder 的并发边界；没有 FD 编号复用后旧事件不作用于新对象的确定性测试。

## 4. 目标模型

### 4.1 Socket 生命周期状态

在 `nx_socket_runtime` 增加显式状态（名称可调整，语义固定）：

```c
typedef enum {
    NX_SOCKET_STATE_CONFIGURED = 0, /* 配置已解析，未取得 fd */
    NX_SOCKET_STATE_BOUND,          /* fd 已创建/attach，尚未发布 readiness */
    NX_SOCKET_STATE_LISTENING,      /* 已 listen（或 datagram 已 bind），可产生请求 */
    NX_SOCKET_STATE_PAUSED,         /* Accept=yes 达到 handler 上限，暂不 accept */
    NX_SOCKET_STATE_STOPPING,       /* close/cleanup 进行中 */
    NX_SOCKET_STATE_STOPPED,        /* fd 已关闭，路径所有权已处理 */
    NX_SOCKET_STATE_FAILED          /* 端点不可用，等待 close/retry 决策 */
} nx_socket_state;
```

不变量：

- 只有 `LISTENING` 可以生成新的 activation request；`PAUSED` 可以保留内核队列，但 `nx_activation_wait()` 必须跳过 accept。
- `armed` 是“下一次 readiness 是否允许产生请求”的事件许可，不是生命周期状态；它只在 `LISTENING/PAUSED` 有意义。
- `owns_path` 与 `path_identity_valid` 是路径所有权事实，不与生命周期状态混用。
- `STOPPING` 期间不再发布请求；`STOPPED` 后 fd 必须为 `-1`；`FAILED` 必须记录 `last_error` 并允许幂等 close。
- `cleanup_pending` 继续留在 `nx_activation`，表示“上一次 close 未完成”，不是单个 endpoint 状态。

转换：

```text
CONFIGURED -> BOUND -> LISTENING
LISTENING -> PAUSED -> LISTENING
LISTENING/PAUSED -> STOPPING -> STOPPED
BOUND/LISTENING/PAUSED -> FAILED
FAILED -> STOPPING -> STOPPED
```

### 4.2 Endpoint 身份

`nx_socket_runtime` 增加：

```c
size_t unit_index;      /* act->units 下标 */
size_t endpoint_index;  /* unit->endpoints 下标 */
uint64_t generation;    /* 每次 reserve/attach 分配，close 后失效 */
nx_socket_state state;
char last_error[128];
```

兼容策略：

- `sockets[]` 仍是 flat 数组，`nx_activation_find(name)` 保留为“按 Unit 名查找第一个端点”，但新增内部查找按 `(unit_index, endpoint_index)`。
- `fd_name` 继续用于 `Accept=yes` 的单个连接；`Accept=no` 的 service fd 名仍按现有顺序生成，不改变 wire。
- 同名多 endpoint 的 backpressure 改为按 runtime 指针/索引设置；旧 `nx_activation_set_backpressure(name)` 保留为“该 Unit 的所有端点”，并新增内部按索引接口。

### 4.3 FDHolder 条目状态

`nx_fdholder_entry` 增加：

```c
uint64_t generation; /* slot 从 free -> used 时递增 */
```

状态：

```text
FREE -> STORED
STORED -> LEASED -> STORED   (lease 到期回滚)
LEASED -> FREE               (ACK 成功，fd 关闭)
STORED -> FREE               (delete / TTL)
```

不变量：

- `leased=true` 的条目不出现在 List/Getdump，不可被 Delete 或另一个 Retrieve 命中。
- ACK 必须同时匹配 `lease_token` 与 `entry.generation`；wire 仍只传 token，服务端用当前 slot 的 generation 做内部校验。
- `lease_seq` 跳过 0，token 只用于 wire；generation 只用于内部旧操作隔离。
- `REPLACE` 在目标 `leased` 时必须在**任何提交前**拒绝；不能先替换前面条目再遇到 `EBUSY`。

## 5. FD 所有权表

| 资源 | 创建/复制点 | 所有者 | 转移点 | 关闭责任 |
|---|---|---|---|---|
| BIND listener | `socket()` + `bind()` | `nx_socket_runtime` | `nx_activation_wait()` 用 `dup()` 生成 service fd | runtime 关闭原 fd；调用方关闭 dup |
| FDHOLDER listener | `nx_fdholder_retrieve()` | 先由调用方临时持有，attach 成功后 runtime | attach 成功 | 失败时调用方 close；成功后 runtime close |
| IMPORTED listener | 调用方传入 | attach 成功后 runtime | attach 成功 | `nx_activation_import_fd()` 失败时 API 负责 close |
| Accept 连接 | `accept4()` | runtime 临时持有 | 写入 `req->fds[0]` | request 构造失败由 activation close；成功由 handler 关闭 |
| FDHolder entry fd | Store/Setdump 接收 | `nx_fdholder` | Retrieve/Getdump 用 SCM_RIGHTS 发送副本 | ACK/Delete/TTL/Close 关闭 holder 原 fd |
| SCM_RIGHTS 发送副本 | `sendmsg()` | 接收方 | 发送成功后独立 | 发送方只关自己的原 fd；接收方负责副本 |
| Setdump 输入 fd | `recvmsg()` | 服务端临时持有 | 提交到 entry 后转移 | 校验失败立即 close；提交失败按事务回滚 |

统一规则：

- 每个 fd 只有一个关闭责任方；`dup()`/SCM_RIGHTS 副本独立追踪。
- `sendmsg()` 成功只表示帧进入内核队列，不表示接收方已取得 fd；consume 的提交点是 ACK，不是 send 成功。
- 任何“已关闭 fd 编号被复用”的路径都必须同时校验 runtime generation 或 entry generation，不能只看 fd 数字。

## 6. Poll / Accept 规则

保留现有 `poll()`，但统一以下语义：

1. `timeout_ms` 在传给 `poll(2)` 前钳制到 `INT_MAX`；不得出现负 timeout。
2. `EINTR` 返回 `NX_OK + ready=false`，但 `last_error` 记录 `interrupted` 或提供独立结果码；调用方不得把它当超时推进状态。
3. `POLLNVAL`：该端点立即标记 `FAILED`，不再参与后续 poll；由调用方决定 close/重建。
4. `POLLERR/POLLHUP`：标记端点 `FAILED` 并记录错误；不能只返回 IO 而保留下一轮同样的错误。
5. `POLLIN` 与错误同时出现时，错误优先；不要 accept 一个已失效 listener。
6. 多端点按 round-robin cursor 轮转，避免固定数组前面的 busy listener 饿死后面的。
7. `accept4()` 的 `EAGAIN/EWOULDBLOCK` 不算错误；`EMFILE/ENFILE` 进入 `PAUSED`（或明确的临时背压），不得忙循环。
8. `backpressure` 是端点状态，不是 Unit 名全局布尔；恢复时只恢复目标端点，并保留 `armed` 语义。

## 7. 资源预算

保留现有硬上限，不增加“看起来更大”的配置：

| 项 | 当前值 | 决策 |
|---|---:|---|
| `NX_SOCKET_MAX` | 16 | 保留 |
| `NX_SOCKET_ENDPOINT_MAX` | 8 | 保留 |
| `NX_ACTIVATION_FD_MAX` | 8 | 保留；service 交付上限 |
| `NX_FDHOLDER_MAX` | 16 | 保留；O(n) 足够 |
| `NX_FDHOLDER_WIRE_FDS_MAX` | 16 | 保留；与条目上限一致 |
| `NX_FDHOLDER_WIRE_PAYLOAD_MAX` | 4096 | 保留；超限截断/关闭 |
| `NX_SOCKET_CONNECTION_MAX` | 8 | 保留；Accept=yes handler 上限 |
| lease | 60s | 保留；到期回滚 |
| TTL | 24h | 保留；wire 超过拒绝 |

新增但只做检查、不改容量的机制：

- `RLIMIT_NOFILE` 在 runtime 启动时读取；若低于当前 listener + service fd 预算，记录诊断并拒绝需要超额交付的 activation，而不是运行中 `EMFILE`。
- FDHolder 增加 `active_clients` 计数（当前 step 是单客户端串行，计数用于诊断和 lameduck），不引入并发 accept 线程。
- `setdump` 先做全帧预校验（含 leased/replace 冲突），再进入提交阶段；失败不改变 holder。

## 8. 故障与回滚矩阵

| 阶段 | 已创建资源 | 回滚 |
|---|---|---|
| `socket()` 失败 | 无 | 状态 FAILED；不增加 socket_count |
| `setsockopt` 失败 | 新 fd | close fd；状态 FAILED |
| `bind` 失败 | 新 fd；可能竞态路径 | close fd；只有确认属于自己 inode 才 unlink |
| `listen` 失败 | fd + 已 bind 路径 | close fd；按 inode 身份 unlink；prepare 继续回滚其他端点 |
| `accept4` `EMFILE` | listener 保持不变 | 状态 PAUSED；不产生请求；恢复后重新 poll |
| `dup` 失败 | 已复制的若干 fd | close 已复制 fd；listener 的 `armed` 不变；返回 IO |
| `sendmsg` 失败 | 原 fd + 临时副本 | 不改变 lease/entry；关闭临时副本；客户端可重试 Retrieve |
| ACK 丢失 | entry 仍 leased | lease 到期回滚为 STORED；不删除 fd |
| Holder 在 ACK 边界退出 | entry/fd 由进程退出回收 | 新 holder 启动从持久化/上游恢复；不假设半提交 |
| Setdump 校验失败 | 输入 fds | 整帧关闭；holder 不变 |
| Setdump 提交失败 | 已提交的部分条目 | 先全量预校验；若仍失败，按事务快照回滚（新增机制） |
| close 失败 | 部分 fd/路径 | 保留 ownership 与 `cleanup_pending`；后续 close 幂等重试 |

## 9. 测试与 Fuzz

### 确定性测试

- `test_socket_lifecycle`：CONFIGURED→BOUND→LISTENING→PAUSED→LISTENING→STOPPED；非法转换和重复 close 幂等。
- `test_socket_poll_edges`：`EINTR`、`POLLNVAL`、`POLLERR`、多端点轮转、timeout 钳制。
- `test_socket_backpressure`：同名多 endpoint 单独暂停/恢复；连接计数回滚。
- `test_socket_fd_reuse`：关闭 listener 后立即复用 fd 编号，旧 generation 不能产生请求。
- `test_fdholder_generation`：slot 复用后旧 token/旧 generation ACK 必须失败。
- `test_fdholder_dump_atomic`：Setdump 第二条冲突时第一条也不得提交。
- `test_fdholder_budget`：条目上限、payload 上限、FD 数量上限、RLIMIT 诊断。

### 现有测试保持

`test_socket_config`、`test_socket_activation`、`test_socket_accept`、`test_socket_faults`、`test_socket_template`、`test_fdholder`、`test_fdholder_ack`、`test_fdholder_ack_loss`、`test_fdholder_dump`、`test_fdholder_access`、`test_fdholder_wire`、`test_fdholder_lease` 全部保留。

### Fuzz / Sanitizer

- 继续使用 `nx-fuzz-socket-import` 与 `nx-fuzz-fdholder-wire`；新增 `nx-fuzz-fdholder-state` 只在 `chatgpt-deep-ci`，驱动内存状态序列（Store/Retrieve/ACK/expire/delete/setdump），不接触真实网络。
- Socket accept/close 并发优先用确定性 fault seam，不引入随机 sleep。
- ASan/UBSan 覆盖所有新增目标；TSan 在可用平台覆盖 poll/close 并发测试。
- 每个确认缺陷先固化为确定性回归，再加入 corpus。

## 10. 分阶段实施

### Phase A：正式化现有状态（低风险）

- 在 `include/nexora/activation/socket.h` 增加 `nx_socket_state`，在 `nx_socket_runtime` 增加 `state/generation/unit_index/endpoint_index/last_error`。
- `nx_socket_reserve/attach/create/close` 设置状态；不改变现有请求顺序。
- 修复 `nx_activation_wait()` / `nx_fdholder_step()` 的 timeout 钳制。
- 加 `test_socket_lifecycle` 与 poll timeout 单元测试。

Phase A 已落地（2026-11-30）：

- `backpressure` 布尔量被 `NX_SOCKET_STATE_PAUSED` 取代，pause/resume 直接做状态转换，不再维护第二套标志。
- `generation` 在 reserve 时分配，跳过 0，close 后不回收，供后续并发/旧事件隔离使用；`unit_index/endpoint_index` 记录稳定端点身份。
- `nx_activation_wait()` 只 poll `LISTENING` 端点；`PAUSED` 保留内核队列但不 accept；`FAILED/STOPPED` 不参与 poll。
- timeout 统一经 `nx_activation_poll_timeout()` 钳制到 `INT_MAX`；`EINTR` 返回 `NX_OK + ready=false` 并记录 `poll interrupted`；`POLLNVAL` 清空已失效 fd 并置 `FAILED`。
- close 显式经过 `STOPPING`，成功后 `STOPPED`；`EBADF` 视为已经关闭，保证失败端点可幂等 close。

### Phase B：Endpoint / backpressure / fairness

- `nx_activation_wait()` 增加 round-robin cursor 与错误端点标记。
- 内部按 runtime 索引设置背压；保留按 Unit 名 API。
- 连接计数从 CLI 的 `max_handlers` 观察改为 activation 侧明确计数，失败 accept/交付回滚。
- 加多端点、FD 复用、EINTR/POLLNVAL 测试。

Phase B 已落地（2026-11-30）：

- `nx_activation.poll_cursor` 让多可读端点从上次处理位置的下一个开始扫描；Accept=yes 在端点 0 有多个排队连接时，第二次等待会先处理端点 1，不再饿死后面的 listener。
- 新增 `nx_activation_set_backpressure_endpoint()`，用 `(socket_index, generation)` 定位端点；旧 generation 返回 `NX_ERR_CONFLICT`，不会误暂停复用后的新端点。
- 旧的 `nx_activation_set_backpressure(name)` 改为作用于所有同名端点，作为兼容入口；CLI 改为逐端点调用新接口。
- **不新增 activation 侧 handler 计数**：Service Manager 的实例计数是进程生命周期的唯一权威，activation 不再复制一份会与 Manager 分叉的连接账本。per-endpoint setter 只把 Manager 的计数落到具体端点。

`test_socket_endpoint` 覆盖同名双端点背压隔离、旧 generation 拒绝、round-robin 不饿死端点；`test_socket_lifecycle` 覆盖 generation 复用后的旧句柄拒绝。

### Phase C：FDHolder generation 与事务

- `nx_fdholder_entry` 增加 generation；ACK 同时校验 token + generation。
- `setdump` 全帧预校验 leased/replace 冲突；提交失败回滚。
- 增加 `RLIMIT_NOFILE` 诊断与 active client 计数。
- 加 `test_fdholder_generation`、`test_fdholder_dump_atomic`。

### Phase D：lameduck 与 Fuzz

- `nx_fdholder_begin_shutdown()` / `nx_fdholder_close()` 明确停止 accept、处理在途 lease、再关闭。
- `nx_activation_stop_accepting()` 与 close 分离；先停新请求，再关闭 listener。
- deep 分支新增 `nx-fuzz-fdholder-state`，扩展 socket import corpus。

## 11. 兼容与非目标

兼容：

- 保留现有公开函数名、`nx_activation` 字段、`nx_fdholder` 字段和 s6 wire 格式。
- `nx_socket_runtime` 新增身份/状态字段；原 `backpressure` 布尔量由 `state` 取代，仓库内没有直接读取该字段的调用方。
- 新增字段不改变 `nx_activation_wait()` 成功路径的 fd 顺序和名称。
- `NX_ACTIVATION_FD_MAX` / `NX_SOCKET_MAX` / `NX_FDHOLDER_MAX` 不扩大。

非目标：

- 不引入 systemd 的 Unit/sd-event/AVL 结构。
- 不引入独立 s6 Binder 守护进程。
- 不重写 FDHolder wire 为不兼容的自定义版本。
- 不因“支持更多协议”扩大当前 Socket 类型范围；新增类型必须单独设计、测试和兼容说明。
- 不把 Fuzz harness / corpus / workflow 混入 main 生产代码。

### Phase C：FDHolder identity / atomic restore / drain

Phase C 已落地（2026-11-30）：

- `nx_fdholder_entry` 增加 `uint64_t generation`，每次 `FREE -> STORED`（含同名替换）递增，lease 到期回滚保留 generation；slots 复用后不再共用同一身份。
- `nx_fdh_put_entry_n()` 在提交新条目时分配 generation，替换时先关闭旧 fd 再重置 slot，避免旧描述符被新条目继承。
- **token 不靠 generation 兜底**：s6 wire 的 ACK 只带 32 位 token，协议没有 generation 字段。与其假装校验一个线路上不存在的身份，不如让 `lease_seq` 永不回绕：到达 `UINT32_MAX` 时 `RETRIEVE(consume)` 返回 `EOVERFLOW`，不发出模糊 token。entry generation 用于 holder 内部身份与测试，不改变 wire 兼容性。
- `SETDUMP` 改为真正的事务：
  1. 整帧解析、重复 ID、deadline、容量校验不变；
  2. 提交前检查所有目标条目，若任一目标为 `leased`，整帧 `EBUSY`，不替换任何前面的条目；
  3. 在旁路 `next[]` 上构建完整后态，成功后才交换 `holder->entries`；旧 fd 在交换前统一关闭。
  这样“第二条冲突导致第一条已提交”的半恢复路径被移除，而不是靠提交失败后猜测回滚。
- 新增 `nx_fdholder_drain()` / `nx_fdholder_drained()`：drain 只关闭 listener 并按 inode 身份删除自有路径，保留已存 fd 和已接受连接；`drained()` 先让到期 lease 回滚，再判断是否还有未确认 lease。这样优雅退出可以先停止接新请求，再等待在途 lease，而不是 `close()` 立即丢弃所有条目。

测试补充：

- `test_fdholder_lease`：slot 复用后 generation 递增、旧 fd 被关闭；lease token 耗尽 `EOVERFLOW` 且条目不进入 leased；drain 在 lease 到期前不报告 drained，到期后回滚并报告。
- `test_fdholder_wire`：SETDUMP 目标为 leased 时整帧 `EBUSY`，已存在的普通条目和两个原 fd 均保持原状，输入 fd 全部关闭。

边界说明：`nx_fdholder_drain()` 不负责等待，调用方需循环检查 `nx_fdholder_drained()`；尚未建立独立“lameduck 超时后强制终止”的策略，留到集成阶段按 runtime 生命周期决定。

### Phase D：故障注入与可恢复性

Phase D 已落地（2026-11-30）：

- `accept4()` 的 `EMFILE/ENFILE` 不再把 listener 标成 `FAILED`。进程/系统 fd 耗尽是瞬态资源压力，不是监听器损坏；端点进入 `PAUSED`，保留内核排队连接和自有 fd，等待调用方降低 handler 计数后通过 per-endpoint backpressure 恢复为 `LISTENING`。重建 listener 不是这种情况下应有的代价。
- 新增仅内部可见的 `nx_socket_set_accept_hook()`，让测试能确定性注入 `EMFILE`、`EINTR` 或其他 accept 错误；生产构建不暴露该 seam，也不能通过它关闭 CLOEXEC/非阻塞不变量。
- `test_socket_faults` 增加 EMFILE 测试：客户端连接先进入 backlog，注入 `EMFILE` 后第一次 wait 返回 `NX_OK + ready=false`、端点 `PAUSED` 且错误文本为 `accept deferred`；清除注入并恢复背压后，同一个 listener 成功 accept，证明没有丢连接、没有重建、没有把瞬态压力升级成永久失败。

未完成的集成项：TSan 并发覆盖、真实低 `RLIMIT_NOFILE` 环境下的端到端 fd 预算测试，以及 lameduck 超时后的强制终止策略；这些仍属于 Issue #8 的后续验收范围。
