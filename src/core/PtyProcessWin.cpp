#include "core/PtyProcess.h"

#include <QDir>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QtConcurrent>

#include <windows.h>

#include <condition_variable>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#include <QCoreApplication>

namespace zetty {
namespace {

constexpr int kChunk = 16384;
constexpr int kMaxInput = 8 * 1024 * 1024;
constexpr int kMaxOutput = 256 * 1024;

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    ~Handle() { if (value) CloseHandle(value); }
};

COORD consoleSize(int cols, int rows)
{
    return {static_cast<SHORT>(qBound(1, cols, 10000)),
            static_cast<SHORT>(qBound(1, rows, 10000))};
}

// CreateProcessW takes one string. Backslashes before a quote or the closing
// delimiter need special treatment, including paths ending in a backslash.
std::wstring quoteArgument(const QString &arg)
{
    const std::wstring text = arg.toStdWString();
    if (!text.empty() && text.find_first_of(L" \t\"") == std::wstring::npos)
        return text;
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (wchar_t ch : text) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        result.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        result += ch;
    }
    result.append(2 * slashes, L'\\');
    return result + L'"';
}

} // namespace

// Each launch owns its pipes and job. No worker accesses the QObject, so a
// pane can be destroyed or restarted while the old console drains.
struct PtyProcess::Console {
    Handle input, output, process, job;
    HPCON pty = nullptr;
    std::thread reader, writer;
    std::mutex mutex, resizeMutex;
    std::condition_variable changed;
    QByteArray incoming, outgoing;
    COORD requestedSize{};
    bool capacityChanged = false;
    bool closing = false;
    bool discard = false;
    bool drained = false;
    bool wslSession = false;
    DWORD exitCode = 0;

    ~Console()
    {
        if (pty)
            ClosePseudoConsole(pty);
    }

    void readLoop()
    {
        char buffer[kChunk];
        DWORD count = 0;
        while (ReadFile(output.value, buffer, sizeof(buffer), &count, nullptr) && count) {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait(lock, [&] { return discard || incoming.size() < kMaxOutput; });
            if (!discard)
                incoming.append(buffer, static_cast<int>(count));
        }
    }

    void writeLoop()
    {
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            changed.wait(lock, [&] { return closing || requestedSize.X || !outgoing.isEmpty(); });
            if (closing)
                return;
            if (requestedSize.X) {
                const COORD size = requestedSize;
                requestedSize = {};
                lock.unlock();
                {
                    std::lock_guard<std::mutex> guard(resizeMutex);
                    if (pty)
                        ResizePseudoConsole(pty, size);
                }
                lock.lock();
                continue;
            }
            const QByteArray chunk = outgoing.left(kChunk);
            lock.unlock();
            DWORD written = 0;
            const BOOL ok = WriteFile(input.value, chunk.constData(),
                                      static_cast<DWORD>(chunk.size()), &written, nullptr);
            lock.lock();
            if (!ok || !written) {
                outgoing.clear();
                return;
            }
            outgoing.remove(0, static_cast<int>(written));
            capacityChanged = true;
        }
    }

    static void shutdown(const std::shared_ptr<Console> &state, bool discardOutput)
    {
        {
            std::lock_guard<std::mutex> guard(state->mutex);
            state->discard = discardOutput;
            state->changed.notify_all();
            if (state->closing)
                return;
            state->closing = true;
        }
        // ClosePseudoConsole may wait for output to be read, and a large
        // paste may be blocked in WriteFile. Keep the reader alive until EOF.
        TerminateJobObject(state->job.value, 1);
        (void)QtConcurrent::run([state] {
            {
                std::lock_guard<std::mutex> guard(state->resizeMutex);
                ClosePseudoConsole(state->pty);
                state->pty = nullptr;
            }
            if (state->writer.joinable())
                state->writer.join();
            if (state->reader.joinable())
                state->reader.join();
            // TerminateJobObject is asynchronous. Let the shell release its
            // working directory before reporting that shutdown has completed.
            WaitForSingleObject(state->process.value, 3000);
            std::lock_guard<std::mutex> guard(state->mutex);
            state->drained = true;
        });
    }
};

