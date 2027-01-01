# CS2-cfg-sync

Windows C++17 单文件工具，用于将 Steam 大号的 Counter-Strike 2 配置（`730` 目录下的 `local`、`remote`、`remotecache.vdf`）**单向同步**至小号，内置备份、失败回滚与 Steam 云存档只读检测。

\*\*说明\*\*：本项目部分代码与文档由 AI 辅助生成

## 核心特性

* **多种账号 ID 解析**：支持 SteamID（`STEAM_0:1:...`）、SteamID3（`[U:1:...]`）、SteamID64、Profile 链接，以及通过 WinHTTP 在线解析自定义主页 URL（`steamcommunity.com/id/...`）。

* **同步范围**：`<Steam>\userdata\<ID>\730` 下的 `local`（含 `cfg`）、`remote` 与 `remotecache.vdf`。

* **双模式同步**：

  * **严格镜像（默认）**：先将小号现有 `730` 目录改名移入备份目录（零拷贝），再复制源数据；若复制中途出错会自动回滚。

  * **合并模式（`--merge`）**：先复制备份小号 `730` 目录，再覆盖同名文件，保留小号独有文件。

* **Steam 云存档只读检测**：自动读取目标小号的 `sharedconfig.vdf`（`apps/730/cloudenabled`）、`localconfig.vdf` 与 `remotecache.vdf` 判断是否开启云同步，不修改任何 Steam 配置文件。检测到开启时需在 10 秒内输入 `y` 确认，否则自动取消。

* **默认大号持久化**：优先读写 `%LOCALAPPDATA%\CS2CfgSync\main_id`，失败时回退到程序同目录 `main_id`。

* **安全预览**：支持 `--dry-run` 仅统计文件数并打印备份路径，不修改磁盘。

## 编译（Windows）

需要支持 C++17 的编译器，并链接 `winhttp` 与 `advapi32`（MSVC 下源码已通过 `#pragma comment(lib, ...)` 自动链接）。

* **MSVC（x64 Native Tools Command Prompt）**

  ```
  cl /std:c++17 /utf-8 /EHsc /O2 main.cpp /Fe:CS2CfgSync.exe
  
  ```

* **MinGW-w64**

  ```
  g++ -std=c++17 -O2 -o CS2CfgSync.exe main.cpp -lwinhttp -ladvapi32
  
  ```

## 使用方法

### 交互模式

直接运行 `CS2CfgSync.exe`（或双击），按提示输入源大号与目标小号，确认后执行同步。

### 命令行模式（无交互、不暂停）

```
CS2CfgSync.exe --src <源ID或链接> --dst <目标ID或链接> [选项]

```

| 参数 | 说明 | 
| ----- | ----- | 
| `--src <ID>` | 源大号（必须与 `--dst` 同时提供） | 
| `--dst <ID>` | 目标小号（支持与 `--src` 相同的 ID/链接格式） | 
| `--merge` | 合并模式：保留小号独有文件，仅覆盖同名文件 | 
| `--dry-run` | 试运行：仅统计并打印操作预览，不修改任何文件 | 
| `--ignore-cloud` | 跳过 Steam 云存档开启检测 | 
| `--help`, `-h` | 显示帮助信息 | 

### 示例

```
:: 预览严格镜像同步（不改动文件）
CS2CfgSync.exe --src 76561198000000000 --dst 123456789 --dry-run

:: 合并同步并跳过云存档提示
CS2CfgSync.exe --src 76561198000000000 --dst https://steamcommunity.com/id/example --merge --ignore-cloud

```

## 备份与回滚

* 每次实际同步前，若目标小号已有 `730` 目录，会先备份到：

  ```
  <Steam>\userdata\<小号SteamID3>\730_backup_YYYYMMDD_HHMMSS
  
  ```

* **严格镜像模式**若在创建目标目录或复制过程中失败，工具会自动将备份目录还原回 `730`。

* **合并模式**若复制失败，可通过备份目录手动还原。

* 确认同步后的配置无误，可自行删除 `730_backup_*` 目录。

## Steam 云存档提示说明

检测到目标小号开启 Steam 云存档时，云同步可能会在启动游戏后覆盖刚同步的本地配置。建议先在 Steam 中关闭对应小号的云存档：

> 库 → 右键 **Counter-Strike 2** → 属性 → 通用 → 取消勾选「将游戏存档保存在 Steam 云中」

## 常见问题

* **提示找不到小号目录**：目标小号需先在本机登录 Steam 并启动过一次 CS2，才会生成 `userdata\<ID>\730` 目录。

* **无法移入备份 / 复制失败**：请确认 CS2 未在运行（文件未被占用），且目标文件不是只读状态。

* **自定义主页 URL 解析失败**：请确认当前网络可访问 `steamcommunity.com`，或改用 SteamID64 / `[U:1:...]` / Profile 数字链接进行离线解析。
