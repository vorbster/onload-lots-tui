#include "collector.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace lots {

CollectResult collect_lots(const Config& cfg) {
  CollectResult r;
  auto t0 = std::chrono::steady_clock::now();

  if (!cfg.file.empty()) {
    std::ifstream in(cfg.file);
    if (!in) {
      r.error = "cannot open " + cfg.file;
      r.status = 1;
      return r;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    r.output = ss.str();
    auto t1 = std::chrono::steady_clock::now();
    r.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return r;
  }

  int fds[2];
  if (pipe(fds) != 0) {
    r.error = std::string("pipe: ") + std::strerror(errno);
    r.status = 1;
    return r;
  }

  pid_t pid = fork();
  if (pid < 0) {
    close(fds[0]);
    close(fds[1]);
    r.error = std::string("fork: ") + std::strerror(errno);
    r.status = 1;
    return r;
  }

  if (pid == 0) {
    dup2(fds[1], STDOUT_FILENO);
    dup2(fds[1], STDERR_FILENO);
    close(fds[0]);
    close(fds[1]);
    std::vector<const char*> argv;
    argv.push_back(cfg.cmd.c_str());
    for (const auto& s : cfg.stacks) argv.push_back(s.c_str());
    argv.push_back("lots");
    argv.push_back(nullptr);
    execvp(cfg.cmd.c_str(), const_cast<char**>(argv.data()));
    dprintf(STDERR_FILENO, "exec %s: %s\n", cfg.cmd.c_str(),
            std::strerror(errno));
    _exit(127);
  }

  close(fds[1]);
  int flags = fcntl(fds[0], F_GETFL, 0);
  if (flags >= 0) fcntl(fds[0], F_SETFL, flags | O_NONBLOCK);

  std::string out;
  char buf[4096];
  bool timed_out = false;
  while (true) {
    auto now = std::chrono::steady_clock::now();
    int remaining =
        cfg.timeout_ms -
        static_cast<int>(
            std::chrono::duration<double, std::milli>(now - t0).count());
    if (remaining <= 0) {
      timed_out = true;
      break;
    }
    pollfd pfd{};
    pfd.fd = fds[0];
    pfd.events = POLLIN;
    int pr = poll(&pfd, 1, remaining);
    if (pr < 0) {
      if (errno == EINTR) continue;
      r.error = std::string("poll: ") + std::strerror(errno);
      break;
    }
    if (pr == 0) {
      timed_out = true;
      break;
    }
    if (pfd.revents & POLLIN) {
      ssize_t n = read(fds[0], buf, sizeof(buf));
      if (n > 0) {
        out.append(buf, static_cast<size_t>(n));
        continue;
      }
      if (n == 0) break;
      if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
      break;
    }
    if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) break;
  }

  close(fds[0]);

  if (timed_out) {
    kill(pid, SIGTERM);
    usleep(100000);
    kill(pid, SIGKILL);
    r.error = "onload_stackdump timed out";
  }

  int status = 0;
  waitpid(pid, &status, 0);
  if (WIFEXITED(status))
    r.status = WEXITSTATUS(status);
  else if (WIFSIGNALED(status))
    r.status = 128 + WTERMSIG(status);
  else
    r.status = 1;

  r.output = std::move(out);
  if (r.status == 127 && r.error.empty())
    r.error = "cannot exec " + cfg.cmd;
  auto t1 = std::chrono::steady_clock::now();
  r.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  return r;
}

}  // namespace lots
