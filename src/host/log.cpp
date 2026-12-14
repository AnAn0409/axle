// SPDX-License-Identifier: Apache-2.0
#include "axle/log.h"
#include <fmt/format.h>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <mutex>

namespace axle {

namespace {
std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
     .count();
}
const char* level_name(LogLevel l) {
  switch (l) {
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info: return "INFO";
    case LogLevel::Warn: return "WARN";
    case LogLevel::Error: return "ERROR";
  }
  return "INFO";
}
std::string format_line(const LogRecord& r) {
  if (r.rid.empty())
    return fmt::format("{} [{}] {}: {}\n", r.timestamp_ms, level_name(r.level),
                       r.module, r.message);
  return fmt::format("{} [{}] {} rid={}: {}\n", r.timestamp_ms, level_name(r.level),
                     r.module, r.rid, r.message);
}

class StdoutSink : public ILogSink {
 public:
  void write(const LogRecord& r) noexcept override {
    auto s = format_line(r);
    std::fwrite(s.data(), 1, s.size(), stdout);
    std::fflush(stdout);
  }
  void flush() noexcept override { std::fflush(stdout); }
};

class NullSink : public ILogSink {
 public:
  void write(const LogRecord&) noexcept override {}
  void flush() noexcept override {}
};

class FileSink : public ILogSink {
 public:
  FileSink(std::string path, int rotate_mb, int keep)
      : path_(std::move(path)),
        rotate_bytes_(static_cast<std::size_t>(rotate_mb) * 1024 * 1024), keep_(keep) {
    out_.open(path_, std::ios::app);
  }
  void write(const LogRecord& r) noexcept override {
    std::lock_guard<std::mutex> lk(mu_);
    if (!out_.is_open()) return;
    auto s = format_line(r);
    out_ << s;
    out_.flush();
    written_ += s.size();
    if (rotate_bytes_ > 0 && written_ >= rotate_bytes_) rotate();
  }
  void flush() noexcept override {
    std::lock_guard<std::mutex> lk(mu_);
    if (out_.is_open()) out_.flush();
  }
 private:
  void rotate() {
    out_.close();
    for (int i = keep_ - 1; i >= 1; --i)
      std::rename((path_ + "." + std::to_string(i)).c_str(),
                  (path_ + "." + std::to_string(i + 1)).c_str());
    std::rename(path_.c_str(), (path_ + ".1").c_str());
    out_.open(path_, std::ios::app);
    written_ = 0;
  }
  std::string path_;
  std::size_t rotate_bytes_;
  int keep_;
  std::ofstream out_;
  std::size_t written_ = 0;
  std::mutex mu_;
};
}  // namespace

std::shared_ptr<ILogSink> make_stdout_sink() { return std::make_shared<StdoutSink>(); }
std::shared_ptr<ILogSink> make_null_sink() { return std::make_shared<NullSink>(); }
std::shared_ptr<ILogSink> make_file_sink(const std::string& path, int rotate_mb, int keep) {
  return std::make_shared<FileSink>(path, rotate_mb, keep);
}

Logger::Logger(std::shared_ptr<ILogSink> sink) : sink_(std::move(sink)) {}
void Logger::log(LogLevel lvl, std::string_view module, std::string_view rid,
                 std::string_view message) {
  if (!sink_ || lvl < min_level_) return;
  LogRecord r;
  r.level = lvl;
  r.module = std::string(module);
  r.rid = std::string(rid);
  r.message = std::string(message);
  r.timestamp_ms = now_ms();
  sink_->write(r);
}
void Logger::flush() { if (sink_) sink_->flush(); }

}  // namespace axle
