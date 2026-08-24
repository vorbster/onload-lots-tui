#include "collector.hpp"
#include "parser.hpp"
#include "tui.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/stat.h>

namespace {

void usage(const char* argv0) {
  std::cerr
      << "usage: " << argv0 << " [options] [stack-id...]\n"
      << "\n"
      << "  Launch onload_stackdump lots and graph statistics by stack.\n"
      << "  A saved lots dump can be given with -f or as a positional path.\n"
      << "\n"
      << "options:\n"
      << "  -n, --interval SEC   refresh interval (default 1.0)\n"
      << "  -c, --cmd PATH       onload_stackdump binary\n"
      << "  -s, --sudo           run onload_stackdump via sudo (not the TUI)\n"
      << "  -f, --file PATH      parse a saved lots dump (no launch)\n"
      << "      --once           print a parsed snapshot and exit\n"
      << "      --self-test      parse testdata and check invariants\n"
      << "  -h, --help           this help\n"
      << "\n"
      << "keys: q quit  f load file  hjkl scroll  ^U/^D page  ? help\n";
}

bool is_regular_file(const std::string& path) {
  struct stat st;
  return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

int self_test(const std::string& path) {
  lots::Config cfg;
  cfg.file = path;
  auto cr = lots::collect_lots(cfg);
  if (!cr.error.empty()) {
    std::cerr << "self-test: " << cr.error << "\n";
    return 1;
  }
  auto dump = lots::parse_lots(cr.output);
  int fail = 0;
  auto expect = [&](bool ok, const char* msg) {
    if (!ok) {
      std::cerr << "FAIL " << msg << "\n";
      ++fail;
    }
  };
  expect(!dump.stacks.empty(), "parsed at least one stack");
  if (!dump.stacks.empty()) {
    const auto& s = dump.stacks[0];
    expect(s.id == 2, "stack id 2");
    expect(s.name == "mcast-udp-u1000", "stack name");
    expect(s.pkt.max == 32768, "pkt max 32768");
    expect(s.pkt.alloc > 0, "pkt alloc > 0");
    expect(s.vis.size() == 2, "two VIs");
    expect(s.sockets.size() == 2, "two sockets");
    expect(s.stats.count("tx_evs") == 1, "tx_evs present");
    expect(s.stats.count("udp_out_dgrams") == 1, "udp_out_dgrams present");
    expect(s.lock_state == "UNLOCKED", "unlocked");
    expect(!s.pids.empty(), "pids parsed");
    expect(s.vis[0].rxq_cap == 511, "rxq cap");
    expect(s.sockets[0].proto == "UDP", "udp socket");
    std::cout << "self-test ok  stacks=" << dump.stacks.size()
              << " stats=" << s.stats.size() << " vis=" << s.vis.size()
              << " socks=" << s.sockets.size() << "\n";
  }
  return fail ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  lots::Config cfg;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](const char* opt) -> const char* {
      if (i + 1 >= argc) {
        std::cerr << opt << " requires an argument\n";
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "-h" || a == "--help") {
      usage(argv[0]);
      return 0;
    } else if (a == "-n" || a == "--interval") {
      cfg.interval_sec = std::atof(need(a.c_str()));
      if (cfg.interval_sec < 0.2) cfg.interval_sec = 0.2;
      if (cfg.interval_sec > 30) cfg.interval_sec = 30;
    } else if (a == "-c" || a == "--cmd") {
      cfg.cmd = need(a.c_str());
    } else if (a == "-f" || a == "--file") {
      cfg.file = need(a.c_str());
    } else if (a == "-s" || a == "--sudo") {
      cfg.sudo = true;
    } else if (a == "--once") {
      cfg.once = true;
    } else if (a == "--self-test") {
      cfg.self_test = true;
    } else if (a == "--") {
      for (++i; i < argc; ++i) cfg.stacks.push_back(argv[i]);
    } else if (!a.empty() && a[0] == '-') {
      std::cerr << "unknown option: " << a << "\n";
      usage(argv[0]);
      return 2;
    } else {
      if (cfg.file.empty() && is_regular_file(a))
        cfg.file = a;
      else
        cfg.stacks.push_back(a);
    }
  }

  if (cfg.self_test) {
    std::string path = cfg.file.empty() ? "testdata/lots.sample" : cfg.file;
    return self_test(path);
  }

  if (cfg.sudo && !(cfg.once && !cfg.file.empty())) {
    std::string err;
    if (!lots::prepare_sudo(cfg, &err)) {
      std::cerr << err << "\n";
      lots::wipe_secret(cfg.sudo_password);
      return 1;
    }
  }

  int rc = 0;
  if (cfg.once) {
    auto cr = lots::collect_lots(cfg);
    auto dump = lots::parse_lots(cr.output);
    dump.status = cr.status;
    dump.collect_ms = cr.elapsed_ms;
    dump.error = cr.error;
    if (dump.error.empty() && dump.stacks.empty() && !cr.output.empty()) {
      std::string msg = cr.output;
      if (msg.find("No such stack") != std::string::npos ||
          msg.find("error") != std::string::npos)
        dump.error = msg.substr(0, msg.find('\n'));
    }
    lots::print_snapshot(dump);
    rc = dump.stacks.empty() ? 1 : 0;
  } else {
    rc = lots::run_tui(cfg);
  }
  lots::wipe_secret(cfg.sudo_password);
  return rc;
}