PtyProcess::PtyProcess(QObject *parent)
    : QObject(parent), childTimer_(new QTimer(this))
{
    connect(childTimer_, &QTimer::timeout, this, &PtyProcess::pump);
}

PtyProcess::~PtyProcess()
{
    stop();
}

bool PtyProcess::start(const LaunchSpec &spec, int cols, int rows, QString *error)
{
    stop();
    if (error)
        error->clear();
    const auto fail = [error](const QString &step, DWORD code) {
        if (error) {
            const auto message = std::system_category().message(code);
            *error = QStringLiteral("%1：%2 (%3)").arg(step, QString::fromLocal8Bit(message.c_str()))
                         .arg(code);
        }
        return false;
    };
    const QString program = QDir::toNativeSeparators(QStandardPaths::findExecutable(spec.program));
    if (program.isEmpty())
        return fail(QCoreApplication::translate("zetty", "无法找到程序 %1").arg(spec.program), ERROR_FILE_NOT_FOUND);
    const auto state = std::make_shared<Console>();
    state->wslSession = !spec.request.wslDistribution.isEmpty();
    Handle readEnd, writeEnd;
    if (!CreatePipe(&readEnd.value, &state->input.value, nullptr, 0)
        || !CreatePipe(&state->output.value, &writeEnd.value, nullptr, 0))
        return fail(QCoreApplication::translate("zetty", "无法创建终端管道"), GetLastError());
    const HRESULT hr = CreatePseudoConsole(consoleSize(cols, rows), readEnd.value,
                                           writeEnd.value, 0, &state->pty);
    if (FAILED(hr))
        return fail(QCoreApplication::translate("zetty", "无法创建 ConPTY"), HRESULT_CODE(hr));

    state->job.value = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!state->job.value || !SetInformationJobObject(state->job.value,
            JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return fail(QCoreApplication::translate("zetty", "无法创建终端作业"), GetLastError());

    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    // Prevent redirected stdin/stdout from the parent (e.g. CTest or a
    // launcher) from overriding the pseudoconsole's standard handles.
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes))
        return fail(QCoreApplication::translate("zetty", "无法初始化进程属性"), GetLastError());
    const std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
        attributes(startup.lpAttributeList, DeleteProcThreadAttributeList);
    if (!UpdateProcThreadAttribute(attributes.get(), 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   state->pty, sizeof(HPCON), nullptr, nullptr))
        return fail(QCoreApplication::translate("zetty", "无法绑定 ConPTY"), GetLastError());

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (auto it = spec.environment.cbegin(); it != spec.environment.cend(); ++it)
        env.insert(it.key(), it.value());
    QStringList entries = env.toStringList();
    entries.sort(Qt::CaseInsensitive);
    std::wstring block = entries.join(QChar(0)).toStdWString();
    block.push_back(L'\0');
    const auto directory = QDir::toNativeSeparators(spec.workingDirectory).toStdWString();
    std::wstring command = quoteArgument(program);
    for (const auto &arg : spec.args)
        command += L" " + quoteArgument(arg);

    PROCESS_INFORMATION child{};
    if (!CreateProcessW(program.toStdWString().c_str(), command.data(), nullptr, nullptr, FALSE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                        block.data(), directory.empty() ? nullptr : directory.c_str(),
                        &startup.StartupInfo, &child))
        return fail(QCoreApplication::translate("zetty", "无法启动 %1").arg(program), GetLastError());
    state->process.value = child.hProcess;
    Handle mainThread;
    mainThread.value = child.hThread;
    if (!AssignProcessToJobObject(state->job.value, child.hProcess)) {
        const DWORD code = GetLastError();
        TerminateProcess(child.hProcess, 1);
        return fail(QCoreApplication::translate("zetty", "无法启动终端作业"), code);
    }
    try {
        state->reader = std::thread(&Console::readLoop, state.get());
        state->writer = std::thread(&Console::writeLoop, state.get());
    } catch (const std::system_error &e) {
        Console::shutdown(state, true);
        if (error)
            *error = QCoreApplication::translate("zetty", "无法创建终端线程：%1").arg(QString::fromLocal8Bit(e.what()));
        return false;
    }
    if (ResumeThread(child.hThread) == DWORD(-1)) {
        const DWORD code = GetLastError();
        Console::shutdown(state, true);
        return fail(QCoreApplication::translate("zetty", "无法启动终端进程"), code);
    }
    console_ = state;
    pid_ = child.dwProcessId;
    running_ = true;
    childTimer_->start(8);
    return true;
}

