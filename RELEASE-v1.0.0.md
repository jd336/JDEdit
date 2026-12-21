# JDEdit 1.0.0

JDEdit 1.0.0 is the first stable public release of a fast, portable, native-Windows text and code editor.

It is designed for users who want a compact editor that starts quickly, keeps all settings beside the executable, and includes practical developer features without requiring an Electron-sized runtime or a cloud account.

## What JDEdit 1.0.0 includes

### Editing and file handling

- Double-clicking empty space in the tab strip creates a new untitled document.
- Live syntax highlighting for code files while typing, with consistent font and style for newly entered text and full Chinese IME composition support; plain text files remain unhighlighted.
- Multi-tab editing with save-state, encoding, line-ending, cursor, character-count, file-type, and status information.
- UTF-8, UTF-8 BOM, ANSI, and UTF-16 LE support.
- CRLF, LF, and CR line endings.
- Configurable font face and size through the Edit → Select Font dialog, with system font enumeration, live preview, and persistence in `JDEdit.ini`.
- Adjustable font size shortcuts and word wrap.
- Tab character insertion and a combined find/replace panel with case-sensitive and regular-expression search, match highlighting, and next/previous navigation.
- Built-in JSON formatting for the active file.
- Large-file streaming mode and viewport-based syntax highlighting for large source files; tested with files up to 300 MB.
- Smart wrap behavior: prose and general text files wrap by default, while source-code and engineering files keep predictable horizontal scrolling.
- Native scrolling behavior based on actual text width.
- Command-line file opening and standard open, save, and save-as workflows.
- Drag-and-drop opening for non-binary files, with a safe rejection prompt for binary or unknown files.
- Recent-files submenu for reopening the last 10 documents quickly.

### Markdown

- Immediate split editor/preview layout for new Markdown documents.
- Styled headings, emphasis, code, links, lists, quotes, code blocks, and basic tables.
- Light and dark preview themes.

### Syntax highlighting

- External `.syn` syntax definitions that can be customized without recompiling.
- Included definitions for common languages and formats such as C/C++, Java, JavaScript, Python, Go, Rust, HTML, and XML.

### Local history and recovery

- SHA-256 content-addressed snapshots.
- Parent/child version chains for undo and redo.
- In-memory history for unsaved new documents.
- Automatic persistence after the first save.
- History continuity after rename, move, or save-as when the content chain matches.
- Recovery prompts for newer snapshots after unexpected exits.

### Terminal and developer tools

- Integrated output panel and interactive CMD session.
- New terminal sessions open in the current document directory.
- Automatic output-panel activation for run, compile, format, and supported Git commands.
- Separate run and compile configuration pages and argument profiles.
- Support for common Java, C/C++, Python, Go, Rust, Node.js, npm, TypeScript, Maven, and Git workflows.
- External formatter integration for clang-format, Black, gofmt, and rustfmt.
- Lightweight Git actions for common clone, status, pull/update, and checkout operations.
- Git clone destination picker with directory creation and automatic terminal directory synchronization.
- Resizable directory tree sidebar toggled from the right-side menu-bar icon: starts at the current document folder, single-click opens files, auto-refreshes and locates the active tab, offers an up-one-level control and `Alt+Up`, and hides the internal `cache` directory.
- Drag-and-drop integration between the tree and output panel: dropping a folder switches the terminal working directory when idle, while dropping a file appends its full path to the command line.
- Clear behaves like `cls` when idle and discards only prior output while a program is running; Stop reports termination and returns to a clean prompt.
- Git and tool commands execute directly in the terminal's current working directory without injecting a `cd` prefix.

### Interface and personalization

- Light and dark modes across menus, tabs, panels, scrollbars, dialogs, and Markdown preview.
- Grouped language menu showing installed language resources, with 52 locale files available in `lang/`.
- Optional Windows Explorer context-menu integration for known non-binary text and code files.
- Compact native menus and a consistent command structure.
- Persistent window, theme, font, encoding, language, tool-path, and argument settings in `JDEdit.ini`.
- Embedded application icon, manifest, and DPI-aware Windows integration.

### Portability

- Small native executable and release archive.
- No installer or registry-based configuration.
- Settings, language packs, syntax files, and local cache remain in the application directory.
- Suitable for portable use from a writable folder or removable drive.

## Installation

1. Download `JDEdit-1.0.0.exe` from this release.
2. Place it in a writable folder.
3. Run it.

The executable includes the core editor. To add localization, download the desired files from the repository `lang/` directory and place them in a `lang` folder beside the EXE. To enable syntax highlighting, download the desired `.syn` files from `syntax/` and place them in a `syntax` folder beside the EXE.

No installer is required.

## Source code

The source, language files, syntax definitions, build scripts, and tests are available in the public repository:

<https://github.com/jd336/JDEdit>

Build instructions are included in `README.md`.

## License

JDEdit is released under the MIT License.

## Notes

JDEdit 1.0.0 focuses on fast text editing, local history, terminal-assisted workflows, and common language tooling. It is not intended to replace a full IDE with debuggers, language servers, or graphical merge tools.

Current release verification is focused on modern Windows. Legacy Windows compatibility remains a project goal and should be validated on the intended older systems before deployment.
