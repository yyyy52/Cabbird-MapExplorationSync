# Map Exploration Sync

一个只读的 Cabbird 插件：读取当前大地图对象的服务器完成状态，实时写入
正在运行的 **APbetterMap**；APbetterMap 未运行时仍可导出原版可导入的进度 JSON，
并同时生成逐点状态 CSV。

它不传送、不拾取、不开箱、不解谜，也不修改任何游戏状态。

## 它解决什么

Cabbird 自带的 `Collectibles` 插件是为“自动收集”设计的：它扫描、传送、交互，
扫描结果只用于当前会话。这个插件复用它的核心思路，但改成只读查询：

1. 读取当前世界的服务器完成状态（`ServerMap.GetObjectServerCompleteState`）。
2. 与 APbetterMap 素材中的点位 ID 对齐（`worldmap_*.json:<Map ID>`）。
3. 生成 `{"kind":"APbetterMap-progress", ...}` 进度文件。
4. 同时生成一份 CSV，列出每个点的“已完成 / 未完成 / 无完成记录 / 查询失败”。

## 覆盖范围

当前索引来自 **APbetterMap-assets-v1.7.7**（POI sourceVersion
`CN-PC-3217420`），包含新芽山谷、弗利斯城邦、夏露露村的主点位，以及
`playable` 挑战下的宝箱子点坐标。

界面只保留有永久完成状态的类别。

默认扫描并导出（「包含永久收集与玩法状态」，默认开启）：

- 奇波解谜、解谜（雷/风/水）
- 星律、乌咪
- 阅读物、精装典籍
- 挑战、探索挑战、场景玩法、观景点、拍照点

挑战、探索挑战、场景玩法、观景点、拍照点通过游戏的
`PlayableUnitHelper` 读取 `playableId` 完成状态。

宝箱单独勾选「包含宝箱与子宝箱」：

- 主宝箱读取服务器完成状态；
- 子宝箱按玩法奖励和靠近确认；
- 可再勾选“父玩法奖励已领取时推断对应子宝箱完成”。

采集物、可捕捉奇波、普通生物、地区首领、奇波蛋、装饰蛋、投食点等
会刷新或重复出现，没有永久完成状态，界面不再提供这些开关。

**数据源不支持，不扫描**：

- 奇波对决中心
- 建筑修复点
- 宝箱刷新候选、奇波蛋刷新候选
- 闪光调查点、星脉节点、信件

这些类别没有可用的服务器完成状态或玩法 ID，不进入界面统计。

不扫描也不导出：NPC、任务配置点、支线任务、传送点、商店、交互点、地区委托。

### 重要限制

1. **子宝箱需要运行时确认。** APbetterMap 里很多宝箱是 `...:playable:...`
   子点，复用了父对象的 raw id。插件现在会：
   - 按位置匹配游戏当前已加载的宝箱交互对象，读取其独立 Map ID 并查询状态；
   - 插件保持开启时每 2 秒检查一次，靠近后加载到子箱就自动确认；
   - **直接读取游戏的玩法完成接口**：对子箱 ID 里的 `playableId` 调用
     `PlayableUnitHelper.CheckAllRewardClaimed(playableId)`。该玩法所有奖励
     已领取时，插件把对应的子箱推断为完成；
   - APbetterMap 里父挑战点已完成的记录作为辅助推断来源；
   - 仍无法加载、玩法奖励也未领取的箱子会显示为“未确认”，不会导出。
   弗利斯共有 258 个宝箱点（9 个可直接按 Map ID 查询 + 249 个子箱），
   不再只显示 9 个。
2. **无完成记录不等于未完成，也不等于查询失败。** 服务器返回 `NoData` 时报告写
   “无完成记录”，表示游戏没有保存该点的服务器完成状态；只有方法调用本身失败才写
   “查询失败”。两者都不会写进 APbetterMap 的完成记录。
3. **宝箱默认不标记。** 即使勾选“包含宝箱”，也只代表“对象完成状态”，
   不代表奖励领取状态。
4. **只读当前地图。** 换地图要重新扫描；APbetterMap 原版导入是合并，
   不会删除旧记录，导入前请先在 APbetterMap 里备份/导出一次进度。