void PtyProcess::pump()
{
    const auto state = console_;
    if (!state)
        return;
    if (!state->closing && WaitForSingleObject(state->process.value, 0) == WAIT_OBJECT_0) {
        GetExitCodeProcess(state->process.value, &state->exitCode);
        Console::shutdown(state, false);
    }
    QByteArray chunk;
    bool done = false;
    qint64 pending = -1;
    {
        std::lock_guard<std::mutex> guard(state->mutex);
        if (state->capacityChanged && !state->closing) {
            pending = state->outgoing.size();
            state->capacityChanged = false;
        }
        chunk = state->incoming.left(kChunk);
        state->incoming.remove(0, chunk.size());
        done = state->drained && chunk.isEmpty();
    }
    if (pending >= 0) {
        emit writeBufferChanged(pending);
        if (console_ != state)
            return;
    }
    if (!chunk.isEmpty()) {
        state->changed.notify_all();
        emit dataReceived(chunk);
    } else if (done) {
        const int code = static_cast<int>(state->exitCode);
        stop();
        emit finished(code, state->exitCode < 0xc0000000u, QCoreApplication::translate("zetty", "退出码 %1").arg(code));
    }
}

qint64 PtyProcess::writeCapacity() const
{
    return console_ && !console_->closing ? kMaxInput - pendingWriteBytes() : 0;
}

bool PtyProcess::write(const QByteArray &data)
{
    if (!console_ || console_->closing || data.isEmpty())
        return false;
    std::unique_lock<std::mutex> lock(console_->mutex);
    if (data.size() > kMaxInput - console_->outgoing.size()) {
        lock.unlock();
        emit writeRejected();
        return false;
    }
    console_->outgoing.append(data);
    console_->changed.notify_all();
    return true;
}

qint64 PtyProcess::pendingWriteBytes() const
{
    if (!console_)
        return 0;
    std::lock_guard<std::mutex> guard(console_->mutex);
    return console_->outgoing.size();
}

void PtyProcess::resize(int cols, int rows)
{
    if (!console_)
        return;
    std::lock_guard<std::mutex> guard(console_->mutex);
    console_->requestedSize = consoleSize(cols, rows);
    console_->changed.notify_all();
}

void PtyProcess::stop()
{
    childTimer_->stop();
    if (console_)
        Console::shutdown(console_, true);
    console_.reset();
    pid_ = -1;
    running_ = false;
}

bool PtyProcess::hasForegroundJob() const
{
    // ConPTY has no foreground process group. Count descendants of this
    // shell only, excluding the shell itself and the external console host.
    //
    // WSL is different: the Linux shell and its foreground jobs live inside
    // the distribution, not in this Windows job. The job only contains
    // wsl.exe and its helper processes, so counting them would report an idle
    // WSL prompt as busy while still being unable to observe real Linux jobs.
    // Treat WSL like SSH and never infer a foreground job from the job object.
    if (!console_ || console_->wslSession)
        return false;
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
    return QueryInformationJobObject(console_->job.value, JobObjectBasicAccountingInformation,
                                     &info, sizeof(info), nullptr)
        && info.ActiveProcesses > 1;
}

QString PtyProcess::workingDirectory() const
{
    // ConPTY does not expose a foreground process working directory.
    return {};
}

} // namespace zetty
