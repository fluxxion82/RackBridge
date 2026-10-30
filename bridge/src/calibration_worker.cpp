#include "rackbridge/bridge/calibration_worker.h"
#include <dispatch/dispatch.h>
#include <utility>
#include "rackbridge/bridge/calibrator.h"

namespace rackbridge::bridge {

CalibrationWorker::CalibrationWorker() : queue_(dispatch_queue_create("com.rackbridge.calibrator", DISPATCH_QUEUE_SERIAL)) {}

CalibrationWorker::~CalibrationWorker() {
  stop();
  dispatch_release(static_cast<dispatch_queue_t>(queue_));
}

bool CalibrationWorker::run(Calibrator& calibrator, std::function<void()> done) {
  if (running_.exchange(true, std::memory_order_acq_rel)) return false;
  current_ = &calibrator;
  done_ = std::move(done);
  dispatch_async_f(static_cast<dispatch_queue_t>(queue_), this, &CalibrationWorker::loop);
  return true;
}

void CalibrationWorker::loop(void* self) {
  auto* w = static_cast<CalibrationWorker*>(self);
  while (w->current_->tick()) {}
  if (w->done_) w->done_();
  w->running_.store(false, std::memory_order_release);
}

void CalibrationWorker::stop() {
  if (!running()) return;
  current_->cancel();
  dispatch_sync_f(static_cast<dispatch_queue_t>(queue_), nullptr, &CalibrationWorker::nothing);   // the loop has returned
}

}  // namespace rackbridge::bridge
