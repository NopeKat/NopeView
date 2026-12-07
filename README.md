# NopeView

NopeView —— 简单好用的本地看图软件。（开发中）

## 关于

NopeView 是一个面向个人用户的看图软件，用于浏览本地图片。首个版本为 Windows 平台的一个基础窗口程序，看图功能将在后续版本逐步加入。

项目采用跨平台原生开发，各平台完全独立。首批仅 Windows。

## 编译

开发环境要求：

- Visual Studio 2026（18.x），安装「使用 C++ 的桌面开发」工作负载
- MSVC 工具集 14.50（LTS）
- Windows SDK 10.0.26100
- C++20

最低运行环境：Windows 10 build 19041。

步骤：

1. 用 Visual Studio 2026 打开 `windows/NopeView.sln`。
2. 选择配置（x64 或 ARM64）。
3. 生成解决方案，产物输出到 `windows/build/`。

`windows/` 目录完全自包含，可单独拷出编译，工程路径不依赖仓库根目录。

## 文档

- `LICENSE`：MIT 许可证
- `CHANGELOG.md`：已发布版本记录
- `CONTRIBUTING.md`：开发规范
