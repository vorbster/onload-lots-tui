#include "parser.hpp"

#include <cctype>
#include <cstdlib>
#include <functional>
#include <regex>
#include <sstream>

namespace lots {
namespace {

std::string trim(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

bool looks_hex(const std::string& s) {
  bool digit = false;
  bool hexalpha = false;
  for (char c : s) {
    unsigned char u = static_cast<unsigned char>(c);
    if (std::isdigit(u))
      digit = true;
    else if ((u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F'))
      hexalpha = true;
    else
      break;
  }
  return digit && hexalpha;
}

uint64_t parse_u64_base(const std::string& raw, int base) {
  if (raw.empty() || raw[0] == '-') return 0;
  char* end = nullptr;
  unsigned long long v = std::strtoull(raw.c_str(), &end, base);
  return static_cast<uint64_t>(v);
}

uint64_t parse_u64(const std::string& raw) {
  if (raw.empty() || raw[0] == '-') return 0;
  std::string s = raw;
  int base = 10;
  if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    s = s.substr(2);
  } else if (looks_hex(s)) {
    base = 16;
  }
  return parse_u64_base(s, base);
}

// "2+0" -> 2, "2+3" -> 5 (recv1+recv2, cwnd+extra uses first term only via parse_u64)
uint64_t parse_plus_sum(const std::string& raw) {
  size_t plus = raw.find('+');
  if (plus == std::string::npos) return parse_u64(raw);
  return parse_u64(raw.substr(0, plus)) + parse_u64(raw.substr(plus + 1));
}

// "123(4)" -> n=123, paren=4
void parse_n_paren(const std::string& raw, uint64_t& n, uint64_t& paren) {
  n = parse_u64(raw);
  paren = 0;
  size_t p = raw.find('(');
  if (p != std::string::npos) paren = parse_u64(raw.substr(p + 1));
}

void for_each_kv(const std::string& line,
                 const std::function<void(const std::string&, const std::string&)>&
                     fn) {
  static const std::regex re(R"(([A-Za-z_][A-Za-z0-9_]*)=(\S+))");
  auto begin = std::sregex_iterator(line.begin(), line.end(), re);
  auto end = std::sregex_iterator();
  for (auto it = begin; it != end; ++it) {
    fn((*it)[1].str(), (*it)[2].str());
  }
}

StackSnapshot* find_or_add(DumpSnapshot& dump, int id) {
  for (auto& s : dump.stacks) {
    if (s.id == id) return &s;
  }
  StackSnapshot s;
  s.id = id;
  dump.stacks.push_back(std::move(s));
  return &dump.stacks.back();
}

void add_stat(StackSnapshot& st, const std::string& section,
              const std::string& name, uint64_t value) {
  if (st.stats.find(name) == st.stats.end()) st.stat_order.push_back(name);
  st.stats[name] = value;
  st.stat_section[name] = section;
}

void apply_pkt(PktBufs& p, const std::string& k, uint64_t v) {
  if (k == "max")
    p.max = v;
  else if (k == "alloc")
    p.alloc = v;
  else if (k == "free")
    p.free = v;
  else if (k == "async")
    p.async = v;
  else if (k == "rx")
    p.rx = v;
  else if (k == "rx_ring")
    p.rx_ring = v;
  else if (k == "rx_queued")
    p.rx_queued = v;
  else if (k == "pressure_pool")
    p.pressure_pool = v;
  else if (k == "tx")
    p.tx = v;
  else if (k == "tx_ring")
    p.tx_ring = v;
  else if (k == "tx_oflow")
    p.tx_oflow = v;
  else if (k == "in_loopback")
    p.in_loopback = v;
  else if (k == "in_sock")
    p.in_sock = v;
  else if (k == "rx_reserved")
    p.rx_reserved = v;
}

}  // namespace

DumpSnapshot parse_lots(const std::string& text) {
  DumpSnapshot dump;
  dump.raw = text;
  dump.t = std::chrono::steady_clock::now();

  StackSnapshot* cur = nullptr;
  ViInfo* cur_vi = nullptr;
  SocketInfo* cur_sock = nullptr;
  std::string section;
  enum class Mode { None, Dump, Socket, Stats, Opts, Env, Other };
  Mode mode = Mode::None;

  std::istringstream in(text);
  std::string line;
  static const std::regex re_dump(
      R"(ci_netif_dump_to_logger:\s+stack=(\d+)\s+name=(\S+))");
  static const std::regex re_vi(
      R"(ci_netif_dump_vi:\s+stack=(\d+)\s+intf=(\d+)\s+dev=(\S+)\s+hw=(\S+))");
  static const std::regex re_sock(
      R"(^(UDP|TCP|PIPE)\s+(\d+):(\d+)\s+lcl=(\S+)\s+rmt=(\S+)\s*(.*)$)");
  static const std::regex re_stats(
      R"(^-+ (ci_\w+_stats):\s+(\d+)\s+-*)");
  static const std::regex re_stat_line(R"(^(\w+):\s+(-?\d+)\s*$)");
  static const std::regex re_opt(
      R"(^\s*(EF_\w+|NDEBUG):\s+(.+?)\s*$)");
  static const std::regex re_pid_line(
      R"(^PID:\s+(\d+)\s+Thread:\s+(\S+)\s+Cpus_allowed:\s+(\S+)\s+voluntary_ctxt_switches:\s+(\S+)\s+nonvoluntary_ctxt_switches:\s+(\S+)\s+priority:\s+(\S+)\s+realtime:\s+(\S+))");
  static const std::regex re_cmdline(R"(^cmdline:\s*(.*)$)");
  static const std::regex re_envvar(R"(^env:\s*(.*)$)");
  static const std::regex re_ctime(
      R"(creation_time=([0-9-]+ [0-9:]+)\s+\(delta=(\d+)secs\))");
  static const std::regex re_onload(
      R"(Onload\s+(\S+)\s+(\S+)\s+(\S+))");
  static const std::regex re_pids(R"(^pids:\s*(.*)$)");
  static const std::regex re_header(R"(^-+ ([a-zA-Z0-9_ ]+?)\s*-*$)");

  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::smatch m;

    if (std::regex_search(line, m, re_dump)) {
      int id = std::stoi(m[1].str());
      cur = find_or_add(dump, id);
      cur->name = m[2].str();
      cur_vi = nullptr;
      cur_sock = nullptr;
      mode = Mode::Dump;
      section.clear();
      continue;
    }
    if (std::regex_search(line, m, re_vi)) {
      int id = std::stoi(m[1].str());
      cur = find_or_add(dump, id);
      ViInfo vi;
      vi.intf = std::stoi(m[2].str());
      vi.dev = m[3].str();
      vi.hw = m[4].str();
      cur->vis.push_back(std::move(vi));
      cur_vi = &cur->vis.back();
      cur_sock = nullptr;
      mode = Mode::Dump;
      continue;
    }
    if (std::regex_search(line, m, re_stats)) {
      int id = std::stoi(m[2].str());
      cur = find_or_add(dump, id);
      section = m[1].str();
      mode = Mode::Stats;
      cur_vi = nullptr;
      cur_sock = nullptr;
      continue;
    }
    if (std::regex_search(line, m, re_sock)) {
      if (!cur) cur = find_or_add(dump, std::stoi(m[2].str()));
      SocketInfo s;
      s.proto = m[1].str();
      s.stack_id = std::stoi(m[2].str());
      s.sock_id = std::stoi(m[3].str());
      s.lcl = m[4].str();
      s.rmt = m[5].str();
      s.state = trim(m[6].str());
      cur->sockets.push_back(std::move(s));
      cur_sock = &cur->sockets.back();
      mode = Mode::Socket;
      continue;
    }
    if (line.find("config opts") != std::string::npos &&
        line.find("-----") != std::string::npos) {
      mode = Mode::Opts;
      cur_sock = nullptr;
      cur_vi = nullptr;
      continue;
    }
    if (std::regex_search(line, m, re_header)) {
      std::string h = trim(m[1].str());
      if (h == "sockets") {
        mode = Mode::Socket;
        cur_sock = nullptr;
      } else if (h == "process env") {
        mode = Mode::Env;
        cur_sock = nullptr;
        cur_vi = nullptr;
      } else if (h == "stack time") {
        mode = Mode::Other;
        cur_sock = nullptr;
        cur_vi = nullptr;
      }
      continue;
    }

    if (mode == Mode::Stats && std::regex_match(line, m, re_stat_line) && cur) {
      add_stat(*cur, section, m[1].str(), parse_u64(m[2].str()));
      continue;
    }
    if (mode == Mode::Opts && std::regex_search(line, m, re_opt) && cur) {
      cur->opts[m[1].str()] = trim(m[2].str());
      continue;
    }
    if (mode == Mode::Env && cur) {
      if (std::regex_search(line, m, re_pid_line)) {
        ProcThread th;
        th.pid = std::stoi(m[1].str());
        try {
          th.thread = std::stoi(m[2].str());
        } catch (...) {
          th.thread = th.pid;
        }
        th.cpus_allowed = m[3].str();
        th.voluntary_ctxt_switches = parse_u64(m[4].str());
        th.nonvoluntary_ctxt_switches = parse_u64(m[5].str());
        try {
          th.priority = std::stoi(m[6].str());
        } catch (...) {
        }
        th.realtime = static_cast<int>(parse_u64(m[7].str()));
        if (cur->procs.empty() || cur->procs.back().pid != th.pid) {
          ProcEnv pe;
          pe.pid = th.pid;
          cur->procs.push_back(std::move(pe));
        }
        cur->procs.back().threads.push_back(std::move(th));
        continue;
      }
      if (std::regex_search(line, m, re_cmdline) && !cur->procs.empty()) {
        cur->procs.back().cmdline = trim(m[1].str());
        continue;
      }
      if (std::regex_search(line, m, re_envvar) && !cur->procs.empty()) {
        std::string ev = trim(m[1].str());
        if (!ev.empty()) {
          auto eq = ev.find('=');
          if (eq == std::string::npos)
            cur->procs.back().env.emplace_back(ev, "");
          else
            cur->procs.back().env.emplace_back(ev.substr(0, eq),
                                               ev.substr(eq + 1));
        }
        continue;
      }
    }

    if (std::regex_search(line, m, re_ctime) && cur) {
      cur->creation_time = m[1].str();
      cur->age_secs = std::stoi(m[2].str());
    }
    if (std::regex_search(line, m, re_onload) && cur) {
      cur->onload_ver = m[1].str() + " " + m[2].str() + " " + m[3].str();
    }
    if (std::regex_search(line, m, re_pids) && cur) {
      std::stringstream ss(m[1].str());
      std::string tok;
      while (std::getline(ss, tok, ',')) {
        tok = trim(tok);
        if (!tok.empty()) cur->pids.push_back(std::stoi(tok));
      }
    }

    if (!cur) continue;

    if (line.find("lock=") != std::string::npos &&
        line.find("nics=") != std::string::npos) {
      if (line.find("UNLOCKED") != std::string::npos)
        cur->lock_state = "UNLOCKED";
      else if (line.find("LOCKED") != std::string::npos)
        cur->lock_state = "LOCKED";
    }

    for_each_kv(line, [&](const std::string& k, const std::string& rawv) {
      uint64_t v = parse_u64(rawv);
      if (line.find("pkt_bufs:") != std::string::npos) {
        apply_pkt(cur->pkt, k, v);
        return;
      }
      if (line.find("sock_bufs:") != std::string::npos) {
        if (k == "max") cur->sock_max = v;
        if (k == "n_allocated") cur->sock_alloc = v;
        if (k == "free") cur->sock_free = v;
        return;
      }
      if (k == "uid") cur->uid = static_cast<int>(v);
      if (k == "pid" && line.find("Onload") != std::string::npos)
        cur->pid = static_cast<int>(v);
      if (k == "nics") cur->nics = static_cast<int>(v);
      if (k == "primed") cur->primed = static_cast<int>(v);
      if (k == "lock" && line.find("nics=") != std::string::npos) cur->lock = v;

      if (cur_vi) {
        if (k == "vi") cur_vi->vi = static_cast<int>(v);
        if (k == "channel") cur_vi->channel = static_cast<int>(v);
        if (line.find("evq:") != std::string::npos) {
          if (k == "cap") cur_vi->evq_cap = v;
          if (k == "current") cur_vi->evq_current = v;
        }
        if (line.find("rxq:") != std::string::npos) {
          if (k == "cap") cur_vi->rxq_cap = v;
          if (k == "lim") cur_vi->rxq_lim = v;
          if (k == "spc") cur_vi->rxq_spc = v;
          if (k == "level") cur_vi->rxq_level = v;
        }
        if (line.find("txq:") != std::string::npos) {
          if (k == "cap") cur_vi->txq_cap = v;
          if (k == "lim") cur_vi->txq_lim = v;
          if (k == "spc") cur_vi->txq_spc = v;
          if (k == "level") cur_vi->txq_level = v;
          if (k == "pkts") cur_vi->txq_pkts = v;
          if (k == "oflow_pkts") cur_vi->txq_oflow = v;
          if (k == "tot_pkts") cur_vi->tx_tot_pkts = v;
        }
      }

      if (cur_sock) {
        const bool rcv_line = line.find("rcv:") != std::string::npos;
        const bool snd_line = line.find("snd:") != std::string::npos;
        const bool ts_queue = line.find("timestamping queue") != std::string::npos;
        const bool limited = line.find("limited") != std::string::npos;
        const bool listenq = line.find("listenq:") != std::string::npos;
        const bool acceptq = line.find("acceptq:") != std::string::npos;
        const bool tcp = cur_sock->proto == "TCP";

        if (ts_queue) return;

        if (k == "rcvbuf") cur_sock->rcvbuf = v;
        if (k == "sndbuf") cur_sock->sndbuf = v;

        if (rcv_line) {
          if (k == "q_pkts") cur_sock->rcv_q_pkts = parse_plus_sum(rawv);
          if (k == "tot_pkts")
            cur_sock->rcv_tot_pkts =
                tcp ? parse_u64_base(rawv, 16) : parse_u64(rawv);
          if (k == "bytes") cur_sock->rcv_bytes = v;
          if (k == "usr") cur_sock->rcv_usr = v;
          if (k == "rob_pkts") cur_sock->rob_pkts = v;
          if (k == "oflow_drop") cur_sock->rcv_oflow_drop = v;
          if (k == "mem_drop") cur_sock->rcv_mem_drop = v;
        }
        if (snd_line && limited) {
          if (k == "nagle") cur_sock->nagle = v;
        }
        if (snd_line && !limited) {
          if (k == "ul") cur_sock->snd_ul = v;
          if (k == "os") cur_sock->snd_os = v;
          if (k == "send")
            parse_n_paren(rawv, cur_sock->snd_send, cur_sock->snd_send_pkts);
          if (k == "inflight")
            parse_n_paren(rawv, cur_sock->inflight, cur_sock->inflight_pkts);
          if (k == "wnd") cur_sock->snd_wnd = v;
          if (k == "cwnd" && line.find("ssthresh=") != std::string::npos)
            cur_sock->cwnd = parse_u64(rawv);  // "3320+0" -> 3320
          if (k == "ssthresh") cur_sock->ssthresh = v;
          if (k == "bytes_acked") cur_sock->bytes_acked = v;
        }
        if (k == "eff_mss") cur_sock->eff_mss = v;
        if (k == "srtt") cur_sock->srtt = v;
        if (k == "rttvar") cur_sock->rttvar = v;
        if (k == "rto" && line.find("srtt=") != std::string::npos)
          cur_sock->rto = v;
        if (k == "curr_retrans") cur_sock->curr_retrans = v;
        if (k == "total_retrans") cur_sock->total_retrans = v;
        if (k == "dupacks") cur_sock->dupacks = v;
        if (k == "rtos" && line.find("frecs=") != std::string::npos)
          cur_sock->rtos = v;
        if (k == "ooo_pkts") cur_sock->ooo_pkts = v;
        if (listenq) {
          if (k == "n") cur_sock->listenq_n = v;
          if (k == "max") cur_sock->listenq_max = v;
        }
        if (acceptq) {
          if (k == "n") cur_sock->acceptq_n = v;
          if (k == "max") cur_sock->acceptq_max = v;
          if (k == "accepted") cur_sock->accepted = v;
        }
      }
    });

    if (cur_sock) {
      // Waitable dump: "flags: OS_BACKED" on the rx_wake line only.
      // Do not match s_flags: / tcpflags: / udpflags:.
      if (line.find("rx_wake=") != std::string::npos) {
        auto pos = line.find("flags:");
        if (pos != std::string::npos)
          cur_sock->flags = trim(line.substr(pos + 6));
      }
      auto tpos = line.find("tcpflags:");
      if (tpos != std::string::npos) {
        std::string rest = trim(line.substr(tpos + 9));
        auto lp = rest.find("local_peer:");
        if (lp != std::string::npos) {
          cur_sock->tcpflags = trim(rest.substr(0, lp));
          cur_sock->local_peer =
              static_cast<int>(parse_u64(trim(rest.substr(lp + 11))));
        } else {
          cur_sock->tcpflags = rest;
        }
      }
      if (line.find("snd:") != std::string::npos &&
          line.find("ssthresh=") != std::string::npos) {
        // "... bytes_acked=0 Open"
        size_t i = line.size();
        while (i > 0 && std::isspace(static_cast<unsigned char>(line[i - 1])))
          --i;
        size_t j = i;
        while (j > 0 && !std::isspace(static_cast<unsigned char>(line[j - 1])))
          --j;
        std::string tok = line.substr(j, i - j);
        if (!tok.empty() && tok.find('=') == std::string::npos)
          cur_sock->cong = tok;
      }
    }
  }

  return dump;
}

std::map<std::string, OptDoc> parse_docs(const std::string& text) {
  std::map<std::string, OptDoc> out;
  static const std::regex re_head(
      R"(^(EF_[A-Z0-9_]+)\s+\(([^,]+),\s*([^)]+)\)\s*$)");
  std::istringstream in(text);
  std::string line;
  OptDoc cur;
  bool have = false;
  bool in_desc = false;

  auto flush = [&] {
    if (!have || cur.name.empty()) return;
    while (!cur.description.empty() &&
           (cur.description.back() == '\n' || cur.description.back() == '\r' ||
            cur.description.back() == ' '))
      cur.description.pop_back();
    while (!cur.description.empty() && cur.description.front() == '\n')
      cur.description.erase(cur.description.begin());
    out[cur.name] = std::move(cur);
    cur = {};
    have = false;
    in_desc = false;
  };

  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::smatch m;
    if (std::regex_match(line, m, re_head)) {
      flush();
      cur.name = m[1].str();
      cur.alias = trim(m[2].str());
      cur.scope = trim(m[3].str());
      have = true;
      in_desc = false;
      continue;
    }
    if (!have) continue;
    std::string t = trim(line);
    if (!in_desc) {
      if (t.empty()) {
        in_desc = true;
        continue;
      }
      if (t.compare(0, 8, "default:") == 0)
        cur.def = trim(t.substr(8));
      else if (t.compare(0, 4, "min:") == 0)
        cur.min = trim(t.substr(4));
      else if (t.compare(0, 4, "max:") == 0)
        cur.max = trim(t.substr(4));
      else {
        in_desc = true;
        cur.description = line;
      }
      continue;
    }
    if (!cur.description.empty()) cur.description.push_back('\n');
    cur.description += line;
  }
  flush();
  return out;
}

}  // namespace lots
