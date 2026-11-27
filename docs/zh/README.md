# 中文文档（docs/zh）

本目录保留项目早期（板卡专属部署时期）的中文文档，作为设计与排障参考。
接口与行为以英文文档为准，并与代码同步维护：

| 文件 | 英文对应 |
|---|---|
| [design.md](design.md) | [../architecture.md](../architecture.md)（重构后的英文设计文档） |
| [device_integration.md](device_integration.md) | [../device-integration.md](../device-integration.md)（接口契约，含扩展接口） |
| [sii_reverse_engineering.md](sii_reverse_engineering.md) | 暂无英文版（SII/EEPROM 二进制解析的逆向笔记） |

说明：

- 这些文档里出现的具体板卡、路径（如 `/tools/ecat_gateway`）属于项目原始部署环境，
  开源版请以配置项与 [../porting.md](../porting.md) 为准。
- 新增/修改文档请优先写英文；中文版可按需同步。
