# 多定义候选项的 CODE 面板列表设计

- 日期：2026-12-08
- 状态：已实现
- 影响范围：`src/app.h`、`src/app.c`、`src/render.c`、`tests/ui_smoke.c`、`README.md`
- 不改变 `.si-index` 的磁盘格式，不需要提升 `SI_CACHE_VERSION`

## 1. 为什么做

光标移到同名符号上时，`app_update_info()` / `app_show_context()` 会通过
`app_chooser_open()` 打开一个居中的 `SELECT DEFINITION` 模态窗口。该窗口：

- 由 `render.c:draw_chooser()` 覆盖绘制在编辑器和编译窗口之上；
- 在 `app_handle_key()` 里先于编辑器按键处理，导致用户无法继续浏览或编辑代码；
- 同样先于 `app_compile_handle_key()` 处理按键，编译窗口打开时会被它抢走
  `Up` / `Down` / `PgUp` / `PgDn` / `Enter` / `Esc`。

本次把“多定义选择”改成编辑器正下方 SYMBOL INFO / CODE 面板里的非模态列表，
并让当前候选的代码预览和 CALL FLOW 跟随选择。编辑器、编译窗口和面板切换都不
再被这个选择流程打断。

## 2. 目标

1. 光标所在的标识符有多个定义候选时，不再打开居中模态窗口。
2. 候选列表显示在编辑器正下方的 SYMBOL INFO / CODE 面板中。
3. 列表打开期间，编辑器仍可正常输入、移动光标和浏览。
4. 编译窗口仍保持最高按键优先级；列表不拦截编译窗口的浏览/关闭按键。
5. 用户可以用 `Tab` 从编辑器进入列表，或用鼠标单击列表项。
6. `Up` / `Down` 等按键切换候选时，CODE 预览和右侧 CALL FLOW 同步更新。
7. `Enter` 只确认当前预览，不跳转编辑器。
8. `F12` 现有行为保持不变。

## 3. 非目标

- 不新增底部面板，不改变五面板布局和分割比例。
- 不改变 `app_pick_symbol()` 的候选排序规则。
- 不改变索引器、`Symbol` 字段或 `.si-index` 缓存格式。
- 不把候选列表改到右侧 CALL FLOW；`F12` 仍使用右侧 `DEFINITIONS` 视图。
- 不做自动跳转、多选、过滤输入或候选预览缓存。
- 不改变编译窗口自身的按键和滚动逻辑。

## 4. 用户已确认的行为

- 复用编辑器正下方的 SYMBOL INFO / CODE 面板。
- 面板上半部是候选列表，下半部实时显示当前候选的代码预览。
- 只有列表存在时，编辑器里的 `Tab` 才改为进入列表；没有列表时 `Tab` 仍插入
  制表符。
- 列表选中后 `Enter` 只预览，不跳转；跳转仍由双击或 `F12` 完成。
- 光标移到另一个符号时列表自动更新；按 `Esc` 关闭列表。
- 切换候选时右侧 CALL FLOW 跟随当前候选。

## 5. 状态与数据流

### 5.1 `App` 状态

删除模态选择器字段：

```c
bool chooser_active;
ChooserItem *chooser_items;
size_t chooser_count;
char chooser_word[128];
int chooser_sel;
int chooser_scroll;
```

新增非模态候选列表字段（`src/app.h`）：

```c
bool defs_active;
int *defs_items;          /* Project.syms 索引数组 */
size_t defs_count;
char defs_word[128];      /* 触发列表的标识符 */
int defs_sel;
int defs_scroll;
```

不保存预先截取的代码片段。当前候选的代码预览继续使用现有 `info_*` 字段和
`info_buffer`，CALL FLOW 继续使用现有 `context_sym` / `view`。

### 5.2 打开与选择

`app_pick_symbol()` 保持不变：多个同级候选时返回 `-1` 并填充 `choice`。

新增 `src/app.c` 内部函数：

- `app_defs_open(App *a, const IntList *defs, const char *word)`
  - 如果当前列表的 `defs_word`、候选数量和候选索引完全相同，保留
    `defs_sel` / `defs_scroll`；
  - 否则释放旧数组，复制新候选，`defs_sel = 0`、`defs_scroll = 0`；
  - 设置 `defs_active = true` 和状态栏提示；不递归调用 `app_update_info()`。
- `app_defs_close(App *a)`
  - 释放 `defs_items`，清空 `defs_active` / `defs_count` / `defs_word`；
  - 清除 `pending_info_sym` / `pending_info_word`；
  - 不主动清空当前 CODE 预览和 CALL FLOW。
