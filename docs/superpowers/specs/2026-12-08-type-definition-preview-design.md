# 类型定义完整预览设计

- 日期：2026-12-08
- 状态：已确认，待实现
- 影响范围：`src/app.c`、`tests/ui_smoke.c`、`README.md`
- 不改变 `.si-index` 的磁盘格式，不需要提升 `SI_CACHE_VERSION`

## 1. 为什么做

在编辑器里把光标移到某个类型（`struct` / `union` / `enum` / `class` /
`typedef`）上时，下方 SYMBOL INFO / CODE 面板只显示 3 行左右的源码。这来自
`app_update_info()` 里“非函数一律 `s->line + 2`”的规则。类型定义通常比函数
短，但经常有多个成员，3 行往往只看到声明开头，看不到成员和结尾。

面板本身已经按窗口高度绘制，也支持滚动；真正的问题只是显示范围被固定成了
3 行。这里要把类型定义的显示范围改成完整定义，由面板高度决定一次能看到多少
行，剩余部分继续用现有滚动机制查看。

## 2. 目标

1. 选中聚合类型（`SYM_STRUCT`、`SYM_UNION`、`SYM_ENUM`、`SYM_CLASS`）时，
   从类型声明所在行显示到 `Symbol.end_line`（通常是 `}` 所在行）。
2. 选中 `SYM_TYPEDEF`（含 `using Alias = ...;`）时，从该 typedef / using
   语句的起始行显示到 `Symbol.end_line`（通常是 `;` 所在行），而不是只显示
   别名所在的那一行。
3. 面板能显示多少行就显示多少行：超出当前面板高度的部分不强行塞入，但仍然
   计入可滚动范围，可用方向键、`PgUp` / `PgDn`、`Home` / `End` 和滚轮查看。
4. 符号名所在行继续高亮，不受显示起点前移影响。
5. 函数、全局变量、局部变量、宏、结构体成员等非类型符号维持现有短预览行为。

## 3. 非目标

- 不改变面板高度，不自动放大底部窗口。
- 不修改索引器、不新增 `Symbol` 字段、不改变 `.si-index` 缓存格式。
- 不改变滚动步长、按键绑定或鼠标行为。
- 不为类型定义做语法高亮之外的格式化或折叠。

## 4. 用户已确认的行为

- 类型定义按完整范围展示；超出面板的部分可滚动，而不是只填满一屏。
- `typedef` 要回溯到 `typedef` / `using` 起始行，包含被 typedef 的聚合体。
- 面板仍然根据当前窗口能显示的行数裁剪，窗口大小不因选中类型而变化。

## 5. 交互与显示规格

### 5.1 类型符号的显示范围

```text
start = type_preview_start(info_buffer, symbol)
end   = max(start, symbol.end_line)
```

- `info_code_start = start`
- `info_def_end = end`
- `info_def_line = symbol.line`（保持高亮符号名所在行）

可见代码行数仍由 `render.c:draw_info()` 决定：`row` 从 2 开始绘制，
所以一次可见 `bottom_h - 2` 行。`draw_info()` 不改，超过面板高度的行自然被裁掉。

### 5.2 起始行推导

新增 `app.c` 静态函数：

```c
static int type_preview_start(Buffer *ib, const Symbol *s)
```

- `SYM_STRUCT` / `SYM_UNION` / `SYM_ENUM` / `SYM_CLASS`：
  - 返回 `s->line`。解析器记录的就是带类型名的声明行。
- `SYM_TYPEDEF`：
  - 观察 `s->signature` 的第一个单词：
    - 若是 `typedef`，向上找行首（去掉前导空格/Tab 后）为 `typedef` 的行；
    - 若是 `using`，向上找行首为 `using` 的行。
  - 从 `s->line` 开始向上扫描，找到即返回；扫描到第 1 行仍未找到时退回
    `s->line`。
  - 只向上扫描，不跨文件、不做 token 化、不展开宏。
- 其他 kind：返回 `s->line`。

### 5.3 调用时机

`app_update_info()` 在确定选中符号并加载 `info_buffer` 之后调用
`type_preview_start()`，确保跨文件 typedef 扫描的是定义文件的内容。当前文件
未保存的编辑以活动缓冲区为准（与现有预览一致）。

## 6. 边界与错误处理

- `end_line < line`：取 `start` 作为终点，至少显示 1 行。
- 找不到 `typedef` / `using` 起始行：退回别名行 `s->line`，不报错。
- 类型定义在别的文件：扫描 `a->info_buffer`，找不到时同样退回 `s->line`。
- 空定义、单行定义（前置声明、单行 typedef）：范围就是 1 行，行为正常。
- 面板高度不足 2 行：沿用现有 `SI_MAX(1, bottom_h - 2)` 的滚动上限逻辑，
  不新增除零或负数问题。

## 7. 测试

在 `tests/ui_smoke.c` 增加/调整断言：

1. 多行聚合类型：
   - 选中 `Thing`（`tests/fixtures/demo/main.c` 的 `class Thing`）时，
     `info_code_start == 118` 且 `info_def_end == 131`（以 fixture 实际行号为准），
     显示范围明显大于 3 行。
2. 匿名/普通 typedef 回溯：
   - 选中 `CompletionAnon` 时，`info_code_start` 回到 `typedef struct {`
     所在行，`info_def_end` 到 `} CompletionAnon;` 行。
3. 面板高度裁剪：
   - 固定 `force_rows` / `force_cols` 后调用 `app_layout()`，选中长类型，
     按 `KEY_END` 让 CODE 面板滚到底，断言 `info_scroll` 等于
     `info_def_end - info_code_start + 1 - SI_MAX(1, bottom_h - 2)`。
4. 回归：函数、全局变量、局部变量的预览范围不变；现有 `ui_smoke` 用例继续通过。

验证命令：

```sh
make clean && make -j
make test
```

## 8. 文档

更新 `README.md` 的 “Symbol info / CODE panel” 和限制说明：

- 类型定义显示完整声明范围，不受 3 行限制；
- 超出面板的部分继续用 `PgUp` / `PgDn` / 滚轮滚动。