5. 插件读取的是游戏内部接口；游戏更新可能使接口变化，届时需要更新插件。

## 便携安装

发行包是 Windows x64 的安装压缩包：

```text
Cabbird-MapExplorationSync-<version>-installer.zip
  Install.ps1
  Test-Install.ps1
  README.txt
  MapExplorationSync/
```

解压后运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\Install.ps1
```

脚本会：

- 自动寻找运行中的 Cabbird 或常见安装目录；
- 备份旧的 `plugins\MapExplorationSync`；
- 安装插件；
- 可选写入 APbetterMap 路径；
- 调用 `cabbird-plugin validate`。

自检：

```powershell
powershell -ExecutionPolicy Bypass -File .\Test-Install.ps1
```

自检会检查 `plugin.dll`、`manifest.json`、APbetterMap 的 `user.json`、
`lan.json` token、端口和 `/api/state` 连通性。

插件 DLL 使用 Cabbird 要求的动态 MSVC 运行库（/MD），目标机器需要
Microsoft Visual C++ 2015-2022 Redistributable（x64）；依赖的系统 DLL 还有
`WINHTTP.dll`、`VERSION.dll`、`KERNEL32.dll`。

## APbetterMap 发现与配置

插件会按以下顺序寻找 APbetterMap：

1. 插件里手动填写并保存的路径；
2. 正在运行的 `APbetterMap.exe` 进程路径；
3. Cabbird / 插件状态目录附近；
4. `%LOCALAPPDATA%`、用户目录、下载、桌面、Program Files、常见盘符根目录。

找到后读取：

```text
data\user.json  → 点位状态、图层开关、lan.port
data\lan.json   → 手机同步 token
```

如果自动找不到，可以在插件窗口填写：

```text
APbetterMap 目录，或 data/user.json 的完整路径
```

配置通过 Cabbird 的 `cabbird.config` 服务持久化，schema id 为
`apmap.settings`。旧的 `apmap-config.json` 只作为一次性迁移输入读取，
插件不再写入它。

插件会显示 APbetterMap 版本、索引来源版本和“未开启图层”列表。
连接检测使用：

```text
GET http://127.0.0.1:<port>/api/state?k=<token>
```

## 构建

需要 Windows x64、Visual Studio 2022 C++ 工具链、CMake 3.22+，以及
Cabbird SDK（推荐从 Cabbird Releases 下载 `Cabbird-*-sdk.zip`）。

```powershell
.\build.cmd C:\path\to\Cabbird-sdk
```

也可以手动执行：

```powershell
cmake --preset windows-vs2022 "-DCabbirdSDK_DIR=C:/path/to/Cabbird-sdk/lib/cmake/CabbirdSDK"
cmake --build --preset windows-relwithdebinfo --target MapExplorationSync
```

产物：

```text
.build/windows-vs2022/packages/MapExplorationSync/
  plugin.dll
  manifest.json
  assets/apmap-points.tsv
  assets/README.txt
  locales/zh-CN.json
```

把整个 `MapExplorationSync` 文件夹放进：

```text
<Cabbird 运行目录>\Cabbird\plugins\MapExplorationSync\
```

然后在 Cabbird 的 **插件 > 已安装** 中启用它。插件声明了
`unity-il2cpp`、`ui`、`ui-window`、`scheduler`、`configuration`、
`runtime-info`、`unity-player-snapshot`，没有申请传送、
写内存、交互、hook 或 patch 权限。用户设置通过 `cabbird.config` 持久化，
界面文案通过 `cabbird.localization` 读取。

### 发布到 Cabbird 预置目录

本项目按第三方插件源方式发布，不直接合并进 Cabbird 主仓库：

```text
pluginmaster.json          单个插件条目
tools/package.ps1          构建 release ZIP 并更新 pluginmaster
.github/workflows/plugin.yml  CI 构建、i18n 检查、tag 发布
```

仓库地址：`https://github.com/yyyy52/Cabbird-MapExplorationSync`
插件 ID：`io.github.yyyy52.map-exploration-sync`

标签必须是 `v<manifest.version>`，release ZIP 根目录直接包含 `manifest.json` 和 `plugin.dll`。