- `app_defs_select(App *a)`
  - 取 `defs_items[defs_sel]`；
  - 设置 `pending_info_sym` / `pending_info_word`；
  - 重置 `info_line = -1`、`info_word[0] = '\0'`，调用 `app_update_info()`
    刷新 CODE 预览；
  - 调用 `app_show_context_for()` 刷新 CALL FLOW，并设置 `context_sym`。
- `app_defs_fix(App *a)`
  - 把 `defs_sel` 限制在合法范围，并调整 `defs_scroll` 保证选中项可见。
- `app_defs_list_rows(App *a)`（在 `app.h` 声明，`render.c` 共用）
  - `defs_count == 0` 或 `bottom_h <= 0` 时返回 0；
  - 否则返回 `min(defs_count, max(1, bottom_h / 2))`。

### 5.3 调用链调整

`app_update_info()`：

- 如果当前词与 `defs_word` 不同，先关闭旧列表。
- 如果光标没有词、解析为局部变量、单个定义或未知符号，关闭候选列表。
- 如果 `choice.count > 1`：
  - 被补全抑制时保持现有行为，直接取 `choice.items[0]`，不打开列表；
  - 否则调用 `app_defs_open()`，并让
    `best = defs_items[defs_sel]`，继续执行后面的预览逻辑。
- 如果命中了 `pending_info_sym`，沿用现有逻辑，不重新打开列表。

`app_show_context()`：

- 与 `app_update_info()` 相同的多候选处理：打开/保留列表，并以
  `defs_items[defs_sel]` 作为 CALL FLOW 的根节点。
- 单个定义、局部变量和未知符号继续走现有路径。

### 5.4 生命周期

- 光标仍在同一个标识符上：列表保留；候选集合不变时保留选中项。
- 光标移到另一个多定义符号：替换列表，选中项回到第一项。
- 光标移到单个定义、局部变量、未知符号或空白处：关闭列表。
- 用户按 `Esc`、切换/打开文件、切换缓冲区、重载/打开项目：关闭列表。
- 关闭列表后清除 `pending_info_sym` / `pending_info_word`，避免之后同一标识符
  无法重新打开列表。
- `Esc` 关闭列表时不重置 `info_line` / `info_word`，因此同一行同一标识符紧接
  着的自动刷新会命中 `app_update_info()` 的早退，不会立刻重新打开列表；光标
  行或标识符变化后再按上述规则重新计算。
- 补全抑制逻辑保持不变：补全刚接受同名候选时直接选第一个，不弹列表。
- 删除 `app_handle_key()`、`app_sync_callflow()`、`completion_context()` 中的
  `chooser_active` 判断。
- `app_handle_key()` 顶部对 `compile_active` 的处理保持第一优先级；列表存在
  也不会先于编译窗口处理按键。

## 6. 渲染与交互

### 6.1 CODE 面板布局

列表激活时，`render.c:draw_content()` 中 CODE 面板标题改为：

```text
↕ DEFINITIONS  usage (3)
```

否则保持现有的：

```text
↕ CODE  usage  main.c:42
```

`draw_info()` 在列表激活时按行拆分：

```text
行 0 .. list_rows-1   候选列表（每项一行：> file.rel:line  signature）
行 list_rows          当前候选的 KIND / 符号名（复用 draw_info_header）
行 list_rows+1        DEFINED 定义位置（复用 draw_info_header）
行 list_rows+2 ...    当前候选的源码预览（复用现有 info_* / info_scroll）
```

- `list_rows = app_defs_list_rows(a)`。
- 当前选中项使用 `accent_bg + selection_fg` 高亮，左侧显示 `>`；其余项使用
  普通前景色。
- 列表行过长时按面板宽度截断，不换行。
- 超过 `list_rows` 的候选通过 `defs_scroll` 滚动。
- 预览区沿用现有代码绘制：行号、定义行高亮、`info_scroll` 滚动范围都不变。
- 切换候选时 `info_scroll = 0`。
- 面板高度不足以显示预览头两行时，剩余行留空，不越界。

### 6.2 键盘

- 编辑器焦点下：
  - 列表存在时按 `Tab`：焦点移到 `FOCUS_INFO`，不插入制表符；
  - 列表不存在时按 `Tab`：保持现有 `editor_tab()` 行为；
  - 补全弹窗激活时：`Tab` 仍优先交给补全。
- 列表获得焦点后：
  - `Up` / `Down`：切换候选，调用 `app_defs_select()`；
  - `PgUp` / `PgDn`：按可见行数翻页；
  - `Home` / `End`：第一项 / 最后一项；
  - `Enter`：只调用 `app_defs_select()` 确认预览，不改变编辑器光标和文件；
  - `Esc`：关闭列表，回到编辑器；
  - `Ctrl+F4`：回到编辑器但保留列表；
  - `Tab` / `Shift+Tab`：沿用现有面板循环。
- 编辑器焦点下按 `Esc`：列表存在时只关闭列表，并清除
  `pending_info_sym` / `pending_info_word`，不改变光标和缓冲区。
