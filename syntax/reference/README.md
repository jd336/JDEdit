# 语法高亮参考资料

本目录保存第三方成熟语法定义，仅作为 JDEdit 自有 `.syn` 格式的设计参考，不参与程序编译。

- `prism/`：PrismJS 语法组件（MIT License），来源：<https://github.com/PrismJS/prism>
  - `prism-markup.js`：HTML / XML / SVG 等标记语言
  - `prism-c.js`、`prism-clike.js`：C/C++ 风格语言
  - `prism-java.js`：Java
  - `prism-javascript.js`、`prism-typescript.js`：JavaScript / TypeScript
  - `prism-go.js`：Go
  - `prism-python.js`：Python
  - `prism-rust.js`：Rust
- `prism/LICENSE`：PrismJS MIT 许可证。

JDEdit 运行时读取上一级目录中的轻量 `.syn` 文件。后续可把 TextMate、Prism 或 Notepad++ 的语法定义转换为 JDEdit 格式，而无需把复杂语法引擎嵌入单文件程序。
