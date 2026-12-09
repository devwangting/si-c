# 项目文件面板模糊过滤设计

- 日期：2026-12-08
- 状态：已确认，待实现
- 影响范围：`src/app.h`、`src/app.c`、`src/render.c`、`tests/ui_smoke.c`、`README.md`
- 不改变 `.si-index` 的磁盘格式，不需要提升 `SI_CACHE_VERSION`

## 1. 为什么做

右上角 `PROJECT FILES` 面板目前直接按 `Project.files[]` 的顺序展示全部文件，
焦点在面板上时只能上下移动和回车打开。项目文件一多，找到目标文件需要反复翻页。

这里在文件列表上方增加一个过滤输入框：用户直接键入字符，列表立即按文件名做
模糊（子序列）匹配，只显示命中的文件。

## 2. 目标

1. 在 `PROJECT FILES` 面板内部、标题行与文件列表之间增加一行过滤输入框。
2. 焦点为 `FOCUS_PROJECT` 时，直接键入可打印字符就写入过滤输入框，每输入一个
   字符立即重建过滤结果。
3. 模糊匹配只针对文件名（basename，含扩展名），按子序列方式匹配。
   例如输入 `abc` 时，`axbnc.c` 命中。
4. ASCII 字母大小写不敏感；非 ASCII 字节按原样匹配。
5. 过滤结果保持项目原有文件顺序（`Project.files[]` 顺序），不按匹配质量排序。
6. 列表中高亮文件名里命中的字符，便于看出命中原因。
7. 标题显示过滤数量，例如 `PROJECT FILES (2/120)`；无过滤时保持
   `PROJECT FILES (120)`。
8. 所有现有文件操作（回车打开、鼠标单击/双击、滚轮、跳转后选中当前文件）
   仍在过滤后的列表上正确工作。

## 3. 非目标

- 不匹配目录路径，不做正则、通配符、编辑距离或拼音首字母。
- 不按匹配质量重排结果。
- 不改变面板高度、分割条比例或 `app_layout()` 的布局计算。
- 不改变索引器、`ProjectFile` / `Symbol` 字段或 `.si-index` 缓存格式。
- 不新增全局快捷键；不把过滤输入框做成独立模态对话框。
- 不支持输入框内左右移动光标或选中文本；只支持追加、退格和整体清空。

## 4. 用户已确认的行为

- 匹配范围：仅文件名。
- 输入方式：焦点在 `PROJECT FILES` 后直接输入，无需先按 `/` 或点击输入框。
- 结果顺序：保持项目原顺序。
- 匹配字符：高亮显示。

## 5. 交互与显示规格

### 5.1 布局

右上面板当前行结构：

```text
content_top - 1 : PROJECT FILES (N)  面板标题
content_top     : 文件列表第 0 行
...
right_top_h     : CALL FLOW 分割线
```

改为：

```text
content_top - 1 : PROJECT FILES (N 或 命中/总数)  面板标题
content_top     : 过滤输入框
content_top + 1 : 文件列表第 0 行
...
right_top_h     : CALL FLOW 分割线
```

- 文件列表可见行数从 `right_top_h` 改为 `SI_MAX(1, right_top_h - 1)`。
- `right_top_h >= 3`（布局已保证），所以过滤输入框始终有空间。
- `rw == 0`、最小化、最大化等不显示右上面板的分支不受影响，`app_layout()`
  不需要修改。

### 5.2 过滤算法

只取相对路径的最后一段：

```c
name = strrchr(rel, '/');
name = name ? name + 1 : rel;
```

子序列匹配（伪代码）：

```text
j = 0
for each byte c in filter:
    while j < len(name) and name[j] != c: j++
    if j == len(name): return no match
    j++
return match
```

- ASCII `A-Z` / `a-z` 比较前统一转小写；其它字节直接比较。
- 空过滤串匹配全部文件。
- 过滤串最长 127 字节（`char file_filter[128]`），达到上限后忽略后续输入。
- 每次重建复杂度为 `O(file_count * name_length)`；项目文件上限 20000，
  每次按键重建一次，与现有全量重绘同一量级，不需要增量优化。

### 5.3 状态与映射

`App` 新增：

```c
char file_filter[128];
int file_filter_len;
int *file_view;              /* 过滤后保留的 project.files 下标 */
size_t file_view_count;
size_t file_view_cap;
```

