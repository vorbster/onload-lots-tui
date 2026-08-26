#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace lots {

struct ViInfo {
  int intf = -1;
  int vi = 0;
  int channel = 0;
  std::string dev;
  std::string hw;
  uint64_t evq_cap = 0;
  uint64_t evq_current = 0;
  uint64_t rxq_cap = 0;
  uint64_t rxq_lim = 0;
  uint64_t rxq_spc = 0;
  uint64_t rxq_level = 0;
  uint64_t txq_cap = 0;
  uint64_t txq_lim = 0;
  uint64_t txq_spc = 0;
  uint64_t txq_level = 0;
  uint64_t txq_pkts = 0;
  uint64_t txq_oflow = 0;
  uint64_t tx_tot_pkts = 0;
};

struct SocketInfo {
  std::string proto;
  int stack_id = -1;
  int sock_id = -1;
  std::string lcl;
  std::string rmt;
  std::string state;
  std::string flags;
  std::string tcpflags;
  std::string cong;
  uint64_t rcv_q_pkts = 0;
  uint64_t rcv_tot_pkts = 0;
  uint64_t rcv_oflow_drop = 0;
  uint64_t rcv_mem_drop = 0;
  uint64_t snd_ul = 0;
  uint64_t snd_os = 0;
  // TCP (onload dumps tot_pkts as hex; rcv_bytes is decimal)
  uint64_t rcv_bytes = 0;
  uint64_t rcv_usr = 0;
  uint64_t rob_pkts = 0;
  uint64_t snd_send = 0;
  uint64_t snd_send_pkts = 0;
  uint64_t inflight = 0;
  uint64_t inflight_pkts = 0;
  uint64_t snd_wnd = 0;
  uint64_t cwnd = 0;
  uint64_t ssthresh = 0;
  uint64_t bytes_acked = 0;
  uint64_t eff_mss = 0;
  uint64_t srtt = 0;
  uint64_t rttvar = 0;
  uint64_t rto = 0;
  uint64_t curr_retrans = 0;
  uint64_t total_retrans = 0;
  uint64_t dupacks = 0;
  uint64_t rtos = 0;
  uint64_t ooo_pkts = 0;
  uint64_t nagle = 0;  // tx_stop_nagle from "snd: limited ... nagle="
  uint64_t rcvbuf = 0;
  uint64_t sndbuf = 0;
  int local_peer = -1;
  uint64_t listenq_n = 0;
  uint64_t listenq_max = 0;
  uint64_t acceptq_n = 0;
  uint64_t acceptq_max = 0;
  uint64_t accepted = 0;
};

struct ProcThread {
  int pid = -1;
  int thread = -1;
  std::string cpus_allowed;
  uint64_t voluntary_ctxt_switches = 0;
  uint64_t nonvoluntary_ctxt_switches = 0;
  int priority = 0;
  int realtime = 0;
};

struct ProcEnv {
  int pid = -1;
  std::string cmdline;
  std::vector<ProcThread> threads;
  std::vector<std::pair<std::string, std::string>> env;
};

struct PktBufs {
  uint64_t max = 0;
  uint64_t alloc = 0;
  uint64_t free = 0;
  uint64_t async = 0;
  uint64_t rx = 0;
  uint64_t rx_ring = 0;
  uint64_t rx_queued = 0;
  uint64_t pressure_pool = 0;
  uint64_t tx = 0;
  uint64_t tx_ring = 0;
  uint64_t tx_oflow = 0;
  uint64_t in_loopback = 0;
  uint64_t in_sock = 0;
  uint64_t rx_reserved = 0;
};

struct StackSnapshot {
  int id = -1;
  std::string name;
  std::string lock_state;
  uint64_t lock = 0;
  int nics = 0;
  int primed = 0;
  int age_secs = 0;
  std::string creation_time;
  std::string onload_ver;
  int uid = 0;
  int pid = 0;
  std::vector<int> pids;
  PktBufs pkt;
  uint64_t sock_max = 0;
  uint64_t sock_alloc = 0;
  uint64_t sock_free = 0;
  std::vector<ViInfo> vis;
  std::vector<SocketInfo> sockets;
  std::map<std::string, uint64_t> stats;
  std::vector<std::string> stat_order;
  std::map<std::string, std::string> stat_section;
  std::map<std::string, std::string> opts;
  std::vector<ProcEnv> procs;
};

struct DumpSnapshot {
  std::chrono::steady_clock::time_point t{};
  std::vector<StackSnapshot> stacks;
  std::string error;
  std::string raw;
  int status = 0;
  double collect_ms = 0;
};

inline const StackSnapshot* find_stack(const DumpSnapshot& dump, int id) {
  for (const auto& s : dump.stacks) {
    if (s.id == id) return &s;
  }
  return nullptr;
}

inline uint64_t stat_of(const StackSnapshot& s, const std::string& name) {
  auto it = s.stats.find(name);
  return it == s.stats.end() ? 0 : it->second;
}

inline double pkt_util(const PktBufs& p) {
  if (p.max == 0) return 0;
  return static_cast<double>(p.alloc) / static_cast<double>(p.max);
}

