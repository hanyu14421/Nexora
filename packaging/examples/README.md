# Nexora 发行版打包示例

这些文件是**宿主 init 监督 `nx-runtime`** 的参考模板，不是 `nx-runtime` 原生 Unit。原生 Unit
只能放在 `/etc/nexora/units` 并由 `nx-runtime` 加载。

共同约定：

- `nx-runtime` 是前台事件循环，不自行 daemonize。
- `/etc/default/nx-runtime`（Debian）或 `/etc/conf.d/nx-runtime`（OpenRC）保存可覆盖的启动
  参数；包安装时不要自动启用或启动服务。
- `/var/lib/nexora` 是运行时状态目录，`/run/nexora` 是控制 socket 目录。
- 当前 `nx-runtime` 只接受一个 `--unit-dir`。包应把原生 Unit 放在 `/etc/nexora/units`。
- 当前没有 `User=` / `Group=` 降权能力；需要非 root 时，由宿主 init 的 `chpst`、`setpriv`
  或 systemd 的 `User=` 在外层完成。
- SysVinit 和 runit 示例逐参数传参，路径可包含空格；OpenRC 的 `command_args` 会被
  word-split，因此 OpenRC 示例在启动前拒绝空白路径。

示例：

| 目录 | 用途 |
| --- | --- |
| `debian-sysvinit/` | Debian LSB SysVinit 脚本和 `/etc/default` |
| `openrc/` | OpenRC init 脚本和 `/etc/conf.d` |
| `runit/` | runit 的 `/etc/sv/nx-runtime/run` |
| `systemd/` | 以普通 systemd service 监督 `nx-runtime` |
| `native/` | 原生 Unit 目录布局示例；不要把它安装到 systemd Unit 目录 |

安装示例（仅供参考，不自动启用）：

```sh
install -d /usr/bin /etc/nexora/units /var/lib/nexora
install -m 0755 nx /usr/bin/nx
install -m 0755 nx-check /usr/bin/nx-check
install -m 0755 nx-monitor /usr/bin/nx-monitor
install -m 0755 nx-runtime /usr/bin/nx-runtime

# Debian SysVinit
install -m 0755 debian-sysvinit/etc/init.d/nx-runtime /etc/init.d/nx-runtime
install -m 0644 debian-sysvinit/etc/default/nx-runtime /etc/default/nx-runtime

# 包安装不执行 update-rc.d defaults 或 service start；
# 是否启用由管理员或发行版的显式策略决定。
```
