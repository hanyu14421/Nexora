# Service Manager 核心的环境接口（Issue #1 第二阶段）

目标：让 Service Manager 核心通过**稳定的公共 API**消费环境信息，并且这条依赖不能变成“核心直接读 `/proc`”或“核心依赖检测实现”。

## 1. 依赖方向

```
        ┌───────────────────────┐
        │  nexora_smcore (核心)  │  ← 只依赖 nexora_common
        └──────────┬────────────┘
                   │ nx_core_env_provider（函数指针）
        ┌──────────┴────────────┐
        │ nexora_smcore_adapter │  ← 适配层，唯一 import 检测实现
        └──────────┬────────────┘
                   │ nx_environment_detect / nx_pid1_identity_detect
        ┌──────────┴────────────┐
        │ nexora_environment    │  ← 检测模块
        └───────────────────────┘
```

- `include/nexora/core/*.h` 与 `src/core/*.c` 只允许包含 core 自身与 `nexora/common/{status,error}.h`。
- 检测头文件（`nexora/environment/*`、`nexora/pid1/*`）只允许出现在 `src/adapters/`。
- Meson 中 `nexora_smcore` 只链接 `nexora_common`；`nx-core-view`、`test_core_adapter` 才链接适配层。
- `tools/check-core-boundary.sh` 在 Meson test（`core_boundary`）中强制执行上述规则。

## 2. 公共 API

### 2.1 数据模型

`nx_core_env` 是一个自包含的值类型快照，**所有字段内联固定缓冲**（无指针、无动态内存），因此：

- 视图生命周期独立于 provider：provider 返回后，视图仍可直接使用；
- 复制 `nx_core_env` 是安全的浅拷贝；
- 没有释放函数，不需要内存管理。

字段：

| 字段 | 含义 |
| --- | --- |
| `facts.execution` + `execution_status` | `unknown` / `host/non-container` / `container`，附状态与置信度 |
| `facts.container_type` / `container_status` | docker / podman / lxc / lxd / nspawn / other / unknown / none |
| `facts.runtime` / `runtime_status` | docker / podman / containerd / cri-o / lxc / lxd / nspawn / unknown |
| `facts.orchestration` / `orchestration_status` | kubernetes 或 unknown，**与运行时分离** |
| `facts.pid_scope` / `pid_scope_status` | `not-pid1` / `namespace-init` / `host-init` / unknown |
| `facts.host_pid1_observable` | 是否能观察宿主机 PID 1 |
| `facts.namespace_status` / `cgroup_status` / `capability_status` | 能力判断所需探针状态 |
| `snapshot_status` | 本次采样的结果：`detected`（新鲜）、`unknown`（陈旧）、`inaccessible`（从未成功）、`error`（采样失败） |
| `stale` | 曾成功采样的旧结果仍保留，但最近一次采样失败；仅用于诊断 |
| `has_sample` | 是否曾经成功接受过采样；`stale` 只在它为真时才可能置位 |
| `provider` / `reason` | 诊断信息，便于日志与排障 |

### 2.2 函数

```c
void nx_core_env_init(nx_core_env *env);                       /* 安全基线：全 UNKNOWN */
nx_error nx_core_env_build(nx_core_env *env, const nx_core_env_provider *provider);
nx_error nx_core_env_refresh(nx_core_env *env, const nx_core_env_provider *provider);

nx_core_execution nx_core_env_execution(const nx_core_env *);
bool nx_core_env_is_host(const nx_core_env *);
bool nx_core_env_in_container(const nx_core_env *);
nx_core_pid_scope nx_core_env_pid_scope(const nx_core_env *);
nx_status nx_core_env_probe_status(const nx_core_env *, nx_core_probe);
nx_status nx_core_env_probe_status_raw(const nx_core_env *, nx_core_probe); /* 仅诊断 */
nx_status nx_core_env_snapshot_status(const nx_core_env *);
bool nx_core_env_is_partial(const nx_core_env *);
bool nx_core_env_is_stale(const nx_core_env *);
bool nx_core_env_has_sample(const nx_core_env *);
const char *nx_core_env_container_type/runtime/orchestration/provider_name/reason(...);
```

所有查询函数接受 `NULL` 并返回保守答案（`unknown` / `false` / `inaccessible`）。

**两份状态必须分开读**：

- `snapshot_status == detected` 只表示“本次采样完成并接受了结果”，不表示每个探针都可用；`is_partial()` 才是完整性判断。
- `probe_status()` 在快照陈旧、失败或从未采样时一律返回 `unknown`，策略层只能消费它。
- `probe_status_raw()` 返回最后一次成功采样的原始状态，仅供日志与诊断，**不得**用于能力判断。
- `container_type()` / `runtime()` / `orchestration()` 同样只在新鲜快照下返回名称，否则返回 `"unknown"`；旧值仍可通过 `env.facts` 读取。


## 3. 初始化顺序

```c
nx_core_env env;
nx_core_env_init(&env);                                  /* 1. 基线 */
const nx_core_env_provider *p = nx_core_env_provider_default(); /* 2. 提供者 */
nx_core_env_build(&env, p);                              /* 3. 首次采样 */
nx_core_env_refresh(&env, p);                            /* 4. 重采样（可选） */
```

- `build` 可在未 `init` 的变量上调用（会自行初始化），但推荐显式 `init` 以便日志中看到“未构建”状态。
- `refresh` 首次调用等价于构建；不需要保持 provider 实例（默认 provider 是静态的）。

