#include "collector.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <vector>

namespace lots {
namespace {

struct RunResult {
  std::string output;
  int status = 1;
  std::string error;
  double elapsed_ms = 0;
};

std::string first_line(const std::string& s) {
  auto n = s.find('\n');
  std::string l = n == std::string::npos ? s : s.substr(0, n);
  while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
  return l;
}

bool looks_like_sudo_error(const std::string& s) {
  return s.find("sudo:") != std::string::npos ||
         s.find("Sorry, try again") != std::string::npos ||
         s.find("password is required") != std::string::npos ||
         s.find("a terminal is required") != std::string::npos ||
         s.find("authentication failed") != std::string::npos;
}

RunResult run_piped(const std::vector<std::string>& args,
                    const std::string& stdin_data, int timeout_ms) {
  RunResult r;
  auto t0 = std::chrono::steady_clock::now();
  if (args.empty()) {
    r.error = "empty command";
    return r;
  }

  int outp[2];
  if (pipe(outp) != 0) {
    r.error = std::string("pipe: ") + std::strerror(errno);
    return r;
  }
  int inp[2] = {-1, -1};
  bool have_in = !stdin_data.empty();
  if (have_in && pipe(inp) != 0) {
    close(outp[0]);
    close(outp[1]);
    r.error = std::string("pipe: ") + std::strerror(errno);
    return r;
  }

  pid_t pid = fork();
  if (pid < 0) {
    close(outp[0]);
    close(outp[1]);
    if (have_in) {
      close(inp[0]);
      close(inp[1]);
    }
    r.error = std::string("fork: ") + std::strerror(errno);
    return r;
  }

  if (pid == 0) {
    dup2(outp[1], STDOUT_FILENO);
    dup2(outp[1], STDERR_FILENO);
    if (have_in) {
      dup2(inp[0], STDIN_FILENO);
    } else {
      int z = open("/dev/null", O_RDONLY);
      if (z >= 0) {
        dup2(z, STDIN_FILENO);
        close(z);
      }
    }
    close(outp[0]);
    close(outp[1]);
    if (have_in) {
      close(inp[0]);
      close(inp[1]);
    }
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args)
      argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    dprintf(STDERR_FILENO, "exec %s: %s\n", argv[0], std::strerror(errno));
    _exit(127);
  }

  close(outp[1]);
  if (have_in) {
    close(inp[0]);
    const char* p = stdin_data.data();
    size_t left = stdin_data.size();
    while (left > 0) {
      ssize_t n = write(inp[1], p, left);
      if (n > 0) {
        p += static_cast<size_t>(n);
        left -= static_cast<size_t>(n);
        continue;
      }
      if (n < 0 && errno == EINTR) continue;
      break;
    }
    close(inp[1]);
  }

  int flags = fcntl(outp[0], F_GETFL, 0);
  if (flags >= 0) fcntl(outp[0], F_SETFL, flags | O_NONBLOCK);

