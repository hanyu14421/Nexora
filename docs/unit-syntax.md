# Unit 语法规范

Nexora 使用 systemd 风格的 INI 结构，但这份文档定义的是 **Nexora 自己的正式语法**。它与 systemd 的相似性只到 section / `Key=Value` / 整行注释这一层；不支持的 systemd 指令不会被忽略，也不会被当作兼容实现的一部分。

## 1. 文件与编码

- Unit 文件按 UTF-8 文本读取，最大 32 KiB。
- 文件开头允许一个 UTF-8 BOM；BOM 只出现在字节 0，其他位置的 BOM 属于普通字符并会被语法检查拒绝。
- 接受 LF 与 CRLF 换行。每一行末尾的 CR 会被丢弃。
- 不支持反斜杠续行；一条指令必须在一行内结束。
- 行内注释不支持。`#` 或 `;` 只有在整行第一个非空白字符位置才是注释。
- 文件中的 NUL、除制表符外的控制字符、DEL 都是语法错误。

## 2. 词法结构

```
file        = { line } ;
line        = blank | comment | section | directive ;
blank       = { " " | "\t" }, [ "\r" ], "\n" ;
comment     = { " " | "\t" }, ( "#" | ";" ), { any-char }, [ "\r" ], "\n" ;
section     = { " " | "\t" }, "[", section-name, "]", { " " | "\t" }, [ "\r" ], "\n" ;
directive   = { " " | "\t" }, key, { " " | "\t" }, "=",
              { " " | "\t" }, value, { " " | "\t" }, [ "\r" ], "\n" ;
section-name= ( alpha | digit | "_" )+ ;
key         = ( alpha | "_" ), { alpha | digit | "_" } ;
value       = { printable-utf8 | "\t" } ;
```

约束：

- section 名、key 大小写敏感。
- section 名不能为空，不能含空格、`-` 或其他符号；中文/非 ASCII 字符不接受。
- key 必须以字母或 `_` 开头，后续只能是字母、数字、`_`；`Bad Key`、`1Key`、`Key-Name` 都是语法错误。
- key/value 两侧的空白会被去掉；value 中间的空白原样保留。
- value 最长 511 字节；key 最长 63 字节；section 名最长 15 字节。
- 空 value 是否合法由具体指令决定，语法层只保证它是一行合法的 `Key=`。
- 同一个 section 可以再次出现；再次出现后，后续指令继续归入该 section。重复的标量指令仍按类型规则报错。
- 指令出现在第一个 section 之前是语法错误。
- 未知 section、未知 key 一律解析失败，不做静默忽略。

## 3. 支持的 section

| 文件类型 | Section | 说明 |
|---|---|---|
| `*.service` | `[Unit]`、`[Service]`、`[Lifecycle]` | `[Lifecycle]` 是 Nexora 原生生命周期声明 |
| `*.socket` | `[Unit]`、`[Socket]` | Socket Activation |
| `*.timer` | `[Unit]`、`[Timer]` | Timer |

文件后缀与 Unit 类型必须一致。`*.service` 目录加载只接受 service；Socket/Timer 由各自的加载器读取，并共享同一套词法层。

## 4. 值的语义

Nexora **不在词法层做引号或反斜杠解码**。value 是字面文本：

- `ExecStart` 会原样交给 `/bin/sh -c`，因此其中的单引号、双引号、反斜杠、管道、分号由 shell 解释；Nexora 不会先剥掉一层引号。
- `Environment=KEY=VALUE` 的 value 是字面值，不展开变量、不做命令替换；包含引号会被拒绝（见 `docs/service-manager.md`）。
- 路径、监听地址、依赖名不做引号解码。需要空格时，由对应指令自己的语法决定（例如 `Environment` 只取第一个 `=` 之后的全部文本）。
- 因此“systemd 的带引号 value”在 Nexora 里不保证等价：引用 systemd 配置时，不能假设 `"` 或 `\"` 会被解码。

## 5. 重复与默认值

- 标量指令（`Description`、`ExecStart`、`Restart`、`Service`、`Backlog` 等）重复出现即错误；不会“后者覆盖前者”。
- 列表指令（`Requires`、`Wants`、`After`、`Before`、`Conflicts`）可以重复出现，条目累加；单个列表最多 8 项，同一列表内重复条目错误。
- `ListenStream` / `ListenDatagram` 可以重复；同一 Unit 内同一类型、同一地址重复错误；每类最多 4 条。
- Timer 的触发指令可以重复；总触发数受 `NX_TIMER_TRIGGER_MAX` 限制。
- 未写出的指令使用类型默认值；显式写出的值与默认值相同，仍算“显式出现”，语义检查可以据此发出警告（例如 `Restart=no` + `RestartSec=`）。

## 6. 跨 Unit 引用与联动

Nexora 目前只有 Service 进入统一生命周期引擎；Socket 与 Timer 通过统一运行时把就绪事件翻译成 Manager 请求。

- Service 的 `Requires` / `Wants` / `After` / `Before` / `Conflicts` 只能指向 **Service**：
  - `Requires=db` 与 `Requires=db.service` 等价，解析后统一存为 `db`。
  - `Requires=web.socket`、`Requires=job.timer` 是解析错误。服务不能把 Socket/Timer 当作可启动依赖；否则 `nx verify` 会通过而 Manager 无法装载。
- Socket 的 `Service=web` 与 `Service=web.service` 等价，解析后统一存为 `web`；`Service=` 不能指向 `.socket` 或 `.timer`。
- Timer 的 `Unit=backup` 与 `Unit=backup.service` 等价，解析后统一存为 `backup`；`Unit=` 不能指向 `.socket` 或 `.timer`。
- 因此跨类型连接是单向的：**Socket/Timer → Service**。反向依赖在后续版本若实现，必须先扩展 Manager 的依赖图，而不是只放宽解析器。

## 7. 语法检查与运行时一致性

`nx verify` 与运行时使用同一组解析器：

- 语法层拒绝的配置，`nx verify` 报 `error`，运行时同样拒绝。
- `nx verify` 的目录级检查使用与运行时相同的名称规范化规则；所以 `Requires=db.service` 在检查器和 Manager 中都解析为 `db`。
- `nx verify` 的跨类型检查额外验证 Socket/Timer 的 `Service=`/`Unit=` 目标存在；运行时在 `nx_runtime_load()` 的 `validate_links()` 再做一次同样的目标存在性检查，避免检查器与运行时漂移。
- 语法检查只读：不创建状态目录、不绑定 socket、不启动进程。

## 8. 版本演进

- 新增 section 或 key 必须同时更新本文档、对应类型解析器和 `nx verify` 的语义规则；未实现的 systemd 指令继续是硬错误。
- 不引入“忽略未知指令”的兼容开关：这会破坏“检查通过即运行时接受”的契约。
- 如果未来需要兼容 systemd 的 quote/escape 语义，应作为显式的新值语法版本引入，并在本文档记录差异；不能只改某个 key 的解码而让不同指令采用不同规则。
