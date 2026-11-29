# AGENTS.md

给接手这个仓库的会话的入口。**改界面之前按顺序读下面三份文档**，不要重新推导一遍我们已经定下来的东西：

1. [README.md](README.md) — 构建、运行、目录结构、按键表。
2. [docs/ui-design.md](docs/ui-design.md) — **设计取舍**：每条界面规则背后的理由、试过又放弃的方案、决策记录。新会话最常缺的就是这一份。
3. [docs/ui-style.md](docs/ui-style.md) — 画法：焦点模型、底部按钮条、对话框、抽屉的像素与代码位置。

按键路径（菜单层和运行时两套翻译层，以及这块反复坏掉的原因）见 [docs/input.md](docs/input.md)。

## 约定

- 源码注释写英文，文档和提交信息里的说明写中文/英文均可；提交信息要写"为什么"，不只是"改了什么"。
- 代码是 **80 列**风格。`.clang-format` 里写的是 `ColumnLimit: 120`，跑 `clang-format -i` 会把整份文件重排，
  所以只手工对齐，不要整体格式化。
- CI 打开 `MRG_WARNINGS_AS_ERRORS=ON`，本地复现要用同一组参数：
  `-DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DMRG_ENABLE_SMOKE_TESTS=ON -DMRG_WARNINGS_AS_ERRORS=ON`。
- 子模块必须先 `git submodule update --init --recursive`，否则 CMake 报 "SDL2 submodules are missing"。
- `tests/UiRenderingTest.cpp` 的像素断言**只在 1280x720 画布下执行**，别的画布整段跳过。改了行高、焦点环位置，
  要同步改测试里采样的坐标，并用默认画布复现；1024x768 的 build 看不到这类失败。
- 界面改动的验证流程：本地 ctest → smoke（`--smoke-test-home` 等，需要 `HOME=/tmp/smokehome` 之类的干净目录）
  → 看 `--smoke-test-*` 导出的 BMP 截图 → 再开 PR。
- 界面样式只改三处共享原语：`src/ui/Primitives.cpp`、`src/ui/Row.cpp`、`src/ui/Dialog.cpp`。
  不要在单个屏幕里手搓一份"差不多"的行或对话框。
