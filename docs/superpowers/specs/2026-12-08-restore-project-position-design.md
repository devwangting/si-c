# 按项目恢复打开文件与光标设计

- 日期：2026-12-08
- 状态：已确认，待实现
- 影响范围：`src/si.h`、`src/util.c`、`src/app.h`、`src/app.c`、`tests/test_core.c`、`tests/ui_smoke.c`、`README.md`、`AGENTS.md`
- 不改变 `.si-index` 的磁盘格式，不需要提升 `SI_CACHE_VERSION`

## 1. 为什么做

当前退出时 `app_save_state()` 只把“最后一个项目”的 `root=` / `file=` / `cursor=`
写入 `~/.si-c-state`；下次启动 `ui_run()` 只读取 `recent=` 历史，没有恢复
`file=` / `cursor=`。从最近项目列表或 `Ctrl+O` 打开项目时，`app_change_project()`
固定打开 `main.c` 或第一个文件，并且立刻保存状态，会覆盖上一个项目的退出位置。

结果就是：无论退出前在看哪个文件、哪一行，下次打开项目都回到 `main.c` 开头。
`README.md` 的 Known limitations 也明确记录了这一限制。

## 2. 目标

1. 每个项目分别记忆最近一次退出或离开时的活动文件和光标位置。
2. 下次打开同一个项目时，自动打开该项目记忆的文件，并把光标恢复到记忆位置。
3. 以下入口都按同一规则恢复：
   - `./si <目录>` 显式打开项目；
   - `./si` 后从最近项目列表选择项目；
   - `Ctrl+O` / 项目路径输入框切换到已有项目。
4. 若命令行显式指定文件，该文件决定打开哪个文件：
   - 显式文件与该项目记忆文件相同：恢复记忆的光标；
   - 显式文件不同：打开显式文件，光标从第 1 行开始。
5. 同一会话内切换项目时，先记住旧项目的位置，再恢复新项目的位置；
   再切回旧项目时能恢复。
6. 记忆文件已不存在或不可读时，安静回退到现有行为
   （`main.c`，否则第一个文件，光标第 1 行），不弹错误；记忆路径仍存在、
   只是位于项目外时，按 §7.2 仍尝试打开，失败再回退。
7. 状态文件保持向后兼容；旧的只有 `root=` / `file=` / `cursor=` 的状态文件
   首次加载后仍可用于一次性恢复。

## 3. 非目标

- 不恢复多个打开缓冲区、标签页顺序、左右面板焦点、滚动列、窗口分栏比例或搜索历史。
- 不记忆未保存的编辑内容；恢复的是磁盘上的文件。
- 不在项目根目录新增状态文件，不修改 `.si-index` 格式。
- 不改变 `ui_run()` 的调用方式或新增命令行选项。
- 不跟踪文件内容变化后的行号映射；文件被外部修改时只做长度钳制。

## 4. 用户已确认的行为

- 记忆范围：每个项目分别记忆，而不是只记最后一个项目。
- 显式文件：若恰好是记忆文件，仍恢复光标；否则从第 1 行开始。
- 只记录当前活动文件与光标，不记录其他 UI 状态。

## 5. 状态文件格式

`~/.si-c-state` 继续使用逐行 `key=value` 文本格式，现有字段保持不变：

```text
root=/home/me/proj
file=/home/me/proj/main.c
cursor=1234
scroll_line=10
scroll_col=0
recent=/home/me/proj
recent=/home/me/other
```

新增每个项目一条位置记录：

```text
pos=<root>\t<file>\t<cursor>
```

- `<root>`：项目根目录，写入和查找时用 `path_abs()` 规范化；失败时保留原字符串。
- `<file>`：活动文件路径，通常来自 `Buffer.path`，已是绝对路径。
- `<cursor>`：光标在文件中的字节偏移，与现有 `cursor=` 语义一致；负值按 0 处理。
- 三个字段用 Tab 分隔。`<root>` / `<file>` 中的 `%`、Tab、CR、LF 分别转义为
  `%25`、`%09`、`%0D`、`%0A`，避免破坏行格式和字段分隔。