- `F12` 保持现有行为：在右侧 CALL FLOW 显示 `DEFINITIONS` 并聚焦该面板。

### 6.3 鼠标

- 单击列表项：选中该项并刷新 CODE 预览和 CALL FLOW。
- 双击列表项或预览区：沿用现有 CODE 面板双击行为，跳转到当前预览的定义。
- 滚轮位于列表区域：切换候选（`64` / `65` 对应上/下一项）。
- 滚轮位于预览区域：滚动源码，沿用现有 `info_scroll`。
- 点击预览区本身仍然只把焦点移到 CODE 面板，不跳转。

### 6.4 提示与状态

- 列表刚打开时状态栏提示：
  `3 definitions of 'usage' - Tab to inspect, Esc closes`。
- 列表获得焦点时，提示行显示：
  `DEFINITIONS  Up/Down preview  Enter preview  Esc close`。
- 编译窗口仍然最先处理按键并覆盖绘制；列表在下方更新，不影响编译输出的浏览、
  滚动和关闭。
- 列表在 `draw_info()` 中直接绘制，不再使用居中的 `draw_window_frame()`。

### 6.5 删除旧弹窗

- 删除 `render.c:draw_chooser()` 及 `app_render()` 中的绘制入口。
- 删除 `app.c` 的 `app_chooser_*`、`symbol_code_snippet()` 和
  `ChooserItem` 类型。
- 删除 `render.c` 中 `chooser_active` 对面板选择器、光标显示的遮挡判断。
- 删除 App 初始化和退出时的候选片段释放代码。

## 7. 边界与错误处理

- `bottom_h <= 1`：不绘制列表和预览，不越界；候选状态仍可保留。
- 候选数量很大：列表只绘制 `app_defs_list_rows()` 行，其余通过滚动查看。
- 定义在外部未索引文件：沿用现有 `app_active_file_index() == -1` 路径，
  候选仍来自项目符号表。
- 关系表未构建：列表和 CODE 预览仍工作，CALL FLOW 继续显示
  `RELATION INDEX NOT BUILT`。
- 预览文件读取失败：沿用现有 `info_buffer == NULL` 的降级路径。
- 编译窗口打开：`app_compile_handle_key()` 先处理按键；列表的
  `defs_sel` 不因编译按键变化。
- 光标移动到空白处：关闭列表，恢复普通 CODE 面板。

## 8. 测试

在 `tests/ui_smoke.c` 调整/新增断言：

1. 当前文件优先：
   - 原 `!a.chooser_active` 改为 `!a.defs_active`。
2. 跨文件多定义：
   - 断言 `a.defs_active && a.defs_count >= 2`；
   - 断言选中第一项时 `info_def_file` 和 `context_sym` 已设置；
   - 设置 `a.focus = FOCUS_INFO`，按 `Down`，断言 `defs_sel` 变化、
     `pending_info_sym == defs_items[defs_sel]`、`context_sym == defs_items[defs_sel]`；
   - 按 `Enter`，断言编辑器文件、光标行没有变化；
   - 按 `Esc`，断言 `!defs_active` 且焦点回到编辑器。
3. Tab 进入列表：
   - 在多定义符号上让列表激活，记录活动缓冲区长度；
   - 编辑器焦点下按 `Tab`，断言焦点变为 `FOCUS_INFO` 且缓冲区长度不变；
   - 再按 `Down` 验证列表选择变化。
4. 补全抑制：
   - 原 `!a.chooser_active` 改为 `!a.defs_active`；
   - `F12` 断言改为 `a.focus == FOCUS_CONTEXT && a.view.count >= 2`，不再容忍
     `chooser_active`。
5. 编译窗口优先级：
   - 列表激活时设置 `compile_active = true` 并调用 `app_render()`；
   - 按 `Esc`，断言 `compile_active` 被关闭而 `defs_active` 仍为真。
6. 渲染覆盖：
   - 列表激活时调用 `app_render()`，覆盖 `draw_info()` 的列表和预览绘制。
7. 清理：
   - 删除测试末尾对 `chooser_items` 的释放，改为 `free(a.defs_items)`。

验证命令：

```sh
make clean && make -j
make test
```

## 9. 文档

更新 `README.md`：

- CALL FLOW 说明中删掉“same-named functions trigger a `SELECT DEFINITION`
  chooser”，改为在 CODE 面板显示候选列表。
- “Symbol info / CODE panel” 增加多定义列表、`Tab` 聚焦、`Up` / `Down`
  预览、`Enter` 只预览、双击跳转、`Esc` 关闭的说明。
- 键盘表补充“列表存在时编辑器 `Tab` 进入列表”的特例。
- 限制说明补充候选列表随光标移动更新，不跳转编辑器。
