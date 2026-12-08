#include "events.h"

#include <deque>
#include <mutex>

#include "log.h"
#include "util.h"

namespace rc {

namespace {
struct Event {
  int64_t id;
  int64_t time;
  std::string type;
  std::string message;
};
std::mutex g_mu;
std::deque<Event> g_events;
int64_t g_nextId = 1;
const size_t kMax = 300;
}  // namespace

void AddEvent(const std::string& type, const std::string& message) {
  Log("[" + type + "] " + message);
  std::lock_guard<std::mutex> lock(g_mu);
  g_events.push_back({g_nextId++, UnixNow(), type, message});
  while (g_events.size() > kMax) g_events.pop_front();
}

json EventsJson(size_t limit) {
  std::lock_guard<std::mutex> lock(g_mu);
  json arr = json::array();
  size_t count = 0;
  for (auto it = g_events.rbegin(); it != g_events.rend() && count < limit; ++it, ++count) {
    arr.push_back({{"id", it->id}, {"time", it->time}, {"type", it->type}, {"message", it->message}});
  }
  return arr;
}

}  // namespace rc
