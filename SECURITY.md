# 安全边界

[工作台宿主](apps/worldloom-host/main.cpp)默认监听 `127.0.0.1:18090`。命令行的 `--host` 与 `--port` 决定实际监听地址。桌面游戏、网页游戏和创作工作台使用不同的身份与保存目录，参见[运行说明](docs/RUNTIME.md#启动游戏包)。

## 工作区与凭证

工作区包含成员授权、作品内容和运行数据。授权状态保存凭证摘要。启动凭证按角色单独写入仅限当前系统用户访问的新文件，正常关闭时清理。向协作者分配自己的角色身份。公开问题、终端输出、截图和源码中应移除凭证、真实用户数据与私密日志。

## 扩展与构建

原生扩展在加载它的宿主或播放器进程内执行。工坊的构建角色可以调用本机工具链执行扩展工程的构建指令。安装扩展前应确认源码、构建脚本与发行来源。CRC 和内容指纹用于检测传输错误或内容变化，无法提供来源认证或进程隔离。

## 漏洞报告

在项目的 GitHub 仓库中使用 **Security → Report a vulnerability** 私下联系维护者。提供受影响的版本、最小复现步骤、预期与实际影响。若仓库尚未开放此入口，请仅请求维护者开启私密报告，不要公开漏洞细节、凭证或个人信息。普通缺陷使用「缺陷」模板。

## Security reports

Use **Security → Report a vulnerability** on the project repository when available. Include the affected version, minimal reproduction steps and impact. If private reporting is unavailable, ask the maintainer to enable it without disclosing sensitive details in public.
