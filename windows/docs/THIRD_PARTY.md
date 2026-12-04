# Third-party components

> 空模板。每次引入新的第三方库时补一行，并在「关于」页同步显示名称、版本、许可证与链接。

全部第三方组件以预编译形式随包交付：每库在 `third_party/<name>/` 下含 `include/`、`lib/x64/`、`LICENSE`、`VERSION.txt`。

| 名称 | 版本 | 许可证 | 链接 | 用途 |
|---|---|---|---|---|
| GoogleTest | 1.17.0 | BSD 3-Clause | https://github.com/google/googletest | 单元测试；仅测试目标链接，不随包分发 |

## 备注

- 系统组件（WIC / Direct2D / DirectWrite）随 Windows 提供，不在此表登记。
- 测试用 GoogleTest 不随包分发，仅在本地与 CI 构建测试时使用。
