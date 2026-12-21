# JDEdit

English | [简体中文](README.zh-CN.md)

A fast, portable, native-Windows text and code editor with local history, an integrated command panel, Markdown preview, syntax highlighting, and practical developer toolchain integration.

JDEdit is written in C against the native Win32 API. It does not require an Electron-style runtime, an installer, a system-wide configuration area, or a cloud account.

## Download

GitHub Releases publish the application executable only:

- `JDEdit-1.0.0.exe`

The executable can start by itself. Language and syntax resources are distributed in this repository so you can download only what you need.

```text
JDEdit.exe
lang\
syntax\
```

- `lang/`: language resources. Download the `.ini` files for the languages you want and place them in a `lang` folder next to `JDEdit.exe`.
- `syntax/`: external syntax definitions. Download the `.syn` files you need and place them in a `syntax` folder next to `JDEdit.exe`.
- If a resource folder or file is missing, JDEdit falls back to its built-in English interface behavior.
- `JDEdit.ini`, local history, cache, and runtime-generated data are created beside the executable and are not distributed in the repository.
- Portable development toolchain (10 green tools, with a separate README): [Quark Netdisk](https://pan.quark.cn/s/4704ac22864d) — extraction code: `RTBT`.

## Features

### Editing

- Double-clicking empty space in the bottom tab bar quickly creates a new untitled document.
- Open code files use live syntax highlighting while typing, with new text matching the existing font and style; Chinese IME composition is supported, while plain text files stay lightweight without highlighting.
- Multi-tab editing with save-state feedback.
- Tab character insertion in the editor.
- Find and replace panel with next/previous navigation, match highlighting, case-sensitive option, and regular expression search.
- Built-in JSON formatting for the current file via the Edit menu.
- UTF-8, UTF-8 BOM, ANSI, and UTF-16 LE encodings.
- CRLF, LF, and CR line endings.
- Large-file streaming mode for files over 4 MB; tested with files up to 300 MB.
- Selectable system font and font size from the Edit menu, with live preview, plus adjustable word wrap.
- Font face and size are remembered in `JDEdit.ini`.
- Word wrap is enabled by default for prose and general text files; source-code and engineering files keep horizontal scrolling for predictable navigation.
- Status bar showing cursor position, character count, file type, encoding, line ending, and save state.
- Command-line file opening and standard open, save, and save-as workflows.
- Drag-and-drop opening for non-binary files, with a safe rejection prompt for binary or unknown files.
- Recent-files submenu showing the last 10 opened paths for one-click reopening.

### Markdown and syntax highlighting

- New Markdown documents open with an editor/preview split.
- Markdown preview supports headings, emphasis, inline code, links, lists, block quotes, code blocks, and basic tables.
- Syntax highlighting is loaded from external `.syn` files.
- Included definitions cover common formats such as C/C++, Java, JavaScript, Python, Go, Rust, HTML, and XML.

### Local history and recovery

- SHA-256 content-addressed snapshots.
- Parent/child version chains for undo and redo.
- In-memory history for unsaved documents.
- Persistence after the first save.
- History continuity after rename, move, or save-as when the content chain matches.
- Recovery prompts for newer cached snapshots after unexpected exits.

### Command panel and developer tools

- Output panel with an interactive CMD session.
- New command sessions start in the current document directory.
- Run, compile, format, and supported Git actions can automatically show the output panel.
- Separate run and compile configuration pages and argument profiles.
- Workflows for Java, C/C++, Python, Go, Rust, Node.js, npm, TypeScript, Maven, Git, clang-format, Black, gofmt, and rustfmt.
- Lightweight Git actions for common clone, status, pull/update, and checkout operations.
- Git clone destination picker with directory creation support and automatic terminal directory sync.

### Interface

- Light and dark themes for menus, tabs, panels, scrollbars, dialogs, and Markdown preview.
- A right-side menu-bar icon opens a resizable directory tree panel, initially located at the current document directory.
- The tree supports single-click file opening, expand/collapse, automatic refresh and locate for the active document, an up-one-level button, and the `Alt+Up` shortcut.
- The internal `cache` directory is hidden from the tree; drag a folder onto the output panel to change its working directory, or drag a file to append its full path to the command line.
- The output panel Clear button behaves like `cls` when idle and returns to a command prompt; while a program is running it only clears previous output and keeps new output visible.
- Stopping a running program prints a termination notice and returns to the prompt; Git and other tool commands run directly in the current working directory without an extra directory-change prefix.
- Grouped language menu based on installed language files, with 52 locale resource files in `lang/`.
- Optional Windows Explorer context-menu integration from the Help menu for known non-binary text and code files.
- Compact native menus and persistent settings in `JDEdit.ini`.
- Embedded application icon and Windows manifest in release executables.

## Screenshots

| Code editing and integrated CMD | Markdown split preview |
|---|---|
| ![Java syntax highlighting and output panel](docs/screenshot-1.png) | ![Markdown editor and preview](docs/screenshot-2.png) |
| Run and compile toolchain settings | Grouped language menu |
| ![Code toolchain settings](docs/screenshot-3.png) | ![Language selection menu](docs/screenshot-4.png) |

## Repository layout

The repository includes the application source, runtime resources, build scripts, and documentation images:

```text
JDEdit/
├─ README.md
├─ README.zh-CN.md
├─ LICENSE
├─ assets/       # Application icons and Windows manifest
├─ docs/         # Documentation images
├─ lang/         # Language resources
├─ scripts/      # Build and Windows resource scripts
├─ syntax/       # External syntax definitions
└─ src/          # C source code
```

Generated binaries, local configuration, cache, build output, and compiled test programs are not tracked.

## Building from source

JDEdit can be built with [TCC](https://bellard.org/tcc/). From the project root, run:

```bat
scripts\build-tcc.bat
```

If `tcc.exe` is not in `PATH`, set the `TCC` environment variable first:

```bat
set TCC=C:\path\to\tcc.exe
scripts\build-tcc.bat
```

The build script generates the multi-size icon from `assets/jdeedit-16.png`, `jdeedit-32.png`, and `jdeedit-48.png`, compiles the program, copies language and syntax resources into `dist`, and embeds the icon and manifest into the executable.

## Configuration

Most settings are available from the application menus and dialogs. Advanced settings are stored in `JDEdit.ini` next to the executable, including:

- Theme and font preferences.
- Default encoding and word-wrap behavior.
- Selected language.
- Runtime, compiler, Git, Maven, Node.js, and formatter paths.
- Run and compile arguments.
- Window placement and optional help/donation URLs.

An empty tool path means that the tool was neither configured manually nor found in the current process path.

## Privacy

Documents and local history remain on the local machine unless an explicitly launched external tool accesses the network. Git, package managers, compilers, and other child processes follow their own configuration and network behavior.

Clearing the cache may remove local snapshots that have not been committed to an external version-control system.

## Support

If JDEdit is useful to you, donation options are available at:

<https://jd336.github.io/donate/?project=JDEdit>

## License

JDEdit is released under the [MIT License](LICENSE).