不变量：

- `file_view` 始终按 `project.files[]` 原顺序保存当前过滤命中的文件下标。
- `file_view` 只在过滤文本变化、项目加载/重建时重建。
- `file_sel` **继续表示项目文件下标**（保持现有语义），不是过滤视图下标。
- `file_scroll` 表示过滤视图中的首行偏移，范围 `0 .. max(0, view_count-1)`。
- 过滤结果为空时 `file_view_count == 0` 且 `file_scroll = 0`；`file_sel` 保留
  原值，便于清空过滤后恢复附近位置，但回车和鼠标都不会打开文件。

这样 `app_open_file_index()` 里的 `a->file_sel = fi;`、CALL FLOW / 符号跳转、
状态保存等现有代码含义不变；只需在 `file_selection_fix()` 中把
“项目下标”换算成“过滤视图位置”。

### 5.4 按键

`app_handle_file_key()` 增加：

| 按键 | 行为 |
| --- | --- |
| `KEY_CHAR` | 追加 `ev->text` 到 `file_filter`，重建视图；保留当前选择（若仍在结果中），否则选最近的命中项 |
| `KEY_BACKSPACE` | 用 `utf8_prev()` 删除最后一个字符，重建视图 |
| `KEY_UP` / `KEY_DOWN` | 在过滤视图中移动一项 |
| `KEY_PGUP` / `KEY_PGDN` | 在过滤视图中移动 `list_rows - 1` 项 |
| `KEY_HOME` / `KEY_END` | 过滤视图第一项 / 最后一项 |
| `KEY_ENTER` | 打开当前 `file_sel`；无命中时提示 `No matching files` |
| `KEY_ESC` | 见下 |

`Esc` 目前在 `app_handle_key()` 的全局分支里直接回到编辑器，早于
`app_handle_file_key()`。因此要在全局 `KEY_ESC` 分支最前面加：

```text
if focus == FOCUS_PROJECT && file_filter_len > 0:
    clear filter, rebuild, status "File filter cleared"
    return
```

清空后再按 `Esc` 才回到编辑器（与现有行为一致）。

`focus_project()` 的状态提示改为包含直接输入过滤的说明，例如：
`Project files: type to filter, Up/Down select, Enter opens`。

### 5.5 鼠标

`app_handle_mouse()` 右上面板的行映射改为：

- `row == 0`：点击过滤输入框，`focus = FOCUS_PROJECT`，提示可直接输入。
- `1 <= row < right_top_h`：
  - 视图行 `vr = file_scroll + row - 1`
  - `vr < file_view_count` 时，`idx = file_view[vr]`
  - 单击选中、同一行第二次单击打开，逻辑与现在一致。
- `row > right_top_h`：CALL FLOW，逻辑不变。
- 滚轮：`file_sel += delta` 后调用 `file_selection_fix()`；
  由 `file_selection_fix()` 负责在过滤视图中换算位置。

### 5.6 渲染

`render.c`：

- 新增 `draw_file_filter(App *a, Str *out)` 绘制第 0 行：
  - 背景：面板色；焦点为 `FOCUS_PROJECT` 时用 `panel_alt` 或活动色。
  - 文本：` Filter: ` + `a->file_filter`；聚焦时在末尾画一个光标块。
  - 输入为空时显示灰色提示 `type to filter`。
  - 行尾填充空格到 `a->rw`。
- `draw_file_row()` 的 `row` 参数改为过滤视图行（从 0 开始），通过
  `a->file_view[a->file_scroll + row]` 取项目下标；越界时画空白。
- 选中判定仍为 `focus == FOCUS_PROJECT && idx == file_sel`。
- 标题按过滤状态生成 `PROJECT FILES (%lu/%lu)` 或 `PROJECT FILES (%lu)`。
- 命中高亮：
  - 显示文本仍为 `path_shorten()` 后的相对路径。
  - 用 `strrchr(shortpath, '/')` 找到显示文本中的文件名起点；没有 `/` 时从
    行首开始。
  - 对该起点之后的文件名部分计算子序列命中位置（按 UTF-8 码点序号），用
    `sgr_find_highlight_bg()` / `sgr_find_highlight_fg()` 高亮命中的码点，
    其余字符恢复行背景/前景色。
  - 由于 `path_shorten()` 保留路径尾部，文件名通常完整可见；若文件名本身
    被截断，只高亮仍可见且能匹配的部分。