## 实时写入 APbetterMap

插件会读取 APbetterMap 的 `data/lan.json` 令牌和 `data/user.json` 里的
`lan.port`，把已确认的完成点直接 POST 到 APbetterMap 正在运行的
`/api/done`。APbetterMap 会像手机端标记一样立即保存，不再需要每次导出/导入。

前提：APbetterMap 顶栏的手机同步必须开启；端口默认读取 APbetterMap 的配置，也可以在插件里手动指定。
如果 APbetterMap 没运行或端口不通，插件会显示“实时同步失败”，仍会生成
JSON/CSV 作为备用。若某个类别没有在 APbetterMap 图层里开启，接口会拒绝该点，
插件会显示被拒绝的数量；开启图层后重新扫描即可重试。

扫描完成后，插件每 2 秒复查玩家 40 米内仍未完成的收集/玩法点（星律、乌咪、
阅读物、奇波解谜、挑战等），也在同一范围内复查子宝箱的玩法奖励状态。因此正常
游玩中领完东西会自动写入，不需要再点扫描；只有离开范围或换地图后才需要重新扫描。

## 使用

1. 进入游戏的大地图，保持场景加载完成。
2. 按 `Insert` 打开 Cabbird，启用「Map Exploration Sync」。
3. 点击「扫描当前地图」。区域会自动按当前世界 ID 匹配；识别不了时手动点
   「新芽山谷 / 弗利斯城邦 / 夏露露村」再扫描。
4. 查看类别统计、点位明细和导出选项。点位明细可按状态、类别、名称筛选，
   并显示每个点的判定来源和 APbetterMap 同步状态。
5. 点击「导出 APbetterMap 进度 + 状态报告」。即使当前没有完成点，也会生成
   一份空的进度 JSON 和完整的逐点状态 CSV。
6. 打开 APbetterMap 原版，点顶栏 `💾` → 「导入进度文件」，选择导出的 JSON。
7. 状态 CSV 用于检查“未完成 / 无完成记录 / 查询失败”的点，不要导入 APbetterMap。

导出文件位于 Cabbird 的插件状态目录下：

```text
<插件状态目录>\exports\APbetterMap-progress-<区域>-<时间>.json
<插件状态目录>\exports\APbetterMap-report-<区域>-<时间>.csv
```

插件窗口会显示完整路径。

## 点位明细与同步状态

扫描完成后，插件窗口会列出当前扫描范围内的每个点：

- **状态**：已完成、未完成、无记录、查询失败；无记录会附带原因。
- **来源**：ServerMap、玩法状态、宝箱对象、父奖励推断、子箱未加载。
- **同步**：已同步、待同步、被拒绝、同步失败、无令牌。

可以按状态按钮筛选，用“上一类/下一类”切换类别，用搜索框查找名称或
APbetterMap ID。每页 40 个点，翻页不会重新扫描。

“已完成”只表示游戏判定完成；是否已经写进 APbetterMap 要看“同步”列。
被拒绝通常是 APbetterMap 对应图层未开启；同步失败会保留在列表里，重试或
重新扫描后可再次写入。

## 兼容性与已知限制

更完整的部署/排错清单见 [`docs/compatibility.md`](docs/compatibility.md)。

已验证的环境：

```text
Windows 10/11 x64
Cabbird 1.2.x
APbetterMap 1.7.x
当前游戏版本
APbetterMap 手机同步开启
```

仍然依赖、无法由插件单独保证的部分：

1. 游戏更新可能重命名 IL2CPP 类/方法/字段；插件会报错并降级，需要更新适配。
2. APbetterMap 的 localhost API、`user.json`/`lan.json` 结构可能随版本变化。
3. 内置点位索引来自 APbetterMap-assets-v1.7.7（`CN-PC-3217420`）；
   素材更新后需要重新运行 `tools/build_apmap_index.py`。
4. 目前只覆盖新芽山谷、弗利斯城邦、夏露露村。
5. 只在当前大地图主场景读取完整 ServerMap；在副本/室内或地图刚加载时可能
   出现大量“无完成记录”，插件会提示并不允许备用导出。
