# M1D Phase C C1-A 设计：Windows JournalFile 最小实现

日期：2026-12-05（Asia/Tokyo）。本文件只完成 C1-A 源码核查与最小接口设计，不包含 C1-B 源码实现、测试实现或 CMake 修改。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- 工作树：`.idea/`、`project03/docs/M1D_PHASE_C_C0_FINAL_REVIEW.md` 未跟踪；无源码/测试/CMake 修改。
- C0 最终审查：PASS，报告存在。
- 本轮不修改 V1.1、ADR001–ADR010、CoreLoop、OMS、RiskEngine、FundsLedger、LocalDispatchGate、JournalWriter。

## 2. 现状核查

- `p03_persistence` 当前只含 `src/journal_format.cpp`、`src/journal_writer.cpp`（`project03/CMakeLists.txt:34`）。
- `p03_persistence_test` 使用同一组 source 并定义 `P03_TESTING`（`:41-43`）；`p03_tests` 链接测试库（`:79`）。
- `JournalFileHeader` 编码入口为 `encode_journal_file_header`，非法输入返回空 vector（`project03/src/journal_format.cpp:117-120`）。
- `decode_journal_file_header` 已校验 192B、magic/version/headerSize/flags/CRC/journalId padding/limits（`:133-151`）。
- 当前没有 `CreateFileW`、`WriteFile`、`FlushFileBuffers` 或真实文件 RAII 封装。
- 测试框架为 `TEST_CASE` 自动注册（`project03/tests/test.hpp:17`），CMake 从 `tests/*_tests.cpp` 提取测试名（`project03/CMakeLists.txt:83-90`）。

## 3. 推荐 API

新增 `include/p03/journal_file.hpp`。头文件不暴露 `windows.h`，Windows 句柄以 `void*` 表示，具体类型只在 `journal_file_win.cpp` 使用。

```cpp
namespace p03 {

enum class JournalFileState : std::uint8_t {
    Invalid, Created, HeaderWritten, HeaderSynced, Ready,
    Failed, CloseFailed, Closed
};

enum class JournalFileStage : std::uint8_t {
    None, Create, HeaderWrite, HeaderSync, Write, Sync, Close
};

enum class JournalFileError : std::uint8_t {
    None, InvalidOptions, InvalidHeader, InvalidPath, PathNotFound,
    AccessDenied, FileAlreadyExists, ExclusiveOpenFailed, CreateFailed,
    WriteFailed, ZeroProgress, SyncFailed, CloseFailed, AllocationFailure,
    InternalFailure, Poisoned
};

struct JournalFileOptions {
    std::size_t max_zero_progress_retries{3};
    // 测试注入；默认空表示使用 Windows 真实 I/O。
    std::unique_ptr<detail::JournalFileIo> io;
};

struct JournalFileResult {
    JournalFileError error{JournalFileError::None};
    std::uint32_t os_error{};
    JournalFileStage stage{JournalFileStage::None};
    JournalFileState state{JournalFileState::Invalid};
    std::uint64_t bytes_written{};
};

struct JournalFileCreateResult {
    JournalFileResult result;
    std::unique_ptr<JournalFile> file; // 创建后失败时仍返回，用于诊断；析构负责 close
};

class JournalFile {
public:
    JournalFile() noexcept = default;
    ~JournalFile() noexcept;
    JournalFile(const JournalFile&) = delete;
    JournalFile& operator=(const JournalFile&) = delete;
    JournalFile(JournalFile&&) noexcept;
    JournalFile& operator=(JournalFile&&) noexcept;

    static JournalFileCreateResult create_new(
        std::filesystem::path path,
        JournalFileHeader header,
        JournalFileOptions options = {});

    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] JournalFileState state() const noexcept;

    // 仅写字节；不解析 Batch、不推进 durable/acknowledged。
    JournalFileResult write_all(std::span<const std::byte> bytes);
    JournalFileResult sync();
    JournalFileResult close() noexcept;

private:
    // 由 create_new 和测试 seam 构造。
};

namespace detail {
class JournalFileIo {
public:
    virtual ~JournalFileIo() = default;
    virtual JournalFileCreateResult create_new(
        const std::filesystem::path&, std::uint32_t& os_error) = 0;
    virtual bool write(void* handle, std::span<const std::byte>,
                       std::size_t& written, std::uint32_t& os_error) = 0;
    virtual bool flush(void* handle, std::uint32_t& os_error) = 0;
    virtual bool close(void* handle, std::uint32_t& os_error) = 0;
};
}
}
```

