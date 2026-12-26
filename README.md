# OxyFX 全局音效

OxyFX 是面向 ColorOS / 一加手机的可卸载全局音效模块（Magisk / KernelSU / SukiSU），通过 Audio HAL 钩子把多来源音效与自研调音接入系统播放链路。模块不写入系统分区，卸载时回滚运行时挂载和临时文件。

**版本固定：v1.0.26 / versionCode 10026**  
当前支持天玑（MediaTek AIDL）与骁龙（Qualcomm QTI，PLK110 ColorOS 17 静态适配）两个构建通道。

## 功能概览

- 23 个自研调音预设（关闭单独作为原声直通）。
- 番茄音乐 14 个预设。
- QQ 音乐银河音效 / 达人音效列表（运行时从用户合法获取的资源加载）。
- RawS 音频效果叠加层：参量/图形均衡、低音/高音增强、自动限幅、低音增强、自适应响度补偿、混响等。
- SukiSU WebUI：预设热切换、收藏置顶、搜索、隐藏管理、壁纸/裁剪、流光轮廓、音效详情与音频效果调节。
- 中文界面，默认纯黑 + 琉璃质感；界面和脚本与平台分支相互独立。

## 目录结构

- `aidl/`：天玑 AIDL 效果前端、`OxyFxHalHook.cpp`、骁龙 `OxyFxQtiHook.cpp`、QQ 引擎封装。
- `src/`：DSP 核心、预设、RawS 叠加层源码和宿主机测试。
- `module/`：模块基础文件、WebUI、post-fs/卸载/诊断脚本。
- `server/`：Cloudflare Worker 更新与反馈服务端，**私有部署，不随公开仓库发布**。
- `third_party/`：第三方许可与声明文本。
- `vendor_aidl_layer/`：AOSP AIDL/FMQ 支持层。
- `docs/README_历史_v2.md`：旧版本历史记录（已过时，仅作存档）。

## 开源许可与第三方边界

本项目原创代码按 **Apache License 2.0** 开源，完整文本见 `LICENSE`，第三方署名见 `NOTICE`，完整范围和发布前检查清单见 **`开源声明.md`**。

- `src/raws/` 与 `src/raws_overlay.*` 中部分代码改编自 RawS-Music（Apache-2.0），保留 `third_party/RawS-Music/LICENSE` 与 `NOTICE`。
- AOSP AIDL/FMQ 层按 Apache-2.0 使用，许可见 `third_party/AOSP/LICENSE`。
- QQ 音乐/腾讯 SuperSound3 的二进制、音效数据和番茄音乐数据不属于 OxyFX 的开源许可范围；公开仓库不含这些数据（`.gitignore` 已排除，构建时可选从本地私有文件读取），详见 `开源声明.md`。

## 状态与免责声明

天玑版本已有真机使用基础；骁龙版本目前完成 PLK110 ColorOS 17 ROM 静态符号/偏移核对，仍需真机刷入验证。刷机、使用本模块造成的数据丢失、系统异常或设备损坏由使用者自行承担风险。本项目与 OPPO、OnePlus、ColorOS、Qualcomm、MediaTek、腾讯、字节跳动等厂商无隶属或背书关系。