#ifndef PROFILE_WATCHER_H
#define PROFILE_WATCHER_H

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

class moltengamepad;

// Profile Hot-Reload Watcher
// Purpose: Automatically hot-reload loaded MoltenGamepad profile files whenever
//          they are saved on disk, without restarting the daemon.
// Implementation: Uses Linux inotify on the parent directory of each loaded
//                 profile (handling atomic save-via-rename from editors like
//                 Neovim), debounces rapid events, clears bindings removed or
//                 commented out since the previous load, and replays the file
//                 through shell_loop().
// Impact: Enabled by default via general option watch_profiles = true;
//         can be disabled with watch_profiles = false.
// Testing: Start moltengamepad with a profile, edit/comment/uncomment mappings
//          in the profile file, save, and verify live updates without restart.

struct watched_bindings {
  std::set<std::pair<std::string, std::string>> singles;
  std::set<std::pair<std::string, std::vector<std::string>>> groups;
};

struct watched_file {
  std::string fullpath;
  std::string dir;
  std::string filename;
  watched_bindings bindings;
  bool pending_reload = false;
  std::chrono::steady_clock::time_point reload_at;
};

class profile_watcher {
public:
  explicit profile_watcher(moltengamepad* mg);
  ~profile_watcher();

  // Start the background inotify thread (idempotent).
  void start();

  // Stop and join the background inotify thread cleanly (idempotent).
  void stop();

  // Register a profile file path to watch and snapshot its current bindings.
  void watch_file(const std::string& fullpath);

private:
  moltengamepad* mg = nullptr;
  int inotify_fd = -1;
  int stop_pipe[2] = {-1, -1};
  std::atomic<bool> running{false};
  std::thread worker;
  std::mutex lock;

  // Map directory path -> inotify watch descriptor
  std::map<std::string, int> dir_watches;
  // Map watch descriptor -> directory path
  std::map<int, std::string> wd_to_dir;
  // Map canonical fullpath -> watched_file state
  std::map<std::string, watched_file> files;

  void loop();
  watched_bindings reload_file(const std::string& fullpath, const watched_bindings& old_bindings);
  static watched_bindings extract_bindings(const std::string& content);
  static std::string read_file_contents(const std::string& path);
};

#endif