说明：

- `JournalFileIo` 是唯一 OS I/O seam，只覆盖 create/write/flush/close，不引入虚拟文件系统。
- 生产 `create_new` 默认构造 `Win32JournalFileIo`；测试通过 `JournalFileOptions.io` 注入 fake。
- `JournalFile` 不可复制、可移动；moved-from 处于 `Invalid`，析构不重复 close。
- 所有公开操作都不是线程安全的；单 owner 使用。

## 4. Windows 创建与独占语义

`Win32JournalFileIo::create_new` 使用：

- 访问：`GENERIC_WRITE`。
- 共享：`dwShareMode=0`，不共享读/写/删除。
- 创建：`CREATE_NEW`；已存在返回 `ERROR_FILE_EXISTS`，不覆盖、不截断、不追加。
- 属性：`FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH`；`WRITE_THROUGH` 只是辅助，不能替代 `FlushFileBuffers`。
- 安全：`lpSecurityAttributes=nullptr`，使用进程默认 DACL；不自行放宽权限。
- 句柄：`HANDLE` 只在 `JournalFile` 内拥有；不复制、不泄漏给调用者。
- 路径：`std::filesystem::path::wstring()` 传给 `CreateFileW`；空路径/非法名在创建前分类。
- 目录：必须已存在；C1 不创建目录、不持久化目录、不重命名、不 reopen。

错误映射：

| OS 错误 | JournalFileError |
|---|---|
| `ERROR_FILE_EXISTS` | `FileAlreadyExists` |
| `ERROR_SHARING_VIOLATION` | `ExclusiveOpenFailed` |
| `ERROR_PATH_NOT_FOUND` | `PathNotFound` |
| `ERROR_INVALID_NAME` | `InvalidPath` |
| `ERROR_ACCESS_DENIED` | `AccessDenied` |
| 其他 `CreateFileW` 失败 | `CreateFailed` |
| `WriteFile` 失败 | `WriteFailed` |
| 零写入超过预算 | `ZeroProgress` |
| `FlushFileBuffers` 失败 | `SyncFailed` |
| `CloseHandle` 失败 | `CloseFailed` |

## 5. 文件头初始化状态机

```text
Invalid
  -> Created           CreateFileW 成功
  -> HeaderWritten     192B Header 完整写入
  -> HeaderSynced      FlushFileBuffers 成功
  -> Ready             长度/状态不变量最终校验通过
  -> Failed            任一步失败
  -> CloseFailed       CloseHandle 失败
  -> Closed            close 成功
```

`create_new` 顺序：

1. 校验 `JournalFileOptions`：`max_zero_progress_retries` 在 `1..1000`。
2. 校验 `JournalFileHeader`：journal 非空且 <=128、created epoch 非零、limits 非零且不超过全局上限。非法则返回 `InvalidHeader`，不创建文件。
3. 调用 Phase B/C0 唯一编码器生成 192B Header；编码为空或 `bad_alloc` 返回 `AllocationFailure`/`InternalFailure`，不创建文件。
4. `CreateFileW(CREATE_NEW)`；失败返回对应错误，无文件句柄。
5. 进入 `Created`，循环 `WriteFile` 写 Header：
   - 短写继续；
   - 零写累计，超过预算返回 `ZeroProgress`；
   - `WriteFile` 失败返回 `WriteFailed`；
   - 任何失败进入 `Failed`，保留已创建文件，不删除、不截断、不 reopen。
6. Header 完整后进入 `HeaderWritten`，调用 `FlushFileBuffers`；失败进入 `Failed`/`SyncFailed`。
7. 成功后进入 `HeaderSynced`，再校验 `bytes_written==192` 且状态合法，进入 `Ready`。

`HeaderSynced` 是内部过渡状态；只有 `Ready` 表示 C1 初始化成功。`Created`、`HeaderWritten`、`HeaderSynced` 不得被当作可写 Batch 的成功状态。

## 6. 生命周期与异常安全

