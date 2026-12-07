# 兼容性与部署说明

## 支持目标

| 项目 | 目标 |
|---|---|
| 系统 | Windows 10 / 11 x64 |
| 游戏 | Azur Promilia PC（当前 IL2CPP 接口） |
| Cabbird | 1.2.x，ABI v1 |
| APbetterMap | 1.7.x，局域网/手机同步可用 |
| 运行库 | 动态 MSVC 运行库（/MD），需要 VC++ 2015-2022 x64 Redistributable |

插件 DLL 依赖：

```text
KERNEL32.dll
WINHTTP.dll
VERSION.dll
MSVCP140.dll
VCRUNTIME140.dll
VCRUNTIME140_1.dll
```

## 安装

1. 解压 `Cabbird-MapExplorationSync-<version>-installer.zip`。
2. 运行 `Install.ps1`。
3. 运行 `Test-Install.ps1`。
4. 启动游戏和 APbetterMap，开启手机同步和对应图层。
5. 在插件里点“重新检测连接”，进入野外大地图后扫描。

## APbetterMap 路径

自动发现顺序：

1. `cabbird.config` 的 `apmap.settings` 文档中保存的路径（旧 `apmap-config.json` 仅迁移读取）；
2. 运行中的 `APbetterMap.exe`；
3. Cabbird / 插件状态目录附近；
4. 用户目录、下载、桌面、Program Files、常见盘符。

找不到时在插件窗口填写目录或 `data/user.json` 路径，点“应用路径并重连”。

## 失败时的检查顺序

1. `APbetterMap.exe` 是否运行；
2. APbetterMap 是否开启手机同步；
3. `data/lan.json` 是否存在 token；
4. `data/user.json` 里的 `lan.port` 是否正确；
5. 插件“连接检测”是否显示 HTTP 200；
6. APbetterMap 图层页是否开启对应类别；
7. 是否在野外大地图主场景，而不是副本/室内；
8. 游戏更新后接口是否仍存在（看插件日志）。

## 已知限制

- 游戏更新可能改变 IL2CPP 类/方法/字段名。
- APbetterMap 的 API 和存档结构可能随版本变化。
- 索引来自 APbetterMap-assets-v1.7.7（`CN-PC-3217420`），素材更新后需重新生成。
- 目前只覆盖 xysg / fls / xll。
- APbetterMap 未运行时只能导出 JSON，需要手动导入。
- 代码签名需要开发者证书，当前发行包未签名。