## 4. 错误处理

| 场景 | 结果 |
| --- | --- |
| `build(provider == NULL)` / `build(sample == NULL)` | `NX_ERR_INVALID_ARGUMENT`，`snapshot_status = error`，`stale = false`，不会产生 host 结论 |
| `provider->name == NULL` | 正常采样，`provider_name()` 返回 `"none"` |
| `refresh(env == NULL)` | `NX_ERR_INVALID_ARGUMENT`，无状态改变 |
| `refresh` 传入 `NULL` provider / `NULL` sample | `NX_ERR_INVALID_ARGUMENT`，**不改动快照与 `stale`**；已成功的旧样本仍是“上次采样的有效结果”，不会被伪造成陈旧 |
| `sample` 返回 `NX_ERR_PERMISSION` | `snapshot = inaccessible`，不产生 host 结论 |
| `sample` 返回 `NX_ERR_IO` 等 | `snapshot = error`，execution 强制 UNKNOWN |
| `refresh` 失败且 `has_sample == true` | 保留旧 facts 用于诊断，`stale = true`，`snapshot = unknown` |
| `refresh` 失败且 `has_sample == false` | facts 归零为 UNKNOWN，`snapshot = error/inaccessible`，**`stale = false`** |

**关键约束：失败永远不会变成 HOST。**


- `is_host()` / `in_container()` 同时要求：`snapshot == detected`、`!stale`、`execution_status == detected`。
- 陈旧快照（`stale=true`）即使 facts 里还写着 host，也不会被判为 host。

## 5. 视图校验（不信任 provider）

`build`/`refresh` 会做一致性校验，拒绝把矛盾的输入直接暴露：

- `execution_status != detected` → `execution = unknown`；
- `pid_scope_status != detected` → `pid_scope = unknown`；
- `host-init` 但 `host_pid1_observable == false` → `pid_scope = unknown`；
- `namespace-init` 但 `host_pid1_observable == true` → `pid_scope = unknown`；
- `host` 与 `namespace-init` 同时出现 → execution 与 pid_scope 一起降级为 `unknown`；
- `container` 与 `host-init` 同时出现 → 同上；
- 枚举越界（execution / pid_scope / confidence / 任一 status）→ 归一化为 `unknown` / `none` / `error`，不允许流入策略判断；
- 所有字符串强制以 NUL 结尾，超长名称被截断到 `NX_CORE_ENV_NAME_MAX`。

这些规则保证：**接口本身也不会把错误数据包装成宿主机结论**。

## 6. 策略 API 与生命周期语义

`nx_core_policy_run_mode(env)`：

- `host-service-manager`：确认宿主机、非容器；
- `container-service-manager`：确认容器；
- `degraded`：环境未确认或快照陈旧 —— 核心仍然可以运行，只是能力未经验证；
- `unknown`：仅当传入 `NULL`。

`nx_core_policy_decide(env, capability)`：

| 能力 | 规则 |
| --- | --- |
| `service-supervision` | host/container 确认 → `allow`；环境未确认 → `unsure`（核心仍可运行） |
| `cgroup-control` | 探针 `detected` → `allow`；`not-detected` / `error` → `deny`；`inaccessible` / `unknown` / 陈旧 → `unsure` |
| `pid1-semantics` | 恒为 `deny`（本阶段未实现，无论是否真的 PID 1） |
| `signal-forwarding` / `namespace-control` | 恒为 `deny`（预留） |

**这些决策只描述环境支持什么，不驱动任何服务启停、重启、顺序调整或超时策略。** 核心中不存在生命周期入口，避免“环境检测结果改变服务生命周期语义”。

`allow` 仅表示“环境暴露了该资源”，不代表写权限一定存在：真正的 cgroup 写入仍必须自行失败降级。

## 7. 自定义 provider（测试/未来后端）

```c
nx_error my_sample(void *user, nx_core_env_facts *facts);

nx_core_env_provider p = { "my-backend", &state, my_sample };
nx_core_env_build(&env, &p);
```

约定：

- `sample` 必须填满全部字段（从 `nx_core_env_facts_init` 的基线开始最安全）；
- 只有事实可用时才返回 `NX_OK`；任何错误都会被当成“无新信息”；
- `facts` 的字符串字段是内联缓冲，遵循 `NX_CORE_ENV_NAME_MAX` 并以 NUL 结尾；`build` 会再次截断与校验。

## 8. 测试

- `tests/unit/test_core_environment.c`：只链接 `nexora_smcore`，用假 provider 覆盖 host / container / 状态不一致 / 采样失败 / 陈旧快照 / 未构建 refresh。
- `tests/unit/test_core_policy.c`：能力矩阵、未知环境降级、陈旧快照降级、PID 1 语义恒拒绝。
- `tests/integration/test_core_adapter.c`：真实机器经默认适配器构建视图，校验跨环境的硬不变量与策略结果。
- Meson test 里的 `core_boundary`：禁止 core 目录 import 检测层或直接做文件系统调用。
- CI 中 `container-behaviour` job 会在真实容器内运行整套测试，包括 `test_core_adapter`，验证核心在容器内可用。

## 9. 明确不做

- 不实现 PID 1 bootstrap / 信号转发 / 孤儿回收 / 关机重启（见 `docs/pid1-reserved.md`）。
- 核心不感知 PID 1 细节，只知道 `pid_scope` 这个事实。
- 环境视图不触发服务生命周期动作，也不作为安全边界或权限授权依据。