  std::string out;
  char buf[4096];
  bool timed_out = false;
  while (true) {
    auto now = std::chrono::steady_clock::now();
    int remaining =
        timeout_ms -
        static_cast<int>(
            std::chrono::duration<double, std::milli>(now - t0).count());
    if (remaining <= 0) {
      timed_out = true;
      break;
    }
    pollfd pfd{};
    pfd.fd = outp[0];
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
      ssize_t n = read(outp[0], buf, sizeof(buf));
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

  close(outp[0]);

  if (timed_out) {
    kill(pid, SIGTERM);
    usleep(100000);
    kill(pid, SIGKILL);
    r.error = "command timed out";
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
  auto t1 = std::chrono::steady_clock::now();
  r.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  if (r.status == 127 && r.error.empty())
    r.error = std::string("cannot exec ") + args[0];
  return r;
}

std::string prompt_secret(const char* prompt) {
  std::cerr << prompt << std::flush;
  termios oldt{};
  bool restore = tcgetattr(STDIN_FILENO, &oldt) == 0;
  if (restore) {
    termios newt = oldt;
    newt.c_lflag &= static_cast<tcflag_t>(~ECHO);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &newt);
  }
  std::string pw;
  std::getline(std::cin, pw);
  if (restore) tcsetattr(STDIN_FILENO, TCSAFLUSH, &oldt);
  std::cerr << "\n";
  if (!pw.empty() && pw.back() == '\r') pw.pop_back();
  return pw;
}

bool sudo_nopass_ok() {
  auto r = run_piped({"sudo", "-n", "true"}, "", 3000);
  return r.status == 0;
}

bool sudo_password_ok(const std::string& pw, std::string* err) {
  auto r = run_piped({"sudo", "-S", "-p", "", "-v"}, pw + "\n", 8000);
  if (r.status == 0) return true;
  std::string msg = first_line(r.output);
  if (msg.empty()) msg = r.error.empty() ? "sudo authentication failed" : r.error;
  if (err) *err = msg;
  return false;
}

}  // namespace

void wipe_secret(std::string& s) {
  if (s.empty()) return;
  volatile char* p = &s[0];
  for (size_t i = 0; i < s.size(); ++i) p[i] = '\0';
  s.clear();
}

bool prepare_sudo(Config& cfg, std::string* err) {
  auto set_err = [&](const std::string& m) {
    if (err) *err = m;
    return false;
  };
  if (!cfg.sudo) return true;

  if (sudo_nopass_ok()) {
    cfg.sudo_nopass = true;
    wipe_secret(cfg.sudo_password);
    return true;
  }

  if (!isatty(STDIN_FILENO)) {
    return set_err(
        "sudo needs a password; run from a terminal, or configure "
        "NOPASSWD for onload_stackdump");
  }

  for (int attempt = 0; attempt < 3; ++attempt) {
    std::string pw = prompt_secret(
        "sudo password for onload_stackdump (empty = cached ticket): ");
    if (pw.empty()) {
      if (sudo_nopass_ok()) {
        cfg.sudo_nopass = true;
        return true;
      }
      std::cerr << "sudo: no cached ticket; password required\n";
      continue;
    }
    std::string verr;
    if (sudo_password_ok(pw, &verr)) {
      cfg.sudo_nopass = false;
      cfg.sudo_password = std::move(pw);
      return true;
    }
    wipe_secret(pw);
    std::cerr << verr << "\n";
  }
  return set_err("sudo authentication failed");
}

CollectResult read_file_result(const std::string& path) {
  CollectResult r;
  auto t0 = std::chrono::steady_clock::now();
  std::ifstream in(path);
  if (!in) {
    r.error = "cannot open " + path;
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

CollectResult run_onload(const Config& cfg, const std::vector<std::string>& extra,
                         bool pass_stacks) {
  CollectResult r;
  std::vector<std::string> args;
  std::string stdin_data;
  if (cfg.sudo) {
    args.emplace_back("sudo");
    if (cfg.sudo_nopass || cfg.sudo_password.empty()) {
      args.emplace_back("-n");
    } else {
      args.emplace_back("-S");
      args.emplace_back("-p");
      args.emplace_back("");
      stdin_data = cfg.sudo_password + "\n";
    }
    args.emplace_back("--");
  }
  args.push_back(cfg.cmd);
  if (pass_stacks) {
    for (const auto& s : cfg.stacks) args.push_back(s);
  }
  args.insert(args.end(), extra.begin(), extra.end());

  int timeout = cfg.timeout_ms;
  if (cfg.sudo && timeout < 8000) timeout = 8000;

  auto rr = run_piped(args, stdin_data, timeout);
  wipe_secret(stdin_data);
  r.status = rr.status;
  r.elapsed_ms = rr.elapsed_ms;
  r.output = std::move(rr.output);
  r.error = rr.error;

  if (r.status == 127 && r.error.empty()) {
    r.error = cfg.sudo ? "cannot exec sudo" : ("cannot exec " + cfg.cmd);
  }
  if (cfg.sudo && r.status != 0 && looks_like_sudo_error(r.output)) {
    r.error = first_line(r.output);
    if (r.error.empty()) r.error = "sudo failed";
    r.output.clear();
  }
  return r;
}

CollectResult collect_lots(const Config& cfg) {
  if (!cfg.file.empty()) return read_file_result(cfg.file);

  auto r = run_onload(cfg, {"lots"}, true);
  if (r.status != 0 && r.error.empty() && !r.output.empty() &&
      r.output.find("ci_netif") == std::string::npos) {
    r.error = first_line(r.output);
  }
  return r;
}

CollectResult collect_docs(const Config& cfg) {
  if (!cfg.docs_file.empty()) return read_file_result(cfg.docs_file);

  // `doc` is local help text; try without sudo first even if --sudo.
  Config plain = cfg;
  plain.sudo = false;
  auto r = run_onload(plain, {"doc"}, false);
  if (r.status == 0 && r.output.find("EF_") != std::string::npos) return r;
  if (cfg.sudo) {
    auto r2 = run_onload(cfg, {"doc"}, false);
    if (r2.status == 0 && r2.output.find("EF_") != std::string::npos) return r2;
    if (r.error.empty()) r = std::move(r2);
  }
  if (r.error.empty() && r.status != 0) {
    r.error = r.output.empty() ? "onload_stackdump doc failed"
                               : first_line(r.output);
  }
  return r;
}

}  // namespace lots