6. 实时同步要求 APbetterMap 与 Cabbird 在同一 Windows 用户会话中运行。
7. 没有代码签名；部分杀软可能拦截新 DLL，需要用户自行放行。

如果打开 APbetterMap 的 `hide_done`，同步成功后完成点会从地图上消失，这是正常现象。

## 数据与实现

- `apmap_index.hpp`：读取 TSV、按 `Map ID` 分组、类别/导出策略，并保存
  宝箱子点的世界坐标。
- `plugins/MapExplorationSync/apmap_discovery.hpp`：APbetterMap 路径发现、版本读取、图层解析；设置持久化由 `cabbird.config` 负责。
- `world_probe.hpp`：通过 `cabbird.unity.il2cpp` 按名称/类型解析
  `AzurWorld`、`SceneService`、`MapService`、`ServerMap` 和完成状态枚举；
  不依赖游戏 RVA 或字段偏移。
- `chest_probe.hpp`：枚举已加载的 `WorldInteractObject`，按宝箱交互动作
  和坐标匹配子箱，并读取其独立 Map ID。
- `playable_probe.hpp`：调用游戏的 `PlayableUnitHelper`，直接读取玩法
  是否完成、是否已领取全部奖励；挑战、场景玩法、观景点、拍照点等主点位
  和宝箱子箱都使用这个接口。
- `plugin.cpp`：只读扫描状态机、UI、游戏玩法推断、APbetterMap 辅助推断、靠近确认、实时同步、诊断包、JSON/CSV 导出。
- `tools/test_index.py`：本地索引完整性检查（不进入发布包）
- `installer/Install.ps1`、`installer/Test-Install.ps1`：便携安装和自检
- `plugins/MapExplorationSync/`：插件源码、manifest、locale 和 assets
- `tools/build_apmap_index.py`：从 APbetterMap 素材生成索引
- `tools/package.ps1`：按 CabbirdPluginTemplate 生成 release ZIP 和 pluginmaster
- `plugins/MapExplorationSync/assets/apmap-points.tsv`：当前随包索引，16,433 行点位
  新芽山谷 198 个子箱、弗利斯 249 个、夏露露 3 个。

### 宝箱对象遍历

主点位直接用 APbetterMap 的 `worldmap_*.json:<Map ID>` 查询。子箱没有独立
静态 ID，所以插件通过 `WorldInteractManager.m_AllWorldInteracts` 枚举当前
已加载的宝箱交互对象，再用世界坐标与 APbetterMap 子箱坐标匹配。这样不需要
猜测 `EWorldObjectType` 枚举值，也不会把父挑战的状态冒充成子箱状态。

## 当前验证状态

- 索引：16,433 行，`source=CN-PC-3217420`；`tools/test_index.py` 通过
- 构建：Windows x64 / Visual Studio 2022 / Cabbird SDK 1.2.1；`cabbird-plugin validate` 通过
- i18n：Cabbird `check_plugin_i18n.ps1` 通过（164 个 key）
- 运行库：动态 MSVC CRT（/MD，Cabbird 手动映射要求）；需要 VC++ 2015-2022 x64 运行库
- 插件包：`plugin.dll`、`manifest.json`、`assets`、`locales`；release ZIP 根目录正确
- 安装器：`Install.ps1` / `Test-Install.ps1` 在本机实测通过
- 插件 ID：`io.github.yyyy52.map-exploration-sync`，`cabbird-plugin validate` 通过
- 新功能：点位明细、状态/类别/搜索筛选、逐点同步状态、版本兼容信息
- 实机启动：0.10.0 曾在 Cabbird 1.2.1 中加载为 active；0.11.0 已完成构建和校验，待下次启动游戏确认
- 交互验证：点位明细筛选、同步状态、路径输入和连接检测需要用户在游戏内最后确认

## 许可

插件代码按 AGPL-3.0-only 提供，见 `LICENSE`。项目骨架基于
`CabbirdPluginTemplate`（AGPL-3.0-only）；只读扫描思路和 SDK 用法参考了
Cabbird 的 `Collectibles` 插件。不包含 Cabbird 的自动传送或自动拾取逻辑。
