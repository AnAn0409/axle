// SPDX-License-Identifier: Apache-2.0
// Axle logging seam. Pluggable ILogSink, separate from the
// platform lifecycle agent. Public header carries no fmt types; formatting is
// done by callers / sinks internally.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace axle {

enum class LogLevel { Debug, Info, Warn, Error };

struct LogRecord {
  LogLevel level = LogLevel::Info;
  std::string module;
  std::string rid;
  std::string message;  // already formatted
  std::int64_t timestamp_ms = 0;
};

class ILogSink {
 public:
  virtual ~ILogSink() = default;
  virtual void write(const LogRecord& rec) noexcept = 0;
  virtual void flush() noexcept = 0;
};

std::shared_ptr<ILogSink> make_stdout_sink();
std::shared_ptr<ILogSink> make_null_sink();
std::shared_ptr<ILogSink> make_file_sink(const std::string& path, int rotate_mb = 16,
                                         int keep = 4);

class Logger {
 public:
  explicit Logger(std::shared_ptr<ILogSink> sink);
  void set_level(LogLevel min) { min_level_ = min; }
  void log(LogLevel lvl, std::string_view module, std::string_view rid,
           std::string_view message);
  void flush();
  ILogSink* sink() const { return sink_.get(); }

 private:
  std::shared_ptr<ILogSink> sink_;
  LogLevel min_level_ = LogLevel::Info;
};

}  // namespace axle
