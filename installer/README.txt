Map Exploration Sync - Windows x64 安装说明

1. 解压整个目录。
2. 右键 PowerShell，运行：
   powershell -ExecutionPolicy Bypass -File .\Install.ps1
   如果找不到 Cabbird：
   powershell -ExecutionPolicy Bypass -File .\Install.ps1 -CabbirdRoot "E:\path\to\Cabbird"
   已知 APbetterMap 路径时：
   powershell -ExecutionPolicy Bypass -File .\Install.ps1 -APbetterMapPath "E:\path\to\APbetterMap"
3. 运行自检：
   powershell -ExecutionPolicy Bypass -File .\Test-Install.ps1
4. 启动游戏和 APbetterMap，在 APbetterMap 开启手机同步和对应图层，
   在 Cabbird 插件窗口点“重新检测连接”，再进入大地图野外扫描。

插件只读取游戏状态，不传送、不拾取、不修改游戏数据；实时同步通过
APbetterMap 自带的 localhost API 完成。