inline double rxq_util(const ViInfo& v) {
  uint64_t cap = v.rxq_cap ? v.rxq_cap : v.rxq_lim;
  if (cap == 0) return 0;
  return static_cast<double>(v.rxq_level) / static_cast<double>(cap);
}

inline double txq_util(const ViInfo& v) {
  uint64_t cap = v.txq_cap ? v.txq_cap : v.txq_lim;
  if (cap == 0) return 0;
  return static_cast<double>(v.txq_level) / static_cast<double>(cap);
}

inline bool is_problem_stat(const std::string& name) {
  static const char* keys[] = {
      "drop",     "discard", "fail",     "error",   "err",     "pressure",
      "retrans",  "abort",   "prune",    "oflow",   "no_match","contend",
      "scramble", "nomac",   "csum_bad", "timeouts","rst_sent","rst_recv"};
  for (const char* k : keys) {
    if (name.find(k) != std::string::npos) return true;
  }
  return false;
}

inline std::string format_count(uint64_t n) {
  char buf[32];
  if (n < 10000) {
    std::snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(n));
  } else if (n < 1000000) {
    std::snprintf(buf, sizeof(buf), "%.1fk", n / 1000.0);
  } else if (n < 1000000000ull) {
    std::snprintf(buf, sizeof(buf), "%.2fM", n / 1000000.0);
  } else {
    std::snprintf(buf, sizeof(buf), "%.2fG", n / 1000000000.0);
  }
  return buf;
}

inline std::string format_rate(double r) {
  char buf[32];
  if (r < 0.05) return "0";
  if (r < 10.0) {
    std::snprintf(buf, sizeof(buf), "%.1f", r);
  } else if (r < 10000.0) {
    std::snprintf(buf, sizeof(buf), "%.0f", r);
  } else if (r < 1000000.0) {
    std::snprintf(buf, sizeof(buf), "%.1fk", r / 1000.0);
  } else {
    std::snprintf(buf, sizeof(buf), "%.2fM", r / 1000000.0);
  }
  return buf;
}

inline std::string join_pids(const std::vector<int>& pids) {
  std::ostringstream os;
  for (size_t i = 0; i < pids.size(); ++i) {
    if (i) os << ',';
    os << pids[i];
  }
  return os.str();
}

struct OptDoc {
  std::string name;
  std::string alias;
  std::string scope;
  std::string def;
  std::string min;
  std::string max;
  std::string description;
};

struct Config {
  std::string cmd = "onload_stackdump";
  std::vector<std::string> stacks;  // optional stack-id filters
  std::string file;                 // parse a saved dump instead of launching
  double interval_sec = 1.0;
  int timeout_ms = 3000;
  bool once = false;
  bool self_test = false;
  bool sudo = false;                // wrap onload_stackdump only
  bool sudo_nopass = false;         // sudo -n is enough (NOPASSWD / ticket)
  std::string sudo_password;        // fed to sudo -S; never on argv
  std::string docs_file;            // parse saved `onload_stackdump doc`
};

enum class View { Overview, Detail, Stats, Env, Raw, Help };

struct History {
  static constexpr size_t kMax = 96;
  std::deque<DumpSnapshot> samples;

  void push(DumpSnapshot snap) {
    samples.push_back(std::move(snap));
    while (samples.size() > kMax) samples.pop_front();
  }

  const DumpSnapshot* latest() const {
    return samples.empty() ? nullptr : &samples.back();
  }

  const DumpSnapshot* previous() const {
    return samples.size() < 2 ? nullptr : &samples[samples.size() - 2];
  }

  double dt_sec() const {
    if (samples.size() < 2) return 0;
    auto d = samples.back().t - samples[samples.size() - 2].t;
    return std::chrono::duration<double>(d).count();
  }

  double rate(int stack_id, const std::string& name) const {
    if (samples.size() < 2) return 0;
    const auto* a = find_stack(samples[samples.size() - 2], stack_id);
    const auto* b = find_stack(samples.back(), stack_id);
    if (!a || !b) return 0;
    uint64_t va = stat_of(*a, name);
    uint64_t vb = stat_of(*b, name);
    if (vb < va) return 0;  // counter reset
    double dt = dt_sec();
    if (dt <= 0) return 0;
    return static_cast<double>(vb - va) / dt;
  }

  std::vector<double> series(int stack_id, const std::string& name,
                             size_t n) const {
    std::vector<double> out;
    if (samples.size() < 2 || n == 0) return out;
    size_t start = samples.size() > n + 1 ? samples.size() - (n + 1) : 0;
    out.reserve(samples.size() - start);
    for (size_t i = start + 1; i < samples.size(); ++i) {
      const auto* a = find_stack(samples[i - 1], stack_id);
      const auto* b = find_stack(samples[i], stack_id);
      if (!a || !b) {
        out.push_back(0);
        continue;
      }
      uint64_t va = stat_of(*a, name);
      uint64_t vb = stat_of(*b, name);
      auto d = samples[i].t - samples[i - 1].t;
      double dt = std::chrono::duration<double>(d).count();
      if (vb < va || dt <= 0)
        out.push_back(0);
      else
        out.push_back(static_cast<double>(vb - va) / dt);
    }
    return out;
  }
};

}  // namespace lots