- `JournalFile` 析构 `noexcept`，调用 `close()` 并忽略失败；不抛异常。
- `close()` 成功返回 `None`/`Closed`；失败返回 `CloseFailed` 并进入 `CloseFailed`，后续 `close()` 不重复调用 `CloseHandle`。
- `write_all`/`sync` 在 `Ready` 之外调用返回 `Poisoned`，不执行 I/O。
- 失败后句柄仍由 RAII 在析构或显式 `close()` 时释放；失败不会自动重试整个创建。
- 移动后源对象 `Invalid`；目标对象接管句柄。
- 不提供从析构函数证明持久化成功的语义；`FlushFileBuffers` 成功只表示 OS 报告本次同步成功。

## 7. 残留文件策略

- 初始化失败后保留原始文件，供排障和 Phase D 扫描。
- 生产代码不删除、不截断、不修复、不 reopen 残留文件。
- 残留文件不得被当作有效 Journal；下一次同路径 `CREATE_NEW` 仍返回 `FileAlreadyExists`。
- 测试代码可以在自己的临时目录中清理文件；这不是生产行为。
- C1 不实现尾部恢复、恢复证书或截断。

## 8. 最小源码修改范围（C1-B 实施时）

| 文件 | 修改 |
|---|---|
| `include/p03/journal_file.hpp` | 新增 API、状态、错误、最小 I/O seam |
| `src/journal_file_win.cpp` | 新增 Win32 I/O、RAII、Header 初始化 |
| `include/p03/journal_format.hpp` | 新增 `validate_journal_file_header` 声明 |
| `src/journal_format.cpp` | 实现校验并让 `encode_journal_file_header` 复用；不改变既有编码字节 |
| `project03/CMakeLists.txt` | `p03_persistence` 与 `p03_persistence_test` 加入 `journal_file_win.cpp`；`p03_tests` 加入 `journal_file_tests.cpp` |
| `tests/journal_file_tests.cpp` | 新增真实文件与 fake I/O 测试 |

不修改 `journal_writer.*`、Core、OMS、Risk、Ledger、LocalDispatchGate、V1.1、ADR。

## 9. 测试方案

### 9.1 真实 Windows 集成测试

1. 新文件创建成功，状态 `Created -> HeaderWritten -> HeaderSynced -> Ready`。
2. 文件大小 192B；读回后 `decode_journal_file_header` 成功，字段与输入一致。
3. Header 字节与 `encode_journal_file_header` / Phase B golden 一致。
4. 已存在文件：预写 sentinel，`create_new` 返回 `FileAlreadyExists`，原字节不变。
5. 独占：第一个 `JournalFile` 存活时，第二次同路径创建失败；第一个仍 `Ready`。
6. 非法 Header：空 journal、epoch 0、limits 0/超限；返回 `InvalidHeader`，文件不存在。
7. 目录不存在：`PathNotFound`，无文件。
8. 空路径/非法路径：`InvalidPath`。
9. `close()` 后文件可再次以 `OPEN_EXISTING` 打开；析构后文件可删除。
10. `GetProcessHandleCount` 前后差值 0，验证无句柄泄漏。
11. `write_all` 在 `Ready` 后写入任意字节可回读；不推进任何 durable 状态。
12. `sync()` 成功路径可重复调用；失败路径进入 `Failed`。

### 9.2 Fake I/O 故障注入单元测试

1. Header 短写：先写 1B，再写剩余；最终 `Ready`，字节正确。
2. 零进展：始终写 0；返回 `ZeroProgress`，`Failed`，不 `Ready`。
3. `WriteFile` 失败：返回 false + OS error；`WriteFailed`，句柄关闭。
4. `FlushFileBuffers` 失败：`SyncFailed`，`Failed`，不 `Ready`。
5. Header 部分写入后失败：保留 partial 文件；不删除、不截断。
6. `CloseHandle` 失败：`CloseFailed`；后续 close 不重复调用。
7. 移动/析构：fake close 调用次数恰好一次。
8. 非法 options：retry=0/1001 返回 `InvalidOptions`，不创建。

真实 API 测试与 fake 测试在报告中分开标注；fake 成功不冒充真实磁盘持久化证据。

## 10. 验收与停止

C1-A 交付即本设计。C1-B 需要用户明确授权后才能新增源码/CMake/测试。C1-B 完成后暂停；C1-C 需再次授权。

当前风险：

- `FlushFileBuffers` 成功不等于掉电保证。
- 目录/文件发布语义仍待 C4 真实故障证据。
- 无 TSan；C1 无线程，但仍不宣称并发验证。
- `JournalFileIo` 是公开 seam，必须保持最小，不扩展为通用存储框架。

**C1-A 完成，暂停等待 C1-B 授权。**