- 多条 `pos=` 按最近使用排序，越靠前越新；最多保留
  `SI_MAX_STATE_POSITIONS`（64）条，超出时丢弃最旧记录。
- `pos=` 行缺失或格式错误时忽略该行；同一 `root` 出现多次时保留第一条。
- `root=` / `file=` / `cursor=` / `scroll_line=` / `scroll_col=` 继续写入，
  用于兼容旧版本和人工查看；`recent=` 行为不变。

示例：

```text
root=/home/me/proj
file=/home/me/proj/src/util.c
cursor=2048
scroll_line=40
scroll_col=0
recent=/home/me/proj
recent=/home/me/other
pos=/home/me/proj\t/home/me/proj/src/util.c\t2048
pos=/home/me/other\t/home/me/other/main.c\t0
```

## 6. 数据结构与 API

`src/si.h`：

```c
#define SI_MAX_STATE_POSITIONS 64

typedef struct {
    char *root;
    char *file;
    int cursor;
} StatePos;

typedef struct {
    StatePos *items;
    size_t count;
    size_t cap;
} StatePosList;

void state_positions_init(StatePosList *l);
void state_positions_free(StatePosList *l);
const StatePos *state_position_find(const StatePosList *l, const char *root);
void state_position_set(StatePosList *l, const char *root, const char *file,
                        int cursor);

bool state_load(char **root, char **file, int *cursor, StrList *recent,
                StatePosList *positions);
bool state_save(const char *root, const char *file, int cursor,
                int scroll_line, int scroll_col, const StrList *recent,
                const StatePosList *positions);
```

语义：

- `state_position_set()` 是纯内存操作：先删除同 `root` 的旧记录，再把新记录
  插到最前面；超过上限时截断尾部。`root` 为空或 `file` 为空时不写入。
  文件是否仍然存在由恢复流程在使用前检查，避免保存时对文件系统产生依赖。
- `state_position_find()` 用 `path_abs()` 规范化查询值后与记录的 `root` 比较；
  找不到返回 `NULL`。返回值指向列表内部，下一次 `state_position_set()`
  之前有效。
- `state_load()` 在解析完文件后，如果传入了 `positions` 且旧式 `root=` /
  `file=` 有效、列表中又没有该 `root` 的记录，则用旧式 `file=` / `cursor=`
  合成一条位置记录。这样升级后的第一次启动仍能恢复。
- `state_save()` 即使 `root` 为空也照常写出 `positions`，保证空工作区退出时
  不会丢失已记忆的其他项目。
- 两个函数都允许 `positions == NULL`，便于只关心 recent 的调用者和现有测试。

`src/app.h` 的 `App` 增加：

```c
StatePosList positions;
```

并导出恢复入口供 UI 测试使用：

```c
bool app_restore_project_position(App *a, const char *root);
```

## 7. 运行时流程

### 7.1 启动

`ui_run()`：

1. `state_positions_init(&a.positions)`；
2. `state_load(NULL, NULL, NULL, &a.recent_projects, &a.positions)`；
3. 按现有流程加载项目；
4. 选择要打开的文件，优先级如下：
   - 有显式 `initial_file`：打开它；
   - 否则调用 `app_restore_project_position(&a, root)`；
   - 仍失败：打开 `main.c`，否则第一个文件；
5. 若有显式 `initial_file`：
   - `initial_cursor > 0` 时继续以显式光标为准；
   - 否则若它等于该项目记忆文件，调用内部辅助函数恢复记忆光标；
   - 否则保持第 1 行；
6. 调用 `app_save_state(&a)`，把恢复后的状态写回（不改变语义）。

### 7.2 恢复辅助函数

`src/app.c` 新增：

