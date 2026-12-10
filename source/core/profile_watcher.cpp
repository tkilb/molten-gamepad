#include "profile_watcher.h"
#include "moltengamepad.h"
#include "parser.h"

#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <sys/inotify.h>
#include <unistd.h>

namespace {
constexpr int DEBOUNCE_MS = 100;

void split_path(const std::string& fullpath, std::string& dir, std::string& filename) {
  auto pos = fullpath.find_last_of('/');
  if (pos == std::string::npos) {
    dir = ".";
    filename = fullpath;
  } else if (pos == 0) {
    dir = "/";
    filename = fullpath.substr(1);
  } else {
    dir = fullpath.substr(0, pos);
    filename = fullpath.substr(pos + 1);
  }
}
} // namespace

profile_watcher::profile_watcher(moltengamepad* mg) : mg(mg) {}

profile_watcher::~profile_watcher() {
  stop();
}

void profile_watcher::start() {
  std::lock_guard<std::mutex> guard(lock);
  if (running.load()) return;

  inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (inotify_fd < 0) {
    std::cerr << "[profile-watcher] inotify_init1 failed: " << std::strerror(errno) << std::endl;
    return;
  }

  if (pipe(stop_pipe) < 0) {
    std::cerr << "[profile-watcher] pipe failed: " << std::strerror(errno) << std::endl;
    close(inotify_fd);
    inotify_fd = -1;
    return;
  }
  fcntl(stop_pipe[0], F_SETFL, O_NONBLOCK);
  fcntl(stop_pipe[1], F_SETFL, O_NONBLOCK);
  fcntl(stop_pipe[0], F_SETFD, FD_CLOEXEC);
  fcntl(stop_pipe[1], F_SETFD, FD_CLOEXEC);

  // Attach watches for any files registered before start()
  for (auto& kv : files) {
    const std::string& dir = kv.second.dir;
    if (dir_watches.find(dir) == dir_watches.end()) {
      int wd = inotify_add_watch(inotify_fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
      if (wd >= 0) {
        dir_watches[dir] = wd;
        wd_to_dir[wd] = dir;
      } else {
        std::cerr << "[profile-watcher] failed to watch dir " << dir << ": " << std::strerror(errno) << std::endl;
      }
    }
  }

  running.store(true);
  worker = std::thread(&profile_watcher::loop, this);
}

void profile_watcher::stop() {
  if (running.exchange(false)) {
    if (stop_pipe[1] >= 0) {
      char byte = 1;
      ssize_t ignored = write(stop_pipe[1], &byte, 1);
      (void)ignored;
    }
    if (worker.joinable()) {
      worker.join();
    }
  }

  std::lock_guard<std::mutex> guard(lock);
  dir_watches.clear();
  wd_to_dir.clear();
  if (inotify_fd >= 0) {
    close(inotify_fd);
    inotify_fd = -1;
  }
  if (stop_pipe[0] >= 0) {
    close(stop_pipe[0]);
    stop_pipe[0] = -1;
  }
  if (stop_pipe[1] >= 0) {
    close(stop_pipe[1]);
    stop_pipe[1] = -1;
  }
}

void profile_watcher::watch_file(const std::string& fullpath) {
  if (fullpath.empty()) return;

  std::string content = read_file_contents(fullpath);
  watched_bindings parsed = extract_bindings(content);

  std::lock_guard<std::mutex> guard(lock);
  auto it = files.find(fullpath);
  if (it != files.end()) {
    it->second.bindings = std::move(parsed);
    return;
  }

  watched_file wf;
  wf.fullpath = fullpath;
  split_path(fullpath, wf.dir, wf.filename);
  wf.bindings = std::move(parsed);

  if (inotify_fd >= 0 && dir_watches.find(wf.dir) == dir_watches.end()) {
    int wd = inotify_add_watch(inotify_fd, wf.dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
    if (wd >= 0) {
      dir_watches[wf.dir] = wd;
      wd_to_dir[wd] = wf.dir;
    } else {
      std::cerr << "[profile-watcher] failed to watch dir " << wf.dir << ": " << std::strerror(errno) << std::endl;
    }
  }

  files[fullpath] = std::move(wf);
}

std::string profile_watcher::read_file_contents(const std::string& path) {
  std::ifstream in(path, std::ifstream::in);
  if (in.fail()) return "";
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

watched_bindings profile_watcher::extract_bindings(const std::string& content) {
  watched_bindings result;
  std::istringstream in(content);
  std::string line;
  std::string header = "gamepad";

  while (std::getline(in, line)) {
    std::vector<token> tokens = tokenize(line);
    if (tokens.empty()) continue;
    if (do_header_line(tokens, header)) continue;
    if (!find_token_type(TK_EQUAL, tokens)) continue;

    // Parse LHS before '=' mirroring MGparser::do_assignment_line
    std::string effective_header = "";
    std::string effective_field = "";
    std::vector<std::string> multifield;
    std::string* field = &effective_header;
    bool seen_dot = false;
    bool seen_field = false;
    bool valid = true;

    for (auto it = tokens.begin(); it != tokens.end() && it->type != TK_EQUAL; ++it) {
      if (it->type == TK_DOT) {
        if (seen_dot) { valid = false; break; }
        seen_dot = true;
        field = &effective_field;
        seen_field = false;
      } else if (it->type == TK_IDENT) {
        if (seen_field) { valid = false; break; }
        *field = it->value;
        seen_field = true;
      } else if (it->type == TK_LPAREN) {
        if (seen_field) { valid = false; break; }
        ++it;
        while (it != tokens.end() && it->type != TK_RPAREN) {
          if (it->type == TK_IDENT) {
            std::string f = it->value;
            read_direction(f);
            multifield.push_back(f);
          } else if (it->type != TK_COMMA) {
            valid = false;
            break;
          }
          ++it;
        }
        if (!valid || it == tokens.end()) { valid = false; break; }
        seen_field = true;
      } else {
        valid = false;
        break;
      }
    }

    if (!valid) continue;

    if (!seen_dot) {
      effective_field = effective_header;
      effective_header = header;
    } else if (effective_header.empty()) {
      effective_header = header;
    }

    if (!multifield.empty()) {
      result.groups.insert({effective_header, multifield});
    } else if (!effective_field.empty() && effective_field.front() != '?') {
      read_direction(effective_field);
      result.singles.insert({effective_header, effective_field});
    }
  }

  return result;
}

watched_bindings profile_watcher::reload_file(const std::string& fullpath, const watched_bindings& old_bindings) {
  std::string content = read_file_contents(fullpath);
  if (content.empty()) {
    // File may be mid-write or temporarily truncated; skip to avoid wiping live mappings.
    std::ifstream check(fullpath);
    if (check.fail()) return old_bindings;
  }

  watched_bindings new_bindings = extract_bindings(content);

  std::cout << "[profile-watcher] Reloading profile: " << fullpath << std::endl;

  // Clean reload: clear single mappings that were present previously but removed/commented out.
  for (const auto& entry : old_bindings.singles) {
    if (new_bindings.singles.find(entry) == new_bindings.singles.end()) {
      auto prof = mg->find_profile(entry.first);
      if (prof) {
        entry_type t = prof->get_entry_type(entry.second);
        if (t != NO_ENTRY) {
          prof->set_mapping(entry.second, 1, nullptr, t, false);
          std::cout << "[profile-watcher] Cleared removed mapping: " << entry.first << "." << entry.second << std::endl;
        }
      }
    }
  }

  // Clean reload: clear group mappings that were removed/commented out.
  for (const auto& entry : old_bindings.groups) {
    if (new_bindings.groups.find(entry) == new_bindings.groups.end()) {
      auto prof = mg->find_profile(entry.first);
      if (prof) {
        std::vector<int8_t> dirs(entry.second.size(), 1);
        prof->set_group_mapping(entry.second, dirs, nullptr);
        std::cout << "[profile-watcher] Cleared removed group mapping on " << entry.first << std::endl;
      }
    }
  }

  // Replay the updated profile file through MoltenGamepad's parser.
  std::istringstream ss(content);
  shell_loop(mg, ss);

  return new_bindings;
}

void profile_watcher::loop() {
  char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));

  while (running.load()) {
    int timeout_ms = -1;
    auto now = std::chrono::steady_clock::now();

    {
      std::lock_guard<std::mutex> guard(lock);
      for (const auto& kv : files) {
        if (kv.second.pending_reload) {
          auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(kv.second.reload_at - now).count();
          int ms = remaining > 0 ? static_cast<int>(remaining) : 0;
          if (timeout_ms < 0 || ms < timeout_ms) timeout_ms = ms;
        }
      }
    }

    struct pollfd fds[2];
    fds[0].fd = inotify_fd;
    fds[0].events = POLLIN;
    fds[0].revents = 0;
    fds[1].fd = stop_pipe[0];
    fds[1].events = POLLIN;
    fds[1].revents = 0;

    int ret = poll(fds, 2, timeout_ms);
    if (ret < 0) {
      if (errno == EINTR) continue;
      break;
    }

    if (fds[1].revents & POLLIN) {
      break;
    }

    if (fds[0].revents & POLLIN) {
      while (true) {
        ssize_t len = read(inotify_fd, buf, sizeof(buf));
        if (len <= 0) break;

        std::lock_guard<std::mutex> guard(lock);
        ssize_t i = 0;
        while (i < len) {
          const struct inotify_event* ev = reinterpret_cast<const struct inotify_event*>(&buf[i]);
          if (ev->len > 0) {
            auto dir_it = wd_to_dir.find(ev->wd);
            if (dir_it != wd_to_dir.end()) {
              std::string ev_name(ev->name);
              for (auto& kv : files) {
                if (kv.second.dir == dir_it->second && kv.second.filename == ev_name) {
                  kv.second.pending_reload = true;
                  kv.second.reload_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(DEBOUNCE_MS);
                }
              }
            }
          }
          i += static_cast<ssize_t>(sizeof(struct inotify_event) + ev->len);
        }
      }
    }

    // Fire any debounced reloads whose deadline has passed (without holding lock during shell_loop).
    std::vector<std::pair<std::string, watched_bindings>> due;
    now = std::chrono::steady_clock::now();
    {
      std::lock_guard<std::mutex> guard(lock);
      for (auto& kv : files) {
        if (kv.second.pending_reload && now >= kv.second.reload_at) {
          kv.second.pending_reload = false;
          due.push_back({kv.first, kv.second.bindings});
        }
      }
    }

    for (const auto& item : due) {
      watched_bindings updated = reload_file(item.first, item.second);
      std::lock_guard<std::mutex> guard(lock);
      auto it = files.find(item.first);
      if (it != files.end()) {
        it->second.bindings = std::move(updated);
      }
    }
  }
}