- 过滤结果为空时，列表区域保持空白；键入时状态栏提示
  `No files match "..."`。

### 5.7 生命周期

- 项目加载完成（启动加载、`app_reload_project()` / F5、切换项目）后：
  - 清空 `file_filter` / `file_filter_len`；
  - 重建 `file_view`；
  - 再执行现有的 `file_selection_fix()`。
- `app_open_file_index()` 不重建视图，只在末尾维持现有 `file_sel = fi`；
  下一次 `file_selection_fix()` 会把不在过滤结果中的当前文件落到最近命中项。
- `file_view` 用 `realloc` 扩容，容量随项目文件数增长；`ui_run()` 退出清理时
  `free(a.file_view)`。
- 空项目 / 空过滤结果时 `file_view_count == 0`，列表不绘制文件行，回车给出提示。

## 6. 实现要点（函数）

`src/app.h`：

```c
/* App 字段 */
char file_filter[128];
int file_filter_len;
int *file_view;
size_t file_view_count;
size_t file_view_cap;
```

`src/app.c`：

- `static bool file_name_matches(const char *name, const char *filter)`
- `static void app_file_filter_rebuild(App *a)`：重算 `file_view`，并修正
  `file_sel` / `file_scroll`。
- `static void app_file_filter_clear(App *a)`：清空输入并重建。
- `static void app_file_filter_append(App *a, const char *text, int len)`
- `static void app_file_filter_backspace(App *a)`
- 修改 `file_selection_fix()`、`app_handle_file_key()`、`focus_project()`、
  全局 `KEY_ESC` 分支、`app_handle_mouse()` 的文件行/滚轮映射。
- 在项目加载完成处调用清空 + 重建。
- 退出清理处增加 `free(a.file_view)`。

`src/render.c`：

- `draw_file_filter()`
- `draw_file_row()` 改为通过 `file_view` 映射并支持命中高亮。
- 一个只在本文件使用的、按码点绘制高亮的辅助函数。
- `draw_content()` 中第 0 行改为输入框，文件行从第 1 行开始。
- `draw_header()` 标题显示过滤计数。

## 7. 测试

`tests/ui_smoke.c` 增加用例（使用 `tests/fixtures/demo` 的
`main.c`、`util.c`、`util.h`）：

1. `F7` 聚焦后输入 `mn`：`file_view_count == 1`，
   `file_view[0]` 为 `main.c`，`file_sel` 指向 `main.c`。
2. 输入大写 `M`：大小写不敏感，仍命中 `main.c`。
3. 输入 `uc`：只命中 `util.c`。
4. `Backspace` 后变为 `u`：命中 `util.c` 和 `util.h`，共 2 项。
5. `Esc` 第一次清空过滤且焦点仍在 `FOCUS_PROJECT`；第二次回编辑器。
6. `Enter` 在过滤结果上打开对应文件（检查 `app_active_file_index()`）。
7. 输入不存在的 `zzz`：`file_view_count == 0`，`Enter` 不打开文件并给出提示。
8. 鼠标点击输入框（`row == 0`）聚焦 `FOCUS_PROJECT`；
   点击过滤后的文件行选中正确文件。
9. 过滤为空时 `file_view_count == project.file_count`。

验收命令：

```sh
make test
```

## 8. 文档

更新 `README.md`：

- `F7` / PROJECT FILES 的说明改为“聚焦后直接输入过滤，子序列匹配文件名”。
- 键盘快捷键表增加 `Backspace` / `Esc` 在过滤输入框中的行为。

不修改 `main.c` 的 `usage()`（没有新增命令行选项）和帮助浮层键位表
（没有新增全局快捷键）。

## 9. 风险与边界

- `file_sel` 与过滤视图是两套下标：所有新增代码必须通过 `file_view` 换算，
  不能把过滤视图下标直接当作项目文件下标。
- 过滤文本变化但当前文件不再命中时，选择会落到最近的命中项；这是预期行为，
  不弹窗提示。
- `path_shorten()` 截断文件名时可能无法高亮全部命中字符，但文件仍按原过滤
  结果展示，不影响可用性。
- 每次按键全量重建视图，在 20000 文件上限下可接受；不做增量缓存，避免状态
  复杂度。