```c
static bool app_same_path(const char *a, const char *b);
static void app_apply_saved_cursor(App *a, const StatePos *pos);
bool app_restore_project_position(App *a, const char *root);
static void app_restore_cursor_for_file(App *a, const char *root,
                                        const char *file);
static void app_remember_position(App *a);
```

- `app_same_path()`：优先用 `path_abs()` 比较，失败时退回 `strcmp()`。
- `app_apply_saved_cursor()`：
  - 取 `app_buffer(a)`；
  - `cursor` 小于 0 按 0，超过 `buf->len` 按 `buf->len`；
  - `buf_set_cursor()`，更新 `goal_col`，再 `app_ensure_visible()`。
- `app_restore_project_position()`：
  - `state_position_find(&a->positions, root)`；
  - 记录为空、文件为空或 `path_is_file()` 失败时返回 `false`，不改变当前缓冲区；
  - 先尝试 `project_file_index_of_path()` + `app_open_file_index(..., 1, 0, false)`；
  - 否则 `app_open_path(pos->file, 1, false)`；
  - 打开后确认 `app_buffer()` 的路径与 `pos->file` 相同，再应用光标并返回 `true`；
  - 任何一步失败都返回 `false`，由调用者回退默认文件。
- `app_restore_cursor_for_file()`：只在活动缓冲区路径同时匹配 `pos->file`
  和传入文件时应用光标；用于命令行显式文件。
- `app_remember_position()`：
  - 需要 `a->project.root`、活动缓冲区和非空路径；
  - 调用 `state_position_set(&a->positions, root, b->path, b->cursor)`。

### 7.3 切换项目

`app_change_project()`：

1. 项目加载成功、准备释放旧缓冲区之前，调用 `app_remember_position(a)`
   记住旧项目位置；加载失败时不改动旧状态。
2. 释放旧项目、装载新项目并重建全局符号后，调用
   `app_restore_project_position(a, a->project.root)`。
3. 返回 `true` 时不再执行默认的 `main.c` / 第一个文件逻辑；返回 `false`
   时沿用现有逻辑。
4. 末尾的 `app_save_state(a)` 保留。
   `app_save_state()` 内部先调用 `app_remember_position()`，再写文件；
   因此新项目的位置也会立即落盘。
5. `format_all_project_files()` 等对同一项目调用 `app_change_project()` 的路径
   也会恢复同一文件与光标，不影响原有行为。

### 7.4 退出

`ui_run()` 结束时调用 `app_save_state()`：

- 有项目：先记录当前活动文件与光标，再写状态文件；
- 空工作区：不记录位置，但保留已加载的其他项目记录；
- 写文件失败与现在一样静默忽略（不阻塞退出）。

### 7.5 生命周期

- `ui_run()` 退出清理时调用 `state_positions_free(&a.positions)`。
- `ui_smoke` 手工构造的 `App` 用 `memset` 清零即可；测试中调用
  `state_positions_init()` / `state_positions_free()` 保持对称。
- `a.positions` 与项目加载、F5 重建索引无关，不随 `project_free()` 清空。

## 8. 边界与回退

| 情况 | 行为 |
| --- | --- |
| 状态文件不存在或不可读 | 空 positions；打开 `main.c` / 第一个文件 |
| 旧式状态文件（无 `pos=`） | 用 `root=` / `file=` / `cursor=` 合成一条记录，仍可恢复一次 |
| 记忆文件已删除 | `path_is_file()` 失败，回退默认文件 |
| 记忆文件不可读 / 超过 4 MiB | `buf_open()` 失败，回退默认文件 |
| 记忆路径指向项目外 | 仍尝试打开；失败则回退 |
| 文件变短，光标越界 | 钳制到文件末尾 |
| 项目根路径含符号链接 | `path_abs()` 规范化后匹配 |
| 路径含 `%`、Tab 等字符 | 保存时转义，读取时还原 |
| 超过 64 个项目 | 丢弃最久未使用的记录 |
| `pos=` 行损坏 | 忽略该行，其余记录继续加载 |
| 空工作区退出 | 保留其他项目记录，只更新 `recent=` |
| 显式文件与记忆文件不同 | 显式文件优先，光标第 1 行 |
| 显式 `initial_cursor > 0` | 显式光标优先于记忆位置 |

