#include "worker.h"

Worker::Worker() : thread_([this] { run(); }) {
}

Worker::~Worker() {
	{
		std::lock_guard lock(mutex_);
		stopping_ = true;
	}
	cv_.notify_all();
	if (thread_.joinable()) thread_.join();
}

void Worker::post(std::function<void()> task) {
	{
		std::lock_guard lock(mutex_);
		if (stopping_) return;
		tasks_.push_back(std::move(task));
	}
	cv_.notify_one();
}

Worker& Worker::shared() {
	static Worker inst;
	return inst;
}

void Worker::run() {
	for (;;) {
		std::function<void()> task;
		{
			std::unique_lock lock(mutex_);
			cv_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });
			if (stopping_ && tasks_.empty()) return;
			task = std::move(tasks_.front());
			tasks_.pop_front();
		}
		task();
	}
}
