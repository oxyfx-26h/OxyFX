# OxyFX 开源声明与第三方许可说明

本文件适用于 OxyFX 项目提供的原创代码与脚本（WebUI、DSP、HAL hook、模块脚本、构建与打包脚本等），除非相应文件另有声明。

## 1. OxyFX 原创部分

- 许可证：Apache License, Version 2.0（全文见同目录 `LICENSE`）。
- 版权：OxyFX 项目贡献者。
- 你可以依照 Apache License 2.0 使用、修改与再分发；再分发时请保留 `LICENSE`、本声明及适用的版权与许可提示。

## 2. RawS-Music 音频效果

- 目录：`third_party/RawS-Music/`
- 许可证：Apache License, Version 2.0。
- 原始 `LICENSE` 与 `NOTICE` 已保留在该目录；版权归 RawSMusic Contributors 所有。

## 3. Android AIDL / NDK 接口

- 涉及 Android AIDL、NDK 的接口定义与头文件，版权归 Android Open Source Project 及其贡献者所有，采用 Apache License 2.0。

## 4. 第三方音效资源与名称

- QQ 音乐银河音效、达人音效、番茄音乐及其他第三方音效的名称、描述、参数与音频资源，版权归原权利人所有。
- 上述第三方资源不在 OxyFX 的 Apache-2.0 开源许可覆盖范围内。
- OxyFX 与腾讯音乐、QQ 音乐及其他第三方平台不存在官方关联或背书关系。

## 5. 云端服务与密钥

- 云端反馈、更新元数据、赞赏码校验等接口的部署配置、管理密钥、签名私钥不在本模块包内，也不属于开源许可授权范围。
- 模块内置的公钥仅用于校验云端签名元数据，不包含任何私钥。

## 6. 无担保声明

本软件按“现状”提供，不附带任何明示或默示的担保。使用本模块修改系统音频链路可能带来兼容性、稳定性或保修方面的风险。
