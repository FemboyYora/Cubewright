// src/core/task_queue.cpp
// 线程安全任务队列：支持优先级入队、阻塞/非阻塞出队，以及主线程任务队列的逐帧处理与关闭。
#include "pch.h"

namespace Cubewright {

extern unsigned int DEBUG_INFO_LV;

constexpr int MAX_TASKS_PER_PROCESS = 200; // 每帧处理上限
static TaskQueue s_MainThreadQueue;        // 全局主线程任务队列

std::atomic<bool> TaskQueue::s_Running{true};

bool TaskQueue::IsMainThread() { return std::this_thread::get_id() == s_MainThreadId; }

// 每帧任务处理：严格非阻塞，队列空立即返回。
// 除数量上限外还有时间预算：单个大贴图GPU上传/模型收尾等重任务可能耗掉几十到上百毫秒，
// 若一帧内连续消费大量此类任务会让窗口长时间不响应；这里保证每帧只占用有限主线程时间，
// 剩余任务顺延到下一帧（导入/卸载大模型时配合全屏进度条逐帧推进）。
void TaskQueue::ProcTasks(int& processed) {
    processed = 0;
    const auto start = std::chrono::steady_clock::now();
    constexpr auto kFrameBudget = std::chrono::milliseconds(8);
    while (processed < MAX_TASKS_PER_PROCESS) {
        auto task = s_MainThreadQueue.Pop();
        if (!task) break;             // 队列空，立即返回，不等待
        ++processed;
        try {
            task();
        } catch (const std::exception& e) {
            if (DEBUG_INFO_LV > 0) std::cerr << "[THREAD] 主线程任务异常: " << e.what() << std::endl;
        } catch (...) {
            if (DEBUG_INFO_LV > 0) std::cerr << "[THREAD] 主线程任务未知异常" << std::endl;
        }
        // 至少执行一个任务后检查时间预算，避免空转/饿死
        if (std::chrono::steady_clock::now() - start >= kFrameBudget) break;
    }
}

// 投递任务到主线程队列
void TaskQueue::AddTasks(Task task, bool is_high_priority) {
    s_MainThreadQueue.Push(std::move(task), is_high_priority);
}

size_t TaskQueue::MainQueueSize() { return s_MainThreadQueue.GetQueueSize(); }

void TaskQueue::ShutdownMainQueue() { s_MainThreadQueue.Shutdown(); }

// 任务优先级处理
void TaskQueue::Push(Task task, bool is_high_priority) {
    {
        std::lock_guard lock(mutex_);
        if (is_high_priority) queue_.push_front(std::move(task));
        else queue_.push_back(std::move(task));
        lastEnqueueTime_ = steady_clock::now();
    }
    condition_.notify_one();
}

// 非阻塞取任务（主线程每帧调用，绝不阻塞渲染循环）
Task TaskQueue::Pop() {
    std::lock_guard lock(mutex_);
    if (queue_.empty()) return nullptr;
    Task task = std::move(queue_.front());
    queue_.pop_front();
    return task;
}

// 阻塞等待任务（IO工作线程使用）。s_Running为false或Shutdown时返回nullptr
Task TaskQueue::WaitPop() {
    std::unique_lock lock(mutex_);
    condition_.wait(lock, [&] { return !queue_.empty() || !s_Running; });
    if (!s_Running && queue_.empty()) return nullptr;
    Task task = std::move(queue_.front());
    queue_.pop_front();
    return task;
}

bool TaskQueue::Empty() const {
    std::lock_guard lock(mutex_);
    return queue_.empty();
}

float TaskQueue::GetQueuePressure() const {
    std::lock_guard lock(mutex_);
    const auto now = steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<millisec>(now - lastEnqueueTime_).count();
    return queue_.size() * 1000.0f / (elapsed + 1); // +1防止除零
}

void TaskQueue::Shutdown() {
    {
        std::lock_guard lock(mutex_);
        while (!queue_.empty()) queue_.pop_front(); // 丢弃未执行任务
    }
    condition_.notify_all(); // 唤醒所有等待线程，使它们能检查s_Running并退出
}

size_t TaskQueue::GetQueueSize() const {
    std::lock_guard lock(mutex_);
    return queue_.size();
}

}   // namespace Cubewright
