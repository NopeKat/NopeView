# 开发规范

## 文档与注释语言

- 项目文档（README、CHANGELOG、本文件）统一用中文。
- 代码注释统一用中文。
- 例外：Windows 版本资源（.rc）的文字字段用英文，避开 MSBuild 中文编码问题。

## 提交信息

- 格式遵循 Conventional Commits：`type: description`
  - `type` 为 `docs`、`chore`、`feat`、`fix` 等。
- 示例：`docs: add first-version detailed plan`

## 命名规范（C++）

- 类名：`PascalCase`，如 `MainWindow`
- 函数：`PascalCase`，如 `CreateWindow`
- 局部变量：`camelCase`，如 `windowWidth`
- 成员变量：加 `m_` 前缀，如 `m_hwnd`
- 常量：`kPascalCase`，如 `kMaxWidth`
- 宏：全大写加下划线，如 `BUILD_CODE`

## 分支规范

- `main`：主线，发布版本从这里打 tag。
- `dev`：开发分支，功能完成后先合入 `dev`，定期合并到 `main`。
