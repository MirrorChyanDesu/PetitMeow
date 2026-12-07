# PetitMeow 文档中心 / Documentation Index

[简体中文首页](../README.md) · [English Home](../README.en.md) · [更新日志](../CHANGELOG.md) / [Changelog](../CHANGELOG.en.md) · [构建指南](../BUILDING.md) / [Build Guide](../BUILDING.en.md)

文档按语言与受众分为 **简体中文 (`docs/zh/`)** 与 **English (`docs/en/`)** 两棵镜像目录，下设 **用户指南 (`user/`)** 与 **开发参考 (`dev/`)**。

Documentation is organized into mirrored **Simplified Chinese (`docs/zh/`)** and **English (`docs/en/`)** trees, split into **User Guides (`user/`)** and **Developer Reference (`dev/`)**.

## 用户指南 / User Guides

| 主题 / Topic | 简体中文 (`docs/zh/user/`) | English (`docs/en/user/`) |
| :--- | :--- | :--- |
| 完整用户手册与 FAQ / Complete User Manual & FAQ | [manual.md](zh/user/manual.md) | [manual.md](en/user/manual.md) |
| 三后端配置与降级 / Control Backends & Fallback | [setup-backends.md](zh/user/setup-backends.md) | [setup-backends.md](en/user/setup-backends.md) |
| 实机校准与 51 槽位 / Live Calibration & 51 Slots | [calibration-guide.md](zh/user/calibration-guide.md) | [calibration-guide.md](en/user/calibration-guide.md) |
| 本地 MCP 服务（51 工具）/ Local MCP Server (51 Tools) | [mcp-guide.md](zh/user/mcp-guide.md) | [mcp-guide.md](en/user/mcp-guide.md) |

## 开发参考 / Developer Reference

| 主题 / Topic | 简体中文 (`docs/zh/dev/`) | English (`docs/en/dev/`) |
| :--- | :--- | :--- |
| 模块架构与目录树 / Module Architecture & Layout | [architecture.md](zh/dev/architecture.md) | [architecture.md](en/dev/architecture.md) |
| CI / CD 工作流与发版 / CI / CD Workflows & Releases | [ci-workflows.md](zh/dev/ci-workflows.md) | [ci-workflows.md](en/dev/ci-workflows.md) |
| 手机端资源索引与寻路 / Mobile Asset Index & Navigation | [mobile-asset-and-nav-index.md](zh/dev/mobile-asset-and-nav-index.md) | [mobile-asset-and-nav-index.md](en/dev/mobile-asset-and-nav-index.md) |

## 目录结构 / Directory Layout

```text
docs/
├── README.md
├── zh/
│   ├── user/    # manual, setup-backends, calibration-guide, mcp-guide
│   └── dev/     # architecture, ci-workflows, mobile-asset-and-nav-index
└── en/
    ├── user/    # manual, setup-backends, calibration-guide, mcp-guide
    └── dev/     # architecture, ci-workflows, mobile-asset-and-nav-index
```