## 9. 测试

`tests/test_core.c` 扩展状态测试：

1. 两个项目各保存一条 `pos=`，`state_load()` 后
   `state_position_find()` 能分别取回文件与光标。
2. 再次保存同一项目：记录数不增加，该项目移到最前，值更新。
3. `state_save()` / `state_load()` 往返保留 `%`、Tab 等特殊字符
   （`state_position_set()` 是纯内存操作，测试可直接使用任意路径字符串）。
4. 插入超过 `SI_MAX_STATE_POSITIONS` 条记录后，数量被截断，最旧记录消失。
5. 旧式 `root=` / `file=` / `cursor=`（无 `pos=`）加载后能通过
   `state_position_find()` 取到合成记录。
6. 空项目（`root == NULL`）保存后，已有 `pos=` 记录仍能加载。
7. 损坏的 `pos=` 行被忽略，不导致其余字段丢失。
8. 现有 `recent=` 顺序、去重、旧 `root=` 迁移为 recent 的用例保持通过。

`tests/ui_smoke.c` 增加：

1. 在现有 `App` 上 `state_positions_init()`；
2. 对 `tests/fixtures/demo` 设置一条位置记录（`main.c`，某个已知偏移）；
3. 调用 `app_restore_project_position(&a, a.project.root)`，检查活动缓冲区
   路径和光标偏移；
4. 再设置一条指向不存在文件的位置，确认返回 `false` 且当前缓冲区不变；
5. 清理时 `state_positions_free(&a.positions)`。

`ui_smoke` 不调用 `ui_run()`；新增的恢复用例只操作内存中的位置列表和
`app_restore_project_position()`，不主动读写 `~/.si-c-state`。

验收命令：

```sh
make clean && make -j
make test
```

## 10. 文档同步

- `README.md`：
  - Project cache and restoration 增加：`pos=` 按项目保存活动文件与光标，
    重新打开项目、最近项目列表、`Ctrl+O` 都会恢复；
  - Known limitations 删除“不恢复之前打开的文件和光标”的条目，改为只记录
    当前活动文件与光标，不恢复多缓冲区/面板布局。
- `AGENTS.md`：
  - 状态文件说明从 `root=` / `file=` / `cursor=` / `recent=` 扩展为还包含
    `pos=`，并说明恢复入口。
- `main.c` 的 `usage()` 不修改（没有新增命令行选项）。
- 不修改 `.si-index` 格式和 `SI_CACHE_VERSION`。

## 11. 实现顺序

1. `si.h` / `util.c`：`StatePos` / `StatePosList`、转义、读写、上限和查找。
2. `app.h` / `app.c`：`App.positions`、记忆、恢复、启动与切换流程接入。
3. `test_core`：状态读写与回退用例。
4. `ui_smoke`：恢复函数用例。
5. `README.md` / `AGENTS.md`。
6. `make test`，并手动用 `tests/fixtures/demo` 验证一次打开/退出/再打开。

## 12. 风险

- `path_abs()` 依赖 `realpath()`；文件刚被删除时返回失败并回退字符串比较，
  不影响“找不到文件就回退默认文件”的主路径。
- 恢复发生在项目索引完成之后，不会增加索引时间；状态文件很小，读写开销可忽略。
- `state_position_find()` 返回内部指针，调用方不能跨 `state_position_set()`
  保存该指针；实现中所有使用都发生在同一次恢复流程内。
- 状态文件不保存未保存缓冲区；若用户退出前丢弃修改，恢复的是磁盘内容，
  与现有“引用/搜索读取磁盘”的语义一致。
