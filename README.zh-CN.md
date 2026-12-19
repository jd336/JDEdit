# JDEdit

[English](README.md) | 简体中文

一款快速、便携、原生 Windows 的文本与代码编辑器，支持本地历史、集成命令面板、Markdown 预览、语法高亮和实用的开发工具链集成。

JDEdit 使用 C 语言基于原生 Win32 API 编写，无需 Electron 类运行时、安装程序、系统级配置目录或云账号。

## 下载

GitHub Releases 仅发布应用程序可执行文件：

- `JDEdit-1.0.0.exe`

可执行文件可独立启动。语言和语法资源在本仓库中分发，可按需下载：

```text
JDEdit.exe
lang\
syntax\
```

- `lang/`：语言资源。下载所需语言的 `.ini` 文件，放到 `JDEdit.exe` 同级的 `lang` 目录。
- `syntax/`：外部语法定义。下载需要的 `.syn` 文件，放到 `JDEdit.exe` 同级的 `syntax` 目录。
- 缺少资源目录或文件时，JDEdit 回退到内置英文界面行为。
- `JDEdit.ini`、本地历史、缓存和运行时生成数据在可执行文件旁创建，不在仓库中分发。
- 绿色便携开发工具（10 个工具，含独立说明 README）：[夸克网盘](https://pan.quark.cn/s/4704ac22864d)，提取码：`RTBT`。

## 功能

### 编辑

- 多标签页编辑，带保存状态提示。
- 编辑区支持 Tab 键插入制表符。
- 查找/替换面板支持上一条/下一条定位、匹配高亮、区分大小写和正则表达式查找。
- 编辑菜单支持对当前 JSON 文件直接格式化。
- 支持 UTF-8、UTF-8 BOM、ANSI 和 UTF-16 LE 编码。
- 支持 CRLF、LF 和 CR 行尾。
- 4MB 以上文件启用大文件流式模式，已实测支持到 300MB。
- 可调整字号和自动换行。
- 正文和普通文本文件默认启用自动换行；源代码和工程文件保留横向滚动，保证导航可预期。
- 状态栏显示光标位置、字符数、文件类型、编码、行尾和保存状态。
- 支持命令行打开文件，以及标准的打开、保存和另存为流程。
- 支持拖放打开非二进制文件，二进制或未知文件会给出提示并拒绝打开。
- 文件菜单提供最近文件子菜单，显示最近打开的 10 个路径并可一键重新打开。

### Markdown 与语法高亮

- 新建 Markdown 文档默认以编辑/预览分栏打开。
- Markdown 预览支持标题、强调、行内代码、链接、列表、引用、代码块和基础表格。
- 语法高亮由外部 `.syn` 文件加载。
- 内置定义覆盖 C/C++、Java、JavaScript、Python、Go、Rust、HTML、XML 等常见格式。

### 本地历史与恢复

- SHA-256 内容寻址快照。
- 父子版本链实现撤销和重做。
- 未保存文档使用内存历史。
- 首次保存后持久化。
- 内容链一致时，重命名、移动或另存为后保持历史连续性。
- 异常退出后提示恢复较新的缓存快照。

### 命令面板与开发工具

- 带交互式 CMD 会话的输出面板。
- 新命令会话在当前文档目录启动。
- 运行、编译、格式化和支持的 Git 操作可自动显示输出面板。
- 分离的运行/编译配置页和参数配置。
- 支持 Java、C/C++、Python、Go、Rust、Node.js、npm、TypeScript、Maven、Git、clang-format、Black、gofmt、rustfmt 等工作流。
- 提供克隆、状态、拉取/更新和检出等轻量 Git 操作。
- Git 克隆支持选择或新建目标目录，克隆完成后输出面板自动切换到项目目录。

### 界面

- 菜单、标签页、面板、滚动条、对话框和 Markdown 预览均支持浅色和深色主题。
- 根据已安装的语言文件分组显示语言菜单，`lang/` 提供 52 个语言资源文件。
- 帮助菜单提供可选的 Windows 资源管理器右键菜单集成，仅针对已知非二进制文本和代码文件。
- 紧凑的原生菜单，设置持久化到 `JDEdit.ini`。
- 发布版可执行文件内嵌应用图标和 Windows 清单。

## 截图

| 代码编辑与集成 CMD | Markdown 分栏预览 |
|---|---|
| ![Java 语法高亮和输出面板](docs/screenshot-1.png) | ![Markdown 编辑器和预览](docs/screenshot-2.png) |
| 运行与编译工具链设置 | 分组语言菜单 |
| ![代码工具链设置](docs/screenshot-3.png) | ![语言选择菜单](docs/screenshot-4.png) |

## 仓库结构

仓库包含应用源码、运行时资源、构建脚本和文档图片：

```text
JDEdit/
├─ README.md
├─ README.zh-CN.md
├─ LICENSE
├─ assets/       # 应用图标和 Windows 清单
├─ docs/         # 文档图片
├─ lang/         # 语言资源
├─ scripts/      # 构建和 Windows 资源脚本
├─ syntax/       # 外部语法定义
└─ src/          # C 源码
```

生成的二进制文件、本地配置、缓存、构建输出和编译测试程序不纳入版本跟踪。

## 从源码构建

JDEdit 可使用 [TCC](https://bellard.org/tcc/) 构建。在项目根目录运行：

```bat
scripts\build-tcc.bat
```

如果 `tcc.exe` 不在 `PATH` 中，请先设置 `TCC` 环境变量：

```bat
set TCC=C:\path\to\tcc.exe
scripts\build-tcc.bat
```

构建脚本会从 `assets/jdeedit-16.png`、`jdeedit-32.png` 和 `jdeedit-48.png` 生成多尺寸图标，编译程序，将语言和语法资源复制到 `dist`，并把图标和清单嵌入可执行文件。

## 配置

大多数设置可通过应用菜单和对话框调整。高级设置保存在可执行文件旁的 `JDEdit.ini` 中，包括：

- 主题和字体偏好。
- 默认编码和自动换行行为。
- 所选语言。
- 运行时、编译器、Git、Maven、Node.js 和格式化工具路径。
- 运行和编译参数。
- 窗口位置以及可选的帮助/捐助 URL。

工具路径为空表示既未手动配置，也未在当前进程路径中找到。

## 隐私

除非显式启动的外部工具访问网络，文档和本地历史均保留在本机。Git、包管理器、编译器及其他子进程遵循各自的配置和网络行为。

清空缓存可能删除尚未提交到外部版本控制系统的本地快照。

## 支持

如果 JDEdit 对你有帮助，可通过以下地址捐助：

<https://jd336.github.io/donate/?project=JDEdit>

## 许可证

JDEdit 基于 [MIT License](LICENSE) 发布。